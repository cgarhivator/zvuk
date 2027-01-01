#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# SPDX-FileCopyrightText: 2026 Ivan Arsic
# "Where are the SDL2 / SDL2_ttf development files?"
#
# Prints the dependency prefix to build against, or nothing at all when the
# system -dev packages should be used.  No script in this repository hardcodes a
# machine-specific path; the prefix is looked up here, in this order:
#
#   1. WF_DEPS_PREFIX in the environment.
#   2. cpp/deps.txt - one line, written by "sh cpp/build.sh --prefix <path>",
#      and deliberately not committed because it only describes this machine.
#      A prefix that lives in the repository is recorded relative to cpp/, so
#      renaming or moving the checkout keeps it valid.
#   3. cpp/deps - a prefix dropped into this checkout, used when nothing is
#      recorded, which is what makes a fresh clone build with no configuration.
#   4. the prefix an existing cpp/build or cpp/tests/build-asan cache was
#      configured with.
#
# A prefix is the layout "dpkg -x pkg.deb prefix" produces: usr/include plus
# usr/lib/<triplet>.  A recorded prefix that no longer exists is reported and
# ignored, so the build falls back to the system packages instead of failing.
#
#   sh cpp/deps.sh
set -u

CPP=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)

found=""

if [ -n "${WF_DEPS_PREFIX:-}" ]; then
    found=$WF_DEPS_PREFIX
fi

if [ -z "$found" ] && [ -f "$CPP/deps.txt" ]; then
    while IFS= read -r line; do
        case "$line" in
            '' | '#'*) continue ;;
        esac
        found=$line
        break
    done < "$CPP/deps.txt"
    # build.sh --prefix records a prefix inside the repository relative to
    # cpp/, so expand it back against this checkout
    case "$found" in
        '' | /*) : ;;
        *) found=$CPP/$found ;;
    esac
fi

if [ -z "$found" ] && [ -d "$CPP/deps/usr/include" ]; then
    found=$CPP/deps
fi

if [ -z "$found" ]; then
    for cache in "$CPP/build/CMakeCache.txt" "$CPP/tests/build-asan/CMakeCache.txt"; do
        [ -f "$cache" ] || continue
        found=$(sed -n 's/^WF_DEPS_PREFIX:[A-Za-z]*=\(.*\)$/\1/p' "$cache" | head -1)
        [ -n "$found" ] && break
    done
fi

if [ -n "$found" ] && [ ! -d "$found" ]; then
    echo "deps.sh: recorded prefix '$found' does not exist - trying system packages" >&2
    found=""
fi

[ -n "$found" ] && printf '%s\n' "$found"
exit 0
