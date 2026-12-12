/* test_stun: stun.c against RFC 5769's sample request (2.1) and IPv4 response (2.2), built with
 * the same attributes, padding and transaction ID and compared byte for byte, then parsed back.
 * Built by test_webrtc.sh with the camera's mbedTLS config. */
#include <stdio.h>
#include <string.h>
#include "stun.h"

static int failures;
static void expect(int ok, const char *what) { printf("%s %s\n", ok ? "ok  " : "FAIL", what); if (!ok) failures++; }

static const uint8_t TID[12] = { 0xb7, 0xe7, 0xa7, 0x01, 0xbc, 0x34, 0xd6, 0x86, 0xfa, 0x87, 0xdf, 0xae };
static const char PWD[] = "VOkJxbRl1RmTxUk/WvJxBt";
static const uint8_t REQUEST[108] = {
    0x00,0x01,0x00,0x58, 0x21,0x12,0xa4,0x42, 0xb7,0xe7,0xa7,0x01, 0xbc,0x34,0xd6,0x86, 0xfa,0x87,0xdf,0xae,
    0x80,0x22,0x00,0x10, 0x53,0x54,0x55,0x4e, 0x20,0x74,0x65,0x73, 0x74,0x20,0x63,0x6c, 0x69,0x65,0x6e,0x74,
    0x00,0x24,0x00,0x04, 0x6e,0x00,0x01,0xff, 0x80,0x29,0x00,0x08, 0x93,0x2f,0xf9,0xb1, 0x51,0x26,0x3b,0x36,
    0x00,0x06,0x00,0x09, 0x65,0x76,0x74,0x6a, 0x3a,0x68,0x36,0x76, 0x59,0x20,0x20,0x20,
    0x00,0x08,0x00,0x14, 0x9a,0xea,0xa7,0x0c, 0xbf,0xd8,0xcb,0x56, 0x78,0x1e,0xf2,0xb5, 0xb2,0xd3,0xf2,0x49, 0xc1,0xb5,0x71,0xa2,
    0x80,0x28,0x00,0x04, 0xe5,0x7a,0x3b,0xcf };
static const uint8_t RESPONSE[80] = {
    0x01,0x01,0x00,0x3c, 0x21,0x12,0xa4,0x42, 0xb7,0xe7,0xa7,0x01, 0xbc,0x34,0xd6,0x86, 0xfa,0x87,0xdf,0xae,
    0x80,0x22,0x00,0x0b, 0x74,0x65,0x73,0x74, 0x20,0x76,0x65,0x63, 0x74,0x6f,0x72,0x20,
    0x00,0x20,0x00,0x08, 0x00,0x01,0xa1,0x47, 0xe1,0x12,0xa6,0x43,
    0x00,0x08,0x00,0x14, 0x2b,0x91,0xf5,0x99, 0xfd,0x9e,0x90,0xc3, 0x8c,0x74,0x89,0xf9, 0x2a,0xf9,0xba,0x53, 0xf0,0x6b,0xe7,0xd7,
    0x80,0x28,0x00,0x04, 0xc0,0x7d,0x4c,0x96 };

int main(void)
{
    uint8_t buf[256]; struct stun_msg m; size_t n;
    stun_begin(&m, buf, sizeof buf, STUN_BINDING_REQUEST, TID);
    stun_attr(&m, STUN_SOFTWARE, "STUN test client", 16, 0);
    stun_attr32(&m, STUN_PRIORITY, 0x6e0001ff);
    stun_attr64(&m, STUN_ICE_CONTROLLED, 0x932ff9b151263b36ull);
    stun_attr(&m, STUN_USERNAME, "evtj:h6vY", 9, 0x20);
    stun_integrity(&m, PWD, sizeof PWD - 1); stun_fingerprint(&m);
    n = stun_end(&m);
    expect(n == sizeof REQUEST && !memcmp(buf, REQUEST, n), "RFC 5769 2.1: the sample request, byte for byte");
    stun_begin(&m, buf, sizeof buf, STUN_BINDING_SUCCESS, TID);
    stun_attr(&m, STUN_SOFTWARE, "test vector", 11, 0x20);
    stun_xor_address(&m, 0xc0000201, 32853);
    stun_integrity(&m, PWD, sizeof PWD - 1); stun_fingerprint(&m);
    n = stun_end(&m);
    expect(n == sizeof RESPONSE && !memcmp(buf, RESPONSE, n), "RFC 5769 2.2: the sample IPv4 response, byte for byte");

    uint16_t len; uint32_t ip; uint16_t port;
    expect(stun_is(REQUEST, sizeof REQUEST) && stun_type(REQUEST) == STUN_BINDING_REQUEST, "the request is recognised as a Binding request");
    const uint8_t *u = stun_find(REQUEST, sizeof REQUEST, STUN_USERNAME, &len);
    expect(u && len == 9 && !memcmp(u, "evtj:h6vY", 9), "USERNAME read back");
    expect(stun_verify(REQUEST, sizeof REQUEST, PWD, sizeof PWD - 1), "the request verifies with the password");
    expect(!stun_verify(REQUEST, sizeof REQUEST, "wrong", 5), "and not with another password");
    uint8_t bad[sizeof REQUEST]; memcpy(bad, REQUEST, sizeof bad); bad[30] ^= 1;
    expect(!stun_verify(bad, sizeof bad, PWD, sizeof PWD - 1), "a changed byte fails the check");
    expect(stun_verify(RESPONSE, sizeof RESPONSE, PWD, sizeof PWD - 1) && !stun_mapped(RESPONSE, sizeof RESPONSE, &ip, &port)
           && ip == 0xc0000201 && port == 32853, "the response verifies and maps 192.0.2.1:32853");
    /* review: attributes after MESSAGE-INTEGRITY are not the sender's; a short FINGERPRINT is refused */
    stun_begin(&m, buf, sizeof buf, STUN_BINDING_REQUEST, TID);
    stun_attr(&m, STUN_USERNAME, "evtj:h6vY", 9, 0x20);
    stun_integrity(&m, PWD, sizeof PWD - 1);
    stun_attr(&m, STUN_USE_CANDIDATE, 0, 0, 0); stun_attr64(&m, STUN_ICE_CONTROLLING, 1);
    stun_fingerprint(&m);
    n = stun_end(&m);
    expect(n && stun_verify(buf, n, PWD, sizeof PWD - 1) && !stun_find(buf, n, STUN_USE_CANDIDATE, &len) && !stun_find(buf, n, STUN_ICE_CONTROLLING, &len)
           && stun_find(buf, n, STUN_USERNAME, &len), "USE-CANDIDATE and ICE-CONTROLLING added after MESSAGE-INTEGRITY are ignored");
    uint8_t shortfp[sizeof REQUEST]; memcpy(shortfp, REQUEST, sizeof shortfp);
    shortfp[sizeof REQUEST - 5] = 0; shortfp[3] -= 4;                  /* FINGERPRINT length 0, the message 4 bytes shorter */
    expect(!stun_verify(shortfp, sizeof REQUEST - 4, PWD, sizeof PWD - 1), "a FINGERPRINT shorter than four bytes fails, without reading past the message");
    uint8_t dtls[13] = { 22, 0xfe, 0xfd };
    expect(!stun_is(dtls, sizeof dtls), "a DTLS record is not STUN");
    printf(failures ? "%d failed\n" : "all passed\n", failures);
    return failures != 0;
}
