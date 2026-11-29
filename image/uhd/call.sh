#!/bin/sh
# call.sh DIR : install the stub and parameters made by call.py, wait for it to run once, remove the hook.
PATH=/system/bin:/bin:/sbin:/usr/bin:/usr/sbin
cd "$1" || exit 1
p=$(pidof baize_eufy) || exit 1
hex() { hexdump -v -e '1/1 "%02x"' "$1"; }
peek() { dd if=/proc/$p/mem bs=4 skip=$(($1/4)) count=$2 2>/dev/null | hexdump -v -e '1/1 "%02x"'; }
poke() { dd if=$2 of=/proc/$p/mem bs=4 seek=$(($1/4)) conv=notrunc 2>/dev/null; }
[ "$(peek 0x45f364 1)" = f86a260c ] || { echo "hook site not as expected: $(peek 0x45f364 1)"; exit 1; }
cave=$(peek 0xb72d80 24)
[ "$cave" = "$(hex stub.bin)" ] || [ -z "$(echo "$cave" | tr -d 0)" ] || { echo "cave in use"; exit 1; }
poke 0xb72d80 stub.bin
[ "$(peek 0xb72d80 24)" = "$(hex stub.bin)" ] || { echo "stub write failed"; exit 1; }
poke 0xb72e40 params.bin
poke 0xb72e04 zero.bin
poke 0x45f364 hook.bin
i=0
while [ $i -lt 40 ] && [ "$(peek 0xb72e04 1)" != 01000000 ]; do usleep 150000; i=$((i+1)); done
poke 0x45f364 unhook.bin
echo "ran=$(peek 0xb72e04 1) after $i polls; hook site restored to $(peek 0x45f364 1)"
