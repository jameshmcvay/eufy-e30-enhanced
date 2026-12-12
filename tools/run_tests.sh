#!/bin/sh
# Every Mac test in tools/, one line each. The tools under test are built for this Mac
# first; --camera adds the checks that run on the camera itself.
#   run_tests.sh [--camera]
# test_audiopipe.py needs a copy of the running app's memory (local/obs/mem/, private);
# test_patches.py and test_audiotap.py need the stock app (vendor/ or the flash backup).
cd "$(dirname "$0")/.." || exit 1
py=local/venv/bin/python; [ -x "$py" ] || py=python3
h=$(mktemp -d); trap 'rm -rf "$h"' EXIT
host() { n=$1; shift; cc -O1 -Wall -Wextra -Werror -o "$h/$n" "$@" || { echo "FAIL  host build of $n"; exit 1; }; }
host e30_flight tools/e30_flight.c
host e30_jflush -DFAKE_FREEZE tools/e30_jflush.c
host e30_jwalk tools/e30_jwalk.c
host e30_oomtest tools/e30_oomtest.c
host e30_kpatch tools/e30_kpatch.c
host e30_motion rtsp/e30_motion.c
fail=0
run() {
    name=$1; shift
    if out=$(nice -n 19 "$@" 2>&1); then echo "ok    $name ($(echo "$out" | grep -c '^PASS') checks)"
    else echo "FAIL  $name"; echo "$out" | grep -v '^PASS' | sed 's/^/      /' | tail -n 15; fail=1; fi
}
for t in e30ctl baize_calls start install camera_shell onvif; do run test_$t.py "$py" tools/test_$t.py; done
if "$py" tools/vendor_bin.py > /dev/null 2>&1; then for t in patches audiotap; do run test_$t.py "$py" tools/test_$t.py; done
else echo "skip  test_patches.py, test_audiotap.py (no stock app: needs vendor/ or the flash backup)"; fi
run test_flight.py "$py" tools/test_flight.py "$h/e30_flight"
run test_jflush.py "$py" tools/test_jflush.py "$h/e30_jflush"
run test_jwalk.py "$py" tools/test_jwalk.py "$h/e30_jwalk"
run test_ktools.py "$py" tools/test_ktools.py "$h/e30_oomtest" "$h/e30_kpatch"
run test_motion.py "$py" tools/test_motion.py "$h/e30_motion"
if [ -f local/obs/mem/text.bin ] && [ -f local/obs/mem/data.bin ]; then
    run test_audiopipe.py "$py" tools/test_audiopipe.py local/obs/mem/text.bin local/obs/mem/data.bin
else echo "skip  test_audiopipe.py (no copy of the app's memory in local/obs/mem/)"; fi
[ "${1:-}" = --camera ] && run test_start_camera.sh tools/test_start_camera.sh
[ $fail = 0 ] && echo "all passed" || echo "some failed"
exit $fail
