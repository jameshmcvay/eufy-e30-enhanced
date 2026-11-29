/* Bounded, codec-copy fragmented MP4 writer. Filesystem-independent core.
 * Input: AVC/HEVC length-prefixed access units (no B frames), raw AAC-LC packets.
 * One callback owns writes; it must return 0 only after consuming every byte.
 * On any write failure this writer becomes unusable; start a new file.
 * This layer never opens paths, deletes recordings, or changes camera settings.
 */
#ifndef EUFY_PLAIN_MP4_H
#define EUFY_PLAIN_MP4_H
#include <stddef.h>
#include <stdint.h>
typedef int (*mp4_write_fn)(void *, const void *, size_t);
typedef int (*mp4_write_pair_fn)(void *, const void *, size_t, const void *, size_t);
typedef int (*mp4_write_at_fn)(void *, uint64_t, const void *, size_t);
/* Opt-in timing state. The caller owns this until the writer is closed.
 * First DTS values must be known before begin. Audio preroll is actual supplied
 * AAC from the SAME encoder epoch, never an assumed encoder startup delay.
 * The state is private after begin; do not change it or share it between files.
 * The sink and recording_process expose internal opt-in timed output; normal
 * firmware startup does not select it. */
struct mp4_timing {
    mp4_write_at_fn write_at;
    uint64_t first[2], trim;
    unsigned factor[2], finished;
    size_t movie_duration, track_duration[2], media_duration[2], edit_duration[2];
};
struct mp4_config {
    const unsigned char *sps, *pps;
    size_t sps_size, pps_size;
    unsigned width, height, audio_rate, audio_channels;
};
struct mp4_writer {
    mp4_write_fn write;
    void *opaque;
    uint64_t next[2];
    uint32_t sequence;
    unsigned started[2], failed, audio, hevc;
    /* Optional synchronous header/payload write; same all-bytes-or-error rule.
     * Set only after a successful begin; begin clears this field. */
    mp4_write_pair_fn write_pair;
    struct mp4_timing *timing;
};
/* Video track 1 uses 90000 ticks/sec; optional audio track 2 uses audio_rate.
 * All timestamps share a caller-established zero. Durations must be positive.
 * Each track must be monotonic and non-overlapping. Gaps are preserved.
 * First video sample must be an IDR. AAC samples represent 1024 samples.
 * Returns 0 on success, -1 invalid input, -2 sink failure (permanent).
 */
int mp4_begin(struct mp4_writer *, const struct mp4_config *, mp4_write_fn, void *);
/* HEVC initialization takes an hvcC record with complete VPS/SPS/PPS arrays,
 * four-byte NAL lengths and single-layer NAL headers. c supplies dimensions
 * and audio settings; its AVC parameter-set fields are ignored. The producer
 * must verify hvcC matches its encoder and rotate files on configuration changes.
 * No B frames or CRA/open-GOP starts: fragments start with an IDR. */
int mp4_begin_hevc(struct mp4_writer *, const struct mp4_config *,
                   const void *hvcc, size_t hvcc_size, mp4_write_fn, void *);
int mp4_sample(struct mp4_writer *, unsigned track, uint64_t dts,
               uint32_t duration, int keyframe, const void *, size_t);
/* Experimental opt-in writer. Existing begin APIs retain their original bytes.
 * hvcC NULL selects AVC; otherwise the same HEVC checks as begin_hevc apply.
 * first[] uses each track's timebase and the original common movie zero.
 * Preroll packets must be supplied first in the audio stream; their media time
 * is excluded from presentation. All later audio DTS includes those samples.
 * Only exact 16/48 kHz AAC is supported here. Header duration fields use v1/64bit.
 * write_at must preserve append position and consume ALL bytes or fail.
 * Finish patches durations only; interrupted files still retain fragments,
 * but Apple open/interrupted playback and metadata recovery need qualification.
 */
int mp4_begin_timed(struct mp4_writer *, struct mp4_timing *,
                    const struct mp4_config *, const void *hvcc, size_t hvcc_size,
                    const uint64_t first[2], unsigned audio_preroll_packets,
                    mp4_write_fn, mp4_write_at_fn, void *);
int mp4_finish_timed(struct mp4_writer *);
/* 1: every advertised track has presented media; 0: valid but incomplete;
 * -1: invalid/failed writer. Does not patch headers or change writer state. */
int mp4_timed_ready(const struct mp4_writer *);
#endif
