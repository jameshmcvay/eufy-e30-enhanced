/* SFrame, see sframe.h. */
#include "sframe.h"
#include <string.h>
#include <mbedtls/aes.h>
#include <mbedtls/hkdf.h>
#include <mbedtls/md.h>

static void be(uint8_t *out, uint64_t v, int n) { for (int i = n - 1; i >= 0; i--) { out[i] = (uint8_t)v; v >>= 8; } }

int sframe_stream_key(uint8_t out[64], const uint8_t *group, size_t n, uint32_t ssrc)
{
    static const char label[] = "SFrame 1.0 RTP Stream";
    uint8_t salt[4]; be(salt, ssrc, 4);
    return mbedtls_hkdf(mbedtls_md_info_from_type(MBEDTLS_MD_SHA512), salt, 4, group, n,
                        (const uint8_t *)label, sizeof label - 1, out, 64) ? -1 : 0;
}

int sframe_keys(struct sframe_keys *k, int suite, const uint8_t *base, size_t n, uint64_t kid)
{
    memset(k, 0, sizeof *k);
    int sha512 = suite >= 6;
    switch (suite) {
    case 1: case 6: k->nt = 10; break;
    case 2: case 7: k->nt = 8; break;
    case 3: case 8: k->nt = 4; break;
    default: return -1;                                 /* the GCM suites are not used */
    }
    k->suite = suite; k->kid = kid; k->nka = sha512 ? 32 : 16; k->nh = sha512 ? 64 : 32;
    const mbedtls_md_info_t *md = mbedtls_md_info_from_type(sha512 ? MBEDTLS_MD_SHA512 : MBEDTLS_MD_SHA256);
    uint8_t label[40], key[96];
    size_t kl = 0;
    static const char key_label[] = "SFrame 1.0 Secret key ", salt_label[] = "SFrame 1.0 Secret salt ";
    memcpy(label, key_label, sizeof key_label - 1); kl = sizeof key_label - 1;
    be(label + kl, kid, 8); be(label + kl + 8, (uint64_t)suite, 2);
    if (mbedtls_hkdf(md, 0, 0, base, n, label, kl + 10, key, k->nka + k->nh)) return -1;
    memcpy(k->enc, key, k->nka); memcpy(k->auth, key + k->nka, k->nh);
    memcpy(label, salt_label, sizeof salt_label - 1); kl = sizeof salt_label - 1;
    be(label + kl, kid, 8); be(label + kl + 8, (uint64_t)suite, 2);
    return mbedtls_hkdf(md, 0, 0, base, n, label, kl + 10, k->salt, 12) ? -1 : 0;
}

static int min_bytes(uint64_t v) { int n = 1; while (n < 8 && v >> (8 * n)) n++; return n; }

size_t sframe_header(uint8_t *out, uint64_t kid, uint64_t ctr)
{
    size_t n = 1;
    out[0] = 0;
    if (kid <= 7) out[0] |= (uint8_t)(kid << 4);
    else { int l = min_bytes(kid); out[0] |= (uint8_t)(0x80 | (l - 1) << 4); be(out + n, kid, l); n += (size_t)l; }
    if (ctr <= 7) out[0] |= (uint8_t)ctr;
    else { int l = min_bytes(ctr); out[0] |= (uint8_t)(0x08 | (l - 1)); be(out + n, ctr, l); n += (size_t)l; }
    return n;
}

size_t sframe_parse(const uint8_t *in, size_t n, uint64_t *kid, uint64_t *ctr)
{
    if (!n) return 0;
    size_t at = 1; uint8_t c = in[0];
    *kid = c >> 4 & 7; *ctr = c & 7;
    if (c & 0x80) {
        size_t l = (size_t)(c >> 4 & 7) + 1; if (at + l > n) return 0;
        *kid = 0; for (size_t i = 0; i < l; i++) *kid = *kid << 8 | in[at + i]; at += l;
    }
    if (c & 0x08) {
        size_t l = (size_t)(c & 7) + 1; if (at + l > n) return 0;
        *ctr = 0; for (size_t i = 0; i < l; i++) *ctr = *ctr << 8 | in[at + i]; at += l;
    }
    return at;
}

/* RFC 9605 4.5.1: AES-CTR from nonce || 0^32, and HMAC over the lengths, the nonce, the AAD and the ciphertext */
static void nonce_of(const struct sframe_keys *k, uint64_t ctr, uint8_t nonce[12])
{
    uint8_t c[12] = { 0 }; be(c + 4, ctr, 8);
    for (int i = 0; i < 12; i++) nonce[i] = k->salt[i] ^ c[i];
}

static int ctr_xor(const struct sframe_keys *k, const uint8_t nonce[12], const uint8_t *in, size_t n, uint8_t *out)
{
    mbedtls_aes_context aes; mbedtls_aes_init(&aes);
    uint8_t block[16] = { 0 }, stream[16]; size_t off = 0;
    memcpy(block, nonce, 12);
    int r = mbedtls_aes_setkey_enc(&aes, k->enc, k->nka * 8);
    if (!r) r = mbedtls_aes_crypt_ctr(&aes, n, &off, block, stream, in, out);
    mbedtls_aes_free(&aes);
    return r;
}

static int tag_of(const struct sframe_keys *k, const uint8_t nonce[12], const uint8_t *hdr, size_t hn,
                  const uint8_t *meta, size_t mn, const uint8_t *ct, size_t n, uint8_t *tag)
{
    const mbedtls_md_info_t *md = mbedtls_md_info_from_type(k->nh == 64 ? MBEDTLS_MD_SHA512 : MBEDTLS_MD_SHA256);
    mbedtls_md_context_t h; mbedtls_md_init(&h);
    uint8_t lens[24], full[64];
    be(lens, hn + mn, 8); be(lens + 8, n, 8); be(lens + 16, k->nt, 8);
    int r = mbedtls_md_setup(&h, md, 1);                        /* allocates: may fail when memory is short */
    if (!r) r = mbedtls_md_hmac_starts(&h, k->auth, k->nh);
    if (!r) r = mbedtls_md_hmac_update(&h, lens, 24);
    if (!r) r = mbedtls_md_hmac_update(&h, nonce, 12);
    if (!r) r = mbedtls_md_hmac_update(&h, hdr, hn);
    if (!r && mn) r = mbedtls_md_hmac_update(&h, meta, mn);
    if (!r) r = mbedtls_md_hmac_update(&h, ct, n);
    if (!r) r = mbedtls_md_hmac_finish(&h, full);
    mbedtls_md_free(&h);
    if (!r) memcpy(tag, full, k->nt);
    return r;
}

size_t sframe_seal(const struct sframe_keys *k, uint64_t ctr, const uint8_t *meta, size_t mn,
                   const uint8_t *pt, size_t n, uint8_t *out, size_t cap)
{
    uint8_t nonce[12];
    size_t hn = sframe_header(out, k->kid, ctr);
    if (hn + n + k->nt > cap) return 0;
    nonce_of(k, ctr, nonce);
    if (ctr_xor(k, nonce, pt, n, out + hn) || tag_of(k, nonce, out, hn, meta, mn, out + hn, n, out + hn + n)) return 0;
    return hn + n + k->nt;
}

long sframe_open(const struct sframe_keys *k, const uint8_t *meta, size_t mn, const uint8_t *in, size_t n,
                 uint8_t *out, size_t cap)
{
    uint64_t kid, ctr; uint8_t nonce[12], tag[64];
    size_t hn = sframe_parse(in, n, &kid, &ctr);
    if (!hn || n < hn + k->nt || kid != k->kid) return -1;
    size_t cn = n - hn - k->nt;
    if (cn > cap) return -1;
    nonce_of(k, ctr, nonce);
    if (tag_of(k, nonce, in, hn, meta, mn, in + hn, cn, tag)) return -1;
    uint8_t diff = 0; for (uint32_t i = 0; i < k->nt; i++) diff |= tag[i] ^ in[hn + cn + i];
    if (diff || ctr_xor(k, nonce, in + hn, cn, out)) return -1;
    return (long)cn;
}
