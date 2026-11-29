# Shared by load.sh and unload.sh. Addresses are for baize_eufy 1.2.2.2.
PATH=/system/bin:/bin:/sbin:/usr/bin:/usr/sbin
TABLE=0x9b21fc          # audio capture entry in the hardware function table
ORIG=fc016b00           # 0x006b01fc, HAL_IMP_AI_GetFrame, as bytes in memory
HOOK=0x45f364           # periodic log call the stub borrows
HOOK_ORIG=f86a260c
STUB=0xb72d80; FLAG=0xb72e20; PARAMS=0xb72e40; RESULT=0xb72e5c; TEXT=0xb72e60
RING_SLOT=0xb72f00      # the tap reads the mapped buffer's address from here
RING_FILE=${E30_RING_FILE:-/tmp/e30-pcm.ring}
RING_BYTES=318192       # 56048 header and index + 262144 data
# E30_PID and E30_MEM let tools/test_audiotap.py run these scripts against a memory image on the Mac.
p=${E30_PID:-$(pidof baize_eufy)} || { echo "baize_eufy is not running"; exit 1; }
MEM=${E30_MEM:-/proc/$p/mem}
hex() { hexdump -v -e '1/1 "%02x"' "$1"; }
peek() { dd if=$MEM bs=4 skip=$(($1/4)) count=$2 2>/dev/null | hexdump -v -e '1/1 "%02x"'; }
peekw() { dd if=$MEM bs=4 skip=$(($1/4)) count=1 2>/dev/null | hexdump -v -e '1/4 "%u"'; }
w32() { v=$(($1)); printf "\\$(printf %03o $((v & 255)))\\$(printf %03o $((v >> 8 & 255)))\\$(printf %03o $((v >> 16 & 255)))\\$(printf %03o $((v >> 24 & 255)))"; }
poke() { dd of=$MEM bs=4 seek=$(($1/4)) conv=notrunc 2>/dev/null; }      # data on stdin
zero() { case "$(peek $1 $2 | tr -d 0)" in "") return 0 ;; *) return 1 ;; esac; }
