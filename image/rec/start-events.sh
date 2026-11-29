#!/bin/sh
# MP4 event clips beside the continuous ones. $1 is the directory holding e30_rec
# and e30_motion. Runs from RAM. e30_motion keeps /tmp/e30-motion-on in place while
# the app reports motion; the second e30_rec writes Camera00/event/... around it.
PATH=/system/bin:/bin:/sbin:/usr/bin:/usr/sbin
export PATH
[ -f /etc/TZ ] && { TZ=$(cat /etc/TZ); export TZ; }     # clip names and log times are local time
src=$1
state=/run/e30-events
# With clips=events in e30/settings there is no continuous recorder, so this one frees space.
settings=${2:-$src/settings}
setting() { sed -n "s/^$1=\([a-z]*\)$/\1/p" "$settings" 2>/dev/null | sed -n '$p'; }
space="--reserve-mb 1280"
[ "$(setting clips)" = events ] && { space="--reserve-mb 1536"; [ "$(setting retention)" = off ] || space="--retention oldest $space"; }
umask 077
mkdir "$state" 2>/dev/null || exit 0        # already started this boot
cp "$src/e30_rec" "$src/e30_motion" "$state/" || exit 0
chmod 700 "$state/e30_rec" "$state/e30_motion"
umask 022

(while :; do "$state/e30_motion" --file /tmp/e30-motion-on; sleep 5; done >> /tmp/e30-motion.log 2>&1 &)

first_key() {
    pid=$(pidof "$1") || return 1
    sed -n '/SYSV/{s/.*SYSV\([0-9a-f]*\).*/\1/p;q}' "/proc/$pid/maps" 2>/dev/null
}

while :; do
    key=$(first_key record_eufy)
    if [ -n "$key" ] && grep -q ' /media/mmcblk0p1 ' /proc/mounts; then
        # Unless clips=events, the continuous recorder frees space for both, down to 1536 MiB.
        "$state/e30_rec" --key "0x$key" --root /media/mmcblk0p1 --clips events --motion-file /tmp/e30-motion-on $space
    fi
    sleep 5
done
