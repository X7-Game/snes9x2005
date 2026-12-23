# cores.sh: builds the core in this checkout and the original Snes9x 2005 as
# shared objects, for the tests that compare them. Their run.sh reads this
# file; it sets "here" to its own directory before that. The variables that it
# takes from the environment are described there.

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
      git -C "$top" archive "$REF_COMMIT" source libretro.c libretro_core_options.h libretro_core_options_intl.h libretro-common copyright Makefile.common |
         tar -x -C "$REF_TREE"
   fi
fi

# build_core TREE NAME OPTIONS WRAP...: the whole core of TREE, with the
# test's access.c, as $OUT/NAME.so. access.c gets in between where the
# functions WRAP... are called.
build_core() {
   tree=$1 name=$2
   # -fno-aggressive-loop-optimizations is for a loop of the original core that
   # reads one entry more than a line's list of 32 sprites has. To GCC that is
   # a promise that there are never 32, and then the loop doesn't stop there.
   flags="$CFLAGS -w -fPIC -fno-strict-overflow -fno-aggressive-loop-optimizations"
   flags="$flags -DLOAD_FROM_MEMORY -DLAGFIX -DHAVE_STDINT_H"
   flags="$flags -I$tree/source -I$tree -I$tree/libretro-common/include $3"
   shift 3
   wrap=
   for f in "$@"; do
      wrap="$wrap -Wl,--wrap=$f"
   done
   mkdir -p "$OUT/$name"
   objects=
   # the core's own files, from the list in its Makefile.common
   # shellcheck disable=SC2016
   for f in $(sed -n 's|.*$(CORE_DIR)/\([a-z0-9_]*\)\.c.*|\1|p' "$tree/Makefile.common") libretro access; do
      case $f in
      apu_blargg) continue ;;
      libretro) src=$tree/libretro.c ;;
      access) src=$here/access.c ;;
      *) src=$tree/source/$f.c ;;
      esac
      o=$OUT/$name/$f.o
      objects="$objects $o"
      if [ ! -e "$o" ] || [ -n "$(find "$src" "$tree"/source/*.h "$here"/*.h -newer "$o" 2>/dev/null | head -1)" ]; then
         rm -f "$o" # or an old one is taken if this fails
         # shellcheck disable=SC2086
         $CC $flags -c "$src" -o "$o" &
      fi
   done
   wait
   # shellcheck disable=SC2086
   $CC $CFLAGS -shared -Wl,-Bsymbolic $wrap $objects -lm -o "$OUT/$name.so" || exit 1
}

# run_test PROGRAM [options]: compare the two cores and exit
run_test() {
   program=$1; shift
   status=0
   # shellcheck disable=SC2086
   $RUN "$OUT/$program" "$OUT/new.so" "$OUT/ref.so" "$@" || status=$?
   [ -n "$keep" ] || rm -r "$OUT"
   exit $status
}
