#!/bin/sh
# Undo load.sh: the app's encoder back to AAC-ELD for every buffer, both hooks removed.
# The mapped code stays, unused, until the app restarts.
#   unload.sh DIR
d=$1; . "$d/lib.sh"; . "$d/pipe.env"
if [ "$(peek $TABLE 1)" = $ORIG ] && [ "$(peek $TABLE_RAW 1)" = $ORIG_RAW ] && [ "$(peek $MASKCALL 1)" = $MASKCALL_ORIG ]; then echo "not loaded"; exit 0; fi
[ "$(peek $HOOK 1)" = $HOOK_ORIG ] || { echo "log call site is $(peek $HOOK 1), expected $HOOK_ORIG"; exit 1; }
stub_ready install || exit 1
hold
call $SWITCH_CODEC 2                                           # AAC-ELD again, as pairing sets it
w32 0x0c11dab3 | poke $MASKCALL                                # jal 0x476acc
w32 0x006b01fc | poke $TABLE
w32 0x006b0724 | poke $TABLE_RAW
[ "$(peek $TABLE 1)" = $ORIG ] && [ "$(peek $TABLE_RAW 1)" = $ORIG_RAW ] && [ "$(peek $MASKCALL 1)" = $MASKCALL_ORIG ] || { echo "could not restore"; exit 1; }
echo "unloaded: capture entry $(peek $TABLE 1), mask call $(peek $MASKCALL 1), codec switch returned $r"
