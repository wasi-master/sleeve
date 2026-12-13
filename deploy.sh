#!/bin/sh
# Copies dist/extensions/sleeve (and the KOReader plugin, when present) to a
# Kindle over SSH (KOReader's SSH server or USBNetwork). The library tile in
# dist/documents and the on-Kindle helper in dist/helper-kindle are not copied.
#   KINDLE=root@192.168.0.103 PORT=2222 ./deploy.sh
set -e
export COPYFILE_DISABLE=1  # no macOS ._ files on the Kindle
cd "$(dirname "$0")"
KINDLE=${KINDLE:-root@192.168.0.103}
PORT=${PORT:-2222}
SSH="ssh -o BatchMode=yes -p $PORT $KINDLE"
[ -f dist/extensions/sleeve/bin/sleeve ] || ./build.sh
$SSH '/mnt/us/extensions/sleeve/bin/sleeve ctl QUIT >/dev/null 2>&1; mkdir -p /mnt/us/extensions /mnt/us/music'
tar -C dist/extensions -cf - sleeve | $SSH 'tar -C /mnt/us/extensions -xf -'
$SSH '[ -d /mnt/us/koreader/plugins ]' && tar -C dist/koreader/plugins -cf - sleeve.koplugin | $SSH 'tar -C /mnt/us/koreader/plugins -xf -'
$SSH '/mnt/us/extensions/sleeve/bin/sleeve version'
