#!/bin/sh
# fdk.sh mac|mips: a static FDK-AAC 2.0.3, encoder and decoder. hk3tx decodes the camera app's
# AAC-ELD to make Opus of it for the hub route, and encodes the viewer's decoded microphone for the
# app's own decoder (Talk). The linker keeps only what a build uses. The source is checked
# against the SHA-256 below. Prints the folder holding the library.
set -e
B=${E30_BUILD:-$HOME/.local/state/eufy-e30/build}
V=fdk-aac-2.0.3
SUM=829b6b89eef382409cda6857fd82af84fabb63417b08ede9ea7a553f811cb79e    # the release archive on SourceForge
Z=${ZIG:-$B/zig/zig-aarch64-macos-0.14.1/zig}
if [ ! -d "$B/src/$V" ]; then
    mkdir -p "$B/src"
    [ -f "$B/src/$V.tar.gz" ] || curl -sSfL -o "$B/src/$V.tar.gz" "https://downloads.sourceforge.net/opencore-amr/$V.tar.gz"
    echo "$SUM  $B/src/$V.tar.gz" | shasum -a 256 -c - >/dev/null
    tar -xzf "$B/src/$V.tar.gz" -C "$B/src"
fi
ENC="libAACenc libSBRenc libSACenc libMpegTPEnc libFDK libSYS libPCMutils"
DEC="libAACdec libSBRdec libSACdec libMpegTPDec libDRCdec libArithCoding"
case "$1" in
    mac) CXX="c++"; AR="ar"; FLAGS="-O2"; LIBS="$ENC $DEC" ;;
    mips) CXX="$Z c++"; AR="$Z ar"; FLAGS="-target mipsel-linux.3.10-musleabi -mcpu=mips32r2 -msoft-float -Os -ffunction-sections -fdata-sections"; LIBS="$ENC $DEC" ;;
    *) echo "usage: fdk.sh mac|mips" >&2; exit 2 ;;
esac
OUT="$B/$V-$1"
STAMP=$(cat "$0" | shasum | cut -c1-16)
if [ "$(cat "$OUT/stamp" 2>/dev/null)" != "$STAMP" ]; then
    rm -rf "$OUT"; mkdir -p "$OUT/obj"
    S="$B/src/$V"
    INC=""
    for l in $ENC $DEC; do INC="$INC -I$S/$l/include"; done
    for l in $LIBS; do
        for f in "$S/$l"/src/*.cpp; do
            o="$OUT/obj/${l}_$(basename "$f" .cpp).o"
            nice -n 19 $CXX $FLAGS -w -std=c++11 -fno-exceptions -fno-rtti $INC -c "$f" -o "$o" >&2
        done
    done
    $AR rcs "$OUT/libfdk.a" "$OUT"/obj/*.o
    echo "$STAMP" > "$OUT/stamp"
fi
echo "$OUT"
