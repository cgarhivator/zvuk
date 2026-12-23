#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# SPDX-FileCopyrightText: 2026 Ivan Arsic
# Shared compile/link flags for the test harnesses, which link the application's
# objects by hand instead of through CMake.
#
# Source it with CPP set to the cpp/ directory:
#
#     . "$CPP/tests/flags.sh"
#     g++ $INC test.cpp $LIBS -o test
#
# It sets:
#   PREFIX  the dependency prefix in use, empty when system packages are used
#   INC     -I flags (cpp/src, cpp/vendor, the SDL2 headers)
#   LIBS    -L/-l flags (SDL2, SDL2_ttf, the vendored bungee, pthread)
#   SDL     just the SDL libraries, for harnesses that need only those
#
# The prefix comes from cpp/deps.sh (environment, cpp/deps.txt, or an existing
# cmake cache), so no script here names a machine-specific path.
#
# POSIX sh, no bash features.

: "${CPP:?tests/flags.sh needs CPP set to the cpp directory}"

PREFIX=$(sh "$CPP/deps.sh")

if [ -n "$PREFIX" ] && [ -d "$PREFIX" ]; then
    INC="-I$CPP/src -I$CPP/vendor -I$PREFIX/usr/include"
    for dir in "$PREFIX"/usr/include/*; do
        [ -d "$dir" ] && INC="$INC -I$dir"
    done
    LIBS=
    for dir in "$PREFIX"/usr/lib/*; do
        [ -d "$dir" ] && LIBS="$LIBS -L$dir -Wl,-rpath,$dir"
    done
else
    INC="-I$CPP/src -I$CPP/vendor $(pkg-config --cflags sdl2 SDL2_ttf 2>/dev/null)"
    LIBS=$(pkg-config --libs sdl2 SDL2_ttf 2>/dev/null)
fi

SDL="-lSDL2 -lSDL2_ttf"
# The stretcher is the vendored Bungee SDK: the headers sit in cpp/vendor/bungee,
# the prebuilt shared object in cpp/vendor/lib.  The rpath is what lets a harness
# in tests/bin find it without LD_LIBRARY_PATH.
BUNGEE="-I$CPP/vendor/bungee"
LIBS="$LIBS $SDL -L$CPP/vendor/lib -Wl,-rpath,$CPP/vendor/lib -lbungee -lpthread -ldl -lm"
INC="$INC $BUNGEE"
