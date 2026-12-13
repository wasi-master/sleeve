#!/bin/sh
# Cross-compile pcmdec for kindlehf (FW 5.16.3+, glibc 2.35) with Zig. No Docker or VM needed.
set -e
cd "$(dirname "$0")"
zig cc -target arm-linux-gnueabihf.2.35 -mcpu=cortex_a7 -O2 -s -o pcmdec pcmdec.c -lm -lpthread
