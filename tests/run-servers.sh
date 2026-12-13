#!/bin/sh
# Changes media servers through the real screens, against small stand-ins.
# Needs what build-host.sh needs, and one run of it first. With the helper set
# up in server/.venv, it is tested too.
set -e
cd "$(dirname "$0")/.."
B=/opt/homebrew
T=$(mktemp -d)
P=${PORT:-47310}
PIDS=
trap '{ kill $PIDS; wait $PIDS; } 2>/dev/null || true; rm -rf "$T"' EXIT
python3 tests/fake_servers.py $P & PIDS="$!"
cc -O1 -g -std=gnu11 -w -fsanitize=address,undefined -DSLEEVE_HOST -D_GNU_SOURCE "-DMUSIC_DIR=\"$T/music\"" "-DDATA_DIR=\"$T/data\"" \
  -I$B/include/cairo -I$B/include/freetype2 -I$B/include/harfbuzz -Ibuild/inc -Ithird_party/cjson -Ithird_party/curl/include \
  -Ithird_party/faac/include -Ithird_party/opusfile/include -Ithird_party/opus/include -Ithird_party/ogg/include -I$B/include -Isrc \
  -o "$T/t" tests/test_servers.c src/util.c src/gfx.c src/tags.c src/library.c src/settings.c src/eq.c src/plays.c src/sound.c src/lookup.c \
  src/backup.c src/upload.c src/remote.c src/qr.c src/stream.c src/podcast.c src/radio.c src/scrobble.c src/phone.c src/host_stubs.c \
  src/art.c build/host/cJSON.o build/host/decode.o build/host/mp4dec.o build/host/libcodecs.a build/host/libfaam.a \
  build/host/libfaad3.a -L$B/lib -lcairo -lfreetype -lharfbuzz -lm -lpthread 2>&1 | grep -v "^ld: warning" || true
HELPER=
if [ -x server/.venv/bin/python ]; then
  (cd server && SLEEVE_HELPER_HOME="$T/helper" exec .venv/bin/python -m sleeve_helper run --host 127.0.0.1 --port $((P + 5)) \
    --no-discovery --music-dir "$T/hm" >"$T/helper.log" 2>&1) & PIDS="$PIDS $!"
  for i in 1 2 3 4 5 6 7 8 9 10; do curl -s "http://127.0.0.1:$((P + 5))/sleeve/info" >/dev/null && break; sleep 1; done
  HELPER="http://127.0.0.1:$((P + 5)) $(cd server && SLEEVE_HELPER_HOME="$T/helper" .venv/bin/python -m sleeve_helper code)"
fi
SLEEVE_FONTS="$PWD/assets/fonts" "$T/t" $P $HELPER
