#ifndef EUFY_RECORDING_MEMORY_H
#define EUFY_RECORDING_MEMORY_H
#include <stddef.h>
/* Stable byte-operation ABI shared by the native uClibc module and standalone
 * musl writer. Avoid pulling a different libc's structures into the preload. */
extern void *memcpy(void *,const void *,size_t);
extern void *memset(void *,int,size_t);
extern int memcmp(const void *,const void *,size_t);
extern void *memchr(const void *,int,size_t);
#endif
