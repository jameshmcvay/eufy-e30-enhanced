/* The camera's own sound for the hub route (sound.c): the app's AAC-ELD frames as Opus packets */
#ifndef HK3_SOUND_H
#define HK3_SOUND_H
#include <stddef.h>
#include <stdint.h>

typedef void (*sound_out_fn)(const uint8_t *opus, size_t n);
struct sound_stats { unsigned in, bad, out; unsigned long bytes, samples; double sum2; int peak; };

/* voip: 1 for Opus's speech coder, 0 for its general one; complexity 0 to 10. 0 when both codecs are ready. */
int sound_open(int voip, int complexity);
void sound_close(void);
/* One AAC-ELD frame of the app's (16 kHz mono, 480 samples); out gets each 20 ms Opus packet it completes */
void sound_eld(const uint8_t *au, size_t n, sound_out_fn out);
const struct sound_stats *sound_stats(void);
#endif
