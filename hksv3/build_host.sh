#!/bin/sh
# build_host.sh OUT: hk3tx for the Mac, for the tests, with the camera's mbedTLS config.
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
L=$("$HERE/mbedtls.sh" mac)
O=$("$HERE/opus.sh" mac)
F=$("$HERE/fdk.sh" mac)
FS="$F/../src/fdk-aac-2.0.3"
OUT=${1:?usage: build_host.sh OUT}
W=$(dirname "$OUT")/host-obj; mkdir -p "$W"
# HK3_AAC=helper: the AAC work goes to hk3fdk, built beside OUT, as in the camera's lean build
HELPER=; NOSPEECH=; [ "${HK3_AAC:-linked}" = helper ] && { HELPER=-DHK3_FDK_HELPER; NOSPEECH=-DSOUND_NO_SPEECH; }
CF="-O2 -Wall -Wextra -Werror -D_GNU_SOURCE -I$HERE"
for f in hk3tx fmp4 webrtc stun dtls sframe; do
    cc $CF -I"$L/../mbedtls-3.6.2/include" -DMBEDTLS_CONFIG_FILE='"hk3_mbedtls_config.h"' -c "$HERE/$f.c" -o "$W/$f.o"
done
cc $CF $NOSPEECH -I"$O/../opus-1.5.2/include" -c "$HERE/sound.c" -o "$W/sound.o"
cc $CF $HELPER -c "$HERE/aac.c" -o "$W/aac.o"
cc $CF -c "$HERE/fdkcore.c" -o "$W/fdkcore.o"
# talk.c with the playback path; and once without, as the camera's default build has it
cc $CF -DHK3_TALK_PLAY -I"$O/../opus-1.5.2/include" -c "$HERE/talk.c" -o "$W/talk.o"
cc $CF -I"$O/../opus-1.5.2/include" -fsyntax-only "$HERE/talk.c"
if [ -n "$HELPER" ]; then
    cc $CF -c "$HERE/opus_nosilk.c" -o "$W/opus_nosilk.o"       # and without Opus's speech encoder, as hk3tx-lean
    cc -o "$OUT" "$W"/hk3tx.o "$W"/fmp4.o "$W"/webrtc.o "$W"/stun.o "$W"/dtls.o "$W"/sframe.o "$W"/talk.o "$W"/sound.o "$W"/aac.o "$W"/opus_nosilk.o "$L/libmbedtls.a" "$O/libopus.a" -lm
    cc $CF -Wno-incompatible-library-redeclaration -c "$HERE/hk3fdk.c" -o "$W/hk3fdk.o"
    c++ -o "$(dirname "$OUT")/hk3fdk" "$W"/hk3fdk.o "$W"/fdkcore.o "$F/libfdk.a"
else
    rm -f "$(dirname "$OUT")/hk3fdk"
    c++ -o "$OUT" "$W"/hk3tx.o "$W"/fmp4.o "$W"/webrtc.o "$W"/stun.o "$W"/dtls.o "$W"/sframe.o "$W"/talk.o "$W"/sound.o "$W"/aac.o "$W"/fdkcore.o "$L/libmbedtls.a" "$O/libopus.a" "$F/libfdk.a"
fi
