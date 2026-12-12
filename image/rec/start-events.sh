#!/bin/sh
# MP4 event clips beside the continuous ones. $1 is the directory holding e30_rec
# and e30_motion. Runs from RAM. e30_motion keeps /tmp/e30-motion-on in place while
# the app reports motion; the second e30_rec writes Camera00/event/... around it.
PATH=${E30_PATH:-/system/bin:/bin:/sbin:/usr/bin:/usr/sbin}
export PATH
[ -f /etc/TZ ] && { TZ=$(cat /etc/TZ); export TZ; }     # clip names and log times are local time
src=$1
state=${E30_EVENTS_RUN:-/run/e30-events}
ram=${E30_RAM:-/tmp}
# With clips=events in e30/settings there is no continuous recorder, so this one frees space.
settings=${2:-$src/settings}
setting() { sed -n "s/^$1=\([a-z]*\)$/\1/p" "$settings" 2>/dev/null | sed -n '$p'; }
space="--reserve-mb 1280"
[ "$(setting clips)" = events ] && { space="--reserve-mb 1536"; [ "$(setting retention)" = off ] || space="--retention oldest $space"; }
umask 077
mkdir "$state" 2>/dev/null || exit 0        # already started this boot
cp "$src/e30_motion" "$state/" || exit 1
chmod 700 "$state/e30_motion"
mode=${E30_EVENT_MODE:-events}
set -- --file "$ram/e30-motion-on"
case " $E30_STARTED " in *" onvif "*)
    set -- "$@" --feed "$state/history"
    if ln "$state/e30_motion" "$state/e30_onvif"; then
        (while :; do
            address=$(ip -4 addr show dev wlan0 2>/dev/null | awk '$1 == "inet" {
                split($2,a,"/"); split(a[1],b,".");
                if (b[1]==10 || (b[1]==192 && b[2]==168) || (b[1]==172 && b[2]>=16 && b[2]<=31)) {print a[1]; exit}
            }')
            [ -z "$address" ] || "$state/e30_onvif" --onvif "$address" "$E30_STATE/rtsp-credentials" "$state/history"
            sleep 5
        done >> "$ram/e30-onvif.log" 2>&1 &)
    fi ;;
esac
umask 022

(while :; do "$state/e30_motion" "$@"; sleep 5; done >> "$ram/e30-motion.log" 2>&1 &)

[ "$mode" = events ] || exit 0
cp "$src/e30_rec" "$state/" && chmod 700 "$state/e30_rec" || exit 1

first_key() {
    pid=$(pidof "$1") || return 1
    sed -n -e '/SYSV/{' -e 's/.*SYSV\([0-9a-f]*\).*/\1/p' -e q -e '}' "${E30_PROC:-/proc}/$pid/maps" 2>/dev/null
}

while :; do
    key=$(first_key record_eufy)
    if [ -n "$key" ] && grep -q ' /media/mmcblk0p1 ' "${E30_MOUNTS:-/proc/mounts}"; then
        # Unless clips=events, the continuous recorder frees space for both, down to 1536 MiB.
        "$state/e30_rec" --key "0x$key" --root /media/mmcblk0p1 --clips events --motion-file "$ram/e30-motion-on" $space
    fi
    sleep 5
done
