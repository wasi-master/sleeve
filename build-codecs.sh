#!/bin/sh
# Builds the extra audio codecs into one static archive:
#   libogg + libopus + opusfile (Opus) -> <out.a>
# and the LGPL AAC pieces from FAAC 3 as their own libraries beside it:
#   libfaad3 (AAC decoder), libfaam (MP4 metadata/tags; Sleeve uses only its
#   demux/metadata API).
# They are shared libraries for the device (LGPL: users can swap them) and
# static archives for the host build (SHARED=0).
# Usage: [SHARED=1] build-codecs.sh <out.a> <cc> [cflags...]
# Skipped when <out.a> is newer than this script and the opus/opusfile/ogg/faac
# C sources.
set -e
cd "$(dirname "$0")"
OUT=$1; shift; CC=$1; shift
T=third_party
O=$OUT.objs
if [ -f "$OUT" ] && [ "$OUT" -nt build-codecs.sh ] && [ -z "$(find $T/opus $T/opusfile $T/ogg $T/faac -newer "$OUT" -name '*.[ch]' | head -1)" ]; then
  exit 0
fi
mkdir -p "$O"
srcs() { sed -n "/^$2 = /,/^\$/p" "$1" | tr -d '\\' | tr -s ' \t' '\n' | grep '\.c$'; }

cc1() { # out-prefix file flags...
  p=$1; f=$2; shift 2
  "$CC" "$@" -w -O2 -c "$f" -o "$O/$p-$(echo "$f" | tr / _ | sed 's/\.c$/.o/')"
}

OGG="-I$T/ogg/include"
for f in $T/ogg/src/bitwise.c $T/ogg/src/framing.c; do cc1 ogg $f "$@" $OGG & done; wait

OPUSF="-DOPUS_BUILD -DUSE_ALLOCA -DHAVE_LRINT -DHAVE_LRINTF -DDISABLE_FLOAT_API_NO -I$T/opus/include -I$T/opus/celt -I$T/opus/silk -I$T/opus/silk/float -I$T/opus"
n=0
for f in $(srcs $T/opus/celt_sources.mk CELT_SOURCES; srcs $T/opus/silk_sources.mk SILK_SOURCES; srcs $T/opus/silk_sources.mk SILK_SOURCES_FLOAT; srcs $T/opus/opus_sources.mk OPUS_SOURCES; srcs $T/opus/opus_sources.mk OPUS_SOURCES_FLOAT); do
  case $f in *encoder*|*enc_API*|*/enc_*|src/analysis.c|src/mlp*) continue;; esac
  cc1 opus $T/opus/$f "$@" $OPUSF & n=$((n+1)); [ $((n % 8)) = 0 ] && wait
done; wait

OPF="-I$T/opusfile/include -I$T/opus/include $OGG"
for f in info internal opusfile stream; do cc1 opusfile $T/opusfile/src/$f.c "$@" $OPF & done; wait

rm -f "$OUT"
${AR:-ar} rcs "$OUT" "$O"/*.o
echo "codecs: $(ls "$O" | wc -l | tr -d ' ') objects -> $OUT"

# FAAC 3: libfaad3 + libfaam
F=$T/faac
D=$(dirname "$OUT")
FO=$OUT.faac; mkdir -p "$FO"
FF="-std=gnu11 -DPACKAGE=\"faac\" -DPACKAGE_VERSION=\"3.0.1\" -I$F/include -I$F/common -fPIC -fvisibility=hidden"
n=0
for f in $F/libfaad/*.c $F/common/fft.c $F/common/sbr_tables.c $F/common/sfb_tables.c; do
  "$CC" "$@" $FF -DCOMMON_PREFIX=faad_ -w -O2 -c $f -o "$FO/faad-$(basename $f .c).o" & n=$((n+1)); [ $((n % 8)) = 0 ] && wait
done; wait
for f in demux mux metadata faam_util tag chapter atom_patch; do
  "$CC" "$@" $FF -w -O2 -c $F/libfaam/$f.c -o "$FO/faam-$f.o" &
done; wait
if [ "${SHARED:-0}" = 1 ]; then
  "$CC" "$@" -shared -s -Wl,-soname,libfaad3.so.0 -o "$D/libfaad3.so.0" "$FO"/faad-*.o -lm
  "$CC" "$@" -shared -s -Wl,-soname,libfaam.so.0 -o "$D/libfaam.so.0" "$FO"/faam-*.o
  ln -sf libfaad3.so.0 "$D/libfaad3.so"; ln -sf libfaam.so.0 "$D/libfaam.so"
else
  rm -f "$D/libfaad3.a" "$D/libfaam.a"
  ${AR:-ar} rcs "$D/libfaad3.a" "$FO"/faad-*.o
  ${AR:-ar} rcs "$D/libfaam.a" "$FO"/faam-*.o
fi
echo "faac: libfaad3 + libfaam -> $D"
