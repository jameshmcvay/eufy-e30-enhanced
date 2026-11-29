#!/bin/sh
# Everything that changes the running app after boot, in order, one step at a time.
#   sequence.sh CARD_DIR STEP...     CARD_DIR is /media/mmcblk0p1/e30; STEP is uhd, audio, rec or events
# Started in the background by the boot hook, which has already removed each
# step's NAME-once file. The steps share one call stub inside the app, so they
# must not overlap. A step that fails stops the sequence. Each step that has a
# NAME-keep file gets its NAME-once file back only after ten healthy minutes,
# because a setting the app cannot hold can take over a minute to reset it.
PATH=/system/bin:/bin:/sbin:/usr/bin:/usr/sbin
export PATH
card=$1; shift
log() { echo "$(sed 's/ .*//' /proc/uptime) $*"; }
while [ "$(sed 's/\..*//' /proc/uptime)" -lt 45 ]; do sleep 2; done      # after the HomeKit buffers exist
app=$(pidof baize_eufy) || exit 1
rm -rf /tmp/e30-seq && mkdir /tmp/e30-seq || exit 1
done_steps=
for step in "$@"; do
    [ "$(pidof baize_eufy)" = "$app" ] || { log "the app restarted, stopping"; exit 1; }
    case $step in
    uhd)        # channel 0 back to 3840x2160 H.265 at 15 fps
        cp -r "$card/uhd" /tmp/e30-seq/uhd && sh /tmp/e30-seq/uhd/uhd.sh /tmp/e30-seq/uhd || { log "uhd failed"; exit 1; } ;;
    audio)      # AAC-LC as the app's encoder, AAC-ELD from us for HomeKit live view
        cp -r "$card/audiopipe" /tmp/e30-seq/audiopipe && sh /tmp/e30-seq/audiopipe/load.sh /tmp/e30-seq/audiopipe || { log "audio failed"; exit 1; } ;;
    rec)        # stop the stock recorder starting clips, then run ours
        cp -r "$card/recstop" /tmp/e30-seq/recstop && cp "$card/patch/patch.sh" /tmp/e30-seq/patch.sh &&
            sh /tmp/e30-seq/patch.sh /tmp/e30-seq/recstop record_eufy || { log "recstop failed"; exit 1; }
        cp "$card/start-rec.sh" /tmp/e30-seq/start-rec.sh && (sh /tmp/e30-seq/start-rec.sh "$card" >> /tmp/e30-rec.log 2>&1 &) ;;
    events)     # motion listener and a second recorder for event clips
        cp "$card/start-events.sh" /tmp/e30-seq/start-events.sh && (sh /tmp/e30-seq/start-events.sh "$card" >> /tmp/e30-events.log 2>&1 &) ;;
    esac
    log "$step done"; done_steps="$done_steps $step"
    sleep 3
done
sleep 600
if [ "$(pidof baize_eufy)" = "$app" ]; then
    for step in $done_steps; do [ -f "$card/$step-keep" ] && : > "$card/$step-once"; done
    log "re-armed:$done_steps"
fi
