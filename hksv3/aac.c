/* aac.c: see aac.h. With hk3fdk, each call is one request and one answer over a stream socket pair
 * (hk3fdk.c has the form), waited for up to 200 ms, or 3 s for the first after a start. If hk3fdk
 * does not answer or has gone, it is ended and started again at the next open, at most every two
 * seconds; handles from before then count for nothing. hk3fdk ends by itself when hk3tx does. */
#include "aac.h"

#ifndef HK3_FDK_HELPER
int aac_valid(int h) { return h >= 0; }
int aac_open(int kind, int *frame) { return fdk_open(kind, frame); }
int aac_decode(int h, const uint8_t *au, unsigned n, int16_t *pcm, int cap) { return fdk_decode(h, au, n, pcm, cap); }
int aac_encode(int h, const int16_t *pcm, int samples, uint8_t *out, int cap) { return fdk_encode(h, pcm, samples, out, cap); }
void aac_close(int h) { fdk_close(h); }
void aac_helper(const char *path) { (void)path; }
int aac_by_helper(void) { return 0; }
#else
#include <poll.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include "media_clock.h"
#include <sys/wait.h>
#include <unistd.h>

#define WAIT_MS 200
#define START_MS 3000
#define AGAIN_US 2000000
#define BODY (2 + 2 * AAC_FRAME_MAX)
static char helper[256] = "/system/e30/hk3/hk3fdk";
static int fd = -1, generation, fresh;
static pid_t pid;
static uint64_t tried_us;
static union { uint8_t b[2 + BODY + 16]; uint32_t align; } out, in;
#define REQ (out.b + 2)                 /* a request and an answer, after their two bytes of length */
#define ANS (in.b + 2)

void aac_helper(const char *path) { if (path && strlen(path) < sizeof helper) strcpy(helper, path); }
int aac_by_helper(void) { return 1; }

static void end(void)
{
    if (fd >= 0) close(fd);
    fd = -1;
    if (pid > 0) { kill(pid, SIGKILL); waitpid(pid, 0, 0); }
    pid = 0;
}

static int begin(void)
{
    uint64_t now = now_us();
    if (fd >= 0) return 0;
    if (tried_us && now - tried_us < AGAIN_US) return -1;
    tried_us = now;
    int sv[2];
    if (access(helper, X_OK) || socketpair(AF_UNIX, SOCK_STREAM, 0, sv)) return -1;
    if ((pid = fork()) < 0) { close(sv[0]); close(sv[1]); pid = 0; return -1; }
    if (!pid) {
        if (sv[1] != 3 && dup2(sv[1], 3) != 3) _exit(126);
        for (int i = 4; i < 256; i++) close(i);                  /* hk3tx's sockets are not the helper's */
        setenv("LD_LIBRARY_PATH", "/system/lib", 0);
        setpriority(PRIO_PROCESS, 0, 0);                         /* the sender's raised priority is not the encoder's */
        execl(helper, "hk3fdk", "3", (char *)0);
        _exit(127);
    }
    close(sv[1]);
    fd = sv[0]; generation = (generation + 1) & 0x7fff; fresh = 1;
    signal(SIGPIPE, SIG_IGN);
    return 0;
}

/* Reads n bytes of the answer within the time left; 0 when they came */
static int take(uint8_t *p, size_t n, int ms)
{
    while (n) {
        struct pollfd q = { fd, POLLIN, 0 };
        if (poll(&q, 1, ms) != 1) return -1;
        ssize_t k = recv(fd, p, n, 0);
        if (k <= 0) return -1;
        p += k; n -= (size_t)k;
    }
    return 0;
}

/* One request of n bytes at REQ; the answer's length at ANS, or -1 */
static long ask(size_t n)
{
    if (fd < 0 || n > BODY) return -1;
    int ms = fresh ? START_MS : WAIT_MS;
    fresh = 0;
    out.b[0] = (uint8_t)n; out.b[1] = (uint8_t)(n >> 8);
    if (send(fd, out.b, 2 + n, 0) != (ssize_t)(2 + n) || take(in.b, 2, ms)) { end(); return -1; }
    size_t r = in.b[0] | (size_t)in.b[1] << 8;
    if (r < 2 || r > BODY || take(ANS, r, WAIT_MS)) { end(); return -1; }
    return (long)r;
}

int aac_valid(int h) { return h >= 0 && fd >= 0 && h >> 8 == generation; }

int aac_open(int kind, int *frame)
{
    if (begin()) return -1;
    REQ[0] = 'O'; REQ[1] = (uint8_t)kind;
    if (ask(2) != 4 || ANS[0]) return -1;
    if (frame) *frame = ANS[2] | ANS[3] << 8;
    return generation << 8 | ANS[1];
}

int aac_decode(int h, const uint8_t *au, unsigned n, int16_t *pcm, int cap)
{
    if (!aac_valid(h) || !n || n > AAC_UNIT_MAX) return -1;
    REQ[0] = 'D'; REQ[1] = (uint8_t)h; memcpy(REQ + 2, au, n);
    long r = ask(2 + n);
    if (r < 2 || ANS[0] || (r - 2) / 2 > cap) return -1;
    memcpy(pcm, ANS + 2, (size_t)(r - 2));
    return (int)((r - 2) / 2);
}

int aac_encode(int h, const int16_t *pcm, int samples, uint8_t *to, int cap)
{
    if (!aac_valid(h) || samples <= 0 || samples > AAC_FRAME_MAX) return -1;
    REQ[0] = 'E'; REQ[1] = (uint8_t)h; memcpy(REQ + 2, pcm, (size_t)samples * 2);
    long r = ask(2 + (size_t)samples * 2);
    if (r < 2 || ANS[0] || r - 2 > cap) return -1;
    memcpy(to, ANS + 2, (size_t)(r - 2));
    return (int)(r - 2);
}

void aac_close(int h)
{
    if (!aac_valid(h)) return;
    REQ[0] = 'C'; REQ[1] = (uint8_t)h;
    ask(2);
}
#endif
