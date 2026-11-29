/* Mac test for the in-app audio tap: runs inapp/audio_tap.c itself against a stand-in
 * capture function and a file-backed buffer, in real time.
 *     tap_sim INPUT.s16 RING.bin [block-samples]
 * Every 50th capture call fails, as a real one can, and must leave the buffer alone.
 */
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

static FILE *in;
static unsigned block = 480, calls;
static unsigned char *ring_slot;

struct fake_out { void *buf; int bytes; };
static int fake_get_frame(void *dev, void *o)
{
    struct fake_out *out = o;
    (void)dev;
    if (++calls % 50 == 0) return -1;
    if (fread(out->buf, 2, block, in) != block) { rewind(in); if (fread(out->buf, 2, block, in) != block) return -1; }
    out->bytes = block * 2;
    return 0;
}

#define APP_GET_FRAME fake_get_frame
#define APP_MEMCPY memcpy
#define RING_SLOT (&ring_slot)
#include "../inapp/audio_tap.c"

int main(int argc, char **argv)
{
    uint32_t size = 262144, total = PCM_RING_DATA_OFF + size;
    int fd = argc > 2 ? open(argv[2], O_RDWR | O_CREAT | O_TRUNC, 0600) : -1;
    static int16_t pcm[4096];
    struct ai_frame out;
    struct timespec start, now;
    uint64_t blocks = 0;
    uint8_t *ring;
    in = argc > 2 ? fopen(argv[1], "rb") : NULL;
    if (argc > 3) block = atoi(argv[3]);
    if (!in || fd < 0 || block > 4096 || ftruncate(fd, total)) { fprintf(stderr, "usage: tap_sim INPUT.s16 RING.bin [block]\n"); return 2; }
    ring = mmap(NULL, total, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (ring == MAP_FAILED) return 1;
    pcm_ring_format(ring, size);
    clock_gettime(CLOCK_MONOTONIC, &start);
    for (;;) {
        uint32_t before = ((uint32_t *)ring)[0];
        int r;
        out.buf = pcm; out.bytes = sizeof pcm;
        ring_slot = calls < 20 ? NULL : ring;       /* the first calls run before the buffer is attached */
        r = e30_audio_tap(NULL, &out);
        if ((r != 0 || !ring_slot) && ((uint32_t *)ring)[0] != before) { fprintf(stderr, "tap wrote on a failed call\n"); return 1; }
        if (r != 0) continue;
        /* Keep to the sample clock: block N is due N blocks after the start, however long sleeps take. */
        blocks++;
        for (;;) {
            int64_t due = (int64_t)(blocks * block) * 1000000000LL / PCM_RING_RATE, late;
            clock_gettime(CLOCK_MONOTONIC, &now);
            late = (now.tv_sec - start.tv_sec) * 1000000000LL + (now.tv_nsec - start.tv_nsec) - due;
            if (late >= 0) break;
            usleep((useconds_t)(-late / 1000 > 2000 ? 2000 : -late / 1000 + 1));
        }
    }
}
