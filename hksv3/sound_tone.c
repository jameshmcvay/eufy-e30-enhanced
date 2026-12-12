/* sound_tone OUT SECS HZ1 HZ2 [talk]: AAC-ELD as the camera app makes it for HomeKit (16 kHz mono,
 * 480 samples a frame, no SBR: the configuration f8f03000), for test_sound.py. With "talk", as a
 * phone sends its microphone on the direct route, with LD-SBR (f8f0313000bc00, what the app's stock
 * talk decoder is opened with), for test_hk3tx.py. A sine at -12 dBFS, HZ1 for the first half and
 * HZ2 for the second. Each frame is written after a 2-byte big-endian length. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "aacenc_lib.h"

int main(int argc, char **argv)
{
    static const unsigned char plain[4] = { 0xf8, 0xf0, 0x30, 0x00 }, sbr[7] = { 0xf8, 0xf0, 0x31, 0x30, 0x00, 0xbc, 0x00 };
    if (argc != 5 && argc != 6) { fprintf(stderr, "usage: sound_tone OUT SECS HZ1 HZ2 [talk]\n"); return 2; }
    int talk = argc == 6;
    const unsigned char *asc = talk ? sbr : plain; unsigned asc_len = talk ? sizeof sbr : sizeof plain;
    int frames = atoi(argv[2]) * 16000 / 480; double hz[2] = { atof(argv[3]), atof(argv[4]) }, phase = 0;
    const int params[][2] = { { AACENC_AOT, 39 }, { AACENC_SAMPLERATE, 16000 }, { AACENC_CHANNELMODE, MODE_1 }, { AACENC_TRANSMUX, TT_MP4_RAW },
                              { AACENC_GRANULE_LENGTH, 480 }, { AACENC_SBR_MODE, talk }, { AACENC_SBR_RATIO, talk }, { AACENC_BITRATE, 32000 } };
    HANDLE_AACENCODER e = 0; AACENC_InfoStruct info;
    FILE *f = fopen(argv[1], "wb");
    if (!f || aacEncOpen(&e, 0, 1) != AACENC_OK) return 1;
    for (unsigned i = 0; i < sizeof params / sizeof params[0]; i++) if (aacEncoder_SetParam(e, (AACENC_PARAM)params[i][0], (UINT)params[i][1]) != AACENC_OK) return 1;
    if (aacEncEncode(e, 0, 0, 0, 0) != AACENC_OK || aacEncInfo(e, &info) != AACENC_OK || info.frameLength != 480 ||
        info.confSize != asc_len || memcmp(info.confBuf, asc, asc_len)) { fprintf(stderr, "the encoder's AAC-ELD is not the kind asked for\n"); return 1; }
    for (int i = 0; i < frames; i++) {
        short pcm[480]; unsigned char out[1024];
        double step = 2 * M_PI * hz[i >= frames / 2] / 16000;
        for (int k = 0; k < 480; k++) { pcm[k] = (short)lrint(0.25 * 32767 * sin(phase)); phase += step; }
        AACENC_BufDesc ib = { 0 }, ob = { 0 }; AACENC_InArgs ia = { 0 }; AACENC_OutArgs oa = { 0 };
        void *ip = pcm, *op = out;
        INT iid = IN_AUDIO_DATA, isz = sizeof pcm, iel = 2, oid = OUT_BITSTREAM_DATA, osz = sizeof out, oel = 1;
        ib.numBufs = 1; ib.bufs = &ip; ib.bufferIdentifiers = &iid; ib.bufSizes = &isz; ib.bufElSizes = &iel;
        ob.numBufs = 1; ob.bufs = &op; ob.bufferIdentifiers = &oid; ob.bufSizes = &osz; ob.bufElSizes = &oel;
        ia.numInSamples = 480;
        if (aacEncEncode(e, &ib, &ob, &ia, &oa) != AACENC_OK) return 1;
        if (oa.numOutBytes <= 0) continue;
        fputc(oa.numOutBytes >> 8, f); fputc(oa.numOutBytes & 0xff, f); fwrite(out, 1, (size_t)oa.numOutBytes, f);
    }
    fclose(f); aacEncClose(&e);
    return 0;
}
