#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# SPDX-FileCopyrightText: 2026 Ivan Arsic
# Build and package the Windows version of Zvuk: a mingw-w64 cross build on this
# machine, producing
#
#   cpp/dist/zvuk-<version>-win64.zip
#
# which is a folder holding zvuk.exe, the three DLLs it imports, the licence
# texts, and a README.  Same sources, same cpp/CMakeLists.txt as the Linux build:
# what differs is the toolchain (cpp/toolchain-mingw.cmake), where SDL2 comes from
# (downloaded, below) and the packaging (a zip rather than an AppImage).
#
#   sh cpp/winbuild.sh                fetch the SDL2 archives if needed, configure,
#                                     build, smoke-test with wine, write the zip
#   sh cpp/winbuild.sh --reconfigure  discard cpp/build-win first
#   sh cpp/winbuild.sh --clean        delete cpp/build-win and cpp/dist-win, stop
#   sh cpp/winbuild.sh --no-download  fail instead of downloading an SDL archive
#
# Environment:
#   OUT_DIR=<dir>   where the zip lands (default cpp/dist)
#   VERIFY=0        skip the wine smoke tests and the import-list check
#   WINE=<path>     wine to test with (default: "wine" on $PATH; the tests are
#                   skipped when there is no wine, because they need none of the
#                   build to be complete)
#   NO_DOWNLOAD=1   same as --no-download
#
# What the dependency step downloads.  A Windows build cannot use this machine's
# SDL2, and building SDL2 from source here would not be the SDL2 a Windows user
# runs either.  So the two official SDL mingw development archives are fetched,
# their sha256 checked against the pins below, and unpacked into cpp/windeps
# (gitignored, like cpp/tools/).  The DLLs in those archives are the ones the zip
# redistributes, which is also why their licence texts are copied into it.
#
# Requirements: mingw-w64 (x86_64-w64-mingw32-g++), cmake, zip, sha256sum, curl.
set -eu

CPP=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$CPP/.." && pwd)
BUILD=$CPP/build-win
DIST=$CPP/dist-win
DEPS=$CPP/windeps
OUT_DIR=${OUT_DIR:-$CPP/dist}
JOBS=$(nproc 2>/dev/null || echo 4)
VERIFY=${VERIFY:-1}
WINE=${WINE:-wine}
# The wine prefix holds the drive_c tree that the settings gate reads back, so it
# has to be the same prefix wine itself uses.
WINEPREFIX=${WINEPREFIX:-$HOME/.wine}
export WINEPREFIX
NO_DOWNLOAD=${NO_DOWNLOAD:-0}
TRIPLET=x86_64-w64-mingw32

SDL_VERSION=2.32.10
SDL_TTF_VERSION=2.24.0
SDL_ARCHIVE=SDL2-devel-$SDL_VERSION-mingw.tar.gz
SDL_TTF_ARCHIVE=SDL2_ttf-devel-$SDL_TTF_VERSION-mingw.tar.gz
SDL_URL=https://github.com/libsdl-org/SDL/releases/download/release-$SDL_VERSION/$SDL_ARCHIVE
SDL_TTF_URL=https://github.com/libsdl-org/SDL_ttf/releases/download/release-$SDL_TTF_VERSION/$SDL_TTF_ARCHIVE
# Pinned against the files those two release pages serve.  A download that does
# not hash to the pin is a different artifact and stops the build.
SDL_SHA256=83a5d74012311edc3c0d40ea6faecbe57ad692aa033fa5dc273cc937e3938ff2
SDL_TTF_SHA256=3a09e0a967ad53eca3ff2701de4d0df3369c0368739a1088a78d9d74908ef2c3

# The names, read the same way cpp/CMakeLists.txt reads them.
APP=$(sed -n 's/.*kAppName[^"]*"\([^"]*\)".*/\1/p' "$CPP/src/appinfo.h" | head -1)
APP=$(printf '%s' "$APP" | tr '[:upper:]' '[:lower:]')
[ -n "$APP" ] || APP=zvuk
APP_VERSION=$(sed -n 's/.*kAppVersion[^"]*"\([^"]*\)".*/\1/p' "$CPP/src/appinfo.h")
if [ -z "$APP_VERSION" ]; then
    echo "could not read kAppVersion from $CPP/src/appinfo.h" >&2
    exit 1
fi
VERSION=${VERSION:-}
if [ -z "$VERSION" ]; then
    VERSION=$(git -C "$CPP" describe --always --dirty 2>/dev/null || echo "v$APP_VERSION")
fi
if [ "$VERSION" != "v$APP_VERSION" ]; then
    echo "note: this build is named $VERSION, the window will print 'Zvuk v$APP_VERSION'"
fi

RECONFIGURE=0
CLEAN=0
while [ $# -gt 0 ]; do
    case "$1" in
        --reconfigure) RECONFIGURE=1 ;;
        --clean) CLEAN=1 ;;
        --no-download) NO_DOWNLOAD=1 ;;
        -h | --help) sed -n '2,35p' "$0"; exit 0 ;;
        *) echo "usage: $0 [--reconfigure] [--clean] [--no-download]" >&2; exit 2 ;;
    esac
    shift
done

# remove_tree <dir>.  This checkout is on NFS, where a plain rm can fail once on
# a directory whose entries are still being flushed by the server.
remove_tree() {
    if rm -rf "$1" 2>/dev/null; then
        return 0
    fi
    sleep 1
    rm -rf "$1"
}

if [ "$CLEAN" = 1 ]; then
    remove_tree "$BUILD"
    remove_tree "$DIST"
    echo "winbuild.sh: removed $BUILD and $DIST (cpp/windeps kept: it is the download cache)"
    exit 0
fi

# A build tree is only reused when this script configured it.  The stamp records
# the source directory and the toolchain file, so a tree left behind by a
# hand-run cmake - or by a Linux build in the same folder - is discarded instead
# of quietly producing a Linux binary named zvuk.exe.  cpp/build-win is the tree
# mingw writes into; the Linux build uses cpp/build.
stamp=$BUILD/.winbuild
stamp_want=$CPP:$CPP/toolchain-mingw.cmake
reuse=0
if [ -f "$BUILD/CMakeCache.txt" ] && [ -f "$stamp" ] && [ "$(cat "$stamp")" = "$stamp_want" ]; then
    reuse=1
fi
if [ "$RECONFIGURE" = 1 ] || [ "$reuse" = 0 ]; then
    if [ -d "$BUILD" ]; then
        remove_tree "$BUILD"
    fi
fi

# ------------------------------------------------- 1. the Windows SDL2 pair
get_archive() {  # get_archive <file name> <url> <sha256>
    name=$1
    url=$2
    want=$3
    tarball=$DEPS/$name
    if [ -f "$tarball" ]; then
        have=$(sha256sum "$tarball" | cut -d' ' -f1)
        if [ "$have" != "$want" ]; then
            echo "winbuild.sh: $tarball hashes to $have, expected $want" >&2
            echo "  delete it and re-run to fetch the pinned archive again" >&2
            exit 1
        fi
        return 0
    fi
    if [ "$NO_DOWNLOAD" = 1 ]; then
        echo "winbuild.sh: $tarball is missing and downloading is disabled" >&2
        exit 1
    fi
    mkdir -p "$DEPS"
    echo "fetching $url"
    curl -fL --retry 3 -o "$tarball" "$url"
    have=$(sha256sum "$tarball" | cut -d' ' -f1)
    if [ "$have" != "$want" ]; then
        echo "winbuild.sh: downloaded $name hashes to $have, expected $want" >&2
        echo "  the release artifact changed: check $url before updating the pin" >&2
        rm -f "$tarball"
        exit 1
    fi
}

fetch_tree() {  # fetch_tree <archive file name> <url> <sha256> <top-level folder>
    get_archive "$1" "$2" "$3"
    tree=$DEPS/$4
    if [ ! -d "$tree/$TRIPLET/lib" ]; then
        echo "unpacking $4 into $DEPS"
        tar xzf "$DEPS/$1" -C "$DEPS"
    fi
}

fetch_tree "$SDL_ARCHIVE" "$SDL_URL" "$SDL_SHA256" "SDL2-$SDL_VERSION"
fetch_tree "$SDL_TTF_ARCHIVE" "$SDL_TTF_URL" "$SDL_TTF_SHA256" "SDL2_ttf-$SDL_TTF_VERSION"

SDL_TREE=$DEPS/SDL2-$SDL_VERSION/$TRIPLET
SDL_TTF_TREE=$DEPS/SDL2_ttf-$SDL_TTF_VERSION/$TRIPLET
for f in "$SDL_TREE/include/SDL2/SDL.h" "$SDL_TREE/lib/libSDL2.dll.a" \
         "$SDL_TREE/bin/SDL2.dll" "$SDL_TTF_TREE/include/SDL2/SDL_ttf.h" \
         "$SDL_TTF_TREE/lib/libSDL2_ttf.dll.a" "$SDL_TTF_TREE/bin/SDL2_ttf.dll"; do
    [ -f "$f" ] || { echo "winbuild.sh: missing $f" >&2; exit 1; }
done

# ---------------------------------------------------------- 2. configure, build
# The four SDL2 variables are handed in explicitly: cpp/CMakeLists.txt asks cmake
# to find them, and a cross build must not reach for the host's copies.  The
# runtime DLLs themselves are found from these paths by CMake (see
# zvuk_runtime_dll there) and copied next to zvuk.exe.
if [ ! -f "$BUILD/CMakeCache.txt" ]; then
    echo "configuring the Windows cross build ($BUILD)"
    cmake -S "$CPP" -B "$BUILD" >/dev/null \
        -DCMAKE_BUILD_TYPE=Release \
        -DCMAKE_TOOLCHAIN_FILE="$CPP/toolchain-mingw.cmake" \
        -DSDL2_INCLUDE_DIR="$SDL_TREE/include/SDL2" \
        -DSDL2_LIBRARY="$SDL_TREE/lib/libSDL2.dll.a" \
        -DSDL2_TTF_INCLUDE_DIR="$SDL_TTF_TREE/include/SDL2" \
        -DSDL2_TTF_LIBRARY="$SDL_TTF_TREE/lib/libSDL2_ttf.dll.a"
    printf '%s' "$stamp_want" >"$stamp"
fi

cmake --build "$BUILD" -j"$JOBS" >/dev/null
echo "built $BUILD/$APP.exe"

# -------------------------------------------------------------- 3. install tree
remove_tree "$DIST"
cmake --install "$BUILD" --prefix "$DIST" >/dev/null
BIN_DIR=$DIST/bin
[ -f "$BIN_DIR/$APP.exe" ] || { echo "winbuild.sh: $BIN_DIR/$APP.exe missing" >&2; exit 1; }

# Everything the executable imports, which is what has to travel with it: a PE
# image has no runpath, so Windows looks in the executable's own folder first.
dll_needs() {  # dll_needs <file>
    x86_64-w64-mingw32-objdump -p "$1" 2>/dev/null | sed -n 's/.*DLL Name: \(.*\)/\1/p'
}
if [ "$VERIFY" = 1 ]; then
    imports=$(dll_needs "$BIN_DIR/$APP.exe" | sort -u)
    for dll in SDL2.dll SDL2_ttf.dll bungee.dll COMDLG32.dll; do
        printf '%s\n' "$imports" | grep -qi "^$dll$" || {
            echo "winbuild.sh: $APP.exe does not import $dll" >&2; exit 1; }
    done
    # The mingw runtime DLLs would mean a zip that launches with "libwinpthread-1
    #.dll not found" on a clean machine: the toolchain links them statically.
    for dll in libgcc_s-1.dll libstdc++-6.dll libwinpthread-1.dll SDL2_image.dll zlib1.dll; do
        if printf '%s\n' "$imports" | grep -qi "^$dll$"; then
            echo "winbuild.sh: $APP.exe imports $dll, which the zip does not ship" >&2
            exit 1
        fi
    done
    echo "imports: $(printf '%s ' $imports)"
fi

# -------------------------------------------------------- 4. smoke test (wine)
# Wine stands in for Windows here: it loads the same PE image and the same DLLs
# through the same import mechanism.  It says the bundle is complete and the
# program runs; it does not say anything about a real machine's audio driver,
# which is what cpp/README.md says as well.
# The gate runs from GATE_DIR, which is where zvuk.exe, the DLLs and test.wav are
# put together: a relative file name on the command line belongs to the working
# directory, and under wine that is the directory wine was started in, not the
# directory of the executable.  The dump paths are relative for the same reason -
# wine hands a Windows program the text as typed, so a /mnt/... path would not be
# a path Windows understands.
win_gate_in() {  # win_gate_in <directory> <label> <expected exit> <args...>
    dir=$1
    label=$2
    want=$3
    shift 3
    out=$dir/gate.log
    if (cd "$dir" && SDL_VIDEODRIVER=dummy WINEDEBUG=-all "$WINE" "$APP.exe" "$@" >"$out" 2>&1); then
        got=0
    else
        got=$?
    fi
    if [ "$got" != "$want" ]; then
        echo "winbuild.sh: $label failed (wine exit $got, expected $want)" >&2
        sed 's/^/    /' "$out" >&2
        exit 1
    fi
    echo "  $label ok"
}
win_gate() {  # win_gate <label> <expected exit> <args...>
    win_gate_in "$GATE_DIR" "$@"
}

if [ "$VERIFY" = 1 ]; then
    if command -v "$WINE" >/dev/null 2>&1 || [ -x "$WINE" ]; then
        GATE_DIR=$BUILD/winetest
        remove_tree "$GATE_DIR"
        mkdir -p "$GATE_DIR"
        # Everything the gate needs sits in one directory, so the exe finds its
        # DLLs (Windows looks in its own directory first) and the relative file
        # names on the command line resolve.
        cp "$BIN_DIR/$APP.exe" "$BIN_DIR/"*.dll "$GATE_DIR/"
        # A real file to decode, from the test audio the suite uses.
        cp "$CPP/tests/data/test.wav" "$GATE_DIR/"

        echo "smoke-testing under wine"
        # 1. the DLLs resolve, the decoder runs, the window opens and closes.
        win_gate "launch with test.wav" 0 test.wav --no-audio --autoexit 2
        grep -q 'loaded:' "$GATE_DIR/gate.log" || {
            echo "winbuild.sh: launch gate printed no 'loaded:' line" >&2
            exit 1; }
        grep -q '6\.00 s' "$GATE_DIR/gate.log" || {
            echo "winbuild.sh: test.wav did not decode to 6.00 s" >&2; exit 1; }

        # 2. the three overlay frames, which is what proves the fonts opened and
        #    the layout drew: a frame that failed to render is not a real bitmap.
        win_gate "draw frame" 0 test.wav --no-audio --autoexit 1 --dump-frame frame.bmp
        win_gate "draw help overlay" 0 test.wav --no-audio --autoexit 1 --dump-help help.bmp
        win_gate "draw settings overlay" 0 test.wav --no-audio --autoexit 1 \
            --dump-settings settings.bmp
        # The tools band as the shipped executable draws it, with a file loaded and
        # with none: the second one is the band's inert shape - START and Get song BPM
        # both asking for nothing.
        win_gate "draw tools band" 0 test.wav --no-audio --autoexit 1 --show-tools \
            --dump-frame tools.bmp
        # The band over an empty window.  GATE_DIR holds a test.wav on purpose, and a
        # launch with no argument reads a test.wav sitting in its own folder, so this one
        # runs from a sibling folder holding the exe, its DLLs and no audio at all.
        remove_tree "$GATE_DIR/empty"
        mkdir -p "$GATE_DIR/empty"
        cp "$BIN_DIR/$APP.exe" "$BIN_DIR/"*.dll "$GATE_DIR/empty/"
        win_gate_in "$GATE_DIR/empty" "draw tools band with no file" 0 \
            --no-audio --autoexit 1 --show-tools --dump-frame tools-empty.bmp
        cmp -s "$GATE_DIR/tools.bmp" "$GATE_DIR/empty/tools-empty.bmp" && {
            echo "winbuild.sh: the band over a file and the band over an empty window are" >&2
            echo "             the same picture, which means the file made no difference" >&2
            exit 1; }
        for f in frame.bmp help.bmp settings.bmp tools.bmp empty/tools-empty.bmp; do
            f=$GATE_DIR/$f
            [ -f "$f" ] || { echo "winbuild.sh: $f was not written" >&2; exit 1; }
            # 640x360 and 1000x640 frames of 32-bit pixels are far larger than this.
            [ "$(wc -c < "$f")" -gt 100000 ] || {
                echo "winbuild.sh: $f is too small to be a drawn frame" >&2; exit 1; }
        done

        # 3. the settings file, at the path Settings::default_path() picks on
        #    Windows (%APPDATA%\zvuk\settings.json), written and then read back.
        roaming=$("$WINE" cmd /c 'echo %APPDATA%' 2>/dev/null | tr -d '\r')
        case "$roaming" in
            "") echo "winbuild.sh: wine reported no %APPDATA%" >&2; exit 1 ;;
        esac
        # The same file seen from this side: drive_c is the C: drive of the wine
        # prefix, so %APPDATA%\zvuk\settings.json lives under it.
        settings_win=$roaming/zvuk/settings.json
        settings_unix=$WINEPREFIX/drive_c$(printf '%s' "$roaming" |
            sed 's|^[A-Za-z]:||; s|\\|/|g')/zvuk/settings.json
        rm -f "$settings_unix"
        win_gate "settings written to %APPDATA%" 0 test.wav --no-audio --autoexit 1
        [ -f "$settings_unix" ] || {
            echo "winbuild.sh: expected $settings_unix (i.e. $settings_win)" >&2
            exit 1; }
        grep -q '"skip_step_sec"' "$settings_unix" || {
            echo "winbuild.sh: $settings_unix has no skip_step_sec" >&2; exit 1; }
        grep -q '"metro_bpm"' "$settings_unix" || {
            echo "winbuild.sh: $settings_unix has no metro_bpm" >&2; exit 1; }
        # A second run reads that file and writes it again; last_dir is only in it
        # if the run read it back out of the file (it comes from the opened file).
        win_gate "settings read back" 0 test.wav --no-audio --autoexit 1
        grep -q '"last_dir"' "$settings_unix" || {
            echo "winbuild.sh: the second run did not keep last_dir from the first" >&2
            exit 1; }
    else
        echo "no wine found: skipping the smoke test (the build and the zip are unaffected)"
    fi
fi

# ------------------------------------------------------------- 5. the zip
STAGE_NAME=$APP-$VERSION-win64
STAGE=$DIST/$STAGE_NAME
remove_tree "$STAGE"
mkdir -p "$STAGE/notices"

# What makes the program run.
cp "$BIN_DIR/$APP.exe" "$STAGE/"
for dll in SDL2.dll SDL2_ttf.dll bungee.dll; do
    cp "$BIN_DIR/$dll" "$STAGE/"
done

# What makes it redistributable: Zvuk's own licence, the third-party notices the
# bundled libraries require, and the licences of the two SDL DLLs.
copy_notice() {  # copy_notice <source> <name in notices/>
    [ -f "$1" ] || { echo "winbuild.sh: missing $1" >&2; exit 1; }
    cp "$1" "$STAGE/notices/$2"
}
cp "$ROOT/LICENSE" "$STAGE/LICENSE.txt"
copy_notice "$ROOT/THIRD_PARTY.md" THIRD_PARTY.md
copy_notice "$CPP/vendor/bungee/LICENSE.txt" bungee-MPL-2.0.txt
copy_notice "$CPP/vendor/bungee/NOTICE.txt" bungee-NOTICE.txt
copy_notice "$DEPS/SDL2-$SDL_VERSION/LICENSE.txt" SDL2-zlib.txt
copy_notice "$DEPS/SDL2_ttf-$SDL_TTF_VERSION/LICENSE.txt" SDL2_ttf-zlib.txt

cat > "$STAGE/README.txt" <<EOF
Zvuk $APP_VERSION for Windows 64-bit
===================================

Zvuk is a waveform tempo/pitch player: it shows the waveform of an audio file and
plays it at a different speed, a different pitch, or both, in real time.
Copyright (c) 2026 Ivan Arsic, GPL-2.0-or-later: the source is available, see
LICENSE.txt and the notices/ folder, which holds THIRD_PARTY.md (what this app
links and why) together with the licences of the libraries this folder
redistributes.

Run it
------

    zvuk.exe <audio file>

or start zvuk.exe alone and press Load.  .wav and .mp3 are the formats the
decoder reads; the open dialog offers those two and "All files".  Everything this
executable needs is in this folder: SDL2.dll, SDL2_ttf.dll and bungee.dll are
loaded from here, and nothing has to be installed.

Settings
--------

Speed and pitch are remembered per file in

    %APPDATA%\\zvuk\\settings.json

which is C:\\Users\\<your name>\\AppData\\Roaming\\zvuk\\settings.json.  It also
holds the window size and position, the last folder Load started in, and the
settings panel (press S): three ON/OFF rows - save speed, save pitch, remember
window - and four numbers: speed step, practice step, practice maximum and "skip
step (sec)".  Practice step is one row used two ways: a percent a repetition for a
song, so many BPM a bar for the metronome's click.  Skip step is how many whole
seconds the left and right arrow keys move the playhead, 1 to 60, 1 by default.  A
number written by hand into that file is clamped to the range the [+] and [-]
buttons allow.

Tools: the metronome
--------------------

Tab replaces the waveform with a tools panel one third of the window wide: a tempo
(BPM, 30 to 250), one row under it saying how high a practising click is allowed to
climb (BPM practice cap, 30 to 250), the number of beats in a bar (1 to 13, the
first beat of each bar is accented), a Tap tempo button, START, and Get song BPM
beside it.  Tempo and beats each also have half and double boxes under them: drag a
bar or type in its box, either one sets the other, and all three numbers are kept in
the settings file above as metro_bpm, metro_cap_bpm and metro_beats.  With the panel
open the + and - keys move the tempo instead of the speed: 1 BPM plain, 5 with Ctrl,
10 with Ctrl+Shift.

The metronome makes its own click and runs even with no file loaded.  A click and a
song are never audible together: Tab pauses a playing song on the way into the panel
and stops the click on the way back, so neither band is ever sounding under the
other, and START hands the sound card to the metronome, stopping taking it back with
the song still paused where it was.  With the tools panel open Space is the START
button's key - it runs the click, and presses again stops it - so Space is not what
carries the song on: Tab back to the waveform and Space there does.
Tab, Load, and closing the window stop the click too.

With practice on (P, or the Practice button) the click walks a tempo of its own: the
tempo START runs at is the first bar, every bar that finishes adds the Practice step
as so many BPM, and it holds at the BPM practice cap row - or at 250 BPM, this
metronome's fastest tempo, whichever is lower.  That row is drawn dim while practice
is off, but it can be edited either way, and a tempo above the cap still plays: the
cap stops the ladder, not the click.  STOP puts back the tempo the run started at, so
a climb never changes what is saved, and naming
a tempo while it walks - typing one, dragging its bar or tapping tempo - restarts the
ladder from there.  Get song BPM is what sets that starting tempo from a song.

Get song BPM
------------

The button to the right of START (B is its key), dim while no file is loaded.  It
reads a tempo out of the loaded waveform and writes it into the BPM row and into the
BPM practice cap row - whether or not practice is on, so the ladder it starts has
somewhere to stop - saying what it found under the panel - "Song suggests 127.9 BPM,
was 100" - and leaving the tempo where it was when it finds no beat at all ("no beat
found").  It only sets those two numbers: it never starts the click, and never touches
the file.

It reads the loop when both loop points are set, otherwise the song from where it
starts, for at most a minute.  What it looks for is where
the loudness of the waveform suddenly rises, band by band, and which steady grid of
beats - between 30 and 250 BPM - explains the most of those rises with the fewest
spare beats.  A steady pattern cannot tell a beat apart from its half or its double,
so when both explain the striking equally well it takes the one nearer the tempo the
BPM row already holds, and names the other in the message when it is a serious rival.
Speech, ambient recordings and drones have no such grid: they get "no beat found".

Keyboard
--------

Space                      play / pause; with the tools panel open it is the
                           START button instead - it runs and stops the click
Left / Right arrow         skip back / forward by the "skip step (sec)" setting
+ / -                      speed up / down (Ctrl for pitch, Ctrl+Shift fine).
                           With the tools panel open these keys belong to the
                           click instead: tempo 1 BPM plain, 5 with Ctrl, 10 with
                           Ctrl+Shift
Up / Down arrow            the same three steps, on the arrow keys instead (and the
                           same tempo steps over the tools panel)
0                          speed 1.00x, pitch 0
R                          reset: to the loop-in point if one is set, else to the start
L                          load another file
P                          practice mode: a song speeds up a percent a repetition,
                           the click so many BPM a bar
I / O                      loop in / out, K or Backspace clears them
PageUp / PageDown          window size, mouse wheel zooms the timeline
Tab                        swap the waveform for the tools panel (the metronome),
                           and back again - a playing song pauses on the way in, the
                           click stops on the way back
B                          with the tools panel open: Get song BPM - the tempo of the
                           loaded waveform into the BPM row and the BPM practice cap
                           row
F1                         help list
S                          settings panel (the only way to reach "remember window")
X button (top-right)       quit, the same as the window's own close button
Esc                        cancels a half-typed number in a settings or tools box,
                           or closes the settings panel

Press F1 in the window for the whole list with the current numbers.

Built for x86_64 Windows 10 and later.  zvuk.exe is a console-subsystem program, so
double-clicking it opens a console window next to the audio window: that window shows
the file it loaded and any error, and closing it closes the program.  Starting it from
cmd or PowerShell keeps both in one place.
EOF

mkdir -p "$OUT_DIR"
OUT_FILE=$OUT_DIR/$STAGE_NAME.zip
if command -v zip >/dev/null 2>&1; then
    rm -f "$OUT_FILE"
    (CDPATH= cd -- "$DIST" && zip -qrX "$OUT_FILE" "$STAGE_NAME")
else
    echo "winbuild.sh: zip is not installed" >&2
    exit 1
fi

echo "packaged $OUT_FILE"
unzip -l "$OUT_FILE" | sed -n '2,$p' | sed 's/^/  /'
