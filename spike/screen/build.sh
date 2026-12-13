#!/bin/sh
# Cross-compile for kindlehf with Zig. Headers come from Homebrew (newer, API-compatible
# for what we use); linking is against the device's own libraries copied into ../../sysroot.
set -e
cd "$(dirname "$0")"
B=/opt/homebrew
mkdir -p inc && ln -sf $B/include/fontconfig inc/fontconfig
zig cc -target arm-linux-gnueabihf.2.35 -mcpu=cortex_a7 -O2 -s \
  -I$B/include/cairo -I$B/include/freetype2 -I$B/include/harfbuzz -Iinc \
  -o nowplaying nowplaying.c \
  -L../../sysroot/usr/lib -lcairo -lfreetype -lharfbuzz -lm \
  -Wl,--allow-shlib-undefined
