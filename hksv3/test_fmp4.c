/* test_fmp4 IN.hevc IN.aac FPS OUT.mp4: mux an Annex B HEVC stream (I and P frames) and an ADTS
 * AAC stream with fmp4.c, one fragment per key frame, the way the camera will. test_fmp4.py runs it
 * and checks the result with ffmpeg and the CMAF splitter. */
#include <stdio.h>
#include <stdlib.h>
#include "fmp4.h"

struct nal { const uint8_t *p; uint32_t n; int type; };

static uint8_t *slurp(const char *path, uint32_t *n)
{
    FILE *f = fopen(path, "rb");
    if (!f) { perror(path); exit(1); }
    fseek(f, 0, SEEK_END); long len = ftell(f); fseek(f, 0, SEEK_SET);
    uint8_t *b = malloc(len ? len : 1);
    if (!b || fread(b, 1, len, f) != (size_t)len) { fprintf(stderr, "%s: read failed\n", path); exit(1); }
    fclose(f); *n = (uint32_t)len;
    return b;
}

/* NAL units of an Annex B stream, start codes excluded */
static int nals(const uint8_t *b, uint32_t n, struct nal *out, int max)
{
    int k = 0;
    uint32_t i = 0;
    while (i + 3 <= n && k < max) {
        if (b[i] || b[i + 1] || b[i + 2] != 1) { i++; continue; }
        uint32_t s = i + 3, e = s;
        while (e + 3 <= n && !(b[e] == 0 && b[e + 1] == 0 && b[e + 2] == 1)) e++;
        if (e + 3 > n) e = n;
        uint32_t len = e - s;
        while (len && b[s + len - 1] == 0) len--;
        out[k].p = b + s; out[k].n = len; out[k].type = b[s] >> 1 & 63; k++;
        i = e;
    }
    return k;
}

static int vcl(int t) { return t < 32; }

int main(int argc, char **argv)
{
    if (argc != 5) { fprintf(stderr, "usage: test_fmp4 IN.hevc IN.aac FPS OUT.mp4\n"); return 2; }
    uint32_t vn, an;
    uint8_t *vb = slurp(argv[1], &vn), *ab = slurp(argv[2], &an);
    uint32_t fps = (uint32_t)atoi(argv[3]), frame = FMP4_VIDEO_TIMESCALE / fps;
    static struct nal nl[200000];
    int k = nals(vb, vn, nl, 200000);

    /* access units: a new one starts at an AUD, a parameter set or prefix SEI after a VCL NAL, or a
     * VCL NAL with first_slice_segment_in_pic_flag */
    static struct fmp4_sample au[20000];
    int naus = 0, prev_vcl = 0;
    const struct nal *vps = 0, *sps = 0, *pps = 0;
    for (int i = 0; i < k; i++) {
        int t = nl[i].type, starts = 0;
        if (t == 32 && !vps) vps = &nl[i];
        if (t == 33 && !sps) sps = &nl[i];
        if (t == 34 && !pps) pps = &nl[i];
        if (t == 35 || ((t == 32 || t == 33 || t == 34 || t == 39) && prev_vcl)) starts = 1;
        if (vcl(t) && nl[i].n > 2 && (nl[i].p[2] & 0x80) && prev_vcl) starts = 1;
        if (!naus || starts) {
            const uint8_t *from = nl[i].p - 3;
            if (naus) au[naus - 1].len = (uint32_t)(from - au[naus - 1].data);
            au[naus].data = from; au[naus].duration = frame; au[naus].sync = 0; naus++;
        }
        if (vcl(t) && t >= 16 && t <= 23) au[naus - 1].sync = 1;
        prev_vcl = vcl(t);
    }
    au[naus - 1].len = (uint32_t)(vb + vn - au[naus - 1].data);
    if (!vps || !sps || !pps) { fprintf(stderr, "no parameter sets\n"); return 1; }

    struct fmp4 m;
    memset(&m, 0, sizeof m);
    static const uint8_t zero_sps[40] = { 0x42, 0x01, 0x01 };    /* an SPS NAL header and zeros: no Exp-Golomb value ends */
    if (!fmp4_video(&m, vps->p, vps->n, zero_sps, sizeof zero_sps, pps->p, pps->n)) { fprintf(stderr, "a zero-filled SPS was taken\n"); return 1; }
    memset(&m, 0, sizeof m);
    if (fmp4_video(&m, vps->p, vps->n, sps->p, sps->n, pps->p, pps->n)) { fprintf(stderr, "SPS not handled\n"); return 1; }

    static struct fmp4_sample aac[20000];
    int naac = 0;
    for (uint32_t i = 0; i + 7 <= an && naac < 20000; ) {
        int h = fmp4_adts(&m, ab + i, an - i);
        uint32_t len = (ab[i + 3] & 3) << 11 | ab[i + 4] << 3 | ab[i + 5] >> 5;
        if (h < 0 || len < (uint32_t)h || i + len > an) { fprintf(stderr, "bad ADTS at %u\n", i); return 1; }
        aac[naac].data = ab + i + h; aac[naac].len = len - h; aac[naac].duration = 1024; aac[naac].sync = 1;
        naac++; i += len;
    }

    FILE *out = fopen(argv[4], "wb");
    uint32_t cap = 32u << 20;
    uint8_t *buf = malloc(cap);
    uint32_t len = fmp4_init(&m, buf, cap);
    if (!out || !buf || !len) { fprintf(stderr, "init failed\n"); return 1; }
    fwrite(buf, 1, len, out);

    const uint64_t ntp0 = (uint64_t)3976000000u << 32;
    int a = 0, frags = 0;
    for (int v = 0; v < naus; ) {
        int e = v + 1;
        while (e < naus && !au[e].sync) e++;
        uint64_t vend = (uint64_t)e * frame;   /* video time at the fragment's end */
        int ae = a;
        while (ae < naac && (uint64_t)ae * 1024 * FMP4_VIDEO_TIMESCALE < vend * m.audio_rate) ae++;
        uint64_t t = m.video_time, ntp = ntp0 + (t / FMP4_VIDEO_TIMESCALE << 32) + (t % FMP4_VIDEO_TIMESCALE << 32) / FMP4_VIDEO_TIMESCALE;
        len = fmp4_fragment(&m, au + v, e - v, aac + a, ae - a, ntp, buf, cap);
        if (!len) { fprintf(stderr, "fragment failed\n"); return 1; }
        fwrite(buf, 1, len, out);
        frags++; v = e; a = ae;
    }
    fclose(out);
    printf("%ux%u, %d frames, %d audio frames, %d fragments\n", m.width, m.height, naus, naac, frags);
    return 0;
}
