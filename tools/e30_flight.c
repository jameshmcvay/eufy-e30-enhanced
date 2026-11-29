/* Flight recorder for the E30: one line of state every period, synced to the card.
 *
 *   e30_flight --out DIR [--period-ms 2000] [--card /media/mmcblk0p1]
 *              [--proc /proc] [--kmsg /dev/kmsg] [--devmem /dev/mem] [--count N]
 *
 * Each line: time, uptime, load, memory, card space, the kernel's high-atomic
 * reserve, guard's heartbeat state and every task in D state (with its
 * wchan). New kernel log lines follow as
 * "K" lines, and the main pids are written again whenever they change. The
 * file is fsync'd after every write, so it ends close to a reset.
 *
 * guard (/system/bin/guard, not stripped) keeps the heartbeat total in a
 * global; the miss count and the per-app missing counts are locals in main,
 * found by scanning guard's stack for main's frame (argc, argv -> "...guard",
 * return address in libc).
 *
 * ha_res is the zone's nr_reserved_highatomic, read through /dev/mem and
 * trusted only when the watermarks beside it match /proc/zoneinfo. On this
 * kernel one reserved block is 16384 pages (64 MB), and with one reserved the
 * OOM killer runs with tens of MB free. ha_blocks is the block count from
 * /proc/pagetypeinfo, read every 15th sample and when ha_res changes.
 * Nothing is written anywhere but DIR.
 */
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <time.h>
#include <unistd.h>

/* guard 1.2.2.2 */
#define G_RUNNING   0x414d90u
#define G_REBOOT    0x414ea0u   /* guard_reboot_flag */
#define G_WD_OFF    0x414ea4u   /* wd_disable_flag */
#define G_HB        0x414ea8u   /* g_heart_beat_cnt */
#define G_REASON    0x414eacu   /* g_reboot_reason */
#define MAIN_FRAME  0x78u       /* main: 0x70 of frame, then the argc/argv slots */

/* Linux 4.4.94 as shipped: contig_page_data, whose first zone starts with watermark[3], nr_reserved_highatomic */
#define ZONE_PHYS   0x006654c0u

static const char *out_dir, *card = "/media/mmcblk0p1", *proc = "/proc", *kmsg_path = "/dev/kmsg";
static const char *devmem_path = "/dev/mem";
static const char *watched[] = { "baize_eufy", "guard", "record_eufy", "homekit", "ai_eufy",
                                 "e30_rtspd", "e30_rec", "e30_motion", "dropbearmulti", NULL };
static volatile sig_atomic_t stopping;
static int out_fd = -1, kmsg_fd = -1;
static char out_path[512], line[65536];
static size_t len;
static unsigned long write_errors;

static void on_signal(int s) { (void)s; stopping = 1; }

#ifdef __APPLE__                            /* the Mac test build */
static int clock_nanosleep(clockid_t c, int flags, const struct timespec *until, struct timespec *rest)
{
    struct timespec now, d;
    (void)flags; (void)rest;
    clock_gettime(c, &now);
    d.tv_sec = until->tv_sec - now.tv_sec;
    d.tv_nsec = until->tv_nsec - now.tv_nsec;
    if (d.tv_nsec < 0) { d.tv_sec--; d.tv_nsec += 1000000000; }
    if (d.tv_sec < 0) return 0;
    return nanosleep(&d, NULL) ? errno : 0;
}
#define TIMER_ABSTIME 1
#endif

static void add(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void add(const char *fmt, ...)
{
    va_list ap;
    int n;
    if (len >= sizeof line - 1) return;
    va_start(ap, fmt);
    n = vsnprintf(line + len, sizeof line - len, fmt, ap);
    va_end(ap);
    if (n > 0) len = len + (size_t)n < sizeof line ? len + (size_t)n : sizeof line - 1;
}

static int read_file(const char *path, char *buf, size_t size)
{
    int fd = open(path, O_RDONLY);
    ssize_t n;
    if (fd < 0) return -1;
    n = read(fd, buf, size - 1);
    close(fd);
    if (n < 0) return -1;
    buf[n] = 0;
    return (int)n;
}

static void stamp(void)
{
    struct timespec t;
    clock_gettime(CLOCK_REALTIME, &t);
    add("%lld.%03ld", (long long)t.tv_sec, t.tv_nsec / 1000000);
}

/* Opens (or reopens) today's file under DIR; returns 0 when it is open. */
static int open_out(void)
{
    if (out_fd >= 0) return 0;
    if (!out_path[0]) {
        char boot[64] = "noboot", when[32], path[256];
        time_t now = time(NULL);
        snprintf(path, sizeof path, "%s/sys/kernel/random/boot_id", proc);
        if (read_file(path, boot, sizeof boot) > 8) boot[8] = 0;
        strftime(when, sizeof when, "%Y%m%dT%H%M%SZ", gmtime(&now));
        snprintf(out_path, sizeof out_path, "%s/flight-%s-%s.log", out_dir, when, boot);
    }
    mkdir(out_dir, 0755);
    out_fd = open(out_path, O_WRONLY | O_CREAT | O_APPEND, 0644);
    return out_fd >= 0 ? 0 : -1;
}

static void flush_line(void)
{
    if (!len) return;
    if (open_out() == 0) {
        size_t done = 0;
        while (done < len) {
            ssize_t n = write(out_fd, line + done, len - done);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) { write_errors++; close(out_fd); out_fd = -1; break; }
            done += (size_t)n;
        }
        if (out_fd >= 0 && fsync(out_fd)) write_errors++;
    } else write_errors++;
    len = 0;
}

static void sample_system(void)
{
    char buf[4096], *p;
    struct statvfs v;
    { char path[256]; snprintf(path, sizeof path, "%s/uptime", proc);
      if (read_file(path, buf, sizeof buf) > 0) { p = strchr(buf, ' '); if (p) *p = 0; add(" up=%s", buf); }
      snprintf(path, sizeof path, "%s/loadavg", proc);
      if (read_file(path, buf, sizeof buf) > 0) { char a[16], b[16], c[16], r[24];
          if (sscanf(buf, "%15s %15s %15s %23s", a, b, c, r) == 4) add(" load=%s,%s,%s,%s", a, b, c, r); }
      snprintf(path, sizeof path, "%s/meminfo", proc);
      if (read_file(path, buf, sizeof buf) > 0) {
          static const struct { const char *key, *name; } m[] = {
              { "MemFree:", "free" }, { "MemAvailable:", "avail" }, { "Cached:", "cached" },
              { "Dirty:", "dirty" }, { "Writeback:", "wb" }, { "Slab:", "slab" } };
          size_t i;
          for (i = 0; i < sizeof m / sizeof m[0]; i++) {
              char *q = buf;
              while ((q = strstr(q, m[i].key)) && q != buf && q[-1] != '\n') q++;
              if (q) add(" %s=%ld", m[i].name, strtol(q + strlen(m[i].key), NULL, 10));
          }
      } }
    if (statvfs(card, &v) == 0)
        add(" card_free_mb=%llu", (unsigned long long)v.f_bavail * v.f_frsize >> 20);
    else add(" card_free_mb=?");
}

static int read_u32(int fd, uint32_t addr, uint32_t *v)
{
    return pread(fd, v, 4, (off_t)addr) == 4 ? 0 : -1;
}

/* The number after the first line of a /proc/zoneinfo-style text that starts with key; -1 when absent. */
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

/* Blocks of type HighAtomic in /proc/pagetypeinfo, summed over zones; -1 when it cannot be read. */
static int highatomic_blocks(void)
{
    static const char head[] = "Number of blocks type";
    char buf[8192], path[256], *h, *l, *end, *tok, *st;
    int col = -1, i, total = 0;
    snprintf(path, sizeof path, "%s/pagetypeinfo", proc);
    if (read_file(path, buf, sizeof buf) <= 0 || !(h = strstr(buf, head)) || !(l = strchr(h, '\n'))) return -1;
    *l++ = 0;
    for (i = 0, tok = strtok_r(h + sizeof head - 1, " \t", &st); tok; tok = strtok_r(NULL, " \t", &st), i++)
        if (!strcmp(tok, "HighAtomic")) col = i;
    if (col < 0) return -1;
    for (; l && *l; l = end ? end + 1 : NULL) {
        if ((end = strchr(l, '\n'))) *end = 0;
        if (strncmp(l, "Node", 4)) continue;
        for (i = -4, tok = strtok_r(l, " \t", &st); tok; tok = strtok_r(NULL, " \t", &st), i++)   /* Node N, zone NAME, counts */
            if (i == col) total += atoi(tok);
    }
    return total;
}

static void sample_reserve(void)
{
    static int mem = -2;
    static unsigned ticks;
    static uint32_t last = 0xffffffffu;
    uint32_t z[4];
    if (mem == -2) {                                /* once: is this the zone /proc/zoneinfo describes? */
        char buf[4096], path[256];
        snprintf(path, sizeof path, "%s/zoneinfo", proc);
        mem = open(devmem_path, O_RDONLY);
        if (mem >= 0 && (pread(mem, z, sizeof z, ZONE_PHYS) != (ssize_t)sizeof z || read_file(path, buf, sizeof buf) <= 0 ||
                         first_value(buf, "min") != (long)z[0] || first_value(buf, "low") != (long)z[1] ||
                         first_value(buf, "high") != (long)z[2])) { close(mem); mem = -1; }
    }
    if (mem < 0 || pread(mem, z, sizeof z, ZONE_PHYS) != (ssize_t)sizeof z) add(" ha_res=?");
    else add(" ha_res=%u", z[3]);
    if (mem < 0) z[3] = 0;
    if (z[3] != last || ticks % 15 == 0) {
        int n = highatomic_blocks();
        if (n >= 0) add(" ha_blocks=%d", n); else add(" ha_blocks=?");
    }
    last = z[3]; ticks++;
}

/* True when addr is in an executable mapping that is not guard itself (main returns into libc). */
static int in_library_text(const char *maps, uint32_t addr)
{
    const char *s;
    for (s = maps; s && *s; s = strchr(s, '\n'), s = s ? s + 1 : NULL) {
        unsigned long lo, hi;
        char perms[8];
        const char *eol = strchr(s, '\n'), *g;
        if (sscanf(s, "%lx-%lx %7s", &lo, &hi, perms) != 3 || perms[2] != 'x' || addr < lo || addr >= hi) continue;
        g = strstr(s, "guard");
        return !(g && (!eol || g < eol));
    }
    return 0;
}

/* Finds main's frame on guard's stack; 0 when not found. */
static uint32_t find_main_frame(const char *pid, int mem)
{
    char path[256], maps[16384], *s;
    unsigned long lo = 0, hi = 0;
    static uint8_t stack[65536];
    uint32_t base, size, off;
    snprintf(path, sizeof path, "%s/%s/maps", proc, pid);
    if (read_file(path, maps, sizeof maps) <= 0 || !(s = strstr(maps, "[stack]"))) return 0;
    while (s > maps && s[-1] != '\n') s--;
    if (sscanf(s, "%lx-%lx", &lo, &hi) != 2 || hi <= lo) return 0;
    size = hi - lo > sizeof stack ? sizeof stack : (uint32_t)(hi - lo);
    base = (uint32_t)hi - size;
    if (pread(mem, stack, size, (off_t)base) != (ssize_t)size) return 0;
    for (off = size - MAIN_FRAME; off >= 4 && off < size; off -= 4) {
        uint32_t argc, argv, arg0, ra, i;
        memcpy(&ra, stack + off + 0x6c, 4);
        memcpy(&argc, stack + off + 0x70, 4);
        memcpy(&argv, stack + off + 0x74, 4);
        if (argc < 1 || argc > 16 || argv <= base + off || argv >= hi - 4 || !in_library_text(maps, ra)) continue;
        memcpy(&arg0, stack + (argv - base), 4);
        if (arg0 <= base || arg0 >= hi - 6) continue;
        i = arg0 - base;
        while (i < size && stack[i]) i++;
        if (i >= size || i - (arg0 - base) < 5 || memcmp(stack + i - 5, "guard", 5)) continue;
        return base + off;
    }
    return 0;
}

static void sample_guard(const char *pid)
{
    static char last_pid[16];
    static uint32_t frame, frame_argv;
    char path[256];
    uint32_t hb, flag, reason, wd_off, running, f[0x78 / 4];
    int mem;
    if (!pid) { add(" guard=none"); return; }
    snprintf(path, sizeof path, "%s/%s/mem", proc, pid);
    if ((mem = open(path, O_RDONLY)) < 0) { add(" guard=unreadable"); return; }
    if (read_u32(mem, G_HB, &hb) || read_u32(mem, G_REBOOT, &flag) || read_u32(mem, G_REASON, &reason) ||
        read_u32(mem, G_WD_OFF, &wd_off) || read_u32(mem, G_RUNNING, &running)) {
        add(" guard=unreadable"); close(mem); return;
    }
    add(" hb=%u rflag=%u reason=%u wd_off=%u grun=%u", hb, flag, reason, wd_off, running);
    if (strcmp(pid, last_pid)) { snprintf(last_pid, sizeof last_pid, "%s", pid); frame = 0; }
    if (frame && (pread(mem, f, sizeof f, (off_t)frame) != (ssize_t)sizeof f || f[0x74 / 4] != frame_argv)) frame = 0;
    if (!frame && (frame = find_main_frame(pid, mem)) &&
        pread(mem, f, sizeof f, (off_t)frame) == (ssize_t)sizeof f) frame_argv = f[0x74 / 4];
    if (frame && pread(mem, f, sizeof f, (off_t)frame) == (ssize_t)sizeof f)
        add(" hb_seen=%u miss=%u app_miss=%u,%u,%u,%u,%u,%u", f[0x30 / 4], f[0x34 / 4],
            f[0x40 / 4], f[0x44 / 4], f[0x48 / 4], f[0x4c / 4], f[0x50 / 4], f[0x54 / 4]);
    else add(" miss=?");
    close(mem);
}

/* Walks every task: D states into the line, watched pids into *pids. */
static void sample_tasks(char *pids, size_t pids_size, char *guard_pid, size_t guard_size)
{
    DIR *d, *t;
    struct dirent *e, *te;
    char path[256], buf[1024], wchan[64], comm[64];
    int tasks = 0, blocked = 0;
    size_t i, used = 0;
    char found[sizeof watched / sizeof watched[0]][96];
    memset(found, 0, sizeof found);
    guard_pid[0] = 0;
    if (!(d = opendir(proc))) { add(" tasks=?"); return; }
    while ((e = readdir(d))) {
        if (e->d_name[0] < '1' || e->d_name[0] > '9') continue;
        snprintf(path, sizeof path, "%s/%s/task", proc, e->d_name);
        if (!(t = opendir(path))) continue;
        while ((te = readdir(t))) {
            char *open_p, *close_p, state;
            if (te->d_name[0] < '1' || te->d_name[0] > '9') continue;
            snprintf(path, sizeof path, "%s/%s/task/%s/stat", proc, e->d_name, te->d_name);
            if (read_file(path, buf, sizeof buf) <= 0) continue;
            tasks++;
            if (!(open_p = strchr(buf, '(')) || !(close_p = strrchr(buf, ')')) || close_p[1] != ' ') continue;
            snprintf(comm, sizeof comm, "%.*s", (int)(close_p - open_p - 1), open_p + 1);
            state = close_p[2];
            if (!strcmp(e->d_name, te->d_name))
                for (i = 0; watched[i]; i++)
                    if (!strcmp(comm, watched[i]) && strlen(found[i]) + strlen(e->d_name) + 2 < sizeof found[i]) {
                        if (found[i][0]) strcat(found[i], "+");
                        strcat(found[i], e->d_name);
                        if (!strcmp(comm, "guard") && !guard_pid[0]) snprintf(guard_pid, guard_size, "%s", e->d_name);
                    }
            if (state != 'D') continue;
            snprintf(path, sizeof path, "%s/%s/task/%s/wchan", proc, e->d_name, te->d_name);
            if (read_file(path, wchan, sizeof wchan) <= 0) strcpy(wchan, "?");
            add("%s%s/%s:%s:%s", blocked++ ? "," : " D=", e->d_name, te->d_name, comm, wchan);
        }
        closedir(t);
    }
    closedir(d);
    if (!blocked) add(" D=none");
    add(" tasks=%d", tasks);
    pids[0] = 0;
    for (i = 0; watched[i]; i++)
        used += (size_t)snprintf(pids + used, used < pids_size ? pids_size - used : 0, " %s=%s",
                                 watched[i], found[i][0] ? found[i] : "-");
}

/* Appends kernel log records that arrived since the last call. */
static void sample_kmsg(void)
{
    static char buf[8192];
    static unsigned long lost;
    if (kmsg_fd < 0 && (kmsg_fd = open(kmsg_path, O_RDONLY | O_NONBLOCK)) < 0) return;
    for (;;) {
        ssize_t n = read(kmsg_fd, buf, sizeof buf - 1);
        char *rec, *next;
        if (n < 0 && errno == EPIPE) { lost++; add("K lost records (%lu)\n", lost); continue; }
        if (n <= 0) break;
        buf[n] = 0;
        for (rec = buf; rec && *rec; rec = next) {
            unsigned long long seq, usec;
            int prio, used = 0;
            char *msg, *end;
            if ((next = strchr(rec, '\n'))) *next++ = 0;
            if (rec[0] == ' ') continue;                    /* dictionary lines */
            if (sscanf(rec, "%d,%llu,%llu,%n", &prio, &seq, &usec, &used) < 3 || !(msg = strchr(rec, ';'))) continue;
            for (end = msg + 1; *end; end++) if ((unsigned char)*end < 0x20) *end = ' ';
            add("K %llu.%06llu %s\n", usec / 1000000, usec % 1000000, msg + 1);
            if (len > sizeof line - 1024) flush_line();
        }
    }
}

int main(int argc, char **argv)
{
    long period_ms = 2000, count = -1;
    char pids[1024], last_pids[1024] = "", guard_pid[16];
    struct timespec next;
    int i;
    for (i = 1; i < argc; i += 2) {
        const char *a = argv[i], *v = i + 1 < argc ? argv[i + 1] : NULL;
        if (!v) { fprintf(stderr, "e30_flight: %s needs a value\n", a); return 2; }
        if (!strcmp(a, "--out")) out_dir = v;
        else if (!strcmp(a, "--period-ms")) period_ms = strtol(v, NULL, 0);
        else if (!strcmp(a, "--card")) card = v;
        else if (!strcmp(a, "--proc")) proc = v;
        else if (!strcmp(a, "--kmsg")) kmsg_path = v;
        else if (!strcmp(a, "--devmem")) devmem_path = v;
        else if (!strcmp(a, "--count")) count = strtol(v, NULL, 0);
        else { fprintf(stderr, "e30_flight: unknown option %s\n", a); return 2; }
    }
    if (!out_dir || period_ms < 100) {
        fprintf(stderr, "usage: e30_flight --out DIR [--period-ms 2000] [--card PATH] [--proc DIR] [--kmsg PATH] [--devmem PATH] [--count N]\n");
        return 2;
    }
    signal(SIGTERM, on_signal);
    signal(SIGINT, on_signal);
    signal(SIGPIPE, SIG_IGN);
    stamp(); add(" start e30_flight pid=%d period_ms=%ld\n", (int)getpid(), period_ms);
    flush_line();
    clock_gettime(CLOCK_MONOTONIC, &next);
    while (!stopping && count != 0) {
        stamp();
        sample_system();
        sample_reserve();
        sample_tasks(pids, sizeof pids, guard_pid, sizeof guard_pid);
        sample_guard(guard_pid[0] ? guard_pid : NULL);
        if (write_errors) add(" write_errors=%lu", write_errors);
        add("\n");
        if (strcmp(pids, last_pids)) { stamp(); add(" pids%s\n", pids); strcpy(last_pids, pids); }
        sample_kmsg();
        flush_line();
        if (count > 0) count--;
        next.tv_sec += period_ms / 1000;
        next.tv_nsec += (period_ms % 1000) * 1000000;
        if (next.tv_nsec >= 1000000000) { next.tv_sec++; next.tv_nsec -= 1000000000; }
        { struct timespec now; clock_gettime(CLOCK_MONOTONIC, &now);
          if (now.tv_sec > next.tv_sec + 5) next = now; }       /* after a long stall, don't catch up */
        while (!stopping && count != 0 && clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &next, NULL) == EINTR) { }
    }
    stamp(); add(" stop\n");
    flush_line();
    return 0;
}
