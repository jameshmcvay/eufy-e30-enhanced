/* RTP time for a frame of live view: the frames' own spacing, held near the send clock.
 * Shared by the direct route (hk3tx.c) and the WebRTC route (webrtc.c). */
#ifndef HK3_STAMPS_H
#define HK3_STAMPS_H
#include <stdint.h>
#include <stdlib.h>
#include <unistd.h>

#define STAMP_AHEAD 2700                /* 30 ms: a replayed start is squeezed up to the clock */
#define STAMP_BEHIND 45000              /* 500 ms: a key frame's slow send does not stretch the gap after it */
#define STAMP_OLD "/tmp/hk3-stamps-old" /* trial switch for new sessions: stamp as v1.2 did */

static inline int stamps_old(void)
{
    const char *f = getenv("HK3_STAMPS_OLD_FILE");
    return !access(f ? f : STAMP_OLD, F_OK);
}

/* last and wall are the RTP time of the frame before and of the clock now, pts is in ms. */
static inline uint32_t stamp_next(uint32_t last, uint64_t last_pts, uint64_t pts, uint32_t wall, uint32_t ahead, uint32_t behind)
{
    uint32_t ts = pts > last_pts && pts - last_pts <= 1000 ? last + (uint32_t)((pts - last_pts) * 90) : wall;
    if ((int32_t)(ts - wall) > (int32_t)ahead) ts = wall + ahead;
    if ((int32_t)(wall - ts) > (int32_t)behind) ts = wall - behind;
    if ((int32_t)(ts - last) <= 0) ts = last + 1;
    return ts;
}

/* What a viewer's receiver reports and feedback say, for the logs. */
struct viewer_reports { unsigned rr, lost_worst, lost_total, jitter_ms, nack_packets, nacks, pli, fir, ask_kbit, ask_kbit_min; };

/* One decrypted RTCP compound packet. clock is the stream's RTP rate, for the jitter. */
static inline void viewer_rtcp(struct viewer_reports *v, const uint8_t *b, uint32_t len, uint32_t clock)
{
    for (uint32_t i = 0; i + 4 <= len; ) {
        uint32_t end = i + 4 * (((uint32_t)b[i + 2] << 8 | b[i + 3]) + 1), fmt = b[i] & 31, pt = b[i + 1];
        if (end > len) break;
        if (pt == 200 || pt == 201) {                                       /* report blocks, after a sender report's own 20 bytes */
            if (pt == 201) v->rr++;
            for (uint32_t k = i + (pt == 200 ? 28 : 8), n = 0; n < fmt && k + 24 <= end; n++, k += 24) {
                unsigned pct = (b[k + 4] * 100u + 128) / 256;
                if (pct > v->lost_worst) v->lost_worst = pct;
                v->lost_total = (uint32_t)b[k + 5] << 16 | (uint32_t)b[k + 6] << 8 | b[k + 7];
                v->jitter_ms = ((uint32_t)b[k + 12] << 24 | (uint32_t)b[k + 13] << 16 | (uint32_t)b[k + 14] << 8 | b[k + 15]) / (clock / 1000);
            }
        } else if (pt == 205 && fmt == 1) {                                 /* NACK: a packet and a mask of the 16 after it */
            for (uint32_t k = i + 12; k + 4 <= end; k += 4) {
                v->nacks++; v->nack_packets += 1 + (unsigned)__builtin_popcount((unsigned)(b[k + 2] << 8 | b[k + 3]));
            }
        } else if (pt == 205 && fmt == 3) {                                 /* TMMBR: the most the viewer wants sent */
            for (uint32_t k = i + 12; k + 8 <= end; k += 8) {
                uint32_t exp = b[k + 4] >> 2, mant = ((uint32_t)b[k + 4] & 3) << 15 | (uint32_t)b[k + 5] << 7 | b[k + 6] >> 1;
                uint64_t bits = (uint64_t)mant << exp;
                v->ask_kbit = bits / 1000 > 0xffffffffu ? 0xffffffffu : (unsigned)(bits / 1000);
                if (!v->ask_kbit_min || v->ask_kbit < v->ask_kbit_min) v->ask_kbit_min = v->ask_kbit;
            }
        } else if (pt == 206 && (fmt == 1 || fmt == 4)) { if (fmt == 1) v->pli++; else v->fir++; }
        i = end;
    }
}
#endif
