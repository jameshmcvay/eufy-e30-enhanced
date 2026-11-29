/* Writer for a buffer in the vendor stream-buffer layout, holding raw 16 kHz mono samples.
 *
 * Layout: 32-byte header, 1000 index entries of 56 bytes, 16 spare bytes, then
 * the data ring (a power of two). Header word 0 is the write offset and word 4
 * the ring size; words 2 and 3 are used here for the next index and the sample
 * count. rtsp/e30_rtspd.c reads it with --pcm-file or --pcm-key.
 *
 * Header-only and call-free apart from PCM_RING_COPY, so the same code runs in
 * the camera's main app (inapp/audio_tap.c) and in the Mac test (tools/tap_sim.c).
 */
#ifndef E30_PCM_RING_H
#define E30_PCM_RING_H
#include <stdint.h>

#define PCM_RING_ENTRIES 1000u
#define PCM_RING_ENTRY 56u
#define PCM_RING_DATA_OFF (32u + PCM_RING_ENTRIES * PCM_RING_ENTRY + 16u)
#define PCM_RING_TYPE 0x80000010u
#define PCM_RING_RATE 16000u

/* A file or segment of PCM_RING_DATA_OFF + size bytes, zero-filled; size is a power of two. */
static inline void pcm_ring_format(uint8_t *base, uint32_t size)
{
    ((uint32_t *)base)[4] = size;
}

static inline void pcm_ring_put(uint8_t *base, const void *pcm, uint32_t bytes)
{
    uint32_t *h = (uint32_t *)base;
    uint32_t size = h[4], head = h[0], idx = h[2], samples = h[3];
    uint32_t first = size - head < bytes ? size - head : bytes;
    uint32_t *e = (uint32_t *)(base + 32 + idx * PCM_RING_ENTRY);
    if (!size || (size & (size - 1)) || bytes > size / 4 || idx >= PCM_RING_ENTRIES) return;
    PCM_RING_COPY(base + PCM_RING_DATA_OFF + head, pcm, first);
    if (bytes > first) PCM_RING_COPY(base + PCM_RING_DATA_OFF, (const uint8_t *)pcm + first, bytes - first);
    e[0] = bytes; e[1] = head; e[2] = PCM_RING_TYPE; e[3] = 0;
    e[4] = PCM_RING_RATE; e[5] = e[6] = e[7] = 0;
    e[8] = samples; e[9] = 0;                       /* sequence: samples before this block */
    e[10] = samples >> 4; e[11] = 0;                /* milliseconds at 16 kHz */
    e[12] = e[13] = 0;
    h[2] = idx + 1 == PCM_RING_ENTRIES ? 0 : idx + 1;
    h[3] = samples + bytes / 2;
    h[0] = (head + bytes) & (size - 1);             /* last: readers treat this as "entry complete" */
}
#endif
