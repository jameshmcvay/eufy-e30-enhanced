/* Stand-in for a stock program that guard watches by name: it only sleeps.
 *
 * Installed as /system/e30/stub/ai_eufy and started by app_init.sh where the
 * real one was. guard finds its programs by the Name: line of /proc/PID/status
 * and starts a missing one from /system/bin, so while this runs under that name
 * the real program stays stopped. If it exits, guard starts the real one.
 */
#include <unistd.h>

int main(void)
{
    for (;;) pause();
}
