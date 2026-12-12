#!/bin/sh
# Starts everything of ours on a flashed image. app_init.sh runs it in the
# background right after baize_eufy and guard. Programs and patch sets are in
# /system/e30. Saved settings and boot markers are in /data/e30 once e30ctl has
# made it, else in e30/ on the card; with neither, the defaults run unmarked.
# docs/2K-ALIGNMENT.md, "Phase 2 design", has the files and the order.
# The E30_* variables are for tools/test_start.py.
PATH=${E30_PATH:-/system/bin:/bin:/sbin:/usr/bin:/usr/sbin}; export PATH
sys=${E30_SYS:-/system/e30}
data=${E30_DATA:-/data/e30}
root=${E30_CARDROOT:-/media/mmcblk0p1}
mounts=${E30_MOUNTS:-/proc/mounts}
uptime=${E30_UPTIME:-/proc/uptime}
ram=${E30_RAM:-/tmp}
run=$ram/e30
up() { sed 's/\..*//' "$uptime"; }
log() { echo "$(sed 's/ .*//' "$uptime") $*"; }
status() { echo "$*" > "$run/status"; log "$*"; }
mounted() { grep -q ' /media/mmcblk0p1 ' "$mounts"; }
mkdir -p "$run"; echo starting > "$run/status"

# Nothing runs from a tree that does not match its manifest.
( cd "$sys" && while read sum name; do [ "$(md5sum "$name" | sed 's/ .*//')" = "$sum" ] || exit 1; done < manifest.md5 ) ||
    { status "refused: /system/e30 does not match its manifest"; exit 1; }

# The card hook ran 8.0 to 8.4 s after power-on, and the RAM patches have only ever been applied from then.
while [ "$(up)" -lt 8 ]; do sleep 0.2; done

if [ -d "$data" ]; then state=$data
elif mounted && [ -d "$root/e30" ]; then state=$root/e30
else state=; fi
log "saved state: ${state:-none, running the defaults without markers}"
setting() { v=; [ -n "$state" ] && v=$(sed -n "s/^$1=\([a-z0-9]*\)$/\1/p" "$state/settings" 2>/dev/null | sed -n '$p'); echo "${v:-$2}"; }
on() { [ "$(setting "$1" "$2")" = on ]; }

# A boot that never reached "confirmed" is retried twice, then nothing of ours starts until
# `e30ctl profile CAMERA retry --apply` clears the refusal.
if [ -n "$state" ]; then
    [ -f "$state/boot-failed" ] && { status "refused: $(cat "$state/boot-failed")"; exit 0; }
    if [ -f "$state/boot-pending" ]; then
        n=$(cat "$state/boot-retries" 2>/dev/null); case $n in ''|*[!0-9]*) n=0 ;; esac; n=$((n + 1))
        if ! sh "$sys/hk3/prepare.sh" --may-start "$state"; then
            echo "three boots in a row were not confirmed (last: $(cat "$state/last-verdict" 2>/dev/null || echo no verdict))" > "$state/boot-failed"
            rm -f "$state/boot-pending" "$state/boot-retries"; sync
            status "refused: $(cat "$state/boot-failed")"; exit 0
        fi
        echo "$n" > "$state/boot-retries"; log "the last boot was not confirmed; retry $n of 2"
    fi
    cat "${E30_BOOT_ID:-/proc/sys/kernel/random/boot_id}" > "$state/boot-pending.new" && mv "$state/boot-pending.new" "$state/boot-pending"
    sync
fi

app=$(pidof baize_eufy)
# The RAM patches must land before the HomeKit buffers exist (about 20 s), and
# 4K without them would hand HomeKit a stream it cannot use.
late=; [ "$(up)" -lt 15 ] || late=1
started=; patched=
if on flight off; then        # these two need the card, however late it mounts
    ( until mounted; do sleep 1; done; mkdir -p "$root/e30/flight" && exec "$sys/bin/e30_flight" --out "$root/e30/flight" ) > /dev/null 2>&1 &
    started="$started flight"
fi
if on jflush off; then
    ( until mounted; do sleep 1; done; exec "$sys/bin/e30_jflush" --every-s 300 ) >> "$ram/e30-jflush.log" 2>&1 &
    started="$started jflush"
fi
if on patch on; then
    if [ -n "$late" ]; then log "too late for the RAM patches, so no 4K this boot"
    elif sh "$sys/patch/patch.sh" "$sys/patch" > "$ram/e30-patch.log" 2>&1; then patched=1; started="$started patch"
    else log "patch failed, so no 4K this boot"; fi
fi
if [ "$(setting updater allowed)" = blocked ] && [ -f "$sys/updater/patches.txt" ]; then
    if sh "$sys/patch/patch.sh" "$sys/updater" >> "$ram/e30-patch.log" 2>&1; then started="$started updater-block"; else log "updater block failed"; fi
fi
if on rtsp on; then
    if [ -n "$state" ] && [ -f "$state/rtsp-credentials" ]; then
        (sh "$sys/start-rtsp.sh" "$sys/bin" "$state/rtsp-credentials" >> "$ram/e30-rtsp.log" 2>&1 &)
        started="$started rtsp"
    else log "no RTSP credentials saved, so RTSP is not started"; fi
fi
steps=
[ -n "$patched" ] && on uhd on && steps="$steps uhd"
on audio on && steps="$steps audio"
on rec on && steps="$steps rec"
if on events on; then steps="$steps events"; fi
if on onvif off && [ -n "$state" ] && [ -s "$state/rtsp-credentials" ]; then
    started="$started onvif"
    on events on || steps="$steps motion"
fi
log "started:$started; sequence:$steps"

E30_SYS=$sys; E30_RAM=$ram; E30_STATE=$state; E30_APP=$app; E30_STARTED=$started; E30_STEPS=$steps
E30_PATCHED=$patched; E30_FPS=$(setting fps 20); E30_SETTINGS=${state:+$state/settings}
export E30_SYS E30_RAM E30_STATE E30_APP E30_STARTED E30_STEPS E30_PATCHED E30_FPS E30_SETTINGS
sh "$sys/sequence.sh" $steps > "$ram/e30-sequence.log" 2>&1
sh "$sys/health.sh" $?
