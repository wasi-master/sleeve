#!/bin/sh
# Builds and runs the player's tests on this computer. Needs only a C compiler.
#   tests/run.sh [part of a test's name]
set -e
cd "$(dirname "$0")/.."
T=$(mktemp -d)
trap 'rm -rf "$T"' EXIT
F="-O1 -g -std=gnu11 -w -DSLEEVE_HOST -D_GNU_SOURCE -DDATA_DIR=\"$T/data\" -DMUSIC_DIR=\"$T/music\""
C="src/util.c src/settings.c src/eq.c src/plays.c src/sound.c"
cc $F -Ithird_party/cjson -Ithird_party/curl/include -o "$T/test_keep" tests/test_keep.c $C src/lookup.c src/remote.c src/stream.c \
  third_party/cjson/cJSON.c -lm -lpthread
cc $F -o "$T/test_queue" tests/test_queue.c $C src/dsp.c src/stretch.c -lm -lpthread
cc $F -Ithird_party/cjson -Ithird_party/curl/include -o "$T/test_saves" tests/test_saves.c src/radio.c src/scrobble.c src/remote.c src/stream.c \
  src/util.c src/settings.c src/eq.c third_party/cjson/cJSON.c -lm -lpthread
cc $F -o "$T/test_eq" tests/test_eq.c $C src/dsp.c -lm -lpthread
cc $F -fsanitize=address,undefined -o "$T/test_backup" tests/test_backup.c src/util.c src/settings.c src/eq.c -lm -lpthread
if command -v node >/dev/null; then   # a page whose script doesn't parse does nothing at all
  sed -n '/<script>/,/<\/script>/p' package/upload.html | sed '1d;$d' > "$T/upload.js" && node --check "$T/upload.js" && echo "ok    upload page"
fi
"$T/test_eq"
"$T/test_backup"
"$T/test_saves"
"$T/test_keep" $SLEEVE_TEST_NET   # SLEEVE_TEST_NET=net also asks Apple and LRCLIB
"$T/test_queue" "$@"
