#!/bin/sh
# What tools/test_start.py checks on the Mac, run by the camera's busybox, plus the built
# image's own files: every script parses, the manifest verifies with the camera's md5sum,
# and the lean kernel fix and stand-in run. Run it on the Mac: it copies the image's e30/
# folder, its app_init.sh, sdcard/tcpdump and itself to /tmp/e30-st, runs there, and
# removes the folder again. Touches nothing outside it.
if [ "$(uname -s)" = Darwin ] && [ -z "$E30_ST" ]; then      # E30_ST: run the camera half here, on an unpacked copy
    cd "$(dirname "$0")/.." || exit 1
    x=$(mktemp -d)
    unsquashfs -q -d "$x/u" "$HOME/.local/state/eufy-e30/build/appfs-e30.img" init/app_init.sh e30 > /dev/null || exit 1
    cp sdcard/tcpdump tools/test_start_camera.sh "$x/u/"
    tools/ssh.sh 'rm -rf /tmp/e30-st; mkdir /tmp/e30-st' || exit 1
    tar cf - -C "$x/u" . | tools/ssh.sh 'tar xf - -C /tmp/e30-st' || exit 1
    rm -rf "$x"
    exec tools/ssh.sh 'sh /tmp/e30-st/test_start_camera.sh; r=$?; rm -rf /tmp/e30-st; exit $r'
fi

B=${E30_ST:-/tmp/e30-st}; real=$B/e30
fail=0
ok() { echo "PASS $1"; }
no() { echo "FAIL $1"; fail=1; }

bad=; for f in $B/init/app_init.sh $B/tcpdump $(find $real -name '*.sh'); do sh -n "$f" || bad="$bad ${f#$B/}"; done
[ -z "$bad" ] && ok "every script in the image parses ($(find $real -name '*.sh' | wc -l) of ours, app_init.sh, the card hook)" || no "do not parse:$bad"
if ( cd $real && while read sum name; do [ "$(md5sum "$name" | sed 's/ .*//')" = "$sum" ] || exit 1; done < manifest.md5 ); then
    ok "the image's manifest verifies with the camera's md5sum ($(wc -l < $real/manifest.md5) files)"; else no "manifest"; fi
[ "$($real/kpatch/e30_kpatch check 2>&1)" = patched ] && ok "the lean kernel fix runs and reads the kernel as patched" || no "lean kpatch: $($real/kpatch/e30_kpatch check 2>&1)"
$real/stub/ai_eufy & stub=$!; sleep 1
if grep -q '^Name:.ai_eufy' /proc/$stub/status 2>/dev/null; then ok "the lean stand-in runs under the name ai_eufy"; else no "lean stub"; fi
kill $stub 2>/dev/null

# The boot scripts against made-up programs. setup DIR UPTIME STATE(data|card|none)
setup() {
    t=$1; rm -rf $t; s=$t/sys
    mkdir -p $s/hk3 $s/bin $s/patch $s/uhd $s/audiopipe $s/recstop $s/updater $t/ram $t/bin $t/card
    cp "$real/hk3/prepare.sh" "$s/hk3/" || exit 1
    cp $real/start.sh $real/sequence.sh $real/health.sh $s/
    for p in bin/e30_flight:flight bin/e30_jflush:jflush start-rtsp.sh:rtsp start-events.sh:events audiopipe/load.sh:audio; do
        printf '#!/bin/sh\necho "%s $*" >> %s/calls\n' ${p##*:} $t > $s/${p%%:*}; chmod 755 $s/${p%%:*}
    done
    printf '#!/bin/sh\necho "patch $*" >> %s/calls\ncase "$*" in *--verify*) [ ! -f %s/verify-fail ] ;; *recstop*) true ;; *) [ ! -f %s/patch-fail ] ;; esac\n' $t $t $t > $s/patch/patch.sh
    printf '#!/bin/sh\necho "uhd $*" >> %s/calls\n' $t > $s/uhd/uhd.sh
    printf '#!/bin/sh\necho "rec $*" >> %s/calls\necho "e30_rec: %s/clip.mp4  H.265 3840x2160 + AAC-LC"\n(i=0; while [ $i -lt 40 ]; do echo data >> %s/clip.mp4; sleep 0.1; i=$((i + 1)); done) &\n' $t $t $t > $s/start-rec.sh
    chmod 755 $s/patch/patch.sh $s/uhd/uhd.sh $s/start-rec.sh
    ( cd $s && for f in $(find . -type f | sed 's|^\./||' | sort); do echo "$(md5sum $f | sed 's/ .*//')  $f"; done > $t/manifest.md5 && mv $t/manifest.md5 manifest.md5 )
    case $3 in data) mkdir $t/data; state=$t/data ;; card) mkdir $t/card/e30; state=$t/card/e30 ;; none) state= ;; esac
    [ -n "$state" ] && echo 'e30:password' > $state/rtsp-credentials
    [ "$3" = none ] && echo 'rootfs / rootfs rw 0 0' > $t/mounts || echo '/dev/mmcblk0p1 /media/mmcblk0p1 ext4 rw 0 0' > $t/mounts
    echo "$2 3.00" > $t/uptime; echo 11111111-2222 > $t/boot_id; echo 554 > $t/pid
    printf '\tCHANNEL 0    3840x 2160     START H265 tf:9 df:3 encdur:6,Fps:20.00,Bitrate:509.87\n' > $t/enc
    printf '#!/bin/sh\ncase $1 in baize_eufy) cat %s/pid ;; e30_rtspd) echo 900 ;; e30_motion) echo 901 ;; *) exit 1 ;; esac\n' $t > $t/bin/pidof
    printf '#!/bin/sh\ncat %s/enc\n' $t > $t/bin/impdbg
    printf '#!/bin/sh\necho "tcp 0 0 192.0.2.7:8554 0.0.0.0:* LISTEN"\n' > $t/bin/netstat
    printf '#!/bin/sh\necho "    inet 192.0.2.7/24 scope global wlan0"\n' > $t/bin/ip
    chmod 755 $t/bin/*
}
run() {     # run DIR: start.sh in the foreground with every wait shortened; output in DIR/out
    t=$1
    E30_PATH=$t/bin:/bin:/sbin:/usr/bin:/usr/sbin E30_SYS=$t/sys E30_DATA=$t/data E30_CARDROOT=$t/card E30_MOUNTS=$t/mounts \
    E30_UPTIME=$t/uptime E30_RAM=$t/ram E30_BOOT_ID=$t/boot_id E30_SEQUENCE_AT=0 E30_STEP_GAP=0 E30_SETTLE_S=0 E30_CONFIRM_AT=0 E30_GROW_S=1 \
        sh $t/sys/start.sh > $t/out 2>&1
}
st() { cat $1/ram/e30/status 2>/dev/null; }
has() { grep -qx "$2" $1/calls 2>/dev/null; }

t=$B/a; setup $t 8.25 data; run $t
if [ "$(sed -n '1,2p' $t/calls | tr '\n' '|')" = "patch $t/sys/patch|rtsp $t/sys/bin $t/data/rtsp-credentials|" ] && has $t "uhd $t/ram/e30-seq/uhd 20" \
   && has $t "audio $t/ram/e30-seq/audiopipe" && has $t "patch $t/sys/recstop record_eufy" && has $t "rec $t/sys/bin $t/data/settings" \
   && has $t "events $t/sys/bin $t/data/settings"; then ok "defaults: patches, RTSP, then uhd, audio, recstop and both recorders"; else no "defaults: $(tr '\n' '|' < $t/calls)"; fi
[ "$(st $t)" = confirmed ] && [ ! -f $t/data/boot-pending ] && ok "both health checks pass: confirmed, pending marker gone" || no "health: $(st $t)"

t=$B/b; setup $t 8.25 data; echo '#!/bin/sh' > $t/sys/patch/patch.sh; run $t
[ ! -f $t/calls ] && [ "$(st $t)" = "refused: /system/e30 does not match its manifest" ] && ok "a file changed after the manifest was made: refused" || no "manifest refusal: $(st $t)"

t=$B/c; setup $t 6.50 data
(E30_PATH=$t/bin:/bin:/sbin:/usr/bin:/usr/sbin E30_SYS=$t/sys E30_DATA=$t/data E30_CARDROOT=$t/card E30_MOUNTS=$t/mounts E30_UPTIME=$t/uptime E30_RAM=$t/ram \
 E30_BOOT_ID=$t/boot_id E30_SEQUENCE_AT=0 E30_STEP_GAP=0 E30_SETTLE_S=0 E30_CONFIRM_AT=0 E30_GROW_S=1 sh $t/sys/start.sh > $t/out 2>&1 &)
sleep 2; early=; [ ! -f $t/calls ] && [ ! -f $t/data/boot-pending ] && early=1
echo '8.10 3.00' > $t/uptime; sleep 6
[ -n "$early" ] && [ "$(st $t)" = confirmed ] && ok "waits until 8 s after power-on, touching nothing, then starts" || no "8 s wait (early=$early, $(st $t))"

t=$B/d; setup $t 31.00 data; run $t
! grep -q "^patch $t/sys/patch$" $t/calls && ! grep -q '^uhd' $t/calls && grep -q '^rec ' $t/calls && [ "$(st $t)" = "confirmed; no RAM patches or 4K this boot" ] \
    && ok "started late: no patch, no 4K, the rest runs" || no "late: $(st $t)"

t=$B/e; setup $t 8.25 data; echo old > $t/data/boot-pending
echo 1 > $t/data/boot-retries
sh "$t/sys/hk3/prepare.sh" --may-start "$t/data" && ok "one retry still permits startup" || no "one retry refused"
echo 2 > $t/data/boot-retries; echo 'channel 0 runs at 9 fps, not 20' > $t/data/last-verdict; run $t
[ ! -f $t/calls ] && grep -q 'channel 0 runs at 9 fps' $t/data/boot-failed 2>/dev/null && [ ! -f $t/data/boot-pending ] && ok "after two retries nothing starts and the refusal names the last verdict" || no "latch: $(st $t)"
rm -f $t/out; run $t
[ ! -f $t/calls ] && [ -f $t/data/boot-failed ] && ok "the refusal holds on the next boot" || no "latched refusal"

t=$B/f; setup $t 8.25 data; printf '\tCHANNEL 0    1920x 1080     START H264 tf:9,Fps:24.00,Bitrate:1.0\n' > $t/enc; run $t
[ "$(st $t)" = "unhealthy: channel 0 is 1920x1080 H264 24, not 3840x2160 H265" ] && grep -q 'channel 0 is 1920x1080' $t/data/last-verdict && [ -f $t/data/boot-pending ] \
    && ok "encoder not at 4K HEVC: unhealthy, verdict saved, marker kept" || no "unhealthy: $(st $t)"

t=$B/g; setup $t 8.25 card; echo 'rtsp=off' > $t/card/e30/settings; run $t
grep -q "saved state: $t/card/e30" $t/out && ! grep -q '^rtsp' $t/calls && [ "$(st $t)" = confirmed ] && ok "no /data/e30: state comes from e30/ on the card" || no "card state: $(st $t)"

t=$B/h; setup $t 8.25 none; run $t
grep -q 'saved state: none' $t/out && grep -q 'no RTSP credentials' $t/out && [ "$(st $t)" = "confirmed; card not mounted, recorder not checked" ] \
    && ok "no saved state: defaults without markers, no RTSP, recorder not judged" || no "no state: $(st $t)"

[ $fail = 0 ] && echo "ALL PASS" || echo "SOME FAILED"
exit $fail
