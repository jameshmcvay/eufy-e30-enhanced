#!/bin/sh
# mbedtls.sh mac|mips: libmbedtls.a with hksv3/hk3_mbedtls_config.h, for the Mac's tests or for hk3tx.
# Fetches mbedTLS 3.6.2 once into the build folder and checks its SHA-256. Prints the folder
# holding include/ and the library.
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
B=${E30_BUILD:-$HOME/.local/state/eufy-e30/build}
V=mbedtls-3.6.2
SUM=8b54fb9bcf4d5a7078028e0520acddefb7900b3e66fec7f7175bb5b7d85ccdca
Z=${ZIG:-$B/zig/zig-aarch64-macos-0.14.1/zig}
if [ ! -d "$B/$V" ]; then
    [ -f "$B/$V.tar.bz2" ] || curl -sSfL -o "$B/$V.tar.bz2" "https://github.com/Mbed-TLS/mbedtls/releases/download/$V/$V.tar.bz2"
    echo "$SUM  $B/$V.tar.bz2" | shasum -a 256 -c - >/dev/null
    tar -xjf "$B/$V.tar.bz2" -C "$B"
fi
case "$1" in
    mac) CC="cc"; AR="ar"; FLAGS="-O2" ;;
    mips) CC="$Z cc"; AR="$Z ar"; FLAGS="-target mipsel-linux.3.10-musleabi -mcpu=mips32r2 -msoft-float -Os -ffunction-sections -fdata-sections" ;;
    *) echo "usage: mbedtls.sh mac|mips" >&2; exit 2 ;;
esac
OUT="$B/$V-$1"
STAMP=$(cat "$HERE/hk3_mbedtls_config.h" "$0" | shasum | cut -c1-16)
if [ "$(cat "$OUT/stamp" 2>/dev/null)" != "$STAMP" ]; then
    rm -rf "$OUT"; mkdir -p "$OUT/obj"
    for f in "$B/$V"/library/*.c; do
        nice -n 19 $CC $FLAGS -I"$B/$V/include" -I"$HERE" -DMBEDTLS_CONFIG_FILE='"hk3_mbedtls_config.h"' \
            -c "$f" -o "$OUT/obj/$(basename "$f" .c).o" >&2
    done
    $AR rcs "$OUT/libmbedtls.a" "$OUT"/obj/*.o
    echo "$STAMP" > "$OUT/stamp"
fi
echo "$OUT"
