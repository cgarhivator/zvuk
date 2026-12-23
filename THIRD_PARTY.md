<!-- SPDX-License-Identifier: GPL-2.0-or-later -->
<!-- SPDX-FileCopyrightText: 2026 Ivan Arsic -->

# Third-party components

Zvuk is copyright (c) 2026 Ivan Arsic and licensed under the
GNU General Public License, version 2 or any later version
(see `LICENSE`).  That is a choice by the copyright holder rather than a
consequence of what Zvuk links: its time-stretching engine, the Bungee Library,
is MPL-2.0, a licence designed to combine with GPL code.  How the two fit
together is spelled out under "Why the whole program is GPL" below.

Everything Zvuk links at build time, and the licence each one carries:

| Component | Used for | Licence |
| --- | --- | --- |
| [Bungee](https://bungee.parabolaresearch.com/) | time stretching and pitch shifting (`cpp/src/stretcher.cpp`) | MPL-2.0, © Parabola Research Limited |
| pffft | statically inside `libbungee.so` and `bungee.dll` | FFTPACK (BSD-style), © Julien Pommier |
| [Eigen](https://eigen.tuxfamily.org/) | statically inside `libbungee.so` and `bungee.dll` | MPL-2.0 (LGPL-3.0-or-later in older releases) |
| [SDL2](https://www.libsdl.org/) | window, renderer and events (its own audio subsystem is not used: the output device is miniaudio's) | zlib licence |
| [SDL2_ttf](https://github.com/libsdl-org/SDL_ttf) | on-screen text | zlib licence |
| libsamplerate | resampling, pulled in by SDL2 (Linux build only) | BSD-2-clause |
| FreeType, HarfBuzz | the font rendering behind SDL2_ttf: their own shared libraries on Linux, compiled into `SDL2_ttf.dll` on Windows | FTL (BSD-like), MIT |
| [miniaudio](https://miniaud.io/) | opening the output device and driving the audio callback, both for the player (`cpp/src/player.cpp`) and for the metronome (`cpp/src/metronome.cpp`) | public domain or MIT-0, at the user's option |
| [minimp3](https://github.com/lieff/minimp3) + `minimp3_ex.h` | MP3 decoding (`cpp/src/decoder.cpp`) | public domain (CC0) |
| [dr_wav](https://github.com/mackron/dr_libs) | WAV decoding (`cpp/src/decoder.cpp`) | public domain or MIT-0, at the user's option |

libsamplerate is listed because SDL2 needs it, not because the stretcher does:
`libbungee.so` itself needs only `libstdc++`, `libm`, `libgcc_s` and `libc`, so it
adds no shared library of its own beyond the one Zvuk ships.

## The vendored stretcher

    cpp/vendor/bungee/bungee/Bungee.h     unmodified SDK header      (MPL-2.0)
    cpp/vendor/bungee/bungee/Modes.h      unmodified SDK header      (MPL-2.0)
    cpp/vendor/bungee/bungee/Stream.h     unmodified SDK header      (MPL-2.0)
    cpp/vendor/bungee/LICENSE.txt          the MPL-2.0 text, verbatim
    cpp/vendor/bungee/NOTICE.txt           provenance, and the notices owed to
                                           pffft and Eigen
    cpp/vendor/bungee/VERSION.txt          which SDK release they came from
    cpp/vendor/lib/libbungee.so            unmodified prebuilt library from that
                                           release's linux-x86_64 build  (MPL-2.0)
    cpp/vendor/win/bungee.lib              unmodified import library from the same
                                           release's windows-x86_64 build  (MPL-2.0)
    cpp/vendor/win/bungee.dll              unmodified prebuilt DLL from that build
                                           (MPL-2.0)

Each header opens with `Copyright (C) 2020-2026 Parabola Research Limited` and
`SPDX-License-Identifier: MPL-2.0` exactly as upstream wrote them, and none of
these files carries a Zvuk SPDX header.  `NOTICE.txt` states where the binaries
came from, links the upstream source for them, and reproduces the pffft notice,
whose licence requires that when a binary is redistributed.

`miniaudio.h`, `minimp3.h`, `minimp3_ex.h` and `dr_wav.h` live in `cpp/vendor/`
as unmodified copies, and the four headers carry their own notices at the end of
each file.  They are deliberately left out of this repository's SPDX headers, so
their provenance stays exactly as upstream wrote it.

## What the Windows build redistributes

`cpp/winbuild.sh` produces a folder rather than an AppImage, and the binaries in it
are these:

    zvuk.exe          Zvuk itself, built by x86_64-w64-mingw32-g++ with
                      -static -static-libgcc -static-libstdc++
    bungee.dll        cpp/vendor/win/bungee.dll, unmodified              (MPL-2.0)
    SDL2.dll          SDL2 2.32.10, from SDL's own mingw development build (zlib)
    SDL2_ttf.dll      SDL2_ttf 2.24.0, from SDL's own mingw build        (zlib)
    notices/          the MPL-2.0 text, Bungee's NOTICE.txt, the two SDL licences

The two SDL binaries are the ones SDL itself publishes for mingw
(`SDL2-devel-2.32.10-mingw.tar.gz` and `SDL2_ttf-devel-2.24.0-mingw.tar.gz`), which
`winbuild.sh` downloads and checks against a sha256 pinned in the script before using,
and copies into the zip unmodified; the licence text in `notices/` is the `LICENSE.txt`
inside each of those tarballs.  `SDL2.dll` and `SDL2_ttf.dll` import only system DLLs -
FreeType and HarfBuzz are compiled into `SDL2_ttf.dll`, and `libsamplerate` is not
involved on Windows - so the zip needs no mingw runtime DLLs either: the C++ runtime is
already inside `zvuk.exe`.

Statically linking `libstdc++` and `libgcc` is what the GCC Runtime Library Exception
permits: it grants the right to distribute the code those runtime libraries put into a
compiled program without that program falling under GPL-3, which is why a static
`zvuk.exe` stays GPL-2.0-or-later like the rest of Zvuk.

## Test audio

The seven files under `cpp/tests/data/` are synthesised tones, not recordings:
whole-second durations, exact sample rates, zero DC offset, and `stereo_lr.wav`
is a 440 Hz tone on one channel and a 1310 Hz tone on the other.  They bring no
third-party rights into the repository, and they exist so that anyone can run
`sh cpp/tests/run.sh` on a fresh clone.

## The icon

`cpp/appimage/icon.png`, `cpp/appimage/icons/` and `cpp/src/appicon.cpp` are the
same artwork - the 256x256 RGBA PNG the author drew for this app - copied, scaled
and generated by `cpp/make_icons.sh` (see `cpp/README.md`).  It is original work by
the copyright holder of Zvuk and carries the same GPL-2.0-or-later licence as the
code, so it adds no third-party component and nothing new is linked to display it:
the window icon is a byte array, and the desktop icon is a PNG the desktop reads.

## Why the whole program is GPL

The copyright holder of Zvuk licenses Zvuk GPL-2.0-or-later, and nothing Zvuk
links stands in the way of that.  MPL-2.0 is weak copyleft: it keeps its own
Covered Software open - the three Bungee headers and Bungee's own code inside
`libbungee.so` stay MPL-2.0, with their notices, and stay available in source at
https://github.com/bungee-audio-stretch/bungee - while placing no restriction on
the files it is merely combined with.  Its Section 2.3, "Additional Permissions",
additionally lets a recipient be offered the right to use Covered Software under a
Secondary License, and names GPL-2.0 or any later version as one.  Zvuk offers
exactly that, so distributing Zvuk as a whole (an AppImage or the Windows zip counts)
conveys the combined work under GPL-2.0-or-later: source available, notices preserved,
no further restrictions added.  The Bungee files may equally be taken out of Zvuk and
used under MPL-2.0 on their own terms; nothing here relicenses them.

`cpp/CMakeLists.txt` makes the vendored Bungee a hard build requirement, and
`cpp/src/stretcher.cpp` is the only speed and pitch engine the app has, so the
combination above is what every Zvuk build ships.

## Not shipped, not linked

Nothing else is redistributed inside the AppImage.  `libc`, `libstdc++`,
`libX11`, `libasound`, `libpulse` and the `libfreetype`/`libharfbuzz` that
`libSDL2_ttf` asks for are left to the machine running the file
(see `cpp/appimage.sh`); they arrive through the distribution's own SDL2 and
system libraries, not through Zvuk.

The Windows zip is the same arrangement: the system DLLs `zvuk.exe` imports -
`kernel32.dll` and `msvcrt.dll` (through `bungee.dll` too), `comdlg32.dll` for the open
dialog, and what `SDL2.dll` needs of `user32`, `winmm` and the rest - are part of
Windows, and the fonts it looks for are part of Windows.  Nothing outside the four
binaries listed above leaves this repository.
