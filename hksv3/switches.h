/* Local sender control. A missed off/on pair must still invalidate the old readers. */
#define SWITCH_FILE "/tmp/hk3/switches"
#define ROUTE_FILE "/tmp/hk3/routes"
enum { CAMERA = 1, DIRECT = 2, WEBRTC = 4 };
struct routes { uint32_t owner, closed[3], mask; };
static unsigned route_mask(const uint8_t *v)
{
    return v[0] && v[1] ? CAMERA | (v[2] ? DIRECT : 0) | (v[3] ? WEBRTC : 0) : 0;
}
static int valid_switches(const uint8_t *v, long n)
{
    return n == 4 && (v[0] | v[1] | v[2] | v[3]) <= 1;
}
