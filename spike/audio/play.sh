#!/bin/sh
# Run on the Kindle: decode a file and play it to the connected Bluetooth headphones.
# Usage: play.sh <file> [start_seconds]
exec /tmp/pcmdec "$@" | gst-launch-1.0 -q fdsrc fd=0 \
  ! audio/x-raw,format=S16LE,layout=interleaved,rate=44100,channels=2 \
  ! queue ! mixersink
