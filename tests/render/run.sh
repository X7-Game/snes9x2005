#!/bin/sh
# Builds the renderer test and runs it: the core in this checkout against the
# original Snes9x 2005, both drawing the same random frames.
#
#    tests/render/run.sh [rendertest options, e.g. --cases 20000 --mode 2]
#
# Environment:
#    CC, CFLAGS   the compiler and its options (default: cc, -O2)
#    RUN          a command to run the test under, for a cross build
#                 (e.g. "qemu-mipsel-static -L /path/to/sysroot")
#    OUT          where to build (default: a new temporary directory,
#                 removed afterwards). Files that are already there are
#                 built again only if they are older than their source.
#    REF_COMMIT   the commit to compare with (default: the last one before
#                 this fork's changes)
#    REF_TREE     a source tree to compare with, instead of a commit
set -e

here=$(cd "$(dirname "$0")" && pwd)
top=$(cd "$here/../.." && pwd)
CC=${CC:-cc}
CFLAGS=${CFLAGS:--O2}
REF_COMMIT=${REF_COMMIT:-a79dfe9047e7fec58808aefe48ad2bf499c7af11}

if [ -n "$OUT" ]; then
   mkdir -p "$OUT"
   keep=1
else
   OUT=$(mktemp -d)
   keep=
fi

if [ -z "$REF_TREE" ]; then
   REF_TREE=$OUT/ref-tree
   if [ ! -d "$REF_TREE" ]; then
      mkdir "$REF_TREE"
      git -C "$top" archive "$REF_COMMIT" source Makefile.common libretro.c libretro_core_options.h libretro_core_options_intl.h libretro-common copyright |
         tar -x -C "$REF_TREE"
   fi
fi

# build TREE NAME: the whole core of TREE, with access.c, as $OUT/NAME.so
build() {
   mkdir -p "$OUT/$2"
   flags="$CFLAGS -w -fPIC -DLOAD_FROM_MEMORY -DLAGFIX -DHAVE_STDINT_H -I$1/source -I$1 -I$1/libretro-common/include"
   objects=
   # the core's own files, from the list in Makefile.common
   # shellcheck disable=SC2016
   for f in $(sed -n 's|.*$(CORE_DIR)/\([a-z0-9_]*\)\.c.*|\1|p' "$1/Makefile.common") libretro access; do
      case $f in
      apu_blargg) continue ;;
      libretro) src=$1/libretro.c ;;
      access) src=$here/access.c ;;
      *) src=$1/source/$f.c ;;
      esac
      o=$OUT/$2/$f.o
      objects="$objects $o"
      if [ ! -e "$o" ] || [ -n "$(find "$src" "$1"/source/*.h -newer "$o" | head -1)" ]; then
         # shellcheck disable=SC2086
         $CC $flags -c "$src" -o "$o" &
      fi
   done
   wait
   # shellcheck disable=SC2086
   $CC $CFLAGS -shared -Wl,-Bsymbolic $objects -lm -o "$OUT/$2.so"
}

build "$top" new
build "$REF_TREE" ref
# shellcheck disable=SC2086
$CC $CFLAGS "$here/rendertest.c" -ldl -o "$OUT/rendertest"

status=0
# shellcheck disable=SC2086
$RUN "$OUT/rendertest" "$OUT/new.so" "$OUT/ref.so" "$@" || status=$?
[ -n "$keep" ] || rm -r "$OUT"
exit $status
