#!/bin/sh
# Changes tags in files of every kind. Needs ffmpeg, mutagen (it is in
# server/.venv) and one run of build-host.sh first.
set -e
cd "$(dirname "$0")/.."
T=$(mktemp -d)
trap 'rm -rf "$T"' EXIT
echo '#include "../src/library.h"
int main(int argc, char **argv) { return tags_main(argc, argv); }' >"$T/main.c"
sed -i.bak "s|../src|$PWD/src|" "$T/main.c"
cc -O1 -g -std=gnu11 -w -fsanitize=address,undefined -fno-sanitize-recover -DSLEEVE_HOST -D_GNU_SOURCE "-DDATA_DIR=\"$T/data\"" -Isrc -Ithird_party/faac/include \
  -o "$T/sleeve" "$T/main.c" src/tags.c src/util.c build/host/libfaam.a build/host/libfaad3.a -lm -lpthread
SLEEVE="$T/sleeve" server/.venv/bin/python tests/test_tags.py
