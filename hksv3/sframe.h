/* SFrame (RFC 9605) for HomeKit's remote live view: the AES-CTR with HMAC suites, the RFC's
 * 0x0001 to 0x0003 and the ones Apple uses, 0x0006 to 0x0008 (AES-256, SHA-512). Apple derives
 * a base key per RTP stream first: HKDF-SHA512 of the group key, salted with the SSRC. Crypto
 * from mbedTLS. tools: hksv3/test_sframe.c checks it against the RFC's test vectors and
 * hksv3/sframe_ref.py. */
#ifndef HK3_SFRAME_H
#define HK3_SFRAME_H
#include <stddef.h>
#include <stdint.h>

#define SFRAME_VIDEO_SUITE 0x0006   /* AES_256_CTR_HMAC_SHA512_80 */
#define SFRAME_AUDIO_SUITE 0x0008   /* AES_256_CTR_HMAC_SHA512_32 */
#define SFRAME_HEADER_MAX 17

struct sframe_keys {
    int suite;
    uint64_t kid;
    uint32_t nka, nh, nt;           /* AES key, HMAC key and tag lengths */
    uint8_t enc[32], auth[64], salt[12];
};

/* Apple's step: the 64-byte base key of the stream with this SSRC, from the group key */
int sframe_stream_key(uint8_t out[64], const uint8_t *group, size_t n, uint32_t ssrc);
/* RFC 9605 4.4.2: key and salt for this KID and suite from a base key; 0 or -1 */
int sframe_keys(struct sframe_keys *k, int suite, const uint8_t *base, size_t n, uint64_t kid);
/* RFC 9605 4.3: the header for KID and CTR; returns its length */
size_t sframe_header(uint8_t *out, uint64_t kid, uint64_t ctr);
/* header || ciphertext || tag into out; metadata is authenticated, not sent. Returns the length or 0. */
size_t sframe_seal(const struct sframe_keys *k, uint64_t ctr, const uint8_t *meta, size_t mn,
                   const uint8_t *pt, size_t n, uint8_t *out, size_t cap);
/* Reads the header of an SFrame: returns its length, or 0 */
size_t sframe_parse(const uint8_t *in, size_t n, uint64_t *kid, uint64_t *ctr);
/* The plaintext into out; returns its length, or -1 if the tag does not match */
long sframe_open(const struct sframe_keys *k, const uint8_t *meta, size_t mn, const uint8_t *in, size_t n,
                 uint8_t *out, size_t cap);
#endif
