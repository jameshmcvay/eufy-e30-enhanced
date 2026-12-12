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

struct aes { uint8_t rk[176]; };

static void aes_init(struct aes *a, const uint8_t key[16])
{
    uint8_t rcon = 1;
    memcpy(a->rk, key, 16);
    for (int i = 16; i < 176; i += 4) {
        uint8_t t[4] = { a->rk[i - 4], a->rk[i - 3], a->rk[i - 2], a->rk[i - 1] };
        if (i % 16 == 0) {
            uint8_t u = t[0];
            t[0] = aes_sbox[t[1]] ^ rcon; t[1] = aes_sbox[t[2]]; t[2] = aes_sbox[t[3]]; t[3] = aes_sbox[u];
            rcon = (uint8_t)(rcon << 1 ^ (rcon & 0x80 ? 0x1b : 0));
        }
        for (int j = 0; j < 4; j++) a->rk[i + j] = a->rk[i - 16 + j] ^ t[j];
    }
}

static uint8_t xtime(uint8_t x) { return (uint8_t)(x << 1 ^ (x & 0x80 ? 0x1b : 0)); }

static void aes_block(const struct aes *a, const uint8_t in[16], uint8_t out[16])
{
    uint8_t s[16];
    for (int i = 0; i < 16; i++) s[i] = in[i] ^ a->rk[i];
    for (int round = 1; round <= 10; round++) {
        uint8_t t[16];
        for (int i = 0; i < 16; i++) t[i] = aes_sbox[s[(i + 4 * (i % 4)) % 16]];   /* SubBytes and ShiftRows */
        if (round < 10)
            for (int c = 0; c < 4; c++) {                                         /* MixColumns */
                uint8_t *m = t + 4 * c, a0 = m[0], a1 = m[1], a2 = m[2], a3 = m[3], all = a0 ^ a1 ^ a2 ^ a3;
                m[0] ^= all ^ xtime(a0 ^ a1); m[1] ^= all ^ xtime(a1 ^ a2);
                m[2] ^= all ^ xtime(a2 ^ a3); m[3] ^= all ^ xtime(a3 ^ a0);
            }
        for (int i = 0; i < 16; i++) s[i] = t[i] ^ a->rk[16 * round + i];
    }
    memcpy(out, s, 16);
}

/* XOR n bytes of data with the AES counter-mode keystream that starts at iv (the counter is the last 16 bits). */
static void aes_ctr(const struct aes *a, const uint8_t iv[16], uint8_t *data, uint32_t n)
{
    uint8_t ctr[16], ks[16];
    memcpy(ctr, iv, 16);
    for (uint32_t off = 0; off < n; off += 16) {
        aes_block(a, ctr, ks);
        for (uint32_t i = 0; i < 16 && off + i < n; i++) data[off + i] ^= ks[i];
        for (int i = 15; i >= 0 && !++ctr[i]; i--) ;
    }
}

/* ---- SHA-1 and HMAC-SHA1 ---- */
struct sha1 { uint32_t h[5]; uint8_t buf[64]; uint64_t len; };
static uint32_t rol(uint32_t x, int n) { return x << n | x >> (32 - n); }

static void sha1_block(struct sha1 *s, const uint8_t *p)
{
    uint32_t w[80], a = s->h[0], b = s->h[1], c = s->h[2], d = s->h[3], e = s->h[4];
    for (int i = 0; i < 16; i++) w[i] = (uint32_t)p[4 * i] << 24 | p[4 * i + 1] << 16 | p[4 * i + 2] << 8 | p[4 * i + 3];
    for (int i = 16; i < 80; i++) w[i] = rol(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
    for (int i = 0; i < 80; i++) {
        uint32_t f, k;
        if (i < 20) { f = (b & c) | (~b & d); k = 0x5a827999; }
        else if (i < 40) { f = b ^ c ^ d; k = 0x6ed9eba1; }
        else if (i < 60) { f = (b & c) | (b & d) | (c & d); k = 0x8f1bbcdc; }
        else { f = b ^ c ^ d; k = 0xca62c1d6; }
        uint32_t t = rol(a, 5) + f + e + k + w[i];
        e = d; d = c; c = rol(b, 30); b = a; a = t;
    }
    s->h[0] += a; s->h[1] += b; s->h[2] += c; s->h[3] += d; s->h[4] += e;
}
static void sha1_init(struct sha1 *s)
{
    static const uint32_t h0[5] = { 0x67452301, 0xefcdab89, 0x98badcfe, 0x10325476, 0xc3d2e1f0 };
    memcpy(s->h, h0, sizeof h0); s->len = 0;
}
static void sha1_add(struct sha1 *s, const uint8_t *p, uint32_t n)
{
    while (n) {
        uint32_t at = (uint32_t)(s->len % 64), take = 64 - at < n ? 64 - at : n;
        memcpy(s->buf + at, p, take); s->len += take; p += take; n -= take;
        if (s->len % 64 == 0) sha1_block(s, s->buf);
    }
}
static void sha1_end(struct sha1 *s, uint8_t out[20])
{
    uint64_t bits = s->len * 8; uint8_t pad = 0x80, z = 0, l[8];
    sha1_add(s, &pad, 1);
    while (s->len % 64 != 56) sha1_add(s, &z, 1);
    for (int i = 0; i < 8; i++) l[i] = (uint8_t)(bits >> (56 - 8 * i));
    sha1_add(s, l, 8);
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
