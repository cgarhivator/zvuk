<!-- SPDX-License-Identifier: GPL-2.0-or-later -->
<!-- SPDX-FileCopyrightText: 2026 Ivan Arsic -->

# Third-party components

Zvuk is copyright (c) 2026 Ivan Arsic and licensed under the
GNU General Public License, version 2 or any later version
(see `LICENSE`).  That is not only a choice: the time-stretching engine Zvuk
links, the Rubber Band Library, is itself GPL-2.0-or-later, and a program that
links GPL code may only be distributed under GPL terms that the GPL permits.
Rubber Band's licence page is https://www.breakfastquay.com/rubberband/license.html
if you want to read the conditions in its own words.

Everything Zvuk links at build time, and the licence each one carries:

| Component | Used for | Licence |
| --- | --- | --- |
| [Rubber Band](https://www.breakfastquay.com/rubberband/) | time stretching and pitch shifting (`cpp/src/stretcher.cpp`) | GPL-2.0-or-later, © Particular Programs Ltd |
| [FFTW3](https://www.fftw.org/) | pulled in by Rubber Band | GPL-2.0-or-later |
| [libsamplerate](https://github.com/libsndfile/libsamplerate) | resampling inside Rubber Band | BSD-2-clause |
| [SDL2](https://www.libsdl.org/) | window, audio output, events | zlib licence |
| [SDL2_ttf](https://github.com/libsdl-org/SDL_ttf) | on-screen text | zlib licence |
| FreeType, HarfBuzz, fontconfig | pulled in by SDL2_ttf | FTL (BSD-like), MIT, MIT |
| [miniaudio](https://miniaud.io/) | opening the output device and driving the audio callback (`cpp/src/player.cpp`) | public domain or MIT-0, at the user's option |
| [minimp3](https://github.com/lieff/minimp3) + `minimp3_ex.h` | MP3 decoding (`cpp/src/decoder.cpp`) | public domain (CC0) |
| [dr_wav](https://github.com/mackron/dr_libs) | WAV decoding (`cpp/src/decoder.cpp`) | public domain or MIT-0, at the user's option |

`miniaudio.h`, `minimp3.h`, `minimp3_ex.h` and `dr_wav.h` live in `cpp/vendor/`
as unmodified copies, and the four headers carry their own notices at the end of
each file.  They are deliberately left out of this repository's SPDX headers, so
their provenance stays exactly as upstream wrote it.

## Test audio

The seven files under `cpp/tests/data/` are synthesised tones, not recordings:
whole-second durations, exact sample rates, zero DC offset, and `stereo_lr.wav`
is a 440 Hz tone on one channel and a 1310 Hz tone on the other.  They bring no
third-party rights into the repository, and they exist so that anyone can run
`sh cpp/tests/run.sh` on a fresh clone.

## Why the whole program is GPL

`cpp/CMakeLists.txt` makes Rubber Band a hard build requirement, and
`cpp/src/stretcher.cpp` is the only speed and pitch engine the app has.  Linking
against a GPL library - statically or dynamically - makes the result a combined
work covered by that GPL, so distributing Zvuk (an AppImage counts) conveys the
whole program under GPL-2.0-or-later: source available, notices preserved, no
further restrictions added.

The GPL-2.0 "or later" clause is what makes that combination legal in both
directions: Rubber Band offers GPL-2.0-or-later, and this program offers the
same, so either version may be used for the combined work.

## Not shipped, not linked

Nothing else is redistributed inside the AppImage.  `libc`, `libstdc++`,
`libX11`, `libasound` and `libpulse` are left to the machine running the file
(see `cpp/appimage.sh`); they arrive through the distribution's own SDL2 and
system libraries, not through Zvuk.
