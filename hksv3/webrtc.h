/* WebRTC remote live view for HomeKit's newer camera services (HKSV3), in hk3tx.
 *
 * hk3.so forwards each write to WebRTC Solicit Offer, Provide Answer, Streaming Control, Reoffer
 * and Update Session; wr_request answers it with the TLV the hub reads back. A session offers one
 * H.265 video section (PT 99, rid 1) and an Opus audio section (PT 110, nothing sent yet), BUNDLEd
 * on one UDP port with a host candidate, full ICE as the controlling agent, DTLS as the server
 * (Apple's relay is the client) and SRTP_AES128_CM_HMAC_SHA1_80. Each access unit is sealed as one
 * SFrame (suite 0x0006, KID 0x100, the group key sent in the offer) and cut into RTP packets behind
 * a one-byte descriptor, as camera.ui sends them. tools: hksv3/test_webrtc_peer.mjs. */
#ifndef HK3_WEBRTC_H
#define HK3_WEBRTC_H
#include <poll.h>
#include <stddef.h>
#include <stdint.h>

enum { WR_SOLICIT = 1, WR_ANSWER = 2, WR_CONTROL = 3, WR_REOFFER = 4, WR_UPDATE = 5 };

typedef void (*wr_log_fn)(const char *fmt, ...);
/* ip_file holds the camera's address for the candidate; rate_mbit paces sending; key_port is where
 * hk3.so takes key-frame requests ('K' and the stream) */
int wr_init(const char *ip_file, unsigned rate_mbit, wr_log_fn log, unsigned key_port);
/* One write from hk3.so; the response TLV goes to out. Returns its length. */
size_t wr_request(int kind, const uint8_t *tlv, size_t n, uint8_t *out, size_t cap);
/* The sessions' sockets for poll, and their input afterwards */
int wr_fds(struct pollfd *p, int max);
void wr_input(const struct pollfd *p, int n);
/* Timers: ICE checks, DTLS retransmission, consent, sender reports, time-outs */
void wr_tick(void);
/* Sessions that take video now; a new one asks the camera for a key frame and waits for it */
int wr_streaming(void);
/* 1 once when every session is still waiting 700 ms after connecting: go back to the last key frame */
int wr_need_rewind(void);
/* One frame, its capture time in ms and whether it is a key frame */
void wr_frame(const uint8_t *annexb, uint32_t len, uint64_t pts, int key);
int wr_has_session(const uint8_t id[16]);
void wr_close_all(const char *why);
/* The viewer's microphone (Talk): each Opus packet of its voice stream, opened, with its RTP timestamp
 * and clock rate. Called once with n = 0 when a session that had any ends. */
typedef void (*wr_talk_fn)(int session, const uint8_t *opus, size_t n, uint32_t ts, unsigned clock);
void wr_set_talk(wr_talk_fn fn);
/* The camera's sound: whether any session takes audio now, and one 20 ms Opus packet for all that do.
 * pump is called between the packets of a long video burst too, to pass on what sound has come. */
int wr_wants_sound(void);
void wr_sound(const uint8_t *opus, size_t n);
void wr_set_sound(void (*pump)(void));
#endif
