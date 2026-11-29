#!/bin/sh
# RTSP from the recorder's stream buffer, port 8554 on wlan0. $1 is the
# directory holding e30_rtspd; $2 is the credentials file (default: rtsp-credentials
# in the same directory). Runs from RAM.
#
# Audio is the app's own from the same buffer: AAC-LC once the audio step has
# switched its encoder, AAC-ELD before that. The AI process's raw-audio buffer
# is not used: the app stops filling it while the AI side is idle, which left
# minute-long holes around motion (24 November 2026).
PATH=/system/bin:/bin:/sbin:/usr/bin:/usr/sbin
export PATH
src=$1; cred=${2:-$src/rtsp-credentials}
state=/run/e30-rtsp
umask 077
mkdir "$state" 2>/dev/null || exit 0        # already started this boot
cp "$src/e30_rtspd" "$state/" && cp "$cred" "$state/rtsp-credentials" || exit 0
chmod 700 "$state/e30_rtspd"

# First SysV segment a process has mapped: the recorder has one (channel 0).
first_key() {
    pid=$(pidof "$1") || return 1
    sed -n '/SYSV/{s/.*SYSV\([0-9a-f]*\).*/\1/p;q}' "/proc/$pid/maps" 2>/dev/null
}

while :; do
    address=$(ip -4 addr show dev wlan0 2>/dev/null | awk '
        $1 == "inet" { split($2,a,"/"); split(a[1],b,".");
          if (b[1] == 10 || (b[1] == 192 && b[2] == 168) ||
              (b[1] == 172 && b[2] >= 16 && b[2] <= 31)) { print a[1]; exit } }')
    key=$(first_key record_eufy)
    if [ -n "$address" ] && [ -n "$key" ]; then
        "$state/e30_rtspd" --key "0x$key" --bind "$address" --port 8554 --auth "$state/rtsp-credentials"
    fi
    sleep 5
done
