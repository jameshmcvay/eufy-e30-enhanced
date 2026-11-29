/* Makes the kernel take its high-atomic reserve on purpose, then watches what follows.
 *
 *   e30_oomtest [--seconds 30] [--prio 1] [--gap-us 500] [--watch-s 20] [--log PATH]
 *               [--proc /proc] [--devmem /dev/mem]
 *   e30_oomtest --observe POLL_MS [--seconds 0] [--prio 1] [--summary-s 600] [--log PATH]
 *
 * Linux 4.4 reserves a whole page block (64 MB on this camera) when a
 * multi-page allocation from interrupt context or from a real-time task has
 * to take the allocator's slow path. Each fork allocates a two-page kernel
 * stack, so this forks at SCHED_FIFO priority --prio for --seconds; --prio 0
 * stays an ordinary task, as a control. The zone's nr_reserved_highatomic is
 * read as fork returns and again by the child, because a kernel that gives
 * the block back does so within a millisecond or two. After each reserve it
 * polls until the release. A reserve still held after --watch-s ends the run;
 * until then it reports memory and whether baize_eufy is alive every second.
 * Every line also goes to --log, synced.
 * Exit 0 when every reserve seen was released, 4 when one was not, 3 when
 * none was seen, 1 on errors.
 *
 * --observe forks nothing and allocates nothing: it reads the counter every
 * POLL_MS and logs each reserve and its release, a held reserve every 10 s,
 * and a summary every --summary-s. --seconds 0 runs until SIGTERM.
 */
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <sched.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#ifdef __linux__
#include <sys/syscall.h>
#endif
#include <time.h>
#include <unistd.h>

#define ZONE_PHYS 0x006654c0u               /* as in e30_flight.c: watermark[3], nr_reserved_highatomic */

static const char *proc = "/proc", *devmem_path = "/dev/mem";
static int mem = -1, log_fd = -1;
static volatile sig_atomic_t stopping;

static void on_signal(int s) { (void)s; stopping = 1; }

static double now_s(clockid_t c)
{
    struct timespec t;
    clock_gettime(c, &t);
    return t.tv_sec + t.tv_nsec / 1e9;
}

static void say(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void say(const char *fmt, ...)
{
    char line[512];
    va_list ap;
    int n = snprintf(line, sizeof line, "%.3f up=%.3f ", now_s(CLOCK_REALTIME), now_s(CLOCK_MONOTONIC));
    va_start(ap, fmt);
    n += vsnprintf(line + n, sizeof line - (size_t)n - 1, fmt, ap);
    va_end(ap);
    if (n > (int)sizeof line - 2) n = sizeof line - 2;
    line[n++] = '\n';
    if (write(1, line, (size_t)n) < 0) { }
    if (log_fd >= 0 && write(log_fd, line, (size_t)n) == n) fsync(log_fd);
}

static int read_file(const char *name, char *buf, size_t size)
{
    char path[256];
    int fd;
    ssize_t n;
    snprintf(path, sizeof path, "%s/%s", proc, name);
    if ((fd = open(path, O_RDONLY)) < 0) return -1;
    n = read(fd, buf, size - 1);
    close(fd);
    if (n < 0) return -1;
    buf[n] = 0;
    return (int)n;
}

/* The number after the first line that starts with key; -1 when absent. */
static long first_value(const char *text, const char *key)
{
    size_t n = strlen(key);
    const char *l;
    for (l = text; l && *l; l = strchr(l, '\n'), l = l ? l + 1 : NULL) {
        const char *q = l + strspn(l, " \t");
        if (!strncmp(q, key, n) && (q[n] == ' ' || q[n] == '\t')) return strtol(q + n, NULL, 10);
    }
    return -1;
}

static long reserved(void)
{
    uint32_t v;
    return pread(mem, &v, 4, ZONE_PHYS + 12) == 4 ? (long)v : -1;
}

static int find_pid(const char *comm)
{
    DIR *d = opendir(proc);
    struct dirent *e;
    char name[64], buf[128];
    int pid = 0;
    if (!d) return 0;
    while (!pid && (e = readdir(d))) {
        if (e->d_name[0] < '1' || e->d_name[0] > '9') continue;
        snprintf(name, sizeof name, "%s/comm", e->d_name);
        if (read_file(name, buf, sizeof buf) > 0 && !strncmp(buf, comm, strlen(comm)) && buf[strlen(comm)] == '\n') pid = atoi(e->d_name);
    }
    closedir(d);
    return pid;
}

static void memory(long *free_kb, long *cached_kb)
{
    char buf[2048];
    *free_kb = *cached_kb = -1;
    if (read_file("meminfo", buf, sizeof buf) > 0) { *free_kb = first_value(buf, "MemFree:"); *cached_kb = first_value(buf, "Cached:"); }
}

static int app_alive(int app)
{
    char name[64], buf[64];
    snprintf(name, sizeof name, "%d/comm", app);
    return app && read_file(name, buf, sizeof buf) > 0;
}

/* Watches the counter without causing anything; see the header. */
static int observe(double poll_ms, double seconds, double summary_s, int app)
{
    double start = now_s(CLOCK_MONOTONIC), t0 = 0, last_held = 0, last_summary = start, longest_ms = 0;
    long r, prev = reserved(), taken = 0, released = 0, free_kb, cached_kb;
    int app_was = app_alive(app);
    memory(&free_kb, &cached_kb);
    say("observe poll_ms=%.1f reserved=%ld free_kb=%ld cached_kb=%ld baize_eufy=%d", poll_ms, prev, free_kb, cached_kb, app);
    if (prev > 0) { t0 = start; taken++; say("RESERVED already at start: %ld pages", prev); }
    while (!stopping && (seconds <= 0 || now_s(CLOCK_MONOTONIC) - start < seconds)) {
        double t = now_s(CLOCK_MONOTONIC);
        r = reserved();
        if (r > 0 && prev <= 0) {
            t0 = t; last_held = t; taken++;
            memory(&free_kb, &cached_kb);
            say("RESERVED %ld pages (#%ld); free_kb=%ld cached_kb=%ld", r, taken, free_kb, cached_kb);
        } else if (r <= 0 && prev > 0) {
            double ms = (t - t0) * 1000;
            released++;
            if (ms > longest_ms) longest_ms = ms;
            memory(&free_kb, &cached_kb);
            say("RELEASED within %.1f ms (#%ld); free_kb=%ld cached_kb=%ld", ms, released, free_kb, cached_kb);
        } else if (r > 0 && t - last_held >= 10) {
            last_held = t;
            memory(&free_kb, &cached_kb);
            say("HELD for %.0f s, %ld pages; free_kb=%ld cached_kb=%ld baize_eufy=%s", t - t0, r, free_kb, cached_kb, app_alive(app) ? "alive" : "GONE");
        }
        prev = r;
        if (app_was && !app_alive(app)) { app_was = 0; say("baize_eufy (pid %d) is GONE", app); }
        if (!app_was && (app = find_pid("baize_eufy")) && app_alive(app)) { app_was = 1; say("baize_eufy is pid %d", app); }
        if (t - last_summary >= summary_s) {
            last_summary = t;
            memory(&free_kb, &cached_kb);
            say("summary: reserves %ld, released %ld (longest %.1f ms), reserved now %ld, free_kb=%ld cached_kb=%ld baize_eufy=%s",
                taken, released, longest_ms, r, free_kb, cached_kb, app_was ? "alive" : "GONE");
        }
        usleep((useconds_t)(poll_ms * 1000));
    }
    memory(&free_kb, &cached_kb);
    say("end: %.0f s observed, reserves %ld, released %ld (longest %.1f ms), reserved now %ld, free_kb=%ld cached_kb=%ld baize_eufy=%s",
        now_s(CLOCK_MONOTONIC) - start, taken, released, longest_ms, reserved(), free_kb, cached_kb, app_alive(app) ? "alive" : "GONE");
    return 0;
}

int main(int argc, char **argv)
{
    double seconds = -1, watch = 20, start, longest_ms = 0, poll_ms = 0, summary_s = 600;
    long gap_us = 500, forks = 0, taken = 0, released = 0, free_kb, cached_kb;
    int prio = 1, i, app, stuck = 0;
    const char *log_path = NULL;
    uint32_t z[4];
    char buf[4096];
    for (i = 1; i + 1 < argc; i += 2) {
        const char *a = argv[i], *v = argv[i + 1];
        if (!strcmp(a, "--seconds")) seconds = atof(v);
        else if (!strcmp(a, "--prio")) prio = atoi(v);
        else if (!strcmp(a, "--gap-us")) gap_us = atol(v);
        else if (!strcmp(a, "--watch-s")) watch = atof(v);
        else if (!strcmp(a, "--log")) log_path = v;
        else if (!strcmp(a, "--proc")) proc = v;
        else if (!strcmp(a, "--devmem")) devmem_path = v;
        else if (!strcmp(a, "--observe")) poll_ms = atof(v);
        else if (!strcmp(a, "--summary-s")) summary_s = atof(v);
        else break;
    }
    if (i != argc || prio < 0 || prio > 99 || poll_ms < 0 || summary_s <= 0) {
        fprintf(stderr, "usage: e30_oomtest [--seconds 30] [--prio 1] [--gap-us 500] [--watch-s 20] [--log PATH] [--proc DIR] [--devmem PATH]\n"
                        "       e30_oomtest --observe POLL_MS [--seconds 0] [--prio 1] [--summary-s 600] [--log PATH]\n");
        return 2;
    }
    if (seconds < 0) seconds = poll_ms > 0 ? 0 : 30;
    signal(SIGTERM, on_signal);
    signal(SIGINT, on_signal);
    if (log_path) log_fd = open(log_path, O_WRONLY | O_CREAT | O_APPEND, 0644);
    if ((mem = open(devmem_path, O_RDONLY)) < 0 || pread(mem, z, sizeof z, ZONE_PHYS) != (ssize_t)sizeof z ||
        read_file("zoneinfo", buf, sizeof buf) <= 0 || first_value(buf, "min") != (long)z[0] ||
        first_value(buf, "low") != (long)z[1] || first_value(buf, "high") != (long)z[2]) {
        say("cannot find the zone through %s: not this kernel?", devmem_path);
        return 1;
    }
    app = find_pid("baize_eufy");
    if (prio > 0) {
#ifdef __linux__
        struct sched_param sp = { .sched_priority = prio };
        if (syscall(SYS_sched_setscheduler, 0, SCHED_FIFO, &sp)) { say("cannot go real-time: %s", strerror(errno)); return 1; }   /* musl's wrapper is a stub */
#else
        say("real-time priority needs Linux"); return 1;
#endif
    }
    if (poll_ms > 0) return observe(poll_ms, seconds, summary_s, app);
    memory(&free_kb, &cached_kb);
    say("start prio=%d gap_us=%ld seconds=%.0f low=%u pages reserved=%u free_kb=%ld cached_kb=%ld baize_eufy=%d",
        prio, gap_us, seconds, z[1], z[3], free_kb, cached_kb, app);
    if (z[3]) { say("a block is already reserved; restart the camera first"); return 1; }
    start = now_s(CLOCK_MONOTONIC);
    while (!stuck && !stopping && now_s(CLOCK_MONOTONIC) - start < seconds) {
        int status = 0;
        long r, mine;
        double t0, last = 0;
        pid_t pid = fork();
        if (pid == 0) _exit(reserved() > 0);            /* the child looks too */
        mine = reserved();
        t0 = now_s(CLOCK_MONOTONIC);
        if (pid > 0) { waitpid(pid, &status, 0); forks++; }
        r = reserved();
        if (mine <= 0 && r <= 0 && !(WIFEXITED(status) && WEXITSTATUS(status) == 1)) {
            if (gap_us > 0) usleep((useconds_t)gap_us);
            continue;
        }
        taken++;
        memory(&free_kb, &cached_kb);
        say("RESERVED: seen by %s after %ld forks, %.2f s; now %ld pages, free_kb=%ld cached_kb=%ld",
            mine > 0 ? "the parent" : r > 0 ? "the parent after the child exited" : "the child only",
            forks, t0 - start, r, free_kb, cached_kb);
        for (; r > 0; usleep(200)) {
            double t = now_s(CLOCK_MONOTONIC) - t0;
            r = reserved();
            if (r > 0 && t - last >= 1) {
                last = t;
                memory(&free_kb, &cached_kb);
                say("held t=%.0f s reserved=%ld free_kb=%ld cached_kb=%ld baize_eufy=%s", t, r, free_kb, cached_kb, app_alive(app) ? "alive" : "GONE");
            }
            if (r > 0 && t >= watch) { stuck = 1; break; }
        }
        if (!stuck) {
            double ms = (now_s(CLOCK_MONOTONIC) - t0) * 1000;
            released++;
            if (ms > longest_ms) longest_ms = ms;
            memory(&free_kb, &cached_kb);
            say("RELEASED within %.1f ms; free_kb=%ld cached_kb=%ld", ms, free_kb, cached_kb);
        }
    }
    memory(&free_kb, &cached_kb);
    say("end: %ld forks in %.1f s, reserves seen %ld, released %ld (longest %.1f ms), reserved now %ld, "
        "free_kb=%ld cached_kb=%ld baize_eufy=%s", forks, now_s(CLOCK_MONOTONIC) - start, taken, released, longest_ms, reserved(),
        free_kb, cached_kb, app_alive(app) ? "alive" : "GONE");
    return stuck ? 4 : taken ? 0 : 3;
}
