/* Mac recording test: step only the sender's wall clock back once its init segment is read. */
#include <stdlib.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

static int stepped(void)
{
    const char *path = getenv("HK3_TEST_CLOCK_STEP");
    return path && access(path, F_OK) == 0;
}
static int step_tv(struct timeval *tv, void *tz)
{
    int r = gettimeofday(tv, tz);
    if (!r && tv && stepped()) tv->tv_sec -= 3600;
    return r;
}
static int step_ts(clockid_t id, struct timespec *ts)
{
    int r = clock_gettime(id, ts);
    if (!r && id == CLOCK_REALTIME && stepped()) ts->tv_sec -= 3600;
    return r;
}
__attribute__((used, section("__DATA,__interpose")))
static const struct { const void *replacement, *original; } hooks[] = {
    { step_tv, gettimeofday }, { step_ts, clock_gettime }
};
