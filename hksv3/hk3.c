/* hk3.so: Apple's newer HomeKit camera services (camera capabilities, global operating mode,
 * multi-tier RTP and WebRTC stream management, motion zones) in the E30's own homekit program, app 1.2.2.2.
 *
 * Preloaded ahead of /system/bin/homekit. Before main runs, it checks the program is the
 * expected build and points the accessory at a service list with these services added, laid
 * out like the Scrypted accessory Apple accepted on 29 November 2026. The ADK notices the
 * changed database and raises the configuration number by itself.
 *
 * Setup Endpoints and RTP Streaming Control are answered here and forwarded to hk3tx on
 * 127.0.0.1:5039, which sends the video from UDP 5040. The camera's address is read from
 * /tmp/hk3/ip. The WebRTC writes (remote viewing) go to hk3tx too, which answers each with the
 * TLV the hub reads back. For those viewers it also makes key frames on request: a thread of its
 * own waits on 127.0.0.1:5045 and asks Eufy's encoder for one, as Eufy does (see key_thread).
 * Freestanding: no libc, only system calls, so it does not care which C library the program uses.
 *
 * The stock motion sensor also gets the two characteristics the newer layout gives it, Contributing
 * Sensors (the camera's sensor UUID while motion is detected) and Motion Enabled, so the hub can
 * tie motion and Secure Video clips to this camera. That changes the vendor's motion service
 * record and its motion setter in this process's memory; both are checked first.
 *
 * /tmp/hk3-keep-legacy keeps the old camera RTP stream services in the list; /tmp/hk3-eld offers
 * AAC-ELD audio instead of Opus; /tmp/hk3-plain-motion leaves the motion sensor as it was. With the
 * old services kept, /tmp/hk3-legacy-unavailable makes their Streaming Status say "unavailable", so
 * the phone streams on the new transport while recording keeps the old camera profile.
 * /tmp/hk3-probe-hevc-recording logs the Supported Video Recording Configuration and offers an extra
 * H.265 3840x2160 entry in it, to see what the hub selects (research only); the codec type is 1, or
 * the digit the file starts with.
 * It also lets HomeKit pair without the Eufy app: the two checks that refuse pairing until the
 * app has authorised it are skipped (see open_pairing).
 * /tmp/hk3-rec4k makes Secure Video recordings 4K: the ADK's recorder sends the fragmented MP4
 * hk3tx writes to /tmp/hk3rec (4K H.265 and AAC-ELD) in place of the vendor's 1080p H.264, through
 * a replacement for HAPPlatformCameraRecordingGetMP4Chunk. */
#include <stdint.h>
#include <stdatomic.h>
#include "hk3_values.h"

/* ---- the vendor program, read from appfs/bin/homekit (md5 6184f386...) ---- */
#define SERVICES_POINTER ((volatile uint32_t *)0x686980u)   /* HAPAccessory.services */
#define SERVICES_LIST 0x6000b8u
static const uint32_t STOCK_LIST[14] = {
    0x6008c0, 0x6013e0, 0x600df8, 0x5ff0c0, 0x5ff2a8, 0x5ff530, 0x5ff7e0,
    0x6004d0, 0x6005d8, 0x600c78, 0x600f40, 0x686a08, 0x6010d8, 0x600b10 };
#define RTP_A 0x5ff0c0u
#define RTP_B 0x5ff2a8u

/* The motion sensor service (iid 3072) and its characteristic list. The vendor raises Motion Detected
 * (0x600b90) through HAPAccessoryServerRaiseEvent from three calls: its setter (0x404c70) and the two
 * motion handlers, each after storing the state in the byte that characteristic's read handler returns. */
#define MOTION_SERVICE 0x600c78u
#define MOTION_CHARS 0x600c40u
static const uint32_t MOTION_STOCK[5] = { 0x600b48, 0x600b90, 0x600bc8, 0x600c10, 0 };
#define MOTION_DETECTED 0x600b90u
#define RAISE_EVENT 0x452330u               /* HAPAccessoryServerRaiseEvent(server, characteristic, service, accessory) */
#define JAL(a) (0x0c000000u | ((a) & 0x0fffffffu) >> 2)
static const uint32_t RAISE_MOTION_CALLS[3] = { 0x404cf0, 0x537554, 0x53762c };
/* A 16-byte stub in the unused tail of the code mapping, past the end of rodata (0x676450), so the
 * calls can reach it with a plain jal; it jumps on to raise_motion. */
#define STUB 0x676460u
static const uint32_t STUB_WAS[4] = { 0x006755a0, 0x006755a0, 0x006755a0, 0x006755a0 };
#ifndef HK3_HOST_TEST
#define VENDOR_MOTION (*(volatile uint8_t *)0x2418818u)
#endif
/* Streaming Status (0x120) of the two old RTP stream services; both use one read handler. */
static const uint32_t LEGACY_STATUS[2] = { 0x5feeb8, 0x5ff160 };
#define LEGACY_STATUS_READ 0x480990u
/* Supported Video Recording Configuration (0x206) of the recording service, and its read handler. */
#define VIDEO_RECORDING 0x5ff398u
#define VIDEO_RECORDING_READ 0x4a4a4cu

/* ---- system calls (MIPS o32; test_hk3.c supplies its own on the Mac) ---- */
#ifndef HK3_HOST_TEST
static long sys3(long n, long a, long b, long c)
{
    register long v0 __asm__("$2") = n, a0 __asm__("$4") = a, a1 __asm__("$5") = b, a2 __asm__("$6") = c, a3 __asm__("$7");
    __asm__ volatile("syscall" : "+r"(v0), "=r"(a3) : "r"(a0), "r"(a1), "r"(a2)
                     : "$1", "$3", "$8", "$9", "$10", "$11", "$12", "$13", "$14", "$15", "$24", "$25", "hi", "lo", "memory");
    return a3 ? -v0 : v0;
}
#endif
#include "switches.h"
#define SYS_RENAME 4038
#define SYS_FLOCK 4143
#define SYS_FSYNC 4118
#define SYS_WRITE 4004
#define SYS_OPEN 4005
#define SYS_CLOSE 4006
#define SYS_GETPID 4020
#define SYS_GETTIMEOFDAY 4078
#define SYS_READLINK 4085
#define SYS_READ 4003
#define SYS_SOCKET 4183
#define SYS_CONNECT 4170
#define SYS_MPROTECT 4125
#define SYS_CACHEFLUSH 4147
#define SYS_UNLINK 4010
#define SYS_LSEEK 4019
#define SYS_POLL 4188
#define SYS_BIND 4169
#define SYS_CLOCK_GETTIME 4263
#ifndef WEBRTC_WAIT_MS
#define WEBRTC_WAIT_MS 2000
#endif

#define SENDER_CONTROL 5039
#define SENDER_VIDEO 5040
#define SENDER_AUDIO 5042

static int same(const char *a, const char *b) { while (*a && *a == *b) a++, b++; return *a == *b; }
static void copy(void *d, const void *s, uint32_t n) { for (uint32_t i = 0; i < n; i++) ((uint8_t *)d)[i] = ((const uint8_t *)s)[i]; }

static long now_sec(void) { long ts[2] = { 0, 0 }; sys3(SYS_CLOCK_GETTIME, 1, (long)ts, 0); return ts[0]; }

/* One line to /tmp/hk3.log: text, then optional bytes in hex. */
static void note(const char *what, const uint8_t *bytes, uint32_t n)
{
    char line[1400]; uint32_t k = 0;
    long t = now_sec();
    for (int i = 9; i >= 0; i--) { line[k + i] = (char)('0' + t % 10); t /= 10; }
    k += 10; line[k++] = 's'; line[k++] = ' ';
    for (const char *p = what; *p && k < 200; p++) line[k++] = *p;
    for (uint32_t i = 0; bytes && i < n && k + 3 < sizeof line - 1; i++) {
        static const char hex[] = "0123456789abcdef";
        if (!i) line[k++] = ' ';
        line[k++] = hex[bytes[i] >> 4]; line[k++] = hex[bytes[i] & 15];
    }
    line[k++] = '\n';
    long fd = sys3(SYS_OPEN, (long)"/tmp/hk3.log", 1 | 0x100 | 0x8, 0644);    /* O_WRONLY|O_CREAT|O_APPEND */
    if (fd >= 0 && sys3(SYS_LSEEK, fd, 0, 2) > 262144) {                        /* /tmp is RAM: start over past 256 KiB */
        sys3(SYS_CLOSE, fd, 0, 0); fd = sys3(SYS_OPEN, (long)"/tmp/hk3.log", 1 | 0x100 | 0x200, 0644);   /* O_TRUNC */
    }
    if (fd >= 0) { sys3(SYS_WRITE, fd, (long)line, k); sys3(SYS_CLOSE, fd, 0, 0); }
}
static long read_file(const char *path, void *buf, uint32_t max)
{
    long fd = sys3(SYS_OPEN, (long)path, 0, 0), n;
    if (fd < 0) return -1;
    n = sys3(SYS_READ, fd, (long)buf, max); sys3(SYS_CLOSE, fd, 0, 0);
    return n;
}
/* Control datagrams and optional replies share the same local endpoint. */
static long sender_exchange(const uint8_t *m, uint32_t n, uint8_t *reply, uint32_t cap)
{
    static const uint8_t to[16] = { 2, 0, SENDER_CONTROL >> 8, SENDER_CONTROL & 0xff, 127, 0, 0, 1 };
    long fd = sys3(SYS_SOCKET, 2, 1, 0), got = -1;
    if (fd < 0) return -1;
    if (sys3(SYS_CONNECT, fd, (long)to, 16) >= 0 && sys3(SYS_WRITE, fd, (long)m, n) == (long)n) {
        struct { int32_t fd; int16_t events, revents; } p = { (int32_t)fd, 1, 0 };
        if (!reply) got = 0;
        else if (sys3(SYS_POLL, (long)&p, 1, WEBRTC_WAIT_MS) > 0) got = sys3(SYS_READ, fd, (long)reply, cap);
    }
    sys3(SYS_CLOSE, fd, 0, 0); return got;
}
static void to_sender(const uint8_t *m, uint32_t n)
{
    if (sender_exchange(m, n, 0, 0) < 0) note("hk3tx did not take the message", 0, 0);
}
static int exists(const char *path)
{
    long fd = sys3(SYS_OPEN, (long)path, 0, 0);
    if (fd < 0) return 0;
    sys3(SYS_CLOSE, fd, 0, 0); return 1;
}

/* ---- ADK structures, as the vendor's own records are laid out ---- */
struct uuid { uint8_t b[16]; };
#define HAP_UUID(t) { { 0x91,0x52,0x76,0xbb,0x26,0,0,0x80,0,0x10,0,0, (t) & 0xff, (t) >> 8, 0, 0 } }

struct request { uint8_t transport; uint32_t session, characteristic, service, accessory; };
struct writer { uint8_t *bytes; uint32_t capacity, length, last_type; };
struct reader { const uint8_t *bytes; uint32_t length, capacity, position; };

struct head {                         /* every characteristic starts with these 32 bytes */
    uint32_t format, pad; uint64_t iid;
    const struct uuid *type; const char *debug, *manufacturer; uint32_t properties;
};
struct c_data { struct head h; uint32_t max; void *read, *write, *sub, *unsub; };
struct c_bool { struct head h; void *read, *write, *sub, *unsub; };
struct c_uint8 { struct head h; uint32_t zero[2], units; uint8_t min, max, step, pad; const void *values, *ranges; void *read, *write, *sub, *unsub; };
struct c_string { struct head h; uint32_t max; void *read, *write, *sub, *unsub; };
struct c_tlv { struct head h; void *read, *write, *sub, *unsub; };
struct service { uint64_t iid; const struct uuid *type; const char *debug, *name; uint32_t properties; const uint64_t *links; const void *const *characteristics; };

enum { F_DATA = 0, F_BOOL = 1, F_UINT8 = 2, F_STRING = 8, F_TLV8 = 9 };
enum { PR = 0x1, PW = 0x2, EV = 0x4, TW = 0x40, CP = 0x10000, WR = 0x20000 };
enum { OK = 0, UNKNOWN = 1, STATE = 2, INVALID = 3, SPACE = 4 };

/* ---- handlers ---- */
static uint8_t append(struct writer *w, const uint8_t *v, uint32_t n)
{
    if (!w || !w->bytes || w->length > w->capacity || n > w->capacity - w->length) return SPACE;
    copy(w->bytes + w->length, v, n); w->length += n;
    for (uint32_t i = 0; i + 1 < n; i += 2 + v[i + 1]) w->last_type = v[i];
    return OK;
}
#define TLV_READ(name, value) \
    static uint8_t name(void *s, const struct request *r, struct writer *w, void *c) \
    { (void)s; (void)r; (void)c; return append(w, value, sizeof value); }
TLV_READ(read_capabilities, CAPABILITIES)
/* The Opus tier as Scrypted offers it, but AAC-ELD at 16 kHz in 30 ms packets: what the camera
 * already encodes for HomeKit. Offered instead when /tmp/hk3-eld exists. */
static const uint8_t AUDIO_TIERS_ELD[32] = { 0x01, 0x01, 0x02, 0x02, 0x01, 0x6e, 0x03, 0x18, 0x01, 0x04, 0x01, 0, 0, 0,
    0x02, 0x04, 0xc0, 0x5d, 0, 0, 0x03, 0x01, 0x01, 0x04, 0x01, 0x02, 0x05, 0x01, 0x1e, 0x06, 0x01, 0x01 };
static int offer_eld;
static uint8_t read_audio_tiers(void *s, const struct request *r, struct writer *w, void *c)
{
    (void)s; (void)r; (void)c;
    return offer_eld ? append(w, AUDIO_TIERS_ELD, sizeof AUDIO_TIERS_ELD) : append(w, AUDIO_TIERS, sizeof AUDIO_TIERS);
}
TLV_READ(read_video_tiers, VIDEO_TIERS)
TLV_READ(read_webrtc_audio_tiers, AUDIO_TIERS)                  /* WebRTC is Opus whatever /tmp/hk3-eld says */
TLV_READ(read_rtp_configuration, RTP_CONFIGURATION)

/* ---- live view: Setup Endpoints and RTP Streaming Control ---- */
static const uint8_t *find(const uint8_t *b, uint32_t n, uint8_t t, uint32_t *len)
{
    for (uint32_t i = 0; i + 2 <= n && i + 2 + b[i + 1] <= n; i += 2 + b[i + 1])
        if (b[i] == t) { *len = b[i + 1]; return b + i + 2; }
    return 0;
}
static uint32_t put(uint8_t *out, uint32_t at, uint8_t t, const void *v, uint32_t n)
{
    out[at] = t; out[at + 1] = (uint8_t)n; copy(out + at + 2, v, n); return at + 2 + n;
}
/* ---- the camera's on and off switches (Apple's guide 3.2 and 3.6): HomeKit Camera Active and
 * Streaming Enabled on the Global Operating Mode service, Streaming Enabled on each stream service.
 * Kept here and in /tmp/hk3/switches, written when one changes (a homekit restart keeps them, and
 * a reboot too where prepare.sh has made that file a link into /data/e30), and applied to live view,
 * remote view, 4K recordings and the ADK's snapshot gate. ---- */
static _Atomic uint8_t hk_camera_active = 1, global_streaming = 1, rtp_streaming = 1, webrtc_streaming = 1;
static uint8_t switches_kept[4] = { 1, 1, 1, 1 };   /* what the file holds; no file means all on */
static unsigned switch_writes;
static volatile uint8_t snapshots_allowed = 1;    /* read by the patched snapshot gate in homekit */
static int camera_on(void) { return hk_camera_active && global_streaming; }
static int rtp_active(void) { return camera_on() && rtp_streaming; }
static void to_sender(const uint8_t *m, uint32_t n);
static struct routes routes = { .mask = CAMERA | DIRECT | WEBRTC };
static int fresh_snapshot, save_pending, routes_pending;
static uint32_t snapshot_floor;

/* The vendor stamps snapshot queue entries in wall-clock milliseconds. */
static void snapshot_boundary(void)
{
    long tv[2];
    fresh_snapshot = 1;
    if (!sys3(SYS_GETTIMEOFDAY, (long)tv, 0, 0)) {
        snapshot_floor = (uint32_t)tv[0] * 1000 + (uint32_t)tv[1] / 1000 + 1;
        fresh_snapshot = 2;
    }
}

/* Publish a complete file. Only the kept copy needs to survive a power cut. */
static int replace_file(const char *path, const void *data, unsigned len, int durable)
{
    char tmp[256]; unsigned n = 0, slash = 0;
    while (path[n] && n < sizeof tmp - 5) { if (path[n] == '/') slash = n; tmp[n] = path[n]; n++; }
    if (path[n] || !slash) return -1;
    copy(tmp + n, ".new", 5);
    long fd = sys3(SYS_OPEN, (long)tmp, 1 | 0x100 | 0x200, 0600);
    if (fd < 0) return -1;
    int bad = sys3(SYS_WRITE, fd, (long)data, len) != (long)len || (durable && sys3(SYS_FSYNC, fd, 0, 0) < 0);
    if (sys3(SYS_CLOSE, fd, 0, 0) < 0 || bad || sys3(SYS_RENAME, (long)tmp, (long)path, 0) < 0) {
        sys3(SYS_UNLINK, (long)tmp, 0, 0); return -1;
    }
    if (!durable) return 0;
    tmp[slash] = 0; fd = sys3(SYS_OPEN, (long)tmp, 0, 0);
    if (fd < 0) return -1;
    bad = sys3(SYS_FSYNC, fd, 0, 0) < 0; sys3(SYS_CLOSE, fd, 0, 0);
    return bad ? -1 : 0;
}

static uint8_t setup_answer[600], control_answer[32];
static uint32_t setup_answer_len, setup_owner, control_answer_len;
struct reply { uint32_t owner, len; uint8_t data[4096]; };
static struct reply webrtc_reply[5][2];   /* hk3tx serves two WebRTC views */
static void erase(void *p, unsigned n) { volatile uint8_t *b = p; while (n--) *b++ = 0; }
static void clear_answers(unsigned mask, uint32_t owner, int all)
{
    if ((mask & DIRECT) && (all || setup_owner == owner)) {
        erase(setup_answer, setup_answer_len); setup_answer_len = 0;
    }
    if (mask & WEBRTC) for (int k = 0; k < 5; k++) for (int i = 0; i < 2; i++) {
        struct reply *a = &webrtc_reply[k][i];
        if (all || a->owner == owner) { erase(a->data, a->len); a->len = 0; }
    }
}

static void rec_end(const char *why);

static int publish_routes(unsigned mask)
{
    for (unsigned i = 0; i < 3; i++) if ((routes.mask & ~mask) & (1u << i)) routes.closed[i]++;
    clear_answers(routes.mask & ~mask, 0, 1);
    routes.mask = mask;
    int failed = replace_file(ROUTE_FILE, &routes, sizeof routes, 0);
    uint8_t m[1 + sizeof routes]; m[0] = failed ? 'x' : 'X'; copy(m + 1, &routes, sizeof routes); to_sender(m, sizeof m);
    return failed;
}

static int save_preference(const char *file, const uint8_t *v, unsigned len)
{
    char target[256];
    long n = sys3(SYS_READLINK, (long)file, (long)target, sizeof target);
    if (n == -22 || n == -2) return replace_file(file, v, len, 1);
    if (n <= 0 || n >= (long)sizeof target || target[0] != '/') return -1;
    target[n] = 0;
    return replace_file(target, v, len, 1);
}

static uint8_t switches_changed(void)
{
    uint8_t v[4] = { hk_camera_active, global_streaming, rtp_streaming, webrtc_streaming };
    unsigned mask = route_mask(v);
    if (!(mask & CAMERA)) {
        fresh_snapshot = 1;
        rec_end("4K recording: camera switched off after object");
    }
    if ((mask & CAMERA) && !(routes.mask & CAMERA)) snapshot_boundary();
    snapshots_allowed = (uint8_t)camera_on();
    if (mask != routes.mask || routes_pending) routes_pending = publish_routes(mask);
    int differs = save_pending;
    for (int i = 0; i < 4; i++) differs |= v[i] != switches_kept[i];
    if (differs) {
        save_pending = save_preference(SWITCH_FILE, v, 4) != 0;
        if (save_pending) return UNKNOWN;
        copy(switches_kept, v, 4); switch_writes++;
    }
    note("switches (camera active, streaming, RTP, WebRTC)", v, 4);
    return routes_pending ? UNKNOWN : OK;
}
static void load_switches(void)
{
    uint8_t v[5] = { 1, 1, 1, 1 };
    long fd = sys3(SYS_OPEN, (long)SWITCH_FILE, 0, 0);
    if (fd != -2) {
        long n = fd < 0 ? -1 : sys3(SYS_READ, fd, (long)v, sizeof v);
        if (fd >= 0) sys3(SYS_CLOSE, fd, 0, 0);
        if (!valid_switches(v, n)) { copy(v, (uint8_t[4]){0}, 4); save_pending = 1; }
        snapshot_boundary();
    }
    hk_camera_active = v[0]; global_streaming = v[1]; rtp_streaming = v[2]; webrtc_streaming = v[3];
    copy(switches_kept, v, 4); snapshots_allowed = (uint8_t)camera_on();
    routes.owner = (uint32_t)sys3(SYS_GETPID, 0, 0, 0); routes_pending = publish_routes(route_mask(v));
}
#define SWITCH(name, var) \
    static uint8_t read_##name(void *s, const struct request *r, uint8_t *v, void *c) { (void)s; (void)r; (void)c; *v = var; return OK; } \
    static uint8_t write_##name(void *s, const struct request *r, uint32_t v, void *c) { (void)s; (void)r; (void)c; var = v ? 1 : 0; return switches_changed(); }
SWITCH(hk_active, hk_camera_active)
SWITCH(global_streaming, global_streaming)
SWITCH(rtp_streaming, rtp_streaming)
SWITCH(webrtc_streaming, webrtc_streaming)
static uint8_t read_status_active(void *s, const struct request *r, uint8_t *v, void *c) { (void)s; (void)r; (void)c; *v = (uint8_t)rtp_active(); return OK; }

/* The sender may have closed a view or restarted while the HAP connection stayed up. */
static int view_present(uint8_t route, const uint8_t *reply, uint32_t len)
{
    uint32_t il;
    const uint8_t *id = find(reply, len, 1, &il);
    uint8_t q[18] = { '?', route }, active = 0;
    if (!id || il != 16) return 0;
    copy(q + 2, id, 16);
    return sender_exchange(q, sizeof q, &active, 1) == 1 && active == 1;
}

static uint8_t write_setup_endpoints(void *s, const struct request *r, const struct reader *rd, void *c)
{
    (void)s; (void)r; (void)c;
    uint32_t n = rd && rd->bytes ? rd->length : 0;
    const uint8_t *b = n ? rd->bytes : 0;
    uint32_t il, vl, al;
    const uint8_t *id = find(b, n, 1, &il), *video = find(b, n, 4, &vl), *audio = find(b, n, 5, &al);
    if (!id || il != 16 || !video || !audio || vl > 64 || al > 64 || n + 9 > 400) { note("setup endpoints: not the expected request", 0, 0); return INVALID; }
    if (!r->session) return STATE;
    clear_answers(DIRECT, 0, 1); setup_owner = r->session;
    if (!rtp_active()) {                                         /* switched off: Status Active is false, no stream starts */
        uint8_t err = 2; uint32_t k = put(setup_answer, 0, 1, id, 16);
        setup_answer_len = put(setup_answer, k, 2, &err, 1);
        note("setup endpoints refused: the camera or its streaming is switched off", 0, 0);
        return OK;
    }
    char ip[20]; long ipl = read_file("/tmp/hk3/ip", ip, sizeof ip);
    while (ipl > 0 && (ip[ipl - 1] == '\n' || ip[ipl - 1] == ' ')) ipl--;
    if (ipl < 7) { note("setup endpoints: no /tmp/hk3/ip", 0, 0); return STATE; }
    uint8_t ssrc[8];
    if (read_file("/dev/urandom", ssrc, 8) != 8) return STATE;
    uint8_t m[410]; m[0] = 'S';
    copy(m + 1, ssrc, 8); copy(m + 9, b, n);
    to_sender(m, 9 + n);
    uint8_t address[40], ok = 0, v4 = 0, vp[2] = { SENDER_VIDEO & 0xff, SENDER_VIDEO >> 8 }, ap[2] = { SENDER_AUDIO & 0xff, SENDER_AUDIO >> 8 };
    uint32_t a = put(address, 0, 1, &v4, 1);
    a = put(address, a, 2, ip, (uint32_t)ipl); a = put(address, a, 3, vp, 2); a = put(address, a, 4, ap, 2);
    uint32_t k = put(setup_answer, 0, 1, id, 16);
    k = put(setup_answer, k, 2, &ok, 1); k = put(setup_answer, k, 3, address, a);
    k = put(setup_answer, k, 4, video, vl); k = put(setup_answer, k, 5, audio, al);      /* the phone's keys, as Scrypted answers */
    k = put(setup_answer, k, 6, ssrc, 4); k = put(setup_answer, k, 7, ssrc + 4, 4);
    setup_answer_len = k;
    note("setup endpoints answered, session", id, 4);
    return OK;
}
static uint8_t read_setup_endpoints(void *s, const struct request *r, struct writer *w, void *c)
{
    (void)s; (void)r; (void)c;
    if (setup_owner != r->session || !setup_answer_len) return OK;
    if (setup_answer_len > 21 && !view_present(DIRECT, setup_answer, setup_answer_len)) {
        clear_answers(DIRECT, setup_owner, 0); return OK;
    }
    return append(w, setup_answer, setup_answer_len);
}
static uint8_t write_rtp_control(void *s, const struct request *r, const struct reader *rd, void *c)
{
    (void)s; (void)r; (void)c;
    uint32_t n = rd && rd->bytes ? rd->length : 0;
    const uint8_t *b = n ? rd->bytes : 0;
    uint32_t il, cl, tl, al;
    const uint8_t *id = find(b, n, 1, &il), *cmd = find(b, n, 2, &cl), *tier = find(b, n, 3, &tl);
    const uint8_t *audio = find(b, n, 5, &al);
    if (!id || il != 16 || !cmd || cl != 1 || (tier && tl != 1) || (audio && al != 1) || n > 200) { note("streaming control: not the expected request", 0, 0); return INVALID; }
    uint8_t m[201], ok = 0, what[6] = { id[0], id[1], id[2], id[3], *cmd, tier ? *tier : 0xff };
    if (*cmd != 2) clear_answers(DIRECT, r->session, 0);
    if (*cmd == 2 && !rtp_active()) ok = 4;                     /* start refused while switched off: Error */
    else { m[0] = 'C'; copy(m + 1, b, n); to_sender(m, 1 + n); }
    uint32_t k = put(control_answer, 0, 1, id, 16);
    control_answer_len = put(control_answer, k, 2, &ok, 1);
    note("streaming control (session, command, video tier)", what, 6);
    return OK;
}
static uint8_t read_rtp_control(void *s, const struct request *r, struct writer *w, void *c)
{
    (void)s; (void)r; (void)c;
    return control_answer_len ? append(w, control_answer, control_answer_len) : OK;
}

/* ---- key frames on request, for remote viewers: hk3tx sends 'K' [stream] to 127.0.0.1:5045 and a
 * thread of ours makes the call HK_Server_ForceKeyFrame's worker makes: event 17 (request key frame)
 * on /platform/v1/homekit_video_param, which Eufy's main program passes to the encoder ---- */
#define SEND_COMMAND 0x5287c0u        /* (event, data, channel, stream_index): HK_IF_MakeSetVideoParamJson, then publish */
#define SEND_COMMAND_WAS 0x27bdffc8u  /* its first instruction, addiu sp, sp, -0x38 */
#define PTHREAD_DETACH 0x6755c0u      /* homekit's PLT entry for pthread_detach */
#define PTHREAD_CREATE 0x675f90u      /* homekit's PLT entry for pthread_create */
#define EVENT_KEY_FRAME 0x11
#define EVENT_SET_GOP 0x15            /* HK_Server_SetVideoGOP's; Eufy sends it with 48 when HomeKit sets up recording */
#define GOP_AS_EUFY 48
#define KEY_PORT 5045
#ifndef HK3_HOST_TEST
/* Calls the vendor's code with homekit's own $gp (0x68ee30) and the 16 bytes of argument space a
 * MIPS caller leaves; homekit's PLT entries need no $gp, its libraries set their own. */
static long vendor_call(uint32_t fn, long a, long b, long c, long d)
{
    register long a0 __asm__("$4") = a, a1 __asm__("$5") = b, a2 __asm__("$6") = c, a3 __asm__("$7") = d;
    register long t9 __asm__("$25") = (long)fn, v0 __asm__("$2");
    __asm__ volatile(".set push\n.set noreorder\n"
                     "addiu $sp, $sp, -32\n sw $28, 24($sp)\n lui $28, 0x69\n addiu $28, $28, -0x11d0\n"
                     "jalr $25\n nop\n lw $28, 24($sp)\n addiu $sp, $sp, 32\n.set pop\n"
                     : "=r"(v0), "+r"(a0), "+r"(a1), "+r"(a2), "+r"(a3), "+r"(t9)
                     : : "$1", "$3", "$8", "$9", "$10", "$11", "$12", "$13", "$14", "$15", "$24", "$31", "hi", "lo", "memory");
    return v0;
}
#define VENDOR_CALL(fn, a, b, c, d) vendor_call(fn, (long)(a), (long)(b), (long)(c), (long)(d))
#define VENDOR_WORD(a) (*(const volatile uint32_t *)(a))
#endif
/* HAPSessionInvalidate calls this cleanup with the session in a0, before its slot is reused. */
#define INVALIDATE_CALL 0x4923d4u
#define INVALIDATE_CLEANUP 0x436098u
#define INVALIDATE_STUB 0x676490u
static void session_cleanup(uint32_t owner)
{
    clear_answers(DIRECT | WEBRTC, owner, 0);
    VENDOR_CALL(INVALIDATE_CLEANUP, owner, 0, 0, 0);
}
static uint32_t key_requests;
#define KEY_COALESCE_MS 250                 /* requests for one stream closer than this are one request */
static volatile long key_warm_ms = 600000;  /* this long without a request and one goes out for stream 1 (the test shortens it) */
static unsigned key_warmed;
static int recording_on(void);
/* Talk: 'P' and one AAC-ELD access unit from hk3tx goes to the camera app's speaker the way the
 * stock talkback sends it, HK_IF_AudioPlay(data, length, channel). Only while /tmp/hk3-talk-play
 * exists and the camera is switched on. The app plays only between HK_IF_SetCameraTalkingState
 * (channel, 1) and (channel, 0), which stock sends as a live view starts and ends, and it takes
 * seconds to start. So hk3tx says while a view is open ('T' 1, every 2 s) and when the last has
 * closed ('T' 0). */
#define AUDIO_PLAY 0x52aee0u
#define AUDIO_PLAY_WAS 0x27bdffd0u           /* addiu sp, sp, -0x30 */
#define TALK_STATE 0x529804u
#define TALK_STATE_WAS 0x27bdffc8u           /* addiu sp, sp, -0x38 */
static volatile long talk_idle_ms = 10000;   /* this long without a unit or word of an open view and talking has stopped */
static unsigned talk_played, talk_refused, talk_started;
static void talk_state(int on)
{
    if (VENDOR_WORD(TALK_STATE) != TALK_STATE_WAS) return;
    VENDOR_CALL(TALK_STATE, 0, on, 0, 0);
    if (on && !talk_started++) note("talk: the camera app told that talking has started", 0, 0);
}
static int talk_allowed(long now)
{
    static long checked_at = -100000; static int allowed;
    if (now - checked_at >= 1000) { checked_at = now; allowed = exists("/tmp/hk3-talk-play") && VENDOR_WORD(AUDIO_PLAY) == AUDIO_PLAY_WAS; }
    return allowed && camera_on();
}
/* The snapshot's encoder: the camera app (baize_eufy) makes its 1080p JPEGs on the 4K stream's
 * encoder group, and the 4K stream stops for 0.5 to 1.1 s at every motion start. One instruction in
 * its _venc_chn_init_jpeg picks the group; as a nop the channel joins the 1080p stream's. It is
 * written through /proc/PID/mem and put back while /tmp/hk3-snap-stock exists; the app makes the
 * channel again for each snapshot HomeKit asks for, so one is asked for after a change. */
#define SNAP_REQUEST 0x529d98u               /* HK_IF_GetSnapshotImg(camera, width, height) */
#define SNAP_REQUEST_WAS 0x27bdffc8u         /* addiu sp, sp, -0x38 */
#define APP_FN 0x691578u                     /* _venc_chn_init_jpeg in baize_eufy 1.2.2.2 */
#define APP_FN_SIZE 616
#ifndef APP_FN_SUM
#define APP_FN_SUM 0x911d70ecu               /* FNV-1a of those bytes */
#endif
#define APP_GROUP_AT 0x691614u               /* beqz s1: skips the line that sets the group, leaving 0 */
#define APP_GROUP_WAS 0x1220004au
static volatile long snap_tick_ms = 30000;   /* how often the app is checked (the test shortens it) */
static long app_pid; static int app_told; static unsigned snap_asked, snap_reasked;
static char *app_path(char *buf, long pid, const char *leaf)       /* /proc/PID/leaf */
{
    char *p = buf, d[12]; int n = 0;
    for (const char *q = "/proc/"; *q; q++) *p++ = *q;
    do { d[n++] = (char)('0' + pid % 10); pid /= 10; } while (pid);
    while (n) *p++ = d[--n];
    *p++ = '/'; while (*leaf) *p++ = *leaf++;
    *p = 0; return buf;
}
static int is_app(long pid)
{
    char path[40], exe[32]; long n = sys3(SYS_READLINK, (long)app_path(path, pid, "exe"), (long)exe, sizeof exe - 1);
    if (n <= 0) return 0;
    exe[n] = 0; return same(exe, "/system/bin/baize_eufy");
}
static long find_app(void)
{
    if (app_pid > 0 && is_app(app_pid)) return app_pid;
    for (app_pid = 1; app_pid <= 32768; app_pid++) if (is_app(app_pid)) return app_pid;
    return app_pid = 0;
}
/* What the app holds: whether its function is the one known, whether the instruction is ours, whether
 * the streams are 3840x2160 over 1920x1080 (only then is the 1080p group the right place for a
 * 1080p JPEG), and the group its JPEG channel is in now (-1 unknown). write: 0 none, 1 ours, 2 stock. */
#define APP_GROUPS_AT 0xb5b56cu              /* points to the encoder's group table, 16 bytes a group */
#define APP_CHANNELS 0xb5b570u               /* its channel records, 0x1580 bytes each: +4 its group's entry + 4, */
#define APP_CHANNEL_SIZE 0x1580u             /* +0xa8 width in the high half, +0xac height */
struct app_view { int known, ours, uhd, group, wrote; };
static uint32_t app_word(long fd, uint32_t at) { uint32_t w = 0; if (sys3(SYS_LSEEK, fd, at, 0) != (long)at || sys3(SYS_READ, fd, (long)&w, 4) != 4) w = 0; return w; }
static struct app_view app_look(int write)
{
    char path[40]; uint8_t fn[APP_FN_SIZE]; uint32_t at = APP_GROUP_AT - APP_FN, word = 1, was = APP_GROUP_WAS, sum = 0x811c9dc5u;
    struct app_view v = { 0, 0, 0, -1, 0 };
    long pid = find_app(), fd = pid > 0 ? sys3(SYS_OPEN, (long)app_path(path, pid, "mem"), 2, 0) : -1;   /* O_RDWR */
    if (fd < 0) return v;
    if (sys3(SYS_LSEEK, fd, APP_FN, 0) == (long)APP_FN && sys3(SYS_READ, fd, (long)fn, sizeof fn) == (long)sizeof fn) {
        copy(&word, fn + at, 4);
        if (word == 0) copy(fn + at, &was, 4);
        for (uint32_t i = 0; i < sizeof fn; i++) sum = (sum ^ fn[i]) * 0x01000193u;
        v.known = sum == APP_FN_SUM;
    }
    if (v.known) {
        uint32_t table = app_word(fd, APP_GROUPS_AT), entry = app_word(fd, APP_CHANNELS + 2 * APP_CHANNEL_SIZE + 4), want = write == 1 ? 0 : was;
        v.ours = word == 0;
        v.uhd = app_word(fd, APP_CHANNELS + 0xa8) >> 16 == 3840 && app_word(fd, APP_CHANNELS + 0xac) == 2160 &&
                app_word(fd, APP_CHANNELS + APP_CHANNEL_SIZE + 0xa8) >> 16 == 1920 && app_word(fd, APP_CHANNELS + APP_CHANNEL_SIZE + 0xac) == 1080;
        if (table && entry >= table + 4 && entry < table + 4 + 6 * 16) v.group = (int)((entry - 4 - table) / 16);
        if (write && word != want && sys3(SYS_LSEEK, fd, APP_GROUP_AT, 0) == (long)APP_GROUP_AT && sys3(SYS_WRITE, fd, (long)&want, 4) == 4) { v.wrote = 1; v.ours = write == 1; }
    } else if (!app_told) app_told = 1, note("snapshots: the camera app is not the build this was written for; its encoder group is left alone", 0, 0);
    sys3(SYS_CLOSE, fd, 0, 0);
    return v;
}
static void snap_ask(void)
{
    if (!camera_on() || VENDOR_WORD(SNAP_REQUEST) != SNAP_REQUEST_WAS) return;
    VENDOR_CALL(SNAP_REQUEST, 0, 640, 360, 0); snap_asked++;
}
static void snap_group_tick(void)
{
    static int asks, elsewhere;
    struct app_view v = app_look(0);
    if (!v.known) return;
    int ours = v.uhd && !exists("/tmp/hk3-snap-stock");
    if (v.ours != ours) {
        if (!app_look(ours ? 1 : 2).wrote) return;
        note(ours ? "snapshots: the app's JPEG channel goes to the 1080p stream's encoder group" : "snapshots: the app's JPEG channel goes back to its stock encoder group", 0, 0);
        asks = 2; elsewhere = 0;                                /* now and at the next check, in case the first is lost */
    } else if (v.group >= 0 && v.group != ours && !asks && ++elsewhere >= 4) {
        elsewhere = 0; asks = 1;                                /* the channel was not made again (the app was busy, or just started): ask once more */
        if (!snap_reasked++) note("snapshots: the app's JPEG channel is still in its old group; asked again", 0, 0);
    } else if (v.group == ours) elsewhere = 0;
    if (asks > 0) { asks--; snap_ask(); }
}
static _Atomic int key_state;               /* 0 not started, 1 running, 2 stopped (may start again), 3 never */
static unsigned key_coalesced;
static long now_ms(void) { long ts[2] = { 0, 0 }; sys3(SYS_CLOCK_GETTIME, 1, (long)ts, 0); return ts[0] * 1000 + ts[1] / 1000000; }
/* HomeKit's one-argument publisher supplies its own socket and sync-onoff topic. */
#define SYNC_ONOFF 0x542870u
#define MOTION_DIR "/tmp/hk3/motion-"
static char motion_path[sizeof MOTION_DIR + 32];
static unsigned motion_base;

static void motion_mailbox(void)
{
    char digits[12];
    unsigned n = 0, pos = sizeof MOTION_DIR - 1;
    unsigned pid = (unsigned)sys3(SYS_GETPID, 0, 0, 0);
    if (VENDOR_WORD(SYNC_ONOFF) != 0x27bdffd8u || motion_base) return;
    copy(motion_path, MOTION_DIR, pos);
    do { digits[n++] = (char)('0' + pid % 10); pid /= 10; } while (pid);
    while (n) motion_path[pos++] = digits[--n];
    motion_path[pos] = 0;
    if (sys3(4039 /* mkdir */, (long)motion_path, 0700, 0) == 0) motion_base = pos;
}

static void motion_request(void)
{
    char req[20]; /* sixteen hex digits, space, zero or one, newline */
    if (!motion_base) return;
    copy(motion_path + motion_base, "/slot/request", sizeof "/slot/request");
    long n = read_file(motion_path, req, sizeof req);
    if (n != 19 || req[16] != ' ' || (req[17] != '0' && req[17] != '1') || req[18] != '\n') return;
    for (int i = 0; i < 16; i++)
        if (!(req[i] >= '0' && req[i] <= '9') && !(req[i] >= 'a' && req[i] <= 'f')) return;
    /* Consume first. Losing the result must never cause a second publish. */
    if (sys3(SYS_UNLINK, (long)motion_path, 0, 0) < 0) return;
    const char *json = req[17] == '1' ? "{\"event\":12,\"channel\":0,\"on_off\":1}"
                                      : "{\"event\":12,\"channel\":0,\"on_off\":0}";
    req[17] = VENDOR_CALL(SYNC_ONOFF, json, 0, 0, 0) ? '1' : '0';
    copy(motion_path + motion_base, "/slot/reply", sizeof "/slot/reply");
    replace_file(motion_path, req, 19, 0);
}

static void *key_thread(void *arg)
{
    (void)arg;
    static const uint8_t at[16] = { 2, 0, KEY_PORT >> 8, KEY_PORT & 0xff, 127, 0, 0, 1 };
    long fd = sys3(SYS_SOCKET, 2, 1, 0);
    if (fd < 0 || sys3(SYS_BIND, fd, (long)at, 16) < 0) {
        if (fd >= 0) sys3(SYS_CLOSE, fd, 0, 0);
        note("key frames: 127.0.0.1:5045 not free; none on request for now", 0, 0);
        key_state = 2; return 0;
    }
    note("key frames: waiting for requests on 127.0.0.1:5045", 0, 0);
    long last[2] = { -100000, -100000 }, started = now_ms(), asked = started - key_warm_ms + 60000, ticked = started - snap_tick_ms, talk_at = 0;   /* the first keep-warm a minute in */
    motion_mailbox();
    uint32_t motion_checked = (uint32_t)started - 1000;
    int errors = 0, talking = 0;
    for (;;) {
        static uint8_t m[1100], unit[1100];
        struct { int32_t fd; int16_t events, revents; } p = { (int32_t)fd, 1, 0 };     /* POLLIN */
        long now = now_ms(), tick = ticked + snap_tick_ms - now, left = asked + key_warm_ms - now, quiet = talk_at + talk_idle_ms - now;
        uint32_t elapsed = (uint32_t)now - motion_checked;
        if (elapsed >= 1000) { motion_request(); motion_checked = (uint32_t)now; elapsed = 0; }
        if (talking && quiet <= 0) { talk_state(0); talking = 0; continue; }
        if (tick <= 0) { ticked = now; snap_group_tick(); continue; }
        long wait = left < tick ? left : tick;
        if (1000 - (long)elapsed < wait) wait = 1000 - (long)elapsed;
        if (talking && quiet < wait) wait = quiet;
        long ready = left > 0 ? sys3(SYS_POLL, (long)&p, 1, wait) : 0;
        if (ready == -4 || (ready == 0 && wait < left)) continue;
        if (ready == 0) {                                       /* quiet for long: Eufy pages this path out, and the next request would wait for it */
            asked = now_ms();
            if (!camera_on() || recording_on()) continue;
            VENDOR_CALL(SEND_COMMAND, EVENT_KEY_FRAME, 0, 0, 1);  /* stream 1 is the 1080p one, which 4K mode shows nobody */
            if (!key_warmed++) note("key frames: the request path kept warm with one for stream 1", 0, 0);
            continue;
        }
        long n = sys3(SYS_READ, fd, (long)m, sizeof m);
        if (n < 0) {                                            /* EINTR and passing trouble: retried; a dead socket: stop */
            if (n == -4) continue;
            if (++errors < 20) { sys3(SYS_POLL, 0, 0, 100); continue; }
            note("key frames: the socket keeps failing; stopped", 0, 0); break;
        }
        errors = 0;
        if (n >= 2 && m[0] == 'T') {
            if (!m[1]) { if (talking) { talk_state(0); talking = 0; } continue; }
            if (!talk_allowed(now_ms())) continue;
            if (!talking) { talk_state(1); talking = 1; }
            talk_at = now_ms();
            continue;
        }
        if (n >= 2 && m[0] == 'P') {
            if (!talk_allowed(now_ms())) { if (!talk_refused++) note("talk: audio for the speaker refused (no /tmp/hk3-talk-play, or the camera is off)", 0, 0); continue; }
            if (!talking) { talk_state(1); talking = 1; }
            talk_at = now_ms();
            copy(unit, m + 1, (uint32_t)n - 1);
            VENDOR_CALL(AUDIO_PLAY, unit, n - 1, 0, 0);
            if (!talk_played++) note("talk: first access unit handed to the camera's speaker", 0, 0);
            continue;
        }
        if (n >= 1 && m[0] == 'S') { snap_ask(); continue; }     /* a trial's snapshot request */
        if (n < 1 || (m[0] != 'K' && m[0] != 'G')) continue;
        uint8_t stream = n >= 2 && m[1] < 2 ? m[1] : 0;           /* the vendor's streams are 0 and 1 */
        if (m[0] == 'K') {
            long t = now_ms();
            if (t - last[stream] < KEY_COALESCE_MS) { key_coalesced++; continue; }
            last[stream] = t;
        }
        long r = m[0] == 'K' ? VENDOR_CALL(SEND_COMMAND, EVENT_KEY_FRAME, 0, 0, stream)
                             : VENDOR_CALL(SEND_COMMAND, EVENT_SET_GOP, GOP_AS_EUFY, 0, stream);
        key_requests++; asked = now_ms();
        uint8_t what[4] = { (uint8_t)(key_requests >> 8), (uint8_t)key_requests, stream, (uint8_t)r };
        if (r || key_requests <= 5 || key_requests % 50 == 0) note(r ? "key frame request failed (count, stream, result)" : "key frame requested (count, stream)", what, r ? 4 : 3);
    }
    sys3(SYS_CLOSE, fd, 0, 0);
    key_state = 2;
    return 0;
}
static void start_key_thread(void)
{
    static long tried_at;
    long t = now_sec();
    if (key_state == 2 && t - tried_at < 30) return;            /* stopped: tried again at most every 30 s */
    int idle = atomic_load(&key_state);
    if ((idle != 0 && idle != 2) || !atomic_compare_exchange_strong(&key_state, &idle, 1)) return;
    tried_at = t;
    if (VENDOR_WORD(SEND_COMMAND) != SEND_COMMAND_WAS) { note("key frames: Eufy's sender differs; none on request", 0, 0); key_state = 3; return; }
    unsigned long thread;
    if (VENDOR_CALL(PTHREAD_CREATE, &thread, 0, key_thread, 0)) { note("key frames: no thread; none on request for now", 0, 0); key_state = 2; }
    else VENDOR_CALL(PTHREAD_DETACH, thread, 0, 0, 0);
}

/* ---- WebRTC: hk3tx answers each write (webrtc.c); its reply is what the hub reads back ---- */
static struct reply *reply_for(int kind, uint32_t owner)
{
    struct reply *slots = webrtc_reply[kind - 1];
    if (slots[1].len && slots[1].owner == owner) return slots + 1;
    if (slots[0].len && slots[0].owner != owner && !slots[1].len) return slots + 1;
    return slots;
}
static uint8_t ask_webrtc(int kind, uint32_t owner, const struct reader *rd)
{
    static uint8_t m[16384];
    if (!owner) return STATE;
    uint32_t n = rd && rd->bytes ? rd->length : 0, il = 0;
    uint32_t cl;
    const uint8_t *cmd = kind == 3 && n ? find(rd->bytes, n, 2, &cl) : 0;
    if (cmd && cl == 1 && *cmd == 1) clear_answers(WEBRTC, owner, 0);
    struct reply *a = reply_for(kind, owner);
    erase(a->data, a->len); a->owner = owner; a->len = 0;
    uint8_t *reply = a->data;
    const uint8_t *id = n ? find(rd->bytes, n, 1, &il) : 0;
    if (kind == 1) start_key_thread();                          /* a remote viewer is coming: key frames on request from now */
    if (kind == 1 && (!camera_on() || !webrtc_streaming)) {     /* switched off: Privacy Mode Active, or Error */
        uint8_t st = hk_camera_active ? 2 : 1;
        a->len = put(reply, 0, 4, &st, 1);
        note("webrtc offer refused: the camera or its streaming is switched off (status)", &st, 1);
        return OK;
    }
    long got = -1;
    if (camera_on() && webrtc_streaming && n <= sizeof m - 2) {
        m[0] = 'W'; m[1] = (uint8_t)kind; if (n) copy(m + 2, rd->bytes, n);
        got = sender_exchange(m, n + 2, reply, sizeof a->data);
    }
    uint8_t what[3] = { (uint8_t)kind, (uint8_t)(got >> 8), (uint8_t)got };
    if (got > 0) { a->len = (uint32_t)got; note("webrtc write answered (kind, bytes)", what, 3); return OK; }
    /* No hk3tx: an Error status, so the hub is told rather than left retrying */
    uint8_t err = kind == 1 ? 2 : 3; uint32_t k = 0;
    if (kind != 1 && id && il == 16) k = put(reply, 0, 1, id, 16);
    a->len = put(reply, k, kind == 1 ? 4 : kind == 4 ? 3 : 2, &err, 1);
    note("webrtc write not answered by hk3tx (kind)", what, 1);
    return OK;
}
static uint8_t read_webrtc(int kind, uint32_t owner, struct writer *w)
{
    struct reply *a = reply_for(kind, owner);
    if (!a->len || a->owner != owner) return OK;
    if ((kind == 1 || kind == 4) && a->len > 21 && !view_present(WEBRTC, a->data, a->len)) {
        erase(a->data, a->len); a->len = 0; return OK;
    }
    uint8_t e = append(w, a->data, a->len);
    if (e) { uint8_t k = (uint8_t)kind; note("webrtc reply did not fit the ADK's buffer (kind)", &k, 1); }
    return e;
}
#define WEBRTC(kind, wname, rname) \
    static uint8_t wname(void *s, const struct request *r, const struct reader *rd, void *c) { (void)s; (void)r; (void)c; return ask_webrtc(kind, r->session, rd); } \
    static uint8_t rname(void *s, const struct request *r, struct writer *w, void *c) { (void)s; (void)r; (void)c; return read_webrtc(kind, r->session, w); }
WEBRTC(1, write_solicit_offer, read_solicit_offer)
WEBRTC(2, write_provide_answer, read_provide_answer)
WEBRTC(3, write_webrtc_control, read_webrtc_control)
WEBRTC(4, write_reoffer, read_reoffer)
WEBRTC(5, write_update_session, read_update_session)

static uint8_t read_true(void *s, const struct request *r, uint8_t *v, void *c) { (void)s; (void)r; (void)c; *v = 1; return OK; }
static uint8_t read_zero(void *s, const struct request *r, uint8_t *v, void *c) { (void)s; (void)r; (void)c; *v = 0; return OK; }
/* The stock HAP callbacks assert the Operating Mode service UUID. IID 4411
 * is on Global Management, so use their platform calls with this accessory. */
static uint8_t read_indicator(void *s, const struct request *r, uint8_t *v, void *c)
{
    (void)c;
    long camera = VENDOR_CALL(0x47f0bc, s, r->accessory, 0, 0);
    return camera ? VENDOR_CALL(0x4ebad8, camera, v, 0, 0) : UNKNOWN;
}

static uint8_t write_indicator(void *s, const struct request *r, uint32_t v, void *c)
{
    (void)c;
    if (v > 1) return INVALID;
    long camera = VENDOR_CALL(0x47f0bc, s, r->accessory, 0, 0);
    if (!camera) return UNKNOWN;
    uint8_t current, err = VENDOR_CALL(0x4ebad8, camera, &current, 0, 0);
    if (err || current == v) return err;
    err = VENDOR_CALL(0x4ebc30, camera, v, 0, 0);
    if (!err) VENDOR_CALL(RAISE_EVENT, s, r->characteristic, r->service, r->accessory);
    return err;
}
static uint8_t read_version(void *s, const struct request *r, char *out, uint32_t max, void *c)
{
    (void)s; (void)r; (void)c; static const char v[] = "17.99";
    if (max < sizeof v) return SPACE;
    copy(out, v, sizeof v); return OK;
}
static uint8_t read_sensor(void *s, const struct request *r, void *out, uint32_t max, uint32_t *n, void *c)
{
    (void)s; (void)r; (void)c;
    if (max < sizeof SENSOR_UUID) return SPACE;
    copy(out, SENSOR_UUID, sizeof SENSOR_UUID); *n = sizeof SENSOR_UUID;
    static int told; if (!told++) { note("first read of the sensor UUID", 0, 0); start_key_thread(); }   /* after main, in the ADK's thread */
    return OK;
}

/* ---- the new services, iids from 4400 up (the vendor's highest is 3584) ---- */
static const struct uuid
    T_CAPABILITIES = HAP_UUID(0x8010), T_GLOBAL = HAP_UUID(0x8032), T_RTP = HAP_UUID(0x8031), T_WEBRTC = HAP_UUID(0x8033),
    C_VERSION = HAP_UUID(0x37), C_CAPABILITIES = HAP_UUID(0x8011), C_INDICATOR = HAP_UUID(0x21d), C_HK_ACTIVE = HAP_UUID(0x21b),
    C_STREAMING_ENABLED = HAP_UUID(0x8041), C_THIRD_PARTY = HAP_UUID(0x21c), C_SENSOR = HAP_UUID(0x805b), C_STATUS_ACTIVE = HAP_UUID(0x75),
    C_AUDIO_TIERS = HAP_UUID(0x8044), C_RTP_CONFIGURATION = HAP_UUID(0x116), C_VIDEO_TIERS = HAP_UUID(0x8043),
    C_RTP_CONTROL = HAP_UUID(0x8045), C_SETUP_ENDPOINTS = HAP_UUID(0x118), C_SESSIONS = HAP_UUID(0x8057),
    C_W_AUDIO = HAP_UUID(0x805a), C_W_VIDEO = HAP_UUID(0x8059), C_SOLICIT = HAP_UUID(0x8053), C_ANSWER = HAP_UUID(0x8054),
    C_W_CONTROL = HAP_UUID(0x8056), C_REOFFER = HAP_UUID(0x8058), C_UPDATE = HAP_UUID(0x805c);     /* Apple's guide, 4.17 to 4.22 */

#define HEAD(fmt, id, t, d, p) { fmt, 0, id, &t, d, 0, p }
static const struct c_string cap_version = { HEAD(F_STRING, 4401, C_VERSION, "version", PR), 64, (void *)read_version, 0, 0, 0 };
static const struct c_tlv cap_config = { HEAD(F_TLV8, 4402, C_CAPABILITIES, "camera-capabilities-configuration", PR), (void *)read_capabilities, 0, 0, 0 };
static const void *const cap_chars[] = { &cap_version, &cap_config, 0 };

static const struct c_bool g_indicator = { HEAD(F_BOOL, 4411, C_INDICATOR, "camera-operating-mode-indicator", EV | PR | PW | TW), (void *)read_indicator, (void *)write_indicator, 0, 0 };
static const struct c_uint8 g_hk_active = { HEAD(F_UINT8, 4412, C_HK_ACTIVE, "camera-active", EV | PR | PW), { 0, 0 }, 0, 0, 1, 1, 0, 0, 0, (void *)read_hk_active, (void *)write_hk_active, 0, 0 };
static const struct c_bool g_streaming = { HEAD(F_BOOL, 4413, C_STREAMING_ENABLED, "streaming-enabled", EV | PR | PW | TW), (void *)read_global_streaming, (void *)write_global_streaming, 0, 0 };
static const struct c_uint8 g_third_party = { HEAD(F_UINT8, 4414, C_THIRD_PARTY, "third-party-camera-active", EV | PR), { 0, 0 }, 0, 0, 1, 1, 0, 0, 0, (void *)read_true, 0, 0, 0 };
static const void *const global_chars[] = { &g_indicator, &g_hk_active, &g_streaming, &g_third_party, 0 };

static const struct c_data r_sensor = { HEAD(F_DATA, 4421, C_SENSOR, "sensor-uuid", PR), 16, (void *)read_sensor, 0, 0, 0 };
static const struct c_bool r_status = { HEAD(F_BOOL, 4422, C_STATUS_ACTIVE, "status-active", EV | PR), (void *)read_status_active, 0, 0, 0 };
static const struct c_bool r_streaming = { HEAD(F_BOOL, 4423, C_STREAMING_ENABLED, "streaming-enabled", EV | PR | PW | TW), (void *)read_rtp_streaming, (void *)write_rtp_streaming, 0, 0 };
static const struct c_tlv r_audio = { HEAD(F_TLV8, 4424, C_AUDIO_TIERS, "supported-audio-stream-tiers", EV | PR), (void *)read_audio_tiers, 0, 0, 0 };
static const struct c_tlv r_config = { HEAD(F_TLV8, 4425, C_RTP_CONFIGURATION, "supported-rtp-configuration", PR), (void *)read_rtp_configuration, 0, 0, 0 };
static const struct c_tlv r_video = { HEAD(F_TLV8, 4426, C_VIDEO_TIERS, "supported-video-stream-tiers", EV | PR), (void *)read_video_tiers, 0, 0, 0 };
static const struct c_tlv r_control = { HEAD(F_TLV8, 4427, C_RTP_CONTROL, "rtp-streaming-control", PR | PW | CP | WR), (void *)read_rtp_control, (void *)write_rtp_control, 0, 0 };
static const struct c_tlv r_setup = { HEAD(F_TLV8, 4428, C_SETUP_ENDPOINTS, "setup-endpoints", PR | PW | CP), (void *)read_setup_endpoints, (void *)write_setup_endpoints, 0, 0 };
static const void *const rtp_chars[] = { &r_sensor, &r_status, &r_streaming, &r_audio, &r_config, &r_video, &r_control, &r_setup, 0 };

static const struct c_data w_sensor = { HEAD(F_DATA, 4441, C_SENSOR, "sensor-uuid", PR), 16, (void *)read_sensor, 0, 0, 0 };
static const struct c_bool w_streaming = { HEAD(F_BOOL, 4442, C_STREAMING_ENABLED, "streaming-enabled", EV | PR | PW | TW), (void *)read_webrtc_streaming, (void *)write_webrtc_streaming, 0, 0 };
static const struct c_uint8 w_sessions = { HEAD(F_UINT8, 4443, C_SESSIONS, "webrtc-active-sessions", EV | PR), { 0, 0 }, 0, 0, 16, 1, 0, 0, 0, (void *)read_zero, 0, 0, 0 };
static const struct c_tlv w_audio = { HEAD(F_TLV8, 4444, C_W_AUDIO, "webrtc-supported-audio-stream-tiers", EV | PR), (void *)read_webrtc_audio_tiers, 0, 0, 0 };
static const struct c_tlv w_video = { HEAD(F_TLV8, 4445, C_W_VIDEO, "webrtc-supported-video-stream-tiers", EV | PR), (void *)read_video_tiers, 0, 0, 0 };
static const struct c_tlv w_solicit = { HEAD(F_TLV8, 4446, C_SOLICIT, "webrtc-solicit-offer", PR | PW | CP | WR), (void *)read_solicit_offer, (void *)write_solicit_offer, 0, 0 };
static const struct c_tlv w_answer = { HEAD(F_TLV8, 4447, C_ANSWER, "webrtc-provide-answer", PR | PW | CP | WR), (void *)read_provide_answer, (void *)write_provide_answer, 0, 0 };
static const struct c_tlv w_reoffer = { HEAD(F_TLV8, 4448, C_REOFFER, "webrtc-reoffer", PR | PW | CP | WR), (void *)read_reoffer, (void *)write_reoffer, 0, 0 };
static const struct c_tlv w_update = { HEAD(F_TLV8, 4449, C_UPDATE, "webrtc-update-session", PR | PW | CP | WR), (void *)read_update_session, (void *)write_update_session, 0, 0 };
static const struct c_tlv w_control = { HEAD(F_TLV8, 4450, C_W_CONTROL, "webrtc-streaming-control", PR | PW | CP | WR), (void *)read_webrtc_control, (void *)write_webrtc_control, 0, 0 };
static const void *const webrtc_chars[] = { &w_sensor, &w_streaming, &w_sessions, &w_audio, &w_video, &w_solicit, &w_answer, &w_reoffer, &w_update, &w_control, 0 };

/* Links as Scrypted's: RTP and WebRTC to each other and both to data stream (iid 240). */
static const uint64_t rtp_links[] = { 4440, 240, 0 }, webrtc_links[] = { 4420, 240, 0 };     /* 64-bit iids, as the ADK reads them */
static const struct service s_capabilities = { 4400, &T_CAPABILITIES, "camera-capabilities", 0, 0, 0, cap_chars };
static const struct service s_global = { 4410, &T_GLOBAL, "camera-global-operating-mode", 0, 0, 0, global_chars };
static const struct service s_rtp = { 4420, &T_RTP, "camera-multi-tier-rtp-stream-management", 0, 0, rtp_links, rtp_chars };
static const struct service s_webrtc = { 4440, &T_WEBRTC, "camera-webrtc-stream-management", 0, 0, webrtc_links, webrtc_chars };

/* ---- camera motion zones: kept as the hub writes them, not applied to the vendor's detection ---- */
static uint8_t zones[512], zones_active;
static uint32_t zones_len;
static uint8_t read_zones_active(void *s, const struct request *r, uint8_t *v, void *c) { (void)s; (void)r; (void)c; *v = zones_active; return OK; }
static uint8_t write_zones_active(void *s, const struct request *r, uint32_t v, void *c)
{
    (void)s; (void)r; (void)c; zones_active = v ? 1 : 0;
    note("motion zones active", &zones_active, 1); return OK;
}
static uint8_t read_zones(void *s, const struct request *r, struct writer *w, void *c)
{
    (void)s; (void)r; (void)c;
    return zones_len ? append(w, zones, zones_len) : OK;
}
static uint8_t write_zones(void *s, const struct request *r, const struct reader *rd, void *c)
{
    (void)s; (void)r; (void)c;
    uint32_t n = rd && rd->bytes ? rd->length : 0;
    if (n > sizeof zones) { note("motion zones: too long", 0, 0); return INVALID; }
    copy(zones, rd ? rd->bytes : 0, n); zones_len = n;
    note("motion zones written", zones, n > 64 ? 64 : n); return OK;
}
static const struct uuid T_ZONES = HAP_UUID(0x8021), C_ACTIVE = HAP_UUID(0xb0), C_ZONES = HAP_UUID(0x8022);
static const struct c_uint8 z_active = { HEAD(F_UINT8, 4471, C_ACTIVE, "active", EV | PR | PW), { 0, 0 }, 0, 0, 1, 1, 0, 0, 0, (void *)read_zones_active, (void *)write_zones_active, 0, 0 };
static const struct c_tlv z_zones = { HEAD(F_TLV8, 4472, C_ZONES, "camera-zones", PR | PW), (void *)read_zones, (void *)write_zones, 0, 0 };
static const struct c_string z_version = { HEAD(F_STRING, 4473, C_VERSION, "version", PR), 64, (void *)read_version, 0, 0, 0 };
static const void *const zones_chars[] = { &z_active, &z_zones, &z_version, 0 };
static const struct service s_zones = { 4470, &T_ZONES, "camera-motion-zones", 0, 0, 0, zones_chars };

/* ---- the motion sensor's two newer characteristics ---- */
static uint8_t contributing[20] = { 1, 18, 1, 16 };   /* one entry {1: sensor UUID}; filled in at start */
static uint8_t read_contributing(void *s, const struct request *r, struct writer *w, void *c)
{
    (void)s; (void)r; (void)c;
    return VENDOR_MOTION ? append(w, contributing, sizeof contributing) : OK;
}
static const struct uuid C_CONTRIBUTING = HAP_UUID(0x8086), C_MOTION_ENABLED = HAP_UUID(0x8087);
static const struct c_tlv m_contributing = { HEAD(F_TLV8, 4460, C_CONTRIBUTING, "contributing-sensors", EV | PR), (void *)read_contributing, 0, 0, 0 };
#define MOTION_FILE "/tmp/hk3/motion-enabled"
/* Even generations admit events. Home writes and final HAP deliveries run on
 * the ADK loop. NNG ingress and the vendor dispatch worker run separately. */
static unsigned motion_generation;
static unsigned current_motion_generation(void) { return __atomic_load_n(&motion_generation, __ATOMIC_ACQUIRE); }
static int waiting_for_motion, motion_save_pending;
static void load_motion(void)
{
    uint8_t v[2];
    long fd = sys3(SYS_OPEN, (long)MOTION_FILE, 0, 0);
    long n = fd < 0 ? fd : sys3(SYS_READ, fd, (long)v, sizeof v);
    if (fd >= 0) sys3(SYS_CLOSE, fd, 0, 0);
    motion_save_pending = fd != -2 && (n != 1 || v[0] > 1);
    waiting_for_motion = fd != -2 && (motion_save_pending || !v[0]);
    __atomic_store_n(&motion_generation, (unsigned)waiting_for_motion, __ATOMIC_RELEASE);
}

static uint8_t read_motion_enabled(void *s, const struct request *r, uint8_t *v, void *c)
{
    (void)s; (void)r; (void)c;
    *v = !(current_motion_generation() & 1); return OK;
}
static uint8_t write_motion_enabled(void *s, const struct request *r, uint32_t v, void *c)
{
    (void)c;
    if (v > 1) return INVALID;
    unsigned g = current_motion_generation();
    uint8_t enabled = (uint8_t)v;
    if (enabled != !(g & 1)) {
        /* Close immediately; reopen only after the save succeeds. */
        if (enabled && save_preference(MOTION_FILE, &enabled, 1)) {
            motion_save_pending = 1; return UNKNOWN;
        }
        __atomic_store_n(&motion_generation, g + 1, __ATOMIC_RELEASE);
        waiting_for_motion = 1;
        if (!enabled && VENDOR_MOTION) VENDOR_CALL(0x404c70, 0, 0, 0, 0);
        motion_save_pending = !enabled;
        VENDOR_CALL(RAISE_EVENT, s, r->characteristic, r->service, r->accessory);
    }
    if (motion_save_pending) motion_save_pending = save_preference(MOTION_FILE, &enabled, 1) != 0;
    return motion_save_pending ? UNKNOWN : OK;
}

/* The synchronous stock calls build the message and schedule the ADK callback.
 * Serialize each stage's callers while it passes its generation into the copy.
 * The Home thread never takes either mutex. */
static uint32_t topic_mutex[8], dispatch_mutex[8];
static unsigned topic_generation, dispatch_generation;
static int motion_topic(const uint32_t *payload, unsigned size)
{
    unsigned g = current_motion_generation();
    if (payload[0] || (payload[1] != 12 && payload[1] != 1))
        return VENDOR_CALL(0x53fad4, payload, size, 0, 0);
    if (g & 1) return 0;
    VENDOR_CALL(0x675660, topic_mutex, 0, 0, 0);
    topic_generation = g;
    int result = VENDOR_CALL(0x53fad4, payload, size, 0, 0);
    VENDOR_CALL(0x675ad0, topic_mutex, 0, 0, 0);
    return result;
}
static int enqueue_motion(uint32_t *msg, unsigned size)
{
    if (!msg[1]) msg[2] = topic_generation; /* zero-filled spare word in 0xa18-byte event */
    return VENDOR_CALL(0x53f87c, msg, size, 0, 0);
}
static int dispatch_motion(const uint32_t *msg)
{
    if (msg[1]) return VENDOR_CALL(0x53a200, msg[1], 0, 0, 0);
    if (msg[2] != current_motion_generation() || (msg[2] & 1)) return 0;
    VENDOR_CALL(0x675660, dispatch_mutex, 0, 0, 0);
    dispatch_generation = msg[2];
    int result = VENDOR_CALL(0x53a200, 0, 0, 0, 0);
    VENDOR_CALL(0x675ad0, dispatch_mutex, 0, 0, 0);
    return result;
}
struct motion_delivery { uint32_t *camera; unsigned generation; };
static void deliver_motion(const struct motion_delivery *event, unsigned size)
{
    if (size != sizeof *event || event->generation != current_motion_generation() || (event->generation & 1)) return;
    waiting_for_motion = 0;
    VENDOR_CALL(0x53749c, *event->camera, 0, 0, 0);
}
static uint8_t schedule_motion(void *callback, uint32_t **context, unsigned size)
{
    if (**context) return VENDOR_CALL(0x4e89e8, callback, context, size, 0);
    struct motion_delivery event = { *context, dispatch_generation };
    return VENDOR_CALL(0x4e89e8, deliver_motion, &event, sizeof event, 0);
}
static void clear_motion(unsigned channel)
{
    if (channel || !waiting_for_motion) VENDOR_CALL(0x537578, channel, 0, 0, 0);
}
static void set_motion(unsigned active)
{
    if (!waiting_for_motion) VENDOR_CALL(0x404c70, active, 0, 0, 0);
}

static const struct c_bool m_enabled = { HEAD(F_BOOL, 4461, C_MOTION_ENABLED, "motion-enabled", EV | PR | PW | TW), (void *)read_motion_enabled, (void *)write_motion_enabled, 0, 0 };
static const void *motion_chars[8];

/* Where the vendor's Motion Detected events now go: the same event, then Contributing Sensors. */
static void raise_motion(void *server, const void *characteristic, const void *service, const void *accessory)
{
    VENDOR_CALL(RAISE_EVENT, server, characteristic, service, accessory);
    if ((uintptr_t)characteristic == MOTION_DETECTED) VENDOR_CALL(RAISE_EVENT, server, &m_contributing, service, accessory);
}

#ifndef HK3_HOST_TEST
static int writable(uint32_t addr, int on) { return sys3(SYS_MPROTECT, (long)(addr & ~0xfffu), 4096, on ? 7 : 5) == 0; }
static void poke(uint32_t addr, uint32_t v) { *(volatile uint32_t *)addr = v; sys3(SYS_CACHEFLUSH, addr, 4, 3); }

static void extend_motion_sensor(void)
{
    const uint32_t *chars = (const uint32_t *)MOTION_CHARS, *stub = (const uint32_t *)STUB;
    for (int i = 0; i < 5; i++) if (chars[i] != MOTION_STOCK[i]) { note("motion sensor differs; left as it was", 0, 0); return; }
    for (int i = 0; i < 3; i++) if (*(const uint32_t *)RAISE_MOTION_CALLS[i] != JAL(RAISE_EVENT)) { note("motion event call differs; left as it was", 0, 0); return; }
    for (int i = 0; i < 4; i++) if (stub[i] != STUB_WAS[i]) { note("stub area differs; left as it was", 0, 0); return; }
    if (*(const uint32_t *)(MOTION_SERVICE + 28) != MOTION_CHARS) { note("motion service differs; left as it was", 0, 0); return; }
    copy(contributing + 4, SENSOR_UUID, 16);
    for (int i = 0; i < 4; i++) motion_chars[i] = (const void *)(uintptr_t)chars[i];
    motion_chars[4] = &m_contributing; motion_chars[5] = &m_enabled; motion_chars[6] = 0;
    uint32_t to = (uint32_t)(uintptr_t)raise_motion;
    const uint32_t jump[4] = { 0x3c190000u | to >> 16, 0x37390000u | (to & 0xffff), 0x03200008u, 0 };   /* lui/ori t9; jr t9; nop */
    /* Both worker cases normally extract channel (+4). Pass the entire copied
     * message so its generation survives even an off/on between queue stages. */
    static const struct { uint32_t site, was, value; } edits[] = {
        { 0x53fa4c, JAL(0x53f87c), JAL(0x6764a0) }, { 0x53fab4, JAL(0x53f87c), JAL(0x6764a0) },
        { 0x53b764, 0x8c420004, 0 }, { 0x53b76c, JAL(0x53a200), JAL(0x6764b0) },
        { 0x53b7c4, 0x8c420004, 0 }, { 0x53b7cc, JAL(0x53a200), JAL(0x6764b0) },
        { 0x537828, JAL(0x4e89e8), JAL(0x6764c0) },
        { 0x405b3c, JAL(0x404c70), JAL(0x6764d0) }, { 0x404eec, JAL(0x404c70), JAL(0x6764d0) },
        { 0x53777c, JAL(0x537578), JAL(0x6764e0) }
    };
    const uintptr_t handlers[] = { (uintptr_t)enqueue_motion, (uintptr_t)dispatch_motion,
        (uintptr_t)schedule_motion, (uintptr_t)set_motion, (uintptr_t)clear_motion };
    static const uint32_t pages[] = { MOTION_SERVICE, STUB, 0x404cf0, 0x537554, 0x53fa4c, 0x53b764,
        0x405b3c, 0x64c794 };
    if (*(const uint32_t *)0x64c794 != 0x53fad4) { note("motion sensor: its topic entry is not the one expected; left as it was", 0, 0); return; }
    for (unsigned i = 0; i < sizeof edits / sizeof edits[0]; i++)
        if (*(const uint32_t *)edits[i].site != edits[i].was) { note("motion sensor: a site to edit is not as expected; left as it was", 0, 0); return; }
    for (unsigned i = 0; i < sizeof handlers / sizeof handlers[0] * 4; i++)
        if (((const uint32_t *)0x6764a0)[i] != STUB_WAS[i % 4]) { note("motion sensor: the stub space is not free; left as it was", 0, 0); return; }
    for (unsigned i = 0; i < sizeof pages / sizeof pages[0]; i++) if (!writable(pages[i], 1)) {
        while (i) writable(pages[--i], 0);
        note("mprotect refused; motion sensor left as it was", 0, 0); return;
    }
    load_motion();
    for (unsigned i = 0; i < sizeof handlers / sizeof handlers[0]; i++) {
        uint32_t base = 0x6764a0 + i * 16;
        poke(base, 0x3c190000u | handlers[i] >> 16);
        poke(base + 4, 0x37390000u | (handlers[i] & 0xffff));
        poke(base + 8, 0x03200008u); poke(base + 12, 0);
    }
    for (unsigned i = 0; i < sizeof edits / sizeof edits[0]; i++) poke(edits[i].site, edits[i].value);
    *(volatile uint32_t *)0x64c794 = (uint32_t)(uintptr_t)motion_topic;
    for (int i = 0; i < 4; i++) poke(STUB + 4 * i, jump[i]);
    *(volatile uint32_t *)(MOTION_SERVICE + 28) = (uint32_t)(uintptr_t)motion_chars;
    for (int i = 0; i < 3; i++) poke(RAISE_MOTION_CALLS[i], JAL(STUB));
    for (unsigned i = 0; i < sizeof pages / sizeof pages[0]; i++) writable(pages[i], 0);
    note("motion sensor: contributing sensors and motion enabled added", 0, 0);
}
#endif

static uint8_t read_unavailable(void *s, const struct request *r, struct writer *w, void *c)
{
    (void)s; (void)r; (void)c; static const uint8_t v[3] = { 1, 1, 2 };   /* status: unavailable */
    return append(w, v, sizeof v);
}
/* The vendor's answer, then one more video codec configuration: type 1, Main profile, level 4,
 * 3840x2160 at 20 fps (widths and heights little-endian, as HAP writes them). */
static uint8_t HEVC_RECORDING[28] = { 0, 0, 1, 24, 1, 1, 1, 2, 6, 1, 1, 1, 2, 1, 2,
                                            3, 11, 1, 2, 0x00, 0x0f, 2, 2, 0x70, 0x08, 3, 1, 20 };
static uint8_t read_video_recording(void *s, const struct request *r, struct writer *w, void *c)
{
    uint32_t start = w ? w->length : 0;
    uint8_t e = ((uint8_t (*)(void *, const struct request *, struct writer *, void *))VIDEO_RECORDING_READ)(s, r, w, c);
    if (e != OK) return e;
    static int told;
    if (!told++) note("supported video recording, as the vendor offers it", w->bytes + start, w->length - start);
    e = append(w, HEVC_RECORDING, sizeof HEVC_RECORDING);
    note(e == OK ? "supported video recording read: H.265 3840x2160 entry added" : "no room for the H.265 entry", 0, 0);
    return OK;
}
#ifndef HK3_HOST_TEST
static void probe_hevc_recording(void)
{
    const struct c_tlv *c = (const struct c_tlv *)VIDEO_RECORDING;
    if (c->h.format != F_TLV8 || c->h.type->b[12] != 0x06 || c->h.type->b[13] != 0x02 || (uint32_t)(uintptr_t)c->read != VIDEO_RECORDING_READ) {
        note("video recording configuration differs; left as it was", 0, 0); return;
    }
    char digit = 0;
    if (read_file("/tmp/hk3-probe-hevc-recording", &digit, 1) == 1 && digit >= '0' && digit <= '9') HEVC_RECORDING[6] = (uint8_t)(digit - '0');
    if (!writable(VIDEO_RECORDING, 1)) { note("mprotect refused; video recording configuration left as it was", 0, 0); return; }
    *(void *volatile *)&((struct c_tlv *)VIDEO_RECORDING)->read = (void *)read_video_recording;
    writable(VIDEO_RECORDING, 0);
    note("probing H.265 recording, codec type", &HEVC_RECORDING[6], 1);
}

static void legacy_unavailable(void)
{
    for (int i = 0; i < 2; i++) {
        const struct c_tlv *c = (const struct c_tlv *)LEGACY_STATUS[i];
        if (c->h.format != F_TLV8 || c->h.type->b[12] != 0x20 || c->h.type->b[13] != 0x01 || (uint32_t)(uintptr_t)c->read != LEGACY_STATUS_READ) {
            note("old streaming status differs; left as it was", 0, 0); return;
        }
    }
    if (!writable(LEGACY_STATUS[0], 1) || !writable(LEGACY_STATUS[1], 1)) { note("mprotect refused; old streaming status left as it was", 0, 0); return; }
    for (int i = 0; i < 2; i++) *(void *volatile *)&((struct c_tlv *)LEGACY_STATUS[i])->read = (void *)read_unavailable;
    writable(LEGACY_STATUS[0], 0); writable(LEGACY_STATUS[1], 0);
    note("old RTP stream services report unavailable", 0, 0);
}
#endif

/* ---- 4K recordings: the ADK's recorder sends hk3tx's fragments instead of the vendor's ---- */
#define GET_CHUNK 0x504d54u           /* HAPPlatformCameraRecordingGetMP4Chunk */
#define GET_CHUNK_CALL 0x50542cu      /* its one call, in CheckSendData */
#define CAMERA_CONTEXT 0x52e894u      /* the vendor's camera context getter; +0xf0 is end of stream */
#define STUB2 0x676470u               /* the next 16 bytes of the unused tail */
#define REC_LEFT 0x1d0u               /* recorder: bytes left in the fragment being sent */
#define REC_FRAGMENT 0x1e0u           /* recorder: its fragment number, 0 before the movie header */
#define EOS 0xf0u
#define CHUNK_MAX 0x40000u
#define REC_DIR "/tmp/hk3rec/"
enum { BUSY = 6 };
typedef uint8_t (*chunk_fn)(void *, uint8_t *, uint32_t, uint32_t *, uint32_t *, uint32_t *, uint8_t *);
typedef uint8_t *(*context_fn)(int);
#ifndef HK3_HOST_TEST
#define VENDOR_GET_CHUNK ((chunk_fn)GET_CHUNK)
#define VENDOR_CONTEXT ((context_fn)CAMERA_CONTEXT)
#endif
static uint8_t scratch[CHUNK_MAX];  /* where the vendor's own chunks go, unsent */
static struct { _Atomic int on; int eos_held, told_init, told_backlog, waiting; uint32_t object, offset, chunk, left_mine, left_theirs, flushed, skipped; long keep, progress; uint32_t generation; int lost, eos_sent; } rc;
static int recording_on(void) { return rc.on; }

/* Eufy's recorder queue (recorder + 0x9c): a ring (+0 base, +4 size) of 16-byte headers (time,
 * length, flags) each followed by its data; +8 write position, +0xc committed read position, +0x10
 * read cursor, +0x18 mutex. Flags are 0 for audio, non-zero for video, with 0x40 on the key frame
 * that starts a fragment. The vendor's fragment builder (HAPPlatformCameraRecordingGetFragmentHeader)
 * walks from the read position to the next 0x40 and asserts on 1000 samples of either kind, on 40
 * runs (a run is audio or video with none of the other between), and on audio before any video.
 * Its fragments are thrown away here, so the same walk is done first, under the queue's mutex. When
 * the vendor would assert, the queue is emptied and the recorder set to "paused", as the vendor's
 * own producer does when the ring is full: it then takes nothing until the next fragment start. */
#define REC_QUEUE 0x9cu
#define REC_AUDIO_ON 0x1bdu           /* recorder: audio samples are taken */
#define REC_STATE 0xd8u               /* recorder: 0 disabled (the vendor answers at once), 1 monitoring, 2 recording, 3 paused */
#define STATE_RECORDING 2
#define STATE_PAUSED 3
#define QUEUE_REWIND 0x501574u        /* the vendor's queue code, to check it is the one read */
#define QUEUE_PEEK 0x501ef0u
#define QUEUE_REWIND_WAS 0x27bdffe0u  /* addiu sp, sp, -0x20 */
#define QUEUE_PEEK_WAS 0x27bdffc8u    /* addiu sp, sp, -0x38 */
#define MUTEX_LOCK 0x675660u          /* homekit's PLT entries */
#define MUTEX_UNLOCK 0x675ad0u
#define SAMPLES_MAX 900               /* of video or of audio; the vendor asserts at 1000 */
#define RUNS_MAX 36                   /* the vendor asserts at 40; its 4 s fragments have 14 to 18 */
#define WALK_MAX 8000                 /* entries */
#ifndef RING_BASE
#define RING_BASE(q) ((const uint8_t *)(uintptr_t)*(const volatile uint32_t *)(q))
#endif
enum { Q_SAFE, Q_EMPTY, Q_AUDIO_FIRST, Q_TOO_LONG, Q_BROKEN };
struct walk { uint32_t video, audio, runs, used, size; };
static uint32_t ring_word(const uint8_t *base, uint32_t size, uint32_t at)
{
    uint32_t v = 0;
    for (int i = 3; i >= 0; i--) v = v << 8 | base[(at + (uint32_t)i) % size];
    return v;
}

/* The vendor's walk without its assertions: what it would meet from the read position. Mutex held. */
static int queue_walk(const uint8_t *recorder, struct walk *k)
{
    const uint8_t *q = recorder + REC_QUEUE, *base = RING_BASE(q);
    uint32_t size = *(const volatile uint32_t *)(q + 4), w = *(const volatile uint32_t *)(q + 8), at = *(const volatile uint32_t *)(q + 0xc);
    int audio_on = recorder[REC_AUDIO_ON] != 0;
    uint32_t before = 0;
    k->video = k->audio = k->runs = k->used = 0; k->size = size;
    if (!base || size < 64 || w >= size || at >= size) return Q_BROKEN;
    k->used = (w - at + size) % size;
    if (at == w) return Q_EMPTY;
    for (uint32_t n = 0; at != w; n++) {
        uint32_t room = (w - at + size) % size, len = ring_word(base, size, at + 8), flags = ring_word(base, size, at + 12);
        if (n >= WALK_MAX || room < 16 || len > room - 16) return Q_BROKEN;
        if (!flags) {
            if (audio_on) {
                if (!k->runs) return Q_AUDIO_FIRST;
                if (before) k->runs++;
                if (++k->audio >= SAMPLES_MAX || k->runs >= RUNS_MAX) return Q_TOO_LONG;
            }
        } else {
            if ((flags & 0x40) && k->video) return Q_SAFE;       /* the fragment ends here */
            if (!before) k->runs++;
            if (++k->video >= SAMPLES_MAX || k->runs >= RUNS_MAX) return Q_TOO_LONG;
        }
        before = flags;
        at = (at + 16 + len) % size;
    }
    return Q_SAFE;                                               /* an unfinished fragment: the vendor waits for more */
}

/* 1 when the vendor's fragment builder can be called. An empty queue is not handed to it either:
 * it would only wait, and while recording audio could land in it before the vendor looks. */
static int vendor_ready(uint8_t *recorder)
{
    static int checked = -1;
    if (checked < 0) checked = VENDOR_WORD(QUEUE_REWIND) == QUEUE_REWIND_WAS && VENDOR_WORD(QUEUE_PEEK) == QUEUE_PEEK_WAS;
    if (!checked) return 1;
    uint8_t *q = recorder + REC_QUEUE;
    struct walk k;
    int forced = exists("/tmp/hk3-test-pause");                  /* a trial switch: the recovery, once, on a healthy queue */
    VENDOR_CALL(MUTEX_LOCK, q + 0x18, 0, 0, 0);
    int r = queue_walk(recorder, &k), state = recorder[REC_STATE];
    if (forced && r == Q_SAFE) { sys3(SYS_UNLINK, (long)"/tmp/hk3-test-pause", 0, 0); r = Q_TOO_LONG; } else forced = 0;
    if (r > Q_EMPTY) {
        *(volatile uint32_t *)(q + 0xc) = *(volatile uint32_t *)(q + 0x10) = *(volatile uint32_t *)(q + 8);
        if (state == STATE_RECORDING) recorder[REC_STATE] = STATE_PAUSED;   /* monitoring queues no audio and is left as it is */
    }
    VENDOR_CALL(MUTEX_UNLOCK, q + 0x18, 0, 0, 0);
    uint8_t c[10] = { (uint8_t)r, (uint8_t)(k.video >> 8), (uint8_t)k.video, (uint8_t)(k.audio >> 8), (uint8_t)k.audio, (uint8_t)k.runs, (uint8_t)state,
                      (uint8_t)(k.used >> 18), (uint8_t)(k.used >> 10), (uint8_t)(k.size >> 16) };
    if (r > Q_EMPTY) {
        rc.flushed++; rc.waiting = 1;
        note(forced ? "4K recording: trial of the recovery (verdict, video, audio, runs, state, KiB queued x2, ring in 64 KiB); queue emptied, a recording recorder paused until a fragment start"
                    : "4K recording: the vendor would assert (verdict, video, audio, runs, state, KiB queued x2, ring in 64 KiB); queue emptied, a recording recorder paused until a fragment start", c, 10);
    } else if (r == Q_SAFE) {
        if (rc.waiting) { rc.waiting = 0; note("4K recording: the vendor's queue starts at a fragment again", 0, 0); }
        if (rc.told_backlog < 3) { rc.told_backlog++; note("4K recording: the vendor's next fragment (verdict, video, audio, runs, state, KiB queued x2, ring in 64 KiB)", c, 10); }
    }
    return r == Q_SAFE;
}

/* Each clip owns its init segment and numbered fragments. */
static void object_path(char *p, uint32_t k)
{
    const char *d = REC_DIR, *x = k ? ".m4s" : "init.mp4"; uint32_t n = 0;
    while (*d) p[n++] = *d++;
    for (int i = 28; i >= 0; i -= 4) p[n++] = "0123456789abcdef"[rc.generation >> i & 15];
    p[n++] = '-';
    if (k) { char t[10]; int m = 0; while (k) { t[m++] = (char)('0' + k % 10); k /= 10; } while (m) p[n++] = t[--m]; }
    while (*x) p[n++] = *x++;
    p[n] = 0;
}

static void rec_end(const char *why)
{
    if (!rc.on) return;
    uint8_t e[5] = { 'E' }; copy(e + 1, &rc.generation, 4); to_sender(e, sizeof e);
    uint8_t k[4] = { (uint8_t)(rc.object >> 24), (uint8_t)(rc.object >> 16), (uint8_t)(rc.object >> 8), (uint8_t)rc.object };
    note(why, k, 4);
    rc.on = 0;
}

/* The producer holds the directory lock from before init until its last unlink or its death. */
static int producer_gone(void)
{
    long fd = sys3(SYS_OPEN, (long)REC_DIR, 0, 0);
    if (fd < 0) return 1;
    int gone = sys3(SYS_FLOCK, fd, 1 | 4, 0) == 0;    /* LOCK_SH | LOCK_NB */
    sys3(SYS_CLOSE, fd, 0, 0);
    return gone;
}

static void rec_begin(void)
{
    uint8_t r[7] = { 'R', 4000 & 0xff, 4000 >> 8 };
    if (!rc.generation && read_file("/dev/urandom", &rc.generation, 4) != 4) { rc.lost = 1; return; }
    rc.generation++; if (!rc.generation) rc.generation++;
    copy(r + 3, &rc.generation, 4); to_sender(r, sizeof r);
    rc.on = 1; rc.object = 0; rc.offset = 0; rc.chunk = 1; rc.eos_held = 0; rc.waiting = 0; rc.progress = rc.keep = now_sec();
    note("4K recording: asked hk3tx for fragments", 0, 0);
}

/* In place of the vendor's: the same outputs and recorder state, but the chunks of hk3tx's files.
 * The vendor's still runs into scratch, so its queue drains and its state decides when to stop. */
static uint8_t get_chunk(void *recorder, uint8_t *bytes, uint32_t max, uint32_t *num, uint32_t *fragment, uint32_t *chunk, uint8_t *last)
{
    volatile uint32_t *left = (volatile uint32_t *)((uint8_t *)recorder + REC_LEFT);
    volatile uint32_t *theirs = (volatile uint32_t *)((uint8_t *)recorder + REC_FRAGMENT);
    if (!camera_on()) { rec_end("4K recording: stopped, the camera is switched off, after object"); *num = 0; return STATE; }
    int fresh = *theirs == 0;                                   /* a stream the ADK just opened: movie headers first */
    static long stall_until;                                     /* a trial switch: the vendor's recorder left unread for 45 s, */
    if (!fresh && !stall_until && exists("/tmp/hk3-test-stall")) {   /* as when the hub stops reading; the file may hold seconds */
        char t[8] = { 0 }; long secs = 0;
        for (long i = 0, n = read_file("/tmp/hk3-test-stall", t, sizeof t - 1); i < n && t[i] >= '0' && t[i] <= '9'; i++) secs = secs * 10 + t[i] - '0';
        if (secs < 1 || secs > 120) secs = 45;
        sys3(SYS_UNLINK, (long)"/tmp/hk3-test-stall", 0, 0); stall_until = now_sec() + secs;
        uint8_t s1 = (uint8_t)secs;
        note("4K recording: test stall, the vendor's recorder left unread for this many seconds", &s1, 1);
    }
    if (stall_until > 0 && now_sec() < stall_until) { *num = 0; return BUSY; }
    if (stall_until > 0) { stall_until = -1; note("4K recording: test stall over", 0, 0); }
    static long slow_checked, slow_next; static int slow_every;  /* another: while /tmp/hk3-test-slow exists one call goes */
    long t_now = now_sec();                        /* through every so many seconds, as when the hub reads slowly */
    if (t_now != slow_checked) {
        char t[8] = { 0 }; long n = read_file("/tmp/hk3-test-slow", t, sizeof t - 1); int secs = 0;
        for (long i = 0; i < n && t[i] >= '0' && t[i] <= '9'; i++) secs = secs * 10 + t[i] - '0';
        secs = n < 0 ? 0 : secs < 1 || secs > 60 ? 7 : secs;
        uint8_t s1 = (uint8_t)secs;
        if (secs != slow_every) note(secs ? "4K recording: test, one call let through every this many seconds" : "4K recording: slow test over", &s1, secs ? 1 : 0);
        slow_checked = t_now; slow_every = secs;
    }
    if (slow_every && !fresh) { if (t_now < slow_next) { *num = 0; return BUSY; } slow_next = t_now + slow_every; }
    if (fresh) { if (rc.on) rec_end("4K recording: the ADK started a new stream after object"); rc.eos_sent = 0; }
    else if ((rc.on || rc.eos_sent) && *left == rc.left_mine) { *left = rc.left_theirs; rc.eos_sent = 0; }   /* once more after end of stream */
    uint32_t n2 = 0, f2 = 0, c2 = 0; uint8_t l2 = 0, e = BUSY;
    /* the vendor builds its next fragment header when it has nothing left: only if its queue is fit for it */
    if (fresh || *left != 0 || !((uint8_t *)recorder)[REC_STATE] || vendor_ready((uint8_t *)recorder))
        e = VENDOR_GET_CHUNK(recorder, scratch, sizeof scratch, &n2, &f2, &c2, &l2);
    else rc.skipped++;
    if (e == OK && f2 == 0 && n2 && !rc.told_init++) note("the vendor's init segment", scratch, n2 > 640 ? 640 : n2);
    if (e == STATE) { rec_end("4K recording: the recorder stopped after object"); *num = 0; return e; }
    rc.left_theirs = *left;
    if (fresh && e != OK) { *num = 0; return e; }               /* in step: no 4K movie header before the vendor has its own */
    if (fresh) rc.lost = 0;
    if (!rc.on && !rc.lost) rec_begin();
    if (rc.lost) { *num = 0; return STATE; }
    long now = now_sec();
    if (now - rc.keep >= 2) { uint8_t k[5] = { 'K' }; copy(k + 1, &rc.generation, 4); to_sender(k, sizeof k); rc.keep = now; }

    *num = 0; *fragment = rc.object; *chunk = rc.chunk; *last = 0;
    char path[48]; object_path(path, rc.object);
    long fd = sys3(SYS_OPEN, (long)path, 0, 0), size = -1, n = -1;
    if (fd >= 0) {
        size = sys3(SYS_LSEEK, fd, 0, 2);
        if (size > (long)rc.offset && sys3(SYS_LSEEK, fd, (long)rc.offset, 0) == (long)rc.offset) {
            uint32_t want = (uint32_t)size - rc.offset;
            n = sys3(SYS_READ, fd, (long)bytes, want < max ? want : max);
        }
        sys3(SYS_CLOSE, fd, 0, 0);
    }
    if (n <= 0) {
        *left = rc.left_mine = rc.left_theirs;
        long waited = now - rc.progress;
        if (waited < 2 || (waited < 20 && (!rc.object || !producer_gone()))) return BUSY;
        rc.lost = 1; rec_end("4K recording: producer stopped after object"); return STATE;
    }
    rc.progress = now;
    int done = rc.offset + (uint32_t)n == (uint32_t)size;
    *num = (uint32_t)n; *last = (uint8_t)done;
    *left = rc.left_mine = (uint32_t)size - rc.offset - (uint32_t)n;
    /* the vendor sets end of stream when motion ends; it goes out with the next packet, so it waits
     * for the last chunk of this object rather than cut it short */
    uint8_t *ctx = VENDOR_CONTEXT(0);
    if (ctx && ctx[EOS] && !done) { ctx[EOS] = 0; rc.eos_held = 1; }
    else if (ctx && rc.eos_held && done) { ctx[EOS] = 1; rc.eos_held = 0; }
    if (done) { sys3(SYS_UNLINK, (long)path, 0, 0); rc.object++; rc.offset = 0; rc.chunk = 1; }
    else { rc.offset += (uint32_t)n; rc.chunk++; }
    /* end of stream goes out with this chunk and nothing after it is read: hk3tx stops and clears its fragments now */
    if (done && ctx && ctx[EOS]) { rec_end("4K recording: end of stream sent after object"); rc.lost = 1; rc.eos_sent = 1; }
    return OK;
}

/* A tile's first snapshot after a quiet spell: homekit asks the app, sleeps 1 s and reads what it
 * holds, but the app then takes 1.2 to 2.6 s, so the tile gets an older picture or none. homekit's
 * one call to HK_Snapshot_Consume comes here, and waits up to 3 s more for the picture asked for. */
#define SNAP_CONSUME 0x52d988u        /* (camera, queue, fill, snapshot): 1 when a snapshot was handed over */
#define SNAP_CONSUME_CALL 0x4fc624u   /* its call in HAPPlatformCameraInputTakeSnapshot */
#define STUB3 0x676480u               /* 16 more bytes of the unused tail */
#define SNAP_WAIT_MS 3000
#define SNAP_SLEEP_CALL 0x4fc5dcu     /* homekit's sleep(1) before that call: taken out, as the wait below does its job */
#define SNAP_SLEEP_WAS 0x0c19d890u    /* jal sleep, after addiu a0, zero, 1 */
static int snap_no_sleep, snap_no_wait;
#ifndef SNAP_ENTRY                    /* the queue's entry: word 3 is its state (2 unread), word 6 when it came (ms) */
#define SNAP_ENTRY(q) ((const volatile uint32_t *)(uintptr_t)(*(const volatile uint32_t *)((q) + 4) + (*(const volatile uint32_t *)((q) + 8) << 5)))
#endif
static unsigned snap_waited;
static long snap_consume(long camera, uint8_t *q, long fill, long snapshot)
{
    uint32_t asked = *(const volatile uint32_t *)(q + 0x28) - (snap_no_sleep ? 100 : 1500);   /* homekit's clock when it asked, less its sleep */
    if (fresh_snapshot == 1) {
        snapshot_floor = *(const volatile uint32_t *)(q + 0x28) + 1;
        fresh_snapshot = 2;
    }
    for (int i = 0; !snap_no_wait && i < (SNAP_WAIT_MS + (snap_no_sleep ? 1000 : 0)) / 20; i++) {
        const volatile uint32_t *e = SNAP_ENTRY(q);
        if (!camera_on()) return 0;
        if (e[3] == 2 && (!fresh_snapshot || (int32_t)(e[6] - snapshot_floor) >= 0) &&
            (uint32_t)(e[6] - asked) < 0x80000000u)
            return VENDOR_CALL(SNAP_CONSUME, camera, q, fill, snapshot);
        if (!i) snap_waited++;
        sys3(SYS_POLL, 0, 0, 20);
    }
    if (!camera_on() || (fresh_snapshot && (int32_t)(SNAP_ENTRY(q)[6] - snapshot_floor) < 0)) return 0;
    return VENDOR_CALL(SNAP_CONSUME, camera, q, fill, snapshot);
}
#ifndef HK3_HOST_TEST
/* Eufy refuses pairing while the camera is bound to an Eufy account and the app has not
 * authorised HomeKit (0x2418c84 is 0), in both the setup-info loader and the setup-info getter.
 * Each check starts with `bne` past it when not bound; making that branch unconditional skips it. */
static const uint32_t GATE_AT[2] = { 0x4f2a50, 0x496564 };
static const uint32_t GATE_WAS[2] = { 0x1462002c, 0x14620028 }, GATE_NOW[2] = { 0x1000002c, 0x10000028 };
static void open_pairing(void)
{
    for (int i = 0; i < 2; i++)
        if (*(const uint32_t *)GATE_AT[i] != GATE_WAS[i] && *(const uint32_t *)GATE_AT[i] != GATE_NOW[i]) { note("pairing check differs; left as it was", 0, 0); return; }
    for (int i = 0; i < 2; i++) if (!writable(GATE_AT[i], 1)) { note("mprotect refused; pairing check left as it was", 0, 0); return; }
    for (int i = 0; i < 2; i++) { poke(GATE_AT[i], GATE_NOW[i]); writable(GATE_AT[i], 0); }
    note("pairing allowed without the Eufy app", 0, 0);
}

/* HAPCameraAreSnapshotsEnabled counts a stream as active only on the old RTP stream service (0x110),
 * which 4K mode removes, so the ADK refused every snapshot. Its last checks are a chain of five; the
 * third (0x2a(fp), "a stream service is active") becomes a byte of ours: on while HomeKit Camera
 * Active and Streaming Enabled are. The snapshot settings, HomeKit Camera Active as the ADK keeps
 * it and Manually Disabled still apply. */
#define SNAPSHOT_GATE 0x48423cu
static void gate_snapshots(void)
{
    static const uint32_t was[5] = { 0x93c2002a, 0x38420001, 0x304200ff, 0x14400009, 0 };   /* lbu, xori, andi, bnez, nop */
    for (int i = 0; i < 5; i++) if (((const uint32_t *)SNAPSHOT_GATE)[i] != was[i]) { note("snapshot gate differs; left as it was", 0, 0); return; }
    uint32_t a = (uint32_t)(uintptr_t)&snapshots_allowed;
    const uint32_t now[3] = { 0x3c020000u | ((a + 0x8000u) >> 16), 0x90420000u | (a & 0xffffu), 0x38420001u };   /* lui v0; lbu v0; xori v0 */
    if (!writable(SNAPSHOT_GATE, 1)) { note("mprotect refused; snapshot gate left as it was", 0, 0); return; }
    for (int i = 0; i < 3; i++) poke(SNAPSHOT_GATE + 4 * i, now[i]);
    writable(SNAPSHOT_GATE, 0);
    note("snapshots follow HomeKit Camera Active and Streaming Enabled", 0, 0);
}

static int hook_session_cleanup(void)
{
    if (*(const uint32_t *)(INVALIDATE_CALL - 4) != 0x8fc40024 ||     /* lw a0, 0x24(fp): the HAP session */
        *(const uint32_t *)INVALIDATE_CALL != JAL(INVALIDATE_CLEANUP)) return 0;
    for (int i = 0; i < 4; i++) if (((const uint32_t *)INVALIDATE_STUB)[i] != STUB_WAS[i]) return 0;
    if (!writable(INVALIDATE_STUB, 1)) return 0;
    if (!writable(INVALIDATE_CALL, 1)) { writable(INVALIDATE_STUB, 0); return 0; }
    uint32_t to = (uint32_t)(uintptr_t)session_cleanup;
    const uint32_t jump[4] = { 0x3c190000u | to >> 16, 0x37390000u | (to & 0xffff), 0x03200008u, 0 };
    for (int i = 0; i < 4; i++) poke(INVALIDATE_STUB + 4 * i, jump[i]);
    poke(INVALIDATE_CALL, JAL(INVALIDATE_STUB));
    writable(INVALIDATE_STUB, 0); writable(INVALIDATE_CALL, 0);
    return 1;
}

static void hook_snapshot_wait(void)
{
    const uint32_t *stub = (const uint32_t *)STUB3;
    if (*(const uint32_t *)SNAP_CONSUME_CALL != JAL(SNAP_CONSUME)) { note("snapshot read call differs; left as it was", 0, 0); return; }
    for (int i = 0; i < 4; i++) if (stub[i] != STUB_WAS[i]) { note("third stub area differs; snapshot read left as it was", 0, 0); return; }
    uint32_t to = (uint32_t)(uintptr_t)snap_consume;
    const uint32_t jump[4] = { 0x3c190000u | to >> 16, 0x37390000u | (to & 0xffff), 0x03200008u, 0 };
    if (!writable(STUB3, 1) || !writable(SNAP_CONSUME_CALL, 1)) { note("mprotect refused; snapshot read left as it was", 0, 0); return; }
    for (int i = 0; i < 4; i++) poke(STUB3 + 4 * i, jump[i]);
    poke(SNAP_CONSUME_CALL, JAL(STUB3));
    if (!snap_no_wait && *(const uint32_t *)SNAP_SLEEP_CALL == SNAP_SLEEP_WAS && *(const uint32_t *)(SNAP_SLEEP_CALL - 4) == 0x24040001u) { poke(SNAP_SLEEP_CALL, 0); snap_no_sleep = 1; }
    writable(STUB3, 0); writable(SNAP_CONSUME_CALL, 0);
    note(snap_no_sleep ? "snapshots: a tile's request waits for the picture it asked for, and no longer a second first" : "snapshots: a tile's request waits for the picture it asked for", 0, 0);
}
static void hook_recording(void)
{
    const uint32_t *stub = (const uint32_t *)STUB2;
    if (*(const uint32_t *)GET_CHUNK_CALL != JAL(GET_CHUNK)) { note("chunk call differs; 4K recording left off", 0, 0); return; }
    for (int i = 0; i < 4; i++) if (stub[i] != STUB_WAS[i]) { note("second stub area differs; 4K recording left off", 0, 0); return; }
    uint32_t to = (uint32_t)(uintptr_t)get_chunk;
    const uint32_t jump[4] = { 0x3c190000u | to >> 16, 0x37390000u | (to & 0xffff), 0x03200008u, 0 };
    if (!writable(STUB2, 1) || !writable(GET_CHUNK_CALL, 1)) { note("mprotect refused; 4K recording left off", 0, 0); return; }
    for (int i = 0; i < 4; i++) poke(STUB2 + 4 * i, jump[i]);
    poke(GET_CHUNK_CALL, JAL(STUB2));
    writable(STUB2, 0); writable(GET_CHUNK_CALL, 0);
    note("4K recording: the ADK's recorder now sends hk3tx's fragments", 0, 0);
}
#endif

static const void *services[24];

/* Run by the dynamic loader before main. */
#ifndef HK3_HOST_TEST
__attribute__((constructor))
#endif
static void hk3_init(void)
{
    uint8_t pid[4]; long p = sys3(SYS_GETPID, 0, 0, 0);
    pid[0] = (uint8_t)(p >> 24); pid[1] = (uint8_t)(p >> 16); pid[2] = (uint8_t)(p >> 8); pid[3] = (uint8_t)p;
    char exe[32]; long n_exe = sys3(SYS_READLINK, (long)"/proc/self/exe", (long)exe, sizeof exe - 1);
    if (n_exe <= 0) return;
    exe[n_exe] = 0;
    if (!same(exe, "/system/bin/homekit")) return;      /* homekit's child programs inherit the preload */
    note("hk3 loaded, pid", pid, 4);
    const uint32_t *list = (const uint32_t *)SERVICES_LIST;
    if (*SERVICES_POINTER != SERVICES_LIST) { note("services pointer is not the stock list; nothing changed", 0, 0); return; }
    for (int i = 0; i < 14; i++) if (list[i] != STOCK_LIST[i]) { note("stock service list differs; nothing changed", 0, 0); return; }
    if (list[14] != 0 || !same((const char *)0x5ffc54, "Anker") || !same((const char *)0x5ffc5c, "1.1.9")) {
        note("not the expected homekit build; nothing changed", 0, 0); return;
    }
#ifndef HK3_HOST_TEST
    if (!hook_session_cleanup()) { note("session cleanup differs; stock services kept", 0, 0); return; }
#endif
    load_switches();
    int keep = exists("/tmp/hk3-keep-legacy"), n = 0;
    offer_eld = exists("/tmp/hk3-eld");
    if (offer_eld) note("offering AAC-ELD audio", 0, 0);
    for (int i = 0; i < 14; i++) if (keep || (list[i] != RTP_A && list[i] != RTP_B)) services[n++] = (const void *)(uintptr_t)list[i];
    services[n++] = &s_capabilities; services[n++] = &s_global; services[n++] = &s_rtp; services[n++] = &s_webrtc;
    services[n++] = &s_zones; services[n] = 0;
#ifndef HK3_HOST_TEST
    if (!exists("/tmp/hk3-plain-motion")) extend_motion_sensor();
    if (keep && exists("/tmp/hk3-legacy-unavailable")) legacy_unavailable();
    if (exists("/tmp/hk3-probe-hevc-recording")) probe_hevc_recording();
    if (exists("/tmp/hk3-rec4k")) hook_recording();
    open_pairing();
    gate_snapshots();
    snap_no_wait = exists("/tmp/hk3-snap-nowait"); hook_snapshot_wait();
#endif
    *SERVICES_POINTER = (uint32_t)(uintptr_t)services;
    note(keep ? "services replaced: stock 14 plus 5 new" : "services replaced: stock without the old RTP streams, plus 5 new", 0, 0);
}
