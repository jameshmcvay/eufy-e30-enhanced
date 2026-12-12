/* Fragmented MP4 writer, see fmp4.h. */
#include "fmp4.h"

/* ---- writer ---- */
struct fmp4_w { uint8_t *p; uint32_t n, cap; int err; };

static void w8(struct fmp4_w *w, uint32_t v) { if (w->n < w->cap) w->p[w->n++] = (uint8_t)v; else w->err = 1; }
static void w16(struct fmp4_w *w, uint32_t v) { w8(w, v >> 8); w8(w, v); }
static void w32(struct fmp4_w *w, uint32_t v) { w16(w, v >> 16); w16(w, v); }
static void w64(struct fmp4_w *w, uint64_t v) { w32(w, (uint32_t)(v >> 32)); w32(w, (uint32_t)v); }
static void wbytes(struct fmp4_w *w, const void *b, uint32_t n)
{
    if (w->n + n > w->cap) { w->err = 1; return; }
    memcpy(w->p + w->n, b, n); w->n += n;
}
static void wzero(struct fmp4_w *w, uint32_t n) { while (n--) w8(w, 0); }
static uint32_t box(struct fmp4_w *w, const char *type) { uint32_t at = w->n; w32(w, 0); wbytes(w, type, 4); return at; }
static uint32_t fullbox(struct fmp4_w *w, const char *type, uint32_t version, uint32_t flags)
{
    uint32_t at = box(w, type); w32(w, version << 24 | flags); return at;
}
static void end(struct fmp4_w *w, uint32_t at)
{
    if (w->err) return;
    uint32_t n = w->n - at;
    w->p[at] = n >> 24; w->p[at + 1] = n >> 16; w->p[at + 2] = n >> 8; w->p[at + 3] = n;
}

/* ---- HEVC parameter sets ---- */
struct fmp4_bits { const uint8_t *b; uint32_t n, pos; };   /* pos in bits, over RBSP */

static uint32_t bit(struct fmp4_bits *r)
{
    if (r->pos >= r->n * 8) { r->pos++; return 0; }
    uint32_t v = r->b[r->pos >> 3] >> (7 - (r->pos & 7)) & 1;
    r->pos++;
    return v;
}
static uint32_t bits(struct fmp4_bits *r, int n) { uint32_t v = 0; while (n--) v = v << 1 | bit(r); return v; }
static uint32_t ue(struct fmp4_bits *r)
{
    int z = 0;
    while (!bit(r) && z < 32) z++;
    if (z >= 32) { r->pos = r->n * 8 + 1; return 0; }          /* no value fits: read as past the end */
    return z ? ((1u << z) - 1 + bits(r, z)) : 0;
}

/* NAL payload without emulation prevention bytes */
static uint32_t rbsp(const uint8_t *nal, uint32_t n, uint8_t *out, uint32_t cap)
{
    uint32_t o = 0, zeros = 0;
    for (uint32_t i = 0; i < n && o < cap; i++) {
        if (zeros >= 2 && nal[i] == 3) { zeros = 0; continue; }
        zeros = nal[i] ? 0 : zeros + 1;
        out[o++] = nal[i];
    }
    return o;
}

int fmp4_video(struct fmp4 *m, const uint8_t *vps, uint32_t vn, const uint8_t *sps, uint32_t sn,
                      const uint8_t *pps, uint32_t pn)
{
    uint8_t raw[256];
    uint32_t rn = rbsp(sps, sn < sizeof raw ? sn : sizeof raw, raw, sizeof raw);
    struct fmp4_bits r = { raw, rn, 16 };                  /* past the two-byte NAL header */
    bits(&r, 4);                                           /* sps_video_parameter_set_id */
    uint32_t sub_layers = bits(&r, 3);                     /* sps_max_sub_layers_minus1 */
    uint32_t nested = bit(&r);
    uint32_t ptl_at = r.pos;                               /* general profile_tier_level: 96 bits */
    r.pos += 96;
    uint32_t sub_profile = 0, sub_level = 0;
    for (uint32_t i = 0; i < sub_layers; i++) { sub_profile |= bit(&r) << i; sub_level |= bit(&r) << i; }
    if (sub_layers) r.pos += 2 * (8 - sub_layers);
    for (uint32_t i = 0; i < sub_layers; i++) r.pos += (sub_profile >> i & 1) * 88 + (sub_level >> i & 1) * 8;
    ue(&r);                                                /* sps_seq_parameter_set_id */
    uint32_t chroma = ue(&r);
    if (chroma == 3) bit(&r);
    uint32_t w = ue(&r), h = ue(&r);
    if (bit(&r)) {                                         /* conformance window, in chroma units */
        uint32_t sx = chroma == 1 || chroma == 2 ? 2 : 1, sy = chroma == 1 ? 2 : 1;
        uint32_t left = ue(&r), right = ue(&r), top = ue(&r), bottom = ue(&r);
        w -= sx * (left + right); h -= sy * (top + bottom);
    }
    uint32_t depth_luma = ue(&r), depth_chroma = ue(&r);
    if (r.pos > rn * 8 || !w || !h || chroma > 3 || depth_luma > 7 || depth_chroma > 7) return -1;

    struct fmp4_w o = { m->hvcc, 0, sizeof m->hvcc, 0 };
    w8(&o, 1);                                             /* configurationVersion */
    struct fmp4_bits p = { raw, rn, ptl_at };
    for (int i = 0; i < 12; i++) w8(&o, bits(&p, 8));      /* profile, compatibility, constraints, level */
    w16(&o, 0xf000);                                       /* min_spatial_segmentation_idc 0 */
    w8(&o, 0xfc);                                          /* parallelismType 0 */
    w8(&o, 0xfc | chroma);
    w8(&o, 0xf8 | depth_luma);
    w8(&o, 0xf8 | depth_chroma);
    w16(&o, 0);                                            /* avgFrameRate unknown */
    w8(&o, (sub_layers + 1) << 3 | nested << 2 | 3);       /* 4-byte NAL lengths */
    w8(&o, 3);
    const uint8_t *ps[3] = { vps, sps, pps };
    uint32_t pl[3] = { vn, sn, pn };
    for (int i = 0; i < 3; i++) {
        w8(&o, 0x80 | (32 + i));                           /* array_completeness, VPS/SPS/PPS */
        w16(&o, 1);
        w16(&o, pl[i]);
        wbytes(&o, ps[i], pl[i]);
    }
    if (o.err) return -1;
    m->hvcc_len = o.n; m->width = w; m->height = h;
    return 0;
}

int fmp4_adts(struct fmp4 *m, const uint8_t *b, uint32_t n)
{
    static const uint32_t rates[13] = { 96000, 88200, 64000, 48000, 44100, 32000, 24000, 22050, 16000, 12000, 11025, 8000, 7350 };
    if (n < 7 || b[0] != 0xff || (b[1] & 0xf6) != 0xf0) return -1;
    uint32_t object = (b[2] >> 6) + 1, rate = b[2] >> 2 & 15, chans = (b[2] & 1) << 2 | b[3] >> 6;
    if (rate > 12 || !chans) return -1;
    m->asc[0] = object << 3 | rate >> 1;
    m->asc[1] = (rate & 1) << 7 | chans << 3;
    m->asc_len = 2; m->audio_rate = rates[rate]; m->channels = chans;
    return b[1] & 1 ? 7 : 9;
}

/* ---- init segment ---- */
static const uint8_t fmp4_matrix[36] = { 0,1,0,0, 0,0,0,0, 0,0,0,0, 0,0,0,0, 0,1,0,0, 0,0,0,0, 0,0,0,0, 0,0,0,0, 0x40,0,0,0 };

static void trak(struct fmp4_w *w, const struct fmp4 *m, int video)
{
    uint32_t t = box(w, "trak"), b;
    b = fullbox(w, "tkhd", 0, 3);
    w32(w, 0); w32(w, 0); w32(w, video ? 1 : 2); w32(w, 0); w32(w, 0);   /* times, track id, reserved, duration */
    wzero(w, 8); w16(w, 0); w16(w, video ? 0 : 1); w16(w, video ? 0 : 0x100); w16(w, 0);
    wbytes(w, fmp4_matrix, 36);
    w32(w, video ? m->width << 16 : 0); w32(w, video ? m->height << 16 : 0);
    end(w, b);
    uint32_t mdia = box(w, "mdia");
    b = fullbox(w, "mdhd", 0, 0);
    w32(w, 0); w32(w, 0); w32(w, video ? FMP4_VIDEO_TIMESCALE : m->audio_rate); w32(w, 0);
    w16(w, 0x55c4); w16(w, 0);                                           /* language "und" */
    end(w, b);
    b = fullbox(w, "hdlr", 0, 0);
    w32(w, 0); wbytes(w, video ? "vide" : "soun", 4); wzero(w, 12);
    wbytes(w, video ? "Video" : "Audio", 6);
    end(w, b);
    uint32_t minf = box(w, "minf");
    if (video) { b = fullbox(w, "vmhd", 0, 1); wzero(w, 8); end(w, b); }
    else { b = fullbox(w, "smhd", 0, 0); wzero(w, 4); end(w, b); }
    uint32_t dinf = box(w, "dinf"), dref = fullbox(w, "dref", 0, 0);
    w32(w, 1); b = fullbox(w, "url ", 0, 1); end(w, b);
    end(w, dref); end(w, dinf);
    uint32_t stbl = box(w, "stbl"), stsd = fullbox(w, "stsd", 0, 0);
    w32(w, 1);
    if (video) {
        uint32_t e = box(w, "hvc1");
        wzero(w, 6); w16(w, 1); wzero(w, 16);
        w16(w, m->width); w16(w, m->height);
        w32(w, 0x00480000); w32(w, 0x00480000); w32(w, 0); w16(w, 1);
        wzero(w, 32); w16(w, 0x18); w16(w, 0xffff);
        b = box(w, "hvcC"); wbytes(w, m->hvcc, m->hvcc_len); end(w, b);
        end(w, e);
    } else {
        uint32_t e = box(w, "mp4a");
        wzero(w, 6); w16(w, 1); wzero(w, 8);
        w16(w, m->channels); w16(w, 16); w16(w, 0); w16(w, 0); w32(w, m->audio_rate << 16);
        b = fullbox(w, "esds", 0, 0);
        w8(w, 3); w8(w, 23 + m->asc_len); w16(w, 2); w8(w, 0);          /* ES_Descriptor */
        w8(w, 4); w8(w, 15 + m->asc_len); w8(w, 0x40); w8(w, 0x15);     /* DecoderConfigDescriptor: AAC, audio */
        w8(w, 0); w16(w, 0); w32(w, 0); w32(w, 0);                      /* buffer size, max and average bit rate */
        w8(w, 5); w8(w, m->asc_len); wbytes(w, m->asc, m->asc_len);     /* DecoderSpecificInfo */
        w8(w, 6); w8(w, 1); w8(w, 2);                                   /* SLConfigDescriptor */
        end(w, b);
        end(w, e);
    }
    end(w, stsd);
    const char *empty[4] = { "stts", "stsc", "stsz", "stco" };
    for (int i = 0; i < 4; i++) { b = fullbox(w, empty[i], 0, 0); if (i == 2) w32(w, 0); w32(w, 0); end(w, b); }
    end(w, stbl); end(w, minf); end(w, mdia); end(w, t);
}

uint32_t fmp4_init(const struct fmp4 *m, uint8_t *out, uint32_t cap)
{
    struct fmp4_w w = { out, 0, cap, 0 };
    uint32_t b = box(&w, "ftyp");
    wbytes(&w, "iso5", 4); w32(&w, 512); wbytes(&w, "iso5iso6mp41cmfc", 16);
    end(&w, b);
    uint32_t moov = box(&w, "moov");
    b = fullbox(&w, "mvhd", 0, 0);
    w32(&w, 0); w32(&w, 0); w32(&w, 1000); w32(&w, 0); w32(&w, 0x10000); w16(&w, 0x100); wzero(&w, 10);
    wbytes(&w, fmp4_matrix, 36); wzero(&w, 24); w32(&w, m->asc_len ? 3 : 2);
    end(&w, b);
    trak(&w, m, 1);
    if (m->asc_len) trak(&w, m, 0);
    uint32_t mvex = box(&w, "mvex");
    for (uint32_t id = 1; id <= (m->asc_len ? 2u : 1u); id++) {
        b = fullbox(&w, "trex", 0, 0); w32(&w, id); w32(&w, 1); w32(&w, 0); w32(&w, 0); w32(&w, 0); end(&w, b);
    }
    end(&w, mvex); end(&w, moov);
    return w.err ? 0 : w.n;
}

/* ---- fragments ---- */
typedef void (*fmp4_emit)(void *ctx, const uint8_t *p, uint32_t n);

/* Walks an Annex B access unit; each NAL unit other than parameter sets and AUDs is passed to emit
 * as a 4-byte length and its bytes (emit may be 0). Returns the converted size. */
static uint32_t annexb_walk(const uint8_t *b, uint32_t n, fmp4_emit emit, void *ctx)
{
    uint32_t size = 0, i = 0;
    while (i + 3 <= n) {
        if (b[i] || b[i + 1] || (b[i + 2] != 1 && !(b[i + 2] == 0 && i + 3 < n && b[i + 3] == 1))) { i++; continue; }
        uint32_t s = i + (b[i + 2] == 1 ? 3 : 4), e = s;
        while (e + 3 <= n && !(b[e] == 0 && b[e + 1] == 0 && (b[e + 2] == 1 || (b[e + 2] == 0 && e + 3 < n && b[e + 3] == 1)))) e++;
        if (e + 3 > n) e = n;
        uint32_t len = e - s, type = len ? b[s] >> 1 & 63 : 0;
        while (len && b[s + len - 1] == 0) len--;                  /* trailing zeros belong to the next start code */
        if (len >= 2 && (type < 32 || type > 35)) {
            size += 4 + len;
            if (emit) {
                uint8_t l[4] = { (uint8_t)(len >> 24), (uint8_t)(len >> 16), (uint8_t)(len >> 8), (uint8_t)len };
                emit(ctx, l, 4); emit(ctx, b + s, len);
            }
        }
        i = e;
    }
    return size;
}

uint32_t fmp4_video_payload(const struct fmp4_sample *s, fmp4_emit emit, void *ctx)
{
    return annexb_walk(s->data, s->len, emit, ctx);
}

static void traf(struct fmp4_w *w, uint32_t id, uint64_t time, const struct fmp4_sample *s, int n, int video,
                 uint32_t *offset_at, uint32_t *bytes)
{
    uint32_t t = box(w, "traf"), b;
    b = fullbox(w, "tfhd", 0, 0x020000); w32(w, id); end(w, b);         /* default-base-is-moof */
    b = fullbox(w, "tfdt", 1, 0); w64(w, time); end(w, b);
    b = fullbox(w, "trun", 0, 0x000701);                                /* data offset, duration, size, flags */
    w32(w, n); *offset_at = w->n; w32(w, 0);
    *bytes = 0;
    for (int i = 0; i < n; i++) {
        uint32_t size = video ? annexb_walk(s[i].data, s[i].len, 0, 0) : s[i].len;
        w32(w, s[i].duration); w32(w, size);
        w32(w, !video || s[i].sync ? 0x02000000 : 0x01010000);
        *bytes += size;
    }
    end(w, b); end(w, t);
}

static void patch32(uint8_t *p, uint32_t v) { p[0] = v >> 24; p[1] = v >> 16; p[2] = v >> 8; p[3] = v; }

uint32_t fmp4_fragment_head(struct fmp4 *m, const struct fmp4_sample *v, int nv, const struct fmp4_sample *a,
                            int na, uint64_t ntp, uint8_t *out, uint32_t cap)
{
    struct fmp4_w w = { out, 0, cap, 0 };
    if (!m->asc_len) na = 0;
    uint32_t b = fullbox(&w, "prft", 1, 0);
    w32(&w, 1); w64(&w, ntp); w64(&w, m->video_time);
    end(&w, b);
    uint32_t moof = box(&w, "moof"), voff = 0, aoff = 0, vbytes = 0, abytes = 0;
    b = fullbox(&w, "mfhd", 0, 0); w32(&w, ++m->seq); end(&w, b);
    traf(&w, 1, m->video_time, v, nv, 1, &voff, &vbytes);
    if (na) traf(&w, 2, m->audio_time, a, na, 0, &aoff, &abytes);
    end(&w, moof);
    uint32_t data = w.n - moof + 8;                                     /* first sample, from the moof's start */
    w32(&w, 8 + vbytes + abytes); wbytes(&w, "mdat", 4);
    if (w.err) return 0;
    patch32(out + voff, data);
    if (na) patch32(out + aoff, data + vbytes);
    for (int i = 0; i < nv; i++) m->video_time += v[i].duration;
    for (int i = 0; i < na; i++) m->audio_time += a[i].duration;
    return w.n;
}

static void to_writer(void *ctx, const uint8_t *p, uint32_t n) { wbytes((struct fmp4_w *)ctx, p, n); }

uint32_t fmp4_fragment(struct fmp4 *m, const struct fmp4_sample *v, int nv, const struct fmp4_sample *a,
                       int na, uint64_t ntp, uint8_t *out, uint32_t cap)
{
    if (!m->asc_len) na = 0;
    uint32_t head = fmp4_fragment_head(m, v, nv, a, na, ntp, out, cap);
    if (!head) return 0;
    struct fmp4_w w = { out, head, cap, 0 };
    for (int i = 0; i < nv; i++) annexb_walk(v[i].data, v[i].len, to_writer, &w);
    for (int i = 0; i < na; i++) wbytes(&w, a[i].data, a[i].len);
    return w.err ? 0 : w.n;
}

void fmp4_audio(struct fmp4 *m, const uint8_t *asc, uint32_t n, uint32_t rate, uint32_t channels)
{
    if (n > sizeof m->asc) n = sizeof m->asc;
    memcpy(m->asc, asc, n); m->asc_len = n; m->audio_rate = rate; m->channels = channels;
}
