#!/bin/sh
# Apply guarded RAM patches to a running process. Nothing on flash changes.
#   patch.sh DIR [PROCESS]             DIR holds patches.txt (name addr expect-hex) and NAME.bin
#   patch.sh --verify DIR [PROCESS]    read-only: succeeds when every site holds its patch
# PROCESS defaults to baize_eufy. Every site is checked first, so a set is
# applied whole or not at all. Addresses are word-aligned and written a word at a time.
PATH=/system/bin:/bin:/sbin:/usr/bin:/usr/sbin
verify=; [ "$1" = --verify ] && { verify=1; shift; }
d=$1; name=${2:-baize_eufy}
# E30_PID and E30_MEM let tools/test_patches.py run this against a memory image on the Mac.
pid=${E30_PID:-$(pidof "$name")} || exit 1
mem=${E30_MEM:-/proc/$pid/mem}
peek() { dd if=$mem bs=4 skip=$(($1/4)) count=$(($2/4)) 2>/dev/null | hexdump -v -e '1/1 "%02x"'; }
if [ -n "$verify" ]; then
    while read patch addr expect; do
        [ "$(peek $addr $((${#expect} / 2)))" = "$(hexdump -v -e '1/1 "%02x"' "$d/$patch.bin")" ] || { echo "$patch: not in place at $addr"; exit 1; }
    done < "$d/patches.txt"
    echo "in place on $name pid $pid"; exit 0
fi
while read patch addr expect; do
    [ "$(peek $addr $((${#expect} / 2)))" = "$expect" ] || { echo "$patch: unexpected bytes at $addr, nothing applied"; exit 1; }
done < "$d/patches.txt"
while read patch addr expect; do
    dd if="$d/$patch.bin" of=$mem bs=4 seek=$(($addr/4)) conv=notrunc 2>/dev/null
    echo "$patch $addr -> $(peek $addr $((${#expect} / 2)))"
done < "$d/patches.txt"
echo "applied to $name pid $pid at $(cat /proc/uptime 2>/dev/null)"
