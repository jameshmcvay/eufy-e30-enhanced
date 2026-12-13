/* Exercise the reader and RTSP's key-frame gate without opening a socket. */
#include <assert.h>
static void after_copy(void);
#define RING_AFTER_COPY(r, snap) after_copy()
#define main rtspd_main
#include "e30_rtspd.c"
#undef main

enum { SLOTS = 4, SIZE = 128, DATA = INDEX_OFF + ENTRY * SLOTS + 16 };
static uint32_t storage[(DATA + SIZE) / 4];
static uint8_t *seg = (uint8_t *)storage;
static struct ring reader;
static int changes;
static uint32_t type;
static uint64_t pts;

static void put32(uint8_t *at, uint32_t v) { memcpy(at, &v, sizeof v); }

static void after_copy(void)
{
    if (changes) {
        seg[INDEX_OFF + reader.idx * ENTRY + ENTRY - 1]++;
        changes--;
    }
}

static void start(unsigned idx, unsigned off)
{
    memset(storage, 0, sizeof storage);
    reader = (struct ring){.seg = seg, .idx = idx, .expect = off, .synced = 1, .polled_us = ring_clock()};
    put32(seg, off);
    put32(seg + 16, SIZE);
    assert(!ring_open(&reader, sizeof storage));
}

static void stage(unsigned idx, unsigned off, const void *data, unsigned len, unsigned kind, uint64_t ts)
{
    uint8_t *e = seg + INDEX_OFF + idx * ENTRY;
    put32(e, len);
    put32(e + 4, off);
    put32(e + 8, kind);
    memcpy(e + 40, &ts, 8);
    for (unsigned i = 0; i < len; i++) seg[DATA + (off + i) % SIZE] = ((const uint8_t *)data)[i];
}

static unsigned poll_frame(void) { return next_frame(&reader, &type, &pts); }

static void transient(void)
{
    const uint64_t ts = 0x123456789ULL;
    start(SLOTS - 1, SIZE - 2);
    stage(3, SIZE - 2, "stale", 5, AUDIO_TYPE, ts);
    assert(!poll_frame());                       /* entry present, head unpublished */
    put32(seg, 1);
    assert(!poll_frame());                       /* only three bytes available */
    put32(seg, 3);
    unsigned seen = reader.resyncs;
    app_audio.len = 2;
    changes = 1;
    assert(!poll_frame() && reader.retries == 1 && !reader.resyncs);
    check_resync(&reader, &seen);
    assert(!clients[0].need_key && app_audio.len == 2);
    assert(reader.idx == 3 && reader.expect == SIZE - 2);
    stage(3, SIZE - 2, "audio", 5, AUDIO_TYPE, ts);
    assert(poll_frame() == 5 && !memcmp(frame, "audio", 5) && type == AUDIO_TYPE && pts == ts);
    assert(reader.idx == 0 && reader.expect == 3 && !reader.copy_failures);
    assert(!poll_frame() && reader.retries == 1 && !reader.resyncs);
    puts("PASS transient change, delayed head, wrapped payload and index, frame exactly once");
}

static void persistent(void)
{
    start(0, 0);
    stage(0, 0, "x", 1, 0, 1);
    put32(seg, 1);
    changes = COPY_RETRIES + 1;
    for (unsigned i = 0; i < COPY_RETRIES; i++) {
        assert(!poll_frame() && reader.idx == 0 && reader.expect == 0);
        assert(reader.retries == i + 1 && !reader.resyncs);
    }
    assert(!poll_frame() && reader.resyncs == 1 && reader.retries == COPY_RETRIES);
    assert(reader.synced && reader.idx == 1 && reader.expect == 1 && !reader.copy_failures);
    puts("PASS persistent copy mismatch reaches bounded recovery");
}

static void stall(void)
{
    start(0, 0);
    stage(1, 10, "x", 1, 1, 1);
    put32(seg, 11);
    for (int i = 0; i < 200; i++) assert(!poll_frame() && !reader.resyncs);
    assert(!poll_frame() && reader.resyncs == 1 && !reader.retries && reader.idx == 2);
    puts("PASS stalled cursor recovers after 200 polls");
}

static void limit(void)
{
    const char block[SIZE * 3 / 4] = {0};
    start(0, 0);
    stage(0, 0, block, sizeof block, 0, 1);
    put32(seg, sizeof block);
    assert(poll_frame() == sizeof block && !reader.resyncs);
    puts("PASS exactly three quarters of the ring is still readable");
}

static void lapped(void)
{
    const char block[45] = {0};
    const char inter[] = {0, 0, 1, 0x41, 1};
    /* One 16x16 black H.264 frame from x264, with its SPS and PPS. */
    const uint8_t idr[] = {
        0,0,0,1,0x67,0x42,0xc0,0x0a,0xda,0x7b,1,0x10,0,0,3,0,0x10,0,0,3,3,0x20,0xf1,0x22,0x6a,
        0,0,0,1,0x68,0xce,0x0f,0xc8,0,0,1,0x65,0x88,0x84,0x3a,0x26,0x28,0,9,2,0xe0
    };
    start(0, 0);
    for (unsigned i = 0; i < 5; i++) {          /* 225 bytes, over a full lap */
        stage(i % SLOTS, i * 45 % SIZE, block, 45, 0, i);
        put32(seg, (i + 1) * 45 % SIZE);
    }
    assert(!poll_frame() && reader.resyncs == 1 && !reader.retries);
    assert(reader.synced && reader.idx == 1 && reader.expect == 97);
    clients[0].playing = 1;
    clients[0].out = malloc(OUT_QUEUE);
    assert(clients[0].out);
    unsigned seen = 0;
    app_audio.len = 2;
    check_resync(&reader, &seen);
    assert(seen == 1 && clients[0].need_key && !app_audio.len);
    stage(1, 97, inter, sizeof inter, 0, 5);
    put32(seg, 102);
    unsigned len = poll_frame();
    assert(len == sizeof inter);
    deliver(len, pts);
    assert(clients[0].need_key && !clients[0].out_len);
    stage(2, 102, idr, sizeof idr, 1, 6);
    put32(seg, (102 + sizeof idr) % SIZE);
    len = poll_frame();
    assert(len == sizeof idr && type == 1 && !memcmp(frame, idr, len));
    deliver(len, pts);
    assert(!clients[0].need_key && clients[0].seq[0] == 3 && clients[0].out[clients[0].out_len - 10] == 0x65);
    free(clients[0].out);
    puts("PASS lapped reader recovers and RTSP resumes at IDR");
}

/* The index (four slots) outlasts the ring (128 bytes): the reader's next entry is still there when its bytes are not. */
static void a_lap_behind(void)
{
    const char old[48] = "the frame the reader was about to take", next[] = "next";
    start(0, 0);
    stage(0, 0, old, 40, 0, 0);
    put32(seg, 40);
    for (unsigned i = 1; i < 4; i++) {          /* while the reader is away: 128 more bytes, a whole lap */
        stage(i, i * 40 % SIZE, "newer bytes, over the old frame, newer bytes, 48", i == 3 ? 48 : 40, 0, i);
        put32(seg, (i == 3 ? 168 : (i + 1) * 40) % SIZE);
    }
    assert(rd32(seg) == 40 && rd32(seg + INDEX_OFF) == 40 && rd32(seg + INDEX_OFF + 4) == 0);   /* the old entry still fits what is waiting */
    reader.polled_us = 0;                        /* back from the pause */
    for (unsigned i = 0; i <= COPY_RETRIES; i++) assert(!poll_frame());
    assert(reader.overruns == 1 && reader.resyncs == 1 && reader.synced && reader.idx == 0 && reader.expect == 40 && !reader.check);
    stage(0, 40, next, sizeof next, 0, 4);
    put32(seg, 40 + sizeof next);
    assert(poll_frame() == sizeof next && !memcmp(frame, next, sizeof next) && pts == 4);
    puts("PASS a reader a whole lap behind starts again and hands out no overwritten frame");

    start(0, 0);                                 /* exactly a lap: the head is where the reader left it */
    stage(0, 0, old, 64, 0, 0);
    stage(1, 64, old, 64, 0, 1);
    put32(seg, 0);
    reader.polled_us = 0;
    for (unsigned i = 0; i <= COPY_RETRIES; i++) assert(!poll_frame());
    assert(reader.overruns == 1 && reader.idx == 2 && reader.expect == 0);
    puts("PASS so does one exactly a lap behind, with nothing seeming to wait");

    start(0, 0);                                 /* a pause with the reader still in step loses nothing */
    stage(0, 0, "one", 3, 0, 0);
    stage(1, 3, "two", 3, 0, 1);
    put32(seg, 6);
    reader.polled_us = 0;
    assert(poll_frame() == 3 && !memcmp(frame, "one", 3) && poll_frame() == 3 && !memcmp(frame, "two", 3));
    assert(!reader.overruns && !reader.resyncs && !reader.check);
    puts("PASS a reader back from a pause and still in step reads on");
}

int main(void)
{
    uint8_t buffer[SIZE];
    frame = buffer;
    transient();
    persistent();
    stall();
    limit();
    lapped();
    a_lap_behind();
    return 0;
}
