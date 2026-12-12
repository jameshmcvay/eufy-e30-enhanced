#!/bin/sh
# build.sh [OUT]: hk3.so for the E30 (MIPS32r2 little-endian, soft float), freestanding, plus
# hk3tx (static, musl, with mbedTLS for WebRTC) next to it. The library must export nothing:
# check_so.py refuses it otherwise. HK3_LEAN=only builds just what the image carries (hk3.so,
# hk3tx-lean and hk3fdk) and needs no FDK-AAC: tools/build_hk3.py runs it that way.
set -e
cd "$(dirname "$0")"
Z=${ZIG:-$HOME/.local/state/eufy-e30/build/zig/zig-aarch64-macos-0.14.1/zig}
OUT=${1:-hk3.so}
T="-target mipsel-linux.3.10-musleabi -mcpu=mips32r2 -msoft-float"
printf '{ local: *; };\n' > "$OUT.map"
nice -n 19 "$Z" cc $T -Os -fPIC -shared -nostdlib -ffreestanding -fno-builtin -fno-stack-protector \
    -ffunction-sections -fdata-sections -Wall -Wextra -Werror \
    -Wl,--build-id=none -Wl,-z,defs -Wl,--gc-sections -Wl,--version-script,"$OUT.map" -o "$OUT" hk3.c
rm -f "$OUT.map"
python3 -I check_so.py "$OUT"
LEAN=${HK3_LEAN:-0}
L=$(./mbedtls.sh mips)
O=$(./opus.sh mips)
[ "$LEAN" = only ] || F=$(./fdk.sh mips)
D=$(dirname "$OUT")
# hk3tx, and with HK3_TALK_PLAY=1 also hk3tx-play, which can send Talk to the speaker (talk.c). Both
# carry FDK-AAC for the AAC work (aac.c, fdkcore.c). link NAME DEFINES FDK?
link() {
    W="$D/obj-$1"; mkdir -p "$W"
    for f in hk3tx fmp4 webrtc stun dtls sframe talk sound aac fdkcore; do
        nice -n 19 "$Z" cc $T -D_GNU_SOURCE $2 -Os -ffunction-sections -fdata-sections -Wall -Wextra -Werror \
            -I"$L/../mbedtls-3.6.2/include" -I"$O/../opus-1.5.2/include" -I. -DMBEDTLS_CONFIG_FILE='"hk3_mbedtls_config.h"' -c $f.c -o "$W/$f.o"
    done
    [ -n "$3" ] || rm -f "$W/fdkcore.o"
    nice -n 19 "$Z" c++ $T -static -s -Wl,--gc-sections -o "$D/$1" "$W"/*.o "$L/libmbedtls.a" "$O/libopus.a" $3
}
if [ "$LEAN" != only ]; then
    link hk3tx -DFDK_NO_ENCODER "$F/libfdk.a"
    if [ "${HK3_TALK_PLAY:-0}" = 1 ]; then link hk3tx-play -DHK3_TALK_PLAY "$F/libfdk.a"; fi
fi
# HK3_LEAN=1: hk3tx-lean, which plays Talk too and carries no FDK-AAC nor Opus's speech encoder, and hk3fdk, which does its
# AAC work with the library the camera has. hk3fdk is linked against the camera's own uClibc and
# libfdk-aac.so, which must be in the build folder's camera-lib (copied from the camera's /lib and
# from the appfs's lib), with the camera's floating point (FP64, NaN 2008) and a start of its own.
if [ "$LEAN" = 1 ] || [ "$LEAN" = only ]; then
    C=${E30_CAMERA_LIB:-$HOME/.local/state/eufy-e30/build/camera-lib}
    for f in libfdk-aac.so libuClibc-0.9.33.2.so; do [ -f "$C/$f" ] || { echo "build.sh: $C/$f is missing" >&2; exit 1; }; done
    W="$D/obj-hk3tx-lean"; mkdir -p "$W"                      # Opus's speech encoder is left out: stand-ins ahead of libopus
    nice -n 19 "$Z" cc $T -Os -Wall -Wextra -Werror -c opus_nosilk.c -o "$W/opus_nosilk.o"
    link hk3tx-lean "-DHK3_TALK_PLAY -DHK3_FDK_HELPER -DSOUND_NO_SPEECH" ""
    W="$D/obj-hk3fdk"; mkdir -p "$W"
    for f in hk3fdk_start.S hk3fdk.c fdkcore.c; do
        nice -n 19 "$Z" cc -target mipsel-linux-gnueabihf -mcpu=mips32r2+nan2008+fp64 -Os -fPIC -ffreestanding -fno-stack-protector -Wall -Wextra -Werror \
            -Wno-incompatible-library-redeclaration -I. -c $f -o "$W/${f%.*}.o"
    done
    nice -n 19 "$Z" ld.lld -m elf32ltsmip -s --dynamic-linker /lib/ld-uClibc-mipsn8.so.0 -e __start --hash-style=sysv -o "$D/hk3fdk" \
        "$W"/hk3fdk_start.o "$W"/hk3fdk.o "$W"/fdkcore.o "$C/libfdk-aac.so" "$C/libuClibc-0.9.33.2.so"
fi
