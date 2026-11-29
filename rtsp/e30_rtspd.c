/* RTSP server for the E30 that follows one of the vendor stream buffers read-only.
 *
 *   e30_rtspd --key 0x5555888d [--pcm-key KEY] [--bind ADDR] [--port 8554] [--auth FILE]
 *   e30_rtspd --file PATH [--stats]      a saved buffer, or a file another process is filling
 *
 * FILE holds one line, user:password, and turns on Digest authentication.
 *
 * The buffer is a SysV segment: 32-byte header (word 0 is the write offset,
 * word 4 the ring size), an index of 56-byte entries, then the data ring.
 * Nothing is written to it and the vendor app is not asked for anything.
 * Video plus audio, RTP over the RTSP connection (interleaved TCP). Audio is
 * the buffer's own: AAC-LC once our pipeline has switched the app's encoder,
 * AAC-ELD before that; when the codec changes, clients are dropped so they ask
 * again. Or, when a second buffer of raw samples is given (--pcm-key or
 * --pcm-file, built with WITH_FDK), AAC-LC encoded here.
 * PCM entries are signed 16-bit mono with the sample rate in index word 4. The
 * stock app already fills such a buffer for its AI process (key 0x5555888a on
 * the camera examined), so --pcm-key can point at that.
 * Exits with status 3 when the buffer stops moving so a wrapper can find it again.
 *
 * Nothing here waits on a client. Each client has its own output queue; a frame
 * goes into it whole or not at all, and a client that cannot keep up misses
 * frames until the next key frame. A slow link must never hold up the reader:
 * if the reader falls a whole ring behind, it would be reading newer data
 * through an old index entry.
 */
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ipc.h>
#include <sys/mman.h>
#include <sys/shm.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#define MAX_CLIENTS 4
#define RTP_PAYLOAD 1400
#define STALL_MS 15000
#define OUT_QUEUE (3 * 1024 * 1024)                /* per client; about eight seconds of 4K */
#define LATE_MS 1500                               /* longer than this between reads and the reader starts again */

#include "ring.h"
#include "adts.h"

static struct ring video_ring, pcm_ring;            /* pcm_ring is optional, see --pcm-key */

/* ---- Annex B ---- */

struct nal { const uint8_t *p; uint32_t len; };

static int split_nals(const uint8_t *b, uint32_t n, struct nal *out, int max)
{
    int count = 0;
    uint32_t i = 0, start = 0;
    int open = 0;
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

static int hevc;                                    /* codec of the buffer, set from the first key frame */
static uint8_t ps[3][256]; static uint32_t ps_len[3];   /* VPS, SPS, PPS (VPS unused for H.264) */

static void note_parameter_sets(const struct nal *n, int count)
{
    int i;
    for (i = 0; i < count; i++) {
        int slot = -1, t264 = n[i].p[0] & 0x1f, t265 = (n[i].p[0] >> 1) & 0x3f;
        if (n[i].len < 2 || n[i].len > sizeof ps[0]) continue;
        if (t265 == 32 && (n[i].p[0] & 0x81) == 0 && n[i].len > 2 && n[i].p[1] == 1) { hevc = 1; slot = 0; }
        else if (hevc && t265 == 33) slot = 1;
        else if (hevc && t265 == 34) slot = 2;
        else if (!hevc && t264 == 7) slot = 1;
        else if (!hevc && t264 == 8) slot = 2;
        if (slot >= 0) { memcpy(ps[slot], n[i].p, n[i].len); ps_len[slot] = n[i].len; }
    }
}

static int is_key(const struct nal *n, int count)
{
    int i;
    for (i = 0; i < count; i++) {
        int t264 = n[i].p[0] & 0x1f, t265 = (n[i].p[0] >> 1) & 0x3f;
        if (hevc ? (t265 >= 16 && t265 <= 21) : t264 == 5) return 1;
    }
    return 0;
}

static void b64(const uint8_t *in, uint32_t n, char *out)
{
    static const char t[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    uint32_t i;
    for (i = 0; i < n; i += 3) {
        uint32_t v = in[i] << 16 | (i + 1 < n ? in[i + 1] << 8 : 0) | (i + 2 < n ? in[i + 2] : 0);
        *out++ = t[v >> 18]; *out++ = t[v >> 12 & 63];
        *out++ = i + 1 < n ? t[v >> 6 & 63] : '='; *out++ = i + 2 < n ? t[v & 63] : '=';
    }
    *out = 0;
}

/* ---- MD5 (RFC 1321), for Digest authentication ---- */

static void md5(const uint8_t *msg, size_t len, uint8_t out[16])
{
    static const uint8_t s[64] = { 7,12,17,22,7,12,17,22,7,12,17,22,7,12,17,22, 5,9,14,20,5,9,14,20,5,9,14,20,5,9,14,20,
                                   4,11,16,23,4,11,16,23,4,11,16,23,4,11,16,23, 6,10,15,21,6,10,15,21,6,10,15,21,6,10,15,21 };
    static uint32_t k[64];
    uint32_t h[4] = { 0x67452301, 0xefcdab89, 0x98badcfe, 0x10325476 }, i;
    size_t total = (len + 8) / 64 * 64 + 64, o;
    uint8_t *m = calloc(total, 1);
    uint64_t bits = (uint64_t)len * 8;
    if (!k[0]) for (i = 0; i < 64; i++) { double v = __builtin_fabs(__builtin_sin(i + 1.0)) * 4294967296.0; k[i] = (uint32_t)v; }
    if (!m) { memset(out, 0, 16); return; }
    memcpy(m, msg, len); m[len] = 0x80; memcpy(m + total - 8, &bits, 8);
    for (o = 0; o < total; o += 64) {
        uint32_t a = h[0], b = h[1], c = h[2], d = h[3], w[16];
        memcpy(w, m + o, 64);
        for (i = 0; i < 64; i++) {
            uint32_t f, g, tmp;
            if (i < 16) { f = (b & c) | (~b & d); g = i; }
            else if (i < 32) { f = (d & b) | (~d & c); g = (5 * i + 1) & 15; }
            else if (i < 48) { f = b ^ c ^ d; g = (3 * i + 5) & 15; }
            else { f = c ^ (b | ~d); g = (7 * i) & 15; }
            tmp = d; d = c; c = b; f += a + k[i] + w[g];
            b += f << s[i] | f >> (32 - s[i]); a = tmp;
        }
        h[0] += a; h[1] += b; h[2] += c; h[3] += d;
    }
    free(m);
    memcpy(out, h, 16);
}

static void md5_hex(const char *text, char hex[33])
{
    uint8_t d[16];
    int i;
    md5((const uint8_t *)text, strlen(text), d);
    for (i = 0; i < 16; i++) sprintf(hex + 2 * i, "%02x", d[i]);
}

static char auth_user[64], auth_pass[128], nonce[33];
static uint32_t audio_rate;                         /* set from the first audio entry */
static char audio_config[40];                       /* AudioSpecificConfig in hex, for the SDP */
static int pcm_mode;                                /* audio comes from the PCM buffer, encoded here */
static int audio_kind;                              /* 0 none yet, 1 the app's AAC-ELD, 2 the app's AAC-LC */
static struct adts app_audio;

/* ---- RTSP ---- */

struct client {
    int fd, playing, need_key;
    int chan[2];                                    /* interleaved channel for video, audio; -1 when not set up */
    uint16_t seq[2];
    uint32_t ssrc;
    char in[4096]; uint32_t in_len;
    uint8_t *out; uint32_t out_len;                 /* bytes accepted but not yet sent */
};
static struct client clients[MAX_CLIENTS];

static void drop(struct client *c)
{
    if (c->fd >= 0) close(c->fd);
    free(c->out);
    c->fd = -1; c->playing = 0; c->in_len = 0; c->out = NULL; c->out_len = 0;
}

static uint32_t out_room(const struct client *c) { return c->fd >= 0 && c->out ? OUT_QUEUE - c->out_len : 0; }

/* Sends what the socket will take now and keeps the rest. */
static void flush_client(struct client *c)
{
    while (c->fd >= 0 && c->out_len) {
        ssize_t w = send(c->fd, c->out, c->out_len, MSG_NOSIGNAL);
        if (w < 0 && errno == EINTR) continue;
        if (w < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) return;
        if (w <= 0) { drop(c); return; }
        memmove(c->out, c->out + w, c->out_len - w); c->out_len -= (uint32_t)w;
    }
}

/* Queues bytes for a client. Callers that send media check out_room() for the whole frame first. */
static int send_all(struct client *c, const void *buf, size_t n)
{
    if (c->fd < 0) return -1;
    if (n > out_room(c)) { drop(c); return -1; }    /* only a reply to a request can get here */
    memcpy(c->out + c->out_len, buf, n); c->out_len += (uint32_t)n;
    return 0;
}

static int send_rtp(struct client *c, int track, uint32_t ts, int marker, const uint8_t *hdr, uint32_t hdr_len,
                    const uint8_t *payload, uint32_t len)
{
    uint8_t b[4 + 12 + 4];
    uint32_t total = 12 + hdr_len + len;
    b[0] = '$'; b[1] = c->chan[track]; b[2] = total >> 8; b[3] = total;
    b[4] = 0x80; b[5] = (96 + track) | (marker ? 0x80 : 0);
    b[6] = c->seq[track] >> 8; b[7] = c->seq[track]; c->seq[track]++;
    b[8] = ts >> 24; b[9] = ts >> 16; b[10] = ts >> 8; b[11] = ts;
    b[12] = c->ssrc >> 24; b[13] = c->ssrc >> 16; b[14] = c->ssrc >> 8; b[15] = c->ssrc + track;
    memcpy(b + 16, hdr, hdr_len);
    if (send_all(c, b, 16 + hdr_len)) return -1;
    return send_all(c, payload, len);
}

static int send_nal(struct client *c, uint32_t ts, const struct nal *n, int last)
{
    uint32_t skip = hevc ? 2 : 1, off, left;
    uint8_t h[3];
    if (n->len <= RTP_PAYLOAD) return send_rtp(c, 0, ts, last, NULL, 0, n->p, n->len);
    for (off = skip, left = n->len - skip; left; ) {
        uint32_t chunk = left > RTP_PAYLOAD - 3 ? RTP_PAYLOAD - 3 : left;
        int start = off == skip, end = chunk == left;
        uint32_t hl;
        if (hevc) {
            h[0] = (n->p[0] & 0x81) | 49 << 1; h[1] = n->p[1];
            h[2] = (start ? 0x80 : 0) | (end ? 0x40 : 0) | ((n->p[0] >> 1) & 0x3f); hl = 3;
        } else {
            h[0] = (n->p[0] & 0xe0) | 28;
            h[1] = (start ? 0x80 : 0) | (end ? 0x40 : 0) | (n->p[0] & 0x1f); hl = 2;
        }
        if (send_rtp(c, 0, ts, last && end, h, hl, n->p + off, chunk)) return -1;
        off += chunk; left -= chunk;
    }
    return 0;
}

static void reply(struct client *c, const char *cseq, const char *status, const char *headers, const char *body)
{
    char out[2048];
    int n = snprintf(out, sizeof out, "RTSP/1.0 %s\r\nCSeq: %s\r\n%s%s", status, cseq, headers, body ? "" : "\r\n");
    if (body) n += snprintf(out + n, sizeof out - n, "Content-Length: %zu\r\n\r\n%s", strlen(body), body);
    send_all(c, out, n);
}

static void describe(struct client *c, const char *cseq, const char *url)
{
    char sdp[1800], a[400], b[400], v[400], hdr[600];
    size_t n;
    if (!ps_len[1] || !ps_len[2] || (hevc && !ps_len[0])) { reply(c, cseq, "503 Service Unavailable", "", NULL); return; }
    b64(ps[1], ps_len[1], a); b64(ps[2], ps_len[2], b);
    if (hevc) {
        b64(ps[0], ps_len[0], v);
        snprintf(sdp, sizeof sdp, "v=0\r\no=- 0 0 IN IP4 0.0.0.0\r\ns=E30\r\nc=IN IP4 0.0.0.0\r\nt=0 0\r\na=control:*\r\n"
                 "m=video 0 RTP/AVP 96\r\na=rtpmap:96 H265/90000\r\n"
                 "a=fmtp:96 sprop-vps=%s;sprop-sps=%s;sprop-pps=%s\r\na=control:trackID=0\r\n", v, a, b);
    } else {
        snprintf(sdp, sizeof sdp, "v=0\r\no=- 0 0 IN IP4 0.0.0.0\r\ns=E30\r\nc=IN IP4 0.0.0.0\r\nt=0 0\r\na=control:*\r\n"
                 "m=video 0 RTP/AVP 96\r\na=rtpmap:96 H264/90000\r\n"
                 "a=fmtp:96 packetization-mode=1;profile-level-id=%02x%02x%02x;sprop-parameter-sets=%s,%s\r\n"
                 "a=control:trackID=0\r\n", ps[1][1], ps[1][2], ps[1][3], a, b);
    }
    n = strlen(sdp);
    if (audio_rate)
        snprintf(sdp + n, sizeof sdp - n, "m=audio 0 RTP/AVP 97\r\na=rtpmap:97 mpeg4-generic/%u/1\r\n"
                 "a=fmtp:97 streamtype=5;profile-level-id=1;mode=AAC-hbr;sizelength=13;indexlength=3;indexdeltalength=3;"
                 "config=%s\r\na=control:trackID=1\r\n", audio_rate, audio_config);
    snprintf(hdr, sizeof hdr, "Content-Base: %.400s/\r\nContent-Type: application/sdp\r\n", url);
    reply(c, cseq, "200 OK", hdr, sdp);
}

static int field(const char *auth, const char *name, char *out, size_t max)
{
    char pat[32];
    const char *p, *e;
    snprintf(pat, sizeof pat, "%s=\"", name);
    p = strstr(auth, pat);
    if (!p || (p > auth && p[-1] != ' ' && p[-1] != ',')) return 0;
    p += strlen(pat); e = strchr(p, '"');
    if (!e || (size_t)(e - p) >= max) return 0;
    memcpy(out, p, e - p); out[e - p] = 0;
    return 1;
}

static int authorised(const char *req, const char *method)
{
    char user[64], realm[32], nc[40], uri[512], resp[40], line[900], ha1[33], ha2[33], want[33];
    const char *a = strcasestr(req, "\r\nAuthorization: Digest ");
    unsigned diff = 0, i;
    if (!a) return 0;
    a += 2;
    if (!field(a, "username", user, sizeof user) || !field(a, "realm", realm, sizeof realm) || !field(a, "nonce", nc, sizeof nc) ||
        !field(a, "uri", uri, sizeof uri) || !field(a, "response", resp, sizeof resp)) return 0;
    if (strcmp(user, auth_user) || strcmp(realm, "E30") || strcmp(nc, nonce) || strlen(resp) != 32) return 0;
    snprintf(line, sizeof line, "%s:E30:%s", auth_user, auth_pass); md5_hex(line, ha1);
    snprintf(line, sizeof line, "%s:%s", method, uri); md5_hex(line, ha2);
    snprintf(line, sizeof line, "%s:%s:%s", ha1, nonce, ha2); md5_hex(line, want);
    for (i = 0; i < 32; i++) diff |= (unsigned)(want[i] ^ resp[i]);
    return !diff;
}

static void handle(struct client *c, char *req)
{
    char method[16] = "", url[512] = "", cseq[32] = "0";
    char *p = strcasestr(req, "\r\nCSeq:");
    sscanf(req, "%15s %511s", method, url);
    if (p) sscanf(p + 7, " %31[0-9]", cseq);
    if (!strcmp(method, "OPTIONS"))
        reply(c, cseq, "200 OK", "Public: OPTIONS, DESCRIBE, SETUP, PLAY, TEARDOWN, GET_PARAMETER\r\n", NULL);
    else if (auth_user[0] && !authorised(req, method)) {
        char h[128];
        snprintf(h, sizeof h, "WWW-Authenticate: Digest realm=\"E30\", nonce=\"%s\"\r\n", nonce);
        reply(c, cseq, "401 Unauthorized", h, NULL);
    }
    else if (!strcmp(method, "DESCRIBE")) describe(c, cseq, url);
    else if (!strcmp(method, "SETUP")) {
        char *il = strcasestr(req, "interleaved="), h[128];
        int track = strstr(url, "trackID=1") ? 1 : 0, ch = track * 2;
        if (!strcasestr(req, "RTP/AVP/TCP") || (track && !audio_rate)) { reply(c, cseq, "461 Unsupported Transport", "", NULL); return; }
        if (il) ch = atoi(il + 12) & 0xff;
        c->chan[track] = ch;
        snprintf(h, sizeof h, "Transport: RTP/AVP/TCP;unicast;interleaved=%d-%d\r\nSession: 1;timeout=60\r\n", ch, ch + 1);
        reply(c, cseq, "200 OK", h, NULL);
    } else if (!strcmp(method, "PLAY")) {
        reply(c, cseq, "200 OK", "Session: 1\r\nRange: npt=0.000-\r\n", NULL);
        c->playing = 1; c->need_key = 1;
    } else if (!strcmp(method, "TEARDOWN")) { reply(c, cseq, "200 OK", "Session: 1\r\n", NULL); drop(c); }
    else if (!strcmp(method, "GET_PARAMETER") || !strcmp(method, "SET_PARAMETER")) reply(c, cseq, "200 OK", "Session: 1\r\n", NULL);
    else reply(c, cseq, "405 Method Not Allowed", "", NULL);
}

static void client_input(struct client *c)
{
    ssize_t n = recv(c->fd, c->in + c->in_len, sizeof c->in - 1 - c->in_len, 0);
    if (n <= 0) { drop(c); return; }
    c->in_len += n;
    while (c->fd >= 0 && c->in_len) {
        if (c->in[0] == '$') {                      /* interleaved RTCP from the player */
            uint32_t need;
            if (c->in_len < 4) return;
            need = 4 + ((uint8_t)c->in[2] << 8 | (uint8_t)c->in[3]);
            if (need > sizeof c->in - 1) { drop(c); return; }
            if (c->in_len < need) return;
            memmove(c->in, c->in + need, c->in_len - need); c->in_len -= need;
        } else {
            char *end;
            uint32_t used;
            c->in[c->in_len] = 0;
            end = strstr(c->in, "\r\n\r\n");
            if (!end) { if (c->in_len >= sizeof c->in - 1) drop(c); return; }
            used = end + 4 - c->in;
            end[2] = 0;
            handle(c, c->in);
            if (c->fd < 0) return;
            memmove(c->in, c->in + used, c->in_len - used); c->in_len -= used;
        }
    }
}

static void deliver(uint32_t len, uint64_t pts)
{
    static struct nal nals[64];
    int count = split_nals(frame, len, nals, 64), key, i, k;
    if (!count) return;
    note_parameter_sets(nals, count);
    key = is_key(nals, count);
    for (i = 0; i < MAX_CLIENTS; i++) {
        struct client *c = &clients[i];
        if (c->fd < 0 || !c->playing || c->chan[0] < 0) continue;
        /* Whole frame or nothing: a client with no room waits for the next key frame. */
        if (out_room(c) < len + (len / RTP_PAYLOAD + 2 + count) * 24) { c->need_key = 1; continue; }
        if (c->need_key) { if (!key) continue; c->need_key = 0; }
        for (k = 0; k < count && c->fd >= 0; k++) send_nal(c, (uint32_t)(pts * 90), &nals[k], k == count - 1);
    }
}

static void deliver_audio(const uint8_t *aac, uint32_t len, uint32_t ts)
{
    uint8_t au[4] = { 0, 16, len >> 5, len << 3 };  /* one AU header: 13-bit size, 3-bit index */
    int i;
    if (len > RTP_PAYLOAD) return;
    for (i = 0; i < MAX_CLIENTS; i++) {
        struct client *c = &clients[i];
        if (c->fd < 0 || !c->playing || c->need_key || c->chan[1] < 0 || out_room(c) < len + 64) continue;
        send_rtp(c, 1, ts, 1, au, 4, aac, len);
    }
}

/* The app's audio codec is new or has changed: describe it from now on, and drop every
 * client that was told otherwise, so it asks again. */
static void audio_changed(int kind, unsigned rate, const char *config)
{
    int i;
    if (audio_kind)
        for (i = 0; i < MAX_CLIENTS; i++) if (clients[i].fd >= 0) drop(&clients[i]);
    fprintf(stderr, "e30_rtspd: audio is now %s %u Hz%s\n", kind == 1 ? "AAC-ELD" : "AAC-LC", rate, audio_kind ? ", clients dropped" : "");
    audio_kind = kind; audio_rate = rate;
    snprintf(audio_config, sizeof audio_config, "%s", config);
}

#ifdef WITH_FDK
#include "aacenc_lib.h"

/* AAC-LC from raw samples: 1024-sample frames, timestamps count samples from the first PCM entry. */
static HANDLE_AACENCODER lc;
static int16_t lc_pending[1024 + 4096];
static uint32_t lc_count, lc_ts;

static int lc_open(uint32_t rate, uint64_t first_pts)
{
    AACENC_InfoStruct info;
    unsigned i;
    if (aacEncOpen(&lc, 0, 1) || aacEncoder_SetParam(lc, AACENC_AOT, 2) || aacEncoder_SetParam(lc, AACENC_SAMPLERATE, rate) ||
        aacEncoder_SetParam(lc, AACENC_CHANNELMODE, MODE_1) || aacEncoder_SetParam(lc, AACENC_CHANNELORDER, 1) ||
        aacEncoder_SetParam(lc, AACENC_BITRATE, rate >= 32000 ? 128000 : 64000) ||
        aacEncoder_SetParam(lc, AACENC_TRANSMUX, TT_MP4_RAW) || aacEncEncode(lc, NULL, NULL, NULL, NULL) ||
        aacEncInfo(lc, &info) || info.frameLength != 1024 || info.confSize > 16) return -1;
    for (i = 0; i < info.confSize; i++) sprintf(audio_config + 2 * i, "%02X", info.confBuf[i]);
    audio_rate = rate;
    lc_ts = (uint32_t)(first_pts * rate / 1000);
    return 0;
}

static void lc_feed(const uint8_t *pcm, uint32_t bytes, uint32_t rate, uint64_t pts)
{
    static uint8_t out[2048];
    uint32_t n = bytes / 2;
    if (!lc && lc_open(rate, pts)) { fprintf(stderr, "e30_rtspd: AAC-LC encoder did not start\n"); exit(1); }
    if (rate != audio_rate || n > 4096) return;
    memcpy(lc_pending + lc_count, pcm, n * 2); lc_count += n;
    while (lc_count >= 1024) {
        AACENC_BufDesc ib = { 0 }, ob = { 0 };
        AACENC_InArgs ia = { 0 };
        AACENC_OutArgs oa = { 0 };
        void *ip = lc_pending, *op = out;
        INT iid = IN_AUDIO_DATA, isz = 2048, iel = 2, oid = OUT_BITSTREAM_DATA, osz = sizeof out, oel = 1;
        ib.numBufs = 1; ib.bufs = &ip; ib.bufferIdentifiers = &iid; ib.bufSizes = &isz; ib.bufElSizes = &iel;
        ob.numBufs = 1; ob.bufs = &op; ob.bufferIdentifiers = &oid; ob.bufSizes = &osz; ob.bufElSizes = &oel;
        ia.numInSamples = 1024;
        if (aacEncEncode(lc, &ib, &ob, &ia, &oa)) return;
        if (oa.numOutBytes > 0) deliver_audio(out, oa.numOutBytes, lc_ts);
        lc_ts += 1024;
        lc_count -= 1024; memmove(lc_pending, lc_pending + 1024, lc_count * 2);
    }
}
#else
static void lc_feed(const uint8_t *pcm, uint32_t bytes, uint32_t rate, uint64_t pts)
{
    (void)pcm; (void)bytes; (void)rate; (void)pts;
}
#endif

static int stats(void)
{
    const struct ring *r = &video_ring;
    uint32_t type, len, video = 0, audio = 0, keys = 0;
    uint64_t pts;
    uint32_t head = rd32(r->seg), i, oldest = r->entries, n;
    uint64_t oldest_pts = ~0ull;
    struct nal nals[64];
    /* A saved buffer does not move, so walk it from the oldest entry still in the ring. */
    for (i = 0; i < r->entries; i++) {
        uint64_t p = rd32(entry(r, i) + 40) | (uint64_t)rd32(entry(r, i) + 44) << 32;
        if (rd32(entry(r, i)) && p < oldest_pts) { oldest_pts = p; oldest = i; }
    }
    if (oldest == r->entries) return 1;
    for (n = 0; n < r->entries; n++) {
        const uint8_t *e = entry(r, (oldest + n) % r->entries);
        uint32_t off = rd32(e + 4), first;
        int count;
        len = rd32(e); type = rd32(e + 8); pts = rd32(e + 40);
        if (!len || len > MAX_FRAME) break;
        if ((head + r->ring_size - off) % r->ring_size > r->ring_size - 1 || (off + len) % r->ring_size == off) break;
        first = r->ring_size - off < len ? r->ring_size - off : len;
        memcpy(frame, r->seg + r->data_off + off, first); memcpy(frame + first, r->seg + r->data_off, len - first);
        if (!IS_VIDEO(type)) { audio++; continue; }
        count = split_nals(frame, len, nals, 64);
        if (!count) continue;                       /* data already overwritten */
        note_parameter_sets(nals, count);
        video++;
        if (is_key(nals, count)) { keys++; printf("key  pts %llu len %u nals %d\n", (unsigned long long)pts, len, count); }
    }
    printf("%s  %ux%u  video %u (keys %u)  audio %u  sps %u pps %u vps %u bytes\n", hevc ? "H.265" : "H.264",
           rd32(entry(r, oldest) + 16), rd32(entry(r, oldest) + 20), video, keys, audio, ps_len[1], ps_len[2], ps_len[0]);
    return 0;
}

int main(int argc, char **argv)
{
    const char *file = NULL, *pcm_file = NULL, *bind_addr = "0.0.0.0", *auth_file = NULL;
    struct timeval last_frame, last_read, now;
    unsigned seen_resyncs = 0, seen_audio_resyncs = 0;
    struct ring *r = &video_ring;
    uint32_t key = 0, pcm_key = 0;
    int port = 8554, want_stats = 0, i, ls, one = 1;
    struct sockaddr_in sa;

    for (i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--key") && i + 1 < argc) key = strtoul(argv[++i], NULL, 0);
        else if (!strcmp(argv[i], "--file") && i + 1 < argc) file = argv[++i];
        else if (!strcmp(argv[i], "--pcm-key") && i + 1 < argc) pcm_key = strtoul(argv[++i], NULL, 0);
        else if (!strcmp(argv[i], "--pcm-file") && i + 1 < argc) pcm_file = argv[++i];
        else if (!strcmp(argv[i], "--bind") && i + 1 < argc) bind_addr = argv[++i];
        else if (!strcmp(argv[i], "--port") && i + 1 < argc) port = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--auth") && i + 1 < argc) auth_file = argv[++i];
        else if (!strcmp(argv[i], "--stats")) want_stats = 1;
        else { fprintf(stderr, "usage: e30_rtspd (--key KEY | --file PATH) [--pcm-key KEY | --pcm-file PATH] [--bind ADDR] [--port N] [--auth FILE] [--stats]\n"); return 2; }
    }
    if (attach(r, key, file)) return 1;
    if (pcm_key || pcm_file) {
#ifdef WITH_FDK
        if (attach(&pcm_ring, pcm_key, pcm_file)) return 1;
        pcm_mode = 1;
#else
        fprintf(stderr, "built without the AAC-LC encoder\n"); return 2;
#endif
    }
    frame = malloc(MAX_FRAME);
    if (!frame) return 1;
    if (want_stats) return stats();
    if (auth_file) {
        char line[200] = "", *colon;
        uint8_t rnd[16] = { 0 };
        FILE *f = fopen(auth_file, "r"), *u = fopen("/dev/urandom", "r");
        if (!f || !fgets(line, sizeof line, f) || !(colon = strchr(line, ':')) || !u || fread(rnd, 1, 16, u) != 16) {
            fprintf(stderr, "cannot read credentials\n"); return 1;
        }
        fclose(f); fclose(u);
        line[strcspn(line, "\r\n")] = 0; *colon = 0;
        snprintf(auth_user, sizeof auth_user, "%s", line); snprintf(auth_pass, sizeof auth_pass, "%s", colon + 1);
        if (!auth_user[0] || !auth_pass[0]) { fprintf(stderr, "empty credentials\n"); return 1; }
        for (i = 0; i < 16; i++) sprintf(nonce + 2 * i, "%02x", rnd[i]);
    }

    signal(SIGPIPE, SIG_IGN);
    for (i = 0; i < MAX_CLIENTS; i++) clients[i].fd = -1;
    ls = socket(AF_INET, SOCK_STREAM, 0);
    setsockopt(ls, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    memset(&sa, 0, sizeof sa);
    sa.sin_family = AF_INET; sa.sin_port = htons(port);
    if (inet_pton(AF_INET, bind_addr, &sa.sin_addr) != 1 || bind(ls, (struct sockaddr *)&sa, sizeof sa) || listen(ls, 4)) {
        perror("listen"); return 1;
    }
    gettimeofday(&last_frame, NULL); last_read = last_frame;
    fprintf(stderr, "e30_rtspd: ring %u bytes, %u entries, %s audio, rtsp://%s:%d/\n", r->ring_size, r->entries,
            pcm_mode ? "AAC-LC from PCM" : "the app's own", bind_addr, port);

    for (;;) {
        struct pollfd pf[1 + MAX_CLIENTS];
        uint32_t type, len;
        uint64_t pts;
        int n = 1;
        pf[0].fd = ls; pf[0].events = POLLIN;
        for (i = 0; i < MAX_CLIENTS; i++) {
            pf[1 + i].fd = clients[i].fd; pf[1 + i].events = POLLIN | (clients[i].out_len ? POLLOUT : 0); pf[1 + i].revents = 0;
        }
        n = poll(pf, 1 + MAX_CLIENTS, 5);
        if (n > 0 && (pf[0].revents & POLLIN)) {
            int fd = accept(ls, NULL, NULL);
            for (i = 0; i < MAX_CLIENTS && clients[i].fd >= 0; i++) ;
            if (fd >= 0 && i < MAX_CLIENTS) {
                fcntl(fd, F_SETFL, fcntl(fd, F_GETFL, 0) | O_NONBLOCK);
                setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
                memset(&clients[i], 0, sizeof clients[i]);
                clients[i].fd = fd; clients[i].ssrc = 0xe3000000u | ((uint32_t)time(NULL) << 1 & 0xffffff);
                clients[i].chan[0] = clients[i].chan[1] = -1;
                clients[i].out = malloc(OUT_QUEUE);
                if (!clients[i].out) drop(&clients[i]);
            } else if (fd >= 0) close(fd);
        }
        for (i = 0; n > 0 && i < MAX_CLIENTS; i++)
            if (clients[i].fd >= 0 && pf[1 + i].fd == clients[i].fd && (pf[1 + i].revents & (POLLIN | POLLHUP | POLLERR)))
                client_input(&clients[i]);
        for (i = 0; n > 0 && i < MAX_CLIENTS; i++)
            if (clients[i].fd >= 0 && pf[1 + i].fd == clients[i].fd && (pf[1 + i].revents & POLLOUT)) flush_client(&clients[i]);
        gettimeofday(&now, NULL);
        /* If something held this loop up for long, the ring may have gone right round: start again. */
        if ((now.tv_sec - last_read.tv_sec) * 1000 + (now.tv_usec - last_read.tv_usec) / 1000 > LATE_MS) {
            resync(r); if (pcm_mode) resync(&pcm_ring);
        }
        last_read = now;
        if (r->resyncs != seen_resyncs) {           /* frames were skipped: every client resumes on a key frame */
            seen_resyncs = r->resyncs;
            for (i = 0; i < MAX_CLIENTS; i++) clients[i].need_key = 1;
        }
        if (r->resyncs != seen_audio_resyncs) { seen_audio_resyncs = r->resyncs; adts_reset(&app_audio); }
        while ((len = next_frame(r, &type, &pts))) {
            last_frame = now;
            if (IS_VIDEO(type)) deliver(len, pts);
            else if (type == AUDIO_TYPE && !pcm_mode) {                   /* AAC-ELD as the camera made it: 480-sample frames, mono */
                if (audio_kind != 1) {
                    unsigned rate = rd32(entry(r, (r->idx + r->entries - 1) % r->entries) + 16);
                    char config[40];
                    snprintf(config, sizeof config, "F8%02X3000", 0xe0 | (rate == 48000 ? 3 : rate == 32000 ? 5 : rate == 24000 ? 6 : 8) << 1);
                    audio_changed(1, rate, config);
                }
                deliver_audio(frame, len, (uint32_t)(pts * audio_rate / 1000));
            } else if (type == LC_AUDIO_TYPE && !pcm_mode) {              /* the app's AAC-LC, in ADTS pieces */
                static uint8_t raw[2048];
                uint64_t apts;
                uint32_t n;
                adts_add(&app_audio, frame, len, pts);
                while ((n = adts_next(&app_audio, raw, sizeof raw, &apts))) {
                    if (audio_kind != 2 || app_audio.rate != audio_rate) {
                        char config[40];
                        snprintf(config, sizeof config, "%04X", adts_config(app_audio.rate, app_audio.channels));
                        audio_changed(2, app_audio.rate, config);
                    }
                    deliver_audio(raw, n, (uint32_t)(apts * audio_rate / 1000));
                }
            }
        }
        while (pcm_mode && (len = next_frame(&pcm_ring, &type, &pts)))
            if (type == PCM_TYPE || type == AI_PCM_TYPE)
                lc_feed(frame, len, rd32(entry(&pcm_ring, (pcm_ring.idx + pcm_ring.entries - 1) % pcm_ring.entries) + 16), pts);
        for (i = 0; i < MAX_CLIENTS; i++) if (clients[i].out_len) flush_client(&clients[i]);
        if ((now.tv_sec - last_frame.tv_sec) * 1000 + (now.tv_usec - last_frame.tv_usec) / 1000 > STALL_MS) {
            fprintf(stderr, "e30_rtspd: buffer stopped moving\n"); return 3;
        }
    }
}
