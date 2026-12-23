#!/bin/sh
# Builds the sound CPU's test and runs it: the SPC700 in this checkout against
# the one in the original Snes9x 2005, both running the same random programs.
#
#    tests/apu/run.sh [aputest options, e.g. --cases 1000000 --seed 7]
#
# Environment:
#    CC, CFLAGS   the compiler and its options (default: cc, -O2)
#    RUN          a command to run the test under, for a cross build
#                 (e.g. "qemu-mipsel-static -L /path/to/sysroot")
#    NEW_FLAGS    more options for this checkout's core, e.g. -DNO_APU_LOOP
#    OUT          where to build (default: a new temporary directory,
#                 removed afterwards). Files that are already there are
#                 built again only if they are older than their source.
#    REF_COMMIT   the commit to compare with (default: the last one before
#                 this fork's changes)
#    REF_TREE     a source tree to compare with, instead of a commit
set -e

here=$(cd "$(dirname "$0")" && pwd)
. "$here/../cores.sh"

build_core "$top" new "$NEW_FLAGS" S9xSetAPUDSP S9xSetAPUControl S9xGetAPUDSP
build_core "$REF_TREE" ref -DREFERENCE S9xSetAPUDSP S9xSetAPUControl S9xGetAPUDSP
# shellcheck disable=SC2086
$CC $CFLAGS "$here/aputest.c" -ldl -o "$OUT/aputest"
run_test aputest "$@"
