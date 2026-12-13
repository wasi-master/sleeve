#!/bin/sh
# KPM runs this after unpacking the package, also for an upgrade. When it
# fails, KPM runs uninstall.sh, which must then leave the Sleeve that was
# already there alone: "unfinished" tells it so.
cd "$(dirname "$0")" || exit 1
touch unfinished
sh ./sleeve-install.sh "$PWD/Sleeve.zip" || exit 1
rm -f Sleeve.zip unfinished   # it is unpacked now; no need to keep it twice
