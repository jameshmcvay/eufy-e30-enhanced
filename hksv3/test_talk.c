/* test_talk WORK_DIR: talk.c's playback path on the Mac, for both of the camera app's talk decoders.
 * Real Opus (a 440 Hz then 1000 Hz tone, two packets lost) goes into talk_frame(); what talk.c would
 * send to hk3.so is collected from the port and decoded as the app decodes it (ADTS AAC-LC, or raw
 * AAC-ELD opened with the app's configuration), and the tones are looked for. Also: no flag file, or
 * an app that cannot be read, sends nothing. Then the queue the voice is played from: packets up to
 * 100 ms late and out of order, one that comes too late, and a pause. The clock is the test's own.
 * test_talk.sh builds and runs it. */
#include <arpa/inet.h>
#include <math.h>
#include <opus.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>
#include "aacdecoder_lib.h"
#include "talk.h"

static int failures;
static char last_log[500], summary[500];
static uint64_t fake_us = 1000000;
static uint64_t fake_now(void) { return fake_us; }
static void expect(int ok, const char *what) { printf("%s %s\n", ok ? "ok  " : "FAIL", what); if (!ok) failures++; }
static void say(const char *fmt, ...)
{
    va_list a; va_start(a, fmt); vsnprintf(last_log, sizeof last_log, fmt, a); va_end(a);
    if (strstr(last_log, " in all")) snprintf(summary, sizeof summary, "%s", last_log);
    printf("     | %s\n", last_log);
}
static int even(int i) { (void)i; return 0; }
static int uneven(int i) { static const int ms[8] = { 0, 60, 10, 100, 0, 30, 90, 20 }; return ms[i % 8]; }   /* late, and some after the next */
static int one_late(int i) { return i == 120 ? 300 : 0; }
static int paused(int i) { return i >= 100 && i < 120 ? -1 : 0; }      /* 400 ms never sent */

static double tone(const short *pcm, int n, double hz)          /* Goertzel: this frequency's share of the power */
{
    double w = 2 * M_PI * hz / 16000, c = 2 * cos(w), s1 = 0, s2 = 0, total = 0;
    for (int i = 0; i < n; i++) { double s0 = pcm[i] + c * s1 - s2; s2 = s1; s1 = s0; total += (double)pcm[i] * pcm[i]; }
    return n > 0 && total > 0 ? (s1 * s1 + s2 * s2 - c * s1 * s2) / (n * total / 2) : 0;
}

/* Four seconds of voice through talk_frame(), each packet arriving delay(i) ms after its time (never, if
 * negative), on the test's clock in 5 ms steps; returns the frames it sent to the port */
static int run(int sock, unsigned char units[][1100], int *lens, int max, int (*delay)(int))
{
    static unsigned char pkt[200][600]; static int len[200], order[200];
    int err = 0, count = 0; double phase = 0;
    OpusEncoder *e = opus_encoder_create(16000, 1, OPUS_APPLICATION_VOIP, &err);
    opus_encoder_ctl(e, OPUS_SET_BITRATE(32000));
    for (int i = 0; i < 200; i++) {
        opus_int16 pcm[320];
        double step = 2 * M_PI * (i < 100 ? 440 : 1000) / 16000;
        for (int k = 0; k < 320; k++) { pcm[k] = (opus_int16)lrint(0.25 * 32767 * sin(phase)); phase += step; }
        len[i] = opus_encode(e, pcm, 320, pkt[i], sizeof pkt[i]);
        order[i] = i;
    }
    opus_encoder_destroy(e);
    for (int i = 1; i < 200; i++)                                 /* by arrival time */
        for (int k = i; k > 0 && order[k] * 20 + delay(order[k]) < order[k - 1] * 20 + delay(order[k - 1]); k--) { int t = order[k]; order[k] = order[k - 1]; order[k - 1] = t; }
    uint64_t start = fake_us;
    for (int k = 0; k < 200; k++) {
        int i = order[k];
        if (i == 50 || i == 51 || delay(i) < 0) continue;        /* two lost on the way */
        for (uint64_t at = start + (uint64_t)(i * 20 + delay(i)) * 1000; fake_us < at; ) { fake_us += 5000; talk_tick(); }
        talk_frame(0, pkt[i], (size_t)len[i], 5000 + (uint32_t)i * 320, 16000);
    }
    for (int k = 0; k < 100; k++) { fake_us += 5000; talk_tick(); }
    talk_frame(0, 0, 0, 0, 0);
    usleep(50000);
    for (ssize_t n; count < max && (n = recv(sock, units[count], 1100, MSG_DONTWAIT)) > 0; ) if (units[count][0] == 'P') lens[count++] = (int)n;
    return count;
}

/* The app's decode: returns samples, or -1 if a frame fails */
static int decode(int eld, unsigned char units[][1100], const int *lens, int count, short *out, int cap)
{
    static UCHAR asc[7] = { 0xf8, 0xf0, 0x31, 0x30, 0x00, 0xbc, 0x00 };
    HANDLE_AACDECODER d = aacDecoder_Open(eld ? TT_MP4_RAW : TT_MP4_ADTS, 1);
    UCHAR *conf = asc; UINT conf_len = sizeof asc; int total = 0;
    if (!d || (eld && aacDecoder_ConfigRaw(d, &conf, &conf_len) != AAC_DEC_OK)) return -1;
    for (int i = 0; i < count; i++) {
        UCHAR *p = units[i] + 1; UINT len = (UINT)lens[i] - 1, valid = len; INT_PCM pcm[2048];
        if (aacDecoder_Fill(d, &p, &len, &valid) != AAC_DEC_OK || aacDecoder_DecodeFrame(d, pcm, 2048, 0) != AAC_DEC_OK) { aacDecoder_Close(d); return -1; }
        CStreamInfo *si = aacDecoder_GetStreamInfo(d);
        if (!si || si->numChannels != 1 || si->sampleRate != 16000 || si->frameSize != (eld ? 480 : 1024) || total + si->frameSize > cap) { aacDecoder_Close(d); return -1; }
        memcpy(out + total, pcm, (size_t)si->frameSize * 2); total += si->frameSize;
    }
    aacDecoder_Close(d);
    return total;
}

int main(int argc, char **argv)
{
    if (argc != 2) return 2;
    char flag[600]; snprintf(flag, sizeof flag, "%s/talk-play-flag", argv[1]);
    int sock = socket(AF_INET, SOCK_DGRAM, 0), big = 1 << 20; struct sockaddr_in a = { 0 }; socklen_t al = sizeof a;
    a.sin_family = AF_INET; a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    setsockopt(sock, SOL_SOCKET, SO_RCVBUF, &big, sizeof big);
    if (sock < 0 || bind(sock, (struct sockaddr *)&a, sizeof a) || getsockname(sock, (struct sockaddr *)&a, &al)) return 1;
    unsigned port = ntohs(a.sin_port);
    static unsigned char units[400][1100]; static int lens[400]; static short pcm[80000];

    unlink(flag);
    talk_init(0, flag, TALK_LC, port, say);
    talk_set_clock(fake_now);
    expect(run(sock, units, lens, 400, even) == 0, "no flag file: the voice is decoded and nothing is sent toward the speaker");
    FILE *f = fopen(flag, "w"); if (f) fclose(f);
    talk_init(0, flag, TALK_AUTO, port, say);
    expect(run(sock, units, lens, 400, even) == 0 && strstr(last_log, "decoded"), "flag present but the camera app cannot be read (this is not the camera): nothing is sent");

    for (int eld = 0; eld <= 1; eld++) {
        talk_init(0, flag, eld ? TALK_ELD : TALK_LC, port, say);
        int count = run(sock, units, lens, 400, even), biggest = 0, adts = 1;
        for (int i = 0; i < count; i++) { if (lens[i] - 1 > biggest) biggest = lens[i] - 1; if (units[i][1] != 0xff || (units[i][2] & 0xf6) != 0xf0) adts = 0; }
        int n = decode(eld, units, lens, count, pcm, 80000);
        double rms = 0; for (int i = 0; i < n; i++) rms += (double)pcm[i] * pcm[i];
        double level = n > 0 ? 20 * log10(sqrt(rms / n) / 32768) : -99;
        /* a second from the middle of each tone: the codecs' delays move the change by a few hundred samples */
        double t1 = n > 56000 ? tone(pcm + 8000, 16000, 440) : 0, t2 = n > 56000 ? tone(pcm + n - 24000, 16000, 1000) : 0;
        char what[300];
        snprintf(what, sizeof what, "%s: %d frames (largest %d bytes, under the app's 1024), decoded as the app would: %.2f s, 440 Hz %.2f then 1000 Hz %.2f, %.1f dBFS",
                 eld ? "raw AAC-ELD, the app's stock decoder" : "ADTS AAC-LC, the decoder our audio settings select", count, biggest, n / 16000.0, t1, t2, level);
        expect(count >= (eld ? 120 : 55) && biggest <= 1024 && (eld || adts) && n > 56000 && t1 > 0.9 && t2 > 0.9 && level > -18 && level < -12, what);
    }
    /* the queue: what comes out when packets come unevenly */
    struct { int (*delay)(int); unsigned frames, concealed, more, late, pauses; const char *what; } q[3] = {   /* more: concealed at the end, waiting up to 100 ms for a late one */
        { uneven, 198, 2, 5, 0, 0, "packets up to 100 ms late, some after the next one: all played in order, only the two lost ones concealed inside" },
        { one_late, 197, 3, 0, 1, 0, "one packet 300 ms late: its place is concealed and it is not played after" },
        { paused, 178, 2, 0, 0, 1, "400 ms never sent: the voice stops and starts again at the next packet, nothing concealed for the pause" },
    };
    talk_init(0, flag, TALK_LC, port, say);
    for (int c = 0; c < 3; c++) {
        summary[0] = 0;
        int count = run(sock, units, lens, 400, q[c].delay), n = decode(0, units, lens, count, pcm, 80000);
        unsigned frames = 0, concealed = 0, late = 0, pauses = 0;
        const char *p = strstr(summary, "talk 0: "), *t = strstr(summary, " too late to play");
        if (p) sscanf(p, "talk 0: %u frames decoded in all, level %*d dBFS, peak %*d dBFS, %u concealed", &frames, &concealed);
        if (t) { while (t > summary && t[-1] >= '0' && t[-1] <= '9') t--; sscanf(t, "%u too late to play, and %u followed a pause", &late, &pauses); }
        double t1 = n > 40000 ? tone(pcm + 8000, 16000, 440) : 0, t2 = n > 40000 ? tone(pcm + n - 20000, 16000, 1000) : 0;
        char what[400];
        snprintf(what, sizeof what, "%s: %u played, %u concealed, %u too late, %u pauses; 440 Hz %.2f then 1000 Hz %.2f", q[c].what, frames, concealed, late, pauses, t1, t2);
        expect(frames == q[c].frames && concealed >= q[c].concealed && concealed <= q[c].concealed + q[c].more && late == q[c].late && pauses == q[c].pauses && t1 > 0.9 && t2 > 0.9, what);
    }
    /* word of an open view for hk3.so: at once, every 2 s, and once when the last closes */
    unsigned char w[8]; int ones = 0, zeros = 0;
    while (recv(sock, w, sizeof w, MSG_DONTWAIT) > 0) ;
    talk_view(0);
    for (int ms = 0; ms <= 5000; ms += 5) { fake_us += 5000; talk_view(1); }
    talk_view(0); talk_view(0);
    usleep(50000);
    for (ssize_t n; (n = recv(sock, w, sizeof w, MSG_DONTWAIT)) > 0; ) if (n == 2 && w[0] == 'T') { if (w[1]) ones++; else zeros++; }
    char views[120]; snprintf(views, sizeof views, "a view open for 5 s: hk3.so told %d times that it is open (at once, then every 2 s) and %d time that it closed", ones, zeros);
    expect(ones == 3 && zeros == 1, views);
    talk_set_clock(0);
    unlink(flag);
    printf(failures ? "%d failed\n" : "all passed\n", failures);
    return failures != 0;
}
