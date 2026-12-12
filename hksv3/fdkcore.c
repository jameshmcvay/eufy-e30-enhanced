/* fdkcore.c: decoders and encoders on FDK-AAC, by its interface as it has stood since 0.1.2. The
 * declarations are written out here, so the same file builds against FDK-AAC 2.0.3 (the Mac, and a
 * camera build with a libfdk of our own) and against the camera's /system/lib/libfdk-aac.so, which
 * has no headers. No libc is used. */
#include "fdkcore.h"

typedef unsigned char UCHAR; typedef unsigned int UINT; typedef int INT;
struct stream_info { INT sampleRate, frameSize, numChannels; };
struct buf_desc { INT numBufs; void **bufs; INT *bufferIdentifiers, *bufSizes, *bufElSizes; };
struct in_args { INT numInSamples, numAncBytes; };
struct out_args { INT numOutBytes, numInSamples, numAncBytes, bitResState; };
#ifdef __cplusplus
extern "C" {
#endif
void *aacDecoder_Open(int transport, UINT layers);
int aacDecoder_ConfigRaw(void *self, UCHAR *conf[], const UINT length[]);
int aacDecoder_Fill(void *self, UCHAR *buffer[], const UINT size[], UINT *valid);
int aacDecoder_DecodeFrame(void *self, int16_t *pcm, const INT size, const UINT flags);
struct stream_info *aacDecoder_GetStreamInfo(void *self);
void aacDecoder_Close(void *self);
int aacEncOpen(void **h, UINT modules, UINT channels);
int aacEncoder_SetParam(void *h, int param, UINT value);
int aacEncEncode(void *h, const struct buf_desc *in, const struct buf_desc *out, const struct in_args *ia, struct out_args *oa);
int aacEncInfo(void *h, void *info);
int aacEncClose(void **h);
#ifdef __cplusplus
}
#endif

#define RATE 16000
enum { RAW = 0, ADTS = 2 };                                      /* TRANSPORT_TYPE */
enum { P_AOT = 0x100, P_BITRATE = 0x101, P_SAMPLERATE = 0x103, P_SBR_MODE = 0x104, P_GRANULE = 0x105, P_CHANNELMODE = 0x106, P_SBR_RATIO = 0x108,
       P_AFTERBURNER = 0x200, P_TRANSMUX = 0x300, P_SIGNALING = 0x302 };
static const UCHAR SOUND_ASC[4] = { 0xf8, 0xf0, 0x30, 0x00 }, VOICE_ASC[7] = { 0xf8, 0xf0, 0x31, 0x30, 0x00, 0xbc, 0x00 };
static struct { int used, kind, frame; void *h; } slot[AAC_HANDLES];

static void *decoder(const UCHAR *asc, UINT n)
{
    UCHAR copy[8], *conf = copy;
    for (UINT i = 0; i < n; i++) copy[i] = asc[i];
    void *d = aacDecoder_Open(RAW, 1);
    if (d && aacDecoder_ConfigRaw(d, &conf, &n)) { aacDecoder_Close(d); d = 0; }
    return d;
}

#ifdef FDK_NO_ENCODER                   /* a build that cannot play Talk carries no encoder */
static void *encoder(int eld, int *frame) { (void)eld; (void)frame; return 0; }
static int encode(void *e, const int16_t *pcm, int samples, uint8_t *out, int cap) { (void)e; (void)pcm; (void)samples; (void)out; (void)cap; return -1; }
static void encoder_close(void *e) { (void)e; }
#else
/* The encoder for one of the app's talk decoders, and its frame. For ELD its configuration must be
 * the one the app opens that decoder with: the information record is searched for it, since the
 * record's layout differs between FDK-AAC's versions. */
static void *encoder(int eld, int *frame)
{
    static const int lc[][2] = { { P_AOT, 2 }, { P_SAMPLERATE, RATE }, { P_CHANNELMODE, 1 }, { P_TRANSMUX, ADTS }, { P_BITRATE, 32000 }, { P_AFTERBURNER, 0 }, { P_SBR_MODE, 0 }, { P_SIGNALING, 0 } };
    static const int ld[][2] = { { P_AOT, 39 }, { P_SAMPLERATE, RATE }, { P_CHANNELMODE, 1 }, { P_TRANSMUX, RAW }, { P_GRANULE, 480 }, { P_SBR_MODE, 1 }, { P_SBR_RATIO, 1 }, { P_BITRATE, 32000 } };
    const int (*p)[2] = eld ? ld : lc;
    void *e = 0; UINT info[64]; int bad = 0;
    if (aacEncOpen(&e, 0, 1)) return 0;
    for (int i = 0; i < 64; i++) info[i] = 0;
    for (int i = 0; i < 8 && !bad; i++) bad = aacEncoder_SetParam(e, p[i][0], (UINT)p[i][1]);
    if (!bad) bad = aacEncEncode(e, 0, 0, 0, 0) || aacEncInfo(e, info) || info[4] != (eld ? 480u : 1024u);
    if (!bad && eld) {
        const UCHAR *b = (const UCHAR *)info; int found = 0;
        for (int at = 24; at <= 28 && !found; at += 4) {
            found = info[(at + 64) / 4] == sizeof VOICE_ASC;
            for (unsigned i = 0; i < sizeof VOICE_ASC && found; i++) found = b[at + (int)i] == VOICE_ASC[i];
        }
        bad = !found;
    }
    if (bad) { aacEncClose(&e); return 0; }
    *frame = (int)info[4];
    return e;
}

static int encode(void *e, const int16_t *pcm, int samples, uint8_t *out, int cap)
{
    struct buf_desc ib, ob; struct in_args ia = { samples, 0 }; struct out_args oa = { 0, 0, 0, 0 };
    void *ip = (void *)pcm, *op = out;
    INT iid = 0, isz = samples * 2, iel = 2, oid = 3, osz = cap, oel = 1;        /* IN_AUDIO_DATA, OUT_BITSTREAM_DATA */
    ib.numBufs = 1; ib.bufs = &ip; ib.bufferIdentifiers = &iid; ib.bufSizes = &isz; ib.bufElSizes = &iel;
    ob.numBufs = 1; ob.bufs = &op; ob.bufferIdentifiers = &oid; ob.bufSizes = &osz; ob.bufElSizes = &oel;
    if (aacEncEncode(e, &ib, &ob, &ia, &oa)) return -1;
    return oa.numOutBytes > 0 ? oa.numOutBytes : 0;
}

static void encoder_close(void *e) { aacEncClose(&e); }
#endif

int fdk_open(int kind, int *frame)
{
    int h = 0, f = 0;
    while (h < AAC_HANDLES && slot[h].used) h++;
    if (h == AAC_HANDLES || kind < 0 || kind >= AAC_KINDS) return -1;
    void *p = kind == AAC_DEC_SOUND ? decoder(SOUND_ASC, sizeof SOUND_ASC) : kind == AAC_DEC_VOICE ? decoder(VOICE_ASC, sizeof VOICE_ASC) : encoder(kind == AAC_ENC_ELD, &f);
    if (!p) return -1;
    slot[h].used = 1; slot[h].kind = kind; slot[h].h = p; slot[h].frame = f;
    if (frame) *frame = f;
    return h;
}

int fdk_decode(int h, const uint8_t *au, unsigned n, int16_t *pcm, int cap)
{
    if (h < 0 || h >= AAC_HANDLES || !slot[h].used || slot[h].kind > AAC_DEC_VOICE || !n) return -1;
    UCHAR *p = (UCHAR *)au; UINT len = n, valid = n;
    if (aacDecoder_Fill(slot[h].h, &p, &len, &valid) || aacDecoder_DecodeFrame(slot[h].h, pcm, cap, 0)) return -1;
    const struct stream_info *si = aacDecoder_GetStreamInfo(slot[h].h);
    return si && si->numChannels == 1 && si->sampleRate == RATE && si->frameSize > 0 && si->frameSize <= cap ? si->frameSize : -1;
}

int fdk_encode(int h, const int16_t *pcm, int samples, uint8_t *out, int cap)
{
    if (h < 0 || h >= AAC_HANDLES || !slot[h].used || slot[h].kind < AAC_ENC_LC || samples != slot[h].frame) return -1;
    return encode(slot[h].h, pcm, samples, out, cap);
}

void fdk_close(int h)
{
    if (h < 0 || h >= AAC_HANDLES || !slot[h].used) return;
    if (slot[h].kind <= AAC_DEC_VOICE) aacDecoder_Close(slot[h].h); else encoder_close(slot[h].h);
    slot[h].used = 0;
}
