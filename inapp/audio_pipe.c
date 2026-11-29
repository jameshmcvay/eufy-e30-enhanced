/* In-app audio pipeline for baize_eufy 1.2.2.2: AAC-LC is the app's own encoder for the
 * recorder and RTSP buffers, and HomeKit's two buffers get AAC-ELD made here.
 *
 * Loaded at PIPE_BASE (see audio_pipe.ld). Three entry points, reached through
 * the vector table in audio_pipe_entry.S:
 *
 *   pipe_init        once: opens the ELD encoder through the app's own FDK-AAC pointers
 *   pipe_capture     installed at 0x9b21fc in place of HAL_IMP_AI_GetFrame: captures as
 *                    before, then encodes each 480 samples and pushes the frame to the
 *                    HomeKit's two buffers only (module mask 0x10040)
 *   pipe_capture_raw the same for HAL_IMP_AI_GetFrameAndRaw at 0x9b2200, which is the
 *                    one the app was seen to use
 *   pipe_sub_mask    called instead of Baize_StrategyCommonGetDmcStreamModule at 0x46e2fc,
 *                    inside _audio_mgr_aac_callback: returns the app's mask without
 *                    0x10040, so its own audio no longer reaches HomeKit's buffers, and
 *                    keeps a copy of the frame descriptor and buffer handle it is using
 *
 * tools/pipe_sim.c builds this file natively with stand-ins for the APP_ macros.
 * Never run on a camera.
 */
#include <stdint.h>
#include "../audio/eld.h"

#ifndef APP_GET_FRAME
#define APP_GET_FRAME ((int (*)(void *, void *))0x006b01fcu)
#define APP_GET_FRAME_AND_RAW ((int (*)(void *, void *, void *))0x006b0724u)
#define APP_STREAM_MODULE ((uint32_t (*)(void *))0x00476accu)
#define APP_SUB_PUSH ((int (*)(void *, const void *, void *, int, uint32_t, uint32_t))0x0099b0e0u)
/* The app loads libfdk-aac itself and keeps the entry points in these variables. */
#define APP_FDK(slot, type) (*(type *)(uintptr_t)(slot))
#define FDK_OPEN 0x009bc814u
#define FDK_SET 0x009bc820u
#define FDK_ENCODE 0x009bc828u
#define FDK_CLOSE 0x009bc82cu
#define FDK_INFO 0x009bc838u
#endif

/* HomeKit's two buffers: live view (0x10000) and Secure Video (0x40). Both want AAC-ELD: clips
 * recorded while only live view had it were silent (24 November 2026). */
#define LIVE_MODULE 0x10040u
#define ELD_TYPE 0x80000007u                /* index type of AAC-ELD audio; the app's AAC-LC is 0x80000000 */
#define DESC_BYTES 56                       /* what the callback builds at sp+0x68 */
#define DESC_OFFSET 0x68

struct ai_frame { void *buf; int32_t bytes; };

static struct eld encoder;
static struct eld_api api;
static int ready;
static int16_t pending[ELD_BLOCK + 4096];
static uint32_t pending_count;
static uint32_t desc[DESC_BYTES / 4];
static void *volatile handle;               /* the stream-buffer handle the callback pushes with */
static uint32_t pushed, failed;             /* counters, readable from outside through /proc/PID/mem */
static uint64_t eld_pts;                    /* our own timeline: 30 ms a frame, tied to the app's clock */

int pipe_init(void)
{
    if (ready) return 0;
    api.open = APP_FDK(FDK_OPEN, __typeof__(aacEncOpen) *);
    api.close = APP_FDK(FDK_CLOSE, __typeof__(aacEncClose) *);
    api.set = APP_FDK(FDK_SET, __typeof__(aacEncoder_SetParam) *);
    api.encode = APP_FDK(FDK_ENCODE, __typeof__(aacEncEncode) *);
    api.info = APP_FDK(FDK_INFO, __typeof__(aacEncInfo) *);
    if (!api.open || !api.close || !api.set || !api.encode || !api.info) return -1;
    if (eld_init(&encoder, &api, 16000, 64000)) return -2;
    ready = 1;
    return 0;
}

uint32_t pipe_sub_mask_c(void *arg, const uint8_t *caller_sp, void *stream_handle)
{
    const uint32_t *src = (const uint32_t *)(caller_sp + DESC_OFFSET);
    unsigned i;
    for (i = 0; i < DESC_BYTES / 4; i++) desc[i] = src[i];
    handle = stream_handle;
    return APP_STREAM_MODULE(arg) & ~LIVE_MODULE;
}

static uint32_t captures;                    /* calls that delivered samples, for checking from outside */

static int feed(int r, struct ai_frame *out);

int pipe_capture(void *dev, struct ai_frame *out)
{
    return feed(APP_GET_FRAME(dev, out), out);
}

int pipe_capture_raw(void *dev, struct ai_frame *out, void *raw)
{
    return feed(APP_GET_FRAME_AND_RAW(dev, out, raw), out);
}

static int feed(int r, struct ai_frame *out)
{
    uint32_t n, i;
    if (r != 0 || !ready || !out || !out->buf || out->bytes <= 0 || out->bytes > 8192) return r;
    captures++;
    n = (uint32_t)out->bytes / 2;
    for (i = 0; i < n; i++) pending[pending_count + i] = ((const int16_t *)out->buf)[i];
    pending_count += n;
    while (pending_count >= ELD_BLOCK) {
        const unsigned char *data;
        unsigned bytes;
        void *h = handle;
        if (eld_encode(&encoder, pending, &data, &bytes)) failed++;
        else if (bytes && h) {
            uint32_t d[DESC_BYTES / 4];
            uint64_t app_pts;
            for (i = 0; i < DESC_BYTES / 4; i++) d[i] = desc[i];
            /* The copy describes the app's last AAC-LC frame. Ours differs in length (word 0),
             * codec (word 2) and time (words 10 and 11, milliseconds). */
            app_pts = d[10] | (uint64_t)d[11] << 32;
            if (eld_pts + 500 < app_pts || eld_pts > app_pts + 500) eld_pts = app_pts;
            d[0] = bytes; d[2] = ELD_TYPE;
            d[10] = (uint32_t)eld_pts; d[11] = (uint32_t)(eld_pts >> 32);
            eld_pts += ELD_BLOCK * 1000 / 16000;
            if (APP_SUB_PUSH(h, data, d, 0, LIVE_MODULE, 0)) failed++; else pushed++;
        }
        pending_count -= ELD_BLOCK;
        for (i = 0; i < pending_count; i++) pending[i] = pending[i + ELD_BLOCK];
    }
    return r;
}
