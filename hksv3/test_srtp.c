/* Checks srtp.h against published test vectors: FIPS-197 (AES), FIPS 180 (SHA-1), RFC 2202
 * (HMAC-SHA1), RFC 3711 appendix B (AES counter mode and SRTP key derivation) and libsrtp's
 * known-answer SRTP and SRTCP packets.
 *     cc -O2 -o /tmp/test_srtp hksv3/test_srtp.c && /tmp/test_srtp */
#include <stdio.h>
#include <stdlib.h>
#include "srtp.h"

static int failures;

static void unhex(const char *h, uint8_t *out) { for (; h[0] && h[1]; h += 2) sscanf(h, "%2hhx", out++); }
static void check(const char *name, const uint8_t *got, const char *want_hex)
{
    uint8_t want[128]; size_t n = strlen(want_hex) / 2;
    unhex(want_hex, want);
    int ok = !memcmp(got, want, n);
    printf("%s %s\n", ok ? "ok  " : "FAIL", name);
    if (!ok) { failures++; printf("     got  "); for (size_t i = 0; i < n; i++) printf("%02x", got[i]); printf("\n     want %s\n", want_hex); }
}

int main(void)
{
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
    printf(failures ? "%d failed\n" : "all passed\n", failures);
    return failures != 0;
}
