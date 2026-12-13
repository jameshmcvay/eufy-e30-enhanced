/* SRTP and SRTCP with AES_CM_128_HMAC_SHA1_80 (RFC 3711), the only suite HomeKit's multi-tier RTP
 * advertises (Supported RTP Configuration 02 01 00). Self-contained: AES-128 encryption, SHA-1 and
 * HMAC-SHA1, no allocation. tools: hksv3/test_srtp.c checks it against the RFC test vectors. */
#ifndef HK3_SRTP_H
#define HK3_SRTP_H
#include <stdint.h>
#include <string.h>

/* ---- AES-128, encryption only ---- */
static const uint8_t aes_sbox[256] = {
    0x63,0x7c,0x77,0x7b,0xf2,0x6b,0x6f,0xc5,0x30,0x01,0x67,0x2b,0xfe,0xd7,0xab,0x76,0xca,0x82,0xc9,0x7d,0xfa,0x59,0x47,0xf0,0xad,0xd4,0xa2,0xaf,0x9c,0xa4,0x72,0xc0,
    0xb7,0xfd,0x93,0x26,0x36,0x3f,0xf7,0xcc,0x34,0xa5,0xe5,0xf1,0x71,0xd8,0x31,0x15,0x04,0xc7,0x23,0xc3,0x18,0x96,0x05,0x9a,0x07,0x12,0x80,0xe2,0xeb,0x27,0xb2,0x75,
    0x09,0x83,0x2c,0x1a,0x1b,0x6e,0x5a,0xa0,0x52,0x3b,0xd6,0xb3,0x29,0xe3,0x2f,0x84,0x53,0xd1,0x00,0xed,0x20,0xfc,0xb1,0x5b,0x6a,0xcb,0xbe,0x39,0x4a,0x4c,0x58,0xcf,
    0xd0,0xef,0xaa,0xfb,0x43,0x4d,0x33,0x85,0x45,0xf9,0x02,0x7f,0x50,0x3c,0x9f,0xa8,0x51,0xa3,0x40,0x8f,0x92,0x9d,0x38,0xf5,0xbc,0xb6,0xda,0x21,0x10,0xff,0xf3,0xd2,
    0xcd,0x0c,0x13,0xec,0x5f,0x97,0x44,0x17,0xc4,0xa7,0x7e,0x3d,0x64,0x5d,0x19,0x73,0x60,0x81,0x4f,0xdc,0x22,0x2a,0x90,0x88,0x46,0xee,0xb8,0x14,0xde,0x5e,0x0b,0xdb,
    0xe0,0x32,0x3a,0x0a,0x49,0x06,0x24,0x5c,0xc2,0xd3,0xac,0x62,0x91,0x95,0xe4,0x79,0xe7,0xc8,0x37,0x6d,0x8d,0xd5,0x4e,0xa9,0x6c,0x56,0xf4,0xea,0x65,0x7a,0xae,0x08,
    0xba,0x78,0x25,0x2e,0x1c,0xa6,0xb4,0xc6,0xe8,0xdd,0x74,0x1f,0x4b,0xbd,0x8b,0x8a,0x70,0x3e,0xb5,0x66,0x48,0x03,0xf6,0x0e,0x61,0x35,0x57,0xb9,0x86,0xc1,0x1d,0x9e,
    0xe1,0xf8,0x98,0x11,0x69,0xd9,0x8e,0x94,0x9b,0x1e,0x87,0xe9,0xce,0x55,0x28,0xdf,0x8c,0xa1,0x89,0x0d,0xbf,0xe6,0x42,0x68,0x41,0x99,0x2d,0x0f,0xb0,0x54,0xbb,0x16 };

/* SubBytes and MixColumns of one byte as a big-endian column (2s, s, s, 3s); rotations give the other rows. */
static const uint32_t aes_te[256] = {
    0xc66363a5,0xf87c7c84,0xee777799,0xf67b7b8d,0xfff2f20d,0xd66b6bbd,0xde6f6fb1,0x91c5c554,
    0x60303050,0x02010103,0xce6767a9,0x562b2b7d,0xe7fefe19,0xb5d7d762,0x4dababe6,0xec76769a,
    0x8fcaca45,0x1f82829d,0x89c9c940,0xfa7d7d87,0xeffafa15,0xb25959eb,0x8e4747c9,0xfbf0f00b,
    0x41adadec,0xb3d4d467,0x5fa2a2fd,0x45afafea,0x239c9cbf,0x53a4a4f7,0xe4727296,0x9bc0c05b,
    0x75b7b7c2,0xe1fdfd1c,0x3d9393ae,0x4c26266a,0x6c36365a,0x7e3f3f41,0xf5f7f702,0x83cccc4f,
    0x6834345c,0x51a5a5f4,0xd1e5e534,0xf9f1f108,0xe2717193,0xabd8d873,0x62313153,0x2a15153f,
    0x0804040c,0x95c7c752,0x46232365,0x9dc3c35e,0x30181828,0x379696a1,0x0a05050f,0x2f9a9ab5,
    0x0e070709,0x24121236,0x1b80809b,0xdfe2e23d,0xcdebeb26,0x4e272769,0x7fb2b2cd,0xea75759f,
    0x1209091b,0x1d83839e,0x582c2c74,0x341a1a2e,0x361b1b2d,0xdc6e6eb2,0xb45a5aee,0x5ba0a0fb,
    0xa45252f6,0x763b3b4d,0xb7d6d661,0x7db3b3ce,0x5229297b,0xdde3e33e,0x5e2f2f71,0x13848497,
    0xa65353f5,0xb9d1d168,0x00000000,0xc1eded2c,0x40202060,0xe3fcfc1f,0x79b1b1c8,0xb65b5bed,
    0xd46a6abe,0x8dcbcb46,0x67bebed9,0x7239394b,0x944a4ade,0x984c4cd4,0xb05858e8,0x85cfcf4a,
    0xbbd0d06b,0xc5efef2a,0x4faaaae5,0xedfbfb16,0x864343c5,0x9a4d4dd7,0x66333355,0x11858594,
    0x8a4545cf,0xe9f9f910,0x04020206,0xfe7f7f81,0xa05050f0,0x783c3c44,0x259f9fba,0x4ba8a8e3,
    0xa25151f3,0x5da3a3fe,0x804040c0,0x058f8f8a,0x3f9292ad,0x219d9dbc,0x70383848,0xf1f5f504,
    0x63bcbcdf,0x77b6b6c1,0xafdada75,0x42212163,0x20101030,0xe5ffff1a,0xfdf3f30e,0xbfd2d26d,
    0x81cdcd4c,0x180c0c14,0x26131335,0xc3ecec2f,0xbe5f5fe1,0x359797a2,0x884444cc,0x2e171739,
    0x93c4c457,0x55a7a7f2,0xfc7e7e82,0x7a3d3d47,0xc86464ac,0xba5d5de7,0x3219192b,0xe6737395,
    0xc06060a0,0x19818198,0x9e4f4fd1,0xa3dcdc7f,0x44222266,0x542a2a7e,0x3b9090ab,0x0b888883,
    0x8c4646ca,0xc7eeee29,0x6bb8b8d3,0x2814143c,0xa7dede79,0xbc5e5ee2,0x160b0b1d,0xaddbdb76,
    0xdbe0e03b,0x64323256,0x743a3a4e,0x140a0a1e,0x924949db,0x0c06060a,0x4824246c,0xb85c5ce4,
    0x9fc2c25d,0xbdd3d36e,0x43acacef,0xc46262a6,0x399191a8,0x319595a4,0xd3e4e437,0xf279798b,
    0xd5e7e732,0x8bc8c843,0x6e373759,0xda6d6db7,0x018d8d8c,0xb1d5d564,0x9c4e4ed2,0x49a9a9e0,
    0xd86c6cb4,0xac5656fa,0xf3f4f407,0xcfeaea25,0xca6565af,0xf47a7a8e,0x47aeaee9,0x10080818,
    0x6fbabad5,0xf0787888,0x4a25256f,0x5c2e2e72,0x381c1c24,0x57a6a6f1,0x73b4b4c7,0x97c6c651,
    0xcbe8e823,0xa1dddd7c,0xe874749c,0x3e1f1f21,0x964b4bdd,0x61bdbddc,0x0d8b8b86,0x0f8a8a85,
    0xe0707090,0x7c3e3e42,0x71b5b5c4,0xcc6666aa,0x904848d8,0x06030305,0xf7f6f601,0x1c0e0e12,
    0xc26161a3,0x6a35355f,0xae5757f9,0x69b9b9d0,0x17868691,0x99c1c158,0x3a1d1d27,0x279e9eb9,
    0xd9e1e138,0xebf8f813,0x2b9898b3,0x22111133,0xd26969bb,0xa9d9d970,0x078e8e89,0x339494a7,
    0x2d9b9bb6,0x3c1e1e22,0x15878792,0xc9e9e920,0x87cece49,0xaa5555ff,0x50282878,0xa5dfdf7a,
    0x038c8c8f,0x59a1a1f8,0x09898980,0x1a0d0d17,0x65bfbfda,0xd7e6e631,0x844242c6,0xd06868b8,
    0x824141c3,0x299999b0,0x5a2d2d77,0x1e0f0f11,0x7bb0b0cb,0xa85454fc,0x6dbbbbd6,0x2c16163a };

static inline uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
static inline void put_be32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v; }
static inline uint32_t ror32(uint32_t x, int n) { return x >> n | x << (32 - n); }

struct aes { uint32_t rk[44]; };   /* round keys as big-endian words */

static void aes_init(struct aes *a, const uint8_t key[16])
{
    uint32_t rcon = 0x01000000, *w = a->rk;
    for (int i = 0; i < 4; i++) w[i] = be32(key + 4 * i);
    for (int i = 4; i < 44; i++) {
        uint32_t t = w[i - 1];
        if (i % 4 == 0) {
            t = ((uint32_t)aes_sbox[t >> 16 & 0xff] << 24 | (uint32_t)aes_sbox[t >> 8 & 0xff] << 16 |
                 (uint32_t)aes_sbox[t & 0xff] << 8 | aes_sbox[t >> 24]) ^ rcon;
            rcon = rcon << 1 ^ (rcon & 0x80000000 ? 0x1b000000 : 0);
        }
        w[i] = w[i - 4] ^ t;
    }
}

/* One block on big-endian words. */
static void aes_words(const struct aes *a, const uint32_t in[4], uint32_t out[4])
{
    const uint32_t *k = a->rk;
    uint32_t s0 = in[0] ^ k[0], s1 = in[1] ^ k[1], s2 = in[2] ^ k[2], s3 = in[3] ^ k[3], t0, t1, t2, t3;
#define AES_COL(x0, x1, x2, x3, rk) (aes_te[x0 >> 24] ^ ror32(aes_te[x1 >> 16 & 0xff], 8) ^ ror32(aes_te[x2 >> 8 & 0xff], 16) ^ ror32(aes_te[x3 & 0xff], 24) ^ (rk))
    for (int r = 1; r < 10; r++) {
        k += 4;
        t0 = AES_COL(s0, s1, s2, s3, k[0]); t1 = AES_COL(s1, s2, s3, s0, k[1]);
        t2 = AES_COL(s2, s3, s0, s1, k[2]); t3 = AES_COL(s3, s0, s1, s2, k[3]);
        s0 = t0; s1 = t1; s2 = t2; s3 = t3;
    }
#undef AES_COL
#define AES_LAST(x0, x1, x2, x3, rk) (((uint32_t)aes_sbox[x0 >> 24] << 24 | (uint32_t)aes_sbox[x1 >> 16 & 0xff] << 16 | \
                                       (uint32_t)aes_sbox[x2 >> 8 & 0xff] << 8 | aes_sbox[x3 & 0xff]) ^ (rk))
    k += 4;
    out[0] = AES_LAST(s0, s1, s2, s3, k[0]); out[1] = AES_LAST(s1, s2, s3, s0, k[1]);
    out[2] = AES_LAST(s2, s3, s0, s1, k[2]); out[3] = AES_LAST(s3, s0, s1, s2, k[3]);
#undef AES_LAST
}

static inline void aes_block(const struct aes *a, const uint8_t in[16], uint8_t out[16])
{
    uint32_t w[4] = { be32(in), be32(in + 4), be32(in + 8), be32(in + 12) };
    aes_words(a, w, w);
    for (int i = 0; i < 4; i++) put_be32(out + 4 * i, w[i]);
}

/* XOR n bytes of data with the AES counter-mode keystream that starts at iv (the counter is the last 16 bits). */
static void aes_ctr(const struct aes *a, const uint8_t iv[16], uint8_t *data, uint32_t n)
{
    uint32_t ctr[4] = { be32(iv), be32(iv + 4), be32(iv + 8), be32(iv + 12) }, ks[4];
    for (; n; data += 16) {
        aes_words(a, ctr, ks);
        for (int i = 3; i >= 0 && !++ctr[i]; i--) ;
        if (n < 16) {
            uint8_t b[16];
            for (int i = 0; i < 4; i++) put_be32(b + 4 * i, ks[i]);
            for (uint32_t i = 0; i < n; i++) data[i] ^= b[i];
            return;
        }
        for (int i = 0; i < 4; i++) {           /* whole words, in the data's own byte order */
            uint32_t d, k = ks[i];
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
            k = __builtin_bswap32(k);
#endif
            memcpy(&d, data + 4 * i, 4); d ^= k; memcpy(data + 4 * i, &d, 4);
        }
        n -= 16;
    }
}

/* ---- SHA-1 and HMAC-SHA1 ---- */
struct sha1 { uint32_t h[5]; uint8_t buf[64]; uint64_t len; };
static uint32_t rol(uint32_t x, int n) { return x << n | x >> (32 - n); }

static void sha1_block(struct sha1 *s, const uint8_t *p)
{
    uint32_t w[80], a = s->h[0], b = s->h[1], c = s->h[2], d = s->h[3], e = s->h[4], t;
    for (int i = 0; i < 16; i++) w[i] = be32(p + 4 * i);
    for (int i = 16; i < 80; i++) w[i] = rol(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
#define SHA1_STEP(f, k, i) t = rol(a, 5) + (f) + e + (k) + w[i]; e = d; d = c; c = rol(b, 30); b = a; a = t
    for (int i = 0; i < 20; i++) { SHA1_STEP(d ^ (b & (c ^ d)), 0x5a827999, i); }
    for (int i = 20; i < 40; i++) { SHA1_STEP(b ^ c ^ d, 0x6ed9eba1, i); }
    for (int i = 40; i < 60; i++) { SHA1_STEP((b & c) | (d & (b | c)), 0x8f1bbcdc, i); }
    for (int i = 60; i < 80; i++) { SHA1_STEP(b ^ c ^ d, 0xca62c1d6, i); }
#undef SHA1_STEP
    s->h[0] += a; s->h[1] += b; s->h[2] += c; s->h[3] += d; s->h[4] += e;
}
static void sha1_init(struct sha1 *s)
{
    static const uint32_t h0[5] = { 0x67452301, 0xefcdab89, 0x98badcfe, 0x10325476, 0xc3d2e1f0 };
    memcpy(s->h, h0, sizeof h0); s->len = 0;
}
/* Whole blocks are hashed straight from p; only a partial block is buffered. */
static void sha1_add(struct sha1 *s, const uint8_t *p, uint32_t n)
{
    uint32_t at = (uint32_t)(s->len % 64);
    s->len += n;
    if (at) {
        uint32_t take = 64 - at < n ? 64 - at : n;
        memcpy(s->buf + at, p, take); p += take; n -= take;
        if (at + take < 64) return;
        sha1_block(s, s->buf);
    }
    for (; n >= 64; p += 64, n -= 64) sha1_block(s, p);
    if (n) memcpy(s->buf, p, n);
}
static void sha1_end(struct sha1 *s, uint8_t out[20])
{
    uint64_t bits = s->len * 8; uint32_t at = (uint32_t)(s->len % 64);
    s->buf[at++] = 0x80;
    if (at > 56) { memset(s->buf + at, 0, 64 - at); sha1_block(s, s->buf); at = 0; }
    memset(s->buf + at, 0, 56 - at);
    for (int i = 0; i < 8; i++) s->buf[56 + i] = (uint8_t)(bits >> (56 - 8 * i));
    sha1_block(s, s->buf);
    for (int i = 0; i < 20; i++) out[i] = (uint8_t)(s->h[i / 4] >> (24 - 8 * (i % 4)));
}

/* HMAC-SHA1 with the key's padded blocks prepared once. */
struct hmac { struct sha1 inner, outer; };
static void hmac_init(struct hmac *h, const uint8_t *key, uint32_t n)
{
    uint8_t k[64] = { 0 }, ip[64], op[64];
    if (n > 64) { struct sha1 s; sha1_init(&s); sha1_add(&s, key, n); sha1_end(&s, k); } else memcpy(k, key, n);
    for (int i = 0; i < 64; i++) { ip[i] = k[i] ^ 0x36; op[i] = k[i] ^ 0x5c; }
    sha1_init(&h->inner); sha1_add(&h->inner, ip, 64);
    sha1_init(&h->outer); sha1_add(&h->outer, op, 64);
}
static void hmac_two(const struct hmac *h, const uint8_t *a, uint32_t an, const uint8_t *b, uint32_t bn, uint8_t out[20])
{
    struct sha1 s = h->inner; uint8_t inner[20];
    sha1_add(&s, a, an); if (bn) sha1_add(&s, b, bn); sha1_end(&s, inner);
    s = h->outer; sha1_add(&s, inner, 20); sha1_end(&s, out);
}

/* ---- SRTP ---- */
struct srtp_keys { struct aes cipher; struct hmac auth; uint8_t salt[14]; };
/* Keep authenticated history until the keys change, including after a microphone BYE. */
struct replay { uint64_t top, bits; uint32_t ssrc; };
struct streams { struct replay slot[8]; };
static inline struct replay *replay_stream(struct streams *r, uint32_t ssrc)
{
    for (unsigned i = 0; i < sizeof r->slot / sizeof r->slot[0]; i++)
        if (!r->slot[i].bits || r->slot[i].ssrc == ssrc) return &r->slot[i];
    return 0;
}
static inline int replay_accept(struct replay *r, uint32_t ssrc, uint64_t index)
{
    if (!r) return 0;
    if (!r->bits || index > r->top) {
        uint64_t d = index - r->top;
        r->bits = (d < 64 ? r->bits << d : 0) | 1;
        r->top = index; r->ssrc = ssrc;
    } else {
        uint64_t d = r->top - index;
        if (d >= 64 || (r->bits >> d & 1)) return 0;
        r->bits |= UINT64_C(1) << d;
    }
    return 1;
}
struct srtp {
    struct srtp_keys rtp, rtcp;
    uint32_t roc; uint16_t last_seq; int started;   /* sender side: the rollover counter follows our own sequence numbers */
    uint32_t rtcp_index;
    struct streams media_rx, control_rx;
};

/* RFC 3711 4.3.1: key derivation with key_derivation_rate 0. */
static void srtp_derive(const uint8_t master_key[16], const uint8_t master_salt[14], uint8_t label, uint8_t *out, uint32_t n)
{
    struct aes a; uint8_t iv[16] = { 0 };
    aes_init(&a, master_key);
    memcpy(iv, master_salt, 14);
    iv[7] ^= label;                         /* key_id = label || 48-bit index (0), aligned to the right of the salt */
    memset(out, 0, n);
    aes_ctr(&a, iv, out, n);
}
static void srtp_keys(struct srtp_keys *k, const uint8_t key[16], const uint8_t salt[14], uint8_t base)
{
    uint8_t e[16], s[20];
    srtp_derive(key, salt, base, e, 16); aes_init(&k->cipher, e);
    srtp_derive(key, salt, base + 1, s, 20); hmac_init(&k->auth, s, 20);
    srtp_derive(key, salt, base + 2, k->salt, 14);
}
static void srtp_init(struct srtp *s, const uint8_t key[16], const uint8_t salt[14])
{
    memset(s, 0, sizeof *s);
    srtp_keys(&s->rtp, key, salt, 0);
    srtp_keys(&s->rtcp, key, salt, 3);
}

/* A repeated Setup Endpoints can reuse the same inbound keys with new outbound SSRCs. */
struct direct_keys { struct srtp ctx; uint8_t key[16], salt[14]; int set; };
static inline void direct_rekey(struct direct_keys *d, const uint8_t key[16], const uint8_t salt[14])
{
    if (!d->set || memcmp(d->key, key, 16) || memcmp(d->salt, salt, 14)) {
        srtp_init(&d->ctx, key, salt);
        memcpy(d->key, key, 16); memcpy(d->salt, salt, 14); d->set = 1;
    } else {
        d->ctx.started = 0; d->ctx.roc = d->ctx.rtcp_index = 0;
    }
}

/* IV = (salt << 16) ^ (ssrc << 64) ^ (index << 16). */
static void srtp_iv(uint8_t iv[16], const uint8_t salt[14], uint32_t ssrc, uint64_t index)
{
    memset(iv, 0, 16); memcpy(iv, salt, 14);
    for (int i = 0; i < 4; i++) iv[4 + i] ^= (uint8_t)(ssrc >> (24 - 8 * i));
    for (int i = 0; i < 6; i++) iv[8 + i] ^= (uint8_t)(index >> (40 - 8 * i));
}

/* Encrypts an RTP packet in place and appends the 10-byte tag. buf must have 10 spare bytes.
 * Returns the new length. Header: 12 bytes plus CSRCs and extension, as RFC 3550 lays them out. */
static uint32_t srtp_protect(struct srtp *s, uint8_t *buf, uint32_t n)
{
    uint32_t hl = 12 + 4 * (buf[0] & 0x0f), ssrc = (uint32_t)buf[8] << 24 | buf[9] << 16 | buf[10] << 8 | buf[11];
    uint16_t seq = (uint16_t)(buf[2] << 8 | buf[3]);
    if (buf[0] & 0x10) hl += 4 + 4 * (buf[hl + 2] << 8 | buf[hl + 3]);
    if (s->started && seq < s->last_seq && s->last_seq - seq > 0x8000) s->roc++;
    s->started = 1; s->last_seq = seq;
    uint8_t iv[16], tag[20], roc[4] = { (uint8_t)(s->roc >> 24), (uint8_t)(s->roc >> 16), (uint8_t)(s->roc >> 8), (uint8_t)s->roc };
    srtp_iv(iv, s->rtp.salt, ssrc, (uint64_t)s->roc << 16 | seq);
    aes_ctr(&s->rtp.cipher, iv, buf + hl, n - hl);
    hmac_two(&s->rtp.auth, buf, n, roc, 4, tag);
    memcpy(buf + n, tag, 10);
    return n + 10;
}

/* Encrypts an RTCP compound packet in place: everything after the first 8 bytes, then E|index and the tag.
 * buf must have 14 spare bytes. Returns the new length. */
static uint32_t srtcp_protect(struct srtp *s, uint8_t *buf, uint32_t n)
{
    uint32_t ssrc = (uint32_t)buf[4] << 24 | buf[5] << 16 | buf[6] << 8 | buf[7], index = s->rtcp_index++ & 0x7fffffff;
    uint8_t iv[16], tag[20];
    srtp_iv(iv, s->rtcp.salt, ssrc, index);
    aes_ctr(&s->rtcp.cipher, iv, buf + 8, n - 8);
    buf[n] = (uint8_t)(0x80 | index >> 24); buf[n + 1] = (uint8_t)(index >> 16); buf[n + 2] = (uint8_t)(index >> 8); buf[n + 3] = (uint8_t)index;
    hmac_two(&s->rtcp.auth, buf, n + 4, 0, 0, tag);
    memcpy(buf + n + 4, tag, 10);
    return n + 14;
}

/* RTP and RTCP share a socket. Both have a second header byte. */
static inline int rtp_kind(const uint8_t *b, uint32_t n)
{
    if (n < 2) return -1;
    return b[1] >= 200 && b[1] <= 207;
}

/* Checks an SRTP packet's tag and decrypts it in place (RFC 3711 3.3, the index estimated as in
 * appendix A). Returns the RTP length without its tag and padding, or 0 on failure. */
static inline uint32_t srtp_unprotect(struct srtp *s, uint8_t *buf, uint32_t n)
{
    if (n < 12 + 10) return 0;
    uint32_t hl = 12 + 4 * (buf[0] & 0x0f), body = n - 10, ssrc = (uint32_t)buf[8] << 24 | buf[9] << 16 | buf[10] << 8 | buf[11];
    if (buf[0] & 0x10) { if (hl + 4 > body) return 0; hl += 4 + 4 * (buf[hl + 2] << 8 | buf[hl + 3]); }
    if (hl > body) return 0;
    uint16_t seq = (uint16_t)(buf[2] << 8 | buf[3]);
    struct replay *rx = replay_stream(&s->media_rx, ssrc);
    if (!rx) return 0;
    uint32_t v = (uint32_t)(rx->top >> 16);
    uint16_t last = (uint16_t)rx->top;
    if (rx->bits) {
        if ((int)seq - last > 0x8000) { if (!v) return 0; v--; }
        else if ((int)last - seq > 0x8000) v++;
    }
    uint8_t roc[4] = { (uint8_t)(v >> 24), (uint8_t)(v >> 16), (uint8_t)(v >> 8), (uint8_t)v }, tag[20], iv[16];
    hmac_two(&s->rtp.auth, buf, body, roc, 4, tag);
    if (memcmp(tag, buf + body, 10)) return 0;
    srtp_iv(iv, s->rtp.salt, ssrc, (uint64_t)v << 16 | seq);
    aes_ctr(&s->rtp.cipher, iv, buf + hl, body - hl);
    if (buf[0] & 0x20) {
        uint32_t pad = buf[body - 1];
        if (!pad || pad > body - hl) return 0;
        body -= pad;
    }
    return replay_accept(rx, ssrc, (uint64_t)v << 16 | seq) ? body : 0;
}

/* Checks an SRTCP packet's tag and decrypts it in place. Returns the RTCP length, or 0 if it is not ours. */
static uint32_t srtcp_unprotect(struct srtp *s, uint8_t *buf, uint32_t n)
{
    if (n < 8 + 14) return 0;
    uint32_t body = n - 14, ssrc = (uint32_t)buf[4] << 24 | buf[5] << 16 | buf[6] << 8 | buf[7];
    uint32_t index = (uint32_t)(buf[body] & 0x7f) << 24 | buf[body + 1] << 16 | buf[body + 2] << 8 | buf[body + 3];
    uint8_t iv[16], tag[20];
    hmac_two(&s->rtcp.auth, buf, n - 10, 0, 0, tag);
    if (memcmp(tag, buf + n - 10, 10)) return 0;
    if (!replay_accept(replay_stream(&s->control_rx, ssrc), ssrc, index)) return 0;
    if (buf[body] & 0x80) { srtp_iv(iv, s->rtcp.salt, ssrc, index); aes_ctr(&s->rtcp.cipher, iv, buf + 8, body - 8); }
    return body;
}
#endif
