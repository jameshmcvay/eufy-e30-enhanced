#!/bin/sh
# Write an appfs image to mtd3 the way baize_upgrade does. Run it on the Mac:
#   flash_appfs.sh            dry run: copy the files to the card and check everything, write nothing
#   flash_appfs.sh --write    flash the built image (needs the owner's go-ahead)
#   flash_appfs.sh --write --stock    flash the stock appfs from the backup instead
# The camera side runs detached from RAM tools only. rec_data reads abababab 00000000
# while appfs is written, so a reset in between boots recovery. A failed write or
# check puts the stock appfs back; if that fails too, recovery is left armed.
B=$HOME/.local/state/eufy-e30
if [ "$(uname -s)" = Darwin ]; then
    cd "$(dirname "$0")/.." || exit 1
    # The backup taken before any change: $E30_BACKUP, else $B/backup, else the oldest $B/flash-backup-*.
    K=${E30_BACKUP:-$(ls -d "$B/backup" "$B"/flash-backup-* 2>/dev/null | sed -n 1p)}
    [ -f "$K/mtd3-appfs.bin" ] && [ -f "$K/mtd8-rec_data.bin" ] || { echo "no flash backup in ${K:-$B/backup}"; exit 2; }
    write=; img=$B/build/appfs-e30.img
    for a; do case $a in --write) write=--write ;; --stock) img=$K/mtd3-appfs.bin ;;
        *) echo "unknown option $a"; exit 2 ;; esac; done
    stock=$K/mtd3-appfs.bin; rec=$K/mtd8-rec_data.bin
    x=$(mktemp -d); trap 'rm -rf "$x"' EXIT
    python3 -c "import sys; b=bytearray(open(sys.argv[1],'rb').read()); assert b[:8]==bytes.fromhex('ababababcdcdcdcd'); \
b[4:8]=bytes(4); open(sys.argv[2],'wb').write(b)" "$rec" "$x/recdata-enter.bin" || exit 1
    m() { md5 -q "$1"; }
    tools/ssh.sh 'mkdir -p /media/mmcblk0p1/e30/flash' || exit 1
    for pair in "$img:image.bin" "$stock:stock.bin" "$rec:recdata-normal.bin" "$x/recdata-enter.bin:recdata-enter.bin"; do
        src=${pair%%:*}; dst=${pair##*:}
        [ "$(tools/ssh.sh "md5sum /media/mmcblk0p1/e30/flash/$dst 2>/dev/null" | sed 's/ .*//')" = "$(m "$src")" ] && continue
        echo "copying $dst"; tools/ssh.sh "cat > /media/mmcblk0p1/e30/flash/$dst.part && mv /media/mmcblk0p1/e30/flash/$dst.part /media/mmcblk0p1/e30/flash/$dst" < "$src" || exit 1
    done
    tools/ssh.sh 'cat > /media/mmcblk0p1/e30/flash/flash_appfs.sh && sync' < tools/flash_appfs.sh || exit 1
    args="$(m "$img") $(stat -f %z "$img") $(m "$stock") $(m "$rec") $(m "$x/recdata-enter.bin")"
    if [ -z "$write" ]; then exec tools/ssh.sh "sh /media/mmcblk0p1/e30/flash/flash_appfs.sh check $args"; fi
    tools/ssh.sh "(sh /media/mmcblk0p1/e30/flash/flash_appfs.sh write $args > /dev/null 2>&1 &)" || exit 1
    sleep 5; seen=0; t0=$(date +%s); done=
    while [ -z "$done" ] && [ $(( $(date +%s) - t0 )) -lt 1200 ]; do
        if l=$(tools/ssh.sh 'cat $(ls -t /media/mmcblk0p1/e30/flash/flash-*.log | sed -n 1p)' 2>/dev/null); then
            echo "$l" | sed -n "$((seen + 1)),\$p"; seen=$(echo "$l" | wc -l)
            echo "$l" | grep -q 'stopped before writing' && exit 1
            echo "$l" | grep -q 'rebooting' && done=1
        fi
        sleep 10
    done
    [ -n "$done" ] || { echo "no 'rebooting' line after 20 minutes; look at the camera before doing anything else"; exit 1; }
    echo "waiting for the camera to come back"; sleep 30
    for i in $(seq 60); do r=$(tools/ssh.sh 'sed "s/\..*//" /proc/uptime' 2>/dev/null) && [ "$r" -lt 600 ] && break; sleep 5; done
    exec tools/ssh.sh 'echo "up $(sed "s/ .*//" /proc/uptime)  camera $(date -u +%s)"; ls -d /system/e30 /system/ssh 2>&1;
        cat /tmp/e30-kpatch.log /tmp/e30-start.log 2>&1; for p in $(pidof ai_eufy); do readlink /proc/$p/exe; done;
        sed -n "\$p" $(ls -t /media/mmcblk0p1/e30/flash/flash-*.log | sed -n 1p)'
fi

# On the camera: MODE IMG_MD5 IMG_SIZE STOCK_MD5 RECDATA_MD5 ENTER_MD5
export PATH=/bin:/sbin:/usr/bin:/usr/sbin
trap '' HUP
mode=$1; img_md5=$2; img_size=$3; stock_md5=$4; rec_md5=$5; enter_md5=$6
d=/media/mmcblk0p1/e30/flash
log=$d/flash-$(date +%Y%m%dT%H%M%S).log
say() { echo "$(date +%H:%M:%S) $(sed 's/ .*//' /proc/uptime) $*" >> "$log"; [ "$mode" = check ] && echo "$*"; sync; }
fail() { say "FAIL: $*"; bad=1; }
head8() { dd if="$1" bs=8 count=1 2>/dev/null | hexdump -v -e '8/1 "%02x"'; }
md5() { md5sum "$1" | sed 's/ .*//'; }
blocks=$((img_size / 4096)); [ $((blocks * 4096)) = "$img_size" ] || blocks=
mtd3_md5() { dd if=/dev/mtd3 bs=4096 count="$1" 2>/dev/null | md5sum | sed 's/ .*//'; }
# "PID EXE" for everything running from /system except guard, our readers of the app's buffers, and our scripts run from /system/e30.
to_stop() {
    for p in /proc/[0-9]*; do
        e=$(readlink $p/exe 2>/dev/null)
        case $e in
            /system/bin/guard) ;;
            /system/*|/run/e30-rec/*|/run/e30-events/*|/run/e30-rtsp/*) echo "${p#/proc/} $e" ;;
            *)  # a shell still reading one of our scripts from the partition about to be rewritten
                case "$(tr '\0' ' ' < $p/cmdline 2>/dev/null)" in *" /system/e30/"*) echo "${p#/proc/} script:$(tr '\0' ' ' < $p/cmdline | sed 's|.*/system/e30/\([^ ]*\).*|\1|')" ;; esac ;;
        esac
    done
}

say "mode $mode, image md5 $img_md5, $img_size bytes"
bad=
grep -q '^mtd3: 01190000 00008000 "appfs"' /proc/mtd || fail "mtd3 is not the 17,984 KiB appfs"
grep -q '^mtd8: 00010000 00008000 "rec_data"' /proc/mtd || fail "mtd8 is not rec_data"
[ -n "$blocks" ] && [ "$img_size" -le 18415616 ] || fail "image size $img_size does not fit or is not whole 4 KiB blocks"
[ "$(md5 $d/image.bin)" = "$img_md5" ] || fail "image.bin on the card does not match"
[ "$(md5 $d/stock.bin)" = "$stock_md5" ] || fail "stock.bin on the card does not match the backup"
[ "$(md5 $d/recdata-normal.bin)" = "$rec_md5" ] || fail "recdata-normal.bin does not match the backup"
[ "$(md5 $d/recdata-enter.bin)" = "$enter_md5" ] || fail "recdata-enter.bin does not match"
[ "$(head8 $d/recdata-enter.bin)" = abababab00000000 ] || fail "recdata-enter.bin does not start abababab 00000000"
[ "$(md5 /dev/mtd8)" = "$rec_md5" ] || fail "rec_data on flash differs from the backup"
now=$(md5 /dev/mtd3)
if [ "$now" = "$stock_md5" ]; then say "appfs now: stock"
elif [ -d /system/e30 ]; then say "appfs now: an e30 image (MD5 of the whole partition $now)"
else fail "appfs now is neither stock nor an e30 image ($now)"; fi
command -v flashcp > /dev/null || fail "no flashcp"
[ "$(readlink /proc/$(pidof guard)/exe)" = /system/bin/guard ] || fail "guard is not running"
others=
for p in /proc/[0-9]*; do
    e=$(readlink $p/exe 2>/dev/null); [ -n "$e" ] || continue
    case $e in /system/*) continue ;; esac
    grep -q ' /system/' $p/maps 2>/dev/null && others="$others ${p#/proc/}:$e"
done
[ -z "$others" ] || fail "processes outside /system map files from it:$others"
say "will stop: $(to_stop | sed 's|.*/||' | tr '\n' ' ')"
if [ -n "$bad" ]; then say "stopped before writing"; exit 1; fi
if [ "$mode" != write ]; then say "dry run: all checks passed, nothing written"; exit 0; fi

touch /tmp/upgrading; say "guard's checks off; waiting 12 s"; sleep 12
for round in 1 2; do to_stop | while read pid e; do kill -9 $pid; done; sleep 2; done
left=$(to_stop | sed 's/^[0-9]* //' | tr '\n' ' ')
[ -z "$left" ] || { say "still running from /system: $left; leaving rec_data alone and rebooting"; sync; reboot; exit 1; }
say "stopped; MemAvailable $(grep MemAvailable /proc/meminfo | sed 's/[^0-9]//g') kB"

flashcp -v $d/recdata-enter.bin /dev/mtd8 >> "$log" 2>&1
[ "$(head8 /dev/mtd8)" = abababab00000000 ] || { say "rec_data did not take abababab 00000000; nothing else written, rebooting"; sync; reboot; exit 1; }
say "rec_data: recovery armed"

restore() {
    say "writing the stock appfs back"
    flashcp -v $d/stock.bin /dev/mtd3 >> "$log" 2>&1
    if [ "$(md5 /dev/mtd3)" = "$stock_md5" ]; then say "stock appfs verified"; return 0; fi
    say "stock appfs did not verify; leaving recovery armed"; return 1
}
say "writing appfs"
if flashcp -v $d/image.bin /dev/mtd3 >> "$log" 2>&1 && [ "$(mtd3_md5 $blocks)" = "$img_md5" ]; then
    say "appfs written and verified"; ok=1
else
    say "appfs write or check failed"; ok=; restore && ok=1
fi
if [ -n "$ok" ]; then
    flashcp -v $d/recdata-normal.bin /dev/mtd8 >> "$log" 2>&1
    if [ "$(md5 /dev/mtd8)" = "$rec_md5" ]; then say "rec_data back to abababab cdcdcdcd"
    else say "rec_data did not restore; recovery stays armed"; fi
fi
say "rebooting"; sync; sleep 1
reboot; sleep 30; reboot -f
