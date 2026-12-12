/* sound.c: the camera's own sound for the hub route. The hub takes only Opus; the camera app makes
 * AAC-ELD (HomeKit's live buffer, 480 samples a frame at 16 kHz, the configuration f8f03000 that
 * the recordings carry). Each frame is decoded with FDK-AAC (aac.c) and the PCM encoded with
 * libopus in 20 ms packets at 24 kbit/s. */
#include "sound.h"
#include <opus.h>
#include <string.h>
#include "aac.h"

#define RATE 16000
#define PACKET 320                      /* 20 ms */
#define BITRATE 24000

static int dec = -1;
static OpusEncoder *enc;
static int16_t pcm[PACKET + AAC_FRAME_MAX];
static int have;
static struct sound_stats st;

void sound_close(void)
{
    if (dec >= 0) aac_close(dec);
    if (enc) opus_encoder_destroy(enc);
    dec = -1; enc = 0; have = 0;
}

int sound_open(int voip, int complexity)
{
    int err = 0;
    sound_close();
    memset(&st, 0, sizeof st);
#ifdef SOUND_NO_SPEECH                  /* a build without Opus's speech encoder (opus_nosilk.c) */
    if (voip) return -1;
#endif
    if ((dec = aac_open(AAC_DEC_SOUND, 0)) < 0 || !(enc = opus_encoder_create(RATE, 1, voip ? OPUS_APPLICATION_VOIP : OPUS_APPLICATION_AUDIO, &err))) { sound_close(); return -1; }
    opus_encoder_ctl(enc, OPUS_SET_BITRATE(BITRATE));
    opus_encoder_ctl(enc, OPUS_SET_COMPLEXITY(complexity));
    if (!voip) opus_encoder_ctl(enc, OPUS_SET_SIGNAL(OPUS_SIGNAL_MUSIC));   /* the general coder, whatever the rate */
    return 0;
}

void sound_eld(const uint8_t *au, size_t n, sound_out_fn out)
{
    if (!enc || !n) return;
    if (!aac_valid(dec)) {
        have = 0;
        if ((dec = aac_open(AAC_DEC_SOUND, 0)) < 0) return;
    }
    st.in++;
    int got = aac_decode(dec, au, (unsigned)n, pcm + have, AAC_FRAME_MAX);
    if (got <= 0) { st.bad++; return; }
    for (int i = 0; i < got; i++) {
        int v = pcm[have + i]; st.sum2 += (double)v * v;
        if (v < 0) v = -v;
        if (v > st.peak) st.peak = v;
    }
    st.samples += (unsigned long)got; have += got;
    int used = 0;
    for (; have - used >= PACKET; used += PACKET) {
        unsigned char pkt[400];
        int k = opus_encode(enc, pcm + used, PACKET, pkt, sizeof pkt);
        if (k <= 0) continue;
        st.out++; st.bytes += (unsigned long)k;
        if (out) out(pkt, (size_t)k);
    }
    have -= used;
    memmove(pcm, pcm + used, (size_t)have * sizeof pcm[0]);
}

const struct sound_stats *sound_stats(void) { return &st; }
