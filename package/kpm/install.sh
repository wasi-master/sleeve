#!/bin/sh
# KPM runs this after unpacking the package, also for an upgrade.
cd "$(dirname "$0")" || exit 1
sh ./sleeve-install.sh "$PWD/Sleeve.zip" || exit 1
rm -f Sleeve.zip   # it is unpacked now; no need to keep it twice
