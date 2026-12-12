/* Motion listener for the E30: keeps a file in place while the camera reports motion.
 *
 *   e30_motion --file PATH [--socket /tmp/baize_major_pub_ipc] [--hold 3] [--channel 0]
 *
 * The main app publishes on a nanomsg PUB socket (unix stream). Each message is
 * "TOPIC|" + a little-endian struct + one NUL. Motion is topic
 * /platform/v1/homekit/motion with {u32 channel, u32 type}; type 12 is motion,
 * 1 is PIR. It repeats about once a second and has no "stopped" message, so
 * the file is removed after --hold seconds without one. e30_rec --motion-file
 * reads the file. This program sends nothing but the 8-byte handshake.
 */
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#include "onvif_feed.h"
#ifdef WITH_ONVIF
int onvif_main(int argc, char **argv);
#endif

#define TOPIC "/platform/v1/homekit/motion|"
#define MAX_BODY 4096                       /* longer messages are skipped, not stored */

static const char *file_path, *socket_path = "/tmp/baize_major_pub_ipc";
static int hold_ms = 3000, channel = 0, motion_on;
static volatile sig_atomic_t stopping;
static unsigned long messages, motions;

static void on_signal(int s) { (void)s; stopping = 1; }

static int64_t now_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

static const char *feed_path;
static char feed_new[256];
static struct motion_history history;
static int feed_active, feed_dirty;

static void publish(int active)
{
    if (!feed_path) return;
    if (!history.count || active != feed_active) {
        history.events[history.count++ % HISTORY] = (struct motion_event){time(NULL), active};
        feed_active = active;
        feed_dirty = 1;
    }
    if (feed_dirty) {
        int fd = open(feed_new, O_CREAT | O_TRUNC | O_WRONLY, 0600);
        if (fd < 0) return;
        ssize_t n = write(fd, &history, sizeof history);
        if (close(fd) == 0 && n == sizeof history && rename(feed_new, feed_path) == 0)
            feed_dirty = 0;
    }
}

static void set_motion(int on)
{
    if (on == motion_on) return;
    if (on) { int fd = open(file_path, O_WRONLY | O_CREAT, 0600); if (fd >= 0) close(fd); }
    else unlink(file_path);
    motion_on = on;
    {
        char when[32];
        time_t now = time(NULL);
        strftime(when, sizeof when, "%Y-%m-%d %H:%M:%S", localtime(&now));
        fprintf(stderr, "e30_motion: %s motion %s (%lu messages, %lu motion)\n", when, on ? "on" : "off", messages, motions);
    }
}

/* Read exactly n bytes, giving up at the deadline for the motion file. Returns 0, or -1 when the peer is gone. */
static int read_all(int fd, uint8_t *buf, size_t n, int64_t *last_motion, int discard)
{
    size_t got = 0;
    uint8_t sink[512];
    while (got < n) {
        struct pollfd p = { fd, POLLIN, 0 };
        int wait = motion_on ? (int)(*last_motion + hold_ms - now_ms()) : 1000;
        ssize_t r;
        if (stopping) return -1;
        if (motion_on && wait <= 0) { set_motion(0); continue; }
        if (feed_active) {
            int left = (int)(*last_motion + ONVIF_HOLD_MS - now_ms());
            if (left <= 0) publish(0);
            else if (wait > left) wait = left;
        }
        if (feed_dirty) publish(feed_active);
        if (poll(&p, 1, wait) <= 0) continue;
        r = discard ? read(fd, sink, n - got < sizeof sink ? n - got : sizeof sink) : read(fd, buf + got, n - got);
        if (r == 0 || (r < 0 && errno != EINTR && errno != EAGAIN)) return -1;
        if (r > 0) got += (size_t)r;
    }
    return 0;
}

static int session(int64_t *last_motion)
{
    static const uint8_t hello[8] = { 0, 'S', 'P', 0, 0, 0x21, 0, 0 };      /* we are SUB */
    static const uint8_t expect[8] = { 0, 'S', 'P', 0, 0, 0x20, 0, 0 };     /* peer is PUB */
    static uint8_t body[MAX_BODY];
    struct sockaddr_un a = { .sun_family = AF_UNIX };
    uint8_t head[9];
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    strncpy(a.sun_path, socket_path, sizeof a.sun_path - 1);
    if (connect(fd, (struct sockaddr *)&a, sizeof a) || write(fd, hello, 8) != 8 ||
        read_all(fd, head, 8, last_motion, 0) || memcmp(head, expect, 8)) { close(fd); return -1; }
    fprintf(stderr, "e30_motion: connected to %s\n", socket_path);
    for (;;) {
        uint64_t len = 0;
        int i;
        if (read_all(fd, head, 9, last_motion, 0)) break;
        if (head[0] != 1) { fprintf(stderr, "e30_motion: unknown frame type %u\n", head[0]); break; }
        for (i = 1; i < 9; i++) len = len << 8 | head[i];
        if (len > MAX_BODY) { if (len > 1u << 24 || read_all(fd, NULL, (size_t)len, last_motion, 1)) break; continue; }
        if (read_all(fd, body, (size_t)len, last_motion, 0)) break;
        messages++;
        if (len >= sizeof TOPIC - 1 + 8 && !memcmp(body, TOPIC, sizeof TOPIC - 1)) {
            const uint8_t *p = body + sizeof TOPIC - 1;
            uint32_t chan = p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24;
            uint32_t type = p[4] | p[5] << 8 | p[6] << 16 | (uint32_t)p[7] << 24;
            if ((int)chan == channel && (type == 12 || type == 1)) { motions++; *last_motion = now_ms(); set_motion(1); publish(1); }
        }
    }
    close(fd);
    return 0;
}

int main(int argc, char **argv)
{
#ifdef WITH_ONVIF
    if (argc > 1 && !strcmp(argv[1], "--onvif")) return onvif_main(argc - 1, argv + 1);
#endif
    int64_t last_motion = 0;
    int i;
    for (i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--file") && i + 1 < argc) file_path = argv[++i];
        else if (!strcmp(argv[i], "--socket") && i + 1 < argc) socket_path = argv[++i];
        else if (!strcmp(argv[i], "--feed") && i + 1 < argc) feed_path = argv[++i];
        else if (!strcmp(argv[i], "--hold") && i + 1 < argc) hold_ms = (int)(atof(argv[++i]) * 1000);
        else if (!strcmp(argv[i], "--channel") && i + 1 < argc) channel = atoi(argv[++i]);
        else file_path = NULL, i = argc;
    }
    if (!file_path || hold_ms <= 0) { fprintf(stderr, "usage: e30_motion --file PATH [--socket PATH] [--hold SECONDS] [--channel N]\n"); return 2; }
    signal(SIGINT, on_signal); signal(SIGTERM, on_signal); signal(SIGPIPE, SIG_IGN);
    if (feed_path) {
        if (snprintf(feed_new, sizeof feed_new, "%s.new", feed_path) >= (int)sizeof feed_new) return 2;
        history.generation = now_ms();
        publish(0);
    }
    unlink(file_path);                          /* no motion until the camera says so */
    while (!stopping) {
        session(&last_motion);
        publish(0);
        set_motion(0);                          /* without the bus we know nothing */
        if (!stopping) usleep(500000);
    }
    fprintf(stderr, "e30_motion: %lu messages, %lu motion\n", messages, motions);
    return 0;
}
