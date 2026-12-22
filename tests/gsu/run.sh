#!/bin/sh
# Builds the GSU (Super FX) test and runs it: the emulator's GSU (source/)
# against the original Snes9x interpreter (tests/gsu/ref/).
#
#    tests/gsu/run.sh [gsutest options, e.g. --cases 100000 --seed 7]
#
# Environment:
#    CC, CFLAGS   the compiler and its options (default: cc, -O2)
#    RUN          a command to run the test under, for a cross build
#                 (e.g. "qemu-mipsel-static -L /path/to/sysroot")
#    OUT          where to build (default: a new temporary directory,
#                 removed afterwards)
#    NEW, REF     test these two shared objects instead of the two this
#                 script builds, e.g. two builds of the libretro core
#    SAME_LAYOUT  1 if REF was built from the same source as NEW (not from
#                 tests/gsu/ref/)
set -e

here=$(cd "$(dirname "$0")" && pwd)
top=$(cd "$here/../.." && pwd)
CC=${CC:-cc}
CFLAGS=${CFLAGS:--O2}
inc="-I$top/source -I$top/libretro-common/include"

if [ -n "$OUT" ]; then
   mkdir -p "$OUT"
   keep=1
else
   OUT=$(mktemp -d)
   keep=
fi

# shellcheck disable=SC2086
{
   [ -n "$NEW" ] || $CC $CFLAGS -fPIC -shared $inc -include "$here/trace.h" \
      "$top/source/fxemu.c" "$top/source/fxinst.c" "$here/trace.c" -o "$OUT/gsu_new.so"
   [ -n "$REF" ] || $CC $CFLAGS -fPIC -shared -I"$here/ref" $inc "$here/ref/fxemu.c" "$here/ref/fxinst.c" -o "$OUT/gsu_ref.so"
   $CC $CFLAGS $inc -DSNAP_NAME=gsusnap_new -c "$here/gsusnap.c" -o "$OUT/snap_new.o"
   $CC $CFLAGS -I"$here/ref" $inc -DSNAP_NAME=gsusnap_ref -c "$here/gsusnap.c" -o "$OUT/snap_ref.o"
   $CC $CFLAGS -c "$here/gsutest.c" -o "$OUT/gsutest.o"
   $CC $CFLAGS "$OUT/gsutest.o" "$OUT/snap_new.o" "$OUT/snap_ref.o" -ldl -o "$OUT/gsutest"
}

status=0
# shellcheck disable=SC2086
$RUN "$OUT/gsutest" "${NEW:-$OUT/gsu_new.so}" "${REF:-$OUT/gsu_ref.so}" \
   ${SAME_LAYOUT:+--same-layout} ${NEW:---all-opcodes} "$@" || status=$?
[ -n "$keep" ] || rm -r "$OUT"
exit $status
