/* phone_talk KEYHEX SALTHEX PORT UNITS: a phone's microphone on the direct route, for
 * test_hk3tx.py. Each AAC-ELD unit of the file (a 2-byte big-endian length before each) goes to
 * 127.0.0.1:PORT as legacy HomeKit sends it: RFC 3640 with one access unit, payload type 110,
 * 480 ticks apart at 16 kHz, under AES_CM_128_HMAC_SHA1_80 with the session's audio key, one
 * every 30 ms. The sequence numbers start just before a wrap, and two units are never sent. */
#include <arpa/inet.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>
#include "srtp.h"

static int hex(const char *s, uint8_t *out, int n)
{
    for (int i = 0; i < n; i++) { unsigned v; if (sscanf(s + 2 * i, "%2x", &v) != 1) return -1; out[i] = (uint8_t)v; }
    return 0;
}

int main(int argc, char **argv)
{
    uint8_t key[16], salt[14];
    if (argc != 5 || hex(argv[1], key, 16) || hex(argv[2], salt, 14)) { fprintf(stderr, "usage: phone_talk KEYHEX SALTHEX PORT UNITS\n"); return 2; }
    struct srtp s; srtp_init(&s, key, salt);
    struct sockaddr_in to = { 0 }; to.sin_family = AF_INET; to.sin_port = htons((uint16_t)atoi(argv[3])); to.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    FILE *f = fopen(argv[4], "rb");
    if (fd < 0 || !f) return 1;
    uint16_t seq = 65500; uint32_t ts = 90000; unsigned sent = 0;
    for (int hi, lo, i = 0; (hi = fgetc(f)) != EOF && (lo = fgetc(f)) != EOF; i++, seq++, ts += 480) {
        uint8_t p[12 + 4 + 1024 + 16]; size_t len = (size_t)(hi << 8 | lo);
        if (len > 1024 || fread(p + 16, 1, len, f) != len) return 1;
        if (i == 60 || i == 61) continue;                        /* lost on the way */
        p[0] = 0x80; p[1] = 0x80 | 110; p[2] = (uint8_t)(seq >> 8); p[3] = (uint8_t)seq;
        p[4] = (uint8_t)(ts >> 24); p[5] = (uint8_t)(ts >> 16); p[6] = (uint8_t)(ts >> 8); p[7] = (uint8_t)ts;
        p[8] = 0x0b; p[9] = 0xad; p[10] = 0xca; p[11] = 0xfe;
        p[12] = 0; p[13] = 16; p[14] = (uint8_t)(len >> 5); p[15] = (uint8_t)(len << 3);
        uint32_t n = srtp_protect(&s, p, (uint32_t)(16 + len));
        if (sendto(fd, p, n, 0, (struct sockaddr *)&to, sizeof to) == (ssize_t)n) sent++;
        usleep(30000);
    }
    printf("%u units sent\n", sent);
    return 0;
}
