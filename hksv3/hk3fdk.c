/* hk3fdk FD: hk3tx's AAC work, done with the FDK-AAC library the camera already has
 * (/system/lib/libfdk-aac.so), so that hk3tx need not carry one. hk3tx starts it with one end of a
 * stream socket pair as descriptor FD (aac.c). A request is two bytes of length (low first) and
 * then that many bytes, and gets one answer in the same form:
 *   'O' kind             -> status, handle, an encoder's frame in samples (2 bytes, low first)
 *   'D' handle, a unit   -> status, 0, the samples (16-bit, as the machine has them)
 *   'E' handle, samples  -> status, 0, the unit (nothing while the encoder primes)
 *   'C' handle           -> status, 0
 * status 0 is success. It ends when hk3tx's end closes. On the camera it is linked against the
 * camera's uClibc with a start of its own (hk3fdk_start.S); the Mac's tests link it as any program. */
#include "fdkcore.h"

long recv(int fd, void *buf, unsigned long n, int flags);
long send(int fd, const void *buf, unsigned long n, int flags);
void _exit(int status);

#define BODY (2 + 2 * AAC_FRAME_MAX)
static union { uint8_t b[2 + BODY + 16]; uint32_t align; } m, r;

static void all(int fd, uint8_t *p, long n, int out)
{
    while (n > 0) {
        long k = out ? send(fd, p, (unsigned long)n, 0) : recv(fd, p, (unsigned long)n, 0);
        if (k <= 0) _exit(0);
        p += k; n -= k;
    }
}

int main(int argc, char **argv)
{
    int fd = argc > 1 && argv[1][0] >= '0' && argv[1][0] <= '9' ? argv[1][0] - '0' : 3;
    for (;;) {
        all(fd, m.b, 2, 0);
        long n = m.b[0] | m.b[1] << 8, rn = 2;
        if (n < 2 || n > BODY) _exit(1);
        all(fd, m.b + 2, n, 0);
        uint8_t *q = m.b + 2, *a = r.b + 2;                       /* the request and the answer, after their lengths */
        a[0] = 1; a[1] = 0;
        if (q[0] == 'O' && n == 2) {
            int frame = 0, h = fdk_open(q[1], &frame);
            a[0] = h < 0; a[1] = (uint8_t)h; a[2] = (uint8_t)frame; a[3] = (uint8_t)(frame >> 8); rn = 4;
        } else if (q[0] == 'D' && n > 2) {
            int s = fdk_decode(q[1], q + 2, (unsigned)(n - 2), (int16_t *)(a + 2), AAC_FRAME_MAX);
            if (s >= 0) { a[0] = 0; rn = 2 + 2 * s; }
        } else if (q[0] == 'E' && n > 2 && !(n & 1)) {
            int b = fdk_encode(q[1], (const int16_t *)(q + 2), (int)((n - 2) / 2), a + 2, AAC_UNIT_MAX);
            if (b >= 0) { a[0] = 0; rn = 2 + b; }
        } else if (q[0] == 'C' && n == 2) { fdk_close(q[1]); a[0] = 0; }
        r.b[0] = (uint8_t)rn; r.b[1] = (uint8_t)(rn >> 8);
        all(fd, r.b, 2 + rn, 1);
    }
}
