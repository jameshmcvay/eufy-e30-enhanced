#!/bin/sh
# 4K HomeKit (`e30ctl homekit CAMERA 4k`), run by app_init.sh before guard starts.
# In 4K mode it starts hk3tx and prints the library guard and homekit are then started with;
# otherwise, or if anything is not as expected, it prints nothing and the camera starts stock.
#   HK3=$(prepare.sh)
# The E30_HK3_* variables point it elsewhere for tests.
PATH=${E30_HK3_PATH:-/system/bin:/bin:/sbin:/usr/bin:/usr/sbin}
state=${E30_HK3_STATE:-/data/e30}; sys=${E30_HK3_SYS:-/system/e30}; run=${E30_HK3_RUN:-/run/e30-hk3}
tmp=${E30_HK3_TMP:-/tmp}; homekit=${E30_HK3_HOMEKIT:-/system/bin/homekit}; proc=${E30_HK3_PROC:-/proc}
say() { echo "$*" >&2; }

# start.sh alone updates the markers after guard starts.
may_start() {
    [ ! -f "$1/boot-failed" ] || return 1
    [ -f "$1/boot-pending" ] || return 0
    n=$(cat "$1/boot-retries" 2>/dev/null); case $n in ''|*[!0-9]*) return 0 ;; esac
    [ "$n" -lt 2 ]
}
if [ "$1" = --may-start ]; then may_start "$2"; exit $?; fi

v=$(sed -n 's/^homekit=\([a-z0-9]*\)$/\1/p' "$state/settings" 2>/dev/null | sed -n '$p')
[ "$v" = 4k ] || exit 0
may_start "$state" || { say "the image refused this boot: HomeKit starts stock"; exit 0; }
[ "$(md5sum "$homekit" | sed 's/ .*//')" = "${E30_HK3_HOMEKIT_MD5:-6184f3863d84f8ba083c28d0cce73191}" ] || { say "not the homekit this was made for: HomeKit starts stock"; exit 0; }
fdk=; grep -q "  hk3/hk3fdk\$" "$sys/manifest.md5" 2>/dev/null && fdk=hk3/hk3fdk     # a lean hk3tx's helper, when the image carries one
for f in hk3/hk3.so hk3/hk3tx $fdk; do  # start.sh checks the manifest too, but only after guard and homekit have started
    want=$(sed -n "s|^\([0-9a-f]*\)  $f\$|\1|p" "$sys/manifest.md5")
    [ -n "$want" ] && [ "$(md5sum "$sys/$f" | sed 's/ .*//')" = "$want" ] || { say "$f does not match the manifest: HomeKit starts stock"; exit 0; }
done
mkdir -p "$run" "$tmp/hk3" && cp "$sys/hk3/hk3.so" "$sys/hk3/hk3tx" ${fdk:+"$sys/$fdk"} "$run/" && chmod 755 "$run/hk3tx" ${fdk:+"$run/hk3fdk"} || { say "could not set up $run: HomeKit starts stock"; exit 0; }
: > "$tmp/hk3-eld"; : > "$tmp/hk3-rec4k"
talk=$(sed -n 's/^talk=\([a-z]*\)$/\1/p' "$state/settings" 2>/dev/null | sed -n '$p')
[ "$talk" = off ] || : > "$tmp/hk3-talk-play"                    # Talk from Home plays through the speaker (`e30ctl talk`)
[ "$(readlink "$tmp/hk3/switches")" = "$state/hk3-switches" ] ||
    ln -s "$state/hk3-switches" "$tmp/hk3/switches" || { say "could not link kept switches: HomeKit starts stock"; exit 0; }
[ "$(readlink "$tmp/hk3/motion-enabled")" = "$state/hk3-motion-enabled" ] ||
    ln -s "$state/hk3-motion-enabled" "$tmp/hk3/motion-enabled" || { say "could not link kept motion setting: HomeKit starts stock"; exit 0; }
# The app gives its buffers their keys in the order they are asked for, which changes from boot to boot:
# 4K video is in the one record_eufy has attached, HomeKit's sound in the later of homekit's two.
keys() { p=$(pidof "$1") && sed -n 's/.*SYSV\([0-9a-f]*\).*/\1/p' "$proc/$p/maps" 2>/dev/null | sort -u; }
# hk3tx again if it stops; its log is cut short rather than left to grow in RAM
( while :; do
      [ "$(wc -c < "$tmp/hk3/hk3tx.log" 2>/dev/null || echo 0)" -gt 262144 ] && : > "$tmp/hk3/hk3tx.log"
      v=$(keys record_eufy | sed -n 1p); a=$(keys homekit | sed -n '2p')
      if [ -n "$v" ] && [ -n "$a" ]; then
          "$run/hk3tx" --key "0x$v" --audio-key "0x$a" < /dev/null >> "$tmp/hk3/hk3tx.log" 2>&1 &
          pid=$!; echo "$pid" > "$run/sender.pid"; wait "$pid"; rm -f "$run/sender.pid"
      fi
      sleep 2
  done ) < /dev/null > /dev/null 2>&1 &
say "4K HomeKit: hk3tx started, homekit and guard start with $run/hk3.so"
echo "$run/hk3.so"
