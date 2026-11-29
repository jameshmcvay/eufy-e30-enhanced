#ifndef EUFY_H264_DIMENSIONS_H
#define EUFY_H264_DIMENSIONS_H
#include <stddef.h>
/* Bounded SPS dimension extraction for progressive 8-bit 4:2:0 camera video.
 * NAL excludes Annex-B prefix. No allocation, I/O or decoder state. This parses
 * through crop fields, not the full VUI or a guarantee of valid media. */
int h264_dimensions(const void *,size_t,unsigned *width,unsigned *height);
#endif
