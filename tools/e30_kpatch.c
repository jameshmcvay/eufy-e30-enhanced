/* One-byte change to the running kernel, in RAM: release the last high-atomic block instead of running out of memory.
 *
 *   e30_kpatch check|apply|revert [--devmem /dev/mem] [--proc /proc]
 *
 * Linux 4.4.94 as shipped on the E30. In __alloc_pages_nodemask, after direct
 * reclaim has freed pages and the allocation still fails, the kernel gives
 * reserved high-atomic blocks back, but skips a zone holding one block or
 * fewer:
 *     0x800ae044  lw    v0, 0xc(s7)        zone->nr_reserved_highatomic
 *     0x800ae048  sltiu v0, v0, 0x4001     <= one block of 16384 pages?
 *     0x800ae04c  beqz  v0, 0x800ae064     no: go and release one
 * With one block being 64 MB of a 124 MB camera, that last block starves
 * every ordinary allocation and the OOM killer runs with tens of MB free.
 * apply makes the immediate 0x0001, so only "nothing reserved" is skipped
 * (later kernels do the same before they kill anything). It refuses unless
 * /proc/version and the sixteen bytes around the instruction are the ones it
 * knows. Nothing is written to flash; a restart undoes it.
 */
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#ifdef __mips__
#include <sys/syscall.h>
#endif

#define SITE_PHYS  0x000ae040u              /* 0x800ae040 in kseg0 */
#define BYTE_AT    9                        /* high byte of the immediate, little-endian */
#define BUILD      "Linux version 4.4.94 "
#define BUILD_DATE "#1 SMP PREEMPT Mon Oct 13 11:24:14 CST 2025"

static const unsigned char original[16] = { 0x25, 0x38, 0x40, 0x00, 0x0c, 0x00, 0xe2, 0x8e,
                                            0x01, 0x40, 0x42, 0x2c, 0x05, 0x00, 0x40, 0x10 };

/* Writes the caches back and empties them on every core, so the kernel fetches the new instruction. */
static void flush_caches(void)
{
#ifdef __mips__
    size_t n = 1 << 20;
    char *buf = malloc(n);
    if (!buf) return;
    memset(buf, 1, n);
    syscall(SYS_cacheflush, buf, n, 3);     /* BCACHE; a range this large empties both caches whole */
    free(buf);
#endif
}

int main(int argc, char **argv)
{
    const char *devmem = "/dev/mem", *proc = "/proc", *verb = argc > 1 ? argv[1] : "";
    unsigned char now[16], want;
    char path[256], version[512] = "";
    int i, fd, state;
    for (i = 2; i + 1 < argc; i += 2) {
        if (!strcmp(argv[i], "--devmem")) devmem = argv[i + 1];
        else if (!strcmp(argv[i], "--proc")) proc = argv[i + 1];
        else break;
    }
    if (i != argc || (strcmp(verb, "check") && strcmp(verb, "apply") && strcmp(verb, "revert"))) {
        fprintf(stderr, "usage: e30_kpatch check|apply|revert [--devmem PATH] [--proc DIR]\n");
        return 2;
    }
    snprintf(path, sizeof path, "%s/version", proc);
    if ((fd = open(path, O_RDONLY)) >= 0) { ssize_t n = read(fd, version, sizeof version - 1); if (n > 0) version[n] = 0; close(fd); }
    if (strncmp(version, BUILD, strlen(BUILD)) || !strstr(version, BUILD_DATE)) { fprintf(stderr, "e30_kpatch: not the kernel this was made for\n"); return 1; }
    if ((fd = open(devmem, strcmp(verb, "check") ? O_RDWR : O_RDONLY)) < 0) { perror(devmem); return 1; }
    if (pread(fd, now, sizeof now, SITE_PHYS) != (ssize_t)sizeof now) { perror("read"); return 1; }
    for (i = 0; i < 16; i++) if (i != BYTE_AT && now[i] != original[i]) break;
    state = i < 16 ? -1 : now[BYTE_AT] == original[BYTE_AT] ? 0 : now[BYTE_AT] == 0 ? 1 : -1;
    if (state < 0) {
        fprintf(stderr, "e30_kpatch: unexpected bytes at 0x800ae040:");
        for (i = 0; i < 16; i++) fprintf(stderr, " %02x", now[i]);
        fprintf(stderr, "\n");
        return 1;
    }
    if (!strcmp(verb, "check")) { printf("%s\n", state ? "patched" : "original"); return 0; }
    want = !strcmp(verb, "apply") ? 0x00 : original[BYTE_AT];
    if (now[BYTE_AT] == want) { printf("already %s\n", state ? "patched" : "original"); return 0; }
    if (pwrite(fd, &want, 1, SITE_PHYS + BYTE_AT) != 1) { perror("write"); return 1; }
    flush_caches();
    if (pread(fd, now, sizeof now, SITE_PHYS) != (ssize_t)sizeof now || now[BYTE_AT] != want) { fprintf(stderr, "e30_kpatch: the byte did not change\n"); return 1; }
    printf("%s: sltiu v0, v0, 0x%02x01 at 0x800ae048\n", want ? "reverted" : "applied", want);
    return 0;
}
