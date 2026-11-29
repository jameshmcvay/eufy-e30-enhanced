/* Mac test for inapp/audio_pipe.c: runs the in-app pipeline itself against stand-ins for the
 * app's functions.      pipe_sim INPUT.s16 OUTPUT.eld
 *
 * Checks, and exits non-zero on the first failure:
 *   - nothing is pushed before pipe_init, or before the app's callback has supplied a handle
 *   - the mask handed back to the app is its own with only HomeKit's two bits removed
 *   - every push goes to the handle the app used, with mask 0x10040 and nothing else,
 *     a descriptor equal to the app's except for length, codec (AAC-ELD) and time (30 ms
 *     steps), and one 480-sample frame
 * The frames are written in eld_tool's format for eld_check to decode.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "aacenc_lib.h"

static FILE *in, *out;
static unsigned calls, pushes, fed_samples;
static char app_handle[8];
static unsigned char app_frame[0x68 + 56];           /* the callback's stack frame, descriptor at 0x68 */
static int allow_push;

#define FAIL(msg) do { fprintf(stderr, "pipe_sim: %s\n", msg); exit(1); } while (0)

struct sim_out { void *buf; int bytes; };
static int sim_get_frame(void *dev, void *o)
{
    struct sim_out *f = o;
    unsigned n = ++calls % 7 == 0 ? 1024 : 480;      /* the block size is not fixed */
    (void)dev;
    if (calls % 50 == 0) return -1;                  /* a capture call can fail */
    if (fread(f->buf, 2, n, in) != n) return -1;
    f->bytes = n * 2; fed_samples += n;
    return 0;
}
static unsigned sim_stream_module(void *arg) { (void)arg; return 0xfffffffdu; }
static int sim_sub_push(void *h, const void *data, void *desc, int unused, unsigned mask_lo, unsigned mask_hi)
{
    unsigned *d = desc, len = d[0];
    (void)unused;
    if (!allow_push) FAIL("pushed before the pipeline was ready");
    if (h != app_handle) FAIL("pushed with the wrong buffer handle");
    if (mask_lo != 0x10040u || mask_hi != 0) FAIL("push mask is not HomeKit's two buffers alone");
    static unsigned long long last_pts;
    unsigned long long pts = d[10] | (unsigned long long)d[11] << 32;
    if (!len || len > 1024 || d[2] != 0x80000007u) FAIL("frame is not labelled as AAC-ELD");
    if (memcmp(d + 1, app_frame + 0x68 + 4, 4) || memcmp(d + 3, app_frame + 0x68 + 12, 28) || memcmp(d + 12, app_frame + 0x68 + 48, 8))
        FAIL("descriptor differs from the app's beyond length, codec and time");
    if (pushes && pts != last_pts + 30) FAIL("frames are not 30 ms apart");
    last_pts = pts;
    fputc(len & 255, out); fputc(len >> 8, out); fwrite(data, 1, len, out);
    pushes++;
    return 0;
}

static int sim_get_frame_and_raw(void *dev, void *o, void *raw) { (void)raw; return sim_get_frame(dev, o); }
#define APP_GET_FRAME sim_get_frame
#define APP_GET_FRAME_AND_RAW sim_get_frame_and_raw
#define APP_STREAM_MODULE sim_stream_module
#define APP_SUB_PUSH sim_sub_push
#define APP_FDK(slot, type) (slot)
#define FDK_OPEN aacEncOpen
#define FDK_SET aacEncoder_SetParam
#define FDK_ENCODE aacEncEncode
#define FDK_CLOSE aacEncClose
#define FDK_INFO aacEncInfo
#include "../inapp/audio_pipe.c"

int main(int argc, char **argv)
{
    static short pcm[4096];
    struct ai_frame f;
    unsigned i, mask;
    in = argc > 2 ? fopen(argv[1], "rb") : NULL; out = argc > 2 ? fopen(argv[2], "wb") : NULL;
    if (!in || !out) { fprintf(stderr, "usage: pipe_sim INPUT.s16 OUTPUT.eld\n"); return 2; }
    for (i = 0; i < 56; i++) app_frame[0x68 + i] = (unsigned char)(0xa0 + i);

    for (i = 0; i < 5; i++) { f.buf = pcm; f.bytes = sizeof pcm; pipe_capture(NULL, &f); }      /* before init */
    if (pipe_init()) FAIL("pipe_init failed");
    fprintf(out, "ASC ");
    for (i = 0; i < encoder.asc_size; i++) fprintf(out, "%02X", encoder.asc[i]);
    fprintf(out, "\n");
    for (i = 0; i < 5; i++) { f.buf = pcm; f.bytes = sizeof pcm; pipe_capture(NULL, &f); }      /* no handle yet */
    { unsigned now_ms = 1000000 + fed_samples / 16; memcpy(app_frame + 0x68 + 40, &now_ms, 4); memset(app_frame + 0x68 + 44, 0, 4); }
    mask = pipe_sub_mask_c(NULL, app_frame, app_handle);
    if (mask != (0xfffffffdu & ~0x10040u)) FAIL("mask returned to the app is wrong");
    allow_push = 1;
    for (;;) {
        unsigned before = calls;
        f.buf = pcm; f.bytes = sizeof pcm;
        if ((calls & 1 ? pipe_capture(NULL, &f) : pipe_capture_raw(NULL, &f, NULL)) != 0 && feof(in)) break;
        if (calls != before + 1) FAIL("capture was not called exactly once");
        { unsigned now_ms = 1000000 + fed_samples / 16; memcpy(app_frame + 0x68 + 40, &now_ms, 4); memset(app_frame + 0x68 + 44, 0, 4); }
        mask = pipe_sub_mask_c(NULL, app_frame, app_handle);                                     /* the app's callback runs too, with its clock */
    }
    fprintf(stderr, "pipe_sim: %u capture calls, %u samples in, %u frames pushed (%u counted, %u failed)\n",
            calls, fed_samples, pushes, pushed, failed);
    if (pushes != pushed || failed || pushes < fed_samples / 480 - 12) FAIL("frame count is off");
    return 0;
}
