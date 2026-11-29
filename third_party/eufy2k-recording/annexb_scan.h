#ifndef EUFY_ANNEXB_SCAN_H
#define EUFY_ANNEXB_SCAN_H
#include "recording_memory.h"

static inline size_t annexb_prefix(const unsigned char *p,size_t n){
 if(n>=4&&!p[0]&&!p[1]&&!p[2]&&p[3]==1)return 4;
 if(n>=3&&!p[0]&&!p[1]&&p[2]==1)return 3;
 return 0;
}

/* Every three/four-byte start code ends in 01. Skip other bytes through the
 * libc byte-search primitive, then inspect only in-bounds preceding bytes.
 * Return the same first prefix as a byte-by-byte annexb_prefix search,
 * including the four-byte preference and longer runs of trailing zeros.
 * No padding, alignment, readable bytes beyond n, or valid bitstream assumed. */
static inline size_t annexb_next(const unsigned char *p,size_t n){
 size_t search=2;
 while(search<n){
  const unsigned char *one=p+search;
  if(*one!=1)one=memchr(one,1,n-search);
  if(!one)return n;
  size_t at=(size_t)(one-p);
  if(!one[-1]&&!one[-2])return at-(at>=3&&!one[-3]?3:2);
  /* This nonzero byte also rules out a terminating 01 at the next two
   * positions: both would need this byte to be zero. Bound before adding. */
  if(n-at<=3)return n;
  search=at+3;
 }
 return n;
}
#endif
