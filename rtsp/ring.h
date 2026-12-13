/* Read-only follower for the E30's stream buffers. Shared by e30_rtspd.c and e30_rec.c.
 *
 * A buffer is a SysV segment (or a file with the same layout): a 32-byte header
 * whose word 0 is the write offset and word 4 the ring size, an index of 56-byte
 * entries, then the data ring. Nothing is ever written to it.
 */
#ifndef E30_RING_H
#define E30_RING_H
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/ipc.h>
#include <sys/mman.h>
#include <sys/shm.h>
#include <sys/stat.h>
#include <time.h>

#define COPY_RETRIES 3
#define RING_PAUSE_US 50000             /* a reader away for longer checks its place before it reads on */
#define ENTRY 56
#define INDEX_OFF 32
#define MAX_FRAME (2 * 1024 * 1024)
#define AUDIO_TYPE 0x80000007u    /* the app's AAC-ELD audio */
#define LC_AUDIO_TYPE 0x80000000u /* the app's AAC-LC audio, once its encoder has been switched */
#define IS_VIDEO(type) ((type) < 0x80000000u)   /* 0 is a frame, 1 a key frame; everything else is not video */
#define PCM_TYPE 0x80000010u      /* written by our own tap */
#define AI_PCM_TYPE 0x80000004u   /* the stock app's raw audio for its AI process */

struct ring {
    const uint8_t *seg;
    uint32_t ring_size, data_off, entries, idx, expect;
    int synced, stalls;
    unsigned copy_failures, retries;                /* this cursor, and total retry polls scheduled */
    uint64_t polled_us;                             /* when the reader last looked */
    int check; unsigned doubts, overruns;           /* check: its place is to be confirmed; overruns: times it was a lap behind */
    unsigned resyncs;                               /* how many times the reader has had to start again */
};
static uint8_t *frame;

static uint32_t rd32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }
/* Word zero is the producer head. Segment mappings are page-aligned. */
static uint32_t ring_head(const struct ring *r)
{
    return __atomic_load_n((const uint32_t *)r->seg, __ATOMIC_ACQUIRE);
}
static const uint8_t *entry(const struct ring *r, uint32_t i) { return r->seg + INDEX_OFF + (size_t)i * ENTRY; }

static int ring_open(struct ring *r, size_t seg_size)
{
    r->ring_size = rd32(r->seg + 16);
    if (!r->ring_size || r->ring_size + INDEX_OFF + 16 + ENTRY > seg_size) return -1;
    r->data_off = seg_size - r->ring_size;
    r->entries = (r->data_off - INDEX_OFF - 16) / ENTRY;
    return r->entries ? 0 : -1;
}

static uint64_t ring_clock(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000 + (uint64_t)t.tv_nsec / 1000;
}

/* The index of the newest complete frame, the one that ends at the head; r->entries when none does. */
static uint32_t newest_entry(const struct ring *r, uint32_t head)
{
    uint32_t i, best = r->entries;
    uint64_t best_pts = 0;
    for (i = 0; i < r->entries; i++) {
        const uint8_t *e = entry(r, i);
        uint32_t len = rd32(e), off = rd32(e + 4);
        uint64_t pts = rd32(e + 40) | (uint64_t)rd32(e + 44) << 32;
        if (len && len < r->ring_size && (off + len) % r->ring_size == head && (best == r->entries || pts >= best_pts)) {
            best = i; best_pts = pts;
        }
    }
    return best;
}

/* Start after the newest complete frame. */
static void resync(struct ring *r)
{
    uint32_t head = ring_head(r), best = newest_entry(r, head);
    r->resyncs++;
    r->synced = best != r->entries;
    if (r->synced) { r->idx = (best + 1) % r->entries; r->expect = head; }
    r->copy_failures = r->stalls = r->doubts = 0; r->check = 0;
}

/* The distance to the head is known only modulo the ring's size, so a reader a whole lap behind
 * finds its next entry where it expects it, with newer frames' bytes under it. The index is longer
 * than the ring: in step, the entries from the cursor to the newest add up to exactly the bytes
 * waiting, and a lap behind they add up to more. 1 in step, 0 not, -1 no frame ends at the head yet. */
static int in_step(const struct ring *r, uint32_t head, uint32_t avail)
{
    uint32_t newest = newest_entry(r, head), i = r->idx, sum = 0, n;
    if (newest == r->entries) return avail ? -1 : 1;
    if (!avail) return newest == (r->idx + r->entries - 1) % r->entries;
    for (n = 0; n < r->entries; n++, i = (i + 1) % r->entries) {
        uint32_t len = rd32(entry(r, i));
        if (!len || len > MAX_FRAME || (sum += len) > avail) return 0;
        if (i == newest) return sum == avail;
    }
    return 0;
}

/* Copies the next frame into `frame`. Returns its length, or 0 when none is ready. */
static uint32_t next_frame(struct ring *r, uint32_t *type, uint64_t *pts)
{
    uint8_t snap[ENTRY];
    uint32_t head, len, off, avail, first;
    uint64_t now = ring_clock();
    if (now - r->polled_us > RING_PAUSE_US) r->check = 1;
    r->polled_us = now;
    if (!r->synced) { resync(r); if (!r->synced) return 0; }
    head = ring_head(r);
    avail = (head + r->ring_size - r->expect) % r->ring_size;
    if (r->check) {                              /* back from a pause: a few polls for the writer to finish a frame, then start again */
        if (in_step(r, head, avail) == 1) r->check = 0, r->doubts = 0;
        else { if (++r->doubts > COPY_RETRIES) { r->overruns++; resync(r); } return 0; }
    }
    if (head == r->expect) { r->stalls = 0; return 0; }
    memcpy(snap, entry(r, r->idx), ENTRY);
    len = rd32(snap); off = rd32(snap + 4);
    if (off != r->expect || !len || len > MAX_FRAME || avail > r->ring_size / 4 * 3) {
        if (++r->stalls > 200 || avail > r->ring_size / 4 * 3) resync(r);
        return 0;
    }
    if (avail < len) return 0;
    first = r->ring_size - off < len ? r->ring_size - off : len;
    memcpy(frame, r->seg + r->data_off + off, first);
    memcpy(frame + first, r->seg + r->data_off, len - first);
#ifdef RING_AFTER_COPY
    RING_AFTER_COPY(r, snap);
#endif
    /* Finish the payload reads before loading the shared entry again. */
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    if (memcmp(snap, entry(r, r->idx), ENTRY)) {
        if (r->copy_failures == COPY_RETRIES) resync(r);
        else { r->copy_failures++; r->retries++; }
        return 0;
    }
    *type = rd32(snap + 8);
    *pts = rd32(snap + 40) | (uint64_t)rd32(snap + 44) << 32;
    r->expect = (r->expect + len) % r->ring_size;
    r->idx = (r->idx + 1) % r->entries;
    r->copy_failures = r->stalls = 0;
    return len;
}

static int attach(struct ring *r, uint32_t key, const char *file)
{
    size_t seg_size;
    if (file) {
        struct stat st;
        int fd = open(file, O_RDONLY);
        if (fd < 0 || fstat(fd, &st)) { perror(file); return -1; }
        r->seg = mmap(NULL, st.st_size, PROT_READ, MAP_SHARED, fd, 0);
        if (r->seg == MAP_FAILED) { perror("mmap"); return -1; }
        /* A capture is page-rounded; the real segment ends where the ring does. */
        seg_size = rd32(r->seg + 16) + INDEX_OFF + 16 + 1000 * ENTRY;
        if (seg_size > (size_t)st.st_size) seg_size = st.st_size;
    } else {
        struct shmid_ds ds;
        int id = shmget(key, 0, 0);
        if (!key || id < 0 || shmctl(id, IPC_STAT, &ds)) { perror("shmget"); return -1; }
        r->seg = shmat(id, NULL, SHM_RDONLY);
        if (r->seg == (void *)-1) { perror("shmat"); return -1; }
        seg_size = ds.shm_segsz;
    }
    if (ring_open(r, seg_size)) { fprintf(stderr, "not a stream buffer\n"); return -1; }
    return 0;
}
#endif
