#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# SPDX-FileCopyrightText: 2026 Ivan Arsic
# Regenerate every committed icon asset from the artwork:
#
#   sh cpp/make_icons.sh                       # reads design/icon.png
#   sh cpp/make_icons.sh design/other.png      # or any PNG you point at
#
# The artwork itself lives in design/, which .gitignore keeps out of the repo on
# purpose.  What the build and the AppImage use is what this script writes here:
#
#   appimage/icon.png            the artwork, plus a text chunk naming the licence
#   appimage/icons/<size>.png    16 24 32 48 64 128 256, the hicolor sizes
#   src/appicon.h/.cpp           64x64 raw RGBA pixels, for SDL_SetWindowIcon
#
# Committing every size is what keeps cpp/appimage.sh free of image tooling: that
# script copies files and never renders or rescales anything.  Only *this* script
# needs ImageMagick and python3, and only when the artwork changes.
#
# Re-running it on unchanged artwork rewrites byte-identical files, so git shows a
# change only when the artwork changed.  Running it on appimage/icon.png instead of
# the artwork produces the same thing: feeding a generated file back in does not
# stack another licence chunk or a second rescale.
set -eu

CPP=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(dirname "$CPP")
SRC=${1:-$ROOT/design/icon.png}

if [ ! -f "$SRC" ]; then
    echo "no artwork at $SRC" >&2
    echo "design/ is gitignored on purpose, so a plain checkout has none; point at" >&2
    echo "the PNG you want to use:  sh cpp/make_icons.sh path/to/icon.png" >&2
    exit 1
fi

if command -v magick >/dev/null 2>&1; then
    IMG=magick
elif command -v convert >/dev/null 2>&1; then
    IMG=convert
else
    echo "regenerating the icons needs ImageMagick (magick or convert)" >&2
    exit 1
fi
if ! command -v python3 >/dev/null 2>&1; then
    echo "regenerating the icons needs python3 to write src/appicon.cpp" >&2
    exit 1
fi

ICON_DIR=$CPP/appimage
SIZE_DIR=$ICON_DIR/icons
SIZES="16 24 32 48 64 128 256"
WINDOW_ICON=64  # what src/appicon.cpp holds
mkdir -p "$ICON_DIR" "$CPP/src"  # the two places this script writes into
TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT INT TERM

# ---------------------------------------------------------------- 1. the artwork
# Copied unchanged: the file the AppImage and .DirIcon use is the artwork itself,
# and a byte-for-byte copy is what makes it checkable against design/icon.png with
# cmp.  The licence text is stamped on at step 3, along with the same text for the
# scaled sizes.
cp "$SRC" "$ICON_DIR/icon.png"

# ------------------------------------------------------------ 2. icon sizes
# Lanczos, so the 256 px artwork comes down to 16 px without mushing, the ">" flag
# so nothing is ever enlarged (if the artwork were smaller than a slot, that slot
# would stay the artwork's own size instead of gaining invented pixels), and
# png:color-type=6 so every size stays an RGBA image: ImageMagick happily turns a
# simple 16 px icon into a palette PNG, and a palette is a worse deal for an icon
# that uses partial transparency.  -strip first, so whatever text or timestamps the
# input carries stays out of the output and each size is written the same way every
# time.
mkdir -p "$SIZE_DIR"
for size in $SIZES; do
    $IMG "$ICON_DIR/icon.png" -strip -filter Lanczos -resize "${size}x${size}>" \
        -define png:color-type=6 "$SIZE_DIR/$size.png"
done

# ------------------------------------------------------------ 3. the licence text
# A PNG has no comment lines the way a source file has, so every icon the app ships
# gets a tEXt chunk naming the SPDX licence.  Chunk lengths cover the data only -
# not the four type bytes, not the CRC - so inserting one after IHDR leaves the rest
# of the file, including the image data, untouched.  Any licence chunk or timestamp
# the file already had is dropped on the way, which is what keeps this script
# idempotent: no stacked chunks, no byte diff from a run that changed nothing.
python3 - "$ICON_DIR/icon.png" "$SIZE_DIR"/*.png <<'PY'
import struct, sys, zlib

text = (b'SPDX-License-Identifier: GPL-2.0-or-later\n'
        b'SPDX-FileCopyrightText: 2026 Ivan Arsic')
body = b'Comment\x00' + text
licence = struct.pack('>I', len(body)) + b'tEXt' + body + \
          struct.pack('>I', zlib.crc32(b'tEXt' + body))

for path in sys.argv[1:]:
    data = open(path, 'rb').read()
    if data[:8] != b'\x89PNG\r\n\x1a\n' or data[12:16] != b'IHDR':
        raise SystemExit('%s is not a PNG this can stamp a licence on' % path)
    out, i = data[:8], 8
    while i < len(data):
        (length,) = struct.unpack('>I', data[i:i + 4])
        kind, end = data[i + 4:i + 8], i + 12 + length
        keep = kind != b'tIME'
        if kind == b'tEXt' and data[i + 8:i + 15] == b'Comment':
            keep = False  # this script already stamped this file
        if keep:
            out += data[i:end]
        if kind == b'IHDR':
            out += licence
        i = end
    open(path, 'wb').write(out)
PY

# ------------------------------------------------------------ 4. window icon
# SDL_SetWindowIcon() wants an SDL_Surface and nothing in this project decodes a
# PNG, so the pixels ship as C data: no image library, no runtime file lookup, and
# the icon is there even when the app runs out of a read-only AppImage.
#
# The bytes come out of icons/$WINDOW_ICON.png rather than being rescaled a second
# time, so src/appicon.cpp and the committed PNG are the same pixels by construction
# (64 is one of the sizes above).
$IMG "$SIZE_DIR/$WINDOW_ICON.png" -depth 8 -strip RGBA:"$TMP/window_icon.bin"

python3 - "$SIZE_DIR/$WINDOW_ICON.png" "$TMP/window_icon.bin" "$CPP/src/appicon.h" \
    "$CPP/src/appicon.cpp" <<'PY'
import os, sys

png_path, bin_path, header_path, source_path = sys.argv[1:5]
png = open(png_path, 'rb').read()
if png[:8] != b'\x89PNG\r\n\x1a\n' or png[12:16] != b'IHDR':
    raise SystemExit('%s is not a PNG this can read the size of' % png_path)
# IHDR data starts at offset 16: four bytes of width, four of height.
width = int.from_bytes(png[16:20], 'big')
height = int.from_bytes(png[20:24], 'big')
raw = open(bin_path, 'rb').read()
if len(raw) != width * height * 4:
    raise SystemExit('%s is not %dx%d RGBA pixels' % (bin_path, width, height))

banner = ('// SPDX-License-Identifier: GPL-2.0-or-later\n'
          '// SPDX-FileCopyrightText: 2026 Ivan Arsic\n'
          '//\n'
          '// Generated by cpp/make_icons.sh from the artwork in design/: the app\n'
          '// icon as raw RGBA pixels, %dx%d, identical to cpp/appimage/icons/%s.\n'
          '// Do not hand-edit it: change the artwork and run "sh cpp/make_icons.sh".\n'
          % (width, height, os.path.basename(png_path)))

open(header_path, 'w').write(banner + '''#pragma once

extern const int kAppIconWidth;
extern const int kAppIconHeight;
extern const unsigned char kAppIconRGBA[];
''')

rows = []
for y in range(height):
    line = raw[y * width * 4:(y + 1) * width * 4]
    for x in range(0, width * 4, 16):
        rows.append('    ' + ', '.join('0x%02x' % b for b in line[x:x + 16]) + ',')

open(source_path, 'w').write(banner + '''#include "appicon.h"

const int kAppIconWidth = %d;
const int kAppIconHeight = %d;

// Rows top to bottom, each pixel R, G, B, A; sixteen values to a line, which is
// four pixels.  Ui::set_window_icon() wraps this in an SDL_Surface.
const unsigned char kAppIconRGBA[kAppIconWidth * kAppIconHeight * 4] = {
''' % (width, height) + '\n'.join(rows) + '\n};\n')
PY

echo "wrote $ICON_DIR/icon.png, $SIZE_DIR ($SIZES px) and $CPP/src/appicon.{h,cpp}"
echo "next: sh cpp/appimage.sh picks these up; commit them with any artwork change."
