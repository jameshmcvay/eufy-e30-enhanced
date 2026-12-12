/* Fragmented MP4 for HomeKit's newer recording path: HEVC as 'hvc1' (parameter sets in hvcC, none
 * in band) and AAC as 'mp4a', both tracks in one moof per fragment, a 'prft' box before each moof.
 * No B-frames (the E30's encoder sends I and P only), so no composition offsets. No allocation: the
 * caller passes the output buffer. fmp4.c implements it; hksv3/test_fmp4.c checks it against ffmpeg. */
#ifndef HK3_FMP4_H
#define HK3_FMP4_H
#include <stdint.h>
#include <string.h>

#define FMP4_VIDEO_TIMESCALE 90000

struct fmp4 {
    uint8_t hvcc[512];
    uint32_t hvcc_len, width, height;
    uint8_t asc[8];
    uint32_t asc_len, audio_rate, channels;
    uint32_t seq;
    uint64_t video_time, audio_time;   /* decode time of the next sample, in each track's timescale */
};

/* one sample: a video access unit in Annex B, or one raw AAC frame */
struct fmp4_sample { const uint8_t *data; uint32_t len, duration; int sync; };

/* hvcC from one VPS, SPS and PPS (NAL units without start codes), picture size from the SPS; 0 or -1 */
int fmp4_video(struct fmp4 *m, const uint8_t *vps, uint32_t vn, const uint8_t *sps, uint32_t sn,
               const uint8_t *pps, uint32_t pn);
/* AudioSpecificConfig from an ADTS header; returns the header length, or -1 */
int fmp4_adts(struct fmp4 *m, const uint8_t *b, uint32_t n);
/* ftyp and moov; returns the length, or 0 if out is too small */
uint32_t fmp4_init(const struct fmp4 *m, uint8_t *out, uint32_t cap);
/* An AudioSpecificConfig given as is (AAC-ELD has no ADTS header to read it from) */
void fmp4_audio(struct fmp4 *m, const uint8_t *asc, uint32_t n, uint32_t rate, uint32_t channels);
/* prft, moof and the mdat header for samples starting at a sync sample; ntp is the first video
 * sample's wall clock. The caller writes the samples after it: each video sample as
 * fmp4_video_payload gives it, then the audio samples as they are. Returns the length, or 0. */
uint32_t fmp4_fragment_head(struct fmp4 *m, const struct fmp4_sample *v, int nv, const struct fmp4_sample *a,
                            int na, uint64_t ntp, uint8_t *out, uint32_t cap);
/* One video sample as it goes in the mdat, passed to emit piece by piece; returns its size */
uint32_t fmp4_video_payload(const struct fmp4_sample *s, void (*emit)(void *ctx, const uint8_t *p, uint32_t n), void *ctx);
/* The whole fragment, head and samples, into out. Returns the length, or 0 if out is too small. */
uint32_t fmp4_fragment(struct fmp4 *m, const struct fmp4_sample *v, int nv, const struct fmp4_sample *a,
                       int na, uint64_t ntp, uint8_t *out, uint32_t cap);
#endif
