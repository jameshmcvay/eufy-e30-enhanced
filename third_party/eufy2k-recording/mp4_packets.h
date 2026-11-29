#ifndef EUFY_MP4_PACKETS_H
#define EUFY_MP4_PACKETS_H
#include "plain_mp4.h"
/* Accept one encoder access unit per call. No decoding/re-encoding.
 * Parameter sets must match the file configuration: mismatch returns -3 so
 * the recorder can start a new segment rather than mislabel existing frames.
 * scratch is caller-owned, reusable, non-overlapping with data, and bounded; insufficient space is -1.
 */
/* Pure bounded conversion for capture producers before fq_push: no file I/O,
 * allocation or locks. Outputs are zero on failure; scratch may be modified.
 * Requires a VCL NAL; parameter-only packets are not video samples. */
int mp4_annexb_convert(const struct mp4_config *,const void *data,size_t size,
                      void *scratch,size_t capacity,size_t *written,int *keyframe);
/* HEVC counterpart: strips matching VPS/SPS/PPS; changed sets return -3.
 * Supports the camera's single-layer, IDR + TRAIL, no-B-frame stream. */
int mp4_hevc_annexb_convert(const void *hvcc,size_t hvcc_size,const void *data,size_t size,
                            void *scratch,size_t capacity,size_t *written,int *keyframe);
int mp4_annexb(struct mp4_writer *, const struct mp4_config *, uint64_t dts,
              uint32_t duration, const void *data, size_t size,
              void *scratch, size_t capacity);
/* One complete ADTS AAC-LC frame, matching configured rate/channel count.
 * Strips only the transport header; CRC-protected ADTS is rejected until its
 * integrity check is implemented. Multiple raw blocks are unsupported.
 */
int mp4_adts(struct mp4_writer *, const struct mp4_config *, uint64_t dts,
             const void *data, size_t size);
#endif
