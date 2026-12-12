/* The viewer's microphone, decoded to 16 kHz mono PCM (talk.c) */
#ifndef HK3_TALK_H
#define HK3_TALK_H
#include <stddef.h>
#include <stdint.h>

typedef void (*talk_log_fn)(const char *fmt, ...);
/* The camera app's talk decoder: asked of the app itself, or named (tests) */
enum { TALK_AUTO = -1, TALK_LC = 0, TALK_ELD = 1 };
/* pcm_path: where the PCM goes (s16le), for tests; 0 on the camera. play_flag: the file whose
 * presence lets a voice be played (builds with HK3_TALK_PLAY only); port: hk3.so's, on 127.0.0.1. */
void talk_init(const char *pcm_path, const char *play_flag, int codec, unsigned port, talk_log_fn log);
/* The decoder the camera app has selected: TALK_LC, TALK_ELD, -1 if it cannot be read, -2 in a build without playback */
int talk_app_codec(void);
/* webrtc.c's wr_talk_fn: one Opus packet, or n = 0 when the session ended */
void talk_frame(int session, const uint8_t *opus, size_t n, uint32_t ts, unsigned clock);
/* Plays what is due from the hub voices' queues; call it every few milliseconds */
void talk_tick(void);
/* Another clock in microseconds for the queues, for tests; 0 for the real one */
void talk_set_clock(uint64_t (*now)(void));
/* The direct route's voice: one AAC-ELD access unit as the phone sends it, or n = 0 when the view ended */
#define TALK_DIRECT 2
void talk_eld(int session, const uint8_t *au, size_t n);
/* Whether a live view is open on either route; call it every few milliseconds */
void talk_view(int open);
#endif
