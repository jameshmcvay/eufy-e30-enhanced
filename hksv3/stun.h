/* STUN (RFC 5389) as ICE uses it (RFC 8445): Binding requests and responses with USERNAME,
 * PRIORITY, ICE-CONTROLLING, USE-CANDIDATE, XOR-MAPPED-ADDRESS, MESSAGE-INTEGRITY (HMAC-SHA1 with
 * the ICE password) and FINGERPRINT. tools: hksv3/test_stun.c checks it against RFC 5769. */
#ifndef HK3_STUN_H
#define HK3_STUN_H
#include <stddef.h>
#include <stdint.h>

enum {
    STUN_BINDING_REQUEST = 0x0001, STUN_BINDING_SUCCESS = 0x0101, STUN_BINDING_ERROR = 0x0111,
    STUN_USERNAME = 0x0006, STUN_MESSAGE_INTEGRITY = 0x0008, STUN_ERROR_CODE = 0x0009,
    STUN_XOR_MAPPED_ADDRESS = 0x0020, STUN_PRIORITY = 0x0024, STUN_USE_CANDIDATE = 0x0025,
    STUN_SOFTWARE = 0x8022, STUN_FINGERPRINT = 0x8028, STUN_ICE_CONTROLLED = 0x8029, STUN_ICE_CONTROLLING = 0x802a,
};

struct stun_msg { uint8_t *b; size_t n, cap; int err; };

/* A STUN message: 20-byte header, then attributes appended in order */
void stun_begin(struct stun_msg *m, uint8_t *buf, size_t cap, uint16_t type, const uint8_t tid[12]);
/* pad is the byte that fills the value out to 4 (0, or 0x20 as RFC 5769's sample has it) */
void stun_attr(struct stun_msg *m, uint16_t type, const void *v, size_t n, uint8_t pad);
void stun_attr32(struct stun_msg *m, uint16_t type, uint32_t v);
void stun_attr64(struct stun_msg *m, uint16_t type, uint64_t v);
/* XOR-MAPPED-ADDRESS for an IPv4 address and port given in host order */
void stun_xor_address(struct stun_msg *m, uint32_t ip, uint16_t port);
void stun_integrity(struct stun_msg *m, const char *pwd, size_t n);
void stun_fingerprint(struct stun_msg *m);
/* length written, or 0 if it did not fit */
size_t stun_end(struct stun_msg *m);

/* 1 if b looks like STUN (top bits zero, magic cookie, length that fits) */
int stun_is(const uint8_t *b, size_t n);
uint16_t stun_type(const uint8_t *b);
/* the value of the first attribute of this type, or NULL */
const uint8_t *stun_find(const uint8_t *b, size_t n, uint16_t type, uint16_t *len);
/* 1 if MESSAGE-INTEGRITY matches this password (and FINGERPRINT, when there is one) */
int stun_verify(const uint8_t *b, size_t n, const char *pwd, size_t pn);
/* XOR-MAPPED-ADDRESS of a response, in host order; 0 or -1 */
int stun_mapped(const uint8_t *b, size_t n, uint32_t *ip, uint16_t *port);
#endif
