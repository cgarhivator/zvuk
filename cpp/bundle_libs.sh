#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# SPDX-FileCopyrightText: 2026 Ivan Arsic
# Copy every shared library the executable needs that also exists in the local
# dependency prefix, next to the executable (into <exe dir>/lib), naming each
# copy after its SONAME so the loader finds it through the "$ORIGIN" runpath.
#
# Why: WF_DEPS_PREFIX often lives in a private home directory (mode
# drwxrwx---), which other users on the same machine cannot read. Without the
# bundled copy they get "error while loading shared libraries:
# libSDL2_ttf-2.0.so.0". Libraries that only exist in the system (/usr/lib) are
# left alone: those come with the distribution.
#
# The walk is transitive, following DT_NEEDED entries rather than what a plain
# ldd happens to resolve.  That matters: SDL2 needs libsamplerate, and a library
# with no runpath of its own never searches the executable's runpath for it -
# so it must be bundled too.  The stretcher library is vendored rather than
# found in the prefix, so CMake copies it into build/lib itself.
#
# Each bundled copy gets a runpath of "$ORIGIN" (when patchelf is available),
# which is what makes the copies find *each other* instead of falling back to
# the system ones.  patchelf is taken from the fourth argument (CMake passes
# the one it found in the prefix), else $PATCHELF, else $WF_DEPS_PREFIX/usr/bin,
# else PATH.
#
# usage: bundle_libs.sh <executable> <deps-lib-dir> <output-dir> [patchelf]
set -eu

BIN=$1
DEPS_DIR=$2
OUT_DIR=$3

PATCHELF=${4:-${PATCHELF:-}}
if [ -z "$PATCHELF" ] && [ -n "${WF_DEPS_PREFIX:-}" ] &&
    [ -x "$WF_DEPS_PREFIX/usr/bin/patchelf" ]; then
    PATCHELF=$WF_DEPS_PREFIX/usr/bin/patchelf
fi
if [ -z "$PATCHELF" ]; then
    PATCHELF=$(command -v patchelf || true)
fi

needed() {
    objdump -x "$1" | awk '/NEEDED/ {print $2}'
}

mkdir -p "$OUT_DIR"

set -- $(needed "$BIN")
seen=""

while [ $# -gt 0 ]; do
    name=$1
    shift

    case " $seen " in
        *" $name "*) continue ;;
    esac
    seen="$seen $name"

    src=$(find "$DEPS_DIR" -name "$name" 2>/dev/null | head -1)
    if [ -z "$src" ]; then
        continue
    fi

    cp -f "$(readlink -f "$src")" "$OUT_DIR/$name"
    chmod a+rX "$OUT_DIR/$name"
    if [ -n "$PATCHELF" ]; then
        "$PATCHELF" --set-rpath '$ORIGIN' "$OUT_DIR/$name"
        echo "bundled $name (runpath \$ORIGIN)"
    else
        echo "bundled $name"
    fi

    set -- "$@" $(needed "$OUT_DIR/$name")
done

if [ -z "$PATCHELF" ]; then
    echo "note: patchelf not found; the bundled libraries keep their own search" >&2
    echo "      paths, so install patchelf to make the bundle self-contained." >&2
fi

chmod a+rX "$OUT_DIR"
