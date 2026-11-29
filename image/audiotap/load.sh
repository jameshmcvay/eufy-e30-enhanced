#!/bin/sh
# Install the audio tap in the running baize_eufy (RAM only; a reboot removes it).
#   load.sh DIR            DIR holds lib.sh, tap.bin, call6.bin, stub3.bin
#   load.sh DIR --check    read-only: run the checks and stop
# Not yet run on a camera.
d=$1; . "$d/lib.sh"

# ---- checks: every address must hold what this script was written against ----
[ "$(peek $TABLE 1)" = $ORIG ] || { echo "capture entry is $(peek $TABLE 1), expected $ORIG: tap already loaded or different firmware"; exit 1; }
[ "$(peek $HOOK 1)" = $HOOK_ORIG ] || { echo "log call site is $(peek $HOOK 1), expected $HOOK_ORIG"; exit 1; }
zero $RING_SLOT 4 || { echo "ring slot is in use"; exit 1; }
cave=$(peek $STUB 35)
case "$cave" in
    "$(hex "$d/call6.bin")") ;;
    "$(hex "$d/stub3.bin")"*) ;;                 # the three-argument stub the 4K step leaves behind
    *) zero $STUB 35 || { echo "stub area holds unknown code"; exit 1; } ;;
esac
[ "$(peekw 0x9b21f4)" = $((0x6ad650)) ] && [ "$(peekw 0x9b2200)" = $((0x6b0724)) ] || { echo "function table neighbours differ"; exit 1; }
echo "checks passed for pid $p"
[ "$2" = --check ] && exit 0

# ---- one call inside the app: call FN A0..A5, result in $r ----
call() {
    { for v in "$@" 0 0 0 0 0 0 0; do w32 $v; done; } | dd bs=4 count=8 2>/dev/null | poke $PARAMS
    w32 0 | poke $FLAG
    w32 0x0c2dcb60 | poke $HOOK                  # jal 0xb72d80
    i=0; while [ $i -lt 40 ] && [ "$(peekw $FLAG)" != 2 ]; do usleep 150000; i=$((i + 1)); done
    w32 0x0c266af8 | poke $HOOK                  # jal 0x99abe0, the original
    [ "$(peek $HOOK 1)" = $HOOK_ORIG ] || { echo "could not restore the log call site"; exit 1; }
    [ "$(peekw $FLAG)" = 2 ] || { echo "call to $1 did not finish (flag $(peekw $FLAG))"; exit 1; }
    r=$(peekw $RESULT)
}

# ---- the shared buffer: a file in /tmp (RAM), formatted here, mapped by the app ----
dd if=/dev/zero of=$RING_FILE bs=$RING_BYTES count=1 2>/dev/null
w32 262144 | dd of=$RING_FILE bs=4 seek=4 conv=notrunc 2>/dev/null
poke $STUB < "$d/call6.bin"
[ "$(peek $STUB 35)" = "$(hex "$d/call6.bin")" ] || { echo "stub write failed"; exit 1; }
[ ${#RING_FILE} -le 120 ] || { echo "buffer path too long"; exit 1; }      # the text area is 160 bytes
printf '%s\0\0\0\0' "$RING_FILE" | poke $TEXT
call 0x99b470 $TEXT 2 0                          # open(path, O_RDWR)
fd=$r; [ "$fd" -gt 2 ] && [ "$fd" -lt 1024 ] || { echo "open failed: $fd"; exit 1; }
call 0x99a900 0 $RING_BYTES 3 1 $fd 0            # mmap(NULL, size, READ|WRITE, MAP_SHARED, fd, 0)
ring=$r; [ "$ring" -gt 65536 ] && [ "$ring" -lt 2147483647 ] || { echo "mmap failed: $ring"; exit 1; }
call 0x99ae90 512                                # malloc: the app's heap is executable
code=$r; [ "$code" -gt 65536 ] && [ "$code" -lt 2147483647 ] || { echo "malloc failed: $code"; exit 1; }
poke $code < "$d/tap.bin"
[ "$(peek $code 120)" = "$(hex "$d/tap.bin")" ] || { echo "tap write failed"; exit 1; }

# ---- switch over: buffer address first, then the one pointer ----
w32 $ring | poke $RING_SLOT
w32 $code | poke $TABLE
echo "tap at $code, buffer at $ring ($RING_FILE), capture entry now $(peek $TABLE 1)"
