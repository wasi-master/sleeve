#!/bin/sh
# Run on the Kindle. Borrows the screen from KOReader for about a minute:
# saves the framebuffer, pauses KOReader, runs the renderer, then restores
# everything, also on Ctrl-C, SSH disconnect, or a crash.
DIR="$(cd "$(dirname "$0")" && pwd)"
FBINK=/mnt/us/koreader/fbink
DUMP=/var/tmp/sleeve-fb.dump
PIDS="$(pidof reader.lua)"

restore() {
    trap - EXIT INT TERM HUP
    [ -f "$DUMP" ] && cat "$DUMP" >/dev/fb0 && rm -f "$DUMP"
    "$FBINK" -q -f -W GC16 -s
    [ -n "$PIDS" ] && kill -CONT $PIDS
    echo "restored screen and KOReader"
}

cat /dev/fb0 >"$DUMP"
trap restore EXIT INT TERM HUP
[ -n "$PIDS" ] && kill -STOP $PIDS
cp "$DIR/nowplaying" /tmp/sleeve-nowplaying && chmod +x /tmp/sleeve-nowplaying
timeout 150 /tmp/sleeve-nowplaying "$DIR/fonts" "$FBINK" "${1:-5}"
echo "renderer exit: $?"
