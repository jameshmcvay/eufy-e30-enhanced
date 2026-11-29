#!/bin/sh
# Plain MP4 recording to the SD card, in the stock recorder's folders. $1 is the
# directory holding e30_rec. Runs from RAM. Started by boot/sequence.sh after the
# stock recorder has been stopped from starting clips of its own.
PATH=/system/bin:/bin:/sbin:/usr/bin:/usr/sbin
export PATH
[ -f /etc/TZ ] && { TZ=$(cat /etc/TZ); export TZ; }     # clip names are local time
src=$1
state=/run/e30-rec
# The settings file (written by e30ctl; $2, default settings beside e30_rec): clips=continuous|events|both, retention=oldest|off.
settings=${2:-$src/settings}
setting() { sed -n "s/^$1=\([a-z]*\)$/\1/p" "$settings" 2>/dev/null | sed -n '$p'; }
[ "$(setting clips)" = events ] && { echo "clips=events: no continuous recorder"; exit 0; }
keep="--retention oldest"; [ "$(setting retention)" = off ] && keep=
umask 077
mkdir "$state" 2>/dev/null || exit 0        # already started this boot
cp "$src/e30_rec" "$state/" || exit 0
chmod 700 "$state/e30_rec"
umask 022

first_key() {
    pid=$(pidof "$1") || return 1
    sed -n '/SYSV/{s/.*SYSV\([0-9a-f]*\).*/\1/p;q}' "/proc/$pid/maps" 2>/dev/null
}

while :; do
    key=$(first_key record_eufy)
    if [ -n "$key" ] && grep -q ' /media/mmcblk0p1 ' /proc/mounts; then
        # At about 470 MiB free the app deletes every clip it has not indexed, so stay well above.
        "$state/e30_rec" --key "0x$key" --root /media/mmcblk0p1 $keep --reserve-mb 1536
    fi
    sleep 5
done
