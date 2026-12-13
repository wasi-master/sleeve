#!/bin/sh
# Desktop build for reviewing screens (needs SLEEVE_TEST_DIR, a folder with
# music/ and data/ inside; fonts default to <snapshot-dir>/../assets/fonts,
# override with SLEEVE_FONTS):
#   SLEEVE_TEST_DIR=/path/to/test ./build-host.sh && build/host/sleeve snapshot <dir>
set -e
cd "$(dirname "$0")"
B=/opt/homebrew
mkdir -p build/host build/inc
(cd package && xxd -i upload.html) > build/inc/upload_page.h
T=${SLEEVE_TEST_DIR:?set SLEEVE_TEST_DIR to a folder with music/ and data/}
./build-codecs.sh build/host/libcodecs.a cc -O1
CX="-Ithird_party/cjson -Ithird_party/curl/include -Ithird_party/faac/include -Ithird_party/opusfile/include -Ithird_party/opus/include -Ithird_party/ogg/include"
FL="-O1 -g -std=gnu11 -DSLEEVE_HOST -D_GNU_SOURCE -DMUSIC_DIR=\"$T/music\" -DDATA_DIR=\"$T/data\" \
  -I$B/include/cairo -I$B/include/freetype2 -I$B/include/harfbuzz -Ibuild/inc $CX -I$B/include"
cc $FL -w -c src/decode.c -o build/host/decode.o
cc $FL -w -c src/mp4dec.c -o build/host/mp4dec.o
cc $FL -w -c src/art.c -o build/host/art.o
cc $FL -w -c third_party/cjson/cJSON.c -o build/host/cJSON.o
cc $FL -Wall -Wno-unused-parameter -o build/host/sleeve src/main.c src/util.c src/gfx.c src/tags.c src/library.c src/settings.c src/eq.c src/plays.c src/sound.c src/lookup.c src/backup.c src/upload.c src/remote.c src/qr.c src/stream.c src/podcast.c src/radio.c src/scrobble.c src/phone.c \
  src/ui.c src/host_stubs.c build/host/cJSON.o build/host/decode.o build/host/mp4dec.o build/host/art.o \
  build/host/libcodecs.a build/host/libfaam.a build/host/libfaad3.a \
  -L$B/lib -lcairo -lfreetype -lharfbuzz -lm -lpthread
