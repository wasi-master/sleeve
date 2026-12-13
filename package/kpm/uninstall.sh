#!/bin/sh
# An upgrade installs over the old version, so it keeps the one before it.
[ "$1" = upgrade ] && exit 0
cd "$(dirname "$0")" || exit 1
[ -e unfinished ] && exit 0
sh ./sleeve-install.sh --uninstall
