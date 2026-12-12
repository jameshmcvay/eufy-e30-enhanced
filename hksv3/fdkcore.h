/* The AAC work, through FDK-AAC's own interface (fdkcore.c). Linked into hk3tx with a libfdk of our
 * own, or into hk3fdk, which runs beside hk3tx with the library the camera already has. */
#ifndef HK3_FDKCORE_H
#define HK3_FDKCORE_H
#include <stdint.h>

/* What a handle is for: the camera's own sound (AAC-ELD, f8f03000), a phone's voice on the direct
 * route (AAC-ELD with LD-SBR, as the app's stock talk decoder is opened), and the two things the
 * app's talk decoder can be set to take */
enum { AAC_DEC_SOUND, AAC_DEC_VOICE, AAC_ENC_LC, AAC_ENC_ELD, AAC_KINDS };
#define AAC_HANDLES 8
#define AAC_FRAME_MAX 2048              /* samples */
#define AAC_UNIT_MAX 1024               /* bytes; the app takes no bigger talk frame */

int fdk_open(int kind, int *frame);     /* a handle from 0 and, for an encoder, its frame in samples; -1 */
int fdk_decode(int h, const uint8_t *au, unsigned n, int16_t *pcm, int cap);          /* samples (16 kHz mono), or -1 */
int fdk_encode(int h, const int16_t *pcm, int samples, uint8_t *out, int cap);        /* bytes, 0 while it primes, or -1 */
void fdk_close(int h);
#endif
