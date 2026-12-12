/* talk_tone OUT SECS KBIT HZ1 HZ2: real Opus for test_webrtc_e2e.py's Talk check. 16 kHz mono,
 * 20 ms packets, a sine at -12 dBFS: HZ1 for the first half, HZ2 for the second. Each packet is
 * written as a 2-byte big-endian length and the packet. */
#include <math.h>
#include <opus.h>
#include <stdio.h>
#include <stdlib.h>

int main(int argc, char **argv)
{
    if (argc != 6) { fprintf(stderr, "usage: talk_tone OUT SECS KBIT HZ1 HZ2\n"); return 2; }
    int secs = atoi(argv[2]), kbit = atoi(argv[3]), err = 0;
    double hz[2] = { atof(argv[4]), atof(argv[5]) }, phase = 0;
    OpusEncoder *e = opus_encoder_create(16000, 1, OPUS_APPLICATION_VOIP, &err);
    FILE *f = fopen(argv[1], "wb");
    if (!e || !f) return 1;
    opus_encoder_ctl(e, OPUS_SET_BITRATE(kbit * 1000));
    for (int i = 0; i < secs * 50; i++) {
        opus_int16 pcm[320]; unsigned char pkt[1500];
        double step = 2 * M_PI * hz[i >= secs * 25] / 16000;
        for (int k = 0; k < 320; k++) { pcm[k] = (opus_int16)lrint(0.25 * 32767 * sin(phase)); phase += step; }
        int n = opus_encode(e, pcm, 320, pkt, sizeof pkt);
        if (n <= 0) return 1;
        fputc(n >> 8, f); fputc(n & 0xff, f); fwrite(pkt, 1, (size_t)n, f);
    }
    fclose(f); opus_encoder_destroy(e);
    return 0;
}
