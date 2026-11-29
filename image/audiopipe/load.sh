#!/bin/sh
# Load the audio pipeline into the running baize_eufy and make AAC-LC the app's encoder
# (RAM only; a reboot removes all of it).
#   load.sh DIR            DIR holds lib.sh, pipe.env, pipe.bin, call6.bin, stub3.bin
#   load.sh DIR --check    read-only: run the checks and stop
# Afterwards: every buffer carries the app's AAC-LC except HomeKit's live buffer, which
# carries AAC-ELD from inapp/audio_pipe.c. It waits while a HomeKit live view is open:
# the codec switch crashed the app during one (29 November 2026).
d=$1; . "$d/lib.sh"; . "$d/pipe.env"

# ---- checks: every address must hold what this script was written against ----
[ "$(peek $TABLE 1)" = $ORIG ] || { echo "capture entry is $(peek $TABLE 1), expected $ORIG: already loaded or different firmware"; exit 1; }
[ "$(peek $TABLE_RAW 1)" = $ORIG_RAW ] || { echo "second capture entry is $(peek $TABLE_RAW 1), expected $ORIG_RAW"; exit 1; }
[ "$(peek $MASKCALL 1)" = $MASKCALL_ORIG ] || { echo "mask call is $(peek $MASKCALL 1), expected $MASKCALL_ORIG"; exit 1; }
[ "$(peek $HOOK 1)" = $HOOK_ORIG ] || { echo "log call site is $(peek $HOOK 1), expected $HOOK_ORIG"; exit 1; }
for slot in 0x9bc814 0x9bc820 0x9bc828 0x9bc82c 0x9bc838; do
    [ "$(peekw $slot)" != 0 ] || { echo "the app has not loaded its AAC library (slot $slot is empty)"; exit 1; }
done
stub_ready || exit 1
# Our address must be free, or hold exactly the mapping an earlier load made (its hooks were
# checked above to be absent, so that code is not in use). Mappings are listed as START-END in hex.
reuse=
while read range perms rest; do
    s=$((0x${range%%-*})); e=$((0x${range##*-}))
    [ $((PIPE_BASE + PIPE_MAP)) -le $s ] || [ $((PIPE_BASE)) -ge $e ] || {
        if [ $s = $((PIPE_BASE)) ] && [ $e = $((PIPE_BASE + PIPE_MAP)) ] && [ "$perms" = rwxp ]; then reuse=1
        else echo "address $PIPE_BASE is already mapped ($range $perms)"; exit 1; fi; }
done < "$MAPS"
echo "checks passed for pid $p"
[ "$2" = --check ] && exit 0
hold

# ---- place the code: an anonymous read-write-execute mapping at the address it was linked for ----
stub_ready install || exit 1
if [ -n "$reuse" ]; then
    dd if=/dev/zero bs=4 count=$((PIPE_MAP / 4)) 2>/dev/null | poke $PIPE_BASE      # back to a blank mapping
else
    call $APP_MMAP $PIPE_BASE $PIPE_MAP 7 0x802 0xffffffff 0  # PRIVATE|ANONYMOUS, no file
    [ "$r" = $((PIPE_BASE)) ] || { echo "mmap gave $r, wanted $((PIPE_BASE)); nothing else was changed"; exit 1; }
fi
poke $PIPE_BASE < "$d/pipe.bin"
[ "$(peek $PIPE_BASE $((PIPE_BYTES / 4)))" = "$(hex "$d/pipe.bin")" ] || { echo "code write failed; nothing else was changed"; exit 1; }
call $PIPE_BASE                                               # pipe_init: opens the ELD encoder
[ "$r" = 0 ] || { echo "pipe_init returned $r; nothing else was changed"; exit 1; }

# ---- switch over ----
w32 $((0x0c000000 | (PIPE_BASE + 16) >> 2)) | poke $MASKCALL   # the app's audio leaves the live buffer
w32 $((PIPE_BASE + 8)) | poke $TABLE                           # capture now also feeds our ELD encoder,
w32 $((PIPE_BASE + 28)) | poke $TABLE_RAW                      # through whichever of the two entries the app uses
hold                                                           # a live view opened since the check above
call $SWITCH_CODEC 1                                           # the app's own encoder becomes AAC-LC
echo "loaded at $PIPE_BASE: capture entry $(peek $TABLE 1), mask call $(peek $MASKCALL 1), codec switch returned $r"
usleep 2000000
echo "capture calls seen: $(peekw $PIPE_CAPTURES); ELD frames pushed to the live buffer: $(peekw $PIPE_PUSHED), failed: $(peekw $PIPE_FAILED)"
