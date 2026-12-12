#!/bin/sh
# opus.sh mac|mips: a fixed-point libopus.a for hk3tx (it decodes the viewer's microphone), for the
# Mac's tests or for the camera. Fetches Opus 1.5.2 once into the build folder and checks it against
# the SHA-256 Xiph publishes. Prints the folder holding include/ and the library.
set -e
B=${E30_BUILD:-$HOME/.local/state/eufy-e30/build}
V=opus-1.5.2
SUM=65c1d2f78b9f2fb20082c38cbe47c951ad5839345876e46941612ee87f9a7ce1
Z=${ZIG:-$B/zig/zig-aarch64-macos-0.14.1/zig}
if [ ! -d "$B/$V" ]; then
    [ -f "$B/$V.tar.gz" ] || curl -sSfL -o "$B/$V.tar.gz" "https://downloads.xiph.org/releases/opus/$V.tar.gz"
    echo "$SUM  $B/$V.tar.gz" | shasum -a 256 -c - >/dev/null
    tar -xzf "$B/$V.tar.gz" -C "$B"
fi
case "$1" in
    mac) CC="cc"; AR="ar"; FLAGS="-O2" ;;
    mips) CC="$Z cc"; AR="$Z ar"; FLAGS="-target mipsel-linux.3.10-musleabi -mcpu=mips32r2 -msoft-float -Os -ffunction-sections -fdata-sections" ;;
    *) echo "usage: opus.sh mac|mips" >&2; exit 2 ;;
esac
OUT="$B/$V-$1"
STAMP=$(cat "$0" | shasum | cut -c1-16)
if [ "$(cat "$OUT/stamp" 2>/dev/null)" != "$STAMP" ]; then
    rm -rf "$OUT"; mkdir -p "$OUT/obj"
    S="$B/$V"
    for f in "$S"/celt/*.c "$S"/silk/*.c "$S"/silk/fixed/*.c "$S"/src/*.c; do
        case "$f" in *demo*|*compare*|*/src/mlp_train*) continue ;; esac
        o="$OUT/obj/$(echo "${f#$S/}" | tr / _ | sed 's/\.c$/.o/')"
        nice -n 19 $CC $FLAGS -DOPUS_BUILD -DFIXED_POINT -DUSE_ALLOCA -DHAVE_LRINTF -DHAVE_LRINT \
            -I"$S/include" -I"$S/celt" -I"$S/silk" -I"$S/silk/fixed" -I"$S" -c "$f" -o "$o" >&2
    done
    $AR rcs "$OUT/libopus.a" "$OUT"/obj/*.o
    echo "$STAMP" > "$OUT/stamp"
fi
echo "$OUT"
