/* Keeps the card's ext4 journal nearly empty, so a mount after a crash has little to replay.
 *
 *   e30_jflush [--card /media/mmcblk0p1] [--every-s 300] [--count N]
 *
 * After each period: syncfs, then FIFREEZE and FITHAW straight after. Freezing
 * makes jbd2 checkpoint everything and mark the log empty (s_start 0); the
 * sync first keeps the frozen time short. One line per flush on stderr.
 */
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>

#ifndef FIFREEZE
#define FIFREEZE _IOWR('X', 119, int)
#define FITHAW   _IOWR('X', 120, int)
#endif

#ifdef FAKE_FREEZE                          /* Mac test build: E30_FAKE says what the calls do */
static int fake_ioctl(int fd, unsigned long req)
{
    const char *f = getenv("E30_FAKE");
    static int thaws;
    (void)fd;
    if (req == FIFREEZE && f && strstr(f, "freeze-fails")) { errno = EBUSY; return -1; }
    if (req == FITHAW && f && strstr(f, "thaw-fails-twice") && thaws++ < 2) { errno = EIO; return -1; }
    if (f && strstr(f, "slow")) usleep(30000);
    return 0;
}
#define freeze_call(fd, req) fake_ioctl(fd, req)
#define syncfs(fd) fsync(fd)
#else
#define freeze_call(fd, req) ioctl(fd, req, 0)
#endif

static volatile sig_atomic_t stopping;
static void on_signal(int s) { (void)s; stopping = 1; }

static double now_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1e3 + t.tv_nsec / 1e6;
}

static void report(const char *fmt, double a, double b, double c, int err)
{
    char when[32];
    time_t now = time(NULL);
    strftime(when, sizeof when, "%Y-%m-%d %H:%M:%SZ", gmtime(&now));       /* no TZ in a static build */
    fprintf(stderr, "e30_jflush: %s ", when);
    fprintf(stderr, fmt, a, b, c);
    if (err) fprintf(stderr, " (%s)", strerror(err));
    fputc('\n', stderr);
}

/* One flush; returns 0 when the card was frozen and thawed. */
static int flush_once(const char *card)
{
    double t0, t1, t2, t3;
    int fd = open(card, O_RDONLY), tries;
    if (fd < 0) { report("cannot open the card", 0, 0, 0, errno); return -1; }
    t0 = now_ms();
    syncfs(fd);
    t1 = now_ms();
    if (freeze_call(fd, FIFREEZE)) { report("sync %.0f ms, freeze failed", t1 - t0, 0, 0, errno); close(fd); return -1; }
    t2 = now_ms();
    for (tries = 0; freeze_call(fd, FITHAW) && tries < 50; tries++) usleep(100000);  /* never leave it frozen */
    t3 = now_ms();
    if (tries == 50) report("sync %.0f ms, freeze %.0f ms, THAW FAILED after %.0f ms", t1 - t0, t2 - t1, t3 - t2, errno);
    else report(tries ? "sync %.0f ms, freeze %.0f ms, thaw %.0f ms after retries" : "sync %.0f ms, freeze %.0f ms, thaw %.0f ms",
                t1 - t0, t2 - t1, t3 - t2, 0);
    close(fd);
    return tries == 50 ? -1 : 0;
}

int main(int argc, char **argv)
{
    const char *card = "/media/mmcblk0p1";
    long every = 300, count = -1;
    int i;
    for (i = 1; i + 1 < argc; i += 2) {
        if (!strcmp(argv[i], "--card")) card = argv[i + 1];
        else if (!strcmp(argv[i], "--every-s")) every = strtol(argv[i + 1], NULL, 0);
        else if (!strcmp(argv[i], "--count")) count = strtol(argv[i + 1], NULL, 0);
        else break;
    }
    if (i != argc || every < 1) {
        fprintf(stderr, "usage: e30_jflush [--card PATH] [--every-s 300] [--count N]\n");
        return 2;
    }
    signal(SIGTERM, on_signal);
    signal(SIGINT, on_signal);
    while (!stopping && count != 0) {               /* a period first: not while the app starts up */
        for (i = 0; i < every && !stopping; i++) sleep(1);
        if (stopping) break;
        flush_once(card);
        if (count > 0) count--;
    }
    return 0;
}
