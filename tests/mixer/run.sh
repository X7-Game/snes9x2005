#!/bin/sh
# Builds the sound mixer's test and runs it: the mixer in this checkout against
# the one in the original Snes9x 2005, both playing the same random sounds.
#
#    tests/mixer/run.sh [mixtest options, e.g. --cases 100000 --seed 7]
#
# Environment:
#    CC, CFLAGS   the compiler and its options (default: cc, -O2)
#    RUN          a command to run the test under, for a cross build
#                 (e.g. "qemu-mipsel-static -L /path/to/sysroot")
#    NEW_FLAGS    more options for this checkout's core
#    OUT          where to build (default: a new temporary directory,
#                 removed afterwards). Files that are already there are
#                 built again only if they are older than their source.
#    REF_COMMIT   the commit to compare with (default: the last one before
#                 this fork's changes)
#    REF_TREE     a source tree to compare with, instead of a commit
set -e

here=$(cd "$(dirname "$0")" && pwd)
. "$here/../cores.sh"

build_core "$top" new "$NEW_FLAGS"
build_core "$REF_TREE" ref ""
# shellcheck disable=SC2086
$CC $CFLAGS "$here/mixtest.c" -ldl -o "$OUT/mixtest"
run_test mixtest "$@"
