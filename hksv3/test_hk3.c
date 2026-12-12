/* Runs hk3.so's Setup Endpoints and RTP Streaming Control handlers on the Mac, with its system
 * calls mapped onto macOS, and checks the answers it gives Apple. With hk3tx listening on
 * 127.0.0.1:5039 it also delivers the session there. The WebRTC writes go to a stand-in for hk3tx
 * on that port, and then to nobody.
 *     cc -o /tmp/test_hk3 hksv3/test_hk3.c && HK3_ROOT=/some/dir /tmp/test_hk3 */
#define HK3_HOST_TEST
#include <arpa/inet.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static const char *path(long p)                  /* /tmp/... lives under $HK3_ROOT, and so does /proc/NUMBER */
{
    static __thread char buf[512]; const char *s = (const char *)p, *root = getenv("HK3_ROOT");
    if (root && !strncmp(s, "/tmp/", 5)) { snprintf(buf, sizeof buf, "%s/%s", root, s + 5); return buf; }
    if (root && !strncmp(s, "/proc/", 6) && s[6] >= '0' && s[6] <= '9') { snprintf(buf, sizeof buf, "%s/proc/%s", root, s + 6); return buf; }
    return s;
}
static long wall_offset;
static unsigned host_sockets;
static long sys3(long n, long a, long b, long c)
{
    switch (n) {
    case 4003: return read((int)a, (void *)b, (size_t)c);
    case 4004: return write((int)a, (const void *)b, (size_t)c);
    case 4005: { int fd = open(path(a), (b & 3) | (b & 0x100 ? O_CREAT : 0) | (b & 8 ? O_APPEND : 0) | (b & 0x200 ? O_TRUNC : 0), (int)c); return fd < 0 ? -errno : fd; }
    case 4006: return close((int)a);
    case 4039: return mkdir(path(a), (mode_t)b);
    case 4010: return unlink(path(a));
    case 4019: return lseek((int)a, (off_t)b, (int)c);
    case 4013: return time(0) + wall_offset;
    case 4020: return getpid();
    case 4078: ((long *)a)[0] = 5000; ((long *)a)[1] = 0; return 0;
    case 4085: { long nread = readlink(path(a), (char *)b, (size_t)c); return nread < 0 ? -errno : nread; }
    case 4143: return flock((int)a, (int)b);
    case 4118: return fsync((int)a);
    case 4038: { char from[512]; snprintf(from, sizeof from, "%s", path(a)); return rename(from, path(b)); }
    case 4183: host_sockets++; return socket(AF_INET, SOCK_DGRAM, 0);
    case 4188: return poll((struct pollfd *)a, (nfds_t)b, (int)c);
    case 4263: { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); ((long *)b)[0] = (long)t.tv_sec; ((long *)b)[1] = t.tv_nsec; return 0; }
    case 4169: {
        const uint8_t *l = (const uint8_t *)b; struct sockaddr_in m = { 0 };
        m.sin_len = sizeof m; m.sin_family = AF_INET; memcpy(&m.sin_port, l + 2, 2); memcpy(&m.sin_addr, l + 4, 4);
        return bind((int)a, (struct sockaddr *)&m, sizeof m);
    }
    case 4170: {                                 /* Linux sockaddr_in: family (LE 16), port, address */
        const uint8_t *l = (const uint8_t *)b; struct sockaddr_in m = { 0 };
        m.sin_len = sizeof m; m.sin_family = AF_INET; memcpy(&m.sin_port, l + 2, 2); memcpy(&m.sin_addr, l + 4, 4);
        return connect((int)a, (struct sockaddr *)&m, sizeof m);
    }
    }
    return -38;
}
static uint8_t fake_motion;
#define VENDOR_MOTION fake_motion
/* The vendor's GetMP4Chunk as the ADK runs it: the movie header first, then fragments of its own. */
static uint8_t fake_recorder[0x200], fake_ctx[0x100], fake_result;
static uint32_t fake_calls, fake_saw_left;
/* Eufy's recorder queue at recorder + 0x9c, as in the binary: a ring of 16-byte headers (time, length,
 * flags) and data; +4 size, +8 write, +0xc committed, +0x10 cursor. Flags: 0 audio, non-zero video,
 * 0x40 on the key frame that starts a fragment. recorder + 0xd8 is its state, + 0xd4 the newest start. */
#define FAKE_RING 262144
#define FAKE_START 0x45
#define FAKE_DATA 40
static uint8_t fake_ring[FAKE_RING];
#define RING_BASE(q) ((void)(q), (const uint8_t *)fake_ring)
static int fake_queue_mode, fake_asserted, fake_assert_line, fake_busy_init, fake_locks, fake_waits, fake_built, fake_overflows;
static uint32_t fake_last[3];                                    /* video, audio and runs of the last fragment built */
static uint32_t *fq(int off) { return (uint32_t *)(fake_recorder + 0x9c + off); }
static uint32_t fake_word(uint32_t at) { uint32_t v = 0; for (int i = 3; i >= 0; i--) v = v << 8 | fake_ring[(at + (uint32_t)i) % FAKE_RING]; return v; }
/* The vendor's push (0x5018b0) while recording: a full ring cuts back to the newest fragment start and
 * pauses; paused, everything is dropped until a fragment start, which goes in marked 0x80 */
static int fake_push1(uint32_t flags)
{
    uint8_t *state = &fake_recorder[0xd8];
    uint32_t w = *fq(8), done = *fq(0xc), used = w >= done ? w - done : FAKE_RING - done + w, need = 16 + FAKE_DATA;
    if (flags & 0x40) { *(uint32_t *)(fake_recorder + 0xd4) = w; if (*state == 3) { *state = 2; flags |= 0x80; } }
    if (*state != 2) return 0;
    if (used + need >= FAKE_RING) { *fq(8) = *(uint32_t *)(fake_recorder + 0xd4); *state = 3; fake_overflows++; return 0; }
    uint8_t h[16] = { 0, 0, 0, 0, 0, 0, 0, 0, FAKE_DATA, 0, 0, 0, (uint8_t)flags, 0, 0, 0 };
    for (uint32_t i = 0; i < need; i++) fake_ring[(w + i) % FAKE_RING] = i < 16 ? h[i] : 0xaa;
    *fq(8) = (w + need) % FAKE_RING;
    return 1;
}
static void fake_push(int flags, int count) { for (int i = 0; i < count; i++) fake_push1((uint32_t)flags); }
/* one second as the camera queues it: 20 video and 33 audio samples in four runs */
static void fake_second(int starts_fragment) { fake_push(starts_fragment ? FAKE_START : 1, 1); fake_push(1, 9); fake_push(0, 16); fake_push(1, 10); fake_push(0, 17); }
static void fake_fragment(void) { fake_second(1); fake_second(0); fake_second(0); fake_second(0); }   /* 4 s: 80 video, 132 audio, 16 runs */
static void fake_empty(int state) { *fq(4) = FAKE_RING; *fq(0xc) = *fq(0x10) = *fq(8); fake_recorder[0xd8] = (uint8_t)state; }
static uint8_t fake_assert(int line) { fake_asserted++; fake_assert_line = line; return 6; }   /* where the vendor's homekit aborts */
/* HAPPlatformCameraRecordingGetFragmentHeader's walk, from the shipped binary, with its assertions' line numbers */
static uint8_t fake_fragment_header(void)
{
    uint32_t v = 0, a = 0, runs = 0, before = 0, k = *fq(0xc);
    for (*fq(0x10) = k; ; k = (k + 16 + fake_word(k + 8)) % FAKE_RING) {
        if (k == *fq(8)) { fake_waits++; return 6; }             /* "Wait for more data" */
        uint32_t fl = fake_word(k + 12);
        if (!fl) {
            if (fake_recorder[0x1bd]) {
                if (before) { if (runs >= 40) return fake_assert(1581); runs++; }
                if (a >= 1000) return fake_assert(1590);
                a++;
                if (!runs) return fake_assert(1599);
            }
        } else {
            if ((fl & 0x40) && v) break;
            if (!before) { if (runs >= 40) return fake_assert(1527); runs++; }
            if (v >= 1000) return fake_assert(1548);
            v++;
        }
        before = fl;
    }
    *fq(0xc) = *fq(0x10) = k; fake_last[0] = v; fake_last[1] = a; fake_last[2] = runs; fake_built++;
    return 0;
}
/* The control: the line the vendor would assert at if it read the queue from here, or 0. Changes nothing. */
static int would_assert(uint32_t from)
{
    uint32_t done = *fq(0xc), cursor = *fq(0x10), last[3] = { fake_last[0], fake_last[1], fake_last[2] };
    int asserted = fake_asserted, waits = fake_waits, built = fake_built;
    *fq(0xc) = from; fake_asserted = 0; fake_fragment_header();
    int line = fake_asserted ? fake_assert_line : 0;
    *fq(0xc) = done; *fq(0x10) = cursor; fake_asserted = asserted; fake_waits = waits; fake_built = built;
    fake_last[0] = last[0]; fake_last[1] = last[1]; fake_last[2] = last[2];
    return line;
}
static uint8_t fake_get_chunk(void *r, uint8_t *b, uint32_t max, uint32_t *n, uint32_t *f, uint32_t *c, uint8_t *l)
{
    uint32_t *left = (uint32_t *)(fake_recorder + 0x1d0), *frag = (uint32_t *)(fake_recorder + 0x1e0);
    (void)r; (void)max; fake_calls++; fake_saw_left = *left;
    if (fake_result) return fake_result;
    if (fake_queue_mode) {                                      /* the movie header, then one fragment per call from the queue */
        *n = 0; *l = 0; *f = *frag; *c = 1;
        if (*frag == 0) { if (fake_busy_init) { fake_busy_init--; return 6; } b[0] = 0x55; *n = 40; *l = 1; *left = 0; *frag = 1; return 0; }
        uint8_t r = fake_fragment_header();
        if (r) return r;
        *n = 500; *l = 1; *left = 0; (*frag)++;
        return 0;
    }
    *f = *frag; *c = 1;
    if (*frag == 0) { b[0] = 0x55; *n = 40; *l = 1; *left = 0; *frag = 1; return 0; }
    *n = 1000; *l = 0; *left = 777; return 0;                      /* its own fragment, 777 bytes to go */
}
static uint8_t *fake_context(int i) { (void)i; return fake_ctx; }
#define VENDOR_GET_CHUNK fake_get_chunk
#define VENDOR_CONTEXT fake_context
#define WEBRTC_WAIT_MS 300
/* Eufy's sender and homekit's pthread_create, as the key-frame thread calls them */
static volatile int fake_sent; static volatile long fake_event = -1, fake_stream = -1;
static volatile int fake_snaps; static volatile long fake_snap[3];
static void fake_app_snapshot(void);
static volatile uint32_t fake_entry[8]; static volatile int fake_consumes;   /* homekit's stored snapshot: word 3 state, word 6 time */
#define SNAP_ENTRY(q) ((void)(q), (const volatile uint32_t *)fake_entry)
static uint32_t fake_fn_sum;                                     /* the stand-in app function's sum */
#define APP_FN_SUM fake_fn_sum
static volatile int fake_plays; static uint8_t fake_unit[1100]; static volatile long fake_unit_len;
static volatile int fake_talk_on, fake_talk_off, fake_plays_at_talk;
static int detached;
static long cleaned_session;
static unsigned sync_calls;
static char sync_json[64];
static int sync_result;
static long motion_vendor(uint32_t, long, long, long, long);
static long host_vendor_call(uint32_t fn, long a, long b, long c, long d)
{
    (void)b;
    if (fn == 0x675f90u) return pthread_create((pthread_t *)a, 0, (void *(*)(void *))c, 0);
    if (fn == 0x436098u) { cleaned_session = a; return 0; }
    if (fn == 0x6755c0u) { detached++; return pthread_detach((pthread_t)a); }
    if (fn == 0x675660u || fn == 0x675ad0u) { fake_locks++; return 0; }
    if (fn == 0x542870u) { sync_calls++; snprintf(sync_json, sizeof sync_json, "%s", (char *)a); return sync_result; }
    if (fn == 0x5287c0u) { fake_event = a; fake_stream = d; fake_sent++; return 0; }
    if (fn == 0x52d988u) { fake_consumes++; if (fake_entry[3] != 2) return 0; fake_entry[3] = 3; return 1; }   /* HK_Snapshot_Consume: once each */
    if (fn == 0x529d98u) { fake_snap[0] = a; fake_snap[1] = b; fake_snap[2] = c; fake_snaps++; fake_app_snapshot(); return 0; }   /* HK_IF_GetSnapshotImg */
    if (fn == 0x52aee0u) { fake_unit_len = b; memcpy(fake_unit, (void *)a, (size_t)b); fake_plays++; return 0; }   /* HK_IF_AudioPlay */
    if (fn == 0x529804u) { if (b) { fake_talk_on++; fake_plays_at_talk = fake_plays; } else fake_talk_off++; return 0; }   /* HK_IF_SetCameraTalkingState */
    return motion_vendor(fn, a, b, c, d);
}
#define VENDOR_CALL(fn, a, b, c, d) host_vendor_call(fn, (long)(a), (long)(b), (long)(c), (long)(d))
#define VENDOR_WORD(a) ((a) == 0x542870u ? 0x27bdffd8u : (a) == 0x5287c0u || (a) == 0x501ef0u || (a) == 0x529d98u || (a) == 0x529804u ? 0x27bdffc8u : (a) == 0x501574u ? 0x27bdffe0u : (a) == 0x52aee0u ? 0x27bdffd0u : 0u)
#include "hk3.c"

static uint8_t lamp, lamp_read_error, lamp_write_error;
static unsigned lamp_saves, lamp_events, motion_clears, motion_starts, motion_calls;
static unsigned detected_events, sensor_events;
static uint32_t queued_motion[3], test_channel;
static struct motion_delivery scheduled_motion;
static long motion_vendor(uint32_t fn, long a, long b, long c, long d)
{
    switch (fn) {
    case 0x47f0bc: return a == 5 && b == 9 ? 77 : 0;
    case 0x4ebad8:
        if (a != 77 || lamp_read_error) return UNKNOWN;
        *(uint8_t *)b = lamp; return OK;
    case 0x4ebc30:
        if (a != 77 || lamp_write_error) return UNKNOWN;
        lamp = b; lamp_saves++; return OK;
    case RAISE_EVENT:
        if (b == MOTION_DETECTED) detected_events++;
        if (b == (long)&m_contributing) sensor_events++;
        if (a == 5 && b == 4411 && c == 8 && d == 9) lamp_events++;
        return 0;
    case 0x53fad4: {
        const uint32_t *p = (void *)a;
        motion_calls++;
        if (p[0] || (p[1] != 1 && p[1] != 12)) return 19;
        uint32_t msg[3] = { p[1] == 1 ? 0x65u : 0x66u, p[0], 0 };
        enqueue_motion(msg, 0xa18); return 0;
    }
    case 0x53f87c: memcpy(queued_motion, (void *)a, sizeof queued_motion); return 0;
    case 0x53a200: {
        uint32_t *context = &test_channel;
        return schedule_motion((void *)0x537650, &context, sizeof context);
    }
    case 0x4e89e8:
        if (a != (long)deliver_motion || c != sizeof scheduled_motion) return UNKNOWN;
        memcpy(&scheduled_motion, (void *)b, sizeof scheduled_motion); return OK;
    case 0x404c70:
        fake_motion = a;
        if (a) motion_starts++; else motion_clears++;
        raise_motion(0, (void *)MOTION_DETECTED, (void *)MOTION_SERVICE, 0);
        return 0;
    case 0x537578: fake_motion = 0; motion_clears++; return 0;
    case 0x53749c: fake_motion = 1; motion_starts++; return 0;
    default: return -1;
    }
}

/* hk3tx's part in WebRTC: each 'W' datagram is answered with the kind, the length it got and 700
 * bytes, so the reply is longer than one TLV item */
static int tx_sock = -1; static uint8_t tx_last[2048]; static ssize_t tx_last_n;
static void *fake_hk3tx(void *arg)
{
    (void)arg; uint8_t m[20000], r[800]; struct sockaddr_in from; socklen_t fl = sizeof from; ssize_t n;
    if ((n = recvfrom(tx_sock, m, sizeof m, 0, (struct sockaddr *)&from, &fl)) > 0) {
        memcpy(tx_last, m, n < (ssize_t)sizeof tx_last ? (size_t)n : sizeof tx_last); tx_last_n = n;
        if (m[0] == '?' && n == 18) {
            uint8_t active = 1;
            sendto(tx_sock, &active, 1, 0, (struct sockaddr *)&from, fl); return 0;
        }
        r[0] = m[1]; r[1] = (uint8_t)(n >> 8); r[2] = (uint8_t)n;
        for (int i = 3; i < 700; i++) r[i] = (uint8_t)i;
        sendto(tx_sock, r, 700, 0, (struct sockaddr *)&from, fl);
    }
    return 0;
}

static int failures;
/* A stand-in for the camera app under $HK3_ROOT/proc/PID: exe names it, mem holds its function, its
 * streams' sizes and the group of its JPEG channel, which follows the instruction when a snapshot is made */
#define FAKE_TABLE 0x01000000u
static void fake_put(int fd, uint32_t at, uint32_t v) { if (pwrite(fd, &v, 4, at) != 4) perror("pwrite"); }
static void fake_app(const char *root, int pid, const uint8_t *fn, const char *exe, int uhd)
{
    char f[600]; snprintf(f, sizeof f, "%s/proc", root); mkdir(f, 0755);
    snprintf(f, sizeof f, "%s/proc/%d", root, pid); mkdir(f, 0755);
    snprintf(f, sizeof f, "%s/proc/%d/exe", root, pid); unlink(f); if (symlink(exe, f)) perror("symlink");
    snprintf(f, sizeof f, "%s/proc/%d/mem", root, pid);
    int fd = open(f, O_RDWR | O_CREAT | O_TRUNC, 0644); if (pwrite(fd, fn, 616, 0x691578) != 616) perror("pwrite");
    fake_put(fd, 0xb5b56c, FAKE_TABLE);
    fake_put(fd, 0xb5b570 + 0xa8, (uhd ? 3840u : 1920u) << 16 | 0x132); fake_put(fd, 0xb5b570 + 0xac, uhd ? 2160 : 1080);
    fake_put(fd, 0xb5b570 + 0x1580 + 0xa8, (uhd ? 1920u : 640u) << 16 | 0x2a); fake_put(fd, 0xb5b570 + 0x1580 + 0xac, uhd ? 1080 : 360);
    fake_put(fd, 0xb5b570 + 2 * 0x1580 + 4, FAKE_TABLE + 4);
    close(fd);
}
static uint32_t fake_app_at(const char *root, int pid, uint32_t at)
{
    char f[600]; uint32_t w = 0xffffffffu; snprintf(f, sizeof f, "%s/proc/%d/mem", root, pid);
    int fd = open(f, O_RDONLY); if (fd >= 0) { if (pread(fd, &w, 4, at) != 4) w = 0xffffffffu; close(fd); }
    return w;
}
static uint32_t fake_app_word(const char *root, int pid) { return fake_app_at(root, pid, 0x691614); }
static int fake_app_group(const char *root, int pid) { return (int)((fake_app_at(root, pid, 0xb5b570 + 2 * 0x1580 + 4) - 4 - FAKE_TABLE) / 16); }
static char fake_app_mem[600]; static volatile int fake_app_deaf;      /* the app that answers snapshot requests, when it listens */
static void fake_app_snapshot(void)
{
    uint32_t w;
    int fd = fake_app_mem[0] && !fake_app_deaf ? open(fake_app_mem, O_RDWR) : -1;
    if (fd < 0) return;
    if (pread(fd, &w, 4, 0x691614) == 4) fake_put(fd, 0xb5b570 + 2 * 0x1580 + 4, FAKE_TABLE + 4 + (w == 0 ? 16 : 0));
    close(fd);
}
static void fake_app_gone(const char *root, int pid)
{
    char f[600]; snprintf(f, sizeof f, "%s/proc/%d/exe", root, pid); unlink(f);
    snprintf(f, sizeof f, "%s/proc/%d/mem", root, pid); unlink(f);
    snprintf(f, sizeof f, "%s/proc/%d", root, pid); rmdir(f);
}
static uint32_t fake_late_ms, fake_late_time;
static void *fake_late_snapshot(void *arg) { (void)arg; usleep(fake_late_ms * 1000); fake_entry[6] = fake_late_time; fake_entry[3] = 2; return 0; }
static void expect(int ok, const char *what) { printf("%s %s\n", ok ? "ok  " : "FAIL", what); if (!ok) failures++; }
static uint32_t at(uint8_t *b, uint32_t k, uint8_t t, const void *v, uint32_t n) { return put(b, k, t, v, n); }

static void test_home_controls(const char *root, const char *program)
{
    struct request r = { .characteristic = 4411, .service = 8, .accessory = 9 };
    uint8_t v = 2;
    expect(g_indicator.h.iid == 4411 && g_indicator.read == read_indicator && g_indicator.write == write_indicator
           && !strcmp(g_indicator.h.debug, "camera-operating-mode-indicator"), "4411 delegates to the indicator");
    expect(read_indicator((void *)5, &r, &v, 0) == OK && v == 0, "indicator reads the vendor preference");
    expect(write_indicator((void *)5, &r, 1, 0) == OK && write_indicator((void *)5, &r, 1, 0) == OK
           && lamp_saves == 1 && lamp_events == 1, "indicator saves and raises 4411 only on change");
    lamp_write_error = 1;
    expect(write_indicator((void *)5, &r, 0, 0) == UNKNOWN && lamp == 1 && lamp_events == 1,
           "vendor write refusal reaches Home");
    lamp_read_error = 1;
    expect(read_indicator((void *)5, &r, &v, 0) == UNKNOWN && write_indicator((void *)5, &r, 0, 0) == UNKNOWN,
           "indicator read refusal reaches Home");
    lamp_read_error = lamp_write_error = 0;
    expect(read_indicator((void *)5, &r, &v, 0) == OK && v == 1 && !switch_writes && !host_sockets,
           "fresh indicator read gets vendor state without changing the privacy switches");

    char link[512], saved[512], privacy[512];
    snprintf(link, sizeof link, "%s/hk3/motion-enabled", root);
    snprintf(saved, sizeof saved, "%s/kept-motion", root);
    snprintf(privacy, sizeof privacy, "%s/hk3/switches", root);
    unlink(saved); unlink(link);
    expect(symlink(saved, link) == 0, "motion fixture has a separate persistent target");
    uint8_t legacy[4] = {0};
    FILE *f = fopen(privacy, "wb"); fwrite(legacy, 1, 4, f); fclose(f);
    r.characteristic = 4461;
    load_motion();
    expect(m_enabled.h.iid == 4461 && m_enabled.read == read_motion_enabled && m_enabled.write == write_motion_enabled
           && read_motion_enabled(0, &r, &v, 0) == OK && v && access(saved, F_OK), "4461 defaults on without creating a preference");
    uint32_t msg[5] = {0, 12};
    motion_topic(msg, sizeof msg); dispatch_motion(queued_motion);
    struct motion_delivery stale = scheduled_motion;
    deliver_motion(&stale, sizeof stale);
    expect(fake_motion && motion_starts == 1, "fresh motion reaches stock delivery");
    expect(write_motion_enabled(0, &r, 0, 0) == OK && !fake_motion && motion_clears == 1 && detected_events == 1 && sensor_events == 1,
           "disabling active Home motion completes a final clear");
    struct stat st, unchanged;
    expect(lstat(link, &st) == 0 && S_ISLNK(st.st_mode) && stat(saved, &st) == 0 && st.st_size == 1,
           "atomic motion save preserves the link and writes one byte");
    unsigned calls = motion_calls;
    expect(motion_topic(msg, sizeof msg) == 0, "disabled camera zero motion is consumed");
    msg[1] = 1;
    expect(motion_topic(msg, sizeof msg) == 0 && motion_calls == calls, "disabled camera zero PIR is consumed");
    msg[0] = 1;
    expect(motion_topic(msg, sizeof msg) == 19, "other camera goes to stock");
    msg[0] = 0; msg[1] = 7;
    expect(motion_topic(msg, sizeof msg) == 19, "unrelated topic kind goes to stock");
    clear_motion(0); set_motion(1); deliver_motion(&stale, sizeof stale);
    uint8_t bytes[32]; struct writer w = { bytes, sizeof bytes, 0, 0 };
    expect(!fake_motion && motion_clears == 1 && motion_starts == 1 && read_contributing(0, &r, &w, 0) == OK && !w.length,
           "late deliveries cannot trigger a clip or duplicate the clear and contributing sensors are empty");
    expect(write_motion_enabled(0, &r, 0, 0) == OK && stat(saved, &unchanged) == 0 && unchanged.st_ino == st.st_ino,
           "equal motion writes leave the saved file in place");
    expect(write_motion_enabled(0, &r, 1, 0) == OK, "re-enable waits for fresh input");
    scheduled_motion.generation = 99;
    dispatch_motion(queued_motion); deliver_motion(&stale, sizeof stale); set_motion(1);
    expect(scheduled_motion.generation == 99 && !fake_motion && motion_starts == 1, "both queues reject pre-disable motion after enable");
    msg[1] = 1; motion_topic(msg, sizeof msg); dispatch_motion(queued_motion);
    deliver_motion(&scheduled_motion, sizeof scheduled_motion);
    expect(fake_motion && motion_starts == 2, "fresh PIR reaches Home after enable");
    write_motion_enabled(0, &r, 0, 0);
    pid_t pid = fork();
    if (pid == 0) { execlp(program, program, "--read-motion-off", (char *)0); _exit(2); }
    int status;
    expect(pid > 0 && waitpid(pid, &status, 0) == pid && WIFEXITED(status) && !WEXITSTATUS(status),
           "new process loads the disabled Home preference");
    load_motion();
    expect(read_motion_enabled(0, &r, &v, 0) == OK && !v && motion_topic(msg, sizeof msg) == 0,
           "homekit restart loads disabled from the saved byte");
    f = fopen(privacy, "rb");
    expect(fread(legacy, 1, 4, f) == 4 && fgetc(f) == EOF && !memcmp(legacy, (uint8_t[4]){0}, 4),
           "four-byte all-off privacy preference survives both controls");
    fclose(f); unlink(privacy); unlink(link); unlink(saved);
    symlink("relative", link);
    expect(write_motion_enabled(0, &r, 1, 0) == UNKNOWN && (current_motion_generation() & 1), "unusable motion target returns an error");
    unlink(link);
    f = fopen(link, "wb"); fwrite((uint8_t[2]){1, 0}, 1, 2, f); fclose(f);
    load_motion();
    expect((current_motion_generation() & 1) && write_motion_enabled(0, &r, 0, 0) == OK
           && stat(link, &st) == 0 && st.st_size == 1, "corrupt preference starts closed and is repairable");
    unlink(link); load_motion(); fake_motion = 0;
}

static void test_motion_mailbox(void)
{
    char slot[128], request[150], reply[150], result[32] = {0};
    motion_mailbox();
    snprintf(slot, sizeof slot, "/tmp/hk3/motion-%d/slot", getpid());
    snprintf(request, sizeof request, "%s/request", slot);
    snprintf(reply, sizeof reply, "%s/reply", slot);
    expect(motion_base && mkdir(path((long)slot), 0700) == 0, "private motion mailbox is ready");
    replace_file(request, "0123456789abcdef 2\n", 19, 0);
    motion_request();
    expect(!sync_calls, "invalid motion request cannot publish");
    for (int i = 0; i < 2; i++) {
        char msg[] = "0123456789abcdef 0\n";
        msg[17] += i;
        sync_result = i ? 0 : -1;
        replace_file(request, msg, 19, 0);
        motion_request();
        expect(sync_calls == (unsigned)i + 1 &&
               !strcmp(sync_json, i ? "{\"event\":12,\"channel\":0,\"on_off\":1}" : "{\"event\":12,\"channel\":0,\"on_off\":0}"),
               "publish the requested camera-wide value on the sync topic");
        msg[17] = sync_result ? '1' : '0';
        expect(read_file(reply, result, sizeof result) == 19 && !memcmp(msg, result, 19),
               "matching ID with publisher success or failure");
        unlink(path((long)reply));
        motion_request();
        expect(sync_calls == (unsigned)i + 1, "lost reply never republishes");
    }
    rmdir(path((long)slot));
    motion_path[motion_base] = 0;
    rmdir(path((long)motion_path));
    motion_base = 0;
}

int main(int argc, char **argv)
{
    const char *root = getenv("HK3_ROOT");
    if (!root) { fprintf(stderr, "set HK3_ROOT\n"); return 2; }
    if (argc == 2 && !strcmp(argv[1], "--read-motion-off")) {
        uint8_t enabled;
        load_motion();
        return read_motion_enabled(0, 0, &enabled, 0) != OK || enabled;
    }
    mkdir(root, 0700);
    char ipfile[512]; snprintf(ipfile, sizeof ipfile, "%s/hk3", root); mkdir(ipfile, 0755);
    char controls[512], sub[520], *saved_root = strdup(root);
    if (!saved_root) return 2;
    snprintf(controls, sizeof controls, "%s/l1-XXXXXX", root);
    if (!mkdtemp(controls)) return 2;
    snprintf(sub, sizeof sub, "%s/hk3", controls);
    if (mkdir(sub, 0700) || setenv("HK3_ROOT", controls, 1)) return 2;
    test_motion_mailbox();
    test_home_controls(controls, argv[0]);
    /* Restore the caller's root before running the existing session tests. */
    rmdir(sub); rmdir(controls);
    if (setenv("HK3_ROOT", saved_root, 1)) return 2;
    free(saved_root);
    root = getenv("HK3_ROOT");
    if (argc == 2 && !strcmp(argv[1], "--home-controls")) return failures != 0;
    strcat(ipfile, "/ip"); FILE *f = fopen(ipfile, "w"); fputs("10.1.2.3\n", f); fclose(f);

    uint8_t id[16], key[16], salt[14], req[200], addr[40], srtp[40], out[300];
    for (int i = 0; i < 16; i++) { id[i] = (uint8_t)(0xa0 + i); key[i] = (uint8_t)i; }
    for (int i = 0; i < 14; i++) salt[i] = (uint8_t)(0x40 + i);
    uint8_t v4 = 0, vp[2] = { 0x50, 0xc3 }, ap[2] = { 0x52, 0xc3 }, suite = 0;      /* 50000, 50002 */
    uint32_t a = at(addr, 0, 1, &v4, 1); a = at(addr, a, 2, "127.0.0.1", 9); a = at(addr, a, 3, vp, 2); a = at(addr, a, 4, ap, 2);
    uint32_t s = at(srtp, 0, 2, key, 16); s = at(srtp, s, 3, salt, 14); s = at(srtp, s, 1, &suite, 1);
    uint32_t n = at(req, 0, 1, id, 16); n = at(req, n, 3, addr, a); n = at(req, n, 4, srtp, s); n = at(req, n, 5, srtp, s);

    struct reader rd = { req, n, n, 0 };
    struct request r = { .session = 1 }, other = { .session = 2 };
    expect(write_setup_endpoints(0, &r, &rd, 0) == OK, "Setup Endpoints write accepted");
    struct sockaddr_in ta = { 0 }; ta.sin_len = sizeof ta; ta.sin_family = AF_INET; ta.sin_port = htons(5039); ta.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    tx_sock = socket(AF_INET, SOCK_DGRAM, 0);
    if (tx_sock < 0 || bind(tx_sock, (struct sockaddr *)&ta, sizeof ta)) return 1;
    pthread_t responder; pthread_create(&responder, 0, fake_hk3tx, 0);
    struct writer w = { out, sizeof out, 0, 0 };
    expect(read_setup_endpoints(0, &other, &w, 0) == OK && !w.length, "another HAP session cannot read the SRTP keys");
    expect(read_setup_endpoints(0, &r, &w, 0) == OK && w.length > 0, "Setup Endpoints read returns the answer");
    uint32_t l; const uint8_t *v;
    expect((v = find(out, w.length, 1, &l)) && l == 16 && !memcmp(v, id, 16), "answer: same session ID");
    expect((v = find(out, w.length, 2, &l)) && l == 1 && *v == 0, "answer: status 0");
    const uint8_t *ad = find(out, w.length, 3, &l); uint32_t al = l;
    expect(ad && (v = find(ad, al, 2, &l)) && l == 8 && !memcmp(v, "10.1.2.3", 8), "answer: the camera's address from /tmp/hk3/ip");
    expect(ad && (v = find(ad, al, 3, &l)) && l == 2 && v[0] == (5040 & 0xff) && v[1] == 5040 >> 8, "answer: video port 5040, little-endian");
    expect(ad && (v = find(ad, al, 4, &l)) && l == 2 && v[0] == (5042 & 0xff) && v[1] == 5042 >> 8, "answer: audio port 5042");
    expect((v = find(out, w.length, 4, &l)) && l == s && !memcmp(v, srtp, s), "answer: video SRTP parameters echoed");
    expect((v = find(out, w.length, 5, &l)) && l == s, "answer: audio SRTP parameters echoed");
    expect((v = find(out, w.length, 6, &l)) && l == 4, "answer: video SSRC, 4 bytes");
    expect((v = find(out, w.length, 7, &l)) && l == 4, "answer: audio SSRC, 4 bytes");

    pthread_join(responder, 0); close(tx_sock); w.length = 0;
    expect(read_setup_endpoints(0, &r, &w, 0) == OK && !w.length && !setup_answer_len,
           "a dead sender expires even the owning controller's setup keys");
    uint8_t ctl[40], start = 2, tier = 1;
    uint32_t c = at(ctl, 0, 1, id, 16); c = at(ctl, c, 2, &start, 1); c = at(ctl, c, 3, &tier, 1);
    struct reader cr = { ctl, c, c, 0 };
    expect(write_rtp_control(0, &r, &cr, 0) == OK, "Streaming Control start accepted");
    struct writer cw = { out, sizeof out, 0, 0 };
    expect(read_rtp_control(0, &r, &cw, 0) == OK && cw.length == 21, "Streaming Control answer is 21 bytes");
    expect((v = find(out, cw.length, 1, &l)) && l == 16 && !memcmp(v, id, 16) && (v = find(out, cw.length, 2, &l)) && *v == 0,
           "Streaming Control answer: session ID and status 0");
    uint8_t bad[4] = { 1, 2, 0, 0 };
    struct reader br = { bad, 4, 4, 0 };
    expect(write_setup_endpoints(0, &r, &br, 0) == INVALID, "a malformed Setup Endpoints is refused");
    copy(contributing + 4, SENSOR_UUID, 16);
    struct writer mw = { out, sizeof out, 0, 0 };
    fake_motion = 0;
    expect(read_contributing(0, &r, &mw, 0) == OK && mw.length == 0, "Contributing Sensors is empty without motion");
    fake_motion = 1; mw.length = 0;
    expect(read_contributing(0, &r, &mw, 0) == OK && mw.length == 20 && out[0] == 1 && out[1] == 18 && out[2] == 1 && out[3] == 16
           && !memcmp(out + 4, SENSOR_UUID, 16), "Contributing Sensors names the sensor UUID during motion (01 12 01 10 uuid)");
    struct writer uw = { out, sizeof out, 0, 0 };
    expect(read_unavailable(0, &r, &uw, 0) == OK && uw.length == 3 && out[0] == 1 && out[1] == 1 && out[2] == 2, "old Streaming Status reads unavailable (01 01 02)");

    uint8_t za = 9, zone[24] = { 1, 22, 1, 1, 0, 2, 17, 1, 4, 0, 0, 0, 0, 2, 4, 0, 0x80, 0, 0, 3, 4, 0, 0x80, 0 };
    struct writer zw = { out, sizeof out, 0, 0 };
    expect(read_zones_active(0, &r, &za, 0) == OK && za == 0 && read_zones(0, &r, &zw, 0) == OK && zw.length == 0,
           "motion zones: inactive and empty at first");
    struct reader zr = { zone, sizeof zone, sizeof zone, 0 };
    expect(write_zones_active(0, &r, 1, 0) == OK && read_zones_active(0, &r, &za, 0) == OK && za == 1, "motion zones: Active is kept");
    expect(write_zones(0, &r, &zr, 0) == OK && read_zones(0, &r, &zw, 0) == OK && zw.length == sizeof zone && !memcmp(out, zone, sizeof zone),
           "motion zones: Camera Zones reads back as written");
    /* WebRTC: forwarded whole to hk3tx, its reply read back; Error statuses when nobody answers */
    tx_sock = socket(AF_INET, SOCK_DGRAM, 0);
    if (tx_sock >= 0 && !bind(tx_sock, (struct sockaddr *)&ta, sizeof ta)) {
        static uint8_t big[3000], wout[4096]; uint32_t bn = 0;
        bn = at(big, bn, 1, id, 16); for (int i = 0; i < 10; i++) { static uint8_t chunk[255]; memset(chunk, 'v', 255); bn = at(big, bn, 2, chunk, 255); }
        struct reader wr = { big, bn, bn, 0 };
        pthread_t th; pthread_create(&th, 0, fake_hk3tx, 0);
        expect(write_provide_answer(0, &r, &wr, 0) == OK, "WebRTC: Provide Answer accepted");
        pthread_join(th, 0);
        expect(tx_last_n == (ssize_t)bn + 2 && tx_last[0] == 'W' && tx_last[1] == 2 && !memcmp(tx_last + 2, big, 2000 - 2),
               "WebRTC: hk3tx gets 'W', kind 2 and the whole 2.6 kB TLV");
        struct writer ww = { wout, sizeof wout, 0, 0 };
        expect(read_provide_answer(0, &r, &ww, 0) == OK && ww.length == 700 && wout[0] == 2 && (wout[1] << 8 | wout[2]) == (int)bn + 2 && wout[699] == (uint8_t)699,
               "WebRTC: the hub reads hk3tx's 700-byte reply back");
        ww.length = 0;
        expect(read_provide_answer(0, &other, &ww, 0) == OK && !ww.length, "another HAP session cannot read the WebRTC reply");
        pthread_create(&th, 0, fake_hk3tx, 0);
        write_provide_answer(0, &other, &wr, 0); pthread_join(th, 0);
        session_cleanup(other.session);
        expect(read_provide_answer(0, &other, &ww, 0) == OK && !ww.length && cleaned_session == other.session, "invalidated HAP slot cannot read its previous reply");
        struct writer small = { wout, 100, 0, 0 };
        expect(read_provide_answer(0, &r, &small, 0) == SPACE, "WebRTC: a reply bigger than the ADK's buffer is refused, not cut");
        pthread_create(&th, 0, fake_hk3tx, 0);
        uint8_t sol[5] = { 1, 3, 1, 1, 1 }; struct reader sr = { sol, 5, 5, 0 };
        expect(write_solicit_offer(0, &r, &sr, 0) == OK && (pthread_join(th, 0), tx_last[1] == 1), "WebRTC: Solicit Offer goes as kind 1");
        close(tx_sock);
        expect(write_solicit_offer(0, &r, &sr, 0) == OK && (ww.length = 0, read_solicit_offer(0, &r, &ww, 0) == OK) &&
               ww.length == 3 && wout[0] == 4 && wout[1] == 1 && wout[2] == 2, "WebRTC: no hk3tx: Solicit Offer reads Status Error (04 01 02)");
        uint8_t end[21]; uint32_t en = at(end, 0, 1, id, 16); en = at(end, en, 2, (uint8_t[]){ 1 }, 1);
        struct reader er = { end, en, en, 0 };
        expect(write_reoffer(0, &r, &er, 0) == OK && (ww.length = 0, read_reoffer(0, &r, &ww, 0) == OK) && ww.length == 21 &&
               !memcmp(wout + 2, id, 16) && wout[18] == 3 && wout[20] == 3, "WebRTC: no hk3tx: Reoffer reads the session and Status Error under type 3");
        expect(write_webrtc_control(0, &r, &er, 0) == OK && (ww.length = 0, read_webrtc_control(0, &r, &ww, 0) == OK) && ww.length == 21 &&
               wout[18] == 2 && wout[20] == 3, "WebRTC: no hk3tx: Streaming Control reads Status Error under type 2");
    } else printf("(port 5039 busy: WebRTC not checked)\n");
    /* the first Solicit Offer above started the key-frame thread */
    int ks = socket(AF_INET, SOCK_DGRAM, 0); struct sockaddr_in ka = { 0 };
    ka.sin_len = sizeof ka; ka.sin_family = AF_INET; ka.sin_port = htons(5045); ka.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    for (int i = 0; i < 50 && !fake_sent; i++) { sendto(ks, "K", 1, 0, (struct sockaddr *)&ka, sizeof ka); usleep(20000); }
    expect(fake_sent >= 1 && fake_event == 0x11 && fake_stream == 0, "key frames: 'K' on 5045 becomes Eufy's request key frame (event 17), stream 0");
    int before = fake_sent;
    sendto(ks, "K\1", 2, 0, (struct sockaddr *)&ka, sizeof ka); sendto(ks, "x", 1, 0, (struct sockaddr *)&ka, sizeof ka);
    for (int i = 0; i < 50 && fake_sent == before; i++) usleep(20000);
    usleep(100000);
    expect(fake_sent == before + 1 && fake_stream == 1, "key frames: 'K' 1 asks for stream 1; anything else is ignored");
    usleep(300000); before = fake_sent;
    for (int i = 0; i < 3; i++) sendto(ks, "K", 1, 0, (struct sockaddr *)&ka, sizeof ka);
    usleep(150000);
    expect(fake_sent == before + 1 && key_coalesced >= 2, "key frames: three requests for one stream within 250 ms make one");
    usleep(150000); sendto(ks, "K", 1, 0, (struct sockaddr *)&ka, sizeof ka);
    for (int i = 0; i < 50 && fake_sent == before + 1; i++) usleep(20000);
    expect(fake_sent == before + 2, "key frames: a request 300 ms later goes through");
    start_key_thread();
    expect(key_state == 1 && detached == 1, "key frames: asking again while the thread runs starts no second one");
    /* the keep-warm: a quiet spell (shortened here) brings one request for stream 1 */
    before = fake_sent; key_warm_ms = 300; sendto(ks, "x", 1, 0, (struct sockaddr *)&ka, sizeof ka);
    for (int i = 0; i < 100 && fake_sent == before; i++) usleep(20000);
    expect(fake_sent == before + 1 && fake_event == 0x11 && fake_stream == 1 && key_warmed == 1, "key frames: a quiet spell brings one request for stream 1, the 1080p stream, to keep the path warm");
    usleep(200000); sendto(ks, "K", 1, 0, (struct sockaddr *)&ka, sizeof ka); usleep(200000);
    expect(fake_sent == before + 2 && fake_stream == 0 && key_warmed == 1, "key frames: a real request puts the next keep-warm off");
    for (int i = 0; i < 100 && key_warmed == 1; i++) usleep(20000);
    hk_camera_active = 0; before = fake_sent; usleep(800000);
    int off_quiet = fake_sent == before;
    int rec_was = rc.on; rc.on = 1; hk_camera_active = 1; before = fake_sent; usleep(800000);
    expect(off_quiet && fake_sent == before, "key frames: no keep-warm while the camera is switched off or a 4K clip is being recorded");
    rc.on = rec_was; key_warm_ms = 600000; sendto(ks, "x", 1, 0, (struct sockaddr *)&ka, sizeof ka); usleep(450000);
    /* the snapshot's encoder group, in a stand-in for the camera app's memory */
    #define UNTIL(cond) do { for (int i = 0; i < 150 && !(cond); i++) usleep(20000); } while (0)
    uint8_t fnb[616]; const uint32_t stock_word = 0x1220004au; char stock_flag[512];
    for (int i = 0; i < 616; i++) fnb[i] = (uint8_t)(i * 7 + 3);
    memcpy(fnb + 0x9c, &stock_word, 4);
    fake_fn_sum = 0x811c9dc5u; for (int i = 0; i < 616; i++) fake_fn_sum = (fake_fn_sum ^ fnb[i]) * 0x01000193u;
    snprintf(stock_flag, sizeof stock_flag, "%s/hk3-snap-stock", root); unlink(stock_flag);
    fake_app(root, 574, fnb, "/system/bin/baize_eufy", 1); snprintf(fake_app_mem, sizeof fake_app_mem, "%s/proc/574/mem", root);
    int snaps = fake_snaps; snap_tick_ms = 150; sendto(ks, "x", 1, 0, (struct sockaddr *)&ka, sizeof ka);
    UNTIL(fake_app_word(root, 574) == 0);
    usleep(600000);
    expect(fake_app_word(root, 574) == 0 && fake_snaps == snaps + 2 && fake_snap[0] == 0 && fake_snap[1] == 640 && fake_snap[2] == 360 && fake_app_group(root, 574) == 1,
           "snapshots: the app's instruction becomes a nop, a 640x360 snapshot is asked for twice, and its JPEG channel lands in group 1");
    fclose(fopen(stock_flag, "w")); UNTIL(fake_app_word(root, 574) == stock_word); usleep(600000);
    expect(fake_app_word(root, 574) == stock_word && fake_snaps == snaps + 4 && fake_app_group(root, 574) == 0, "snapshots: /tmp/hk3-snap-stock puts the stock instruction and group back, with two more requests");
    unlink(stock_flag); UNTIL(fake_app_word(root, 574) == 0); usleep(600000);
    fake_app(root, 901, fnb, "/system/bin/baize_eufy", 1); snprintf(fake_app_mem, sizeof fake_app_mem, "%s/proc/901/mem", root); fake_app_gone(root, 574);
    UNTIL(fake_app_word(root, 901) == 0); usleep(600000);
    expect(fake_app_word(root, 901) == 0 && fake_snaps == snaps + 8 && fake_app_group(root, 901) == 1, "snapshots: an app that started again under another number is found and changed too");
    fake_app_deaf = 1; fclose(fopen(stock_flag, "w")); UNTIL(fake_app_word(root, 901) == stock_word); usleep(1600000);
    int missed = snap_reasked >= 1 && fake_app_group(root, 901) == 1;
    fake_app_deaf = 0; UNTIL(fake_app_group(root, 901) == 0);
    expect(missed && fake_app_group(root, 901) == 0, "snapshots: requests the app missed are made again until its channel is where the instruction puts it");
    unlink(stock_flag); UNTIL(fake_app_word(root, 901) == 0 && fake_app_group(root, 901) == 1); usleep(600000);
    fake_app(root, 77, fnb, "/system/bin/other", 1); fnb[10] ^= 1; fake_app(root, 902, fnb, "/system/bin/baize_eufy", 1); fnb[10] ^= 1; fake_app_gone(root, 901);
    snaps = fake_snaps; usleep(900000);
    int alone = fake_app_word(root, 902) == stock_word && fake_app_word(root, 77) == stock_word && app_told == 1 && fake_snaps == snaps;
    fake_app(root, 903, fnb, "/system/bin/baize_eufy", 0); fake_app_gone(root, 902); usleep(900000);
    expect(alone && fake_app_word(root, 903) == stock_word && fake_snaps == snaps, "snapshots: another build of the app, another program, and an app whose streams are not 4K over 1080p are left alone");
    snap_tick_ms = 3600000; sendto(ks, "x", 1, 0, (struct sockaddr *)&ka, sizeof ka); usleep(300000);
    fake_app_gone(root, 903); fake_app_gone(root, 77); fake_app_mem[0] = 0;
    snaps = fake_snaps; sendto(ks, "S", 1, 0, (struct sockaddr *)&ka, sizeof ka); UNTIL(fake_snaps != snaps);
    expect(fake_snaps == snaps + 1, "snapshots: 'S' on 5045 asks the app for one (for trials)");
    /* a tile's request waits for the picture it asked for */
    static uint8_t snapq[0x40]; const uint32_t t_req = 5000000; pthread_t late;
    memcpy(snapq + 0x28, &t_req, 4);
    fake_entry[3] = 2; fake_entry[6] = t_req - 400;
    long t0 = now_ms(), got = snap_consume(0, snapq, 0, 0), took = now_ms() - t0;
    expect(got == 1 && took < 40, "snapshots: a picture that came during homekit's own second of waiting is handed over at once");
    fake_late_ms = 600; fake_late_time = t_req + 600; pthread_create(&late, 0, fake_late_snapshot, 0);
    t0 = now_ms(); got = snap_consume(0, snapq, 0, 0); took = now_ms() - t0; pthread_join(late, 0);
    expect(got == 1 && took >= 550 && took < 1000, "snapshots: a slow first picture is waited for (0.6 s here) where homekit would have answered with nothing");
    fake_entry[3] = 2; fake_entry[6] = t_req - 60000;
    fake_late_ms = 300; fake_late_time = t_req + 300; pthread_create(&late, 0, fake_late_snapshot, 0);
    t0 = now_ms(); got = snap_consume(0, snapq, 0, 0); took = now_ms() - t0; pthread_join(late, 0);
    expect(got == 1 && took >= 250 && took < 700 && fake_entry[6] == t_req + 300, "snapshots: an unread picture from a minute ago is not used while the new one is on its way");
    fake_entry[3] = 2; fake_entry[6] = t_req - 60000;
    t0 = now_ms(); got = snap_consume(0, snapq, 0, 0); took = now_ms() - t0;
    expect(got == 1 && took >= 2900 && took < 3700, "snapshots: after 3 s without a new picture homekit's own rule decides (here it hands over the older one)");
    snap_no_sleep = 1;                                           /* as on the camera, with homekit's own second taken out */
    fake_entry[3] = 2; fake_entry[6] = t_req - 1000;
    fake_late_ms = 150; fake_late_time = t_req + 150; pthread_create(&late, 0, fake_late_snapshot, 0);
    t0 = now_ms(); got = snap_consume(0, snapq, 0, 0); took = now_ms() - t0; pthread_join(late, 0);
    expect(got == 1 && took >= 120 && took < 450 && fake_entry[6] == t_req + 150, "snapshots: without homekit's second of sleep the answer comes as soon as the picture does (0.15 s here), and a second-old one is not taken for it");
    snap_no_sleep = 0;
    /* Talk: access units for the speaker, only with the flag file and the camera on */
    char flag[512]; snprintf(flag, sizeof flag, "%s/hk3-talk-play", root); unlink(flag);
    talk_idle_ms = 400;
    uint8_t unit[40] = { 'P' }; for (int i = 1; i < 40; i++) unit[i] = (uint8_t)(i * 7);
    sendto(ks, unit, sizeof unit, 0, (struct sockaddr *)&ka, sizeof ka); usleep(150000);
    expect(fake_plays == 0 && talk_refused == 1, "talk: without /tmp/hk3-talk-play nothing goes to the speaker");
    FILE *ff = fopen(flag, "w"); fclose(ff); usleep(1100000);
    sendto(ks, unit, sizeof unit, 0, (struct sockaddr *)&ka, sizeof ka);
    for (int i = 0; i < 50 && !fake_plays; i++) usleep(20000);
    expect(fake_plays == 1 && fake_unit_len == 39 && !memcmp(fake_unit, unit + 1, 39), "talk: with the flag, an access unit goes to HK_IF_AudioPlay whole");
    expect(fake_talk_on == 1 && fake_plays_at_talk == 0 && fake_talk_off == 0, "talk: the app is told talking has started before the first unit");
    usleep(700000);
    expect(fake_talk_on == 1 && fake_talk_off == 1, "talk: with no unit for a while (0.4 s here, 10 s on the camera) the app is told talking has stopped");
    hk_camera_active = 0;
    sendto(ks, unit, sizeof unit, 0, (struct sockaddr *)&ka, sizeof ka); usleep(150000);
    expect(fake_plays == 1, "talk: nothing is played while the camera is switched off");
    hk_camera_active = 1; unlink(flag); usleep(1100000);
    sendto(ks, unit, sizeof unit, 0, (struct sockaddr *)&ka, sizeof ka); usleep(150000);
    expect(fake_plays == 1, "talk: and it stops within a second of the flag being removed");
    expect(fake_talk_on == 1 && fake_talk_off == 1, "talk: a refused unit starts nothing in the app");
    /* hk3tx's word of an open view: the app is told before any voice */
    uint8_t view[2] = { 'T', 1 };
    sendto(ks, view, 2, 0, (struct sockaddr *)&ka, sizeof ka); usleep(150000);
    expect(fake_talk_on == 1, "talk: without the flag an open view starts nothing in the app");
    ff = fopen(flag, "w"); fclose(ff); usleep(1100000);
    sendto(ks, view, 2, 0, (struct sockaddr *)&ka, sizeof ka); usleep(150000);
    expect(fake_talk_on == 2 && fake_talk_off == 1 && fake_plays == 1, "talk: a view opening tells the app talking has started, before any voice");
    for (int i = 0; i < 5; i++) { usleep(200000); sendto(ks, view, 2, 0, (struct sockaddr *)&ka, sizeof ka); }   /* a second: over twice the quiet spell */
    sendto(ks, unit, sizeof unit, 0, (struct sockaddr *)&ka, sizeof ka); usleep(150000);
    expect(fake_talk_on == 2 && fake_talk_off == 1 && fake_plays == 2, "talk: it stays started while the view is open, and a voice in it starts nothing new");
    view[1] = 0; sendto(ks, view, 2, 0, (struct sockaddr *)&ka, sizeof ka); usleep(150000);
    expect(fake_talk_off == 2, "talk: the last view closing tells the app at once that talking has stopped");
    view[1] = 1; sendto(ks, view, 2, 0, (struct sockaddr *)&ka, sizeof ka); usleep(700000);
    expect(fake_talk_on == 3 && fake_talk_off == 3, "talk: with no more word of an open view (hk3tx gone) it stops after the quiet spell");
    unlink(flag);
    close(ks);
    expect(C_SOLICIT.b[12] == 0x53 && C_ANSWER.b[12] == 0x54 && C_W_CONTROL.b[12] == 0x56 && C_SESSIONS.b[12] == 0x57 &&
           C_REOFFER.b[12] == 0x58 && C_W_VIDEO.b[12] == 0x59 && C_W_AUDIO.b[12] == 0x5a && C_UPDATE.b[12] == 0x5c,
           "WebRTC characteristics carry the types in Apple's guide (8053 to 805C)");
    /* 4K recording: hk3tx's files through the vendor's GetMP4Chunk outputs */
    int lis = socket(AF_INET, SOCK_DGRAM, 0); struct sockaddr_in la = { 0 };
    la.sin_len = sizeof la; la.sin_family = AF_INET; la.sin_port = htons(5039); la.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    int listening = lis >= 0 && !bind(lis, (struct sockaddr *)&la, sizeof la);
    char messages[64] = ""; uint8_t msg[16];
    #define DRAIN() do { ssize_t k; usleep(1000); while (listening && (k = recv(lis, msg, sizeof msg, MSG_DONTWAIT)) > 0) strncat(messages, (char *)msg, 1); } while (0)
    char dir[512], file[600]; snprintf(dir, sizeof dir, "%s/hk3rec", root); mkdir(dir, 0755);
    int producer = open(dir, O_RDONLY);
    expect(producer >= 0 && !flock(producer, LOCK_EX | LOCK_NB), "stand-in owns the recording directory");
    rc.generation = 100; uint32_t g = 101;
    #define MAKE(name, size) do { snprintf(file, sizeof file, "%s/%08x-%s", dir, g, name); FILE *mf = fopen(file, "wb"); \
        for (long q = 0; q < (size); q++) fputc((int)(q * 7 % 251), mf); fclose(mf); } while (0)
    #define GONE(name) (snprintf(file, sizeof file, "%s/%08x-%s", dir, g, name), access(file, F_OK) != 0)
    static uint8_t chunkbuf[0x40000]; uint32_t cn, cf, cc; uint8_t cl;
    uint32_t *rleft = (uint32_t *)(fake_recorder + 0x1d0);
    MAKE("init.mp4", 100); MAKE("1.m4s", 600000);
    uint8_t e = get_chunk(fake_recorder, chunkbuf, sizeof chunkbuf, &cn, &cf, &cc, &cl); DRAIN();
    expect(e == OK && cn == 100 && cf == 0 && cc == 1 && cl == 1 && *rleft == 0 && chunkbuf[1] == 7 && GONE("init.mp4"),
           "4K: our init segment goes first, as fragment 0, one chunk, then is deleted");
    expect(!strcmp(messages, "R"), "4K: a start command selects the new generation");
    e = get_chunk(fake_recorder, chunkbuf, sizeof chunkbuf, &cn, &cf, &cc, &cl);
    expect(e == OK && cn == 0x40000 && cf == 1 && cc == 1 && cl == 0 && *rleft == 600000 - 0x40000,
           "4K: a 600 kB fragment, chunk 1: 256 KiB, bytes left for the total size");
    e = get_chunk(fake_recorder, chunkbuf, sizeof chunkbuf, &cn, &cf, &cc, &cl);
    expect(fake_saw_left == 777, "4K: the vendor's own bytes-left is back in place when it runs");
    expect(e == OK && cn == 0x40000 && cf == 1 && cc == 2 && cl == 0 && chunkbuf[0] == (uint8_t)(0x40000 * 7 % 251), "4K: chunk 2 continues the file");
    e = get_chunk(fake_recorder, chunkbuf, sizeof chunkbuf, &cn, &cf, &cc, &cl);
    expect(e == OK && cn == 600000 - 2 * 0x40000 && cf == 1 && cc == 3 && cl == 1 && *rleft == 0 && GONE("1.m4s"),
           "4K: chunk 3 is the last, nothing left, file deleted");
    e = get_chunk(fake_recorder, chunkbuf, sizeof chunkbuf, &cn, &cf, &cc, &cl);
    expect(e == BUSY && cn == 0, "4K: busy until hk3tx has written the next fragment");
    wall_offset = 86400;
    expect(get_chunk(fake_recorder, chunkbuf, sizeof chunkbuf, &cn, &cf, &cc, &cl) == BUSY,
           "wall clock stepping forward leaves the recording deadline alone");
    wall_offset = -86400;
    rc.progress -= 3;
    expect(get_chunk(fake_recorder, chunkbuf, sizeof chunkbuf, &cn, &cf, &cc, &cl) == BUSY,
           "live producer keeps its time to finish the fragment");
    MAKE("2.m4s", 300000); MAKE("3.m4s", 1000); fake_ctx[EOS] = 1; DRAIN(); messages[0] = 0;
    e = get_chunk(fake_recorder, chunkbuf, sizeof chunkbuf, &cn, &cf, &cc, &cl); DRAIN();
    expect(e == OK && cf == 2 && cc == 1 && cl == 0 && fake_ctx[EOS] == 0 && !messages[0], "4K: end of stream held back mid-fragment, the recording still on");
    e = get_chunk(fake_recorder, chunkbuf, sizeof chunkbuf, &cn, &cf, &cc, &cl); DRAIN();
    expect(e == OK && cf == 2 && cc == 2 && cl == 1 && fake_ctx[EOS] == 1, "4K: end of stream goes out with the fragment's last chunk");
    expect(!strcmp(messages, "E") && !rc.on, "4K: with end of stream sent, hk3tx is told at once that the clip is over");
    messages[0] = 0; fake_saw_left = 0;
    e = get_chunk(fake_recorder, chunkbuf, sizeof chunkbuf, &cn, &cf, &cc, &cl); DRAIN();
    expect(e == STATE && !cn && !messages[0] && !GONE("3.m4s"), "4K: after end of stream a further call on that stream reads nothing and starts nothing");
    expect(fake_saw_left == 777, "4K: ...and the vendor runs with its own bytes-left, as before the stream ended");
    *rleft = rc.left_mine; fake_saw_left = 12345;
    e = get_chunk(fake_recorder, chunkbuf, sizeof chunkbuf, &cn, &cf, &cc, &cl); DRAIN();
    expect(e == STATE && fake_saw_left == rc.left_mine && fake_saw_left != 777, "4K: ...once only: a later call leaves the vendor's bytes-left alone");
    fake_ctx[EOS] = 0; *(uint32_t *)(fake_recorder + 0x1e0) = 0; g++; MAKE("init.mp4", 80);
    e = get_chunk(fake_recorder, chunkbuf, sizeof chunkbuf, &cn, &cf, &cc, &cl); DRAIN();
    expect(e == OK && cn == 80 && cf == 0 && cl == 1 && !strcmp(messages, "R") && rc.generation == g, "4K: the next stream starts the next generation");
    rc.progress -= 3;
    close(producer);
    expect(get_chunk(fake_recorder, chunkbuf, sizeof chunkbuf, &cn, &cf, &cc, &cl) == STATE && !cn &&
           get_chunk(fake_recorder, chunkbuf, sizeof chunkbuf, &cn, &cf, &cc, &cl) == STATE,
           "lost fragment producer ends this generation until a new stream");
    messages[0] = 0; fake_result = STATE;
    e = get_chunk(fake_recorder, chunkbuf, sizeof chunkbuf, &cn, &cf, &cc, &cl); DRAIN();
    expect(e == STATE && !strcmp(messages, "E"), "4K: the recorder stopping ends the recording in hk3tx too");
    producer = open(dir, O_RDONLY);
    expect(producer >= 0 && !flock(producer, LOCK_EX | LOCK_NB), "replacement producer owns the directory");
    fake_result = 0; *(uint32_t *)(fake_recorder + 0x1e0) = 0; messages[0] = 0; g++; MAKE("init.mp4", 90);
    e = get_chunk(fake_recorder, chunkbuf, sizeof chunkbuf, &cn, &cf, &cc, &cl); DRAIN();
    expect(e == OK && cn == 90 && cf == 0 && !strcmp(messages, "R"), "4K: a new stream starts a new recording from its init segment");
    /* Eufy's recorder: its fragment builder is only called on a queue it can take */
    fake_queue_mode = 1; fake_result = 0; fake_recorder[0x1bd] = 1; fake_empty(2); *(uint32_t *)(fake_recorder + 0x1e0) = 0; *rleft = 0; messages[0] = 0;
    g++; MAKE("init.mp4", 90);
    e = get_chunk(fake_recorder, chunkbuf, sizeof chunkbuf, &cn, &cf, &cc, &cl); DRAIN();
    expect(e == OK && cn == 90 && cf == 0 && cl == 1, "queue: a new stream sends the 4K movie header after the vendor's");
    fake_fragment(); fake_second(1); MAKE("1.m4s", 3000);
    e = get_chunk(fake_recorder, chunkbuf, sizeof chunkbuf, &cn, &cf, &cc, &cl);
    expect(!fake_asserted && !rc.flushed && fake_built == 1 && fake_last[0] == 80 && fake_last[1] == 132 && fake_last[2] == 16 && e == OK && cf == 1 && cn == 3000,
           "queue: an ordinary fragment (80 video, 132 audio, 16 runs) is left to the vendor; the 4K fragment goes out");
    for (int i = 0; i < 10; i++) { fake_second(0); fake_second(0); fake_second(0); fake_second(1); }   /* the hub falls 40 s behind */
    int built = fake_built; uint32_t calls = fake_calls;
    for (int i = 0; i < 10; i++) get_chunk(fake_recorder, chunkbuf, sizeof chunkbuf, &cn, &cf, &cc, &cl);
    expect(!fake_asserted && !rc.flushed && fake_built == built + 10 && fake_calls == calls + 10, "queue: ten whole fragments waiting are taken one a call, nothing dropped");
    uint32_t head = *fq(0xc);
    for (int i = 0; i < 11; i++) fake_second(0);                 /* 12 s with no fragment start: 48 runs, 636 samples */
    MAKE("2.m4s", 2000); calls = fake_calls;
    e = get_chunk(fake_recorder, chunkbuf, sizeof chunkbuf, &cn, &cf, &cc, &cl);
    int quiet = !fake_asserted && rc.flushed == 1 && fake_recorder[0xd8] == 3 && fake_calls == calls && *fq(0xc) == *fq(8) && e == OK && cf == 2 && cn == 2000, line = would_assert(head);
    expect(quiet && (line == 1527 || line == 1581), "queue: 12 s without a fragment start would assert on 40 runs; the queue is emptied, the recorder paused, the vendor not called, the 4K fragment goes out");
    head = *fq(8); fake_recorder[0xd8] = 2; fake_push(0, 17);    /* the control: emptied but left recording, as 091d795 did */
    line = would_assert(head); *fq(8) = head; fake_recorder[0xd8] = 3;
    expect(line == 1599, "queue: (the control: emptied and left recording, audio lands first and the vendor asserts at line 1599, as on the camera on 2 December)");
    fake_push(0, 17); fake_second(0); calls = fake_calls;        /* paused: audio and video from the middle of a fragment are not taken */
    e = get_chunk(fake_recorder, chunkbuf, sizeof chunkbuf, &cn, &cf, &cc, &cl);
    expect(!fake_asserted && *fq(8) == head && fake_calls == calls && e == BUSY, "queue: paused, the producer queues nothing, and the empty queue is not handed to the vendor");
    fake_second(1); calls = fake_calls; int waits = fake_waits;
    e = get_chunk(fake_recorder, chunkbuf, sizeof chunkbuf, &cn, &cf, &cc, &cl);
    expect(!fake_asserted && fake_recorder[0xd8] == 2 && (fake_word(head + 12) & 0xc0) == 0xc0 && fake_calls == calls + 1 && fake_waits == waits + 1 && *fq(0xc) == head && !rc.waiting,
           "queue: a fragment start arrives: recording again from it (marked 0x80), and the vendor is called (it waits for the rest)");
    fake_second(0); fake_second(0); fake_second(0); fake_second(1); built = fake_built;
    e = get_chunk(fake_recorder, chunkbuf, sizeof chunkbuf, &cn, &cf, &cc, &cl);
    expect(!fake_asserted && fake_built == built + 1 && fake_last[0] == 80 && fake_last[2] == 16, "queue: and the next fragment is an ordinary one");
    head = *fq(0xc); fake_push(0, 990); calls = fake_calls;      /* video stops for 30 s: audio only */
    e = get_chunk(fake_recorder, chunkbuf, sizeof chunkbuf, &cn, &cf, &cc, &cl);
    quiet = !fake_asserted && fake_calls == calls && *fq(0xc) == *fq(8) && fake_recorder[0xd8] == 3; line = would_assert(head);
    expect(quiet && line == 1590, "queue: 30 s of audio with no video would reach the 1000 limit (line 1590, the first crash); emptied and paused instead");
    fake_recorder[0xd8] = 2; head = *fq(8); fake_push(0, 3); fake_fragment(); calls = fake_calls; uint32_t flushes = rc.flushed;
    e = get_chunk(fake_recorder, chunkbuf, sizeof chunkbuf, &cn, &cf, &cc, &cl);
    quiet = !fake_asserted && fake_calls == calls && rc.flushed == flushes + 1 && *fq(0xc) == *fq(8) && fake_recorder[0xd8] == 3; line = would_assert(head);
    expect(quiet && line == 1599, "queue: audio at the head while recording, however it came: emptied and paused, not handed over");
    fake_second(1); fake_recorder[0x1bd] = 0; head = *fq(0xc); fake_push(0, 990); calls = fake_calls; flushes = rc.flushed;
    e = get_chunk(fake_recorder, chunkbuf, sizeof chunkbuf, &cn, &cf, &cc, &cl);
    expect(!fake_asserted && fake_calls == calls + 1 && rc.flushed == flushes && *fq(0xc) == head, "queue: with audio off in the recorder its audio is not counted, as the vendor skips it");
    fake_recorder[0x1bd] = 1; fake_empty(2); fake_second(1); int overflows = fake_overflows;
    for (int i = 0; i < 120; i++) fake_second(i % 4 == 3);       /* the hub reads nothing for two minutes: the ring fills */
    built = fake_built; flushes = rc.flushed; int taken = 0;
    for (int i = 0; i < 40; i++) { e = get_chunk(fake_recorder, chunkbuf, sizeof chunkbuf, &cn, &cf, &cc, &cl); taken = fake_built - built; }
    expect(fake_overflows > overflows && !fake_asserted && rc.flushed == flushes && taken >= 15, "queue: the producer's own overflow leaves whole fragments, taken one a call with nothing more dropped");
    fake_empty(2); fake_second(1); for (int i = 0; i < 11; i++) fake_second(0);
    fake_recorder[0xd8] = 1; calls = fake_calls; flushes = rc.flushed;      /* a late call, the recorder back to monitoring */
    e = get_chunk(fake_recorder, chunkbuf, sizeof chunkbuf, &cn, &cf, &cc, &cl);
    expect(fake_calls == calls && rc.flushed == flushes + 1 && *fq(0xc) == *fq(8) && fake_recorder[0xd8] == 1, "queue: a monitoring recorder's queue is emptied the same but its state is left alone");
    fake_empty(2);
    *fq(4) = 0;
    calls = fake_calls; flushes = rc.flushed;
    e = get_chunk(fake_recorder, chunkbuf, sizeof chunkbuf, &cn, &cf, &cc, &cl);
    expect(fake_calls == calls && rc.flushed == flushes + 1, "queue: a ring that makes no sense is not handed over");
    fake_empty(2);
    *(uint32_t *)(fake_recorder + 0x1e0) = 0; *rleft = 0; fake_busy_init = 1; messages[0] = 0; g++; MAKE("init.mp4", 90); DRAIN(); messages[0] = 0;
    e = get_chunk(fake_recorder, chunkbuf, sizeof chunkbuf, &cn, &cf, &cc, &cl); DRAIN();
    int busy_first = e == BUSY && cn == 0;
    e = get_chunk(fake_recorder, chunkbuf, sizeof chunkbuf, &cn, &cf, &cc, &cl); DRAIN();
    expect(busy_first && e == OK && cn == 90 && cf == 0 && !strcmp(messages, "ER"),
           "queue: while the vendor's movie header is not ready the 4K one waits; hk3tx ends the old recording and starts once (E, R)");
    fake_fragment(); fake_second(1); MAKE("1.m4s", 1000);
    e = get_chunk(fake_recorder, chunkbuf, sizeof chunkbuf, &cn, &cf, &cc, &cl);
    snprintf(file, sizeof file, "%s/hk3-test-pause", root); FILE *pf = fopen(file, "w"); fclose(pf);
    calls = fake_calls; flushes = rc.flushed;
    e = get_chunk(fake_recorder, chunkbuf, sizeof chunkbuf, &cn, &cf, &cc, &cl);
    int paused = fake_calls == calls && rc.flushed == flushes + 1 && fake_recorder[0xd8] == 3 && *fq(0xc) == *fq(8) && access(file, F_OK) != 0;
    fake_second(0); fake_second(1); fake_second(0); calls = fake_calls;
    e = get_chunk(fake_recorder, chunkbuf, sizeof chunkbuf, &cn, &cf, &cc, &cl);
    expect(paused && !fake_asserted && fake_calls == calls + 1 && fake_recorder[0xd8] == 2 && rc.flushed == flushes + 1,
           "the trial switch: /tmp/hk3-test-pause runs the recovery once on a healthy queue; recording resumes at the next fragment start");
    snprintf(file, sizeof file, "%s/hk3-test-stall", root); FILE *sf = fopen(file, "w"); fputs("2", sf); fclose(sf);
    calls = fake_calls;
    e = get_chunk(fake_recorder, chunkbuf, sizeof chunkbuf, &cn, &cf, &cc, &cl);
    int stalled = e == BUSY && cn == 0 && fake_calls == calls && access(file, F_OK) != 0;
    usleep(2100000); fake_second(0); MAKE("2.m4s", 500);
    e = get_chunk(fake_recorder, chunkbuf, sizeof chunkbuf, &cn, &cf, &cc, &cl);
    expect(stalled && e == OK && fake_calls > calls, "the trial switch: /tmp/hk3-test-stall holding 2 leaves the vendor unread for 2 s, once");
    snprintf(file, sizeof file, "%s/hk3-test-slow", root); sf = fopen(file, "w"); fputs("1", sf); fclose(sf);
    usleep(1100000);
    int through = 0, held = 0, asserts_before = fake_asserted, overflows_before = fake_overflows; uint32_t work = fake_calls + rc.skipped;
    for (int i = 0; i < 32; i++) {                               /* 3.2 s of calls while the producer queues 128 s */
        fake_fragment();
        e = get_chunk(fake_recorder, chunkbuf, sizeof chunkbuf, &cn, &cf, &cc, &cl);
        if (fake_calls + rc.skipped != work) { through++; work = fake_calls + rc.skipped; } else if (e == BUSY && cn == 0) held++;
        usleep(100000);
    }
    unlink(file); usleep(1100000);
    work = fake_calls + rc.skipped; e = get_chunk(fake_recorder, chunkbuf, sizeof chunkbuf, &cn, &cf, &cc, &cl);
    int free1 = fake_calls + rc.skipped != work;
    work = fake_calls + rc.skipped; e = get_chunk(fake_recorder, chunkbuf, sizeof chunkbuf, &cn, &cf, &cc, &cl);
    expect(through >= 3 && through <= 5 && held >= 26 && fake_asserted == asserts_before && fake_overflows > overflows_before && free1 && fake_calls + rc.skipped != work,
           "the trial switch: /tmp/hk3-test-slow holding 1 lets one call a second through while the producer's ring overflows; nothing asserts, and it ends with the file");
    close(producer); fake_queue_mode = 0; fake_recorder[0xd8] = 0;
    /* the on and off switches */
    struct request sw = { .session = 3 }; uint8_t sbuf[64]; struct writer sbw = { sbuf, sizeof sbuf, 0, 0 };
    messages[0] = 0;
    expect(snapshots_allowed == 1 && rtp_active(), "switches: on at first, snapshots allowed");
    char saved[512], link[512]; snprintf(saved, sizeof saved, "%s/kept", root);
    snprintf(link, sizeof link, "%s/hk3/switches", root); unlink(link);
    char full[1024]; realpath(root, full); strcat(full, "/kept"); symlink(full, link);
    write_hk_active(0, &sw, 0, 0); usleep(50000); DRAIN();
    expect(snapshots_allowed == 0 && !rtp_active() && strchr(messages, 'X'), "switches: HomeKit Camera Active off stops snapshots and tells hk3tx to end everything (X)");
    uint8_t sol2[5] = { 1, 3, 1, 1, 1 }; struct reader sr2 = { sol2, 5, 5, 0 };
    expect(write_solicit_offer(0, &sw, &sr2, 0) == OK && (sbw.length = 0, read_solicit_offer(0, &sw, &sbw, 0) == OK) && sbw.length == 3 &&
           sbuf[0] == 4 && sbuf[2] == 1, "switches: off, a remote viewer gets Privacy Mode Active (04 01 01) without hk3tx");
    struct reader cr2 = { ctl, c, c, 0 }; struct writer cw2 = { out, sizeof out, 0, 0 };
    messages[0] = 0;
    expect(write_rtp_control(0, &sw, &cr2, 0) == OK && read_rtp_control(0, &sw, &cw2, 0) == OK && (v = find(out, cw2.length, 2, &l)) && *v == 4,
           "switches: off, a live view start is answered Error (4)");
    struct reader rd2 = { req, n, n, 0 }; struct writer sw2 = { out, sizeof out, 0, 0 };
    expect(write_setup_endpoints(0, &sw, &rd2, 0) == OK && read_setup_endpoints(0, &sw, &sw2, 0) == OK && (v = find(out, sw2.length, 2, &l)) && *v == 2,
           "switches: off, Setup Endpoints answers status Error (2)");
    DRAIN();
    expect(!strchr(messages, 'C') && !strchr(messages, 'S'), "switches: off, nothing goes to hk3tx for live view");
    fake_result = 0; *(uint32_t *)(fake_recorder + 0x1e0) = 3;
    e = get_chunk(fake_recorder, chunkbuf, sizeof chunkbuf, &cn, &cf, &cc, &cl);
    expect(e == STATE && cn == 0, "switches: off, the 4K recording stops (STATE)");
    hk_camera_active = 1; global_streaming = 1; webrtc_streaming = 0;
    load_switches();
    expect(!hk_camera_active, "switches: the state comes back from /tmp/hk3/switches after a restart");
    write_hk_active(0, &sw, 1, 0); write_webrtc_streaming(0, &sw, 0, 0);
    expect(snapshots_allowed == 1 && rtp_active() && write_solicit_offer(0, &sw, &sr2, 0) == OK && (sbw.length = 0, read_solicit_offer(0, &sw, &sbw, 0) == OK) &&
           sbw.length == 3 && sbuf[2] == 2, "switches: back on, but WebRTC streaming off: remote viewers get Error (2), local live view and snapshots are on");
    write_webrtc_streaming(0, &sw, 1, 0);
    unsigned w0 = switch_writes;
    write_hk_active(0, &sw, 1, 0); write_webrtc_streaming(0, &sw, 1, 0);
    expect(switch_writes == w0, "switches: writing the values they already have leaves the file alone");
    write_webrtc_streaming(0, &sw, 0, 0); write_webrtc_streaming(0, &sw, 1, 0);
    expect(switch_writes == w0 + 2, "switches: each change is written");
    struct stat st;
    expect(!lstat(link, &st) && S_ISLNK(st.st_mode) && !stat(saved, &st) && st.st_size == 4,
           "switch save replaces the kept file and preserves its link");
    char blocked[1100]; snprintf(blocked, sizeof blocked, "%s.new", full); mkdir(blocked, 0700);
    expect(write_hk_active(0, &sw, 0, 0) == UNKNOWN && !camera_on(), "save failure is reported with camera off in RAM");
    rmdir(blocked); expect(write_hk_active(0, &sw, 0, 0) == OK, "failed save is retried");
    write_hk_active(0, &sw, 1, 0);
    fake_entry[3] = 2; fake_entry[6] = t_req - 1;
    expect(!snap_consume(0, snapq, 0, 0), "after re-enable the timeout cannot hand over a stale snapshot");
    fake_entry[3] = 2; fake_entry[6] = t_req + 200;
    expect(snap_consume(0, snapq, 0, 0), "a snapshot produced after re-enable is eligible");
    f = fopen(saved, "w"); fputc(1, f); fclose(f); load_switches();
    expect(!camera_on(), "a partial kept state starts closed");
    ctl[19] = 0;
    expect(write_rtp_control(0, &sw, &cr2, 0) == INVALID, "command has to occupy one byte");
    uint8_t long_srtp[200]; memset(long_srtp, 7, sizeof long_srtp);
    uint32_t bn2 = at(req, 0, 1, id, 16); bn2 = at(req, bn2, 3, addr, a); bn2 = at(req, bn2, 4, long_srtp, 100); bn2 = at(req, bn2, 5, srtp, s);
    struct reader br2 = { req, bn2, bn2, 0 };
    expect(write_setup_endpoints(0, &sw, &br2, 0) == INVALID, "Setup Endpoints with a 100-byte SRTP parameter is refused, not copied");
    if (!listening) printf("(port 5039 busy: messages not checked)\n");
    printf(failures ? "%d failed\n" : "all passed\n", failures);
    return failures != 0;
}
