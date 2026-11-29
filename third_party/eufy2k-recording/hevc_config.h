#ifndef EUFY_HEVC_CONFIG_H
#define EUFY_HEVC_CONFIG_H
#include <stddef.h>
/* Encoder configuration for the camera's single-layer HEVC Main, 8-bit 4:2:0,
 * no-reordering stream. Reject unsupported profiles instead of mislabelling.
 * Parameter sets include their two-byte NAL headers, without Annex-B prefixes.
 * No allocations and no input retention. Output is cleared on failure.
 */
struct hevc_config { unsigned char hvcc[3072]; size_t size; unsigned width,height; };
int hevc_config_make(struct hevc_config *,const void *vps,size_t,
                     const void *sps,size_t,const void *pps,size_t);
/* Input and output must not overlap. Accepts the canonical record above. */
int hevc_config_read(struct hevc_config *,const void *,size_t);
#endif
