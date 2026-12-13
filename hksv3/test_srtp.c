/* Checks srtp.h against published test vectors: FIPS-197 (AES), FIPS 180 (SHA-1), RFC 2202
 * (HMAC-SHA1), RFC 3711 appendix B (AES counter mode and SRTP key derivation) and libsrtp's
 * known-answer SRTP and SRTCP packets, and against the byte-wise code srtp.h used before.
 *     cc -O2 -o /tmp/test_srtp hksv3/test_srtp.c && /tmp/test_srtp [bench] */
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include "srtp.h"

static int failures;

/* ---- the byte-wise AES, SHA-1 and SRTP protect srtp.h had before, as a reference ---- */
struct aes_old { uint8_t rk[176]; };
static void aes_old_init(struct aes_old *a, const uint8_t key[16])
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
static void aes_old_block(const struct aes_old *a, const uint8_t in[16], uint8_t out[16])
{
    uint8_t s[16];
    for (int i = 0; i < 16; i++) s[i] = in[i] ^ a->rk[i];
    for (int round = 1; round <= 10; round++) {
        uint8_t t[16];
        for (int i = 0; i < 16; i++) t[i] = aes_sbox[s[(i + 4 * (i % 4)) % 16]];
        if (round < 10)
            for (int c = 0; c < 4; c++) {
                uint8_t *m = t + 4 * c, a0 = m[0], a1 = m[1], a2 = m[2], a3 = m[3], all = a0 ^ a1 ^ a2 ^ a3;
                m[0] ^= all ^ xtime(a0 ^ a1); m[1] ^= all ^ xtime(a1 ^ a2);
                m[2] ^= all ^ xtime(a2 ^ a3); m[3] ^= all ^ xtime(a3 ^ a0);
            }
        for (int i = 0; i < 16; i++) s[i] = t[i] ^ a->rk[16 * round + i];
    }
    memcpy(out, s, 16);
}
static void aes_old_ctr(const struct aes_old *a, const uint8_t iv[16], uint8_t *data, uint32_t n)
{
    uint8_t ctr[16], ks[16];
    memcpy(ctr, iv, 16);
    for (uint32_t off = 0; off < n; off += 16) {
        aes_old_block(a, ctr, ks);
        for (uint32_t i = 0; i < 16 && off + i < n; i++) data[off + i] ^= ks[i];
        for (int i = 15; i >= 0 && !++ctr[i]; i--) ;
    }
}
static void sha1_old_add(struct sha1 *s, const uint8_t *p, uint32_t n)
{
    while (n) {
        uint32_t at = (uint32_t)(s->len % 64), take = 64 - at < n ? 64 - at : n;
        memcpy(s->buf + at, p, take); s->len += take; p += take; n -= take;
        if (s->len % 64 == 0) sha1_block(s, s->buf);
    }
}
static void sha1_old_end(struct sha1 *s, uint8_t out[20])
{
    uint64_t bits = s->len * 8; uint8_t pad = 0x80, z = 0, l[8];
    sha1_old_add(s, &pad, 1);
    while (s->len % 64 != 56) sha1_old_add(s, &z, 1);
    for (int i = 0; i < 8; i++) l[i] = (uint8_t)(bits >> (56 - 8 * i));
    sha1_old_add(s, l, 8);
    for (int i = 0; i < 20; i++) out[i] = (uint8_t)(s->h[i / 4] >> (24 - 8 * (i % 4)));
}
/* The old sha1_block, with its branches inside the loop. */
static void sha1_old_block(uint32_t h[5], const uint8_t *p)
{
    uint32_t w[80], a = h[0], b = h[1], c = h[2], d = h[3], e = h[4];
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
    h[0] += a; h[1] += b; h[2] += c; h[3] += d; h[4] += e;
}
struct old_keys { struct aes_old cipher; struct sha1 inner, outer; uint8_t salt[14]; };
static void old_derive(const uint8_t mk[16], const uint8_t ms[14], uint8_t label, uint8_t *out, uint32_t n)
{
    struct aes_old a; uint8_t iv[16] = { 0 };
    aes_old_init(&a, mk); memcpy(iv, ms, 14); iv[7] ^= label; memset(out, 0, n); aes_old_ctr(&a, iv, out, n);
}
static void old_keys_init(struct old_keys *k, const uint8_t mk[16], const uint8_t ms[14], uint8_t base)
{
    uint8_t e[16], s[20], ip[64] = { 0 }, op[64] = { 0 };
    old_derive(mk, ms, base, e, 16); aes_old_init(&k->cipher, e);
    old_derive(mk, ms, base + 1, s, 20);
    for (int i = 0; i < 64; i++) { ip[i] = (uint8_t)((i < 20 ? s[i] : 0) ^ 0x36); op[i] = (uint8_t)((i < 20 ? s[i] : 0) ^ 0x5c); }
    sha1_init(&k->inner); sha1_old_add(&k->inner, ip, 64); sha1_init(&k->outer); sha1_old_add(&k->outer, op, 64);
    old_derive(mk, ms, base + 2, k->salt, 14);
}
static void old_tag(const struct old_keys *k, const uint8_t *a, uint32_t an, const uint8_t *b, uint32_t bn, uint8_t out[20])
{
    struct sha1 s = k->inner; uint8_t in[20];
    sha1_old_add(&s, a, an); if (bn) sha1_old_add(&s, b, bn); sha1_old_end(&s, in);
    s = k->outer; sha1_old_add(&s, in, 20); sha1_old_end(&s, out);
}
static uint32_t old_protect(const struct old_keys *k, uint8_t *buf, uint32_t n)   /* roc 0 */
{
    uint32_t hl = 12 + 4 * (buf[0] & 0x0f), ssrc = (uint32_t)buf[8] << 24 | buf[9] << 16 | buf[10] << 8 | buf[11];
    uint16_t seq = (uint16_t)(buf[2] << 8 | buf[3]);
    uint8_t iv[16], tag[20], roc[4] = { 0 };
    srtp_iv(iv, k->salt, ssrc, seq); aes_old_ctr(&k->cipher, iv, buf + hl, n - hl);
    old_tag(k, buf, n, roc, 4, tag); memcpy(buf + n, tag, 10);
    return n + 10;
}
static uint32_t old_rtcp_protect(const struct old_keys *k, uint32_t index, uint8_t *buf, uint32_t n)
{
    uint32_t ssrc = (uint32_t)buf[4] << 24 | buf[5] << 16 | buf[6] << 8 | buf[7];
    uint8_t iv[16], tag[20];
    srtp_iv(iv, k->salt, ssrc, index); aes_old_ctr(&k->cipher, iv, buf + 8, n - 8);
    buf[n] = (uint8_t)(0x80 | index >> 24); buf[n + 1] = (uint8_t)(index >> 16); buf[n + 2] = (uint8_t)(index >> 8); buf[n + 3] = (uint8_t)index;
    old_tag(k, buf, n + 4, 0, 0, tag); memcpy(buf + n + 4, tag, 10);
    return n + 14;
}

static uint64_t rng = 0x9e3779b97f4a7c15u;
static uint32_t rnd(void) { rng ^= rng << 13; rng ^= rng >> 7; rng ^= rng << 17; return (uint32_t)rng; }
static void fill(uint8_t *p, uint32_t n) { for (uint32_t i = 0; i < n; i++) p[i] = (uint8_t)rnd(); }

/* The new code against the old on random keys, blocks, packets of every length to 1500 and unaligned buffers. */
static void against_old(void)
{
    int bad = 0;
    for (int i = 0; i < 2000; i++) {
        uint8_t k[16], in[16], a1[16], a2[16]; struct aes a; struct aes_old o;
        fill(k, 16); fill(in, 16); aes_init(&a, k); aes_old_init(&o, k);
        aes_block(&a, in, a1); aes_old_block(&o, in, a2);
        bad += !!memcmp(a1, a2, 16);
    }
    printf("%s AES matches the byte-wise AES on 2000 random keys and blocks\n", bad ? "FAIL" : "ok  "); failures += bad;
    bad = 0;
    for (int i = 0; i < 300; i++) {                         /* SHA-1 fed in random pieces, against the old feeding */
        static uint8_t m[3000]; uint32_t n = rnd() % sizeof m; uint8_t d1[20], d2[20]; struct sha1 s1, s2;
        fill(m, n); sha1_init(&s1); sha1_init(&s2);
        for (uint32_t at = 0; at < n;) { uint32_t take = rnd() % 150; if (take > n - at) take = n - at; sha1_add(&s1, m + at, take); at += take; }
        sha1_old_add(&s2, m, n); sha1_old_end(&s2, d2); sha1_end(&s1, d1);
        uint32_t h[5] = { 0x67452301, 0xefcdab89, 0x98badcfe, 0x10325476, 0xc3d2e1f0 };
        if (n >= 64) { sha1_old_block(h, m); struct sha1 t; sha1_init(&t); sha1_block(&t, m); bad += !!memcmp(h, t.h, sizeof h); }
        bad += !!memcmp(d1, d2, 20);
    }
    printf("%s SHA-1 matches the old one on 300 random messages fed in pieces\n", bad ? "FAIL" : "ok  "); failures += bad;
    bad = 0;
    static uint8_t p1[1600 + 3], p2[1600 + 3];
    for (uint32_t len = 1; len <= 1500; len++) {
        uint8_t mk[16], ms[14]; fill(mk, 16); fill(ms, 14);
        struct srtp s; struct old_keys ok, okc; srtp_init(&s, mk, ms); old_keys_init(&ok, mk, ms, 0); old_keys_init(&okc, mk, ms, 3);
        uint32_t off = len % 4, n = len < 12 ? 12 : len;    /* an RTP packet needs its 12-byte header */
        uint8_t *a = p1 + off, *b = p2 + off;
        fill(a, n); a[0] = (uint8_t)(0x80 | (rnd() % 3 == 0 && n >= 24 ? 2 : 0)); memcpy(b, a, n);
        uint32_t r1 = srtp_protect(&s, a, n), r2 = old_protect(&ok, b, n);
        bad += r1 != r2 || memcmp(a, b, r1);
        uint32_t m = len < 8 ? 8 : len, idx = rnd() & 0x7fffffff;
        fill(a, m); memcpy(b, a, m); s.rtcp_index = idx;
        r1 = srtcp_protect(&s, a, m); r2 = old_rtcp_protect(&okc, idx, b, m);
        bad += r1 != r2 || memcmp(a, b, r1);
    }
    printf("%s SRTP and SRTCP match the byte-wise code byte for byte, lengths 1 to 1500\n", bad ? "FAIL" : "ok  "); failures += bad;
}

static double now_s(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec / 1e9; }
static void bench(void)
{
    uint8_t mk[16], ms[14], pkt[1200 + 10]; fill(mk, 16); fill(ms, 14);
    struct srtp s; struct old_keys ok; srtp_init(&s, mk, ms); old_keys_init(&ok, mk, ms, 0);
    const uint32_t n = 1190, reps = 20000; volatile uint32_t sink = 0;
    fill(pkt, n); pkt[0] = 0x80;
    double t0 = now_s();
    for (uint32_t i = 0; i < reps; i++) sink += srtp_protect(&s, pkt, n);
    double t1 = now_s();
    for (uint32_t i = 0; i < reps / 4; i++) sink += old_protect(&ok, pkt, n);
    double t2 = now_s();
    double nw = (t1 - t0) / reps / n * 1e9, od = (t2 - t1) / (reps / 4) / n * 1e9;
    printf("srtp_protect on %u-byte packets: new %.2f ns/byte, old %.2f ns/byte, %.1fx (sink %u)\n", n, nw, od, od / nw, sink);
}

static void unhex(const char *h, uint8_t *out) { for (; h[0] && h[1]; h += 2) sscanf(h, "%2hhx", out++); }
static void check(const char *name, const uint8_t *got, const char *want_hex)
{
    uint8_t want[128]; size_t n = strlen(want_hex) / 2;
    unhex(want_hex, want);
    int ok = !memcmp(got, want, n);
    printf("%s %s\n", ok ? "ok  " : "FAIL", name);
    if (!ok) { failures++; printf("     got  "); for (size_t i = 0; i < n; i++) printf("%02x", got[i]); printf("\n     want %s\n", want_hex); }
}

int main(int argc, char **argv)
{
    if (argc > 1 && !strcmp(argv[1], "bench")) { bench(); return 0; }
    uint8_t k[16], b[64], out[20];
    struct aes a;

    unhex("000102030405060708090a0b0c0d0e0f", k); unhex("00112233445566778899aabbccddeeff", b);
    aes_init(&a, k); aes_block(&a, b, out);
    check("AES-128 FIPS-197 C.1", out, "69c4e0d86a7b0430d8cdb78070b4c55a");

    struct sha1 s;
    sha1_init(&s); sha1_add(&s, (const uint8_t *)"abc", 3); sha1_end(&s, out);
    check("SHA-1 abc", out, "a9993e364706816aba3e25717850c26c9cd0d89d");
    const char *two = "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";
    sha1_init(&s); sha1_add(&s, (const uint8_t *)two, (uint32_t)strlen(two)); sha1_end(&s, out);
    check("SHA-1 two blocks", out, "84983e441c3bd26ebaae4aa1f95129e5e54670f1");
    sha1_init(&s); memset(b, 'a', 64); for (int i = 0; i < 15625; i++) sha1_add(&s, b, 64); sha1_end(&s, out);
    check("SHA-1 a million a", out, "34aa973cd4c4daa4f61eeb2bdbad27316534016f");

    struct hmac h; uint8_t key[80];
    memset(key, 0x0b, 20); hmac_init(&h, key, 20); hmac_two(&h, (const uint8_t *)"Hi There", 8, 0, 0, out);
    check("HMAC-SHA1 RFC 2202 1", out, "b617318655057264e28bc0b6fb378c8ef146be00");
    hmac_init(&h, (const uint8_t *)"Jefe", 4); hmac_two(&h, (const uint8_t *)"what do ya ", 11, (const uint8_t *)"want for nothing?", 17, out);
    check("HMAC-SHA1 RFC 2202 2 (in two parts)", out, "effcdf6ae5eb2fa2d27416d5f184df9c259a7c79");
    memset(key, 0xaa, 80); hmac_init(&h, key, 80);
    hmac_two(&h, (const uint8_t *)"Test Using Larger Than Block-Size Key - Hash Key First", 54, 0, 0, out);
    check("HMAC-SHA1 RFC 2202 6 (long key)", out, "aa4ae5e15272d00e95705637ce8a3b55ed402112");

    /* RFC 3711 B.2: keystream for session key 2B7E..., salt F0F1...FD, SSRC 0, index 0. */
    uint8_t salt[14], iv[16];
    unhex("2B7E151628AED2A6ABF7158809CF4F3C", k); unhex("F0F1F2F3F4F5F6F7F8F9FAFBFCFD", salt);
    aes_init(&a, k); srtp_iv(iv, salt, 0, 0);
    check("SRTP IV B.2", iv, "F0F1F2F3F4F5F6F7F8F9FAFBFCFD0000");
    uint32_t n = 0xff02 * 16; uint8_t *ks = calloc(1, n);
    aes_ctr(&a, iv, ks, n);
    check("AES-CM B.2 block 0000", ks, "E03EAD0935C95E80E166B16DD92B4EB4");
    check("AES-CM B.2 block 0001", ks + 16, "D23513162B02D0F72A43A2FE4A5F97AB");
    check("AES-CM B.2 block 0002", ks + 32, "41E95B3BB0A2E8DD477901E4FCA894C0");
    check("AES-CM B.2 block FEFF", ks + 0xfeff * 16, "EC8CDF7398607CB0F2D21675EA9EA1E4");
    check("AES-CM B.2 block FF00", ks + 0xff00 * 16, "362B7C3C6773516318A077D7FC5073AE");
    check("AES-CM B.2 block FF01", ks + 0xff01 * 16, "6A2CC3787889374FBEB4C81B17BA6C44");
    free(ks);

    /* RFC 3711 B.3: key derivation. */
    uint8_t mk[16], ms[14], d[20];
    unhex("E1F97A0D3E018BE0D64FA32C06DE4139", mk); unhex("0EC675AD498AFEEBB6960B3AABE6", ms);
    srtp_derive(mk, ms, 0, d, 16); check("SRTP cipher key B.3", d, "C61E7A93744F39EE10734AFE3FF7A087");
    srtp_derive(mk, ms, 2, d, 14); check("SRTP cipher salt B.3", d, "30CBBC08863D8C85D49DB34A9AE1");
    srtp_derive(mk, ms, 1, d, 20); check("SRTP auth key B.3", d, "CEBE321F6FF7716B6FD4AB49AF256A156D38BAA4");

    /* libsrtp's own known-answer packets for this suite (test/srtp_driver.c), key and salt as B.3. */
    struct srtp ctx; uint8_t pkt[64];
    srtp_init(&ctx, mk, ms);
    unhex("800f1234decafbadcafebabeabababababababababababababababab", pkt);
    uint32_t len = srtp_protect(&ctx, pkt, 28);
    check("SRTP packet, libsrtp vector", pkt, "800f1234decafbadcafebabe4e55dc4ce79978d88ca4d215949d2402b78d6acc99ea179b8dbb");
    if (len != 38) { printf("FAIL SRTP length %u\n", len); failures++; }
    ctx.rtcp_index = 1;
    unhex("81c8000bcafebabeabababababababababababababababab", pkt);
    len = srtcp_protect(&ctx, pkt, 24);
    check("SRTCP packet, libsrtp vector", pkt, "81c8000bcafebabe7128035be487b9bdbef89041f977a5a880000001993e08cd54d6c1230798");
    if (len != 38) { printf("FAIL SRTCP length %u\n", len); failures++; }
    uint8_t sent[64]; memcpy(sent, pkt, 38);
    len = srtcp_unprotect(&ctx, pkt, len);
    check("SRTCP packet decrypted again", pkt, "81c8000bcafebabeabababababababababababababababab");
    if (len != 24) { printf("FAIL SRTCP decrypted length %u\n", len); failures++; }
    if (srtcp_unprotect(&ctx, sent, 38)) failures++;
    sent[9] ^= 1;
    if (srtcp_unprotect(&ctx, sent, 38)) { printf("FAIL SRTCP accepted a changed packet\n"); failures++; }

    /* SRTP the other way: libsrtp's packet back to its plaintext, a wrapped sequence number, a changed tag */
    struct srtp rxc; srtp_init(&rxc, mk, ms);
    unhex("800f1234decafbadcafebabe4e55dc4ce79978d88ca4d215949d2402b78d6acc99ea179b8dbb", pkt);
    len = srtp_unprotect(&rxc, pkt, 38);
    check("SRTP packet decrypted again, libsrtp vector", pkt, "800f1234decafbadcafebabeabababababababababababababababab");
    if (len != 28) { printf("FAIL SRTP decrypted length %u\n", len); failures++; }
    struct srtp txc; srtp_init(&rxc, mk, ms); srtp_init(&txc, mk, ms); uint32_t ok_count = 0;
    for (uint32_t i = 0; i < 6; i++) {                      /* 0xfffd .. 0x0002: the rollover counter has to step */
        uint16_t sq = (uint16_t)(0xfffd + i);
        uint8_t p2[64] = { 0x80, 0x6e, (uint8_t)(sq >> 8), (uint8_t)sq, 0, 0, 0, 1, 0x12, 0x34, 0x56, 0x78 };
        for (int k = 12; k < 40; k++) p2[k] = (uint8_t)(i + k);
        uint32_t pn = srtp_protect(&txc, p2, 40);
        uint32_t back = srtp_unprotect(&rxc, p2, pn);
        int same = back == 40; for (int k = 12; k < 40 && same; k++) same = p2[k] == (uint8_t)(i + k);
        ok_count += (uint32_t)same;
    }
    printf("%s SRTP across a sequence-number wrap: %u of 6 opened\n", ok_count == 6 ? "ok  " : "FAIL", ok_count); if (ok_count != 6) failures++;
    unhex("800f1234decafbadcafebabe4e55dc4ce79978d88ca4d215949d2402b78d6acc99ea179b8dbb", pkt); pkt[37] ^= 1;
    if (srtp_unprotect(&rxc, pkt, 38)) { printf("FAIL SRTP accepted a changed tag\n"); failures++; } else printf("ok   SRTP refuses a changed tag\n");

    for (int rtcp = 0; rtcp < 2; rtcp++) {
        const int indexes[] = {100, 98, 99, 98, 36, 100, 100};
        srtp_init(&rxc, mk, ms);
        for (unsigned i = 0; i < sizeof indexes / sizeof indexes[0]; i++) {
            memset(pkt, 0, 16); pkt[0] = 0x80; pkt[3] = indexes[i]; pkt[7] = pkt[11] = i == 5;
            txc.rtcp_index = indexes[i]; txc.roc = txc.started = 0;
            len = rtcp ? srtcp_protect(&txc, pkt, 16) : srtp_protect(&txc, pkt, 16);
            memcpy(sent, pkt, len); sent[len - 1] ^= 1;
            if (rtcp ? srtcp_unprotect(&rxc, sent, len) : srtp_unprotect(&rxc, sent, len)) failures++;
            int opened = rtcp ? srtcp_unprotect(&rxc, pkt, len) : srtp_unprotect(&rxc, pkt, len);
            if (!!opened != (i < 3 || i == 5)) failures++;
        }
    }

    struct direct_keys direct = { 0 };
    direct_rekey(&direct, mk, ms);
    srtp_init(&txc, mk, ms);
    memset(pkt, 0, 16); pkt[0] = 0x80;
    len = srtp_protect(&txc, pkt, 16); memcpy(sent, pkt, len);
    if (!srtp_unprotect(&direct.ctx, pkt, len)) failures++;
    direct_rekey(&direct, mk, ms);
    if (srtp_unprotect(&direct.ctx, sent, len)) failures++;
    ms[0] ^= 1; direct_rekey(&direct, mk, ms); srtp_init(&txc, mk, ms);
    len = srtp_protect(&txc, pkt, 16);
    if (!srtp_unprotect(&direct.ctx, pkt, len)) failures++;

    pkt[1] = 200;
    if (rtp_kind(pkt, 1) != -1 || rtp_kind(pkt, 2) != 1) failures++;
    for (unsigned pad = 0; pad <= 5; pad++) {
        memset(pkt, 0, 16); pkt[0] = 0xa0; pkt[15] = pad;
        srtp_init(&txc, mk, ms);
        len = srtp_protect(&txc, pkt, 16);
        if (srtp_unprotect(&txc, pkt, len) != (pad && pad <= 4 ? 16 - pad : 0)) failures++;
    }
    against_old();
    printf(failures ? "%d failed\n" : "all passed\n", failures);
    return failures != 0;
}
