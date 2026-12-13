/* hk3tx: HomeKit live view over the multi-tier RTP transport, from the E30's own 4K H.265.
 *
 * hk3.so (inside homekit) forwards each Setup Endpoints and RTP Streaming Control write here
 * as one datagram on 127.0.0.1:5039. On start this sends channel 0's frames from the stream
 * buffer to the phone as RTP (RFC 7798) protected with AES_CM_128_HMAC_SHA1_80, from UDP port
 * 5040, with an RTCP sender report every half second on the same port (HomeKit muxes RTCP).
 * When the phone asks for audio and hk3.so offers the AAC-ELD tier (/tmp/hk3-eld), the AAC-ELD
 * frames in HomeKit's live buffer (0x5555888f) go to its audio port as RFC 3640, the way legacy
 * HomeKit carries them. It stops on a stop
 * command, a new session, or 15 s without RTCP from the phone.
 *
 *   hk3tx [--key 0x5555888d | --file RING] [--pts] [--no-rewind] [--base PORT] [--rate MBIT]
 *
 * RTP timestamps keep the frames' own spacing, held near the send clock (stamps.h), so that
 * a key frame's slow send does not show as a pause. --pts takes them from the frames' times
 * alone. --no-rewind waits for the next key frame instead of starting at the last one.
 * Sending is paced to 20 Mbit/s (--rate), so key frames and the start-up catch-up do not
 * arrive faster than Wi-Fi or the phone's socket can take them.
 * WebRTC is paced to 8 Mbit/s (--webrtc-rate) and asks hk3.so for key frames on 5045.
 * Ports are 5039, 5040, 5042 and 5045 unless --base moves them all. --probe SECS only reads the
 * buffer and reports its frame rate, bitrate and key-frame spacing. Messages from hk3.so:
 *   'S' video SSRC (4, LE) audio SSRC (4, LE) then the Setup Endpoints TLV
 *   'C' then the RTP Streaming Control TLV
 *   'R' pre-buffer ms (2, LE) generation (4, LE) starts a recording; 'K' and 'E' carry that generation
 *   'X' Home switch change: read the published route mask and closure counters
 *   'W' kind (1 solicit offer, 2 provide answer, 3 streaming control, 4 reoffer, 5 update session)
 *       then the WebRTC write's TLV; the reply datagram is the TLV the hub reads back (webrtc.c)
 * For a recording it prefixes init.mp4 and the numbered four-second fragments with its generation in /tmp/hk3rec
 * (--rec-dir), starting at a key frame the pre-buffer back: 4K H.265 as hvc1 and the AAC-ELD
 * frames, which hk3.so hands to the ADK in place of the vendor's. --rec-audio HEX:RATE:SAMPLES
 * sets the AudioSpecificConfig (default f8f03000:16000:480); --audio-file RING reads audio from a
 * file for tests. --rec-now SECS records for SECS seconds without hk3.so, for tests.
 * --dump N lists the next N entries of the video buffer. --key-test N [K|G] [0|1] asks hk3.so for a
 * key frame N times and reports how soon one came (stream 1 with --key 0x5555888e); --snap-ask has
 * hk3.so ask the camera app for a snapshot, as Home does for a tile. Once a minute the code that
 * the camera app and homekit have in use is locked in memory (--no-pin leaves it; --pin FILE...
 * locks all the code of the files named and stays, for trials). --prebuffer MS (default 4000, 0 off) keeps
 * that much video in memory (up to 5 MB) so a recording can start before the motion. It writes
 * wlan0's address to /tmp/hk3/ip (--ip-file, empty to stop) for hk3.so's Setup Endpoints answer.
 * Through the hub the camera's sound goes out as Opus, made from the same AAC-ELD frames (sound.c);
 * --sound-probe SECS only makes it for that long and reports what it costs, --sound-coder
 * speech|general N picks Opus's coder and its complexity, and /tmp/hk3-wr-no-sound leaves the silence.
 * The AAC work is FDK-AAC's (aac.c): from a libfdk linked in, or, in a build with HK3_FDK_HELPER,
 * done by hk3fdk beside this program (--fdk PATH) with the camera's own library. --aac-probe tries
 * each of the four AAC jobs on a tone and says how they went.
 * On the direct route the phone's microphone comes to the audio port as SRTP and RFC 3640; its
 * AAC-ELD units go to talk.c too.
 * A remote viewer's microphone is decoded (talk.c) and logged as levels; --talk-pcm FILE writes the
 * PCM there, for tests. It goes to the speaker only in a build with HK3_TALK_PLAY, and then only
 * while /tmp/hk3-talk-play (--talk-play-flag) exists; --talk-codec lc|eld names the camera app's
 * decoder instead of asking the app (tests). --talk-probe prints which decoder the app has selected. */
#include <arpa/inet.h>
#include <dirent.h>
#include <errno.h>
#include <math.h>
#include <netinet/in.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdlib.h>
#include <net/if.h>
#include <sys/ioctl.h>
#include <sys/file.h>
#include <sys/socket.h>
#include <sys/time.h>
#include "media_clock.h"
#include <sys/un.h>
#include <time.h>
#include <unistd.h>
#include "../rtsp/ring.h"
#include "srtp.h"
#include "stamps.h"
#include "switches.h"
#include "fmp4.h"
#include "webrtc.h"
#include "talk.h"
#include "sound.h"
#include "aac.h"
#include <sys/resource.h>

#define RTP_MAX 1190                    /* as Scrypted: 1200 bytes on the wire with the tag */
#define PAYLOAD_TYPE 99
#define AUDIO_PAYLOAD_TYPE 110
#define ELD_SWITCH "/tmp/hk3-eld"
#define SR_MS 500
#define SOUND_VOIP 0                    /* the camera's sound for the hub route: Opus's general coder, */
#define SOUND_COMPLEXITY 3              /* and how hard it works (0 to 10) */
#define QUIET_MS 15000
#define SETUP_MS 60000
#define STATS_MS 5000
#define BURST_US 5000                   /* pacing credit: a few packets back to back */
#define TRIAL_RATE "/tmp/hk3-rate"      /* trial switches, read when a live view starts: Mbit/s on the direct route, */
#define TRIAL_BURST "/tmp/hk3-burst"    /* ms of pacing credit, */
#define TRIAL_NICE "/tmp/hk3-nice"      /* and the sender's nice value */
#define SEND_NICE -15                   /* at nice 0 a 4K key frame took 250-900 ms to send, at -15 190-290 */

static int control_fd, video_fd, audio_fd, use_pts, rewind_on_start = 1;
static uint64_t audio_floor;
static unsigned rate_mbit = 20, webrtc_mbit = 8, start_rate;
static uint64_t pace_us, burst_us = BURST_US;
static struct {                         /* how the sending went, for the five-second line */
    uint64_t frame_us, key_us, sleep_us, pass_us, sent_us;  /* longest frame, longest key frame, longest sleep, longest pass without sending */
    unsigned key_kib, key_sleeps, sleeps;
} st;
static long trial_value(const char *path, long def);
static uint64_t last_send_end;          /* when the loop last finished sending, for the longest pass without */
static struct ring video_ring, wr_ring;    /* WebRTC reads the same buffer with its own cursor */
static volatile sig_atomic_t stopping;

static void say(const char *fmt, ...)
{
    if (lseek(STDERR_FILENO, 0, SEEK_CUR) > 262144) {
        if (!ftruncate(STDERR_FILENO, 0)) lseek(STDERR_FILENO, 0, SEEK_SET);
    }
    fprintf(stderr, "%lus ", (unsigned long)(now_us() / 1000000));
    va_list ap; va_start(ap, fmt); vfprintf(stderr, fmt, ap); va_end(ap);
    fputc('\n', stderr); fflush(stderr);
}

static void put32(uint8_t *p, uint32_t v) { p[0] = v >> 24; p[1] = v >> 16; p[2] = v >> 8; p[3] = v; }
static uint32_t le16(const uint8_t *p) { return p[0] | p[1] << 8; }
static uint32_t le32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }

/* The value of the first item of type t, or NULL. */
static const uint8_t *tlv(const uint8_t *b, uint32_t n, uint8_t t, uint32_t *len)
{
    for (uint32_t i = 0; i + 2 <= n && i + 2 + b[i + 1] <= n; i += 2 + b[i + 1])
        if (b[i] == t) { *len = b[i + 1]; return b + i + 2; }
    return NULL;
}

/* ---- the session ---- */
struct stream {                         /* one RTP stream to the phone, with its own keys and RTCP */
    int fd; struct sockaddr_in to; struct srtp *srtp;
    uint32_t ssrc, packets, octets, last_ts; uint16_t seq; uint8_t pt;
    uint64_t ntp_last; unsigned bytes, errors, rx, rx_bad, rx_types[8];
};
static struct {
    int ready, playing, need_key, have_clock, audio_on;
    uint8_t id[16];
    struct stream v, a;
    uint32_t ts_base, ticks, audio_base, ahead, behind;         /* ahead, behind: how far a stamp may leave the clock */
    uint64_t setup_us, start_us, last_rx_us, last_sr_us, last_stats_us, clock_us, audio_pts0, last_pts;
    unsigned frames, audio_frames, skipped, late_ms;            /* late_ms: the furthest a frame was stamped behind the clock */
    struct viewer_reports seen;
    unsigned voice_units, voice_bad;   /* the phone's microphone */
} ss;
static struct direct_keys video_keys, audio_keys;
static struct ring audio_ring, wr_aring;
static int have_audio_ring, sounding;
static uint8_t *sound_frame;
static int sound_voip = SOUND_VOIP, sound_complexity = SOUND_COMPLEXITY;

static uint64_t ntp_now(void)
{
    struct timeval tv; gettimeofday(&tv, 0);
    return (uint64_t)(tv.tv_sec + 2208988800u) << 32 | (uint64_t)tv.tv_usec * 4294967296ull / 1000000;
}

static void stop(const char *why)
{
    if (ss.playing) {
        double secs = (now_us() - ss.start_us) / 1e6;
        say("stopped (%s) after %.1f s: %u frames, %u packets, %.0f kbit/s, %u audio frames, %u send errors, RTCP from the phone %u video %u audio (%u not ours)",
            why, secs, ss.frames, ss.v.packets, secs > 0 ? (ss.v.bytes + ss.a.bytes) * 8 / secs / 1000 : 0, ss.audio_frames,
            ss.v.errors + ss.a.errors, ss.v.rx, ss.a.rx, ss.v.rx_bad + ss.a.rx_bad);
    } else if (ss.ready) say("session dropped before it started (%s)", why);
    if (ss.voice_units || ss.voice_bad) {
        say("the phone's microphone: %u AAC-ELD units handed on, %u packets not opened or not understood", ss.voice_units, ss.voice_bad);
        talk_eld(TALK_DIRECT, 0, 0);
        ss.voice_units = ss.voice_bad = 0;
    }
    ss.ready = ss.playing = 0;
}

/* SRTP parameters {1 suite, 2 key, 3 salt}; only AES_CM_128_HMAC_SHA1_80 (suite 0). */
static int srtp_params(const uint8_t *b, uint32_t n, struct direct_keys *keys)
{
    uint32_t l, kl = 0, sl = 0;
    const uint8_t *suite = b ? tlv(b, n, 1, &l) : 0, *key = b ? tlv(b, n, 2, &kl) : 0, *salt = b ? tlv(b, n, 3, &sl) : 0;
    if (!suite || l != 1 || *suite != 0 || !key || kl != 16 || !salt || sl != 14) return -1;
    direct_rekey(keys, key, salt);
    return 0;
}

static void setup(const uint8_t *m, uint32_t n)
{
    uint32_t len, l2, vl = 0, al = 0;
    const uint8_t *id = tlv(m + 9, n - 9, 1, &len), *addr, *v;
    if (!id || len != 16) { say("setup without a session ID"); return; }
    if (ss.playing) stop("a new session");
    memset(&ss, 0, sizeof ss);
    memcpy(ss.id, id, 16);
    ss.v.ssrc = le32(m + 1); ss.a.ssrc = le32(m + 5);
    ss.v.fd = video_fd; ss.a.fd = audio_fd; ss.v.pt = PAYLOAD_TYPE; ss.a.pt = AUDIO_PAYLOAD_TYPE;
    if (!(addr = tlv(m + 9, n - 9, 3, &len))) { say("setup without a controller address"); return; }
    char ip[48] = "";
    if ((v = tlv(addr, len, 2, &l2)) && l2 < sizeof ip) memcpy(ip, v, l2);
    uint32_t ver, vp, ap;
    const uint8_t *version = tlv(addr, len, 1, &ver), *vport = tlv(addr, len, 3, &vp), *aport = tlv(addr, len, 4, &ap);
    if (!version || ver != 1 || *version != 0 || !vport || vp != 2 || !aport || ap != 2 || inet_pton(AF_INET, ip, &ss.v.to.sin_addr) != 1) { say("setup: not an IPv4 controller address"); return; }
    ss.v.to.sin_family = AF_INET; ss.v.to.sin_port = htons(le16(vport));
    ss.a.to = ss.v.to; ss.a.to.sin_port = htons(le16(aport));
    const uint8_t *vs = tlv(m + 9, n - 9, 4, &vl), *as = tlv(m + 9, n - 9, 5, &al);
    if (srtp_params(vs, vl, &video_keys) || srtp_params(as, al, &audio_keys)) { say("setup: SRTP is not AES_CM_128_HMAC_SHA1_80"); return; }
    ss.v.srtp = &video_keys.ctx; ss.a.srtp = &audio_keys.ctx;
    uint64_t t = now_us();
    ss.v.seq = (uint16_t)(t * 2654435761u >> 7); ss.a.seq = (uint16_t)(t * 40503u >> 5);
    ss.ts_base = (uint32_t)(t * 40503u); ss.audio_base = (uint32_t)(t * 2654435761u);
    ss.setup_us = t;
    ss.ready = 1;
    say("setup: session %02x%02x..., phone ports %u and %u, our SSRCs %08x and %08x", id[0], id[1], le16(vport), le16(aport), ss.v.ssrc, ss.a.ssrc);
}

static uint64_t seek_key(struct ring *r, uint64_t before);
/* Point the reader at the newest key frame still whole in the ring, so the picture starts at once.
 * Through the chain from the newest entry: an index slot from an earlier lap can look young by its
 * offset alone while its bytes have been overwritten. */
static int rewind_to_key(struct ring *r) { return seek_key(r, UINT64_MAX) == UINT64_MAX ? -1 : 0; }

static void control(const uint8_t *m, uint32_t n)
{
    uint32_t len;
    const uint8_t *id = tlv(m + 1, n - 1, 1, &len), *cmd, *tier, *audio_tier;
    if (!id || len != 16) { say("control without a session ID"); return; }
    uint32_t cl, vl, al;
    cmd = tlv(m + 1, n - 1, 2, &cl); tier = tlv(m + 1, n - 1, 3, &vl); audio_tier = tlv(m + 1, n - 1, 5, &al);
    if (!cmd || cl != 1 || (tier && vl != 1) || (audio_tier && al != 1)) return;
    int command = *cmd;
    if (!ss.ready || memcmp(id, ss.id, 16)) { say("control %d for a session we do not have", command); return; }
    if (command != 2) { stop("stop command"); return; }
    say("start: video tier %d, audio tier %d", tier ? *tier : -1, audio_tier ? *audio_tier : -1);
    if (ss.playing) return;                                  /* a tier change: keep going */
    /* Only when hk3.so offers the AAC-ELD tier; with the Opus tier there is nothing to send yet. */
    if (audio_tier && have_audio_ring && !access(ELD_SWITCH, F_OK)) { ss.audio_on = 1; resync(&audio_ring); }
    ss.playing = 1; ss.start_us = ss.last_rx_us = ss.last_stats_us = now_us();
    int old = stamps_old();
    ss.ahead = old ? 0 : STAMP_AHEAD; ss.behind = old ? 0 : STAMP_BEHIND;
    if (old) say("frames stamped by the send clock (%s)", STAMP_OLD);
    if (!start_rate) start_rate = rate_mbit;
    long r = trial_value(TRIAL_RATE, start_rate), b = trial_value(TRIAL_BURST, BURST_US / 1000), nv = trial_value(TRIAL_NICE, SEND_NICE);
    rate_mbit = r >= 4 && r <= 200 ? (unsigned)r : start_rate;
    burst_us = b >= 1 && b <= 100 ? (uint64_t)b * 1000 : BURST_US;
    if (nv >= -15 && nv <= 0) setpriority(PRIO_PROCESS, 0, (int)nv);
    say("sending paced to %u Mbit/s with %llu ms of credit, nice %d (asked %ld)", rate_mbit, (unsigned long long)(burst_us / 1000), getpriority(PRIO_PROCESS, 0), nv);
    memset(&st, 0, sizeof st); last_send_end = 0;
    if (rewind_on_start && !rewind_to_key(&video_ring)) say("starting at the last key frame");
    else { resync(&video_ring); ss.need_key = 1; say("waiting for the next key frame"); }
}

/* ---- RTP ---- */
struct nal { const uint8_t *p; uint32_t len; };

static int split_nals(const uint8_t *b, uint32_t n, struct nal *out, int max)
{
    int count = 0, open = 0;
    uint32_t i = 0, start = 0;
    while (i + 3 <= n) {
        if (b[i] == 0 && b[i + 1] == 0 && b[i + 2] == 1) {
            if (open && count < max) {
                uint32_t end = i;
                while (end > start && b[end - 1] == 0) end--;
                out[count].p = b + start; out[count++].len = end - start;
            }
            start = i + 3; open = 1; i += 3;
        } else i++;
    }
    if (open && count < max && n > start) { out[count].p = b + start; out[count++].len = n - start; }
    return count;
}

static void pace(uint32_t bytes)
{
    uint64_t now = now_us();
    if (pace_us + burst_us < now) pace_us = now - burst_us;
    pace_us += (uint64_t)bytes * 8 / rate_mbit;
    if (pace_us > now) {
        usleep((useconds_t)(pace_us - now));
        uint64_t slept = now_us() - now;
        st.sleeps++; if (slept > st.sleep_us) st.sleep_us = slept;
    }
}

/* A whole number from a trial switch file, or def when there is none. */
static long trial_value(const char *path, long def)
{
    char b[24] = ""; FILE *f = fopen(path, "r");
    if (!f) return def;
    int ok = fgets(b, sizeof b, f) != NULL; fclose(f);
    char *end; long v = strtol(b, &end, 10);
    return ok && end != b ? v : def;
}

static void send_rtp(struct stream *st, uint32_t ts, int marker, const uint8_t *hdr, uint32_t hl, const uint8_t *payload, uint32_t len)
{
    uint8_t p[RTP_MAX + 16];
    p[0] = 0x80; p[1] = st->pt | (marker ? 0x80 : 0);
    p[2] = st->seq >> 8; p[3] = (uint8_t)st->seq; st->seq++;
    put32(p + 4, ts); put32(p + 8, st->ssrc);
    memcpy(p + 12, hdr, hl); memcpy(p + 12 + hl, payload, len);
    uint32_t n = srtp_protect(st->srtp, p, 12 + hl + len);
    pace(n);
    if (sendto(st->fd, p, n, 0, (struct sockaddr *)&st->to, sizeof st->to) < 0) st->errors++;
    st->packets++; st->octets += hl + len; st->bytes += n;
}

static void send_nal(const struct nal *n, uint32_t ts, int last)
{
    const uint32_t room = RTP_MAX - 12;
    if (n->len <= room) { send_rtp(&ss.v, ts, last, 0, 0, n->p, n->len); return; }
    uint8_t h[3] = { (uint8_t)((n->p[0] & 0x81) | 49 << 1), n->p[1], 0 };
    for (uint32_t off = 2, left = n->len - 2; left; ) {
        uint32_t chunk = left > room - 3 ? room - 3 : left;
        int end = chunk == left;
        h[2] = (off == 2 ? 0x80 : 0) | (end ? 0x40 : 0) | ((n->p[0] >> 1) & 0x3f);
        send_rtp(&ss.v, ts, last && end, h, 3, n->p + off, chunk);
        off += chunk; left -= chunk;
    }
}

static uint32_t frame_ts(uint64_t pts)
{
    if (use_pts) return (uint32_t)(pts * 90);
    uint64_t now = now_us();
    if (!ss.have_clock) { ss.have_clock = 1; ss.clock_us = now; ss.ticks = 0; }
    else {
        uint32_t wall = (uint32_t)((now - ss.clock_us) * 9 / 100);
        ss.ticks = stamp_next(ss.ticks, ss.last_pts, pts, wall, ss.ahead, ss.behind);
        if ((int32_t)(wall - ss.ticks) > (int32_t)(ss.late_ms * 90)) ss.late_ms = (wall - ss.ticks) / 90;
    }
    ss.last_pts = pts;
    return ss.ts_base + ss.ticks;
}

static void send_frame(uint32_t len, uint64_t pts)
{
    static struct nal nals[64];
    int count = split_nals(frame, len, nals, 64);
    if (!count) return;
    if (ss.need_key) {
        int key = 0;
        for (int i = 0; i < count; i++) { int t = (nals[i].p[0] >> 1) & 0x3f; if (t >= 16 && t <= 21) key = 1; }
        if (!key) { ss.skipped++; return; }
        ss.need_key = 0;
    }
    uint32_t ts = frame_ts(pts);
    uint64_t t0 = now_us(); unsigned sleeps0 = st.sleeps; int key = 0;
    for (int i = 0; i < count; i++) { int t = (nals[i].p[0] >> 1) & 0x3f; if (t >= 16 && t <= 21) key = 1; }
    for (int i = 0; i < count; i++) if (nals[i].len >= 2) send_nal(&nals[i], ts, i == count - 1);
    uint64_t took = now_us() - t0;
    st.sent_us += took;
    if (took > st.frame_us) st.frame_us = took;
    if (key && took > st.key_us) { st.key_us = took; st.key_kib = len / 1024; st.key_sleeps = st.sleeps - sleeps0; }
    ss.v.last_ts = ts; ss.v.ntp_last = ntp_now(); ss.frames++;
}

/* One AAC-ELD frame (480 samples at 16 kHz) as RFC 3640 with one AU header, like legacy HomeKit. */
static void send_audio(uint32_t len, uint64_t pts)
{
    if (len + 4 > RTP_MAX - 12) return;
    if (!ss.audio_frames++) ss.audio_pts0 = pts;
    uint32_t ts = ss.audio_base + (uint32_t)((pts - ss.audio_pts0) * 16);
    uint8_t au[4] = { 0, 16, (uint8_t)(len >> 5), (uint8_t)(len << 3) };
    send_rtp(&ss.a, ts, 1, au, 4, frame, len);
    ss.a.last_ts = ts; ss.a.ntp_last = ntp_now();
}

static void send_sr(struct stream *st)
{
    if (!st->ntp_last) return;
    uint8_t p[28 + 16] = { 0x80, 200, 0, 6 };
    uint64_t ntp = st->ntp_last; uint32_t ts = st->last_ts;
    if (st == &ss.v && ss.behind && !use_pts) {             /* a late frame's stamp is not the time it left */
        ntp = ntp_now(); ts = ss.ts_base + (uint32_t)((now_us() - ss.clock_us) * 9 / 100);
    }
    put32(p + 4, st->ssrc); put32(p + 8, (uint32_t)(ntp >> 32)); put32(p + 12, (uint32_t)ntp);
    put32(p + 16, ts); put32(p + 20, st->packets); put32(p + 24, st->octets);
    uint32_t n = srtcp_protect(st->srtp, p, 28);
    if (sendto(st->fd, p, n, 0, (struct sockaddr *)&st->to, sizeof st->to) < 0) st->errors++;
}

/* The phone's microphone on the direct route: SRTP under the session's audio keys, then RFC 3640
 * as legacy HomeKit carries AAC-ELD, a 16-bit count of header bits, a size for each access unit
 * (13 bits and a 3-bit index) and the units. Each goes to talk.c. */
static void phone_voice(uint8_t *b, uint32_t n)
{
    if (n < 12 || (b[0] & 0xc0) != 0x80) { ss.a.rx_bad++; return; }
    uint32_t len = srtp_unprotect(ss.a.srtp, b, n), hl = 12 + 4 * (b[0] & 15u);
    if (!len) { ss.voice_bad++; return; }
    if ((b[0] & 0x10) && hl + 4 <= len) hl += 4 + 4 * ((uint32_t)b[hl + 2] << 8 | b[hl + 3]);
    if (len < hl + 4) { ss.voice_bad++; return; }
    const uint8_t *p = b + hl;
    uint32_t pl = len - hl, count = ((uint32_t)p[0] << 8 | p[1]) / 16, at = 2 + 2 * count;
    if (!count || at > pl) { ss.voice_bad++; return; }
    for (uint32_t i = 0; i < count; i++) {
        uint32_t size = ((uint32_t)p[2 + 2 * i] << 8 | p[3 + 2 * i]) >> 3;
        if (!size || at + size > pl) { ss.voice_bad++; return; }
        if (!ss.voice_units++) say("the phone's microphone: first AAC-ELD unit, %u bytes", size);
        talk_eld(TALK_DIRECT, p + at, size);
        at += size;
    }
}

static void from_phone(int fd)
{
    uint8_t b[2048];
    ssize_t n;
    struct stream *st = fd == audio_fd ? &ss.a : &ss.v;
    while ((n = recv(fd, b, sizeof b, MSG_DONTWAIT)) > 0) {
        st->rx++;
        int rtcp = rtp_kind(b, (uint32_t)n);
        if (rtcp < 0) { st->rx_bad++; continue; }
        if (st == &ss.a && ss.ready && !rtcp) { phone_voice(b, (uint32_t)n); continue; }
        uint32_t len = ss.ready && rtcp ? srtcp_unprotect(st->srtp, b, (uint32_t)n) : 0;
        if (!len) { st->rx_bad++; continue; }
        ss.last_rx_us = now_us();
        if (st == &ss.v) viewer_rtcp(&ss.seen, b, len, 90000);
        for (uint32_t i = 0; i + 4 <= len; i += 4 * (((uint32_t)b[i + 2] << 8 | b[i + 3]) + 1)) {
            if (b[i + 1] >= 200 && b[i + 1] <= 207) {
                if (!st->rx_types[b[i + 1] - 200]++ && b[i + 1] != 201)
                    say("first %s RTCP type %u from the phone (format %u)", st == &ss.a ? "audio" : "video", b[i + 1], b[i] & 31);
            }
        }
    }
}

static void stats(void)
{
    uint64_t now = now_us();
    if (now - ss.last_stats_us < STATS_MS * 1000ull) return;
    double secs = (now - ss.start_us) / 1e6;
    say("%.0f s: %u frames, %.0f kbit/s, %u audio frames, %u send errors, video RTCP RR %u BYE %u RTPFB %u PSFB %u, audio RTCP RR %u, %u not ours, resyncs %u/%u",
        secs, ss.frames, secs > 0 ? (ss.v.bytes + ss.a.bytes) * 8 / secs / 1000 : 0, ss.audio_frames, ss.v.errors + ss.a.errors,
        ss.v.rx_types[1], ss.v.rx_types[3], ss.v.rx_types[5], ss.v.rx_types[6], ss.a.rx_types[1], ss.v.rx_bad + ss.a.rx_bad,
        video_ring.resyncs, audio_ring.resyncs);
    say("%.0f s: the phone reports %u%% lost at worst, %u packets lost in all, jitter %u ms; it asks for %u kbit/s at most (lowest %u), "
        "for %u packets again in %u requests, for a key frame %u times (PLI) and %u (FIR); frames stamped up to %u ms behind the clock",
        secs, ss.seen.lost_worst, ss.seen.lost_total, ss.seen.jitter_ms, ss.seen.ask_kbit, ss.seen.ask_kbit_min,
        ss.seen.nack_packets, ss.seen.nacks, ss.seen.pli, ss.seen.fir, ss.late_ms);
    say("%.0f s: longest key frame %u KiB took %llu ms with %u sleeps; longest frame %llu ms; longest sleep %llu ms (%u in all); "
        "longest pass of the loop without sending %llu ms; %.0f%% of the time spent sending",
        secs, st.key_kib, (unsigned long long)(st.key_us / 1000), st.key_sleeps, (unsigned long long)(st.frame_us / 1000),
        (unsigned long long)(st.sleep_us / 1000), st.sleeps, (unsigned long long)(st.pass_us / 1000), st.sent_us / 10.0 / STATS_MS);
    ss.seen.lost_worst = 0; ss.late_ms = 0; memset(&st, 0, sizeof st);
    ss.last_stats_us = now;
}

/* ---- recording: fragmented MP4 for HomeKit Secure Video, which hk3.so hands to the ADK ---- */
#define REC_QUIET_MS 20000
#define REC_MAX_MS 300000
#define REC_GOP_MAX (3u << 20)
#define REC_AUDIO_MAX (64u << 10)
#define REC_SAMPLES 512
#define REC_BACKLOG 6                   /* fragments not yet read by hk3.so before giving up */
static uint32_t generation;
static const char *rec_dir = "/tmp/hk3rec";
static uint8_t rec_asc[8] = { 0xf8, 0xf0, 0x30, 0x00 };    /* AAC-ELD, 16 kHz, mono, 480-sample frames */
static uint32_t rec_asc_len = 4, rec_rate = 16000, rec_spf = 480;
static struct {
    int on, have_init, have_a, overflow, from_store, dirfd;
    uint64_t cursor;                    /* next frame number in the store */
    uint32_t nfrag, gop_len, nv, na, alen;
    uint64_t start_us, keep_us, key_pts;
    int64_t clock_ms;                   /* wall clock in ms minus video buffer time */
    int64_t audio_ahead;                /* audio buffer time minus video buffer time, at the start */
    struct ring v, a;
    struct fmp4 m;
    uint64_t last_key; unsigned short_gops;
    uint8_t *gop, *abuf;
    struct fmp4_sample vs[REC_SAMPLES], as[REC_SAMPLES];
    uint64_t vpts[REC_SAMPLES], apts[REC_SAMPLES];
    uint32_t aoff[REC_SAMPLES], alens[REC_SAMPLES];
} rec;

static uint64_t rec_cursor(void) { return rec.on && rec.from_store ? rec.cursor + 1 : 0; }   /* 0: none */

static void rec_path(char *out, size_t n, uint32_t k, const char *ext)
{
    if (k) snprintf(out, n, "%s/%08x-%u.%s", rec_dir, generation, k, ext); else snprintf(out, n, "%s/%08x-init.%s", rec_dir, generation, ext);
}

/* Remove only recording objects, including unfinished writes and names from the previous image. */
static void rec_cleanup(void)
{
    DIR *d = opendir(rec_dir);
    if (!d) return;
    if (flock(dirfd(d), LOCK_EX | LOCK_NB)) { closedir(d); return; }
    struct dirent *entry;
    while ((entry = readdir(d))) {
        const char *n = entry->d_name;
        if (strspn(n, "0123456789abcdef") == 8 && n[8] == '-') n += 9;
        size_t digits = strspn(n, "0123456789");
        if (strcmp(n, "init.mp4") && strcmp(n, "init.tmp") &&
            !(digits && (!strcmp(n + digits, ".m4s") || !strcmp(n + digits, ".tmp")))) continue;
        unlinkat(dirfd(d), entry->d_name, 0);
    }
    closedir(d);
}

/* The entries that really are the recent past: from the newest one (it ends at the write offset)
 * back through the index while each entry ends where the next begins, up to 11/16 of the ring, so
 * next_frame (which gives up beyond 3/4) can catch up. An index slot from an earlier lap can look
 * young by its offset alone while its bytes have been overwritten; the chain leaves those out.
 * Fills chain[] newest first and returns how many. */
static uint32_t recent(const struct ring *r, uint32_t *chain, uint32_t max)
{
    uint32_t head = ring_head(r), newest = r->entries, n = 0, total = 0;
    uint64_t best = 0;
    for (uint32_t i = 0; i < r->entries; i++) {
        const uint8_t *e = entry(r, i);
        uint32_t len = rd32(e), off = rd32(e + 4);
        uint64_t pts = rd32(e + 40) | (uint64_t)rd32(e + 44) << 32;
        if (len && len < r->ring_size && (off + len) % r->ring_size == head && (newest == r->entries || pts >= best)) { newest = i; best = pts; }
    }
    if (newest == r->entries) return 0;
    for (uint32_t i = newest; n < max; ) {
        const uint8_t *e = entry(r, i);
        uint32_t len = rd32(e);
        if (!len || total + len > r->ring_size / 16 * 11) break;
        total += len; chain[n++] = i;
        uint32_t j = (i + r->entries - 1) % r->entries;
        const uint8_t *p = entry(r, j);
        if (!rd32(p) || (rd32(p + 4) + rd32(p)) % r->ring_size != rd32(e + 4)) break;
        i = j;
    }
    return n;
}
static uint32_t entry_type(const struct ring *r, uint32_t i) { return rd32(entry(r, i) + 8); }
static uint64_t entry_pts(const struct ring *r, uint32_t i) { const uint8_t *e = entry(r, i); return rd32(e + 40) | (uint64_t)rd32(e + 44) << 32; }

/* Point the reader at entry i. */
static void ring_at(struct ring *r, uint32_t i)
{
    r->idx = i; r->expect = rd32(entry(r, i) + 4); r->synced = 1; r->copy_failures = r->stalls = 0;
}

static struct routes routes;
static uint64_t first_key;       /* earliest video PTS observed at a key after enabling */
static int waiting_key;
static int pending_rec;
static unsigned pending_ms;
static uint64_t pending_keep;

static uint32_t chain[4096];

/* The newest key frame at or before `before`, else the oldest one in reach; returns its time, or UINT64_MAX. */
static uint64_t seek_key(struct ring *r, uint64_t before)
{
    if (waiting_key) return UINT64_MAX;
    uint32_t n = recent(r, chain, 4096), oldest = r->entries;
    for (uint32_t k = 0; k < n; k++) {
        if (entry_pts(r, chain[k]) < first_key || entry_type(r, chain[k]) != 1) continue;
        if (entry_pts(r, chain[k]) <= before) { ring_at(r, chain[k]); return entry_pts(r, chain[k]); }
        oldest = chain[k];
    }
    if (oldest == r->entries) return UINT64_MAX;
    ring_at(r, oldest);
    return entry_pts(r, oldest);
}

/* The oldest entry of `want` at or after `from` in reach; the newest frame if none. */
static void seek_from(struct ring *r, uint32_t want, uint64_t from)
{
    if (from < audio_floor) from = audio_floor;
    uint32_t n = recent(r, chain, 4096), best = r->entries;
    for (uint32_t k = 0; k < n; k++)
        if (entry_type(r, chain[k]) == want && entry_pts(r, chain[k]) >= from) best = chain[k];
    if (best == r->entries) resync(r); else ring_at(r, best);
}

/* The time of the newest entry that is video (want 0) or of type want. Video and audio entries
 * keep separate clocks (the app's audio runs some 19 s behind its video), so they are never mixed. */
static uint64_t newest_pts(const struct ring *r, uint32_t want)
{
    uint32_t n = recent(r, chain, 4096);
    for (uint32_t k = 0; k < n; k++) {
        uint32_t t = entry_type(r, chain[k]);
        if (want ? t == want : IS_VIDEO(t)) return entry_pts(r, chain[k]);
    }
    return 0;
}

/* ---- pre-buffer: recent video kept in memory, so a recording can start 4 s before the motion ---- */
/* The camera's 4K buffer is 2 MB, about 5 s, and its key frames can be 4 s apart, so it alone
 * cannot reach back 4 s from a key frame. This keeps every frame from the newest key frame at least
 * prebuffer_ms old, up to PB_CAP bytes; frames may wrap in the byte ring. */
#define PB_CAP (5u << 20)
#define PB_FRAMES 1024
static unsigned prebuffer_ms = 4000;
static struct {
    int on;
    struct ring v;
    uint8_t *buf;
    uint32_t head, used;
    struct { uint32_t off, len; uint64_t pts; uint8_t key; } f[PB_FRAMES];
    uint64_t first, end;                /* frame numbers kept: first up to (not including) end */
} pb;
static uint64_t rec_cursor(void);

static void pb_drop(void) { pb.used -= pb.f[pb.first % PB_FRAMES].len; pb.first++; }

static void pb_add(const uint8_t *p, uint32_t len, uint64_t pts, int key)
{
    if (len > PB_CAP / 2) return;
    while (pb.end > pb.first && (pb.used + len > PB_CAP || pb.end - pb.first >= PB_FRAMES)) pb_drop();
    uint32_t first = PB_CAP - pb.head < len ? PB_CAP - pb.head : len;
    memcpy(pb.buf + pb.head, p, first); memcpy(pb.buf, p + first, len - first);
    pb.f[pb.end % PB_FRAMES].off = pb.head; pb.f[pb.end % PB_FRAMES].len = len;
    pb.f[pb.end % PB_FRAMES].pts = pts; pb.f[pb.end % PB_FRAMES].key = (uint8_t)key;
    pb.end++; pb.head = (pb.head + len) % PB_CAP; pb.used += len;
    /* drop what no recording can want: frames before the newest key frame old enough, and not
     * before where a recording is reading */
    uint64_t keep = pb.first;
    for (uint64_t k = pb.first; k < pb.end; k++)
        if (pb.f[k % PB_FRAMES].key && pb.f[k % PB_FRAMES].pts + prebuffer_ms <= pts) keep = k;
    uint64_t c = rec_cursor();
    if (c && c - 1 < keep) keep = c - 1;
    while (pb.first < keep) pb_drop();
}

/* Copies frame n out of the store into `frame`; returns its length. */
static uint32_t pb_get(uint64_t n, uint64_t *pts, int *key)
{
    uint32_t off = pb.f[n % PB_FRAMES].off, len = pb.f[n % PB_FRAMES].len, first = PB_CAP - off < len ? PB_CAP - off : len;
    memcpy(frame, pb.buf + off, first); memcpy(frame + first, pb.buf, len - first);
    *pts = pb.f[n % PB_FRAMES].pts; *key = pb.f[n % PB_FRAMES].key;
    return len;
}

static void pb_start(void)
{
    pb.v = video_ring; resync(&pb.v);
    pb.on = prebuffer_ms && (pb.buf = malloc(PB_CAP));
}

static void pb_poll(void)
{
    uint32_t type, len; uint64_t pts;
    if (!(routes.mask & CAMERA)) return;
    while ((pb.on || waiting_key) && (len = next_frame(&pb.v, &type, &pts))) {
        if (waiting_key) {
            if (type != 1) continue;
            first_key = pts; waiting_key = 0;
            if (have_audio_ring) {
                resync(&audio_ring); resync(&wr_aring);
            }
        }
        if (pb.on && IS_VIDEO(type)) pb_add(frame, len, pts, type == 1);
    }
}

static void rec_stop(const char *why)
{
    pending_rec = 0;
    if (!rec.on) return;
    char p[256];
    for (uint32_t k = 0; k <= rec.nfrag + 1; k++) {
        rec_path(p, sizeof p, k, k ? "m4s" : "mp4"); unlink(p);
        rec_path(p, sizeof p, k, "tmp"); unlink(p);
    }
    say("recording stopped (%s) after %.1f s: %u fragments", why, (now_us() - rec.start_us) / 1e6, rec.nfrag);
    close(rec.dirfd); free(rec.gop); free(rec.abuf);
    memset(&rec, 0, sizeof rec);
}

static void rec_start(unsigned prebuffer_ms)
{
    if (!(routes.mask & CAMERA)) return;
    if (waiting_key) { pending_rec = 1; pending_ms = prebuffer_ms; pending_keep = now_us(); return; }
    if (rec.on) { rec.keep_us = now_us(); return; }
    memset(&rec, 0, sizeof rec);
    mkdir(rec_dir, 0700);
    if (!(rec.gop = malloc(REC_GOP_MAX)) || !(rec.abuf = malloc(REC_AUDIO_MAX))) { say("recording: out of memory"); free(rec.gop); free(rec.abuf); return; }
    rec.v = video_ring;
    uint64_t newest = 0, best = 0, oldest = 0;
    if (pb.on && pb.end > pb.first) {
        newest = pb.f[(pb.end - 1) % PB_FRAMES].pts;
        for (uint64_t k = pb.first; k < pb.end; k++) {
            if (!pb.f[k % PB_FRAMES].key) continue;
            if (!oldest) oldest = k + 1;
            if (pb.f[k % PB_FRAMES].pts + prebuffer_ms <= newest) best = k + 1;
        }
        if (best || oldest) { rec.from_store = 1; rec.cursor = (best ? best : oldest) - 1; rec.key_pts = pb.f[rec.cursor % PB_FRAMES].pts; }
    }
    if (!rec.from_store) {
        newest = newest_pts(&rec.v, 0);
        rec.key_pts = seek_key(&rec.v, newest > prebuffer_ms ? newest - prebuffer_ms : 0);
    }
    if (rec.key_pts == UINT64_MAX) {
        free(rec.gop); free(rec.abuf);
        resync(&pb.v); waiting_key = pending_rec = 1; pending_ms = prebuffer_ms; pending_keep = now_us();
        return;
    }
    rec.clock_ms = (int64_t)(clock_us_at(CLOCK_REALTIME) / 1000) - (int64_t)newest;
    rec.have_a = have_audio_ring;
    if (rec.have_a) {
        rec.a = audio_ring;
        uint64_t audio_now = newest_pts(&rec.a, AUDIO_TYPE);
        rec.audio_ahead = audio_now ? (int64_t)audio_now - (int64_t)newest : 0;
        seek_from(&rec.a, AUDIO_TYPE, (uint64_t)((int64_t)rec.key_pts + rec.audio_ahead));
    }
    rec.dirfd = open(rec_dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (rec.dirfd < 0 || flock(rec.dirfd, LOCK_EX | LOCK_NB)) {
        if (rec.dirfd >= 0) close(rec.dirfd);
        free(rec.gop); free(rec.abuf); return;
    }
    rec.on = 1; rec.start_us = rec.keep_us = now_us();
    say("recording started %.1f s back (%s), audio %s (%+.1f s from the video's clock)", (newest - rec.key_pts) / 1000.0,
        rec.from_store ? "pre-buffer" : "stream buffer", rec.have_a ? "on" : "off", rec.audio_ahead / 1000.0);
}

static void apply_routes(struct routes next, int webrtc)
{
    unsigned closed = routes.mask & ~next.mask;
    for (unsigned i = 0; i < 3; i++)
        if (next.owner != routes.owner || next.closed[i] != routes.closed[i]) closed |= 1u << i;
    if ((closed & CAMERA) || ((routes.mask ^ next.mask) & CAMERA)) {
        rec_stop("camera switch"); pb.first = pb.end; pb.used = 0;
        resync(&wr_ring); resync(&video_ring);
        resync(&pb.v); waiting_key = 1;
        audio_floor = 0;
        if (have_audio_ring) {
            for (unsigned i = 0; i < audio_ring.entries; i++)
                if (entry_type(&audio_ring, i) == AUDIO_TYPE && entry_pts(&audio_ring, i) >= audio_floor)
                    audio_floor = entry_pts(&audio_ring, i) + 1;
        }
    }
    if (closed & (CAMERA | DIRECT)) stop("streaming switch");
    if (webrtc && (closed & (CAMERA | WEBRTC))) {
        wr_close_all("streaming switch");
        if (sounding) { sound_close(); sounding = 0; }
    }
    routes = next;
}

static int read_state(const char *path, void *data, size_t cap)
{
    int fd = open(path, O_RDONLY);
    if (fd < 0) return errno == ENOENT ? -2 : -1;
    int n = (int)read(fd, data, cap); close(fd); return n;
}

/* Writes go through a small buffer, so a fragment costs a few system calls, not one per NAL unit. */
struct out { int fd, err; uint32_t n; uint8_t b[64 << 10]; };
static void out_flush(struct out *o)
{
    if (o->n && write(o->fd, o->b, o->n) != (ssize_t)o->n) o->err = 1;
    o->n = 0;
}
static void out_put(void *ctx, const uint8_t *p, uint32_t n)
{
    struct out *o = ctx;
    if (n > sizeof o->b - o->n) out_flush(o);
    if (n > sizeof o->b) { if (write(o->fd, p, n) != (ssize_t)n) o->err = 1; return; }
    memcpy(o->b + o->n, p, n); o->n += n;
}

/* Writes path.tmp and renames it, so hk3.so never sees half a file. */
static int rec_publish(uint32_t k, const uint8_t *head, uint32_t hn, int samples)
{
    char tmp[256], fin[256];
    rec_path(tmp, sizeof tmp, k, "tmp"); rec_path(fin, sizeof fin, k, k ? "m4s" : "mp4");
    static struct out o;
    o.fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0600); o.err = o.fd < 0; o.n = 0;
    if (o.err) return -1;
    out_put(&o, head, hn);
    if (samples) {
        for (uint32_t i = 0; i < rec.nv; i++) fmp4_video_payload(&rec.vs[i], out_put, &o);
        for (uint32_t i = 0; i < rec.na; i++) out_put(&o, rec.as[i].data, rec.as[i].len);
    }
    out_flush(&o); close(o.fd);
    if (o.err || rename(tmp, fin)) { unlink(tmp); return -1; }
    return 0;
}

static unsigned key_port;
/* Eufy's request for HomeKit's key-frame interval, by way of hk3.so ('G', stream 0) */
static void ask_interval(void)
{
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    struct sockaddr_in a = { 0 }; a.sin_family = AF_INET; a.sin_port = htons((uint16_t)key_port); a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (fd >= 0) { sendto(fd, "G", 2, 0, (struct sockaddr *)&a, sizeof a); close(fd); }
}

static void rec_flush(uint64_t end_pts)
{
    static uint8_t head[16 << 10];
    for (uint32_t i = 0; i < rec.nv; i++) {
        uint64_t next = i + 1 < rec.nv ? rec.vpts[i + 1] : end_pts;
        rec.vs[i].duration = next > rec.vpts[i] && next - rec.vpts[i] < 2000 ? (uint32_t)(next - rec.vpts[i]) * 90 : 4500;
    }
    uint32_t na = 0;
    while (na < rec.na && rec.apts[na] < end_pts) {
        rec.as[na] = (struct fmp4_sample){ rec.abuf + rec.aoff[na], rec.alens[na], rec_spf, 1 };
        na++;
    }
    if (!rec.nfrag && na && rec.apts[0] > rec.vpts[0]) rec.m.audio_time = (rec.apts[0] - rec.vpts[0]) * rec_rate / 1000;
    uint32_t keep = rec.na;
    rec.na = na;
    int64_t wall = (int64_t)rec.vpts[0] + rec.clock_ms;
    uint64_t ntp = (uint64_t)(wall / 1000 + 2208988800ll) << 32 | (uint64_t)(wall % 1000) * 4294967296ull / 1000;
    uint32_t hn = fmp4_fragment_head(&rec.m, rec.vs, (int)rec.nv, rec.as, (int)na, ntp, head, sizeof head);
    if (!hn || rec_publish(rec.nfrag + 1, head, hn, 1)) { rec_stop("could not write a fragment"); return; }
    rec.nfrag++;
    /* audio past this fragment moves to the front for the next one */
    uint32_t from = na < keep ? rec.aoff[na] : rec.alen, moved = 0;
    for (uint32_t i = na; i < keep; i++, moved++) {
        rec.aoff[moved] = rec.aoff[i] - from; rec.alens[moved] = rec.alens[i]; rec.apts[moved] = rec.apts[i];
    }
    memmove(rec.abuf, rec.abuf + from, rec.alen - from);
    rec.alen -= from; rec.na = moved;
    rec.nv = 0; rec.gop_len = 0; rec.overflow = 0;
    char old[256];
    rec_path(old, sizeof old, rec.nfrag > REC_BACKLOG ? rec.nfrag - REC_BACKLOG : 0, "m4s");
    if (rec.nfrag > REC_BACKLOG && !access(old, F_OK)) rec_stop("hk3.so is not reading the fragments");
}

static int rec_init(const uint8_t *b, uint32_t n)
{
    static struct nal nals[64];
    const struct nal *vps = 0, *sps = 0, *pps = 0;
    int count = split_nals(b, n, nals, 64);
    for (int i = 0; i < count; i++) {
        int t = (nals[i].p[0] >> 1) & 0x3f;
        if (t == 32 && !vps) vps = &nals[i];
        if (t == 33 && !sps) sps = &nals[i];
        if (t == 34 && !pps) pps = &nals[i];
    }
    if (!vps || !sps || !pps || fmp4_video(&rec.m, vps->p, vps->len, sps->p, sps->len, pps->p, pps->len)) return -1;
    if (rec.have_a) fmp4_audio(&rec.m, rec_asc, rec_asc_len, rec_rate, 1);
    static uint8_t init[4096];
    uint32_t len = fmp4_init(&rec.m, init, sizeof init);
    if (!len || rec_publish(0, init, len, 0)) return -1;
    say("recording: %ux%u, init segment of %u bytes", rec.m.width, rec.m.height, len);
    return 0;
}

static void rec_poll(void)
{
    uint32_t type, len; uint64_t pts, now = now_us();
    if (now - rec.keep_us > REC_QUIET_MS * 1000ull) { rec_stop("no word from hk3.so"); return; }
    if (now - rec.start_us > REC_MAX_MS * 1000ull) { rec_stop("five minutes"); return; }
    while (rec.on && rec.have_a && (len = next_frame(&rec.a, &type, &pts))) {
        if (pts < audio_floor) continue;
        pts = (uint64_t)((int64_t)pts - rec.audio_ahead);              /* on the video's clock */
        if (type != AUDIO_TYPE || pts < rec.key_pts || rec.alen + len > REC_AUDIO_MAX || rec.na == REC_SAMPLES) continue;
        memcpy(rec.abuf + rec.alen, frame, len);
        rec.aoff[rec.na] = rec.alen; rec.alens[rec.na] = len; rec.apts[rec.na++] = pts; rec.alen += len;
    }
    for (;;) {
        int key;
        if (!rec.on) return;
        if (rec.from_store) {
            if (rec.cursor >= pb.end) break;
            if (rec.cursor < pb.first) { rec.cursor = pb.first; if (!rec.overflow++) say("recording: the pre-buffer moved on; a gap follows"); }
            len = pb_get(rec.cursor++, &pts, &key);
        } else {
            if (!(len = next_frame(&rec.v, &type, &pts))) break;
            if (!IS_VIDEO(type)) continue;
            key = type == 1;
        }
        if (!rec.nv && !key) continue;
        if (key && rec.nv) {
            if (pts - rec.last_key >= 3000) rec.short_gops = 0;
            else if (++rec.short_gops == 2) ask_interval();
            if (pts - rec.vpts[0] >= 3900 || rec.overflow || len > REC_GOP_MAX - rec.gop_len || rec.nv == REC_SAMPLES)
                rec_flush(pts);
        }
        if (key) rec.last_key = pts;
        if (!rec.on) return;
        if (!rec.have_init) {
            if (!key) continue;
            if (rec_init(frame, len)) { rec_stop("no parameter sets in the key frame"); return; }
            rec.have_init = 1;
        }
        if (rec.overflow || rec.gop_len + len > REC_GOP_MAX || rec.nv == REC_SAMPLES) {
            if (!rec.overflow++) say("recording: a key-frame interval did not fit; its end is left out");
            continue;
        }
        memcpy(rec.gop + rec.gop_len, frame, len);
        rec.vs[rec.nv] = (struct fmp4_sample){ rec.gop + rec.gop_len, len, 0, key };
        rec.vpts[rec.nv++] = pts; rec.gop_len += len;
    }
}

/* hk3.so answers Setup Endpoints with the camera's address from this file; at boot Wi-Fi can come up
 * after homekit starts, and the address can change, so it is kept current here. */
static const char *ip_file = "/tmp/hk3/ip", *ip_if = "wlan0", *talk_pcm, *talk_play = "/tmp/hk3-talk-play";
static int talk_codec = TALK_AUTO;
static void keep_ip(void)
{
    static uint64_t last; static char was[INET_ADDRSTRLEN];
    uint64_t now = now_us();
    if (!ip_file[0] || now - last < 10000000ull) return;
    last = now;
    struct ifreq ifr; memset(&ifr, 0, sizeof ifr);
    snprintf(ifr.ifr_name, sizeof ifr.ifr_name, "%s", ip_if);
    int fd = socket(AF_INET, SOCK_DGRAM, 0); char ip[INET_ADDRSTRLEN] = "";
    if (fd >= 0 && !ioctl(fd, SIOCGIFADDR, &ifr)) inet_ntop(AF_INET, &((struct sockaddr_in *)&ifr.ifr_addr)->sin_addr, ip, sizeof ip);
    if (fd >= 0) close(fd);
    if (!ip[0] || !strcmp(ip, was)) return;
    char tmp[256]; snprintf(tmp, sizeof tmp, "%s.new", ip_file);
    FILE *f = fopen(tmp, "w");
    if (f && fprintf(f, "%s\n", ip) > 0 && !fclose(f) && !rename(tmp, ip_file)) { strcpy(was, ip); say("camera address %s", ip); }
    else if (f) unlink(tmp);
}

static int udp(uint32_t host, unsigned port)
{
    int fd = socket(AF_INET, SOCK_DGRAM, 0), big = 1 << 20;
    struct sockaddr_in a = { 0 };
    a.sin_family = AF_INET; a.sin_port = htons(port); a.sin_addr.s_addr = htonl(host);
    if (fd < 0 || bind(fd, (struct sockaddr *)&a, sizeof a)) { perror("bind"); exit(1); }
    setsockopt(fd, SOL_SOCKET, SO_SNDBUF, &big, sizeof big);
    return fd;
}

static void on_signal(int s) { (void)s; stopping = 1; }

/* The camera's sound that has come since the last call, as Opus to the sessions that take audio.
 * It has a frame buffer of its own: this also runs while a video frame is being sent. */
static void sound_pump(void)
{
    if (!sounding) return;
    uint8_t *video = frame; uint32_t type, len; uint64_t pts;
    frame = sound_frame;
    while ((len = next_frame(&wr_aring, &type, &pts))) if (type == AUDIO_TYPE && pts >= audio_floor) sound_eld(frame, len, wr_sound);
    frame = video;
}

static void between_packets(void) { sound_pump(); talk_tick(); }

/* --aac-probe: each of the four AAC jobs once, on a tone made here, to see that hk3fdk (or the
 * libfdk linked in) does them: the tone through the encoder for the app's ELD decoder and back
 * through the decoder for a phone's voice, and through the AAC-LC encoder. */
static int aac_probe(void)
{
    int ef = 0, lf = 0, e = aac_open(AAC_ENC_ELD, &ef), d = aac_open(AAC_DEC_VOICE, 0), lc = aac_open(AAC_ENC_LC, &lf), snd = aac_open(AAC_DEC_SOUND, 0);
    printf("AAC by %s: encoder for the app's ELD decoder %s, decoder for a phone's voice %s, AAC-LC encoder %s, decoder for the camera's sound %s\n",
           aac_by_helper() ? "hk3fdk and the camera's own library" : "the libfdk linked in",
           e >= 0 && ef == 480 ? "opened" : "FAILED", d >= 0 ? "opened" : "FAILED", lc >= 0 && lf == 1024 ? "opened" : "FAILED", snd >= 0 ? "opened" : "FAILED");
    if (e < 0 || d < 0 || lc < 0 || snd < 0 || ef != 480 || lf != 1024) return 1;
    static int16_t pcm[1024], back[AAC_FRAME_MAX]; static uint8_t unit[AAC_UNIT_MAX];
    double phase = 0, sum2 = 0; long samples = 0; int units = 0, decoded = 0, lc_units = 0, adts = 0, biggest = 0;
    for (int i = 0; i < 100; i++) {                              /* 3 s through ELD and back; the first second is left out of the level */
        for (int k = 0; k < 480; k++) { pcm[k] = (int16_t)lrint(0.25 * 32767 * sin(phase)); phase += 2 * M_PI * 1000 / 16000; }
        int n = aac_encode(e, pcm, 480, unit, sizeof unit), got = n > 0 ? aac_decode(d, unit, (unsigned)n, back, AAC_FRAME_MAX) : 0;
        if (n > 0) units++;
        if (got > 0) decoded++;
        if (n > biggest) biggest = n;
        for (int k = 0; i >= 33 && k < got; k++) { sum2 += (double)back[k] * back[k]; samples++; }
    }
    for (int i = 0; i < 32; i++) {
        for (int k = 0; k < 1024; k++) { pcm[k] = (int16_t)lrint(0.25 * 32767 * sin(phase)); phase += 2 * M_PI * 1000 / 16000; }
        int n = aac_encode(lc, pcm, 1024, unit, sizeof unit);
        if (n > 0) { lc_units++; adts += n > 7 && unit[0] == 0xff && (unit[1] & 0xf6) == 0xf0; }
    }
    double level = samples ? 20 * log10(sqrt(sum2 / (double)samples) / 32768) : -120;
    printf("a 1 kHz tone at -15 dBFS: %d ELD units (biggest %d bytes), %d decoded again, at %.1f dBFS; %d AAC-LC units, %d with an ADTS header\n",
           units, biggest, decoded, level, lc_units, adts);
    aac_close(e); aac_close(d); aac_close(lc); aac_close(snd);
    return !(units >= 95 && decoded == units && level > -16.5 && level < -13.5 && lc_units >= 30 && adts == lc_units);
}

/* --sound-probe: the camera's sound made into Opus for some seconds, with what it costs. Levels and
 * sizes only, unless a file is named for the packets (the Mac's tests). */
#ifdef __APPLE__
#define RSS_UNIT 1024                   /* macOS counts bytes */
#else
#define RSS_UNIT 1
#endif
static FILE *sound_file;
static void sound_keep(const uint8_t *opus, size_t n) { if (sound_file) { fputc((int)(n >> 8), sound_file); fputc((int)(n & 0xff), sound_file); fwrite(opus, 1, n, sound_file); } }
static int sound_probe(struct ring *r, unsigned secs, int voip, int complexity, const char *out)
{
    if (sound_open(voip, complexity)) { printf("the sound codecs did not open\n"); return 1; }
    if (out && !(sound_file = fopen(out, "wb"))) return 1;
    struct rusage u0, u1; getrusage(RUSAGE_SELF, &u0);
    uint64_t t0 = now_us(), biggest = 0; uint32_t type, len; uint64_t pts;
    resync(r);
    while (now_us() - t0 < secs * 1000000ull) {
        while ((len = next_frame(r, &type, &pts))) if (type == AUDIO_TYPE) { if (len > biggest) biggest = len; sound_eld(frame, len, sound_keep); }
        usleep(10000);
    }
    getrusage(RUSAGE_SELF, &u1);
    const struct sound_stats *st = sound_stats();
    double cpu = (double)(u1.ru_utime.tv_sec - u0.ru_utime.tv_sec + u1.ru_stime.tv_sec - u0.ru_stime.tv_sec) * 1000 +
                 (double)(u1.ru_utime.tv_usec - u0.ru_utime.tv_usec + u1.ru_stime.tv_usec - u0.ru_stime.tv_usec) / 1000, wall = (double)(now_us() - t0) / 1000;
    double rms = st->samples ? sqrt(st->sum2 / (double)st->samples) : 0;
    printf("%u AAC-ELD frames in %.1f s (biggest %u bytes), %u not decodable, %u Opus packets, %.1f kbit/s, level %.0f dBFS, peak %.0f dBFS; "
           "%s coder at complexity %d: %.0f ms of CPU, %.1f%% of one core, %ld kB at most in memory\n",
           st->in, wall / 1000, (unsigned)biggest, st->bad, st->out, wall > 0 ? (double)st->bytes * 8 / wall : 0,
           rms > 0 ? 20 * log10(rms / 32768) : -120, st->peak ? 20 * log10(st->peak / 32768.0) : -120,
           voip ? "speech" : "general", complexity, cpu, wall > 0 ? 100 * cpu / wall : 0, u1.ru_maxrss / RSS_UNIT);
    if (sound_file) fclose(sound_file);
    sound_close();
    return st->in == 0 || st->bad > st->in / 10;
}

static int probe(unsigned secs)
{
    uint64_t t0 = now_us(), first_key = 0, last_key = 0; uint32_t type, len, biggest = 0;
    unsigned frames = 0, keys = 0; uint64_t bytes = 0, pts;
    resync(&video_ring);
    while (now_us() - t0 < secs * 1000000ull) {
        if (!(len = next_frame(&video_ring, &type, &pts))) { usleep(5000); continue; }
        if (!IS_VIDEO(type)) continue;
        frames++; bytes += len; if (len > biggest) biggest = len;
        if (type == 1) { if (!keys++) first_key = pts; last_key = pts; }
    }
    double s = (now_us() - t0) / 1e6;
    printf("%.1f s: %u frames (%.1f a second), %.0f kbit/s, biggest %u bytes, %u key frames%s",
           s, frames, frames / s, bytes * 8 / s / 1000, biggest, keys, keys > 1 ? "" : "\n");
    if (keys > 1) printf(", one every %.2f s\n", (last_key - first_key) / 1000.0 / (keys - 1));
    return 0;
}

/* A research tap: subscribes to one of Eufy's nanomsg publishers (an ipc:// unix socket; SP
 * header, then 0x01 and an 8-byte length before each message) and prints, for secs seconds, the
 * printable text of the messages that contain pattern. Only matching lines: logs carry other things. */
static int tap(const char *path, unsigned secs, const char *pattern)
{
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    struct sockaddr_un a = { 0 }; a.sun_family = AF_UNIX; snprintf(a.sun_path, sizeof a.sun_path, "%s", path);
    static const uint8_t hello[8] = { 0, 'S', 'P', 0, 0, 33, 0, 0 };      /* protocol 33: SUB */
    uint8_t peer[8];
    if (fd < 0 || connect(fd, (struct sockaddr *)&a, sizeof a) || write(fd, hello, 8) != 8 || read(fd, peer, 8) != 8) { perror("tap"); return 1; }
    printf("tap: connected, the peer speaks protocol %u\n", (unsigned)(peer[4] << 8 | peer[5])); fflush(stdout);
    struct timeval tv = { 0, 200000 }; setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    static uint8_t m[65536]; uint32_t have = 0, shown = 0;
    for (uint64_t t0 = now_us(); now_us() - t0 < secs * 1000000ull && shown < 200; ) {
        ssize_t r = read(fd, m + have, sizeof m - have);
        if (r > 0) have += (uint32_t)r;
        while (have >= 9) {
            uint64_t len = 0; for (int i = 1; i < 9; i++) len = len << 8 | m[i];
            if (len > sizeof m - 9) { printf("tap: message too long\n"); return 1; }
            if (have < 9 + len) break;
            char text[1024]; uint32_t k = 0;
            for (uint64_t i = 0; i < len && k < sizeof text - 1; i++) { uint8_t c = m[9 + i]; text[k++] = c >= 32 && c < 127 ? (char)c : ' '; }
            text[k] = 0;
            if (!pattern || strstr(text, pattern)) { printf("%s\n", text); fflush(stdout); shown++; }
            memmove(m, m + 9 + len, have - 9 - len); have -= (uint32_t)(9 + len);
        }
    }
    close(fd);
    return 0;
}

/* Asks hk3.so for a key frame n times, each 1.5 s after the last answer, and reports how long the
 * stream being read took to bring one (it brings one every 2 to 4 s by itself). */
static int key_test(unsigned n, unsigned port, char how, char stream)
{
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    struct sockaddr_in a = { 0 }; a.sin_family = AF_INET; a.sin_port = htons(port); a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    uint32_t type, len; uint64_t pts;
    resync(&video_ring);
    for (unsigned k = 0; k < n; k++) {
        for (uint64_t t0 = now_us(); now_us() - t0 < 1500000; ) if (!next_frame(&video_ring, &type, &pts)) usleep(5000);
        uint64_t asked = now_us(); unsigned frames = 0; int got = 0;
        char m[2] = { how, stream };
        sendto(fd, m, 2, 0, (struct sockaddr *)&a, sizeof a);
        while (!got && now_us() - asked < 5000000) {
            if (!(len = next_frame(&video_ring, &type, &pts))) { usleep(2000); continue; }
            if (!IS_VIDEO(type)) continue;
            frames++;
            if (type == 1) { printf("request %u: key frame %.0f ms later, %u frames on\n", k + 1, (now_us() - asked) / 1e3, frames); got = 1; }
        }
        if (!got) printf("request %u: no key frame within 5 s\n", k + 1);
        fflush(stdout);
    }
    return 0;
}

/* Maps a program's code and locks it in memory. The camera drops code it has not run for a few
 * minutes, and each page read back from flash costs about 60 ms: that made the first key frame or
 * snapshot after a quiet spell slow, and stalled both streams meanwhile. The locked pages are the
 * ones the running program uses, so it stops waiting for them. Returns the bytes locked. */
static long pin_text(const char *path)
{
    unsigned char h[52], ph[32]; long pinned = 0;
    int fd = open(path, O_RDONLY);
    if (fd < 0) return -1;
    if (pread(fd, h, sizeof h, 0) != (ssize_t)sizeof h || memcmp(h, "\177ELF\1\1", 6)) { close(fd); return -1; }
    #define LE32(b) ((uint32_t)(b)[0] | (uint32_t)(b)[1] << 8 | (uint32_t)(b)[2] << 16 | (uint32_t)(b)[3] << 24)
    uint32_t phoff = LE32(h + 0x1c); unsigned size = h[0x2a] | h[0x2b] << 8, count = h[0x2c] | h[0x2d] << 8;
    for (unsigned i = 0; i < count && size >= 32; i++) {
        if (pread(fd, ph, 32, phoff + i * size) != 32) break;
        if (LE32(ph) != 1 || !(LE32(ph + 24) & 1)) continue;     /* a loaded segment that is code */
        uint32_t off = LE32(ph + 4), start = off & ~4095u, len = (off - start + LE32(ph + 16) + 4095u) & ~4095u;
        void *m = mmap(0, len, PROT_READ, MAP_SHARED, fd, start);
        if (m == MAP_FAILED) continue;
        if (mlock(m, len)) { munmap(m, len); continue; }
        pinned += len;
    }
    #undef LE32
    close(fd);
    return pinned;
}

/* The daemon locks less: only pages the camera app and homekit keep coming back to, of their own
 * code and their libraries', looked up in their page maps once a minute. A page is locked when it
 * is found in use again five minutes or more after it was first seen, which leaves out what ran
 * once at start. So a path is slow twice at most, and code nobody runs stays out of memory. */
#define PIN_MAX_KB 8192                 /* of the camera's 124 MB */
#define PIN_AGE_MIN 5
static struct pin { char path[96]; uint32_t off, len; uint8_t *map, *done; uint32_t *seen; } pins[32];
static unsigned pin_count, pin_minute; static long pin_kb;
static void pin_open(struct pin *p)
{
    unsigned char h[52], ph[32];
    int fd = open(p->path, O_RDONLY);
    if (fd < 0) return;
    #define LE32(b) ((uint32_t)(b)[0] | (uint32_t)(b)[1] << 8 | (uint32_t)(b)[2] << 16 | (uint32_t)(b)[3] << 24)
    if (pread(fd, h, sizeof h, 0) == (ssize_t)sizeof h && !memcmp(h, "\177ELF\1\1", 6)) {
        uint32_t phoff = LE32(h + 0x1c); unsigned size = h[0x2a] | h[0x2b] << 8, count = h[0x2c] | h[0x2d] << 8;
        for (unsigned i = 0; i < count && size >= 32 && !p->map; i++) {
            if (pread(fd, ph, 32, phoff + i * size) != 32) break;
            if (LE32(ph) != 1 || !(LE32(ph + 24) & 1)) continue;
            p->off = LE32(ph + 4) & ~4095u; p->len = (LE32(ph + 4) - p->off + LE32(ph + 16) + 4095u) & ~4095u;
            void *m = mmap(0, p->len, PROT_READ, MAP_SHARED, fd, p->off);
            if (m != MAP_FAILED && (p->done = calloc(1, p->len >> 12)) && (p->seen = calloc(4, p->len >> 12))) p->map = m;
        }
    }
    #undef LE32
    close(fd);
}
static long pid_of(const char *program)
{
    DIR *d = opendir("/proc"); struct dirent *e; char name[300], to[128]; long pid = 0;
    while (d && !pid && (e = readdir(d))) {
        if (e->d_name[0] < '1' || e->d_name[0] > '9') continue;
        snprintf(name, sizeof name, "/proc/%s/exe", e->d_name);
        ssize_t n = readlink(name, to, sizeof to - 1);
        if (n > 0 && (to[n] = 0, !strcmp(to, program))) pid = atol(e->d_name);
    }
    if (d) closedir(d);
    return pid;
}
/* Locks the pages of p's file that the page map pm shows in use between addresses a and b (file offset off). */
static void pin_range(struct pin *p, int pm, unsigned long a, unsigned long b, unsigned long off)
{
    static uint64_t e[512];
    for (unsigned long v = a; v < b; ) {
        unsigned long count = (b - v) >> 12 > 512 ? 512 : (b - v) >> 12;
        if (!count || pread(pm, e, count * 8, (off_t)(v >> 12) * 8) != (ssize_t)(count * 8)) break;
        for (unsigned long i = 0; i < count; i++) {
            unsigned long f = off + (v - a) + (i << 12), page = (f - p->off) >> 12;
            if (!(e[i] >> 63) || f < p->off || f >= p->off + p->len || p->done[page] || pin_kb >= PIN_MAX_KB) continue;
            if (!p->seen[page]) { p->seen[page] = pin_minute; continue; }
            if (pin_minute - p->seen[page] < PIN_AGE_MIN) continue;
            if (!mlock(p->map + (page << 12), 4096)) { p->done[page] = 1; pin_kb += 4; }
        }
        v += count << 12;
    }
}
static void pin_tick(void (*say)(const char *, ...))
{
    static long pids[2], told; static const char *const programs[2] = { "/system/bin/baize_eufy", "/system/bin/homekit" };
    pin_minute++;
    for (int k = 0; k < 2; k++) {
        char name[64], line[512], to[128]; ssize_t n;
        snprintf(name, sizeof name, "/proc/%ld/exe", pids[k]);
        if (pids[k] <= 0 || (n = readlink(name, to, sizeof to - 1)) <= 0 || (to[n] = 0, strcmp(to, programs[k]))) pids[k] = pid_of(programs[k]);
        if (pids[k] <= 0) continue;
        snprintf(name, sizeof name, "/proc/%ld/maps", pids[k]); FILE *maps = fopen(name, "r");
        snprintf(name, sizeof name, "/proc/%ld/pagemap", pids[k]); int pm = open(name, O_RDONLY);
        while (maps && pm >= 0 && fgets(line, sizeof line, maps)) {
            unsigned long a, b, off; char perms[8], path[256] = "";
            if (sscanf(line, "%lx-%lx %7s %lx %*s %*s %255s", &a, &b, perms, &off, path) < 4 || perms[2] != 'x') continue;
            if (path[0] != '/' || strlen(path) >= sizeof pins->path) continue;
            unsigned j = 0;
            while (j < pin_count && strcmp(path, pins[j].path)) j++;
            if (j == pin_count) {                                /* a file not seen before */
                if (pin_count == sizeof pins / sizeof *pins) continue;
                strcpy(pins[pin_count].path, path); pin_open(&pins[pin_count++]);
            }
            if (pins[j].map) pin_range(&pins[j], pm, a, b, off);
        }
        if (maps) fclose(maps);
        if (pm >= 0) close(pm);
    }
    if (pin_kb >= told + 512) { told = pin_kb; say("code locked in memory: %ld kB of what the camera app and homekit keep using, from %u files", pin_kb, pin_count); }
}

/* One 'S' to hk3.so, which asks the camera app for a 640x360 snapshot. */
static int snap_ask(unsigned port)
{
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    struct sockaddr_in a = { 0 }; a.sin_family = AF_INET; a.sin_port = htons(port); a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    return sendto(fd, "S", 1, 0, (struct sockaddr *)&a, sizeof a) == 1 ? 0 : 1;
}

/* Prints the next n entries of the video buffer: type, size, time and NAL unit types. */
static int dump(unsigned n)
{
    static struct nal nals[64];
    uint32_t type, len; uint64_t pts;
    resync(&video_ring);
    for (unsigned k = 0; k < n; ) {
        if (!(len = next_frame(&video_ring, &type, &pts))) { usleep(5000); continue; }
        int count = split_nals(frame, len, nals, 64);
        printf("type %#x %7u bytes pts %llu nal", type, len, (unsigned long long)pts);
        for (int i = 0; i < count; i++) printf(" %d", (nals[i].p[0] >> 1) & 0x3f);
        printf("\n"); k++;
    }
    return 0;
}

int main(int argc, char **argv)
{
    uint32_t key = 0x5555888d, audio_key = 0x5555888f; const char *file = 0, *audio_file = 0, *sound_out = 0; unsigned base = 5039, probe_secs = 0, dump_n = 0, rec_now = 0, key_n = 0, sound_secs = 0; char key_how = 'K', key_stream = 0; int pin = 1;
    const char *slash = strrchr(argv[0], '/');                  /* hk3fdk is looked for beside this program */
    if (slash && slash - argv[0] < 200) { char beside[256]; snprintf(beside, sizeof beside, "%.*s/hk3fdk", (int)(slash - argv[0]), argv[0]); aac_helper(beside); }
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--key") && i + 1 < argc) key = (uint32_t)strtoul(argv[++i], 0, 0);
        else if (!strcmp(argv[i], "--file") && i + 1 < argc) file = argv[++i];
        else if (!strcmp(argv[i], "--base") && i + 1 < argc) base = (unsigned)strtoul(argv[++i], 0, 0);
        else if (!strcmp(argv[i], "--rate") && i + 1 < argc && (rate_mbit = (unsigned)strtoul(argv[++i], 0, 0))) ;
        else if (!strcmp(argv[i], "--webrtc-rate") && i + 1 < argc && (webrtc_mbit = (unsigned)strtoul(argv[++i], 0, 0))) ;
        else if (!strcmp(argv[i], "--probe") && i + 1 < argc) probe_secs = (unsigned)strtoul(argv[++i], 0, 0);
        else if (!strcmp(argv[i], "--dump") && i + 1 < argc) dump_n = (unsigned)strtoul(argv[++i], 0, 0);
        else if (!strcmp(argv[i], "--key-test") && i + 1 < argc) {
            key_n = (unsigned)strtoul(argv[++i], 0, 0);
            if (i + 1 < argc && (!strcmp(argv[i + 1], "G") || !strcmp(argv[i + 1], "K"))) key_how = argv[++i][0];
            if (i + 1 < argc && (!strcmp(argv[i + 1], "0") || !strcmp(argv[i + 1], "1"))) key_stream = argv[++i][0] - '0';
        }
        else if (!strcmp(argv[i], "--snap-ask")) return snap_ask(base + 6);
        else if (!strcmp(argv[i], "--pin") && i + 1 < argc) {      /* a trial: lock these programs' code and stay */
            while (++i < argc) printf("%s: %ld kB locked\n", argv[i], pin_text(argv[i]) / 1024);
            fflush(stdout); for (;;) pause();
        }
        else if (!strcmp(argv[i], "--no-pin")) pin = 0;
        else if (!strcmp(argv[i], "--tap") && i + 3 < argc) return tap(argv[i + 1], (unsigned)strtoul(argv[i + 2], 0, 0), argv[i + 3]);
        else if (!strcmp(argv[i], "--rec-now") && i + 1 < argc) rec_now = (unsigned)strtoul(argv[++i], 0, 0);
        else if (!strcmp(argv[i], "--prebuffer") && i + 1 < argc) prebuffer_ms = (unsigned)strtoul(argv[++i], 0, 0);
        else if (!strcmp(argv[i], "--ip-file") && i + 1 < argc) ip_file = argv[++i];
        else if (!strcmp(argv[i], "--talk-pcm") && i + 1 < argc) talk_pcm = argv[++i];
        else if (!strcmp(argv[i], "--talk-probe")) {
            int c = talk_app_codec();
            printf("%s\n", c == TALK_LC ? "the camera app's talk decoder: ADTS AAC-LC" : c == TALK_ELD ? "the camera app's talk decoder: raw AAC-ELD" :
                           c == -2 ? "this build cannot play Talk" : "the camera app could not be read");
            return c < 0;
        }
        else if (!strcmp(argv[i], "--talk-play-flag") && i + 1 < argc) talk_play = argv[++i];
        else if (!strcmp(argv[i], "--talk-codec") && i + 1 < argc) { i++; talk_codec = !strcmp(argv[i], "eld") ? TALK_ELD : !strcmp(argv[i], "lc") ? TALK_LC : TALK_AUTO; }
        else if (!strcmp(argv[i], "--audio-key") && i + 1 < argc) audio_key = (uint32_t)strtoul(argv[++i], 0, 0);
        else if (!strcmp(argv[i], "--rec-dir") && i + 1 < argc) rec_dir = argv[++i];
        else if (!strcmp(argv[i], "--audio-file") && i + 1 < argc) audio_file = argv[++i];
        else if (!strcmp(argv[i], "--fdk") && i + 1 < argc) aac_helper(argv[++i]);
        else if (!strcmp(argv[i], "--aac-probe")) return aac_probe();
        else if (!strcmp(argv[i], "--sound-probe") && i + 1 < argc) sound_secs = (unsigned)strtoul(argv[++i], 0, 0);
        else if (!strcmp(argv[i], "--sound-out") && i + 1 < argc) sound_out = argv[++i];
        else if (!strcmp(argv[i], "--sound-coder") && i + 2 < argc) { sound_voip = !strcmp(argv[i + 1], "speech"); sound_complexity = atoi(argv[i + 2]); i += 2; }
        else if (!strcmp(argv[i], "--rec-audio") && i + 1 < argc) {
            const char *a = argv[++i]; rec_asc_len = 0;
            while (rec_asc_len < sizeof rec_asc && a[0] && a[1] && a[0] != ':') {
                char h[3] = { a[0], a[1], 0 }; rec_asc[rec_asc_len++] = (uint8_t)strtoul(h, 0, 16); a += 2;
            }
            if (*a == ':') rec_rate = (uint32_t)strtoul(a + 1, (char **)&a, 10);
            if (*a == ':') rec_spf = (uint32_t)strtoul(a + 1, 0, 10);
        }
        else if (!strcmp(argv[i], "--pts")) use_pts = 1;
        else if (!strcmp(argv[i], "--no-rewind")) rewind_on_start = 0;
        else { fprintf(stderr, "usage: hk3tx [--key K | --file RING] [--pts] [--no-rewind] [--base PORT] [--rate MBIT] [--probe SECS] [--audio-key K|0] [--audio-file RING] [--rec-dir DIR] [--rec-audio HEX:RATE:SAMPLES]\n"); return 2; }
    }
    if (!(frame = malloc(MAX_FRAME))) return 1;
    if (sound_secs) return attach(&audio_ring, audio_file ? 0 : audio_key, audio_file) ? 1 : sound_probe(&audio_ring, sound_secs, sound_voip, sound_complexity, sound_out);
    if (attach(&video_ring, key, file)) return 1;
    if (probe_secs) return probe(probe_secs);
    if (dump_n) return dump(dump_n);
    if (key_n) return key_test(key_n, base + 6, key_how, key_stream);
    have_audio_ring = audio_file ? !attach(&audio_ring, 0, audio_file) : audio_key && !file && !attach(&audio_ring, audio_key, 0);
    if ((audio_file || (audio_key && !file)) && !have_audio_ring) return 1;   /* supervisor retries both mappings */
    control_fd = udp(INADDR_LOOPBACK, base); video_fd = udp(INADDR_ANY, base + 1); audio_fd = udp(INADDR_ANY, base + 3);
    rec_cleanup();
    signal(SIGTERM, on_signal); signal(SIGINT, on_signal);
    setpriority(PRIO_PROCESS, 0, SEND_NICE);                  /* for the away route and recordings too */
    say("hk3tx ready: control 127.0.0.1:%u, video %u, audio %u, ring of %u bytes, audio buffer %s", base, base + 1, base + 3,
        video_ring.ring_size, have_audio_ring ? "attached" : "none");
    uint64_t pinned_at = 0;
    wr_ring = video_ring; wr_aring = audio_ring;
    if (!(sound_frame = malloc(MAX_FRAME))) return 1;
    wr_set_sound(between_packets);
    key_port = base + 6;
    int webrtc = !wr_init(ip_file, webrtc_mbit, say, base + 6), was_streaming = 0;
    talk_init(talk_pcm, talk_play, talk_codec, base + 6, say); wr_set_talk(talk_frame);
    pb_start();
    uint8_t kept[5]; struct routes saved = {0}, seen = {0};
    const char *switch_file = getenv("HK3_SWITCH_FILE"), *route_file = getenv("HK3_ROUTE_FILE");
    int n = read_state(switch_file ? switch_file : SWITCH_FILE, kept, sizeof kept);
    saved.mask = n == -2 ? 7 : valid_switches(kept, n) ? route_mask(kept) : 0;
    apply_routes(saved, webrtc);
    uint64_t rec_now_at = now_us() + (prebuffer_ms + 2000) * 1000ull, rec_now_until = 0;
    while (!stopping) {
        if (rec_now_until) {
            if (now_us() >= rec_now_until) { rec_stop("--rec-now time is up"); break; }
            pending_keep = rec.keep_us = now_us();
        }
        struct pollfd p[8] = { { control_fd, POLLIN, 0 }, { video_fd, POLLIN, 0 }, { audio_fd, POLLIN, 0 } };
        int nwr = webrtc ? wr_fds(p + 3, 5) : 0, streaming = webrtc ? wr_streaming() : 0;
        poll(p, 3 + (nfds_t)nwr, ss.playing || rec.on || streaming ? 5 : nwr ? 20 : pb.on ? 100 : 1000);
        struct routes state;
        int have_state = read_state(route_file ? route_file : ROUTE_FILE, &state, sizeof state) == sizeof state;
        if (have_state && memcmp(&seen, &state, sizeof state)) {
            apply_routes(state, webrtc); seen = state;
        }
        if (p[0].revents & POLLIN) {
            static uint8_t m[16384], reply[4096];    /* hk3.so keeps 4 KiB of reply */ struct sockaddr_in from; socklen_t fl = sizeof from;
            ssize_t n = recvfrom(control_fd, m, sizeof m, 0, (struct sockaddr *)&from, &fl);
            if ((routes.mask & WEBRTC) && n >= 2 && m[0] == 'W') {
                size_t rn = webrtc ? wr_request(m[1], m + 2, (size_t)n - 2, reply, sizeof reply) : 0;
                if (rn) sendto(control_fd, reply, rn, 0, (struct sockaddr *)&from, fl);
            }
            else if (n == 18 && m[0] == '?') {
                uint8_t active = m[1] == DIRECT ? ss.ready && !memcmp(m + 2, ss.id, 16) : m[1] == WEBRTC && wr_has_session(m + 2);
                sendto(control_fd, &active, 1, 0, (struct sockaddr *)&from, fl);
            }
            else if ((routes.mask & DIRECT) && n > 9 && m[0] == 'S') setup(m, (uint32_t)n);
            else if ((routes.mask & DIRECT) && n > 1 && m[0] == 'C') control(m, (uint32_t)n);
            else if (n == 7 && m[0] == 'R') {
                uint32_t g = le32(m + 3);
                if (g != generation) { rec_stop("next recording"); generation = g; }
                rec_start((unsigned)le16(m + 1));
            }
            else if (n == 5 && m[0] == 'K' && le32(m + 1) == generation) pending_keep = rec.keep_us = now_us();
            else if (n == 5 && m[0] == 'E' && le32(m + 1) == generation) rec_stop("hk3.so ended it");
            else if (n == 1 + sizeof state && (m[0] == 'x' || (m[0] == 'X' && !have_state))) {
                memcpy(&state, m + 1, sizeof state); apply_routes(state, webrtc);
            }
        }
        pb_poll();
        if (rec_now && !rec_now_until && now_us() >= rec_now_at) {
            rec_start(prebuffer_ms); rec_now_until = now_us() + rec_now * 1000000ull;
        }
        if (pending_rec && !waiting_key) {
            pending_rec = 0; if (now_us() - pending_keep < REC_QUIET_MS * 1000ull) rec_start(pending_ms);
        }
        if (p[1].revents & POLLIN) from_phone(video_fd);
        if (p[2].revents & POLLIN) from_phone(audio_fd);
        if (nwr) wr_input(p + 3, nwr);
        talk_tick();
        talk_view(ss.playing || streaming);
        if (webrtc) {
            wr_tick();
            if ((streaming = wr_streaming()) && !waiting_key) {
                if (!was_streaming) resync(&wr_ring);              /* from now: the key frame hk3.so asked for */
                if (wr_need_rewind() && rewind_to_key(&wr_ring)) resync(&wr_ring);
                uint32_t type, len; uint64_t pts;
                while ((len = next_frame(&wr_ring, &type, &pts))) if (IS_VIDEO(type) && pts >= first_key) wr_frame(frame, len, pts, type == 1);
            }
            was_streaming = streaming;
            /* the camera's sound for the sessions that take audio; /tmp/hk3-wr-no-sound leaves them the silence */
            int wants = !waiting_key && have_audio_ring && wr_wants_sound() && (sounding || access("/tmp/hk3-wr-no-sound", F_OK));
            if (wants && !sounding) { if (sound_open(sound_voip, sound_complexity)) wants = 0; else resync(&wr_aring); }
            if (!wants && sounding) sound_close();
            sounding = wants;
            sound_pump();
        }
        keep_ip();
        if (rec.on) rec_poll();
        uint64_t now = now_us();
        if (pin && now - pinned_at >= 60000000) {                                 /* also at the first pass */
            pinned_at = now; pin_tick(say);
            uint64_t took = now_us() - now;
            if (ss.playing && took > 20000) say("locking code in memory held the loop for %llu ms", (unsigned long long)(took / 1000));
        }
        if (ss.ready && !ss.playing && now - ss.setup_us > SETUP_MS * 1000ull) stop("no start command");
        if (!ss.playing || waiting_key) continue;
        uint32_t type, len; uint64_t pts;
        { uint64_t at = now_us();
          if (last_send_end && at - last_send_end > st.pass_us) st.pass_us = at - last_send_end;
          while ((len = next_frame(&video_ring, &type, &pts))) if (IS_VIDEO(type) && pts >= first_key) send_frame(len, pts);
          last_send_end = now_us(); }
        if (ss.audio_on) while ((len = next_frame(&audio_ring, &type, &pts))) if (type == AUDIO_TYPE && pts >= audio_floor) send_audio(len, pts);
        now = now_us();
        if (now - ss.last_sr_us >= SR_MS * 1000ull) { send_sr(&ss.v); if (ss.audio_on) send_sr(&ss.a); ss.last_sr_us = now; }
        if (now - ss.last_rx_us > QUIET_MS * 1000ull) stop("no RTCP from the phone for 15 s");
        else stats();
    }
    stop("signal");
    rec_stop("signal");
    wr_close_all("signal");
    say("hk3tx exiting");
    return 0;
}
