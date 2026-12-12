#ifndef E30_ONVIF_FEED_H
#define E30_ONVIF_FEED_H
#include <stdint.h>

/* Atomically replaced in tmpfs. Even an idle subscriber has an independent cursor. */
#define HISTORY 16
#define ONVIF_HOLD_MS 6000
struct motion_event { int64_t utc; int active; };
struct motion_history {
    int64_t generation;
    uint64_t count;
    struct motion_event events[HISTORY];
};
#endif
