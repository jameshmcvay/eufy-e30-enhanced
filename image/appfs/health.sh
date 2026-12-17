#!/bin/sh
# Confirms that this boot's extras are working, then clears the boot-pending marker.
#   health.sh SEQUENCE_EXIT
# The results themselves are checked, once after the sequence and again ten
# minutes after power-on, because a setting the app cannot hold can take over a
# minute to reset it. A failure is written to /tmp/e30/status and to
# last-verdict, and boot-pending stays for the next boot to count.
# start.sh exports the E30_* variables.
PATH=${E30_PATH:-/system/bin:/bin:/sbin:/usr/bin:/usr/sbin}; export PATH
sys=$E30_SYS; ram=$E30_RAM; state=$E30_STATE; run=$ram/e30
uptime=${E30_UPTIME:-/proc/uptime}; mounts=${E30_MOUNTS:-/proc/mounts}
log() { echo "$(sed 's/ .*//' "$uptime") $*"; }
mounted() { grep -q ' /media/mmcblk0p1 ' "$mounts"; }
setting() { v=; [ -n "$E30_SETTINGS" ] && v=$(sed -n "s/^$1=\([a-z0-9]*\)$/\1/p" "$E30_SETTINGS" 2>/dev/null | sed -n '$p'); echo "${v:-$2}"; }
ran() { case " $E30_STARTED $E30_STEPS " in *" $1 "*) return 0 ;; esac; return 1; }
fail() {
    echo "unhealthy: $*" > "$run/status"; log "unhealthy: $*"
    [ -n "$state" ] && { echo "$*" > "$state/last-verdict"; sync; }
    exit 1
}
last_clip() { sed -n 's/^e30_rec: \(\/.*\.mp4\) .*/\1/p' "$1" 2>/dev/null | sed -n '$p'; }

check() {
    notes=
    [ "$(pidof baize_eufy)" = "$E30_APP" ] || { why="the app restarted"; return 1; }
    if [ -n "$E30_PATCHED" ]; then
        sh "$sys/patch/patch.sh" --verify "$sys/patch" > /dev/null 2>&1 || { why="the RAM patches are not in place"; return 1; }
    else notes="$notes; no RAM patches or 4K this boot"; fi
    if [ "$(setting updater allowed)" = blocked ]; then
        [ -s "$sys/updater/patches.txt" ] || { why="the updater block is not in place"; return 1; }
        sh "$sys/patch/patch.sh" --verify "$sys/updater" > /dev/null 2>&1 || { why="the updater block is not in place"; return 1; }
    fi
    if ran uhd && grep -q 'HomeKit is not paired' "$ram/e30-sequence.log" 2>/dev/null; then
        notes="$notes; HomeKit is not paired, so channel 0 stays as the app runs it until a paired boot"
    elif ran uhd; then
        enc=$(impdbg --enc_info 2>/dev/null | sed -n 's/.*CHANNEL 0 *\([0-9]*\)x *\([0-9]*\) *START \(H26[45]\).*Fps:\([0-9]*\).*/\1x\2 \3 \4/p')
        set -- $enc
        [ "$1" = 3840x2160 ] && [ "$2" = H265 ] || { why="channel 0 is ${enc:-not encoding}, not 3840x2160 H265"; return 1; }
        d=$(($3 - E30_FPS)); [ "$d" -ge -2 ] && [ "$d" -le 2 ] || { why="channel 0 runs at $3 fps, not $E30_FPS"; return 1; }
    fi
    if [ -d "${E30_HK3_RUN:-/run/e30-hk3}" ]; then     # 4K HomeKit: prepare.sh set it up before guard and homekit started
        x=$(cat "${E30_HK3_RUN:-/run/e30-hk3}/sender.pid" 2>/dev/null)
        case " $(pidof hk3tx) " in *" ${x:-none} "*) ;; *) why="4K HomeKit: hk3tx is not running"; return 1 ;; esac
        k=$(sed -n 's/.*SYSV\([0-9a-f]*\).*/\1/p' "${E30_PROC:-/proc}/$(pidof record_eufy)/maps" 2>/dev/null | sed -n 1p)
        h=$(pidof homekit) && grep -q hk3.so "${E30_PROC:-/proc}/$h/maps" 2>/dev/null || { why="4K HomeKit: homekit is running without hk3.so"; return 1; }
        a=$(sed -n 's/.*SYSV\([0-9a-f]*\).*/\1/p' "${E30_PROC:-/proc}/$h/maps" | sort -u | sed -n '2p')
        maps=${E30_PROC:-/proc}/$x/maps
        grep -q "SYSV${k:-none} " "$maps" 2>/dev/null || { why="4K HomeKit: hk3tx is not reading the recorder's buffer"; return 1; }
        grep -q "SYSV${a:-none} " "$maps" 2>/dev/null || { why="4K HomeKit: hk3tx is not reading HomeKit audio"; return 1; }
    fi
    if ran audio; then        # the loader holds its codec switch while a HomeKit live view is open
        a=$ram/e30-seq/audio.exit; grace=${E30_AUDIO_GRACE:-30}; n=0
        while [ ! -f "$a" ] && [ $n -lt "$grace" ]; do
            case "$(grep -E 'waiting for the HomeKit live view|the live view closed' "$ram/e30-sequence.log" 2>/dev/null | sed -n '$p')" in *waiting*) break ;; esac
            sleep 1; n=$((n + 1))
        done
        case "$(cat "$a" 2>/dev/null)" in
            0) ;;
            '') [ $n -lt "$grace" ] || { why="the audio step did not finish"; return 1; }
                notes="$notes; audio waits for the HomeKit live view to close" ;;
            *) why="the audio step failed"; return 1 ;;
        esac
    fi
    if ran rtsp; then
        if ip -4 addr show dev wlan0 2>/dev/null | grep -q inet; then
            pidof e30_rtspd > /dev/null && netstat -tln 2>/dev/null | grep -q ':8554 ' || { why="RTSP is not listening on port 8554"; return 1; }
        else notes="$notes; Wi-Fi has no address, RTSP not checked"; fi
    fi
    if ran onvif; then
        pidof e30_motion >/dev/null && pidof e30_onvif >/dev/null && netstat -tln 2>/dev/null | grep -q ':8081 ' ||
            notes="$notes; ONVIF unavailable"
    fi
    if ran events; then pidof e30_motion > /dev/null || { why="the motion listener is not running"; return 1; }; fi
    if ran rec && [ "$(setting clips both)" != events ] && [ "$(setting retention oldest)" != off ]; then
        if mounted; then
            f=$(last_clip "$ram/e30-rec.log")
            low=$(sed -n 's/^e30_rec: less than \([0-9]*\) MiB free, not recording$/\1/p' "$ram/e30-rec.log" 2>/dev/null | sed -n '$p')
            if [ -z "$f" ] && [ -n "$low" ]; then      # a full card is not the image's fault, so it does not count against the boot
                notes="$notes; the card has less than $low MiB free and the recorder deletes only its own clips, so it is not recording"
            else
                [ -n "$f" ] || { why="the recorder has not opened a clip"; return 1; }
                a=$(wc -c < "$f" 2>/dev/null); sleep "${E30_GROW_S:-4}"
                if [ "$(last_clip "$ram/e30-rec.log")" = "$f" ]; then       # a new clip in between is as good as growth
                    b=$(wc -c < "$f" 2>/dev/null); [ "${b:-0}" -gt "${a:-0}" ] || { why="the clip being recorded is not growing"; return 1; }
                fi
            fi
        else notes="$notes; card not mounted, recorder not checked"; fi
    fi
    return 0
}

[ "$1" = 0 ] || fail "a start step failed: $(sed -n '$p' "$ram/e30-sequence.log" 2>/dev/null)"
sleep "${E30_SETTLE_S:-20}"
check || fail "$why"
log "first check passed$notes"
while [ "$(sed 's/\..*//' "$uptime")" -lt "${E30_CONFIRM_AT:-600}" ]; do sleep 5; done
check || fail "$why"
[ -n "$state" ] && { rm -f "$state/boot-pending" "$state/boot-retries" "$state/last-verdict"; sync; }
echo "confirmed$notes" > "$run/status"; log "confirmed$notes"
