#!/bin/sh
# Sleeve Helper on the Kindle itself: started by Sleeve when it needs it.
# Sleeve reaches it at 127.0.0.1:4542; the process binds 0.0.0.0:4542 (no
# discovery), with the Kindle firewall keeping the port closed except during
# phone sign-in setup. By default (mirror off) kept songs stay in the helper
# cache under /mnt/us/.sleeve/helper/cache; enabling Mirror in the helper's
# settings puts library songs in /mnt/us/music/YouTube Music, where Sleeve's
# file library finds them as ordinary files.
H="$(cd "$(dirname "$0")" && pwd)"
export LD_LIBRARY_PATH="$H/python/lib"
export PYTHONHOME="$H/python"
export PYTHONPATH="$H/site"
export PYTHONPYCACHEPREFIX=/mnt/us/.sleeve/helper/pycache
export SSL_CERT_FILE="$H/site/certifi/cacert.pem"
export SLEEVE_HELPER_HOME=/mnt/us/.sleeve/helper
export SLEEVE_HELPER_LOCAL=1
export SLEEVE_HELPER_JS="quickjs:$H/qjs"
export TMPDIR=/mnt/us/.sleeve/helper/tmp
mkdir -p "$SLEEVE_HELPER_HOME" "$TMPDIR"
cd "$SLEEVE_HELPER_HOME" || exit 1
exec nice -n 10 "$H/python/bin/python3.13" -m sleeve_helper run --host 0.0.0.0 --port 4542 --no-discovery \
    --music-dir "/mnt/us/music/YouTube Music" >>"$SLEEVE_HELPER_HOME/helper.log" 2>&1
