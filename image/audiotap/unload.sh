#!/bin/sh
# Remove the audio tap: put the original capture function back. The mapped
# buffer and the 512-byte code block stay until the app restarts.
#   unload.sh DIR
# Not yet run on a camera.
d=$1; . "$d/lib.sh"
if [ "$(peek $TABLE 1)" = $ORIG ]; then echo "capture entry is already the original"; else
    w32 0x006b01fc | poke $TABLE
    [ "$(peek $TABLE 1)" = $ORIG ] || { echo "could not restore the capture entry"; exit 1; }
fi
usleep 200000                                    # let a call already inside the tap return
w32 0 | poke $RING_SLOT
echo "capture entry restored to $(peek $TABLE 1); buffer file $RING_FILE can be deleted"
