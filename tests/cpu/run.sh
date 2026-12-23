#!/bin/sh
# Builds the CPU test and runs it: the core in this checkout against the
# original Snes9x 2005, both running the same random programs.
#
#    tests/cpu/run.sh [cputest options, e.g. --cases 20000 --jobs 8]
#
# Environment:
#    CC, CFLAGS   the compiler and its options (default: cc, -O2)
#    RUN          a command to run the test under, for a cross build
#                 (e.g. "qemu-mipsel-static -L /path/to/sysroot")
#    NEW_FLAGS    more options for this checkout's core. The default is
#                 -DIDLE_PATIENCE=4: it looks for wait loops more often than
#                 it does normally, or most of the short ones aren't noticed.
#    OUT          where to build (default: a new temporary directory,
#                 removed afterwards). Files that are already there are
#                 built again only if they are older than their source.
#    REF_COMMIT   the commit to compare with (default: the last one before
#                 this fork's changes)
#    REF_TREE     a source tree to compare with, instead of a commit
set -e

here=$(cd "$(dirname "$0")" && pwd)
. "$here/../cores.sh"

own="-Dmalloc=ct_malloc -Dcalloc=ct_calloc -Dfree=ct_free" # see access.c
build_core "$top" new "$own ${NEW_FLAGS--DIDLE_PATIENCE=4}" RenderLine S9xDoHDMA
build_core "$REF_TREE" ref "$own" RenderLine S9xDoHDMA
# shellcheck disable=SC2086
$CC $CFLAGS "$here/cputest.c" -ldl -o "$OUT/cputest"
run_test cputest "$@"
