#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# SPDX-FileCopyrightText: 2026 Ivan Arsic
# Configure and build Zvuk.  Every path comes from where this file lives, so it
# works from any working directory and after the repository folder is renamed or
# moved; the dependency prefix is resolved by cpp/deps.sh rather than hardcoded.
#
#   sh cpp/build.sh                  configure (once) and build cpp/build
#   sh cpp/build.sh --prefix <path>  build against this deps prefix and remember
#                                    it in cpp/deps.txt - relative to cpp/ when
#                                    the prefix lives in the repository
#   sh cpp/build.sh --reconfigure    discard cpp/build and configure from scratch
#   sh cpp/build.sh --install        also cmake --install into cpp/dist
#   sh cpp/build.sh --tests          also run the test suite
#   sh cpp/build.sh --clean          delete the build trees and stop
#
# An existing cpp/build whose cache was configured for a different source
# directory (a moved or renamed folder) is detected and reconfigured instead of
# letting cmake refuse it.
set -e

CPP=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
BUILD=$CPP/build
ASAN_BUILD=$CPP/tests/build-asan
JOBS=$(nproc 2>/dev/null || echo 4)

# The executable name follows kAppName in src/appinfo.h, exactly like CMake's.
APP=$(sed -n 's/^[^A-Za-z]*kAppName[^"]*"\([^"]*\)".*/\1/p' "$CPP/src/appinfo.h" | head -1)
APP=$(printf '%s' "$APP" | tr 'ABCDEFGHIJKLMNOPQRSTUVWXYZ' 'abcdefghijklmnopqrstuvwxyz')
[ -n "$APP" ] || APP=zvuk

RECONFIGURE=0
INSTALL=0
TESTS=0
CLEAN=0
PREFIX=${WF_DEPS_PREFIX:-}

# Record the dependency prefix for cpp/deps.sh, and print it as an absolute path
# for cmake to use.  A relative --prefix is resolved from the current directory
# first, then from cpp/ (so "cpp/deps" and "deps" both work).  A prefix inside
# the repository is recorded relative to cpp/ - "deps" for cpp/deps - so renaming
# or moving this checkout does not invalidate what was written.
record_prefix() {
    path=$1
    if [ ! -d "$path" ] && [ -d "$CPP/$path" ]; then
        path=$CPP/$path
    fi
    if [ -d "$path" ]; then
        path=$(CDPATH= cd -- "$path" && pwd)
    fi
    case "$path" in
        "$CPP"/*) printf '%s\n' "${path#"$CPP"/}" > "$CPP/deps.txt" ;;
        *) printf '%s\n' "$path" > "$CPP/deps.txt" ;;
    esac
    printf '%s\n' "$path"
}

while [ $# -gt 0 ]; do
    case "$1" in
        --prefix)
            shift
            [ $# -gt 0 ] || { echo "build.sh: --prefix needs a path" >&2; exit 2; }
            PREFIX=$(record_prefix "$1")
            ;;
        --prefix=*)
            PREFIX=$(record_prefix "${1#--prefix=}")
            ;;
        --reconfigure) RECONFIGURE=1 ;;
        --install) INSTALL=1 ;;
        --tests) TESTS=1 ;;
        --clean) CLEAN=1 ;;
        -h | --help) sed -n '2,20p' "$0"; exit 0 ;;
        *) echo "usage: $0 [--prefix <path>] [--reconfigure] [--install] [--tests] [--clean]" >&2; exit 2 ;;
    esac
    shift
done

if [ "$CLEAN" = 1 ]; then
    rm -rf "$BUILD" "$ASAN_BUILD" "$CPP/tests/bin"
    echo "build.sh: removed $BUILD, $ASAN_BUILD, $CPP/tests/bin"
    exit 0
fi

# A cache from another source directory cannot be reused: cmake rejects it with
# "does not match the source used to generate", so start over instead.
for dir in "$BUILD" "$ASAN_BUILD"; do
    cache=$dir/CMakeCache.txt
    [ -f "$cache" ] || continue
    home=$(sed -n 's/^CMAKE_HOME_DIRECTORY:INTERNAL=\(.*\)$/\1/p' "$cache")
    if [ -n "$home" ] && [ "$home" != "$CPP" ]; then
        echo "build.sh: $dir was configured for $home - reconfiguring for $CPP" >&2
        rm -rf "$dir"
    fi
done

if [ "$RECONFIGURE" = 1 ] && [ -d "$BUILD" ]; then
    rm -rf "$BUILD"
fi

if [ ! -f "$BUILD/CMakeCache.txt" ]; then
    [ -n "$PREFIX" ] || PREFIX=$(sh "$CPP/deps.sh")
    if [ -n "$PREFIX" ]; then
        echo "configuring against the deps prefix $PREFIX"
        cmake -S "$CPP" -B "$BUILD" -DCMAKE_BUILD_TYPE=Release -DWF_DEPS_PREFIX="$PREFIX" >/dev/null
    else
        echo "configuring against the system SDL2 / SDL2_ttf packages (the stretcher is vendored)"
        cmake -S "$CPP" -B "$BUILD" -DCMAKE_BUILD_TYPE=Release >/dev/null
    fi
fi

cmake --build "$BUILD" -j"$JOBS" >/dev/null
echo "built $BUILD/$APP"
if [ -d "$BUILD/lib" ]; then
    echo "libraries copied to $BUILD/lib (the runpath looks there first, through \$ORIGIN/lib)"
fi

if [ "$INSTALL" = 1 ]; then
    cmake --install "$BUILD" --prefix "$CPP/dist" >/dev/null
    echo "installed $CPP/dist/bin/$APP with $CPP/dist/lib"
fi

if [ "$TESTS" = 1 ]; then
    sh "$CPP/tests/run.sh"
fi
