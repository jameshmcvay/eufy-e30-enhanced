# Shared by the audio pipeline's load.sh and unload.sh. Addresses are for baize_eufy 1.2.2.2.
PATH=/system/bin:/bin:/sbin:/usr/bin:/usr/sbin
TABLE=0x9b21fc          # audio capture entry in the hardware function table
ORIG=fc016b00           # 0x006b01fc, HAL_IMP_AI_GetFrame, as bytes in memory
HOOK=0x45f364           # periodic log call the stub borrows
HOOK_ORIG=f86a260c
STUB=0xb72d80; FLAG=0xb72e20; PARAMS=0xb72e40; RESULT=0xb72e5c; TEXT=0xb72e60
TABLE_RAW=0x9b2200      # the next entry: HAL_IMP_AI_GetFrameAndRaw, the one the app was seen to use
ORIG_RAW=24076b00       # 0x006b0724
MASKCALL=0x46e2fc       # "jal Baize_StrategyCommonGetDmcStreamModule" before the sub-stream audio push
MASKCALL_ORIG=b3da110c  # jal 0x476acc
SWITCH_CODEC=0x454cb0   # dev_mic_switch_codec(mode): 1 AAC-LC, 2 AAC-ELD
APP_MMAP=0x99a900
# E30_PID, E30_MEM and E30_MAPS let tools/test_audiopipe.py run these scripts against a memory image on the Mac.
p=${E30_PID:-$(pidof baize_eufy)} || { echo "baize_eufy is not running"; exit 1; }
MEM=${E30_MEM:-/proc/$p/mem}
MAPS=${E30_MAPS:-/proc/$p/maps}
hex() { hexdump -v -e '1/1 "%02x"' "$1"; }
peek() { dd if=$MEM bs=4 skip=$(($1/4)) count=$2 2>/dev/null | hexdump -v -e '1/1 "%02x"'; }
peekw() { dd if=$MEM bs=4 skip=$(($1/4)) count=1 2>/dev/null | hexdump -v -e '1/4 "%u"'; }
w32() { v=$(($1)); printf "\\$(printf %03o $((v & 255)))\\$(printf %03o $((v >> 8 & 255)))\\$(printf %03o $((v >> 16 & 255)))\\$(printf %03o $((v >> 24 & 255)))"; }
poke() { dd of=$MEM bs=4 seek=$(($1/4)) conv=notrunc 2>/dev/null; }      # data on stdin
zero() { case "$(peek $1 $2 | tr -d 0)" in "") return 0 ;; *) return 1 ;; esac; }
# The codec switch restarts the audio SDK, and the app crashes if a HomeKit live view is running then.
# homekit holds UDP sockets only while one is. E30_LIVE names a file that stands in for a live view in the tests.
live_view() { if [ -n "$E30_LIVE" ]; then [ -f "$E30_LIVE" ]; else [ "$(netstat -unp 2>/dev/null | grep -c homekit)" != 0 ]; fi; }
hold() { if live_view; then echo "waiting for the HomeKit live view to close"; while live_view; do sleep "${E30_LIVE_POLL:-2}"; done; echo "the live view closed"; fi; }
# One call inside the app through the stub: call FN A0..A5, result in $r. Exits on any failure.
call() {
    { for v in "$@" 0 0 0 0 0 0 0; do w32 $v; done; } | dd bs=4 count=8 2>/dev/null | poke $PARAMS
    w32 0 | poke $FLAG
    w32 0x0c2dcb60 | poke $HOOK                  # jal 0xb72d80
    i=0; while [ $i -lt 40 ] && [ "$(peekw $FLAG)" != 2 ]; do usleep 150000; i=$((i + 1)); done
    w32 0x0c266af8 | poke $HOOK                  # jal 0x99abe0, the original
    [ "$(peek $HOOK 1)" = $HOOK_ORIG ] || { echo "could not restore the log call site"; exit 1; }
    [ "$(peekw $FLAG)" = 2 ] || { echo "call to $1 did not finish (flag $(peekw $FLAG))"; exit 1; }
    r=$(peekw $RESULT)
}
stub_ready() {
    cave=$(peek $STUB 35)
    case "$cave" in
        "$(hex "$d/call6.bin")") return 0 ;;
        "$(hex "$d/stub3.bin")"*) ;;             # the three-argument stub the 4K step leaves behind
        *) zero $STUB 35 || { echo "stub area holds unknown code"; return 1; } ;;
    esac
    [ "$1" = install ] || return 0
    poke $STUB < "$d/call6.bin"
    [ "$(peek $STUB 35)" = "$(hex "$d/call6.bin")" ] || { echo "stub write failed"; return 1; }
}
