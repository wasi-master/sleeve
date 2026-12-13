#!/bin/sh
# Builds build/sleeve (installed as bin/sleeve on the device) for kindlehf
# (FW >= 5.16.3, glibc 2.35) with Zig, then assembles the installable folder
# in dist/. No Docker, no SDK: headers come from Homebrew and we link against
# the device's own libraries in sysroot/.
set -e
cd "$(dirname "$0")"
B=/opt/homebrew
mkdir -p build/inc dist
ln -sfn $B/include/fontconfig build/inc/fontconfig
(cd package && xxd -i upload.html) > build/inc/upload_page.h
CFLAGS="-target arm-linux-gnueabihf.2.35 -mcpu=cortex_a7 -O2 -std=gnu11 -Wall -Wextra -Wno-unused-parameter \
  -Wno-missing-field-initializers -Wno-sign-compare -D_GNU_SOURCE \
  -I$B/include/cairo -I$B/include/freetype2 -I$B/include/harfbuzz -Ibuild/inc \
  -Ithird_party/cjson -Ithird_party/curl/include -Ithird_party/faac/include -Ithird_party/opusfile/include -Ithird_party/opus/include -Ithird_party/ogg/include"

# Extra codecs beyond miniaudio's built-ins (MP3/FLAC/WAV/Vorbis) and the
# in-tree AAC backend in mp4dec.c: Opus/Ogg static; libfaad3 + libfaam (LGPL)
# as shared libs in lib/
SHARED=1 AR="zig ar" ./build-codecs.sh build/libcodecs.a zig cc -target arm-linux-gnueabihf.2.35 -mcpu=cortex_a7

# miniaudio and stb_image are big and noisy: build them once, without warnings.
for f in decode mp4dec art ../third_party/cjson/cJSON; do
  o=build/$(basename $f).o
  if [ ! -f $o ] || [ src/$f.c -nt $o ]; then
    zig cc $CFLAGS -w -c src/$f.c -o $o
  fi
done
zig cc $CFLAGS -s -o build/sleeve \
  src/main.c src/util.c src/gfx.c src/input.c src/tags.c src/library.c src/settings.c src/eq.c src/plays.c src/sound.c src/lookup.c src/backup.c src/upload.c src/remote.c src/qr.c src/stream.c src/podcast.c src/radio.c src/scrobble.c src/phone.c src/connect.c src/dsp.c src/stretch.c src/daemon.c src/ui.c \
  build/decode.o build/mp4dec.o build/art.o build/cJSON.o build/libcodecs.a \
  -Lbuild -lfaad3 -lfaam -Wl,-rpath,'$ORIGIN/../lib' \
  -Lsysroot/usr/lib -lcairo -lfreetype -lharfbuzz -lm -lpthread -ldl \
  -Wl,--allow-shlib-undefined

# Installable layout: /mnt/us/extensions/sleeve/...
D=dist/extensions/sleeve
rm -rf dist/extensions && mkdir -p $D/bin $D/fonts $D/lib $D/licenses
cp build/sleeve $D/bin/
# the Spotify Connect receiver (./build-connect.sh); Sleeve runs without it
if [ -f build/sleeve-connect ]; then
  cp build/sleeve-connect $D/bin/ && chmod +x $D/bin/sleeve-connect
  cp connect/LICENSE-librespot $D/licenses/librespot.txt
fi
cp build/libfaad3.so.0 build/libfaam.so.0 $D/lib/
cp third_party/faac/COPYING $D/licenses/FAAC-LGPL-2.1.txt
cp third_party/opus/COPYING $D/licenses/Opus.txt
cp third_party/opusfile/COPYING $D/licenses/opusfile.txt
cp third_party/ogg/COPYING $D/licenses/libogg.txt
cp third_party/cjson/LICENSE $D/licenses/cJSON.txt
cp third_party/minimp4/LICENSE $D/licenses/minimp4-CC0.txt
cp assets/fonts/*.ttf assets/fonts/OFL-*.txt $D/fonts/
cp package/launch.sh package/menu.json $D/
VER=$(sed -n 's/#define SLEEVE_VERSION "\(.*\)"/\1/p' src/common.h)
sed "s|<version>.*</version>|<version>$VER</version>|" package/config.xml > $D/config.xml
chmod +x $D/bin/sleeve $D/launch.sh
rm -rf dist/koreader && mkdir -p dist/koreader/plugins
cp -R package/sleeve.koplugin dist/koreader/plugins/

# Library tile: a scriptlet in documents/ with the icon inlined
rm -rf dist/documents && mkdir -p dist/documents
ICON=$(base64 < assets/icon/sleeve-icon.jpg | tr -d '\n')
sed "s|@ICON@|$ICON|" package/Sleeve.sh > dist/documents/Sleeve.sh

# One zip that mirrors the Kindle's USB drive: unzip onto it and eject.
# (The optional on-Kindle helper from ./build-helper-kindle.sh is separate.)
mkdir -p dist/zip && rm -f dist/zip/*.zip
mkdir -p build/zip/music && cp package/music-README.txt build/zip/music/README.txt
(cd dist && COPYFILE_DISABLE=1 zip -qr -X ../dist/zip/Sleeve-$VER.zip extensions documents koreader) 
(cd build/zip && COPYFILE_DISABLE=1 zip -qr -X ../../dist/zip/Sleeve-$VER.zip music)
ls -la build/sleeve
