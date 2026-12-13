#!/bin/sh
# The optional on-Kindle Sleeve Helper (about 65 MB): ARM Python from
# python-build-standalone, QuickJS-NG for yt-dlp's YouTube challenges, and
# the helper with its pure-Python packages. Output: dist/helper-kindle/, and
# dist/Sleeve-Helper-for-Kindle.zip to unzip onto the Kindle's drive.
# ./deploy.sh helper copies it over SSH.
set -e
cd "$(dirname "$0")"
PY_URL=https://github.com/astral-sh/python-build-standalone/releases/download/20261211/cpython-3.13.18%2B20261211-armv7-unknown-linux-gnueabihf-install_only_stripped.tar.gz
QJS_URL=https://github.com/quickjs-ng/quickjs/releases/download/v0.18.0/qjs-linux-armv7
QJS_SHA=4bbc426083b4a31f35cbb9471ce6138a8d8db8efdfce15b596597ad60ddd79ac
W=build/helper-kindle
O=dist/helper-kindle/extensions/sleeve/helper
mkdir -p $W
[ -f $W/py.tgz ] || curl -fsSL -o $W/py.tgz "$PY_URL"
[ -f $W/qjs ] || curl -fsSL -o $W/qjs "$QJS_URL"
echo "$QJS_SHA  $W/qjs" | shasum -a 256 -c -
rm -rf dist/helper-kindle && mkdir -p $O
tar -C $O -xzf $W/py.tgz
L=$O/python/lib/python3.13
# what the helper never uses; FAT can't hold symlinks
rm -rf $L/test $L/idlelib $L/tkinter $L/turtledemo $L/ensurepip $L/lib2to3 $L/pydoc_data $L/config-3.13-* \
    $O/python/lib/libtcl* $O/python/lib/libtk* $O/python/lib/tcl* $O/python/lib/tk* $O/python/lib/itcl* \
    $O/python/lib/thread* $O/python/lib/pkgconfig $L/lib-dynload/_tkinter* $L/lib-dynload/*test* \
    $O/python/share $O/python/include $O/python/bin/idle3* $O/python/bin/pydoc3* $O/python/bin/*-config $O/python/bin/pip*
find $O/python -type l -delete
# pure-Python packages only (charset-normalizer from source: its wheels are compiled)
uv pip install --quiet --target $O/site --python-platform x86_64-unknown-linux-gnu --python-version 3.13 ./server
rm -rf $O/site/charset_normalizer*
uv pip install --quiet --target $O/site --python-platform x86_64-unknown-linux-gnu --python-version 3.13 \
    --no-binary charset-normalizer --no-deps charset-normalizer
rm -rf $O/site/bin $O/site/share
if find $O/site -name '*.so' | grep -q .; then echo "compiled module in site-packages:"; find $O/site -name '*.so'; exit 1; fi
find $O -name __pycache__ -prune -exec rm -rf {} +
cp $W/qjs $O/qjs && chmod +x $O/qjs $O/python/bin/python3.13
cp package/helper-run.sh $O/run.sh && chmod +x $O/run.sh
du -sh $O
Z=$PWD/dist/Sleeve-Helper-for-Kindle.zip
rm -f "$Z"
(cd dist/helper-kindle && zip -qr -X "$Z" extensions)
ls -la "$Z"
