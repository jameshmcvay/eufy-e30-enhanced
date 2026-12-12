#!/bin/sh
# test_talk.sh WORK_DIR: builds and runs test_talk.c (Talk's playback path, both of the app's decoders).
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
W=${1:?usage: test_talk.sh WORK_DIR}; mkdir -p "$W"
O=$("$HERE/opus.sh" mac); F=$("$HERE/fdk.sh" mac); FS="$F/../src/fdk-aac-2.0.3"
cc -O2 -Wall -Wextra -Werror -D_GNU_SOURCE -DHK3_TALK_PLAY -I"$O/../opus-1.5.2/include" -I"$HERE" -c "$HERE/talk.c" -o "$W/talk.o"
cc -O2 -Wall -Wextra -Werror -I"$HERE" -c "$HERE/aac.c" -o "$W/aac.o"
cc -O2 -Wall -Wextra -Werror -I"$HERE" -c "$HERE/fdkcore.c" -o "$W/fdkcore.o"
cc -O2 -Wall -Wextra -Werror -I"$O/../opus-1.5.2/include" -isystem "$FS/libAACdec/include" -isystem "$FS/libSYS/include" -I"$HERE" -c "$HERE/test_talk.c" -o "$W/test_talk.o"
c++ -o "$W/test_talk" "$W/test_talk.o" "$W/talk.o" "$W/aac.o" "$W/fdkcore.o" "$O/libopus.a" "$F/libfdk.a"
"$W/test_talk" "$W"
