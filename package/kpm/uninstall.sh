#!/bin/sh
# An upgrade installs over the old version, so it keeps the one before it.
[ "$1" = upgrade ] && exit 0
sh "$(dirname "$0")/sleeve-install.sh" --uninstall
