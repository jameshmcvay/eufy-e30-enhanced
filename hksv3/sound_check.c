/* sound_check IN.opus OUT.pcm: decodes Opus packets, each after a 2-byte big-endian length, to
 * 16 kHz mono PCM, and says what kind the packets are. For test_sound.py and test_webrtc_e2e.py. */
#include <opus.h>
#include <stdio.h>

int main(int argc, char **argv)
{
    if (argc != 3) { fprintf(stderr, "usage: sound_check IN.opus OUT.pcm\n"); return 2; }
    int err = 0; unsigned packets = 0, failed = 0, celt = 0, silk = 0, quiet = 0; long samples = 0;
    FILE *in = fopen(argv[1], "rb"), *out = fopen(argv[2], "wb");
    OpusDecoder *d = opus_decoder_create(16000, 1, &err);
    if (!in || !out || !d) return 1;
    for (int hi, lo; (hi = fgetc(in)) != EOF && (lo = fgetc(in)) != EOF; packets++) {
        static unsigned char pkt[1500]; static opus_int16 pcm[1920];
        size_t len = (size_t)(hi << 8 | lo);
        if (len > sizeof pkt || fread(pkt, 1, len, in) != len) return 1;
        if (len == 3 && pkt[0] == 0xf8 && pkt[1] == 0xff && pkt[2] == 0xfe) quiet++;
        else if (pkt[0] >> 3 >= 16) celt++; else if (pkt[0] >> 3 < 12) silk++;
        int n = opus_decode(d, pkt, (opus_int32)len, pcm, 1920, 0);
        if (n < 0) { failed++; continue; }
        fwrite(pcm, sizeof pcm[0], (size_t)n, out); samples += n;
    }
    printf("%u packets, %u not decodable, %u of silence, %u CELT, %u SILK, %ld samples\n", packets, failed, quiet, celt, silk, samples);
    fclose(out);
    return failed || !packets;
}
