#!/bin/sh
# Copies dist/extensions/sleeve (and the KOReader plugin, when present) to a
# Kindle over SSH (KOReader's SSH server or USBNetwork). The library tile in
# dist/documents and the on-Kindle helper in dist/helper-kindle are not copied.
#   KINDLE=root@192.168.0.100 PORT=2222 ./deploy.sh
#   ./deploy.sh helper          copies only the on-Kindle helper; sign-ins and songs stay
#   ./deploy.sh back            puts the version before this one back
# The version it replaces and your settings, queue and history are kept on the
# Kindle in /mnt/us/.sleeve-backup. Run it with Sleeve closed.
set -e
export COPYFILE_DISABLE=1  # no macOS ._ files on the Kindle
cd "$(dirname "$0")"
KINDLE=${KINDLE:-root@192.168.0.100}
PORT=${PORT:-2222}
SSH="ssh -o BatchMode=yes -o ConnectTimeout=8 -p $PORT $KINDLE"
E=/mnt/us/extensions
K=/mnt/us/.sleeve-backup

if $SSH 'ps axw | grep -v grep | grep -qE "sleeve(-ui)? ui"'; then
  echo "Sleeve is open on the Kindle. Close it with its X first." >&2
  exit 1
fi

if [ "$1" = back ]; then
  $SSH "set -e
    [ -x $K/app/bin/sleeve ] || { echo 'No earlier version to go back to' >&2; exit 1; }
    $E/sleeve/bin/sleeve ctl QUIT >/dev/null 2>&1 || true
    rm -rf $K/swap; mv $E/sleeve $K/swap; mv $K/app $E/sleeve; mv $K/swap $K/app
    [ -d $E/sleeve/helper ] || [ ! -d $K/app/helper ] || mv $K/app/helper $E/sleeve/helper
    $E/sleeve/bin/sleeve version"
  echo "Settings and history weren't touched. Their copy is in $K/data."
  exit 0
fi

if [ "$1" = helper ]; then
  H=dist/helper-kindle/extensions/sleeve/helper
  [ -f $H/run.sh ] || { echo "Run ./build-helper-kindle.sh first." >&2; exit 1; }
  if [ -n "$(find server/sleeve_helper package/helper-run.sh -type f ! -path '*__pycache__*' -newer $H/run.sh)" ]; then
    echo "The helper changed since it was built. Run ./build-helper-kindle.sh first." >&2
    exit 1
  fi
  $SSH "[ -d $E/sleeve ] || { echo 'Install Sleeve first' >&2; exit 1; }; rm -rf $E/sleeve/helper.new; mkdir $E/sleeve/helper.new"
  tar -C $H -cf - . | $SSH "tar -C $E/sleeve/helper.new -xf -"
  # only swapped once the new one can start; the old one stays if it can't
  $SSH "set -e
    cd $E/sleeve
    LD_LIBRARY_PATH=\$PWD/helper.new/python/lib PYTHONHOME=\$PWD/helper.new/python PYTHONPATH=\$PWD/helper.new/site PYTHONDONTWRITEBYTECODE=1 \
      helper.new/python/bin/python3.13 -c 'import sleeve_helper.web, sleeve_helper.server, yt_dlp'
    mkdir -p $K; rm -rf $K/helper
    [ ! -d helper ] || mv helper $K/helper
    mv helper.new helper"
  echo "Done. The one before is in $K/helper on the Kindle."
  exit 0
fi

[ -f dist/extensions/sleeve/bin/sleeve ] || ./build.sh
for f in $(find src -name '*.[ch]' -newer dist/extensions/sleeve/bin/sleeve); do
  echo "$f is newer than the build. Run ./build.sh first." >&2
  exit 1
done

# Copy next to the old one first, so a dropped connection leaves it working.
$SSH "mkdir -p $E /mnt/us/music $K; rm -rf $E/sleeve.new; mkdir $E/sleeve.new"
tar -C dist/extensions/sleeve -cf - . | $SSH "tar -C $E/sleeve.new -xf -"
$SSH "set -e
  $E/sleeve.new/bin/sleeve version
  [ ! -x $E/sleeve/bin/sleeve ] || $E/sleeve/bin/sleeve ctl QUIT >/dev/null 2>&1 || true
  # the on-Kindle helper lives in the app's folder and isn't part of dist
  [ ! -d $E/sleeve/helper ] || mv $E/sleeve/helper $E/sleeve.new/helper
  if [ -d $E/sleeve ]; then rm -rf $K/app; mv $E/sleeve $K/app; fi
  mv $E/sleeve.new $E/sleeve
  rm -rf $K/data; mkdir -p $K/data
  cd /mnt/us/.sleeve 2>/dev/null || exit 0
  for f in *; do [ ! -f \"\$f\" ] || cp -p \"\$f\" $K/data/; done"
$SSH '[ -d /mnt/us/koreader/plugins ]' && tar -C dist/koreader/plugins -cf - sleeve.koplugin | $SSH 'tar -C /mnt/us/koreader/plugins -xf -'
echo "Done. ./deploy.sh back undoes it."
