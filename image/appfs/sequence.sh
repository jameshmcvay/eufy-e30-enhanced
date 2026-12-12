#!/bin/sh
# The steps that change the running app after boot, in order, one at a time.
#   sequence.sh STEP...     STEP is uhd, audio, rec or events
# uhd and audio share one call stub inside the app, so they must not overlap. A
# step that fails stops the sequence with a non-zero exit, which health.sh reports.
# audio can outlast the sequence: its loader waits while a HomeKit live view is open.
# start.sh exports the E30_* variables.
PATH=${E30_PATH:-/system/bin:/bin:/sbin:/usr/bin:/usr/sbin}; export PATH
sys=$E30_SYS; ram=$E30_RAM; uptime=${E30_UPTIME:-/proc/uptime}
log() { echo "$(sed 's/ .*//' "$uptime") $*"; }
while [ "$(sed 's/\..*//' "$uptime")" -lt "${E30_SEQUENCE_AT:-45}" ]; do sleep 2; done      # after the HomeKit buffers exist
app=$(pidof baize_eufy) || { log "the app is not running"; exit 1; }
rm -rf "$ram/e30-seq" && mkdir "$ram/e30-seq" || exit 1
for step in "$@"; do
    [ "$(pidof baize_eufy)" = "$app" ] || { log "the app restarted, stopping"; exit 1; }
    case $step in
    uhd)        # channel 0 back to 3840x2160 H.265 at the saved rate
        cp -r "$sys/uhd" "$ram/e30-seq/uhd" && sh "$ram/e30-seq/uhd/uhd.sh" "$ram/e30-seq/uhd" "$E30_FPS" || { log "uhd failed"; exit 1; } ;;
    audio)      # AAC-LC as the app's encoder, AAC-ELD from us for HomeKit; the later steps do not wait for a held load
        cp -r "$sys/audiopipe" "$ram/e30-seq/audiopipe" || { log "audio failed"; exit 1; }
        (sh "$ram/e30-seq/audiopipe/load.sh" "$ram/e30-seq/audiopipe"; r=$?; [ $r = 0 ] && log "audio done"; echo $r > "$ram/e30-seq/audio.exit") &
        n=0; while [ ! -f "$ram/e30-seq/audio.exit" ] && [ $n -lt "${E30_AUDIO_POLLS:-150}" ] &&
                   ! grep -q 'waiting for the HomeKit live view' "$ram/e30-sequence.log" 2>/dev/null; do sleep 0.2; n=$((n + 1)); done
        case "$(cat "$ram/e30-seq/audio.exit" 2>/dev/null)" in
            0) ;;
            '') log "audio has not finished, carrying on" ;;
            *) log "audio failed"; exit 1 ;;
        esac
        sleep "${E30_STEP_GAP:-3}"; continue ;;
    rec)        # stop the stock recorder starting clips, then run ours
        sh "$sys/patch/patch.sh" "$sys/recstop" record_eufy || { log "recstop failed"; exit 1; }
        (sh "$sys/start-rec.sh" "$sys/bin" "$E30_SETTINGS" >> "$ram/e30-rec.log" 2>&1 &) ;;
    events|motion)     # one listener for whichever consumers are enabled
        (E30_EVENT_MODE=$step sh "$sys/start-events.sh" "$sys/bin" "$E30_SETTINGS" >> "$ram/e30-events.log" 2>&1 &) ;;
    esac
    log "$step done"
    sleep "${E30_STEP_GAP:-3}"
done
