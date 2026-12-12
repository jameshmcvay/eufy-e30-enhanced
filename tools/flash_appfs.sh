#!/bin/sh
# Write an appfs image to mtd3 the way baize_upgrade does. Run it on the Mac:
#   flash_appfs.sh            dry run: copy the files to the card and check everything, write nothing
#   flash_appfs.sh --write    flash the built image (needs the owner's go-ahead)
#   flash_appfs.sh --write --stock    flash the stock appfs from the backup instead
# The camera side runs detached from RAM tools only. rec_data reads abababab 00000000
# while appfs is written, so a reset in between boots recovery. A failed write or
# check puts the stock appfs back; if that fails too, recovery is left armed.
if [ "$(uname -s)" = Darwin ]; then
    cd "$(dirname "$0")/.." || exit 1
    apply=; stock=
    for a; do case $a in --write) apply=--apply ;; --stock) stock=--stock ;;
        *) echo "unknown option $a" >&2; exit 2 ;; esac; done
    exec ./e30ctl update e30 ${apply:+"$apply"} ${stock:+"$stock"}
fi

# On the camera: MODE IMG_MD5 IMG_SIZE STOCK_MD5 RECDATA_MD5 ENTER_MD5
export PATH=/bin:/sbin:/usr/bin:/usr/sbin
trap '' HUP
mode=$1; img_md5=$2; img_size=$3; stock_md5=$4; rec_md5=$5; enter_md5=$6
d=/media/mmcblk0p1/e30/flash
op=$7
case $op in ''|*[!0-9a-f]*) exit 2 ;; esac
[ "$(cat /tmp/e30-flash.lock/owner)" = "$op" ] || exit 1
log=$d/flash-$op.log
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
            /system/*|/run/e30-rec/*|/run/e30-events/*|/run/e30-rtsp/*|/run/e30-hk3/*) echo "${p#/proc/} $e" ;;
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
    case $e in /system/*|/run/e30-rec/*|/run/e30-events/*|/run/e30-rtsp/*|/run/e30-hk3/*) continue ;; esac   # stopped below; hk3tx keeps the app's code mapped
    grep -q ' /system/' $p/maps 2>/dev/null && others="$others ${p#/proc/}:$e"
done
[ -z "$others" ] || fail "processes outside /system map files from it:$others"
say "will stop: $(to_stop | sed 's|.*/||' | tr '\n' ' ')"
if [ -n "$bad" ]; then
    say "stopped before writing"
    if [ "$mode" = write ]; then rm /tmp/e30-flash.lock/owner && rmdir /tmp/e30-flash.lock; fi
    exit 1
fi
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
