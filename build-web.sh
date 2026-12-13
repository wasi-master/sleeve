#!/bin/sh
# Builds the browser demo in dist/web: the real screens (src/ui*.c) compiled
# to WebAssembly, with the page doing the drawing. Static files; any web
# server can hand them out.
#   ./build-web.sh && python3 -m http.server -d dist/web 8000
set -e
cd "$(dirname "$0")"
O=build/web
mkdir -p $O build/inc
(cd package && xxd -i upload.html) > build/inc/upload_page.h
F="-target wasm32-wasi -O2 -std=gnu11 -w -DSLEEVE_WEB -D_GNU_SOURCE -include web/compat.h -Iweb/include -Ibuild/inc -Ithird_party/cjson -Ithird_party/curl/include -Ithird_party/faac/include -Isrc -Wno-error=int-conversion -Wno-int-conversion -Wno-incompatible-pointer-types -Wno-implicit-function-declaration"
L=
for f in ${WEB_ONLY:-src/ui.c src/util.c src/gfx.c src/art.c src/tags.c src/library.c src/settings.c src/eq.c src/plays.c src/sound.c src/lookup.c src/backup.c src/remote.c src/qr.c src/stream.c src/podcast.c src/radio.c src/scrobble.c src/phone.c third_party/cjson/cJSON.c web/os.c}; do
  o=$O/$(basename $f .c).o
  zig cc $F -c $f -o $o
  L="$L $o"
done
[ -n "$WEB_ONLY" ] && exit 0
zig cc -target wasm32-wasi -O2 -mexec-model=reactor -s -o $O/sleeve.wasm $L -lwasi-emulated-signal -lwasi-emulated-process-clocks \
  -Wl,--export=malloc -Wl,--export=free -Wl,--export=web_start -Wl,--export=web_turn -Wl,--export=web_touch -Wl,--export=web_backup -Wl,--export=web_restore -Wl,-z,stack-size=1048576
[ -f $O/library.tar ] && [ ! web/make-library.py -nt $O/library.tar ] || python3 web/make-library.py $O/library.tar
D=dist/web
rm -rf $D
mkdir -p $D/fonts
cp $O/sleeve.wasm $O/library.tar web/index.html web/sleeve.js $D/
cp assets/fonts/*.ttf assets/fonts/OFL-*.txt $D/fonts/
touch $D/.nojekyll
du -sh $D
