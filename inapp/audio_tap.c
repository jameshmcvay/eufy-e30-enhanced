/* Wrapper for the E30's audio capture function, to copy each block of raw samples out.
 *
 * baize_eufy 1.2.2.2 calls capture through a pointer at 0x9b21fc, which holds
 * HAL_IMP_AI_GetFrame (0x6b01fc). Pointing that at this function leaves capture
 * unchanged and adds one copy into a shared file mapping whose address the
 * loader stores at 0xb72f00.
 *
 * One function, no globals, no relative calls: the compiled bytes run from any
 * address. Calls into the app use its fixed addresses. Never run on a camera yet.
 */
#include <stdint.h>

/* tools/tap_sim.c defines these three itself to run the same function on the Mac. */
#ifndef APP_GET_FRAME
#define APP_GET_FRAME ((int (*)(void *, void *))0x006b01fcu)
#define APP_MEMCPY ((void *(*)(void *, const void *, uint32_t))0x0099b070u)
#define RING_SLOT ((uint8_t *volatile *)0x00b72f00u)
#endif
#define PCM_RING_COPY(d, s, n) APP_MEMCPY((d), (s), (n))
#include "pcm_ring.h"

/* What HAL_IMP_AI_GetFrame fills: buffer, then capacity in and byte count out (0x6b040c). */
struct ai_frame { void *buf; int32_t bytes; };

int e30_audio_tap(void *dev, struct ai_frame *out)
{
    int r = APP_GET_FRAME(dev, out);
    uint8_t *ring = *RING_SLOT;
    if (r == 0 && ring && out && out->buf && out->bytes > 0 && out->bytes <= 8192)
        pcm_ring_put(ring, out->buf, (uint32_t)out->bytes);
    return r;
}
