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
    unsigned resyncs;                               /* how many times the reader has had to start again */
};
static uint8_t *frame;

static uint32_t rd32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }
static const uint8_t *entry(const struct ring *r, uint32_t i) { return r->seg + INDEX_OFF + (size_t)i * ENTRY; }

static int ring_open(struct ring *r, size_t seg_size)
{
    r->ring_size = rd32(r->seg + 16);
    if (!r->ring_size || r->ring_size + INDEX_OFF + 16 + ENTRY > seg_size) return -1;
    r->data_off = seg_size - r->ring_size;
    r->entries = (r->data_off - INDEX_OFF - 16) / ENTRY;
    return r->entries ? 0 : -1;
}

/* Start after the newest complete frame. */
static void resync(struct ring *r)
{
    uint32_t head = rd32(r->seg), i, best = r->entries;
    uint64_t best_pts = 0;
    for (i = 0; i < r->entries; i++) {
        const uint8_t *e = entry(r, i);
        uint32_t len = rd32(e), off = rd32(e + 4);
        uint64_t pts = rd32(e + 40) | (uint64_t)rd32(e + 44) << 32;
        if (len && len < r->ring_size && (off + len) % r->ring_size == head && (best == r->entries || pts >= best_pts)) {
            best = i; best_pts = pts;
        }
    }
    r->resyncs++;
    r->synced = best != r->entries;
    if (r->synced) { r->idx = (best + 1) % r->entries; r->expect = head; }
    r->stalls = 0;
}

/* Copies the next frame into `frame`. Returns its length, or 0 when none is ready. */
static uint32_t next_frame(struct ring *r, uint32_t *type, uint64_t *pts)
{
    uint8_t snap[ENTRY];
    uint32_t head, len, off, avail, first;
    if (!r->synced) { resync(r); if (!r->synced) return 0; }
    head = rd32(r->seg);
    if (head == r->expect) { r->stalls = 0; return 0; }
    memcpy(snap, entry(r, r->idx), ENTRY);
    len = rd32(snap); off = rd32(snap + 4);
    avail = (head + r->ring_size - r->expect) % r->ring_size;
    if (off != r->expect || !len || len > MAX_FRAME || avail > r->ring_size / 4 * 3) {
        if (++r->stalls > 200 || avail > r->ring_size / 4 * 3) resync(r);
        return 0;
    }
    if (avail < len) return 0;
    first = r->ring_size - off < len ? r->ring_size - off : len;
    memcpy(frame, r->seg + r->data_off + off, first);
    memcpy(frame + first, r->seg + r->data_off, len - first);
    if (memcmp(snap, entry(r, r->idx), ENTRY)) { resync(r); return 0; }   /* overwritten while copying */
    *type = rd32(snap + 8);
    *pts = rd32(snap + 40) | (uint64_t)rd32(snap + 44) << 32;
    r->expect = (r->expect + len) % r->ring_size;
    r->idx = (r->idx + 1) % r->entries;
    r->stalls = 0;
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
