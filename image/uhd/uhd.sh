#!/bin/sh
# Put channel 0 back to 3840x2160 H.265 on a HomeKit-paired camera (RAM only).
#   uhd.sh DIR [FPS]    DIR holds call.sh, the stub files, max4k.bin and steps/N.bin
# Steps 1 to 5 set the frame rate and keyframe interval. With FPS they come from DIR/fpsFPS/
# (the flashed image carries fps15 and fps20); otherwise from steps/, which e30ctl rewrites.
PATH=${E30_PATH:-/system/bin:/bin:/sbin:/usr/bin:/usr/sbin}
d=$1; fps=$2
p=$(pidof baize_eufy) || exit 1
mem=${E30_PROC:-/proc}/$p/mem
word() { dd if=$mem bs=4 skip=$(($1/4)) count=1 2>/dev/null | hexdump -v -e '1/4 "%u"'; }
# Only on a HomeKit-mode boot: stream 0 is H.264 with a 1920x1080 maximum. Not paired, the app runs
# it as H.265 ("1 1920 1080" here: 1080p at 15 fps, channel 1 off; 2304x1296 on another camera)
# and 4K waits for a paired boot.
state="$(word 0xb26e1c) $(word 0xb26e24) $(word 0xb26e28)"
case "$state" in 1\ *) echo "HomeKit is not paired (stream 0: $state): channel 0 stays as the app runs it until a paired boot"; exit 0 ;; esac
[ "$state" = "0 1920 1080" ] || { echo "stream 0 not in HomeKit-mode state ($state), nothing done"; exit 0; }
dd if="$d/max4k.bin" of=$mem bs=4 seek=$((0xb26e24/4)) conv=notrunc 2>/dev/null
for n in 1 2 3 4 5 6 7; do
    f=$d/steps/$n.bin; [ -n "$fps" ] && [ -f "$d/fps$fps/$n.bin" ] && f=$d/fps$fps/$n.bin
    cp "$f" "$d/params.bin" && sh "$d/call.sh" "$d" || { echo "step $n failed"; exit 1; }
    sleep 3
done
echo "done at $(cat /proc/uptime): $(impdbg --enc_info | grep 'CHANNEL 0')"
