/* WebRTC remote live view, see webrtc.h. */
#include "webrtc.h"
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/time.h>
#include "media_clock.h"
#include <unistd.h>
#include "dtls.h"
#include "sframe.h"
#include "srtp.h"
#include "stamps.h"
#include "stun.h"

#define MAX_SESSIONS 2
#define MAX_CANDIDATES 8
#define EARLY_RECORDS 8
#define RTP_PAYLOAD 1200                /* descriptor byte and SFrame slice, as camera.ui */
#define AU_MAX (1u << 20)
#define UNANSWERED_MS 60000
#define CONNECT_MS 30000
#define CONSENT_MS 5000
#define CONSENT_LOST_MS 30000
#define SR_MS 1000
#define SOUND_GAP_MS 100                /* this long without the camera's sound and silence is sent again */
#define STATS_MS 10000
#define CHECK_MS 200
#define CHECK_FAST 10                   /* checks 200 ms apart, then 500 ms until CONNECT_MS */
#define CHECK_SLOW_MS 500
#define BURST_US 5000
#define KEY_WAIT_MS 700                 /* a requested key frame normally comes within a frame or two */
#define KEY_ASK_MS 1500                 /* a key frame has time to arrive before the next is asked for */
#define VIDEO_PT 99
#define AUDIO_PT 110
#define SFRAME_KID 0x100
#define HOST_PRIORITY 2130706431u       /* type preference 126, local 65535, component 1 */
#define PRFLX_PRIORITY 1862270975u      /* type preference 110 */
/* The tier the offer names: the first under the 2000 kbit/s remote viewers take (5G; LTE 600), as
 * camera.ui picks it. The picture is the camera's own 4K, as camera.ui sends its main stream. */
#define TIER_WIDTH 1920
#define TIER_HEIGHT 1080
#define TIER_FPS 30
#define TIER_KBIT 1700
#define TALK_KEYS 4                     /* the viewer's SFrame keys for its microphone, from Update Session */
#define RTCP_KINDS 24                   /* kinds of RTCP packet from the peer that are logged once each */
#define TALK_STREAMS 4                  /* its microphone streams: the hub sends a dependable one and at times a better one */
#define TALK_PROBE 5                    /* packets of each before the voice stream is picked, as camera.ui */
#define TALK_FRAME 1500

struct cand { struct sockaddr_in a; uint8_t tid[12]; int ok, tries; uint64_t next_us; };
struct talk_key { int used; uint64_t kid; uint8_t key[64]; uint8_t n; struct streams frames; };
struct talk_in {                        /* one microphone stream from the viewer */
    int used; uint32_t ssrc; int key_slot; uint8_t pt;
    unsigned packets, bytes, opened, bad_srtp, bad_sframe, unkeyed;
    uint32_t last_ts, step, clock, first_seq, ext_seq;
    uint32_t lsr, prior_expected, prior_received; uint64_t sr_us;   /* for our reception reports */
    uint8_t f[TALK_FRAME]; uint32_t fn; int collecting;
    int keyed, suite; uint64_t kid; struct sframe_keys k;
};
struct session {
    int used, answered, connected;
    uint8_t id[16];
    int fd; char ip[64]; unsigned port;
    char ufrag[9], pwd[25], rufrag[257], rpwd[257];
    int controlling; uint64_t tiebreak;
    struct cand c[MAX_CANDIDATES]; int nc, sel, selected;
    struct sockaddr_in to, dtls_to;
    struct dtls *dtls;
    uint8_t early[EARLY_RECORDS][1500]; uint16_t early_n[EARLY_RECORDS]; int nearly;
    struct srtp out, in;
    uint32_t vssrc, assrc, ts_base, last_ts, packets, octets;
    uint16_t seq;
    uint8_t group[32]; struct sframe_keys vk, ak; uint64_t ctr, actr;
    int need_key, rewound, silence, rid, sdes, old_stamps;
    struct viewer_reports reports; unsigned late_ms;                 /* late_ms: the furthest a frame was stamped behind the clock */
    struct srtp aout;                                             /* audio's own SRTP state: its sequence numbers are separate */
    uint16_t aseq; uint32_t abase, apackets, aoctets, alast_ts, sounds, silent; uint64_t audio_next_us, asr_us, alast_us, sound_us;
    uint64_t solicit_us, answer_us, connect_us, media_us, last_rx_us, consent_us, sr_us, stats_us, bytes, stats_bytes, last_pts;
    unsigned frames, skipped, nacks, plis, firs, rr, remb_min, remb_max, bad_stun, rtp_in, stun_in, checks, check_ok, dtls_in;
    unsigned rx, rx_resp, rx_resp_bad, rx_other, send_err, told_resp; int last_errno;
    unsigned key_asks, wait_skips, bad_au;
    struct talk_key rk[TALK_KEYS];
    struct talk_in ti[TALK_STREAMS]; int voice;                     /* voice: index + 1 of the stream picked */
    uint32_t mic_ssrc[TALK_STREAMS], mic_rtx[TALK_STREAMS];       /* the streams the hub's reoffers name for a microphone, and their retransmissions */
    uint32_t mssrc; int mic_rr, mic_sections; uint64_t mrr_us; unsigned mic_rrs;    /* our receiving SSRC for the first microphone section (the next has the next), and their reports */
    unsigned talk_frames, talk_unknown, sdp_version, media_send_err;
    struct { uint16_t kind; uint32_t from, about; } seen[RTCP_KINDS]; int nseen;
};
static struct session ss[MAX_SESSIONS];
static const char *ip_path;
static unsigned rate = 20;
static uint64_t pace_us, key_asked_us;
static unsigned key_port;
static wr_log_fn say;
static wr_talk_fn talk;
static void (*sound_pump)(void);
static int talk_key_add(struct session *s, uint64_t kid, const uint8_t *key, size_t n);
static int talk_key_remove(struct session *s, uint64_t kid);
static void talk_bye(struct session *s, uint32_t ssrc);
static uint8_t *au, *sealed;

static void put32(uint8_t *p, uint32_t v) { p[0] = v >> 24; p[1] = v >> 16; p[2] = v >> 8; p[3] = v; }
static uint64_t be64(const uint8_t *p) { uint64_t v = 0; for (int i = 0; i < 8; i++) v = v << 8 | p[i]; return v; }

static void rnd(void *b, size_t n)
{
    int fd = open("/dev/urandom", O_RDONLY);
    if (fd < 0 || read(fd, b, n) != (ssize_t)n) { say("webrtc: /dev/urandom failed"); abort(); }
    close(fd);
}
static void token(char *out, int n)
{
    static const char abc[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789";
    uint8_t r[32]; rnd(r, (size_t)n);
    for (int i = 0; i < n; i++) out[i] = abc[r[i] % 62];
    out[n] = 0;
}
static const char *tag(const struct session *s) { static char t[8]; snprintf(t, sizeof t, "%02x%02x", s->id[0], s->id[1]); return t; }
static const char *addr(const struct sockaddr_in *a) { static char t[32]; snprintf(t, sizeof t, "%s:%u", inet_ntoa(a->sin_addr), ntohs(a->sin_port)); return t; }

/* ---- TLV8: 255-byte fragments joined, lists split by 00 00 ---- */
static long tlv_at(const uint8_t *b, size_t n, size_t *i, uint8_t t, uint8_t *out, size_t cap)
{
    size_t k = 0, l;
    while (*i + 2 <= n && b[*i] == t && *i + 2 + (l = b[*i + 1]) <= n) {
        if (k + l > cap) return -1;
        memcpy(out + k, b + *i + 2, l); k += l; *i += 2 + l;
        if (l != 255) break;
    }
    return (long)k;
}
/* The first item of type t, or -1 */
static long tlv_get(const uint8_t *b, size_t n, uint8_t t, uint8_t *out, size_t cap)
{
    for (size_t i = 0; i + 2 <= n && i + 2 + b[i + 1] <= n; i += 2 + b[i + 1])
        if (b[i] == t) return tlv_at(b, n, &i, t, out, cap);
    return -1;
}
/* Each item of type t in turn; *i starts at 0. Returns the length, or -1 when there are no more */
static long tlv_next(const uint8_t *b, size_t n, size_t *i, uint8_t t, uint8_t *out, size_t cap)
{
    while (*i + 2 <= n && *i + 2 + b[*i + 1] <= n) {
        if (b[*i] == t) return tlv_at(b, n, i, t, out, cap);
        *i += 2 + b[*i + 1];
    }
    return -1;
}
struct tbuf { uint8_t *b; size_t n, cap; };
static void tput(struct tbuf *t, uint8_t type, const void *v, size_t n)
{
    size_t off = 0;
    do {
        size_t c = n - off > 255 ? 255 : n - off;
        if (t->n + 2 + c > t->cap) { t->n = t->cap + 1; return; }
        t->b[t->n] = type; t->b[t->n + 1] = (uint8_t)c; memcpy(t->b + t->n + 2, (const uint8_t *)v + off, c);
        t->n += 2 + c; off += c;
    } while (off < n);
}
static size_t status_only(uint8_t *out, size_t cap, const uint8_t *id, uint8_t type, uint8_t status)
{
    struct tbuf t = { out, 0, cap };
    if (id) tput(&t, 1, id, 16);
    tput(&t, type, &status, 1);
    return t.n <= cap ? t.n : 0;
}

/* ---- sessions ---- */
static struct session *find(const uint8_t *id)
{
    for (int i = 0; i < MAX_SESSIONS; i++) if (ss[i].used && !memcmp(ss[i].id, id, 16)) return &ss[i];
    return 0;
}

int wr_has_session(const uint8_t id[16]) { return find(id) != 0; }

static void close_session(struct session *s, const char *why)
{
    if (!s->used) return;
    if (s->connected) {
        double secs = (now_us() - s->connect_us) / 1e6;
        say("webrtc %s: closed (%s) after %.1f s: %u frames, %u skipped (%u waiting for the first key frame, %u unreadable), %.0f kbit/s, "
            "%u NACKed packets, %u PLI, %u FIR, %u key frames asked for, %u RR, REMB %u-%u kbit/s, %u send errors (last errno %d)",
            tag(s), why, secs, s->frames, s->skipped, s->wait_skips, s->bad_au, secs > 0 ? s->bytes * 8 / secs / 1000 : 0,
            s->nacks, s->plis, s->firs, s->key_asks, s->rr, s->remb_min, s->remb_max, s->media_send_err, s->media_send_err ? s->last_errno : 0);
    } else say("webrtc %s: closed before it connected (%s): %u datagrams in; %u checks from the peer, %u that failed theirs; %u checks sent "
               "(%u send errors, last errno %d), %u STUN responses, %u of them not ours or failing the check, %u answered; %u DTLS records, %u other; %s",
               tag(s), why, s->rx, s->stun_in, s->bad_stun, s->checks, s->send_err, s->last_errno, s->rx_resp, s->rx_resp_bad, s->check_ok,
               s->dtls_in, s->rx_other, s->selected ? "a pair chosen" : "no pair");
    if (s->apackets) say("webrtc %s: audio: %u packets of the camera's sound and %u of silence; %u receiver reports on the viewer's microphone", tag(s), s->sounds, s->silent, s->mic_rrs);
    if (s->talk_frames || s->ti[0].used) {
        struct talk_in *v = s->voice ? &s->ti[s->voice - 1] : &s->ti[0];
        say("webrtc %s: the viewer's microphone: %u frames handed on, voice stream %08x (%u packets, %u opened, %u failing SRTP, %u failing SFrame, %u without a key)",
            tag(s), s->talk_frames, v->ssrc, v->packets, v->opened, v->bad_srtp, v->bad_sframe, v->unkeyed);
    }
    if (talk && s->talk_frames) talk((int)(s - ss), 0, 0, 0, 0);
    if (s->fd >= 0) close(s->fd);
    dtls_free(s->dtls);
    memset(s, 0, sizeof *s);
    s->fd = -1;
}

static int our_ip(char *ip, size_t cap)
{
    FILE *f = fopen(ip_path, "r");
    if (!f) return -1;
    int ok = fgets(ip, (int)cap, f) != 0; fclose(f);
    if (!ok) return -1;
    ip[strcspn(ip, " \r\n")] = 0;
    struct in_addr a;
    return inet_pton(AF_INET, ip, &a) == 1 ? 0 : -1;
}

/* Laid out as werift writes it for camera.ui, with camera.ui's additions to the video section */
static size_t offer(struct session *s, const char *ip, unsigned port, char *o, size_t cap)
{
    const char *fp = dtls_fingerprint();
    char ice[600];
    snprintf(ice, sizeof ice, "a=candidate:1 1 udp %u %s %u typ host generation 0 ufrag %s\r\na=end-of-candidates\r\n"
             "a=ice-ufrag:%s\r\na=ice-pwd:%s\r\na=ice-options:trickle\r\na=fingerprint:%s\r\na=setup:actpass\r\na=sendonly\r\n",
             HOST_PRIORITY, ip, port, s->ufrag, s->ufrag, s->pwd, fp);
    int n = snprintf(o, cap,
        "v=0\r\no=- %llu 0 IN IP4 0.0.0.0\r\ns=-\r\nt=0 0\r\na=group:BUNDLE 0 1\r\na=extmap-allow-mixed\r\na=msid-semantic:WMS *\r\n"
        "m=video 9 UDP/TLS/RTP/SAVPF %u\r\nc=IN IP4 0.0.0.0\r\nb=AS:%u\r\nb=TIAS:%u\r\n%s"
        "a=mid:0\r\na=rtcp:9 IN IP4 0.0.0.0\r\na=rtcp-mux\r\na=ssrc:%u cname:hk3\r\n"
        "a=rtpmap:%u H265/90000\r\na=rtcp-fb:%u nack\r\na=rtcp-fb:%u nack pli\r\na=rtcp-fb:%u ccm fir\r\n"
        "a=fmtp:%u profile-id=1;tier-flag=0;level-id=153;tx-mode=SRST\r\n"
        "a=extmap:1 urn:ietf:params:rtp-hdrext:sdes:rtp-stream-id\r\n"
        "a=rid:1 send max-width=%u;max-height=%u;max-fps=%u;max-br=%u\r\na=simulcast:send 1\r\n"
        "m=audio 9 UDP/TLS/RTP/SAVPF %u\r\nc=IN IP4 0.0.0.0\r\n%s"
        "a=mid:1\r\na=rtcp:9 IN IP4 0.0.0.0\r\na=rtcp-mux\r\na=ssrc:%u cname:hk3\r\n"
        "a=rtpmap:%u opus/48000/2\r\na=fmtp:%u minptime=20;useinbandfec=1;stereo=0;sprop-stereo=0\r\n",
        (unsigned long long)(be64(s->id) >> 34), VIDEO_PT, TIER_KBIT, TIER_KBIT * 1000, ice, s->vssrc,
        VIDEO_PT, VIDEO_PT, VIDEO_PT, VIDEO_PT, VIDEO_PT, TIER_WIDTH, TIER_HEIGHT, TIER_FPS, TIER_KBIT * 1000,
        AUDIO_PT, ice, s->assrc, AUDIO_PT, AUDIO_PT);
    memset(ice, 0, sizeof ice);
    return n > 0 && (size_t)n < cap ? (size_t)n : 0;
}

static struct cand *cand_for(struct session *s, const struct sockaddr_in *a, int add)
{
    for (int i = 0; i < s->nc; i++)
        if (s->c[i].a.sin_addr.s_addr == a->sin_addr.s_addr && s->c[i].a.sin_port == a->sin_port) return &s->c[i];
    if (!add || s->nc == MAX_CANDIDATES) return 0;
    struct cand *c = &s->c[s->nc++];
    memset(c, 0, sizeof *c); c->a = *a;
    return c;
}

/* "candidate:F 1 udp PRIO IP PORT typ T ..." (with or without "a="): UDP IPv4 of component 1 only */
static void add_candidate(struct session *s, const char *line, size_t n)
{
    char l[300], transport[16], ip[64], type[16];
    unsigned comp, port; unsigned long prio;
    if (n >= sizeof l) return;
    memcpy(l, line, n); l[n] = 0;
    const char *p = strstr(l, "candidate:");
    if (!p || sscanf(p, "candidate:%*s %u %15s %lu %63s %u typ %15s", &comp, transport, &prio, ip, &port, type) != 6) return;
    struct sockaddr_in a = { 0 };
    a.sin_family = AF_INET; a.sin_port = htons((uint16_t)port);
    if (comp != 1 || strcasecmp(transport, "udp") || inet_pton(AF_INET, ip, &a.sin_addr) != 1 || !port) return;
    int had = s->nc;
    if (cand_for(s, &a, 1) && s->nc > had) say("webrtc %s: peer candidate %s (%s)", tag(s), addr(&a), type);
}

/* The value of the first "a=name:" line, cut at the line end */
static int sdp_attr(const char *sdp, const char *name, char *out, size_t cap)
{
    char key[40]; snprintf(key, sizeof key, "\na=%s:", name);
    const char *p = strstr(sdp, key);
    if (!p) return -1;
    p += strlen(key);
    size_t n = strcspn(p, "\r\n");
    if (n >= cap) return -1;
    memcpy(out, p, n); out[n] = 0;
    return 0;
}

static int listed(const uint32_t *l, uint32_t ssrc)
{
    for (int i = 0; i < TALK_STREAMS; i++) if (ssrc && l[i] == ssrc) return 1;
    return 0;
}

/* An answer to the relay's renegotiation. It adds the viewer's microphone as a third section, then
 * sets that inactive until Talk is held: the same sections in order with the directions turned
 * round, and the same ICE and DTLS (setup:passive; the relay stays the client). offer starts "\n". */
static size_t reoffer_answer(struct session *s, const char *offer, char *o, size_t cap, char *talk, size_t tn)
{
    size_t k = 0;
#define OUT(...) do { int w_ = snprintf(o + k, k < cap ? cap - k : 0, __VA_ARGS__); if (w_ < 0 || (size_t)w_ >= cap - k) return 0; k += (size_t)w_; } while (0)
    const char *fp = dtls_fingerprint(), *m = strstr(offer, "\nm=");
    if (!m) return 0;
    OUT("v=0\r\no=- %llu %u IN IP4 0.0.0.0\r\ns=-\r\nt=0 0\r\n", (unsigned long long)(be64(s->id) >> 34), s->sdp_version + 1);
    for (const char *p = offer + 1; p < m + 1; ) {               /* the session's group lines, as offered */
        size_t l = strcspn(p, "\r\n");
        if (!strncmp(p, "a=group:", 8)) OUT("%.*s\r\n", (int)l, p);
        p += l; while (*p == '\r' || *p == '\n') p++;
    }
    OUT("a=msid-semantic:WMS *\r\n");
    snprintf(talk, tn, "none");
    int mics = 0;
    while (m) {
        const char *next = strstr(m + 1, "\nm=");
        size_t len = next ? (size_t)(next - m) : strlen(m);
        char sec[4096], kind[16], mid[80] = "";
        unsigned pt;
        if (len >= sizeof sec) return 0;
        memcpy(sec, m, len); sec[len] = 0;
        if (sscanf(sec, "\nm=%15s %*u %*s %u", kind, &pt) != 2) return 0;
        sdp_attr(sec, "mid", mid, sizeof mid);
        int video = !strcmp(kind, "video"), ours = !strcmp(mid, "0") || !strcmp(mid, "1"), inactive = strstr(sec, "\na=inactive") != 0;
        const char *dir = inactive ? "inactive" : ours ? "sendonly" : strstr(sec, "\na=recvonly") ? "inactive" : "recvonly";
        if (!ours) {
            snprintf(talk, tn, "%s", dir);
            unsigned a = 0, b = 0; const char *g = strstr(sec, "\na=ssrc-group:FID "), *l = strstr(sec, "\na=ssrc:");
            if (!(g && sscanf(g, "\na=ssrc-group:FID %u %u", &a, &b) == 2) && l) sscanf(l, "\na=ssrc:%u", &a);
            if (a && !listed(s->mic_ssrc, a)) for (int i = 0; i < TALK_STREAMS; i++) if (!s->mic_ssrc[i]) { s->mic_ssrc[i] = a; s->mic_rtx[i] = b; break; }
        }
        OUT("m=%s 9 UDP/TLS/RTP/SAVPF %u\r\nc=IN IP4 0.0.0.0\r\n", kind, pt);
        if (video) OUT("b=AS:%u\r\nb=TIAS:%u\r\n", TIER_KBIT, TIER_KBIT * 1000);
        OUT("a=candidate:1 1 udp %u %s %u typ host generation 0 ufrag %s\r\na=end-of-candidates\r\n"
            "a=ice-ufrag:%s\r\na=ice-pwd:%s\r\na=ice-options:trickle\r\na=fingerprint:%s\r\na=setup:passive\r\n"
            "a=%s\r\na=mid:%s\r\na=rtcp:9 IN IP4 0.0.0.0\r\na=rtcp-mux\r\n",
            HOST_PRIORITY, s->ip, s->port, s->ufrag, s->ufrag, s->pwd, fp, dir, mid);
        if (ours) OUT("a=ssrc:%u cname:hk3\r\n", video ? s->vssrc : s->assrc);
        else if (s->mic_rr && mics < TALK_STREAMS) OUT("a=ssrc:%u cname:hk3\r\n", s->mssrc + (uint32_t)mics++);   /* where our reports on it come from */
        if (strstr(sec, "\na=sframe")) OUT("a=sframe\r\n");
        char pre[3][24];                                         /* this payload type's codec lines, as offered */
        snprintf(pre[0], sizeof pre[0], "a=rtpmap:%u ", pt); snprintf(pre[1], sizeof pre[1], "a=fmtp:%u ", pt); snprintf(pre[2], sizeof pre[2], "a=rtcp-fb:%u ", pt);
        for (const char *p = sec + 1; *p; ) {
            size_t l = strcspn(p, "\r\n");
            for (int i = 0; i < 3; i++) if (!strncmp(p, pre[i], strlen(pre[i]))) OUT("%.*s\r\n", (int)l, p);
            p += l; while (*p == '\r' || *p == '\n') p++;
        }
        if (video) OUT("a=extmap:1 urn:ietf:params:rtp-hdrext:sdes:rtp-stream-id\r\n"
                       "a=rid:1 send max-width=%u;max-height=%u;max-fps=%u;max-br=%u\r\na=simulcast:send 1\r\n",
                       TIER_WIDTH, TIER_HEIGHT, TIER_FPS, TIER_KBIT * 1000);
        m = next;
    }
#undef OUT
    s->mic_sections = mics;
    return k;
}

static int dtls_out(void *ctx, const uint8_t *b, size_t n)
{
    struct session *s = ctx;
    return sendto(s->fd, b, n, 0, (struct sockaddr *)&s->dtls_to, sizeof s->dtls_to) < 0 ? -1 : 0;
}

/* Asks hk3.so for a key frame on stream 0, the 4K stream; it makes Eufy's own request */
static void want_key(struct session *s)
{
    static int fd = -1;
    uint64_t now = now_us();
    if (!key_port || now - key_asked_us < KEY_ASK_MS * 1000ull) return;
    struct sockaddr_in a = { 0 };
    a.sin_family = AF_INET; a.sin_port = htons((uint16_t)key_port); a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (fd < 0) fd = socket(AF_INET, SOCK_DGRAM, 0);
    static const uint8_t k[2] = { 'K', 0 };
    if (fd < 0 || sendto(fd, k, 2, 0, (struct sockaddr *)&a, sizeof a) != 2) return;   /* asked again at the next chance */
    key_asked_us = now; s->key_asks++;
}

static void after_dtls(struct session *s, int r)
{
    if (r < 0) { close_session(s, dtls_error(s->dtls)); return; }
    if (r != 1 || s->connected) return;
    uint8_t ok[16], os[14], pk[16], ps[14];
    if (dtls_srtp_keys(s->dtls, ok, os, pk, ps)) { close_session(s, "no SRTP keys"); return; }
    srtp_init(&s->out, ok, os); srtp_init(&s->in, pk, ps);
    s->aout = s->out;
    memset(ok, 0, sizeof ok); memset(pk, 0, sizeof pk);
    s->connected = 1; s->need_key = 1;
    s->connect_us = s->last_rx_us = s->stats_us = now_us();
    /* switches for trials: silent Opus on the audio track, the rid in every video packet, SDES with each SR */
    s->silence = access("/tmp/hk3-wr-no-silence", F_OK) != 0;
    s->old_stamps = stamps_old();                                 /* stamps held within 30 ms of the clock both ways, as v1.2 */
    s->rid = access("/tmp/hk3-wr-rid", F_OK) == 0;                /* off: with it Apple's relay never started the player (trial 14) */
    s->sdes = access("/tmp/hk3-wr-no-sdes", F_OK) != 0;
    s->audio_next_us = s->connect_us;
    want_key(s);
    if (!s->selected) s->to = s->dtls_to;                    /* DTLS came that way, so media can go back */
    say("webrtc %s: connected %.1f s after the answer, media to %s; audio %s, rid in packets %s, SDES %s", tag(s),
        (s->connect_us - s->answer_us) / 1e6, addr(&s->to), s->silence ? "on" : "off", s->rid ? "on" : "off", s->sdes ? "on" : "off");
}

/* The peer's SDP, for the log: no password, fingerprint or candidates */
static void log_sdp(struct session *s, const char *what, const char *p)
{
    while (*p) {
        size_t l = strcspn(p, "\r\n");
        if (l && strncmp(p, "a=ice-pwd:", 10) && strncmp(p, "a=fingerprint:", 14) && strncmp(p, "a=candidate:", 12))
            say("webrtc %s: %s | %.*s", tag(s), what, (int)(l > 160 ? 160 : l), p);
        p += l; while (*p == '\r' || *p == '\n') p++;
    }
}

static int apply_answer(struct session *s, const uint8_t *b, size_t n)
{
    static char sdp[16384]; char fp[200], setup[32];
    long sl = tlv_get(b, n, 2, (uint8_t *)sdp + 1, sizeof sdp - 2);
    if (sl <= 0) { say("webrtc %s: answer without SDP", tag(s)); return -1; }
    sdp[0] = '\n'; sdp[sl + 1] = 0;
    if (sdp_attr(sdp, "ice-ufrag", s->rufrag, sizeof s->rufrag) || sdp_attr(sdp, "ice-pwd", s->rpwd, sizeof s->rpwd) ||
        sdp_attr(sdp, "fingerprint", fp, sizeof fp)) { say("webrtc %s: answer without ICE credentials or fingerprint", tag(s)); return -1; }
    if (!sdp_attr(sdp, "setup", setup, sizeof setup) && strcmp(setup, "active")) {
        say("webrtc %s: answer has setup:%s; the camera is only a DTLS server", tag(s), setup); return -1;
    }
    const char *v = strstr(sdp, "\nm=video ");
    if (!v || !strncmp(v, "\nm=video 0 ", 11)) { say("webrtc %s: the answer has no video or rejects it", tag(s)); return -1; }
    if (strstr(sdp, "\na=ice-lite")) s->controlling = 1;
    for (const char *p = sdp; (p = strstr(p, "\na=candidate:")); p++) add_candidate(s, p + 1, strcspn(p + 1, "\r\n"));
    uint8_t c[400], line[300]; size_t i = 0; long cl;
    while ((cl = tlv_next(b, n, &i, 3, c, sizeof c)) >= 0) {
        long ll = tlv_get(c, (size_t)cl, 1, line, sizeof line);
        if (ll > 0) add_candidate(s, (const char *)line, (size_t)ll);
    }
    if (!s->nc) say("webrtc %s: no usable peer candidate yet; waiting for its checks", tag(s));
    log_sdp(s, "answer", sdp + 1);
    if (!(s->dtls = dtls_new(fp, dtls_out, s))) { say("webrtc %s: fingerprint not understood", tag(s)); return -1; }
    s->answered = 1; s->answer_us = now_us();
    for (int k = 0; k < s->nc; k++) s->c[k].next_us = 0;
    for (int k = 0; k < s->nearly && s->used && !s->connected; k++) after_dtls(s, dtls_feed(s->dtls, s->early[k], s->early_n[k]));
    if (!s->used) return -1;
    if (s->nearly) say("webrtc %s: replayed %d DTLS records that came before the answer", tag(s), s->nearly);
    s->nearly = 0;
    return 0;
}

static size_t solicit(const uint8_t *b, size_t n, uint8_t *out, size_t cap)
{
    uint8_t opt[64], v[8]; int sframe = 0;
    long ol = tlv_get(b, n, 1, opt, sizeof opt);
    if (ol > 0) { long vl = tlv_get(opt, (size_t)ol, 1, v, sizeof v); sframe = vl > 0 && v[0]; }
    if (!sframe) {                                               /* camera.ui sends SFrame whatever the flag says, and iPhones take it */
        char h[64] = ""; for (size_t i = 0; i < n && i < 20; i++) snprintf(h + 3 * i, 4, " %02x", b[i]);
        say("webrtc: offer solicited without the SFrame flag (request%s); sending SFrame anyway", h);
    }
    struct session *s = 0;
    for (int i = 0; i < MAX_SESSIONS && !s; i++) if (!ss[i].used) s = &ss[i];
    if (!s) { say("webrtc: offer solicited with %d sessions open", MAX_SESSIONS); return status_only(out, cap, 0, 4, 2); }
    char ip[64];
    if (our_ip(ip, sizeof ip)) { say("webrtc: no camera address in %s", ip_path); return status_only(out, cap, 0, 4, 2); }
    memset(s, 0, sizeof *s);
    s->fd = socket(AF_INET, SOCK_DGRAM, 0);
    struct sockaddr_in a = { 0 }; socklen_t al = sizeof a; int big = 1 << 20;
    a.sin_family = AF_INET;
    if (s->fd < 0 || bind(s->fd, (struct sockaddr *)&a, sizeof a) || getsockname(s->fd, (struct sockaddr *)&a, &al)) {
        say("webrtc: no UDP port"); if (s->fd >= 0) close(s->fd); s->fd = -1; return status_only(out, cap, 0, 4, 2);
    }
    setsockopt(s->fd, SOL_SOCKET, SO_SNDBUF, &big, sizeof big);
    s->used = 1;
    rnd(s->id, 16); s->id[6] = (s->id[6] & 0x0f) | 0x40; s->id[8] = (s->id[8] & 0x3f) | 0x80;
    token(s->ufrag, 8); token(s->pwd, 24);
    rnd(&s->tiebreak, 8); rnd(&s->vssrc, 4); rnd(&s->assrc, 4); rnd(&s->seq, 2); rnd(&s->ts_base, 4); rnd(s->group, 32);
    while ((uint16_t)s->assrc == (uint16_t)s->vssrc) rnd(&s->assrc, 4);   /* the hub tells streams apart by an SSRC's low 16 bits */
    do rnd(&s->mssrc, 4); while ((uint16_t)(s->vssrc - s->mssrc) < TALK_STREAMS || (uint16_t)(s->assrc - s->mssrc) < TALK_STREAMS || s->mssrc > 0xfffffff0u);
    s->mic_rr = access("/tmp/hk3-wr-no-mic-rr", F_OK) != 0;       /* a trial switch: no SSRC named for a microphone section, reports in the audio SR */
    rnd(&s->aseq, 2); rnd(&s->abase, 4);
    s->controlling = 1;
    uint8_t base[64];
    if (sframe_stream_key(base, s->group, 32, s->vssrc) || sframe_keys(&s->vk, SFRAME_VIDEO_SUITE, base, 64, SFRAME_KID) ||
        sframe_stream_key(base, s->group, 32, s->assrc) || sframe_keys(&s->ak, SFRAME_AUDIO_SUITE, base, 64, SFRAME_KID)) {
        close_session(s, "SFrame keys failed"); return status_only(out, cap, 0, 4, 2);
    }
    memset(base, 0, sizeof base);
    s->solicit_us = now_us();
    snprintf(s->ip, sizeof s->ip, "%s", ip); s->port = ntohs(a.sin_port);
    static char sdp[4096];
    size_t sl = offer(s, ip, ntohs(a.sin_port), sdp, sizeof sdp);
    struct tbuf t = { out, 0, cap }, c = { 0 }, k = { 0 };
    uint8_t cb[160], kb[64], zero = 0, kid[8] = { SFRAME_KID & 0xff, SFRAME_KID >> 8 }, mline[2] = { 0, 0 };
    char cand[120]; int cn = snprintf(cand, sizeof cand, "candidate:1 1 udp %u %s %u typ host generation 0 ufrag %s", HOST_PRIORITY, ip, ntohs(a.sin_port), s->ufrag);
    c.b = cb; c.cap = sizeof cb; tput(&c, 1, cand, (size_t)cn); tput(&c, 2, "0", 1); tput(&c, 3, mline, 2);
    k.b = kb; k.cap = sizeof kb; tput(&k, 1, s->group, 32); tput(&k, 2, kid, 8);
    tput(&t, 1, s->id, 16); tput(&t, 2, sdp, sl); tput(&t, 3, cb, c.n); tput(&t, 4, &zero, 1); tput(&t, 5, kb, k.n);
    memset(kb, 0, sizeof kb);
    if (!sl || t.n > cap || c.n > c.cap || k.n > k.cap) { close_session(s, "offer too big"); return status_only(out, cap, 0, 4, 2); }
    say("webrtc %s: offer made, UDP %u, %zu bytes of SDP", tag(s), ntohs(a.sin_port), sl);
    return t.n;
}

size_t wr_request(int kind, const uint8_t *b, size_t n, uint8_t *out, size_t cap)
{
    if (kind == WR_SOLICIT) return solicit(b, n, out, cap);
    uint8_t id[16];
    int reoffer = kind == WR_REOFFER, st = reoffer ? 3 : 2;
    if (tlv_get(b, n, 1, id, 16) != 16) { say("webrtc: write %d without a session", kind); return status_only(out, cap, 0, (uint8_t)st, 3); }
    struct session *s = find(id);
    if (!s) { say("webrtc: write %d for a session we do not have", kind); return status_only(out, cap, id, (uint8_t)st, 1); }
    switch (kind) {
    case WR_ANSWER:
        if (s->answered) return status_only(out, cap, id, 2, 3);
        if (apply_answer(s, b, n)) { close_session(s, "answer refused"); return status_only(out, cap, id, 2, 3); }
        say("webrtc %s: answer applied, %d peer candidates", tag(s), s->nc);
        return status_only(out, cap, id, 2, 0);
    case WR_CONTROL: {
        uint8_t cmd[4]; long cl = tlv_get(b, n, 2, cmd, sizeof cmd);
        if (cl == 1 && cmd[0] == 1) { close_session(s, "the hub ended it"); return status_only(out, cap, id, 2, 0); }
        say("webrtc %s: streaming control %d not understood", tag(s), cl == 1 ? cmd[0] : -1);
        return status_only(out, cap, id, 2, 3);
    }
    case WR_REOFFER: {
        static char sdp[16384], ans[8192]; char talk[16];
        long sl = tlv_get(b, n, 2, (uint8_t *)sdp + 1, sizeof sdp - 2);
        if (sl <= 0) { say("webrtc %s: reoffer without SDP", tag(s)); return status_only(out, cap, id, 3, 3); }
        sdp[0] = '\n'; sdp[sl + 1] = 0;
        uint8_t opt[16]; long ol = tlv_get(b, n, 3, opt, sizeof opt);
        say("webrtc %s: reoffer, %ld bytes of SDP, %ld bytes of options", tag(s), sl, ol);
        log_sdp(s, "reoffer", sdp + 1);
        size_t an = reoffer_answer(s, sdp, ans, sizeof ans, talk, sizeof talk);
        struct tbuf t = { out, 0, cap }; uint8_t ok = 0;
        tput(&t, 1, id, 16); tput(&t, 2, ans, an); tput(&t, 3, &ok, 1);
        if (!an || t.n > cap) { say("webrtc %s: reoffer not understood (%ld bytes of SDP)", tag(s), sl); return status_only(out, cap, id, 3, 3); }
        s->sdp_version++;
        say("webrtc %s: reoffer answered, the viewer's microphone section %s%s", tag(s), talk, s->mic_sections ? ", with an SSRC of ours for the reports on it" : "");
        return t.n;
    }
    case WR_UPDATE: {
        size_t i = 0; uint8_t tmp[160]; long l; char kids[120] = ""; size_t kl = 0; int add = 0, del = 0, full = 0;
        while ((l = tlv_next(b, n, &i, 2, tmp, sizeof tmp)) >= 0) {
            uint8_t key[64], kb[8] = { 0 };
            long n1 = tlv_get(tmp, (size_t)l, 1, key, sizeof key), n2 = tlv_get(tmp, (size_t)l, 2, kb, sizeof kb);
            if (n1 < 16 || n2 < 1) { say("webrtc %s: update session: a receive key without key or KID", tag(s)); continue; }
            uint64_t kid = 0; for (long k = n2 - 1; k >= 0; k--) kid = kid << 8 | kb[k];
            if (talk_key_add(s, kid, key, (size_t)n1)) add++; else full++;
            memset(key, 0, sizeof key);
            kl += (size_t)snprintf(kids + kl, kl < sizeof kids ? sizeof kids - kl : 0, " +%llx", (unsigned long long)kid);
        }
        memset(tmp, 0, sizeof tmp);
        for (i = 0; (l = tlv_next(b, n, &i, 3, tmp, sizeof tmp)) >= 0; ) {
            uint8_t kb[8] = { 0 }; long n2 = tlv_get(tmp, (size_t)l, 1, kb, sizeof kb);
            if (n2 < 1) continue;
            uint64_t kid = 0; for (long k = n2 - 1; k >= 0; k--) kid = kid << 8 | kb[k];
            del += talk_key_remove(s, kid);
            kl += (size_t)snprintf(kids + kl, kl < sizeof kids ? sizeof kids - kl : 0, " -%llx", (unsigned long long)kid);
        }
        say("webrtc %s: update session, %d receive keys added, %d removed%s, KIDs%s", tag(s), add, del, full ? ", some refused (no room)" : "", kl ? kids : " none");
        return status_only(out, cap, id, 2, full ? 3 : 0);
    }
    }
    return status_only(out, cap, id, 2, 3);
}

/* ---- ICE ---- */
static void send_check(struct session *s, struct cand *c)
{
    uint8_t b[700]; struct stun_msg m; char user[300];
    rnd(c->tid, 12);
    stun_begin(&m, b, sizeof b, STUN_BINDING_REQUEST, c->tid);
    int un = snprintf(user, sizeof user, "%s:%s", s->rufrag, s->ufrag);
    stun_attr(&m, STUN_USERNAME, user, (size_t)un, 0);
    stun_attr32(&m, STUN_PRIORITY, PRFLX_PRIORITY);
    if (s->controlling) { stun_attr64(&m, STUN_ICE_CONTROLLING, s->tiebreak); stun_attr(&m, STUN_USE_CANDIDATE, 0, 0, 0); }
    else stun_attr64(&m, STUN_ICE_CONTROLLED, s->tiebreak);
    stun_integrity(&m, s->rpwd, strlen(s->rpwd)); stun_fingerprint(&m);
    size_t n = stun_end(&m);
    if (n && sendto(s->fd, b, n, 0, (struct sockaddr *)&c->a, sizeof c->a) < 0) { s->send_err++; s->last_errno = errno; }
}

static void reply(struct session *s, const uint8_t *tid, const struct sockaddr_in *to, int error)
{
    uint8_t b[200]; struct stun_msg m;
    stun_begin(&m, b, sizeof b, error ? STUN_BINDING_ERROR : STUN_BINDING_SUCCESS, tid);
    if (error) { uint8_t e[20] = { 0, 0, (uint8_t)(error / 100), (uint8_t)(error % 100), 'R', 'o', 'l', 'e', ' ', 'C', 'o', 'n', 'f', 'l', 'i', 'c', 't' }; stun_attr(&m, STUN_ERROR_CODE, e, 17, 0); }
    else stun_xor_address(&m, ntohl(to->sin_addr.s_addr), ntohs(to->sin_port));
    stun_integrity(&m, s->pwd, strlen(s->pwd)); stun_fingerprint(&m);
    size_t n = stun_end(&m);
    if (n) sendto(s->fd, b, n, 0, (const struct sockaddr *)to, sizeof *to);
}

static void use_pair(struct session *s, struct cand *c, const char *why)
{
    int i = (int)(c - s->c);
    if (s->selected && s->sel == i) return;
    s->sel = i; s->selected = 1; s->to = c->a;
    say("webrtc %s: ICE pair to %s (%s)", tag(s), addr(&c->a), why);
}

static void on_stun(struct session *s, const uint8_t *b, size_t n, const struct sockaddr_in *from)
{
    uint16_t t = stun_type(b), ul, l1, l2, l3;
    if (t == STUN_BINDING_REQUEST) {
        const uint8_t *u = stun_find(b, n, STUN_USERNAME, &ul);
        size_t own = strlen(s->ufrag);
        if (!u || ul <= own || memcmp(u, s->ufrag, own) || u[own] != ':' || !stun_verify(b, n, s->pwd, strlen(s->pwd))) { s->bad_stun++; return; }
        if (s->answered && (ul != own + 1 + strlen(s->rufrag) || memcmp(u + own + 1, s->rufrag, ul - own - 1))) { s->bad_stun++; return; }   /* ours:theirs, all of it */
        const uint8_t *ctl = stun_find(b, n, STUN_ICE_CONTROLLING, &l1), *ctd = stun_find(b, n, STUN_ICE_CONTROLLED, &l2);
        if (s->controlling && ctl && l1 == 8) {                 /* RFC 8445 7.3.1.1 */
            if (s->tiebreak >= be64(ctl)) { reply(s, b + 8, from, 487); return; }
            s->controlling = 0; say("webrtc %s: ICE role conflict, now controlled", tag(s));
        } else if (!s->controlling && ctd && l2 == 8) {
            if (s->tiebreak < be64(ctd)) { reply(s, b + 8, from, 487); return; }
            s->controlling = 1; say("webrtc %s: ICE role conflict, now controlling", tag(s));
        }
        reply(s, b + 8, from, 0);
        s->stun_in++; s->last_rx_us = now_us();
        struct cand *c = cand_for(s, from, 1);
        if (!c) return;
        if (!s->controlling && stun_find(b, n, STUN_USE_CANDIDATE, &l3)) use_pair(s, c, "nominated by the peer");
        else if (s->answered && !c->ok) c->next_us = 0;                             /* a triggered check */
        return;
    }
    if (t != STUN_BINDING_SUCCESS && t != STUN_BINDING_ERROR) return;
    struct cand *c = 0;
    s->rx_resp++;
    for (int i = 0; i < s->nc; i++) if (!memcmp(s->c[i].tid, b + 8, 12)) c = &s->c[i];
    if (!c || !s->answered || !stun_verify(b, n, s->rpwd, strlen(s->rpwd))) {
        s->rx_resp_bad++;
        if (!s->told_resp++) {
            const uint8_t *e = stun_find(b, n, STUN_ERROR_CODE, &l1);
            say("webrtc %s: a STUN %s from %s %s: %s, error code %d", tag(s), t == STUN_BINDING_SUCCESS ? "success" : "error",
                c && c->a.sin_addr.s_addr == from->sin_addr.s_addr ? "the candidate" : "elsewhere", c ? "matching a check" : "matching no check",
                !s->answered ? "before the answer" : stun_verify(b, n, s->rpwd, strlen(s->rpwd)) ? "it verifies" : "it fails the password check",
                e && l1 >= 4 ? e[2] * 100 + e[3] : 0);
        }
        return;
    }
    if (t == STUN_BINDING_ERROR) {
        const uint8_t *e = stun_find(b, n, STUN_ERROR_CODE, &l1);
        if (e && l1 >= 4 && e[2] * 100 + e[3] == 487) { s->controlling = !s->controlling; c->next_us = 0; say("webrtc %s: told of an ICE role conflict, now %s", tag(s), s->controlling ? "controlling" : "controlled"); }
        return;
    }
    c->ok = 1; s->check_ok++; s->last_rx_us = now_us();
    if (s->controlling) use_pair(s, c, "our check succeeded");
}

/* ---- RTCP from the peer ---- */
/* Each kind of RTCP packet the peer sends is logged once: its type, who sent it and about which stream */
static void rtcp_seen(struct session *s, const uint8_t *p, uint32_t n)
{
    uint32_t fmt = p[0] & 31, pt = p[1], from = n >= 8 ? (uint32_t)p[4] << 24 | p[5] << 16 | p[6] << 8 | p[7] : 0, about = 0;
    uint32_t at = pt == 200 ? 28 : pt == 201 || pt == 205 || pt == 206 ? 8 : 0;
    if (at && n >= at + 4 && (pt > 201 || fmt)) about = (uint32_t)p[at] << 24 | p[at + 1] << 16 | p[at + 2] << 8 | p[at + 3];
    for (int i = 0; i < s->nseen; i++) if (s->seen[i].kind == (pt << 8 | fmt) && s->seen[i].from == from && s->seen[i].about == about) return;
    if (s->nseen == RTCP_KINDS) return;
    s->seen[s->nseen].kind = (uint16_t)(pt << 8 | fmt); s->seen[s->nseen].from = from; s->seen[s->nseen++].about = about;
    say("webrtc %s: RTCP type %u (count or format %u) from %08x about %08x, %u bytes, first of its kind %.1f s in", tag(s), pt, fmt, from, about, n,
        (now_us() - s->connect_us) / 1e6);
}

static void on_rtcp(struct session *s, uint8_t *b, size_t n)
{
    uint32_t len = s->connected ? srtcp_unprotect(&s->in, b, (uint32_t)n) : 0;
    if (!len) return;
    s->last_rx_us = now_us();
    for (uint32_t i = 0; i + 4 <= len; ) {
        uint32_t words = (uint32_t)b[i + 2] << 8 | b[i + 3], end = i + 4 * (words + 1), fmt = b[i] & 31, pt = b[i + 1];
        if (end > len) break;
        rtcp_seen(s, b + i, end - i);
        if (pt == 201) { s->rr++; viewer_rtcp(&s->reports, b + i, end - i, 90000); }
        else if (pt == 200 && end - i >= 28) {                   /* a microphone stream's sender report, for LSR and DLSR */
            uint32_t from = (uint32_t)b[i + 4] << 24 | b[i + 5] << 16 | b[i + 6] << 8 | b[i + 7];
            for (int t = 0; t < TALK_STREAMS; t++) if (s->ti[t].used && s->ti[t].ssrc == from) {
                s->ti[t].lsr = (uint32_t)b[i + 10] << 24 | b[i + 11] << 16 | b[i + 12] << 8 | b[i + 13]; s->ti[t].sr_us = s->last_rx_us;
            }
        }
        else if (pt == 203) {
            int mic = fmt > 0;                                   /* a BYE naming only microphone streams ends Talk, not the session */
            for (uint32_t k = 0; k < fmt && mic; k++) {
                uint32_t at = i + 4 + 4 * k, ssrc = at + 4 <= end ? (uint32_t)b[at] << 24 | b[at + 1] << 16 | b[at + 2] << 8 | b[at + 3] : 0;
                int found = 0;
                for (int t = 0; t < TALK_STREAMS; t++) if (s->ti[t].used && s->ti[t].ssrc == ssrc) found = 1;
                mic = found && at + 4 <= end;
            }
            if (!mic) { close_session(s, "BYE from the peer"); return; }
            for (uint32_t k = 0; k < fmt; k++) talk_bye(s, (uint32_t)b[i + 4 + 4 * k] << 24 | b[i + 5 + 4 * k] << 16 | b[i + 6 + 4 * k] << 8 | b[i + 7 + 4 * k]);
        }
        else if (pt == 205 && fmt == 1)
            for (uint32_t k = i + 12; k + 4 <= end; k += 4) { uint16_t blp = (uint16_t)(b[k + 2] << 8 | b[k + 3]); s->nacks += 1 + (unsigned)__builtin_popcount(blp); }
        else if (pt == 206 && (fmt == 1 || fmt == 4)) {
            if (fmt == 1) s->plis++; else s->firs++;
            want_key(s);                                         /* frames keep going: the viewer decodes again from the key frame */
        } else if (pt == 206 && fmt == 15 && end - i >= 20 && !memcmp(b + i + 12, "REMB", 4)) {
            unsigned kbit = (unsigned)(((uint64_t)((b[i + 17] & 3) << 16 | b[i + 18] << 8 | b[i + 19]) << (b[i + 17] >> 2)) / 1000);
            if (!s->remb_min || kbit < s->remb_min) s->remb_min = kbit;
            if (kbit > s->remb_max) s->remb_max = kbit;
        }
        i = end;
    }
}

/* ---- the viewer's microphone (Talk) ---- */
static int talk_key_add(struct session *s, uint64_t kid, const uint8_t *key, size_t n)
{
    struct talk_key *k = 0;
    for (int i = 0; i < TALK_KEYS && !k; i++) if (s->rk[i].used && s->rk[i].kid == kid) k = &s->rk[i];
    for (int i = 0; i < TALK_KEYS && !k; i++) if (!s->rk[i].used) k = &s->rk[i];
    if (!k) return 0;
    if (k->used && k->n == n && !memcmp(k->key, key, n)) return 1;
    memset(k, 0, sizeof *k);
    k->used = 1; k->kid = kid; k->n = (uint8_t)n; memcpy(k->key, key, n);
    for (int i = 0; i < TALK_STREAMS; i++) if (s->ti[i].keyed && s->ti[i].kid == kid) s->ti[i].keyed = 0;   /* derive again */
    return 1;
}

static int talk_key_remove(struct session *s, uint64_t kid)
{
    int found = 0;
    for (int i = 0; i < TALK_KEYS; i++) if (s->rk[i].used && s->rk[i].kid == kid) { memset(&s->rk[i], 0, sizeof s->rk[i]); found = 1; }
    for (int i = 0; i < TALK_STREAMS; i++) if (s->ti[i].keyed && s->ti[i].kid == kid) { memset(&s->ti[i].k, 0, sizeof s->ti[i].k); s->ti[i].keyed = 0; }
    return found;
}

/* The stream's keys for this KID, from the viewer's key and the stream's SSRC as for our own streams.
 * The suite is the audio one, 0x0008; the others are tried once in case the viewer uses them. */
static int talk_keys(struct session *s, struct talk_in *t, uint64_t kid, const uint8_t *f, uint32_t n, uint8_t *out, size_t cap, long *got)
{
    const struct talk_key *k = 0;
    for (int i = 0; i < TALK_KEYS; i++) if (s->rk[i].used && s->rk[i].kid == kid) k = &s->rk[i];
    if (!k) return -1;
    static const int suites[3] = { SFRAME_AUDIO_SUITE, 0x0007, SFRAME_VIDEO_SUITE };
    uint8_t base[64];
    if (sframe_stream_key(base, k->key, k->n, t->ssrc)) return -1;
    for (int i = 0; i < 3; i++) {
        if (sframe_keys(&t->k, suites[i], base, 64, kid)) continue;
        if ((*got = sframe_open(&t->k, 0, 0, f, n, out, cap)) >= 0) {
            memset(base, 0, sizeof base);
            t->key_slot = (int)(k - s->rk); t->keyed = 1; t->kid = kid; t->suite = suites[i];
            if (i) say("webrtc %s: the viewer's microphone uses SFrame suite %04x", tag(s), suites[i]);
            return 0;
        }
    }
    memset(base, 0, sizeof base); memset(&t->k, 0, sizeof t->k);
    t->keyed = 0;
    return -2;
}

/* The voice stream: the one the hub's reoffer names once a frame of it has opened. Until then, once each
 * stream has TALK_PROBE packets, one on payload type 119 before any other, then the one with the bigger frames. */
static void talk_pick(struct session *s)
{
    int best = -1, named = 0;
    for (int i = 0; i < TALK_STREAMS && best < 0; i++)
        if (s->ti[i].used && s->ti[i].opened && listed(s->mic_ssrc, s->ti[i].ssrc)) { best = i; named = 1; }
    for (int i = 0; i < TALK_STREAMS && !named; i++) {
        const struct talk_in *t = &s->ti[i], *b = best < 0 ? 0 : &s->ti[best];
        if (!t->used) continue;
        if (t->packets < TALK_PROBE) return;
        if (!t->opened) continue;
        if (!b || ((t->pt == 119) != (b->pt == 119) ? t->pt == 119 : (uint64_t)t->bytes * b->packets > (uint64_t)b->bytes * t->packets)) best = i;
    }
    if (best < 0 || s->voice == best + 1) return;
    if (s->voice && talk && s->talk_frames) talk((int)(s - ss), 0, 0, 0, 0);   /* another stream takes over: the decoder starts again */
    s->voice = best + 1;
    struct talk_in *v = &s->ti[best];
    v->clock = v->step == 160 ? 8000 : v->step == 320 ? 16000 : v->step == 480 ? 24000 : 48000;   /* 20 ms packets */
    int others = 0; for (int i = 0; i < TALK_STREAMS; i++) others += s->ti[i].used && i != best;
    say("webrtc %s: the viewer's microphone: voice stream %08x%s, payload type %u, %u bytes a packet, %u ticks apart (%u Hz), of %d stream%s",
        tag(s), v->ssrc, named ? " (named in the reoffer)" : "", v->pt, v->bytes / v->packets, v->step, v->clock, others + 1, others ? "s" : "");
}

static void talk_rtp(struct session *s, uint8_t *b, size_t n)
{
    uint32_t ssrc = (uint32_t)b[8] << 24 | b[9] << 16 | b[10] << 8 | b[11];
    struct talk_in *t = 0;
    for (int i = 0; i < TALK_STREAMS && !t; i++) if (s->ti[i].used && s->ti[i].ssrc == ssrc) t = &s->ti[i];
    uint32_t len;
    if (!t) {                                                    /* a new stream takes a place once a packet of it authenticates */
        if (listed(s->mic_rtx, ssrc)) return;                    /* a retransmission stream is no voice */
        for (int i = 0; i < TALK_STREAMS && !t; i++) if (!s->ti[i].used) t = &s->ti[i];
        if (!t || !(len = srtp_unprotect(&s->in, b, (uint32_t)n))) { s->talk_unknown++; return; }
        memset(t, 0, sizeof *t); t->used = 1; t->ssrc = ssrc; t->pt = b[1] & 0x7f;
    } else if (!(len = srtp_unprotect(&s->in, b, (uint32_t)n))) { t->bad_srtp++; return; }
    s->last_rx_us = now_us();
    uint32_t hl = 12 + 4 * (b[0] & 0x0f);
    if (b[0] & 0x10) hl += 4 + 4 * (b[hl + 2] << 8 | b[hl + 3]);
    if (len <= hl) return;
    uint32_t ts = (uint32_t)b[4] << 24 | b[5] << 16 | b[6] << 8 | b[7], ext = (uint32_t)replay_stream(&s->in.media_rx, ssrc)->top;
    if (!t->packets) t->first_seq = ext;
    else if (ext == t->ext_seq + 1 && ts != t->last_ts && ts - t->last_ts < 4800) t->step = ts - t->last_ts;   /* one packet's span */
    if (ext > t->ext_seq || !t->packets) t->ext_seq = ext;
    t->last_ts = ts; t->packets++; t->bytes += len - hl;
    const uint8_t *p = b + hl; uint32_t pl = len - hl;
    if (p[0] & 0x80) { t->fn = 0; t->collecting = 1; }          /* the SFrame descriptor byte: start, end */
    if (!t->collecting) return;
    if (pl - 1 > sizeof t->f - t->fn) { t->collecting = 0; t->bad_sframe++; return; }
    memcpy(t->f + t->fn, p + 1, pl - 1); t->fn += pl - 1;
    if (!(p[0] & 0x40)) return;
    t->collecting = 0;
    uint64_t kid, ctr; uint8_t opus[TALK_FRAME]; long on = -1;
    if (!sframe_parse(t->f, t->fn, &kid, &ctr)) { t->bad_sframe++; return; }
    if (!t->keyed || t->kid != kid) {
        int r = talk_keys(s, t, kid, t->f, t->fn, opus, sizeof opus, &on);
        if (r == -1) { if (!t->unkeyed++) say("webrtc %s: microphone stream %08x uses KID %llx, which no Update Session gave", tag(s), ssrc, (unsigned long long)kid); return; }
        if (r) { t->bad_sframe++; return; }
    } else if ((on = sframe_open(&t->k, 0, 0, t->f, t->fn, opus, sizeof opus)) < 0) { t->bad_sframe++; return; }
    if (!replay_accept(replay_stream(&s->rk[t->key_slot].frames, ssrc), ssrc, ctr)) { t->bad_sframe++; return; }
    if (!t->opened++ && !s->voice) say("webrtc %s: first microphone frame opened: stream %08x, KID %llx, %ld bytes of Opus", tag(s), ssrc, (unsigned long long)kid, on);
    if (!s->voice || (t != &s->ti[s->voice - 1] && listed(s->mic_ssrc, ssrc) && !listed(s->mic_ssrc, s->ti[s->voice - 1].ssrc))) talk_pick(s);
    if (s->voice && t == &s->ti[s->voice - 1] && talk) { talk((int)(s - ss), opus, (size_t)on, ts, t->clock); s->talk_frames++; }
}

/* A microphone stream the viewer said BYE to: forgotten; if it was the voice, Talk ends until another is picked */
static void talk_bye(struct session *s, uint32_t ssrc)
{
    for (int i = 0; i < TALK_STREAMS; i++) {
        struct talk_in *t = &s->ti[i];
        if (!t->used || t->ssrc != ssrc) continue;
        if (s->voice == i + 1) { s->voice = 0; if (talk && s->talk_frames) talk((int)(s - ss), 0, 0, 0, 0); }
        say("webrtc %s: BYE for microphone stream %08x after %u packets", tag(s), ssrc, t->packets);
        memset(t, 0, sizeof *t);
    }
}

/* Reception report blocks for the viewer's microphone streams: all of them (section < 0, for the audio
 * sender report), or those of one microphone section, the streams no section names going with the first */
static uint32_t talk_reports(struct session *s, uint8_t *p, uint32_t cap, int section)
{
    uint32_t n = 0;
    for (int i = 0; i < TALK_STREAMS && n + 24 <= cap; i++) {
        struct talk_in *t = &s->ti[i];
        if (!t->used || !t->packets) continue;
        int of = -1;
        for (int k = 0; k < TALK_STREAMS; k++) if (s->mic_ssrc[k] && s->mic_ssrc[k] == t->ssrc) of = k;
        if (section >= 0 && (of < 0 ? 0 : of) != section) continue;
        uint32_t expected = t->ext_seq - t->first_seq + 1, received = t->packets, lost = expected > received ? expected - received : 0;
        uint32_t ei = expected - t->prior_expected, ri = received - t->prior_received, li = ei > ri ? ei - ri : 0;
        t->prior_expected = expected; t->prior_received = received;
        put32(p + n, t->ssrc); put32(p + n + 4, (ei ? li >= ei ? 255 : (li << 8) / ei : 0) << 24 | (lost & 0xffffff)); put32(p + n + 8, t->ext_seq);
        put32(p + n + 12, 0); put32(p + n + 16, t->lsr);
        put32(p + n + 20, t->lsr ? (uint32_t)((now_us() - t->sr_us) * 65536 / 1000000) : 0);
        n += 24;
    }
    return n;
}

static void on_packet(struct session *s, uint8_t *b, size_t n, const struct sockaddr_in *from)
{
    s->rx++;
    if (stun_is(b, n)) { on_stun(s, b, n, from); return; }
    if (dtls_is(b, n)) {
        s->dtls_to = *from; s->dtls_in++;
        if (!s->dtls) {                                          /* before the answer: keep the ClientHello */
            if (s->nearly < EARLY_RECORDS && n <= sizeof s->early[0]) { memcpy(s->early[s->nearly], b, n); s->early_n[s->nearly++] = (uint16_t)n; }
            return;
        }
        after_dtls(s, dtls_feed(s->dtls, b, n));
        return;
    }
    if (n >= 12 && b[0] >= 128 && b[0] <= 191) {
        if (b[1] >= 192 && b[1] <= 223) on_rtcp(s, b, n);
        else {                                                   /* the viewer's microphone */
            if (!s->rtp_in++) say("webrtc %s: first packet from the viewer: payload type %u, SSRC %08x, %zu bytes", tag(s), b[1] & 0x7f,
                                  (unsigned)b[8] << 24 | b[9] << 16 | b[10] << 8 | b[11], n);
            if (s->connected) talk_rtp(s, b, n);
        }
        return;
    }
    s->rx_other++;
}

int wr_fds(struct pollfd *p, int max)
{
    int k = 0;
    for (int i = 0; i < MAX_SESSIONS && k < max; i++) if (ss[i].used) { p[k].fd = ss[i].fd; p[k].events = POLLIN; p[k++].revents = 0; }
    return k;
}

void wr_input(const struct pollfd *p, int n)
{
    static uint8_t b[2048];
    for (int k = 0; k < n; k++) {
        if (!(p[k].revents & POLLIN)) continue;
        for (int i = 0; i < MAX_SESSIONS; i++) {
            struct session *s = &ss[i];
            if (!s->used || s->fd != p[k].fd) continue;
            struct sockaddr_in from; socklen_t fl; ssize_t got;
            while (s->used && (fl = sizeof from, got = recvfrom(s->fd, b, sizeof b, MSG_DONTWAIT, (struct sockaddr *)&from, &fl)) > 0)
                on_packet(s, b, (size_t)got, &from);
        }
    }
}

/* ---- media ---- */
static void pace(uint32_t bytes)
{
    uint64_t now = now_us();
    if (pace_us + BURST_US < now) pace_us = now - BURST_US;
    pace_us += (uint64_t)bytes * 8 / rate;
    if (pace_us > now) usleep((useconds_t)(pace_us - now));
}

static uint64_t ntp_now(void)
{
    struct timeval tv; gettimeofday(&tv, 0);
    return (uint64_t)(tv.tv_sec + 2208988800u) << 32 | (uint64_t)tv.tv_usec * 4294967296ull / 1000000;
}

/* SDES with one chunk, CNAME "hk3", padded to 32 bits: 16 bytes */
static uint32_t sdes(uint8_t *p, uint32_t ssrc)
{
    static const uint8_t item[8] = { 1, 3, 'h', 'k', '3', 0, 0, 0 };
    p[0] = 0x81; p[1] = 202; p[2] = 0; p[3] = 3;
    put32(p + 4, ssrc); memcpy(p + 8, item, 8);
    return 16;
}

static void sender_report(struct session *s, struct srtp *ctx, uint32_t ssrc, uint32_t ts, uint32_t packets, uint32_t octets)
{
    uint8_t p[28 + 24 * TALK_STREAMS + 16 + 16] = { 0x80, 200, 0, 6 };
    uint64_t ntp = ntp_now();
    put32(p + 4, ssrc); put32(p + 8, (uint32_t)(ntp >> 32)); put32(p + 12, (uint32_t)ntp);
    put32(p + 16, ts); put32(p + 20, packets); put32(p + 24, octets);
    uint32_t n = 28;
    if (ssrc == s->assrc && !s->mic_sections) {                  /* reports on the viewer's microphone, until a section of its own has an SSRC of ours */
        uint32_t r = talk_reports(s, p + n, 24 * TALK_STREAMS, -1);
        p[0] = (uint8_t)(0x80 | r / 24); p[3] = (uint8_t)(6 + r / 4); n += r;
    }
    if (s->sdes) n += sdes(p + n, ssrc);
    n = srtcp_protect(ctx, p, n);
    if (sendto(s->fd, p, n, 0, (struct sockaddr *)&s->to, sizeof s->to) < 0) { s->media_send_err++; s->last_errno = errno; }
}

/* A receiver report with SDES from each microphone section's SSRC of ours: the hub's stack hands RTCP
 * to a track by the SSRCs our description names for its section */
static void receiver_reports(struct session *s)
{
    for (int i = 0; i < s->mic_sections; i++) {
        uint8_t p[8 + 24 * TALK_STREAMS + 16 + 16] = { 0x80, 201, 0, 1 };
        uint32_t ssrc = s->mssrc + (uint32_t)i, r = talk_reports(s, p + 8, 24 * TALK_STREAMS, i), n = 8 + r;
        put32(p + 4, ssrc);
        p[0] = (uint8_t)(0x80 | r / 24); p[3] = (uint8_t)(1 + r / 4);
        n += sdes(p + n, ssrc);
        n = srtcp_protect(&s->aout, p, n);
        if (sendto(s->fd, p, n, 0, (struct sockaddr *)&s->to, sizeof s->to) < 0) { s->media_send_err++; s->last_errno = errno; }
        else s->mic_rrs++;
    }
}

static void send_sr(struct session *s)
{
    sender_report(s, &s->out, s->vssrc, s->ts_base + (uint32_t)((now_us() - s->media_us) * 9 / 100), s->packets, s->octets);
}

/* One 20 ms Opus packet on the audio track, sealed under the audio SFrame key */
#define OPUS_MAX 400
static void send_opus(struct session *s, const uint8_t *opus, size_t on)
{
    uint8_t sf[OPUS_MAX + 48], p[12 + 1 + OPUS_MAX + 48 + 16];
    size_t sn = on <= OPUS_MAX ? sframe_seal(&s->ak, s->actr++, 0, 0, opus, on, sf, sizeof sf) : 0;
    if (!sn) return;
    uint32_t ts = s->abase + 960 * s->apackets;
    p[0] = 0x80; p[1] = (uint8_t)(AUDIO_PT | (s->apackets ? 0 : 0x80));
    p[2] = (uint8_t)(s->aseq >> 8); p[3] = (uint8_t)s->aseq; s->aseq++;
    put32(p + 4, ts); put32(p + 8, s->assrc);
    p[12] = 0xc0;                                                /* one slice: start and end */
    memcpy(p + 13, sf, sn);
    uint32_t n = srtp_protect(&s->aout, p, (uint32_t)(13 + sn));
    if (sendto(s->fd, p, n, 0, (struct sockaddr *)&s->to, sizeof s->to) < 0) { s->media_send_err++; s->last_errno = errno; }
    else s->bytes += n;
    s->apackets++; s->aoctets += (uint32_t)(1 + sn);
    s->alast_ts = ts; s->alast_us = now_us();
}

/* The camera's sound: a packet from sound.c goes to every session that takes audio */
void wr_sound(const uint8_t *opus, size_t n)
{
    for (int i = 0; i < MAX_SESSIONS; i++) {
        struct session *s = &ss[i];
        if (!s->used || !s->connected || !s->silence) continue;
        if (!s->sounds++) say("webrtc %s: the camera's sound takes the place of the silence, %zu bytes in the first packet", tag(s), n);
        send_opus(s, opus, n);
        s->sound_us = s->alast_us;
    }
}

void wr_set_sound(void (*pump)(void)) { sound_pump = pump; }

int wr_wants_sound(void)
{
    for (int i = 0; i < MAX_SESSIONS; i++) if (ss[i].used && ss[i].connected && ss[i].silence) return 1;
    return 0;
}

/* Silence while the camera's sound is not coming: 20 ms of it (one CELT frame, as WebRTC stacks send
 * when muted) whenever one is due, also between the packets of a long video burst */
static void audio_tick(struct session *s)
{
    static const uint8_t quiet[3] = { 0xf8, 0xff, 0xfe };
    if (!s->connected || !s->silence) return;
    uint64_t now = now_us();
    if (s->sound_us && now - s->sound_us < SOUND_GAP_MS * 1000ull) { s->audio_next_us = s->sound_us + SOUND_GAP_MS * 1000ull; return; }
    for (int k = 0; k < 5 && now >= s->audio_next_us; k++) { send_opus(s, quiet, sizeof quiet); s->audio_next_us += 20000; s->silent++; }
    if (now > s->audio_next_us + 200000) s->audio_next_us = now;            /* a stall: carry on from now */
}

/* Annex B to 4-byte lengths, parameter sets kept in band, access unit delimiters dropped */
static size_t to_au(const uint8_t *b, uint32_t n, uint8_t *out, size_t cap)
{
    size_t k = 0; uint32_t i = 0, start = 0; int open = 0;
    for (;;) {
        int sc = i + 3 <= n && b[i] == 0 && b[i + 1] == 0 && b[i + 2] == 1;
        if (sc || i + 3 > n) {
            if (open) {
                uint32_t end = sc ? i : n;
                while (end > start && !b[end - 1] && sc) end--;
                if (end > start + 1 && ((b[start] >> 1) & 0x3f) != 35) {
                    if (k + 4 + (end - start) > cap) return 0;
                    put32(out + k, end - start); memcpy(out + k + 4, b + start, end - start); k += 4 + (end - start);
                }
            }
            if (!sc) break;
            i += 3; start = i; open = 1;
        } else i++;
    }
    return k;
}

int wr_streaming(void)
{
    int k = 0;
    for (int i = 0; i < MAX_SESSIONS; i++) k += ss[i].used && ss[i].connected;
    return k;
}

int wr_need_rewind(void)
{
    int waiting = 0, due = 0;
    uint64_t now = now_us();
    for (int i = 0; i < MAX_SESSIONS; i++) {
        struct session *s = &ss[i];
        if (!s->used || !s->connected) continue;
        if (s->need_key != 1) return 0;                         /* someone is already streaming from the cursor */
        waiting++;
        if (!s->rewound && now - s->connect_us > KEY_WAIT_MS * 1000ull) due = 1;
    }
    if (!waiting || !due) return 0;
    for (int i = 0; i < MAX_SESSIONS; i++) if (ss[i].used && ss[i].connected) ss[i].rewound = 1;
    return 1;
}

void wr_frame(const uint8_t *b, uint32_t len, uint64_t pts, int key)
{
    if (!wr_streaming()) return;
    if (!au || !sealed) {                                        /* both or neither */
        uint8_t *a = malloc(AU_MAX), *b2 = malloc(AU_MAX + 64);
        if (!a || !b2) { free(a); free(b2); say("webrtc: no memory for frames"); return; }
        au = a; sealed = b2;
    }
    size_t an = to_au(b, len, au, AU_MAX);
    for (int i = 0; i < MAX_SESSIONS; i++) {
        struct session *s = &ss[i];
        if (!s->used || !s->connected) continue;
        if (!an) {
            s->skipped++;
            if (!s->bad_au++) say("webrtc %s: a frame with no NAL units (%u bytes, %s, starts %02x %02x %02x %02x)", tag(s), len,
                                  key ? "key" : "not key", len > 0 ? b[0] : 0, len > 1 ? b[1] : 0, len > 2 ? b[2] : 0, len > 3 ? b[3] : 0);
            continue;
        }
        if (s->need_key && !key) { s->skipped++; s->wait_skips++; continue; }
        if (s->need_key) say("webrtc %s: first frame %.2f s after connecting, %s", tag(s), (now_us() - s->connect_us) / 1e6,
                             s->rewound ? "the last key frame, replayed" : "a fresh key frame");
        s->need_key = 0;
        size_t sn = sframe_seal(&s->vk, s->ctr++, 0, 0, au, an, sealed, AU_MAX + 64);
        if (!sn) continue;
        uint64_t now = now_us(); uint32_t ts;
        if (!s->media_us) { s->media_us = now; ts = s->ts_base; }
        else {                                                   /* the frames' own spacing, held near the clock */
            uint32_t wall = s->ts_base + (uint32_t)((now - s->media_us) * 9 / 100);
            ts = stamp_next(s->last_ts, s->last_pts, pts, wall, STAMP_AHEAD, s->old_stamps ? STAMP_AHEAD : STAMP_BEHIND);
            if ((int32_t)(wall - ts) > (int32_t)(s->late_ms * 90)) s->late_ms = (wall - ts) / 90;
        }
        s->last_pts = pts;
        const size_t chunk = RTP_PAYLOAD - 1;
        for (size_t off = 0; off < sn && s->used; off += chunk) {
            size_t c = sn - off < chunk ? sn - off : chunk;
            int last = off + c >= sn;
            uint8_t p[12 + 8 + RTP_PAYLOAD + 16];
            uint32_t h = 12;
            p[0] = 0x80; p[1] = (uint8_t)(VIDEO_PT | (last ? 0x80 : 0));
            p[2] = (uint8_t)(s->seq >> 8); p[3] = (uint8_t)s->seq; s->seq++;
            put32(p + 4, ts); put32(p + 8, s->vssrc);
            if (s->rid) {                                        /* RFC 8285 one-byte extension: id 1 (rtp-stream-id) = "1" */
                static const uint8_t ext[8] = { 0xbe, 0xde, 0, 1, 0x10, '1', 0, 0 };
                p[0] |= 0x10; memcpy(p + 12, ext, 8); h = 20;
            }
            p[h] = (uint8_t)((off == 0 ? 0x80 : 0) | (last ? 0x40 : 0));
            memcpy(p + h + 1, sealed + off, c);
            uint32_t pn = srtp_protect(&s->out, p, (uint32_t)(h + 1 + c));
            pace(pn);
            if (sendto(s->fd, p, pn, 0, (struct sockaddr *)&s->to, sizeof s->to) < 0) { s->media_send_err++; s->last_errno = errno; }
            else s->bytes += pn;
            s->packets++; s->octets += (uint32_t)(1 + c);         /* the sequence number is used either way */
            if (sound_pump) sound_pump();
            audio_tick(s);
        }
        s->last_ts = ts; s->frames++;
    }
}

void wr_tick(void)
{
    for (int i = 0; i < MAX_SESSIONS; i++) {
        struct session *s = &ss[i];
        if (!s->used) continue;
        uint64_t now = now_us();
        if (!s->answered) { if (now - s->solicit_us > UNANSWERED_MS * 1000ull) close_session(s, "no answer in 60 s"); continue; }
        if (!s->connected && now - s->answer_us > CONNECT_MS * 1000ull) { close_session(s, "not connected 30 s after the answer"); continue; }
        if (s->connected && now - s->last_rx_us > CONSENT_LOST_MS * 1000ull) { close_session(s, "nothing from the peer for 30 s"); continue; }
        if (!s->selected || !s->connected)
            for (int k = 0; k < s->nc; k++) {
                struct cand *c = &s->c[k];
                if (c->ok && (s->selected || !s->controlling)) continue;
                if (now < c->next_us) continue;
                send_check(s, c); s->checks++; c->tries++;
                c->next_us = now + (c->tries < CHECK_FAST ? CHECK_MS : CHECK_SLOW_MS) * 1000ull;
            }
        if (s->selected && s->connected && now - s->consent_us > CONSENT_MS * 1000ull) { send_check(s, &s->c[s->sel]); s->consent_us = now; }
        if (s->dtls && !s->connected) { after_dtls(s, dtls_tick(s->dtls)); if (!s->used) continue; }
        if (s->connected && s->media_us && now - s->sr_us > SR_MS * 1000ull) { send_sr(s); s->sr_us = now; }
        if (s->connected && s->silence) {
            audio_tick(s);
            now = now_us();
            if (now - s->asr_us > SR_MS * 1000ull) {
                sender_report(s, &s->aout, s->assrc, s->apackets ? s->alast_ts + (uint32_t)((now - s->alast_us) * 48 / 1000) : s->abase, s->apackets, s->aoctets);
                s->asr_us = now;
            }
        }
        if (s->connected && s->mic_sections && now - s->mrr_us > SR_MS * 1000ull) { receiver_reports(s); s->mrr_us = now; }
        if (s->connected && now - s->stats_us > STATS_MS * 1000ull) {
            say("webrtc %s: %u frames, %u skipped, %.0f kbit/s over the last %u s, %u NACKed packets, %u PLI, %u FIR, %u key frames asked for, %u RR, "
                "REMB %u-%u kbit/s, %u packets from the viewer, %u microphone frames handed on, %u send errors%s",
                tag(s), s->frames, s->skipped, (s->bytes - s->stats_bytes) * 8.0 / ((now - s->stats_us) / 1e6) / 1000, STATS_MS / 1000, s->nacks, s->plis,
                s->firs, s->key_asks, s->rr, s->remb_min, s->remb_max, s->rtp_in, s->talk_frames, s->media_send_err,
                s->media_send_err ? (s->last_errno == ENOBUFS || s->last_errno == EAGAIN ? " (socket buffer full)" : " (see errno)") : "");
            say("webrtc %s: the viewer reports %u%% lost at worst, %u packets lost in all, jitter %u ms; frames stamped up to %u ms behind the clock%s",
                tag(s), s->reports.lost_worst, s->reports.lost_total, s->reports.jitter_ms, s->late_ms, s->old_stamps ? " (stamps as v1.2)" : "");
            s->reports.lost_worst = 0; s->late_ms = 0;
            s->stats_us = now; s->stats_bytes = s->bytes;
        }
    }
}

void wr_set_talk(wr_talk_fn fn) { talk = fn; }

void wr_close_all(const char *why)
{
    for (int i = 0; i < MAX_SESSIONS; i++) close_session(&ss[i], why);
}

int wr_init(const char *ip_file, unsigned rate_mbit, wr_log_fn log, unsigned keys)
{
    say = log; ip_path = ip_file; key_port = keys; if (rate_mbit) rate = rate_mbit;
    for (int i = 0; i < MAX_SESSIONS; i++) ss[i].fd = -1;
    uint64_t t = now_us();
    if (dtls_global_init()) { say("webrtc: DTLS set-up failed"); return -1; }
    say("webrtc: ready, certificate made in %.0f ms", (now_us() - t) / 1e3);
    return 0;
}
