#!/bin/sh
# test_webrtc.sh WORK_DIR: the WebRTC pieces' tests on the Mac, with the camera's mbedTLS config.
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
W=${1:?usage: test_webrtc.sh WORK_DIR}
mkdir -p "$W"
L=$("$HERE/mbedtls.sh" mac)
cc -O2 -Wall -Wextra -Werror -I"$L/../mbedtls-3.6.2/include" -I"$HERE" -DMBEDTLS_CONFIG_FILE='"hk3_mbedtls_config.h"' \
    -o "$W/test_stun" "$HERE/test_stun.c" "$HERE/stun.c" "$L/libmbedtls.a"
"$W/test_stun"
cc -O2 -o "$W/test_srtp" "$HERE/test_srtp.c" && "$W/test_srtp"
python3 -I "$HERE/test_sframe.py" "$W"
python3 -I "$HERE/test_dtls.py" "$W"
"$HERE/test_talk.sh" "$W/talk" | grep -v "^     |"
