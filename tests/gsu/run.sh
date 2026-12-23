#!/bin/sh
# Builds the GSU (Super FX) test and runs it: the emulator's GSU (source/)
# against the original Snes9x interpreter (tests/gsu/ref/).
#
#    tests/gsu/run.sh [gsutest options, e.g. --cases 100000 --seed 7]
#
# With a compiler for the CPUs that the recompiler (source/fxrec.c) makes
# code for, the recompiler is tested as well, in every variant: with and
# without the DSP instructions, with every flag right after any number of
# instructions (which allows a comparison anywhere in a program) and the ways
# games run it: until the program stops, or in pieces. The last one has
# buffers so small that it keeps throwing its code away.
#
# Environment:
#    CC, CFLAGS   the compiler and its options (default: cc, -O2)
#    RUN          a command to run the test under, for a cross build
#                 (e.g. "qemu-mipsel-static -cpu 74Kf -L /path/to/sysroot")
#    DSP          "0" leaves out the recompiler variants with DSP
#                 instructions, for a CPU without them (default "0 1")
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
DSP=${DSP:-0 1}
inc="-I$top/source -I$top/libretro-common/include"

if [ -n "$OUT" ]; then
   mkdir -p "$OUT"
   keep=1
else
   OUT=$(mktemp -d)
   keep=
fi

# The emulator's GSU as a shared object: build_new NAME [defines]
build_new() {
   name=$1; shift
   # shellcheck disable=SC2086
   $CC $CFLAGS -fPIC -shared $inc -include "$here/trace.h" "$@" \
      "$top/source/fxemu.c" "$top/source/fxinst.c" "$top/source/fxrec.c" "$here/trace.c" -o "$OUT/$name.so"
}

# shellcheck disable=SC2086
{
   [ -n "$NEW" ] || build_new gsu_new -DFX_NO_RECOMPILER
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

# Does this compiler build the recompiler?
# shellcheck disable=SC2086
if [ -z "$NEW$REF" ] && printf '#include "fxrec.h"\n#ifdef FX_RECOMPILER\nyes_it_does\n#endif\n' \
      | $CC $CFLAGS $inc -E - | grep -q yes_it_does; then
   small="-DCODE_BYTES=262144 -DJUMPS_SIZE=4"
   for dsp in $DSP; do
      build_new "rec_count$dsp" -DFX_REC_DSP="$dsp" -DFX_REC_CHECK -DFX_REC_COUNT -DFX_REC_ALL_LIVE
      build_new "rec_game$dsp" -DFX_REC_DSP="$dsp" -DFX_REC_CHECK
      build_new "rec_small$dsp" -DFX_REC_DSP="$dsp" -DFX_REC_CHECK $small
      for name in "rec_count$dsp" "rec_game$dsp" "rec_small$dsp"; do
         case $name in
            rec_count*) how= ;;
            *) how=--unlimited ;;
         esac
         echo "== recompiler: $name"
         $RUN "$OUT/gsutest" "$OUT/$name.so" "$OUT/gsu_ref.so" --compiled $how --all-opcodes "$@" || status=$?
         case $name in
         rec_count*) continue ;;
         esac
         echo "== recompiler: $name, in pieces"
         $RUN "$OUT/gsutest" "$OUT/$name.so" "$OUT/gsu_ref.so" --compiled --pieces --all-opcodes "$@" || status=$?
      done
   done
fi
[ -n "$keep" ] || rm -r "$OUT"
exit $status
