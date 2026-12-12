/* Keep both audio directions open across a dead helper and one that times out. */
#define HK3_FDK_HELPER
#include "aac.c"
#include <arpa/inet.h>
#include <stdio.h>
#include "sound.h"
#include "talk.h"

static void quiet(const char *fmt, ...) { (void)fmt; }

static int feed(FILE *f, int voice)
{
    uint8_t data[AAC_UNIT_MAX];
    int hi = fgetc(f), lo = fgetc(f);
    unsigned n = (unsigned)(hi * 256 + lo);
    if (lo < 0 || n > sizeof data || fread(data, 1, n, f) != n) return 0;
    if (voice) talk_eld(TALK_DIRECT, data, n);
    else sound_eld(data, n, 0);
    return 1;
}

int main(int argc, char **argv)
{
    if (argc != 4) return 1;
    FILE *mic = fopen(argv[2], "rb"), *voice = fopen(argv[3], "rb");
    int sock = socket(AF_INET, SOCK_DGRAM, 0);
    struct sockaddr_in a = { .sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK) };
    socklen_t len = sizeof a;
    if (!mic || !voice || bind(sock, (void *)&a, sizeof a) || getsockname(sock, (void *)&a, &len)) return 1;
    aac_helper(argv[1]);
    talk_init(0, argv[3], TALK_LC, ntohs(a.sin_port), quiet);
    if (sound_open(0, 3)) return 1;
    for (int pass = 0; pass < 3; pass++) {
        if (pass) {
            if (pid <= 0 || kill(pid, pass == 1 ? SIGKILL : SIGSTOP)) return 1;
            if (!feed(mic, 0)) return 1;      /* notice the death or 200 ms deadline */
            usleep(2100000);
        }
        unsigned before = sound_stats()->out;
        for (int i = 0; i < 20; i++) if (!feed(mic, 0) || !feed(voice, 1)) return 1;
        uint8_t unit[1025]; unsigned played = 0;
        while (recv(sock, unit, sizeof unit, MSG_DONTWAIT) > 0) played += unit[0] == 'P';
        if (sound_stats()->out <= before || !played) {
            fprintf(stderr, "pass %d: %u sound packets and %u Talk units after feeding 20 frames\n",
                    pass, sound_stats()->out - before, played);
            return 1;
        }
    }
    puts("PASS camera sound and Talk resumed in the same view after helper death and timeout");
    return 0;
}
