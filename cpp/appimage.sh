#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# SPDX-FileCopyrightText: 2026 Ivan Arsic
# Build a single-file, distributable AppImage of the app:
#
#   sh cpp/appimage.sh                 # cpp/dist/zvuk-<version>-x86_64.AppImage
#
# Everything is relative to this script's own directory, so it works from any
# checkout location (same idea as cpp/build.sh and cpp/deps.sh).
#
# What it does:
#   1. brings cpp/build up to date and installs into a staging AppDir:
#      appdir/usr/bin/<app> + appdir/usr/lib/*.so
#      The installed binary's RUNPATH is $ORIGIN/../lib, which is exactly this
#      layout, so the bundled libraries are found inside the image with no
#      patching and no absolute paths.
#   2. adds the pieces an AppImage needs around it: AppRun, <app>.desktop, the
#      icon PNGs in every hicolor size, metainfo, and the licence texts in
#      usr/share/licenses/<app>/ (the image conveys GPL code and redistributes
#      third-party libraries, so it must ship their licences too).  The icons are
#      committed as PNGs of each size, by
#      cpp/make_icons.sh, so this script only copies them and needs no image
#      tooling of its own.
#   3. runs appimagetool, which squashes the AppDir into one self-mounting file.
#   4. extracts the result and runs the app headless out of it, to prove the
#      bundle is complete.
#
# Bundling scope: the libraries that come from WF_DEPS_PREFIX (SDL2, SDL2_ttf,
# and what they need: libsamplerate) plus the vendored stretcher library, which
# CMake stages into build/lib so the install step picks it up.  Libraries only
# the distribution has - libc, libstdc++, libX11, libasound, libpulse - are left
# to the target machine, like every other SDL2 AppImage does.  The result
# therefore runs on the same family of distros it was built on (see README,
# "Distribution").
#
# Environment:
#   VERSION=<v>     embedded in the file name and X-AppImage-Version.  The default
#                   is git describe --always --dirty: an annotated tag when the
#                   commit being built has one (zvuk-v0.2-x86_64.AppImage), else
#                   the short commit hash, plus -dirty for an untidy tree.  Either
#                   way it is compared with kAppVersion in src/appinfo.h - what the
#                   window prints - and a mismatch is reported.
#   OUT_DIR=<dir>   where the .AppImage lands (default cpp/dist)
#   APPDIR=<dir>    staging AppDir (default cpp/appdir)
#   APPIMAGETOOL=<path>  an appimagetool to use instead of cpp/tools/appimagetool
#   ARCH=<arch>     defaults to x86_64
#   VERIFY=0        skip the extract-and-run smoke test
#
# appimagetool is not in the repository (cpp/tools/ is gitignored).  If it is
# missing this script downloads the static build from the AppImage project's
# releases into cpp/tools/ once; set APPIMAGETOOL=/usr/bin/appimagetool to use a
# distro package instead, or NO_DOWNLOAD=1 to refuse downloading.
set -eu

CPP=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$CPP/.." && pwd)
TEMPLATE_DIR=$CPP/appimage
BUILD=${BUILD:-$CPP/build}
APPDIR=${APPDIR:-$CPP/appdir}
OUT_DIR=${OUT_DIR:-$CPP/dist}
TOOLS_DIR=$CPP/tools
ARCH=${ARCH:-x86_64}
VERIFY=${VERIFY:-1}
NO_DOWNLOAD=${NO_DOWNLOAD:-0}

if [ ! -d "$TEMPLATE_DIR" ]; then
    echo "missing $TEMPLATE_DIR (the AppDir templates)" >&2
    exit 1
fi

# The app name, read the same way cpp/CMakeLists.txt reads it.
APP_NAME=$(sed -n 's/.*kAppName[^"]*"\([^"]*\)".*/\1/p' "$CPP/src/appinfo.h")
if [ -z "$APP_NAME" ]; then
    echo "could not read kAppName from $CPP/src/appinfo.h" >&2
    exit 1
fi
APP_SLUG=$(printf '%s' "$APP_NAME" | tr '[:upper:]' '[:lower:]')
APP_BIN=$APP_SLUG

# The version the window prints, from the same header.  Builds are named after
# git describe, so an untagged tree gets a name the window will not agree with;
# say so out loud rather than let the two drift apart silently.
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
    echo "note: this build is named $VERSION, the window will print '$APP_NAME v$APP_VERSION'"
fi

VERSIONED_NAME=$APP_SLUG-$VERSION-$ARCH.AppImage
OUT_FILE=$OUT_DIR/$VERSIONED_NAME

fill_template() {
    # fill_template <template> <output>
    sed -e "s|@APP_NAME@|$APP_NAME|g" \
        -e "s|@APP_SLUG@|$APP_SLUG|g" \
        -e "s|@VERSION@|$VERSION|g" \
        "$1" > "$2"
}

# ---------------------------------------------------------------- 1. the build
# Always build.  cmake is incremental, so an up to date tree costs nothing, and
# building only when the binary is absent would let a release ship a binary that
# predates the sources it is named after (a version bump included).
if [ -f "$BUILD/CMakeCache.txt" ]; then
    cmake --build "$BUILD" -j"$(nproc 2>/dev/null || echo 4)" >/dev/null
else
    echo "no configured build in $BUILD; configuring and building"
    sh "$CPP/build.sh"
fi

echo "staging $APPDIR"
rm -rf "$APPDIR"
cmake --install "$BUILD" --prefix "$APPDIR/usr"

if [ ! -x "$APPDIR/usr/bin/$APP_BIN" ]; then
    echo "install produced no usr/bin/$APP_BIN" >&2
    exit 1
fi

# ------------------------------------------------- 2. the AppImage surroundings
fill_template "$TEMPLATE_DIR/AppRun.in" "$APPDIR/AppRun"
chmod 755 "$APPDIR/AppRun"

fill_template "$TEMPLATE_DIR/app.desktop.in" "$APPDIR/$APP_SLUG.desktop"

# The icon: committed PNGs, one per size, which cpp/make_icons.sh derives from the
# artwork in design/.  Staging them is copying files, nothing more:
#
#   .DirIcon             the icon an AppImage shows for the file itself
#   <slug>.png           a bitmap next to the desktop file, which some tools look for
#   hicolor/<n>x<n>/apps the icons a desktop environment picks once the image is
#                        integrated - they must be named after the app for the
#                        Icon=<slug> line above to find them.
ICON=$TEMPLATE_DIR/icon.png
if [ ! -f "$ICON" ] || [ ! -d "$TEMPLATE_DIR/icons" ]; then
    echo "missing $ICON or $TEMPLATE_DIR/icons" >&2
    echo "regenerate them from the artwork:  sh cpp/make_icons.sh" >&2
    exit 1
fi
cp "$ICON" "$APPDIR/.DirIcon"
cp "$ICON" "$APPDIR/$APP_SLUG.png"
for size in 16 24 32 48 64 128 256; do
    src=$TEMPLATE_DIR/icons/$size.png
    if [ ! -f "$src" ]; then
        echo "missing $src; sh cpp/make_icons.sh writes all seven sizes" >&2
        exit 1
    fi
    dir=$APPDIR/usr/share/icons/hicolor/${size}x${size}/apps
    mkdir -p "$dir"
    cp "$src" "$dir/$APP_SLUG.png"
done

if [ -f "$TEMPLATE_DIR/app.appdata.xml.in" ]; then
    mkdir -p "$APPDIR/usr/share/metainfo"
    fill_template "$TEMPLATE_DIR/app.appdata.xml.in" \
        "$APPDIR/usr/share/metainfo/$APP_SLUG.appdata.xml"
fi

# The licences travel with the binary.  This is not decoration: an AppImage that
# conveys GPL-2.0-or-later code without the licence text would be a conveyance
# without terms, the vendored Bungee library is MPL-2.0 Covered Software whose
# licence must reach the recipient with it, and the notices pffft (statically
# inside libbungee.so) and libsamplerate (which SDL2 pulls in) require are notices
# to reproduce in the materials shipped with a binary.  usr/share/licenses/<slug>/
# is where distros and users look for them.
LICENSE_DIR=$APPDIR/usr/share/licenses/$APP_SLUG
copy_licence() {  # <file, relative to the repository root>  <name inside the licence dir>
    if [ ! -f "$ROOT/$1" ]; then
        echo "missing $ROOT/$1 - the AppImage cannot be built without the licence" >&2
        exit 1
    fi
    mkdir -p "$LICENSE_DIR/$(dirname "$2")"
    cp "$ROOT/$1" "$LICENSE_DIR/$2"
}
copy_licence LICENSE LICENSE
copy_licence THIRD_PARTY.md THIRD_PARTY.md
copy_licence cpp/vendor/bungee/LICENSE.txt bungee/MPL-2.0.txt
copy_licence cpp/vendor/bungee/NOTICE.txt bungee/NOTICE.txt

# -n: skip appimagetool's AppStream check.  It runs appstreamcli and treats
# every warning as a failure, and the metainfo above is deliberately minimal -
# there is no domain to build a reverse-DNS component id from and no homepage
# URL to point at.  The file is packaged either way, and integration tools read
# it.  Give app.appdata.xml.in an rDNS <id>, a <url type="homepage"> and a
# <releases> entry and set APPCHECK=1 to have it validated instead.
APPSTREAM_ARG=-n
if [ "${APPCHECK:-0}" = 1 ]; then
    APPSTREAM_ARG=""
fi

chmod -R a+rX "$APPDIR"
chmod 755 "$APPDIR/AppRun"

# --------------------------------------------------------- 3. squash it into one
find_tool() {
    if [ -n "${APPIMAGETOOL:-}" ]; then
        printf '%s' "$APPIMAGETOOL"
        return
    fi
    if [ -x "$TOOLS_DIR/appimagetool" ]; then
        printf '%s' "$TOOLS_DIR/appimagetool"
        return
    fi
    found=$(command -v appimagetool || true)
    if [ -n "$found" ]; then
        printf '%s' "$found"
        return
    fi
    if [ "$NO_DOWNLOAD" = 1 ]; then
        return 1
    fi
    echo "appimagetool not found; downloading the static build into $TOOLS_DIR" >&2
    mkdir -p "$TOOLS_DIR"
    url=https://github.com/AppImage/appimagetool/releases/download/continuous/appimagetool-$ARCH.AppImage
    if command -v curl >/dev/null 2>&1; then
        curl -sSL -o "$TOOLS_DIR/appimagetool-$ARCH.AppImage" "$url"
    elif command -v wget >/dev/null 2>&1; then
        wget -q -O "$TOOLS_DIR/appimagetool-$ARCH.AppImage" "$url"
    else
        return 1
    fi
    chmod 755 "$TOOLS_DIR/appimagetool-$ARCH.AppImage"
    ( cd "$TOOLS_DIR" && rm -rf squashfs-root && \
      "./appimagetool-$ARCH.AppImage" --appimage-extract >/dev/null )
    mv "$TOOLS_DIR/squashfs-root/usr/bin/appimagetool" "$TOOLS_DIR/appimagetool"
    # mksquashfs too: appimagetool needs one, and the bundled copy travels with
    # the download instead of depending on the host having squashfs-tools.
    if [ -x "$TOOLS_DIR/squashfs-root/usr/bin/mksquashfs" ]; then
        mv "$TOOLS_DIR/squashfs-root/usr/bin/mksquashfs" "$TOOLS_DIR/mksquashfs"
    fi
    rm -rf "$TOOLS_DIR/squashfs-root"
    printf '%s' "$TOOLS_DIR/appimagetool"
}

TOOL=$(find_tool) || {
    echo "no appimagetool available.  Install it (apt install appimagetool), or" >&2
    echo "point APPIMAGETOOL at one, or unset NO_DOWNLOAD so this script can" >&2
    echo "fetch the static build from github.com/AppImage/appimagetool." >&2
    exit 1
}

mkdir -p "$OUT_DIR"
echo "packing $OUT_FILE"
# PATH is extended so the downloaded mksquashfs (if any) is the one used.
PATH=$TOOLS_DIR:$PATH ARCH=$ARCH "$TOOL" -v $APPSTREAM_ARG "$APPDIR" "$OUT_FILE"

chmod a+rX "$OUT_FILE"

# ------------------------------------------------------ 4. prove the bundle runs
if [ "$VERIFY" = 1 ]; then
    probe=$CPP/tests/data/test.wav
    if [ ! -f "$probe" ]; then
        echo "note: no $probe to smoke-test with; skipping the run check" >&2
    # The dummy drivers keep the check headless on a machine that has a screen
    # (no window pops up) and working on one that has neither screen nor sound.
    elif SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy \
         APPIMAGE_EXTRACT_AND_RUN=1 "$OUT_FILE" "$probe" --no-audio --autoexit 1; then
        echo "smoke test passed (the AppImage ran itself)"
    else
        # No FUSE on this machine: fall back to unpacking the image and running
        # the AppRun out of the unpacked tree, which is the same file layout.
        echo "extract-and-run failed; unpacking and running AppRun instead" >&2
        tmp=$(mktemp -d "${TMPDIR:-/tmp}/zvuk-appimage-XXXXXX")
        trap 'rm -rf "$tmp"' EXIT INT TERM
        ( cd "$tmp" && "$OUT_FILE" --appimage-extract >/dev/null )
        SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy \
            "$tmp/squashfs-root/AppRun" "$probe" --no-audio --autoexit 1
        echo "smoke test passed (unpacked AppRun)"
    fi
fi

printf '%s (%s bytes)\n' "$OUT_FILE" "$(wc -c < "$OUT_FILE" | tr -d ' ')"
