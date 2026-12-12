/* talk.c: the viewer's microphone (Talk), decoded. Opus from webrtc.c to 16 kHz mono PCM with
 * libopus, lost packets concealed; on the direct route the phone's own AAC-ELD, with FDK-AAC opened
 * as the camera app's stock decoder is. The log gets levels only; --talk-pcm writes the PCM to a
 * file for the Mac's tests.
 *
 * Playing it (built in only with HK3_TALK_PLAY, and then only while the flag file exists when the
 * voice starts): the camera app decodes talk audio with one of two fdk-aac decoders, picked by
 * byte 0 of its decoder table. 0: ADTS AAC-LC, which it is in while
 * our audio settings make AAC-LC its codec. 1: raw AAC-ELD with LD-SBR, opened with the
 * AudioSpecificConfig f8f0313000bc00, as in its stock HomeKit mode. The PCM is encoded with
 * FDK-AAC for whichever is selected, 16 kHz mono at 32 kbit/s, and each frame goes to hk3.so ('P'
 * on the key-frame port), which hands it to homekit's HK_IF_AudioPlay as the stock talkback does. */
#include "talk.h"
#include <arpa/inet.h>
#include <dirent.h>
#include <fcntl.h>
#include <math.h>
#include <netinet/in.h>
#include <opus.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>
#include "aac.h"
#ifdef HK3_TALK_PLAY
#define BLOCK_MAX 1024
#define APP_ASC_AT 0x903600                 /* in baize_eufy 1.2.2.2: the ELD decoder's configuration, */
#define APP_CODEC_AT 0xb2881c               /* and the decoder table, whose first byte is the one in use */
/* AAC-ELD with LD-SBR, 16 kHz mono, 480 samples: what the app's stock talk decoder is opened with */
static const unsigned char APP_ASC[7] = { 0xf8, 0xf0, 0x31, 0x30, 0x00, 0xbc, 0x00 };
struct play { int enc; int16_t pcm[BLOCK_MAX]; int n, on, block, kind; unsigned units, failed; };
#else
struct play { int on; };
#endif

#define RATE 16000
#define MAX_SAMPLES (RATE * 120 / 1000)     /* Opus's longest packet */
#define LOG_SECS 5
/* The hub route's voice is played from a short queue: it starts DEPTH_MS after its first packet, so
 * a packet that late still takes its place, and then runs by the clock. A packet missing when its
 * turn comes is concealed, and one that comes after its turn is left out while later ones wait. With
 * nothing queued and none arrived for GAP_MS the voice has paused, and the next packet, however
 * late, starts it afresh. */
#define DEPTH_MS 120
#define GAP_MS 100
#define HOLD 64                             /* packets queued at most: over a second */
#define HELD_MAX 320                        /* bytes of one */
struct held { uint32_t ts; uint16_t n; uint8_t d[HELD_MAX]; };

static struct sink {
    OpusDecoder *dec;
    int eld;                                                     /* the direct route's decoder, plus one */
    uint32_t next_ts; int have_ts;
    unsigned frames, errors, concealed, window_frames;
    uint64_t arrived_us; unsigned late, longest_ms, skipped;      /* how evenly the packets came, for the log */
    struct held q[HOLD]; int nq, playing, dur; unsigned clock, too_late;
    uint32_t play_ts; uint64_t due_us;                           /* the next packet to play and when */
    uint64_t samples; double sum2; int peak;
    struct play play;
} sinks[3];                                                      /* two hub sessions and the direct route */
static const char *const NAME[3] = { "0", "1", "direct" };
static int pcm_fd = -1;
static const char *play_flag;
static int play_codec = TALK_AUTO;
static struct sockaddr_in play_to;
static talk_log_fn say;

void talk_init(const char *pcm_path, const char *flag, int codec, unsigned port, talk_log_fn log)
{
    say = log; play_flag = flag; play_codec = codec;
    if (pcm_path) pcm_fd = open(pcm_path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    play_to.sin_family = AF_INET; play_to.sin_port = htons((uint16_t)port); play_to.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
}

#ifdef HK3_TALK_PLAY
static int play_fd = -1;
/* The decoder the camera app has selected, read from its memory: TALK_LC or TALK_ELD, or -1 when
 * the app is not found or is not the build these addresses are from */
static int app_codec(void)
{
    DIR *d = opendir("/proc");
    struct dirent *e; int codec = -1;
    while (d && codec < 0 && (e = readdir(d))) {
        char path[64], name[32] = ""; unsigned char asc[sizeof APP_ASC], b = 0xff;
        if (e->d_name[0] < '1' || e->d_name[0] > '9') continue;
        snprintf(path, sizeof path, "/proc/%.16s/comm", e->d_name);
        int fd = open(path, O_RDONLY); ssize_t n = fd >= 0 ? read(fd, name, sizeof name - 1) : -1;
        if (fd >= 0) close(fd);
        if (n < 10 || strncmp(name, "baize_eufy", 10)) continue;
        snprintf(path, sizeof path, "/proc/%.16s/mem", e->d_name);
        if ((fd = open(path, O_RDONLY)) < 0) break;
        if (pread(fd, asc, sizeof asc, APP_ASC_AT) == (ssize_t)sizeof asc && !memcmp(asc, APP_ASC, sizeof asc) && pread(fd, &b, 1, APP_CODEC_AT) == 1 && b <= 1) codec = b;
        close(fd);
        break;
    }
    if (d) closedir(d);
    return codec;
}

int talk_app_codec(void) { return app_codec(); }

/* The encoder for the decoder the app has selected. For ELD its configuration must be the app's. */
static void play_open(int session, struct play *p)
{
    memset(p, 0, sizeof *p); p->enc = -1;
    if (!play_flag || access(play_flag, F_OK)) return;          /* not asked for: decoded and measured only */
    int codec = play_codec == TALK_AUTO ? app_codec() : play_codec;
    if (codec != TALK_LC && codec != TALK_ELD) { say("talk %s: the camera app's decoder could not be read; not played", NAME[session]); return; }
    p->kind = codec == TALK_ELD ? AAC_ENC_ELD : AAC_ENC_LC;
    int frame = 0;
    if ((p->enc = aac_open(p->kind, &frame)) < 0 || frame <= 0 || frame > BLOCK_MAX) {
        say("talk %s: no AAC encoder that comes out as the camera app's decoder needs; not played", NAME[session]);
        if (p->enc >= 0) aac_close(p->enc);
        p->enc = -1; return;
    }
    if (play_fd < 0) play_fd = socket(AF_INET, SOCK_DGRAM, 0);
    p->block = frame; p->on = play_fd >= 0;
    say("talk %s: playing through the camera's speaker (%s exists): %s, 16 kHz, 32 kbit/s, to hk3.so", NAME[session], play_flag,
        codec == TALK_ELD ? "raw AAC-ELD with LD-SBR, the app's stock decoder" : "ADTS AAC-LC, the decoder the app has selected");
}

static void play_pcm(struct play *p, const int16_t *pcm, int n)
{
    if (p->on && !aac_valid(p->enc)) {
        p->n = 0;
        if ((p->enc = aac_open(p->kind, &p->block)) < 0) return;
        if (p->block <= 0 || p->block > BLOCK_MAX) { aac_close(p->enc); p->on = 0; return; }
    }
    while (p->on && n > 0) {
        int take = p->block - p->n < n ? p->block - p->n : n;
        memcpy(p->pcm + p->n, pcm, (size_t)take * 2); p->n += take; pcm += take; n -= take;
        if (p->n < p->block) break;
        p->n = 0;
        unsigned char m[1 + AAC_UNIT_MAX];
        int got = aac_encode(p->enc, p->pcm, p->block, m + 1, AAC_UNIT_MAX);
        if (got < 0) { p->failed++; continue; }
        if (!got) continue;                                      /* the encoder priming */
        m[0] = 'P';
        if (sendto(play_fd, m, (size_t)got + 1, 0, (struct sockaddr *)&play_to, sizeof play_to) < 0) p->failed++; else p->units++;
    }
}

static void play_close(int session, struct play *p)
{
    if (p->on || p->units) { say("talk %s: %u frames sent to the speaker, %u failed", NAME[session], p->units, p->failed); aac_close(p->enc); }
    memset(p, 0, sizeof *p);
}
#else
int talk_app_codec(void) { return -2; }
static void play_open(int session, struct play *p) { (void)session; p->on = 0; }
static void play_pcm(struct play *p, const int16_t *pcm, int n) { (void)p; (void)pcm; (void)n; }
static void play_close(int session, struct play *p) { (void)session; (void)p; }
#endif

static void out(struct sink *k, const int16_t *pcm, int n)
{
    for (int i = 0; i < n; i++) { int v = pcm[i] < 0 ? -pcm[i] : pcm[i]; k->sum2 += (double)pcm[i] * pcm[i]; if (v > k->peak) k->peak = v; }
    k->samples += (uint64_t)n;
    if (pcm_fd >= 0 && write(pcm_fd, pcm, (size_t)n * 2) < 0) { close(pcm_fd); pcm_fd = -1; }
    play_pcm(&k->play, pcm, n);
}

static double dbfs(double v) { return v > 0 ? 20 * log10(v / 32768) : -99; }

static void report(int session, struct sink *k, const char *when)
{
    if (!k->window_frames) return;
    say("talk %s: %u frames decoded%s, level %.0f dBFS, peak %.0f dBFS, %u concealed, %u not decodable; "
        "of the last %u, %u came 40 ms or more late (longest wait %u ms), %u too late to play, and %u followed a pause",
        NAME[session], k->frames, when, dbfs(sqrt(k->sum2 / (double)(k->samples ? k->samples : 1))), dbfs(k->peak), k->concealed, k->errors,
        k->window_frames, k->late, k->longest_ms, k->too_late, k->skipped);
    k->window_frames = 0; k->sum2 = 0; k->samples = 0; k->peak = 0; k->late = 0; k->longest_ms = 0; k->skipped = 0; k->too_late = 0;
}

static uint64_t mono_us(void)
{
    struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000 + (uint64_t)t.tv_nsec / 1000;
}

static uint64_t (*clock_us)(void) = mono_us;
void talk_set_clock(uint64_t (*now)(void)) { clock_us = now ? now : mono_us; }

/* hk3.so has the app ready its speaker while a view is open: told every 2 s, and when the last closes */
void talk_view(int open)
{
#ifdef HK3_TALK_PLAY
    static int was; static uint64_t told_us;
    uint64_t now = clock_us();
    if (open ? was && now - told_us < 2000000 : !was) return;
    if (play_fd < 0) play_fd = socket(AF_INET, SOCK_DGRAM, 0);
    unsigned char m[2] = { 'T', open != 0 };
    if (play_fd >= 0) sendto(play_fd, m, 2, 0, (struct sockaddr *)&play_to, sizeof play_to);
    was = open != 0; told_us = now;
#else
    (void)open;
#endif
}

/* Plays what is due by now from a hub voice's queue (all of it for now = ~0, as the session ends) */
static void play_due(int session, struct sink *k, uint64_t now)
{
    static int16_t pcm[MAX_SAMPLES];
    while (k->playing && now >= k->due_us) {
        int at = -1, next = -1;
        for (int i = 0; i < k->nq; i++) {
            if (k->q[i].ts == k->play_ts) at = i;
            if (next < 0 || (int32_t)(k->q[i].ts - k->q[next].ts) < 0) next = i;
        }
        if (at < 0 && next >= 0 && k->q[next].ts - k->play_ts >= k->clock / 5) {   /* the voice went on 200 ms or more later: on from there */
            k->play_ts = k->q[next].ts; k->skipped++; continue;
        }
        if (at < 0 && next < 0 && (now == ~0ull || now - k->arrived_us >= GAP_MS * 1000ull)) { k->playing = 0; break; }
        int got;
        if (at >= 0) {
            got = opus_decode(k->dec, k->q[at].d, k->q[at].n, pcm, MAX_SAMPLES, 0);
            int dur = opus_packet_get_nb_samples(k->q[at].d, k->q[at].n, (opus_int32)k->clock);
            if (dur > 0) k->dur = dur;
            k->q[at] = k->q[--k->nq];
            if (got < 0) k->errors++; else { k->frames++; k->window_frames++; }
        } else {
            got = opus_decode(k->dec, 0, 0, pcm, k->dur * RATE / (int)k->clock, 0);   /* missing at its turn: concealed */
            if (got > 0) k->concealed++;
        }
        if (got > 0) out(k, pcm, got);
        k->play_ts += (uint32_t)k->dur; k->due_us += (uint64_t)k->dur * 1000000 / k->clock;
        if (k->window_frames >= LOG_SECS * 50) report(session, k, "");
    }
}

static void sink_end(int session, struct sink *k)
{
    if (k->playing) play_due(session, k, ~0ull);
    report(session, k, " in all");
    play_close(session, &k->play);
    if (k->dec) opus_decoder_destroy(k->dec);
    if (k->eld) aac_close(k->eld - 1);
    memset(k, 0, sizeof *k);
}

void talk_tick(void)
{
    uint64_t now = 0;
    for (int i = 0; i < 2; i++) if (sinks[i].playing) { if (!now) now = clock_us(); play_due(i, &sinks[i], now); }
}

void talk_eld(int session, const uint8_t *au, size_t n)
{
    if (session < 0 || session > TALK_DIRECT) return;
    struct sink *k = &sinks[session];
    if (!n) { sink_end(session, k); return; }
    if (!aac_valid(k->eld - 1)) {
        int h = aac_open(AAC_DEC_VOICE, 0);
        if (h < 0) { k->errors++; return; }
        if (!k->eld) play_open(session, &k->play);
        k->eld = h + 1;
    }
    static int16_t pcm[AAC_FRAME_MAX];
    int got = aac_decode(k->eld - 1, au, (unsigned)n, pcm, AAC_FRAME_MAX);
    if (got <= 0) { k->errors++; return; }
    out(k, pcm, got);
    k->frames++; k->window_frames++;
    if (k->window_frames >= LOG_SECS * 33) report(session, k, "");
}

void talk_frame(int session, const uint8_t *opus, size_t n, uint32_t ts, unsigned clock)
{
    if (session < 0 || session > 1) return;
    struct sink *k = &sinks[session];
    if (!n) { sink_end(session, k); return; }                    /* the session ended */
    int err = 0;
    if (!k->dec) {
        if (!(k->dec = opus_decoder_create(RATE, 1, &err))) { k->errors++; return; }
        play_open(session, &k->play);
    }
    int dur = opus_packet_get_nb_samples(opus, (opus_int32)n, (opus_int32)clock);   /* in RTP ticks */
    if (dur <= 0 || n > HELD_MAX) { k->errors++; return; }
    uint64_t now = clock_us();
    if (k->have_ts) {                                            /* how late it is on the one before, for the log */
        uint32_t gap = ts - k->next_ts;
        if (gap < clock / 5) {
            uint64_t due = (uint64_t)(gap + (uint32_t)dur) * 1000000 / clock, took = now - k->arrived_us;
            unsigned over = took > due ? (unsigned)((took - due) / 1000) : 0;
            if (over >= 40) k->late++;
            if (over > k->longest_ms) k->longest_ms = over;
        }
    }
    k->next_ts = ts + (uint32_t)dur; k->have_ts = 1; k->arrived_us = now;
    if (k->playing) play_due(session, k, now);
    if (k->playing && (int32_t)(ts - k->play_ts) < 0) {          /* its turn has passed */
        if (k->nq) { k->too_late++; return; }                    /* and later ones are waiting: not played */
        k->playing = 0;                                          /* nothing else is: the voice was held up, and goes on from here */
    }
    for (int i = 0; i < k->nq; i++) if (k->q[i].ts == ts) return;
    if (k->nq == HOLD) {                                         /* full: the oldest gives way */
        int old = 0;
        for (int i = 1; i < k->nq; i++) if ((int32_t)(k->q[i].ts - k->q[old].ts) < 0) old = i;
        k->q[old] = k->q[--k->nq]; k->too_late++;
    }
    struct held *h = &k->q[k->nq++];
    h->ts = ts; h->n = (uint16_t)n; memcpy(h->d, opus, n);
    if (!k->playing) {
        if (k->frames) k->skipped++;                             /* on again after a pause */
        k->playing = 1; k->play_ts = ts; k->due_us = now + DEPTH_MS * 1000ull; k->dur = dur; k->clock = clock;
    }
}
