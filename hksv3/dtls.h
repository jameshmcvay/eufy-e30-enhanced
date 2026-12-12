/* DTLS-SRTP (RFC 5764) for WebRTC: the camera as DTLS server with a self-signed P-256
 * certificate, the peer's certificate accepted only if its SHA-256 fingerprint is the one in the
 * SDP answer, and the SRTP keys exported for SRTP_AES128_CM_HMAC_SHA1_80 (the profile WebRTC
 * requires of everyone, and the one mbedTLS offers). Records come in through dtls_feed and go out
 * through the send function given; no sockets here. tools: hksv3/test_dtls.c. */
#ifndef HK3_DTLS_H
#define HK3_DTLS_H
#include <stddef.h>
#include <stdint.h>

/* Once per process: the key, the certificate and its fingerprint as "sha-256 AB:CD:..." */
int dtls_global_init(void);
const char *dtls_fingerprint(void);

typedef int (*dtls_send_fn)(void *ctx, const uint8_t *b, size_t n);
struct dtls;
/* A server session; fingerprint is the peer's from the SDP ("sha-256 ...", upper or lower case) */
struct dtls *dtls_new(const char *fingerprint, dtls_send_fn send, void *ctx);
void dtls_free(struct dtls *d);
/* One record in from the peer; it drives the handshake. Returns 1 once the handshake is done and
 * the peer is verified, 0 while it goes on, -1 on failure. */
int dtls_feed(struct dtls *d, const uint8_t *b, size_t n);
/* Retransmissions when a timer has run out; call now and then */
int dtls_tick(struct dtls *d);
/* After success: the SRTP master keys and salts, the camera's (server's) and the peer's */
int dtls_srtp_keys(struct dtls *d, uint8_t own_key[16], uint8_t own_salt[14], uint8_t peer_key[16], uint8_t peer_salt[14]);
/* why the session failed, for the log */
const char *dtls_error(struct dtls *d);
/* 1 if the first byte says DTLS (RFC 7983: 20 to 63) */
static inline int dtls_is(const uint8_t *b, size_t n) { return n > 13 && b[0] >= 20 && b[0] <= 63; }
#endif
