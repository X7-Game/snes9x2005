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
build_core "$REF_TREE" ref "-DREFERENCE"
# shellcheck disable=SC2086
$CC $CFLAGS "$here/rendertest.c" -ldl -o "$OUT/rendertest"
run_test rendertest "$@"
