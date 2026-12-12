/* talk_eld_check eld|lc IN.units OUT.pcm: decodes what hk3tx would send to the camera's speaker the
 * way the camera app does, with FDK-AAC's decoder. eld: raw transport, opened with the
 * AudioSpecificConfig the app uses (f8f0313000bc00 at 0x903600 in baize_eufy). lc: ADTS, nothing
 * configured. IN holds frames, each after a 2-byte big-endian length. Fails on any frame that does
 * not decode. For test_webrtc_e2e.py and test_talk.sh. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "aacdecoder_lib.h"

int main(int argc, char **argv)
{
    static UCHAR asc[7] = { 0xf8, 0xf0, 0x31, 0x30, 0x00, 0xbc, 0x00 };
    if (argc != 4) { fprintf(stderr, "usage: talk_eld_check eld|lc IN.units OUT.pcm\n"); return 2; }
    int eld = !strcmp(argv[1], "eld"), frame = eld ? 480 : 1024;
    FILE *in = fopen(argv[2], "rb"), *out = fopen(argv[3], "wb");
    HANDLE_AACDECODER d = aacDecoder_Open(eld ? TT_MP4_RAW : TT_MP4_ADTS, 1);         /* as the app opens them (0x6a6ba0) */
    UCHAR *conf = asc; UINT conf_len = sizeof asc;
    if (!in || !out || !d || (eld && aacDecoder_ConfigRaw(d, &conf, &conf_len) != AAC_DEC_OK)) { fprintf(stderr, "decoder not opened\n"); return 1; }
    unsigned units = 0, decoded = 0, failed = 0;
    static INT_PCM pcm[4096];
    for (int hi, lo; (hi = fgetc(in)) != EOF && (lo = fgetc(in)) != EOF; units++) {
        static UCHAR unit[2048];
        UINT len = (UINT)(hi << 8 | lo), valid = len;
        if (len > sizeof unit || fread(unit, 1, len, in) != len) { fprintf(stderr, "short file\n"); return 1; }
        UCHAR *p = unit;
        if (aacDecoder_Fill(d, &p, &len, &valid) != AAC_DEC_OK || aacDecoder_DecodeFrame(d, pcm, sizeof pcm / sizeof pcm[0], 0) != AAC_DEC_OK) { failed++; continue; }
        CStreamInfo *si = aacDecoder_GetStreamInfo(d);
        if (!si || si->numChannels != 1 || si->sampleRate != 16000 || si->frameSize != frame) { fprintf(stderr, "not 16 kHz mono in %d-sample frames\n", frame); return 1; }
        fwrite(pcm, sizeof pcm[0], (size_t)si->frameSize, out);
        decoded++;
    }
    CStreamInfo *si = aacDecoder_GetStreamInfo(d);
    printf("%u units, %u decoded, %u failed, object type %d, %d Hz, %d samples a frame\n", units, decoded, failed, si ? (int)si->aot : 0, si ? si->sampleRate : 0, si ? si->frameSize : 0);
    fclose(out); aacDecoder_Close(d);
    return failed || !decoded;
}
