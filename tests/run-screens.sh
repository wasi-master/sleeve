#!/bin/sh
# The tag editor, the equalizer, the text sizes and the Backup page, used through the real screens on songs
# made here. Needs ffmpeg, what build-host.sh needs, and one run of it first.
set -e
cd "$(dirname "$0")/.."
B=/opt/homebrew
T=$(mktemp -d)
trap 'rm -rf "$T"' EXIT
cc -O1 -g -std=gnu11 -w -fsanitize=address,undefined -DSLEEVE_HOST -D_GNU_SOURCE "-DMUSIC_DIR=\"$T/music\"" "-DDATA_DIR=\"$T/data\"" "-DSOCK_PATH=\"$T/sock\"" \
  -I$B/include/cairo -I$B/include/freetype2 -I$B/include/harfbuzz -Ibuild/inc -Ithird_party/cjson -Ithird_party/curl/include \
  -Ithird_party/faac/include -Ithird_party/opusfile/include -Ithird_party/opus/include -Ithird_party/ogg/include -I$B/include -Isrc \
  -o "$T/t" tests/test_screens.c src/util.c src/gfx.c src/tags.c src/library.c src/settings.c src/eq.c src/plays.c src/sound.c src/lookup.c \
  src/backup.c src/upload.c src/remote.c src/qr.c src/stream.c src/podcast.c src/radio.c src/scrobble.c src/phone.c src/host_stubs.c \
  src/art.c build/host/cJSON.o build/host/decode.o build/host/mp4dec.o build/host/libcodecs.a build/host/libfaam.a \
  build/host/libfaad3.a -L$B/lib -lcairo -lfreetype -lharfbuzz -lm -lpthread 2>&1 | grep -v "^ld: warning" || true
M="$T/music/Some Band/First Album"
mkdir -p "$M" "$T/music/Other"
n=0
for f in "01 Opening.mp3" "02 Middle.flac" "03 - A Guest - Ending.m4a" "04.opus"; do
  n=$((n + 1))
  ffmpeg -v error -f lavfi -i "sine=f=$((n * 200)):d=5" -metadata title="Track $n" -metadata artist="Wrong" -metadata album="Wronk" "$M/$f"
done
ffmpeg -v error -f lavfi -i "sine=f=900:d=5" -metadata title="Elsewhere" -metadata artist="Dexter" -metadata genre="Jazz" "$T/music/Other/x.mp3"
ffmpeg -v error -f lavfi -i "testsrc=s=300x300" -frames:v 1 "$M/art.jpg"
SLEEVE_FONTS="$PWD/assets/fonts" "$T/t"
