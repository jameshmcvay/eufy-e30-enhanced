/* hk3tx's AAC work (aac.c): the kinds and limits are fdkcore.h's. In a build with HK3_FDK_HELPER it
 * is done by hk3fdk, a program beside hk3tx that uses the camera's own FDK-AAC; otherwise by a
 * libfdk linked in. Every call returns -1 when there is no codec to do it. */
#ifndef HK3_AAC_H
#define HK3_AAC_H
#include "fdkcore.h"

int aac_valid(int h);                  /* still belongs to the running helper */
int aac_open(int kind, int *frame);
int aac_decode(int h, const uint8_t *au, unsigned n, int16_t *pcm, int cap);
int aac_encode(int h, const int16_t *pcm, int samples, uint8_t *out, int cap);
void aac_close(int h);
/* Where hk3fdk is (a build that uses it), and whether this build does */
void aac_helper(const char *path);
int aac_by_helper(void);
#endif
