/* test_stamps.c: the stamping rule and the reading of a viewer's reports (stamps.h). */
#include <stdio.h>
#include <string.h>
#include "stamps.h"

static int failed;
static void check(const char *name, int ok) { printf("%s %s\n", ok ? "ok  " : "FAIL", name); failed |= !ok; }

int main(void)
{
    /* 90 ticks a ms. A frame every 50 ms is 4500 ticks. */
    check("on time: the frames' spacing", stamp_next(9000, 100, 150, 13500, STAMP_AHEAD, STAMP_BEHIND) == 13500);
    check("143 ms late behind a key frame: still the frames' spacing", stamp_next(9000, 100, 150, 9000 + 143 * 90, STAMP_AHEAD, STAMP_BEHIND) == 13500);
    check("a replayed start is held 30 ms ahead of the clock", stamp_next(9000, 100, 150, 9500, STAMP_AHEAD, STAMP_BEHIND) == 9500 + STAMP_AHEAD);
    check("over 500 ms behind: brought to 500 ms", stamp_next(9000, 100, 150, 9000 + 90000, STAMP_AHEAD, STAMP_BEHIND) == 9000 + 90000 - STAMP_BEHIND);
    check("frame times that step back: the clock", stamp_next(9000, 100, 90, 13000, STAMP_AHEAD, STAMP_BEHIND) == 13000);
    check("a gap of over a second: the clock", stamp_next(9000, 100, 1200, 13000, STAMP_AHEAD, STAMP_BEHIND) == 13000);
    check("never at or before the frame before", stamp_next(9000, 100, 90, 8000, STAMP_AHEAD, STAMP_BEHIND) == 9001);
    check("across the 32-bit wrap", stamp_next(0xfffff000u, 100, 150, 0xfffff000u + 4500, STAMP_AHEAD, STAMP_BEHIND) == 0xfffff000u + 4500);
    check("v1.2's direct route: the send clock", stamp_next(9000, 100, 150, 9000 + 143 * 90, 0, 0) == 9000 + 143 * 90);
    check("v1.2's WebRTC route: within 30 ms of the clock", stamp_next(9000, 100, 150, 9000 + 143 * 90, STAMP_AHEAD, STAMP_AHEAD) == 9000 + 143 * 90 - STAMP_AHEAD);

    struct viewer_reports v = {0};
    const uint8_t rr[32] = { 0x81, 201, 0, 7, 0, 0, 0, 1,  0, 0, 0, 2,  26, 0, 0, 5,  0, 0, 1, 0,  0, 0, 3, 132,  0, 0, 0, 0,  0, 0, 0, 0 };
    viewer_rtcp(&v, rr, sizeof rr, 90000);
    check("receiver report: 10% lost, 5 in all, jitter 10 ms", v.rr == 1 && v.lost_worst == 10 && v.lost_total == 5 && v.jitter_ms == 10);
    const uint8_t nack[16] = { 0x81, 205, 0, 3, 0, 0, 0, 1,  0, 0, 0, 2,  0, 40, 0, 5 };
    viewer_rtcp(&v, nack, sizeof nack, 90000);
    check("NACK: one request for three packets", v.nacks == 1 && v.nack_packets == 3);
    /* TMMBR: exponent 11, mantissa 1500: 3,072,000 bit/s */
    const uint8_t tmmbr[20] = { 0x83, 205, 0, 4, 0, 0, 0, 1,  0, 0, 0, 0,  0, 0, 0, 2,  11 << 2 | 0, 1500 >> 7, (1500 & 127) << 1, 0 };
    viewer_rtcp(&v, tmmbr, sizeof tmmbr, 90000);
    check("TMMBR: 3072 kbit/s asked for", v.ask_kbit == 3072 && v.ask_kbit_min == 3072);
    const uint8_t both[24] = { 0x81, 206, 0, 2, 0, 0, 0, 1,  0, 0, 0, 2,   0x84, 206, 0, 2, 0, 0, 0, 1,  0, 0, 0, 2 };
    viewer_rtcp(&v, both, sizeof both, 90000);
    check("a PLI and a FIR in one packet", v.pli == 1 && v.fir == 1);
    struct viewer_reports before = v;
    viewer_rtcp(&v, rr, 20, 90000);                                   /* its length field runs past the end */
    check("a cut-off packet changes nothing", !memcmp(&before, &v, sizeof v));
    printf(failed ? "SOME FAILED\n" : "all passed\n");
    return failed;
}
