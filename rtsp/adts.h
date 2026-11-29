/* The app's AAC-LC as raw frames. Its buffer entries of type 0x80000000 are pieces of
 * an ADTS stream that need not line up with frames, so they are joined and split
 * again here. Shared by e30_rec.c and e30_rtspd.c.
 */
#ifndef E30_ADTS_H
#define E30_ADTS_H
#include <stdint.h>
#include <string.h>

struct adts {
    uint8_t buf[8192];
    uint32_t len;
    uint64_t anchor_ms, frames;                     /* frame N is at anchor_ms + N frame lengths */
    int anchored;
    unsigned rate, channels, skipped;               /* skipped: bytes thrown away while looking for a header */
};

static const unsigned adts_rates[16] = { 96000, 88200, 64000, 48000, 44100, 32000, 24000, 22050, 16000, 12000, 11025, 8000, 7350 };

static uint64_t adts_pts(const struct adts *a) { return a->anchor_ms + (a->rate ? a->frames * 1024000 / a->rate : a->frames * 64); }

static void adts_reset(struct adts *a) { a->len = 0; a->anchored = 0; }

static void adts_add(struct adts *a, const uint8_t *p, uint32_t n, uint64_t pts)
{
    if (a->len + n > sizeof a->buf) { a->skipped += a->len; a->len = 0; }
    /* The entries' own times anchor the frame clock; a jump of over a second re-anchors it. */
    if (!a->anchored || pts > adts_pts(a) + 1000 || pts + 1000 < adts_pts(a)) { a->anchor_ms = pts; a->frames = 0; a->anchored = 1; }
    if (n > sizeof a->buf) return;
    memcpy(a->buf + a->len, p, n); a->len += n;
}

static void adts_drop(struct adts *a, uint32_t n) { memmove(a->buf, a->buf + n, a->len - n); a->len -= n; }

/* Copies the next complete AAC-LC frame, header removed, to out. Returns its length, or 0 when none is complete. */
static uint32_t adts_next(struct adts *a, uint8_t *out, uint32_t out_size, uint64_t *pts)
{
    for (;;) {
        uint32_t i = 0, size, head, n;
        unsigned rate;
        while (i + 1 < a->len && !(a->buf[i] == 0xff && (a->buf[i + 1] & 0xf6) == 0xf0)) i++;
        if (i) { a->skipped += i; adts_drop(a, i); }
        if (a->len < 7) return 0;
        size = (a->buf[3] & 3) << 11 | a->buf[4] << 3 | a->buf[5] >> 5;
        head = a->buf[1] & 1 ? 7 : 9;
        rate = adts_rates[a->buf[2] >> 2 & 15];
        /* LC (profile 1), one raw block, a plausible size: otherwise this was not a header */
        if (a->buf[2] >> 6 != 1 || !rate || (a->buf[6] & 3) || size <= head || size - head > out_size) {
            a->skipped++; adts_drop(a, 1); continue;
        }
        if (a->len < size) return 0;
        n = size - head;
        memcpy(out, a->buf + head, n);
        if (rate != a->rate) { a->rate = rate; a->frames = 0; }
        a->channels = (a->buf[2] & 1) << 2 | a->buf[3] >> 6;
        *pts = adts_pts(a); a->frames++;
        adts_drop(a, size);
        return n;
    }
}

/* AudioSpecificConfig for AAC-LC at this rate and channel count. */
static inline unsigned adts_config(unsigned rate, unsigned channels)
{
    unsigned i;
    for (i = 0; i < 13 && adts_rates[i] != rate; i++) ;
    return 2u << 11 | i << 7 | channels << 3;
}
#endif
