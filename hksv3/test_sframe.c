/* test_sframe: sframe.c against RFC 9605 appendix C.3 (suites 0x0001 to 0x0003) and, with
 *   test_sframe apple GROUP_HEX SSRC KID CTR SUITE PT_HEX
 * prints base, key, salt and the SFrame as sframe_ref.py does, so test_sframe.py can compare
 * the two for Apple's suites. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "sframe.h"

static int failures;
static void expect(int ok, const char *what) { printf("%s %s\n", ok ? "ok  " : "FAIL", what); if (!ok) failures++; }
static size_t unhex(const char *s, uint8_t *out)
{
    size_t n = 0;
    for (; s[0] && s[1]; s += 2) { unsigned v; sscanf(s, "%2x", &v); out[n++] = (uint8_t)v; }
    return n;
}
static void hex(const uint8_t *b, size_t n) { for (size_t i = 0; i < n; i++) printf("%02x", b[i]); printf("\n"); }

static const struct { int suite; const char *key, *salt, *ct; } RFC[] = {
    { 1, "3f7d9a7c83ae8e1c8a11ae695ab59314b367e359fadac7b9c46b2bc6f81f46e16b96f0811868d59402b7e870102720b3", "50b29329a04dc0f184ac3168",
      "9901234567449408b6f490086165b9d6f62b24ae1a59a56486b4ae8ed036b88912e24f11" },
    { 2, "e2ec5c797540310483b16bf6e7a570d2a27d192fe869c7ccd8584a8d9dab91549fbe553f5113461ec6aa83bf3865553e", "e68ac8dd3d02fbcd368c5577",
      "99012345673f31438db4d09434e43afa0f8a2f00867a2be085046a9f5cb4f101d607" },
    { 3, "2c5703089cbb8c583475e4fc461d97d18809df79b6d550f78eb6d50ffa80d89211d57909934f46f5405e38cd583c69fe", "38c16e4f5159700c00c7f350",
      "990123456717fc8af28a5a695afcfc6c8df6358a17e26b2fcb3bae32e443" },
};

int main(int argc, char **argv)
{
    static uint8_t a[1 << 20], b[1 << 20], c[1 << 20];
    struct sframe_keys k;
    if (argc == 8 && !strcmp(argv[1], "apple")) {
        size_t gn = unhex(argv[2], a), pn = unhex(argv[7], b);
        uint8_t base[64];
        if (sframe_stream_key(base, a, gn, (uint32_t)strtoul(argv[3], 0, 0))) return 1;
        if (sframe_keys(&k, (int)strtol(argv[6], 0, 0), base, 64, strtoull(argv[4], 0, 0))) return 1;
        hex(base, 64);
        memcpy(c, k.enc, k.nka); memcpy(c + k.nka, k.auth, k.nh); hex(c, k.nka + k.nh);
        hex(k.salt, 12);
        size_t n = sframe_seal(&k, strtoull(argv[5], 0, 0), 0, 0, b, pn, c, sizeof c);
        hex(c, n);
        long back = sframe_open(&k, 0, 0, c, n, a, sizeof a);
        return back == (long)pn && !memcmp(a, b, pn) ? 0 : 2;
    }
    uint8_t base[16], meta[64], pt[64], want[128];
    size_t bn = unhex("000102030405060708090a0b0c0d0e0f", base), mn = unhex("4945544620534672616d65205747", meta);
    size_t pn = unhex("64726166742d696574662d736672616d652d656e63", pt);
    for (size_t i = 0; i < sizeof RFC / sizeof RFC[0]; i++) {
        char what[80];
        sframe_keys(&k, RFC[i].suite, base, bn, 0x123);
        memcpy(c, k.enc, k.nka); memcpy(c + k.nka, k.auth, k.nh);
        size_t kn = unhex(RFC[i].key, want);
        snprintf(what, sizeof what, "RFC 9605 C.3 suite %d: key and salt", RFC[i].suite);
        expect(kn == k.nka + k.nh && !memcmp(c, want, kn) && unhex(RFC[i].salt, b) == 12 && !memcmp(k.salt, b, 12), what);
        size_t wn = unhex(RFC[i].ct, want), n = sframe_seal(&k, 0x4567, meta, mn, pt, pn, c, sizeof c);
        snprintf(what, sizeof what, "RFC 9605 C.3 suite %d: encrypt gives ct", RFC[i].suite);
        expect(n == wn && !memcmp(c, want, wn), what);
        long back = sframe_open(&k, meta, mn, want, wn, a, sizeof a);
        snprintf(what, sizeof what, "RFC 9605 C.3 suite %d: decrypt gives pt", RFC[i].suite);
        expect(back == (long)pn && !memcmp(a, pt, pn), what);
        want[wn - 1] ^= 1;
        snprintf(what, sizeof what, "RFC 9605 C.3 suite %d: a changed tag is refused", RFC[i].suite);
        expect(sframe_open(&k, meta, mn, want, wn, a, sizeof a) == -1, what);
    }
    uint8_t h[SFRAME_HEADER_MAX]; uint64_t kid, ctr;
    expect(sframe_header(h, 0x100, 0) == 3 && h[0] == 0x90 && h[1] == 1 && h[2] == 0, "header: KID 0x100, CTR 0 is 90 01 00");
    expect(sframe_header(h, 0x100, 8) == 4 && h[0] == 0x98 && h[3] == 8, "header: CTR 8 is 98 01 00 08");
    expect(sframe_header(h, 0x100, 256) == 5 && h[0] == 0x99 && h[3] == 1 && h[4] == 0, "header: CTR 256 is 99 01 00 01 00");
    expect(sframe_parse(h, 5, &kid, &ctr) == 5 && kid == 0x100 && ctr == 256, "header: parsed back");
    printf(failures ? "%d failed\n" : "all passed\n", failures);
    return failures != 0;
}
