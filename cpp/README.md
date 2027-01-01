<!-- SPDX-License-Identifier: GPL-2.0-or-later -->
<!-- SPDX-FileCopyrightText: 2026 Ivan Arsic -->

# Zvuk (C++ waveform player)

A waveform player: the whole file is drawn as a waveform, clicking it seeks, `+`
and `-` (with `Ctrl` for pitch) change speed and pitch, and **F1** lists the keys.
`.wav` and `.mp3`.  `Tab` swaps the waveform for the tools band, whose metronome runs
with no file loaded at all — see **Tools: the metronome**.

```bash
./build/zvuk /path/to/song.mp3      # .wav and .mp3
./build/zvuk                        # an empty window: load a file with L
```

Run it without a file and the window still opens - empty, waiting for the **Load**
button (the leftmost of the three buttons at the right end of the panel along the
bottom) or the `L` key, which ask the desktop's own file dialog (zenity or kdialog,
whichever is installed; on Windows, the system's own open dialog) and start it in
the folder the last file came from.  Nothing is linked for that on Linux: the dialog
is a short-lived child process, and if no such tool exists the window says so
instead of failing.
The empty window is also the one place that names the two keys which open everything
else: under the load hint it prints `Press F1 for help` and `Press TAB for tools`,
and nothing along the bottom repeats them.

**The name lives in one line.** `src/appinfo.h` defines `kAppName = "Zvuk"`: the
window title is `Zvuk - <file>`, and `CMakeLists.txt` reads that same constant to
name the executable (lower-cased, so `zvuk`). Change it, re-run cmake, and both
follow.  The same header holds `kAppVersion` and `kAppAuthor`: the window prints
them as two small lines — `Zvuk v1.0` over `Ivan Arsic` — at the right end of the
panel along the bottom, level with the first two of the readouts that begin at its
left end, so a screenshot carries both the build and the attribution.  Bump the
version in the commit you tag: `appimage.sh` reads `kAppVersion` too and says so when
the name it derives from git and the version the window prints disagree.

## Why speed/pitch changes are fast

Bungee is fed in small chunks while playback runs, not as an offline render, so a
speed or pitch change takes effect on the next chunk it analyses.  What decides
how quickly a keypress is *heard* is how much already stretched audio sits in the
output queue: audio stretched at the old speed still has to be played before the
new speed becomes audible.

| knob | value |
|---|---|
| stretched audio buffered ahead | `kDefaultMaxBufferSeconds = 0.2` (`kMaxBufferSeconds`, overridden by `WAVEFORM_BUFFER_SECONDS`) |
| frames fed to the engine per step | 512 (`kFeedChunk`) |
| engine grain | Bungee's own tuning; `ZVUK_BUNGEE_GRAIN=-1` halves its 220 ms analysis window at twice the grains |
| audio callback period | miniaudio `periodSizeInFrames = 512` (~10 ms) |

All Bungee `process()`/`available()`/`retrieve()` calls live on one *feeder*
thread. The `set_time_ratio()` / `set_pitch_scale()` calls come from the UI thread
but are serialised against that loop by a mutex (`Player::stretcher_mtx_`): a
`Bungee::Stream` is a state machine that aborts the process outright when its
calls arrive out of order, and a seek throws the stream away and builds a fresh
`Engine` plus `Stream` so the analysis starts over on the new position instead of
blending the old audio into the new one. The wait is under one 512-frame chunk, so
a new tempo still lands on the very next chunk (~12 ms of stretched audio).

A seek — a waveform click, `r`, a loop wrap, or replaying after the end — clears
the queue and bumps a counter (`Player::seek_seq_`) that the feeder stamps each
block with, so audio the feeder was mid-way through stretching for the position
just left gets dropped rather than played. A seek also clears the
"every input sample has been fed" flag: an empty queue right after a seek is not
the end of the file. (Before that, `SPACE` to replay from the end frequently
stopped instead of restarting.)

## What keeping up with a device costs

These numbers come from `tests/src/realtime.cpp`, which drains the output queue the
way miniaudio's callback does: one 512-frame period at a time, paced on a wall
clock. A period that comes back short is therefore a hole a sound card would have
played, and the CPU is what keeping up costs rather than what an unthrottled pump
costs. Two fixtures — 60 s of 22.05 kHz mono, and 44.1 kHz stereo repeated to the 40 s
a 4.00× run needs — six seconds each. The table is what five back-to-back mono runs and
two stereo runs agreed on: no single row spread more than 0.25 ms across its five repeats,
the loosest being mono 4.00× at 10.23-10.46, and a range in the table is the three engine
speeds sitting a little apart rather than the same number wobbling.

| ms of CPU per second of audio played | 22.05 kHz mono | 44.1 kHz stereo |
|---|---|---|
| 1.00× — engine idle, the raw copy | 6.8 | 8.5 |
| 1.01×, 2.00×, 4.00× — engine engaged | 10.0-10.5 | 16.1-16.6 |
| speed or pitch keys pressed every 0.2-0.3 s | 9.8-10.4 | 16.5-16.9 |
| the stretcher alone, same 512-frame contract | 1.7-1.8 | 4.2-4.4 |

Every row of that table is at unity or above: the harness takes its CPU at
1.00×, 1.01×, 2.00× and 4.00×, and the stretcher-alone row at 1.01×, 2.00× and
4.00×.  The slow half of the range is measured for tempo and not for CPU —
`ratetest`'s ladder reaches 0.49× and the press runs reach 0.50×, but there is
no sustained sub-unity run in the suite, so nothing above says what 0.25× or
0.50× costs per played second.

`cd cpp/tests && bash run.sh --all` runs both fixtures through the same harness once
each; `bin/t_real data/long22.wav` runs one alone.  Each run ends by printing the
conditions it measured under.  The first of these seven printed "measured on 32 logical
CPUs: load average 6.58 / 12.59 when the runs started, 1.85 / 9.67 when they ended, this
consumer thread last on CPU 27"; the other six printed their own, with the load average
falling run by run to 0.00 / 2.57 and the consumer thread landing on CPU 8 or CPU 9 after
the first.  Load and core placement moved across the series and the rows above did not
move with them, which is why the four rows are not equally portable.  The stretcher-alone
row is: inside the suite it printed 1.71, 1.78 and 1.77 ms at the three mono speeds and
4.21, 4.34, 4.37 at the stereo ones, and the repeat series printed 1.68-1.80 and 4.18-4.38.
The other three rows are the queue, the copies and this harness's own pacing on top of the
engine, and those move with the machine: the same binary reported 2.2 ms at 1.00× and
4.1-4.9 ms engaged once, inside a full suite.  So the stretcher row is the one to compare
engines on, and the pipeline rows are the ones to check against your own machine's load
average.

So stretching at the top of the range costs about **1% of one core** at 22.05 kHz and
**1.6%** at 44.1 kHz — 60 to 95× realtime headroom — and the stretcher alone is between
a sixth and a quarter of that. The rest is the queue and the planar-to-interleaved copies around it,
which is why the cost follows the sample rate rather than the tempo: those runs print
2.56-2.61 ms per *source* second at 4.00× (22.05 kHz) against 10.00-10.14 at 1.01×, but
the engine runs four times as many source seconds per second of listening.

Every run above ended with **zero short periods** (259 periods of 512 frames at 22.05
kHz, 517 at 44.1 kHz, not one of them short), and the sustained rate came out within
**0.17%** of the setting, 1.00× through 4.00×. `tests/src/ratetest.cpp` prints the
wider ladder — 0.49×, 1.00×, 1.21×, 1.60×, 2.50× — with every settled window within
**0.2%** of what was asked. `tests/src/latencytest.cpp` covers the feeder side: a speed
setting is taken by the feeder on its next 512-frame chunk, and a seek lands exactly on
the frame it was asked for.

A seek — a waveform click, `r`, a loop wrap, replaying after the end — becomes audible
within one device period: **23.3-23.7 ms** at 22.05 kHz, **11.9-12.1 ms** at 44.1 kHz, at
1.00×, 2.00× and 4.00× alike. The harness sees exactly one empty period after the seek, no
silent one, and real audio in the next, in every run of both fixtures, so that is the queue
the seek throws away plus the period already on its way out, not engine preroll.

A *tempo* press is a different wait, because it throws nothing away: `set_speed()` only
states a new ratio to the engine, so the audio already stretched at the old tempo plays
out first. `tests/src/realtime.cpp` measures that wait by reading the tempo of each
period at the device's pace — every queued chunk records the speed that produced it — and
it comes out to the audio already on its way, plus a device period or two:

| press | already on its way | heard after |
|---|---|---|
| from 1.00×, the 0.2 s buffer | 0.21 s | 0.22 s at 44.1 kHz, 0.23 s at 22.05 |
| from 4.00× | 0.28 s | 0.29-0.33 s |
| from 0.50× | 0.63 s | 0.64-0.65 s |

At 0.50× the wait is longer because at a slow ratio the engine holds more of its own
output internally, on top of the queue. From the period that carries the new tempo onward
the tempo stamped on each queued block reads back as the setting — 1.30, 4.00, 0.50 and
1.00 all appear as themselves — the sustained rate after the change stayed inside
0.9% of it (the harness bars that at 1%), and no period went short anywhere in the
transition: 0 holes across all five mono and two stereo runs. So the knob for press latency
is the buffer, not the engine:

Trade-off: a 0.2 s buffer is less forgiving if the machine hiccups (a brief
dropout instead of a hidden one). Raise it with an environment variable — the
latency scales with it:

```bash
WAVEFORM_BUFFER_SECONDS=0.5 ./build/zvuk song.mp3   # smoother, 0.5 s lag
WAVEFORM_BUFFER_SECONDS=2.0 ./build/zvuk song.mp3   # the old buffering that caused the lag
```

## A stretch overshoots, and what fixing that costs

The peak Bungee hands back is not the peak it was given.  `tests/src/headroom.cpp`
writes a fixture that makes this visible — 26 s of stacked sawtooth partials, quiet /
hot / quiet / hot, written at peak 0.85, which decodes to 0.891 at the -1 dBFS target
`src/decoder.cpp` normalises to — and runs it the way `tests/src/realtime.cpp` paces its
consumer, in 512-frame periods, twice per case: once with the trim switched off, once with
it on.  Both takes are compared period by period:

| stretch | untrimmed peak | trimmed peak | gain range |
|---|---|---|---|
| 0.50× | 3.66 | 0.98 | 0.27-1.00 |
| 2.00× | 1.18 | 0.90 | 0.73-1.00 |
| 4.00× | 1.10 | 0.82 | 0.71-1.00 |
| +12 st at 1.00× speed | 2.37 | 0.98 | 0.41-1.00 |
| 2.00×, stereo | 1.15 | 0.90 | 0.73-1.00 |

At 0.50× that span of the file carries 11.6 dB of crest going in and 23.8 dB coming out of
the stretcher, while its RMS moves from -12.6 dB to -12.5 dB.  The stretch did not make the
audio louder, it made it spikier, by 12 dB.  A limiter would have flattened the waveforms
that make the material what it is; a gain moves the whole thing down and leaves the crest at
22.6 dB.  That is the whole design of `Player::apply_headroom`: the stretched path is turned
down to a comfort ceiling of 0.98 — just under full scale — by a smooth gain, never clipped.

Two demands set that gain.  A *lookahead* one, from the input lying between the listener
and the feeder — what the engine has been given and not yet rendered — which is what starts
a fall while there is still time for it to land: at 0.50× the first period the trim cuts at
all is 4.25 s into the source, and the first period that would have gone over full scale, at
4.32 s, arrives already turned down to 0.46 rather than 1.00.  And a *measured* one, from the
peak that actually came back, which catches what the lookahead could not see.  The result is
slewed in dB per second (300 dB/s into a peak, 60 dB/s out of an anticipated one, 6 dB/s out
of one that was actually heard), held for 0.4 s of peaks, and glided across each block rather
than switched at its edge.  The only hard clamp is against one thing: no block may leave the
player over full scale.

What it promises, each barred by `tests/src/headroom.cpp`:

* not one sample over full scale reaches the device, at any speed or pitch: 5345 samples over
  full scale in the untrimmed 0.50× take, 0 in the trimmed one;
* the fall starts before the overshoot arrives, not after (the 4.25 s / 4.32 s pair above);
* it never makes anything louder — the gain tops out at unity — and the cut is capped at 12 dB,
  which is enough to cover any untrimmed peak up to 3.90, almost four times full scale.
  Material hotter than that gets the deepest cut allowed and no more, and the harness says so
  rather than hiding it;
* both sides of a stereo sample carry the same factor, because the gain is picked from the
  loudest channel and applied to all of them: measured 0.0000 dB apart over the 193098 samples
  that were loud on both sides in the stereo 2.00× case;
* the gain travels no faster than the slew allows in the time between the samples it is
  measured on — 0 of 116137 hot sample pairs in the mono 2.00× case.  Where it does move
  faster than that, 19 pairs in the 0.50× case, every one of them sits in a period the
  untrimmed run had already put over full scale, which is the clamp doing its job rather than
  a discontinuity;
* a stretch keeps the cut its loudest overshoot asked for.  With the comfort ceiling moved to
  -6 dB, 265 of 388 periods come out below the untrimmed peak and the level ends the run at
  0.46, which is the trim refusing to hand back headroom the material may still need;
* the trim costs no dropouts: no holes, sustained rate within 2% of the setting, and CPU per
  played second under the 30 ms bar `tests/src/headroom.cpp` sets for the whole pipeline, so
  `src/realtime.cpp`'s contract still holds;
* 1.00× with 0 st never reaches it: that audio is raw-copied out of `Player::feeder_loop`, and
  0 of 441344 mono frames and 0 of 1764352 stereo frames differ from the untrimmed run, with
  the gain never moved off 1.00.

What the trim itself costs is printed rather than argued: the two takes of a case pace on one
wall clock and hand the consumer the same number of frames, so the gap between their CPU is the
trim's own work — the block scan, the deque of input peaks, the glide.  In one run of the nine
cases that gap was 0.1 to 1.1 ms over a take in the engaged ones and 5.5 ms in the +12 st case:
0.01 to 0.28 ms per played second, against the 8.5 to 15.8 ms per played second those trimmed
takes cost in the same run.  The two unity cases came out negative (−2.3 and −3.3 ms); the trim
is not reached at all there, so that is the two runs landing on different cores rather than the
trim being free.

The trim has no switch for the user — it is always on for the stretched path.
`ZVUK_HEADROOM` exists only so the harness can run the same input untrimmed for
comparison (`raw` or `off` switches it off, a dB figure moves the comfort ceiling).

## Building

Dependencies: SDL2 + SDL2_ttf (window, drawing, text), a C++20 compiler, and
[Bungee Basic](https://github.com/bungee-audio-stretch/bungee) — vendored in
[`vendor/bungee`](vendor/bungee) as the released SDK's headers plus its prebuilt
`libbungee.so` (2.4.43; `vendor/bungee/VERSION.txt` says which one), so no
stretcher package has to be installed.  Audio decoding is vendored in
[`vendor/`](vendor) too — [miniaudio](https://github.com/mackron/miniaudio)
for output, [minimp3](https://github.com/laylATF/minimp3) and
[dr_wav](https://github.com/mackron/dr_libs) for decoding — so ffmpeg is not
needed.

With system packages (Debian/Ubuntu):

```bash
sudo apt install libsdl2-dev libsdl2-ttf-dev cmake g++
sh cpp/build.sh              # from anywhere: paths are derived from build.sh's own location
```

`cpp/build.sh` configures (once) and builds `cpp/build`, and takes
`--prefix <path>` (a local dependency prefix, see below), `--reconfigure`,
`--install`, `--tests`, `--clean`. Nothing in the repository names a machine's
absolute path: the prefix to build against is resolved by `cpp/deps.sh` from
`WF_DEPS_PREFIX` in the environment, else `cpp/deps.txt` (written by
`--prefix`, not committed, and allowed to hold a path relative to `cpp/`), else
a `cpp/deps` prefix sitting in the repository, else the prefix an existing
`cpp/build` cache was configured with. So the folder can be renamed, moved to
another machine, or built from any working directory.

Without root access, download the `.deb`s and extract them into a prefix, then
record that prefix once:

```bash
sh cpp/build.sh --prefix /path/to/prefix      # remembered in cpp/deps.txt
```

Keeping the prefix in the repository is the simpler arrangement, and it is what
this folder builds against here: extract the `.deb`s into `cpp/deps` (that is,
`cpp/deps/usr/include`, `cpp/deps/usr/lib`, ...) and nothing has to be recorded
or passed at all — `cpp/deps.sh` finds it. A prefix living in somebody's home
directory, on the other hand, makes every compile and link line in a failure
name a path nobody else can read, and the folder stops being self-contained.

The same thing by hand, if you prefer plain cmake (`-S` names the source
directory, so it works from anywhere):

```bash
cmake -S cpp -B cpp/build -DCMAKE_BUILD_TYPE=Release
cmake -S cpp -B cpp/build -DCMAKE_BUILD_TYPE=Release -DWF_DEPS_PREFIX=/path/to/prefix
cmake --build cpp/build -j"$(nproc)"
```

`WF_DEPS_PREFIX` is expected to contain `usr/include` and
`usr/lib/<triplet>` (i.e. the layout you get from `dpkg -x pkg.deb prefix`).
Every sub-directory under those is globbed rather than assumed, so any triplet
works; Debian's `SDL2/SDL_config.h` includes `<SDL2/_real_SDL_config.h>`, which
lives in `usr/include/<triplet>/SDL2`. Caveats hit while setting that up here:

- Ubuntu 26.04 splits SDL2: the actual `libSDL2-2.0.so.0` comes from the
  `libsdl2-classic` package, not `libsdl2-dev`. Both must be extracted.
- CMake deliberately links the **shared** SDL2 (`find_library(... NAMES
  libSDL2.so SDL2 ...)`) — linking `libSDL2.a` would require naming every
  transitive dep (pulse, X11, GL, …) by hand.
- SDL2 needs `libsamplerate`; the runtime package ships only
  `libsamplerate.so.0`, so a `libsamplerate.so → libsamplerate.so.0` symlink is
  required in the prefix for linking.  The vendored Bungee needs nothing beyond
  `libstdc++`, `libm`, `libgcc_s` and `libc`, so it is not part of the prefix at
  all.
- A prefix recorded in `cpp/deps.txt` that no longer exists is reported and
  ignored, and the build falls back to the system packages instead of failing.

To build the Windows binary instead of the Linux one, the cross toolchain is all that
has to be installed (`wine` is for the smoke test, not for the build):

```bash
sudo apt install mingw-w64 wine     # x86_64-w64-mingw32-g++ and wine
sh cpp/winbuild.sh
```

`winbuild.sh` downloads the Windows SDL2 pair itself, so no SDL2 packages are needed
for that build, and the sources, `CMakeLists.txt` and the test harnesses are the same
files.  What it produces and how it is checked is under **Windows** in the Distribution
section below.

## Running it (and `libSDL2_ttf-2.0.so.0: cannot open shared object file`)

If the deps prefix lives in a private home directory (`drwxrwx---`), a
*different* user on the same machine cannot read it, and a runpath pointing there
is not enough: the run dies with

```
error while loading shared libraries: libSDL2_ttf-2.0.so.0: cannot open shared object file
```

After each build, `bundle_libs.sh` copies every library that resolved inside the
deps prefix into `build/lib/`, named after their SONAME, and the binary's runpath
is `$ORIGIN/lib` first. The walk is transitive (following `DT_NEEDED` entries), so
what those libraries need is bundled too — `libsamplerate.so.0`, which SDL2 pulls
in — while `libstdc++` is copied only if it happens to live in the prefix. The
vendored Bungee lives outside the prefix, so `CMakeLists.txt` copies
`vendor/lib/libbungee.so` into `build/lib` itself, and it clears that directory
first: nothing from an earlier engine can ride into `dist/`. Each copy also gets a
runpath of `$ORIGIN`, which is what makes the copies find *each other* rather than
the system versions. So the binary is
self-contained next to its own `lib` directory and works for any user who can read
the build tree. Turn the bundling off with `-DWF_BUNDLE_LIBS=OFF`; without
`patchelf` the copies keep their own search paths and the bundle is less
self-contained (the build says so out loud).

Want a copy that survives the prefix disappearing? Install into `dist/` and move
it anywhere — the installed binary's runpath is *only* `$ORIGIN/../lib`, it
contains no path from the machine that built it:

```bash
sh cpp/build.sh --install          # cpp/dist/bin/zvuk + cpp/dist/lib/*.so
cpp/dist/bin/zvuk song.mp3
./cpp/build/zvuk song.mp3          # also fine: build/lib sits beside it
```

Only the locally-installed libraries are bundled; the rest (libc, libstdc++, X11,
ALSA/Pulse/Wayland, freetype/harfbuzz) come from the system, so the binary needs a
machine with those — that is, any normal desktop install of this distro, but not an
unrelated one.

## Distribution: one file

Two ways to hand the app to somebody else, both produced from the same install
output:

```bash
sh cpp/build.sh --install
tar -C cpp/dist -czf zvuk.tar.gz bin lib          # a folder to unpack anywhere
sh cpp/appimage.sh                                # one .AppImage file
```

`cpp/appimage.sh` builds first - an incremental `cmake --build`, so an up to date
tree costs nothing, but a tree that has changed is never packed with a binary that
predates it - then installs into a staging `cpp/appdir`, adds what an AppImage needs
around the binary (`AppRun`, `zvuk.desktop`, its icons, metainfo), and packs the
whole thing with
[appimagetool](https://github.com/AppImage/appimagetool) into a single
self-mounting executable:

```bash
git tag -a v1.0 -m "Zvuk 1.0"        # tag the commit you intend to ship
sh cpp/appimage.sh                   # cpp/dist/zvuk-v1.0-x86_64.AppImage
VERSION=1.1 sh cpp/appimage.sh       # or name it whatever you want
./cpp/dist/zvuk-v1.0-x86_64.AppImage song.mp3
```

The middle part of that name is the version, taken from `git describe --always
--dirty`: an **annotated** tag on the commit you are building (`v1.0`), otherwise
the short commit hash (`zvuk-1a67f45`), with `-dirty` appended while the tree has
uncommitted changes. A plain `git tag v0.1` is invisible to `git describe`, which
is why tagging releases with `git tag -a` is worth the two extra characters. The
last part is the architecture (`ARCH`), and the shape
`<name>-<version>-<arch>.AppImage` is the AppImage naming convention; the same
version string lands in `X-AppImage-Version` inside the desktop file, which is how
AppImageLauncher and AppImageUpdate tell a new release apart from a second copy of
the same one.  The script also compares that name with `kAppVersion` in
`src/appinfo.h` - what the window itself prints - and says so out loud when they
disagree, which is what happens while the commit being built is untagged: the file
is `zvuk-1a67f45`, the window says `Zvuk v1.0`. `appimage.sh` never deletes earlier
builds, so a superseded `.AppImage` in `cpp/dist` is yours to remove.

The layout inside the image is `usr/bin/zvuk` + `usr/lib/*.so` +
`usr/share/licenses/zvuk/` — this program's `LICENSE` and `THIRD_PARTY.md`, plus
the vendored stretcher's `bungee/MPL-2.0.txt` and `bungee/NOTICE.txt` — which is
exactly what the installed `$ORIGIN/../lib` runpath expects: the AppImage needs no
patching of the binary. `appimagetool` (and its `mksquashfs`) is not in the
repository: the script downloads the static build into the gitignored
`cpp/tools/` once, or uses `APPIMAGETOOL=/usr/bin/appimagetool` / `NO_DOWNLOAD=1`.
Finally it runs the finished image headless on `tests/data/test.wav` to prove the
bundle is complete (`VERIFY=0` skips that).

What is inside, and what is not: bundled are the prefix-provided libraries and
what they need (SDL2, SDL2_ttf, `libsamplerate`), plus the vendored
`libbungee.so`, which needs nothing beyond libc and libstdc++. Left to the
target machine, as every other SDL2 AppImage does: libc, libstdc++, X11,
ALSA/Pulse/Wayland, freetype. AppImages deliberately do not ship glibc, so the
floor is the glibc and libstdc++ this build links against — `GLIBC_2.34`,
`GLIBCXX_3.4.26` (Ubuntu 22.04 / GCC 9 and newer). Building on an older machine
lowers that floor.

Notes for whoever receives it:

- The file needs the execute bit (`chmod +x`), and running it needs FUSE; without
  it, `./zvuk-….AppImage --appimage-extract-and-run song.mp3` works instead.
- Nothing is installed and nothing is registered: no `.desktop` file is copied, no
  MIME association is made. Desktop integration is entirely opt-in and happens only
  if a *separate* tool does it — AppImageLauncher (which asks "Run once" or
  "Integrate"), an `appimaged` daemon, or the user copying the `.desktop` out of the
  image by hand. `APPIMAGELAUNCHER_DISABLE=1` opts out of the first.
- The `.desktop` file (`Exec=%k %f`, `MimeType=audio/x-wav;audio/mpeg;`) is only what
  those opt-in tools read, so `.wav`/`.mp3` can open with the app *if* the user asks
  for that. `zvuk.desktop` is also sitting in the unpacked image for anyone who wants
  to install it manually.
- The app writes exactly one file: `~/.config/zvuk/settings.json`.

### Windows

The same sources build a Windows binary, cross-compiled from Linux with
[mingw-w64](https://mingw-w64.org/):

```bash
sh cpp/winbuild.sh                   # cpp/dist/zvuk-v1.0-win64.zip
VERSION=1.1 sh cpp/winbuild.sh       # or name it whatever you want
```

`cpp/winbuild.sh` configures the same `CMakeLists.txt` with
`cpp/toolchain-mingw.cmake` (`x86_64-w64-mingw32-g++`, plus `-static
-static-libgcc -static-libstdc++`, so the C++ runtime travels inside `zvuk.exe`),
supplies the Windows SDL2 pair - it downloads the official mingw development builds of
SDL2 2.32.10 and SDL2_ttf 2.24.0 into the gitignored `cpp/windeps/`, checking each
download against a pinned sha256, and `NO_DOWNLOAD=1` uses what is already there - and
links `cpp/vendor/win/bungee.lib`, an import library for the SDK's `windows-x86_64`
`bungee.dll`. `--reconfigure` throws the build tree away and starts again, which is
what a changed toolchain file or a changed `-D…` needs; `WINE=0` skips the smoke test,
`VERIFY=0` skips the check of the finished zip.  A rebuild of the same version replaces
that version's zip and leaves the others in `cpp/dist` alone.

The zip holds one folder:

    zvuk-v1.0-win64/
        zvuk.exe               the app, with the C++ runtime inside it
        SDL2.dll               SDL2 2.32.10, from SDL's own mingw build
        SDL2_ttf.dll           SDL2_ttf 2.24.0, with freetype and harfbuzz inside it
        bungee.dll             the vendored stretcher
        README.txt LICENSE.txt
        notices/               THIRD_PARTY.md, MPL-2.0, Bungee's notice, the two SDL licences

Nothing is installed and nothing is registered: unpack it anywhere and start
`zvuk.exe`, which finds its three DLLs because Windows looks in the executable's own
directory first.  x86_64 only, like the AppImage, because the vendored stretcher is
shipped as the SDK's `windows-x86_64` build.  The app writes exactly one file,
`%APPDATA%\zvuk\settings.json`.

Two things a Windows user notices that a Linux user does not:

- **Load**, and `L`, opens the system's own open dialog (`GetOpenFileNameW`), so zenity
  and kdialog are neither used nor needed; starting the dialog in the folder the last
  file came from, and treating a cancel as "no file", work the same way.
- `zvuk.exe` is a **console-subsystem** image with a plain `main()`: it defines
  `SDL_MAIN_HANDLED` rather than linking `libSDL2main.a`, so starting it by
  double-clicking opens a console window next to the audio window, the way the Linux
  binary behaves when it is started from a terminal.  That console is where the
  `loaded: 44100 Hz, 1 channel, 6.00 s` line and the error messages appear.

What is checked here is `wine`: the three DLLs resolve, the decoder runs (`test.wav`
reports `6.00 s`), the window opens and closes, the main, help and settings overlays
and the tools band each draw a frame - the settings overlay showing the Skip row, the
band drawn both over a file and over an empty window, and the same main frame the Linux
build draws - and the settings file lands in `%APPDATA%` and reads back.
What `wine` cannot check is the audio device: the DSP is the same `bungee.dll`, but
playback here has not been measured on real Windows hardware, so the CPU figures above
belong to the Linux build.  Neither can it check the open dialog: `GetOpenFileNameW`
needs a display, and the wine here has no authorisation for the X server, so the
**Load** path is checked as far as it can be without one - `comdlg32.dll` in the
import table, the app exiting cleanly when `--open-dialog` finds no dialog to show,
and the same cancel-means-no-file behaviour the Linux picker has.

## Icon

The artwork is a 256x256 RGBA PNG.  It lives in `design/icon.png`, outside the
repository (`design/` is gitignored), and `cpp/make_icons.sh` is what copies it into
the tree so the app ships its icon without depending on a private folder:

```bash
sh cpp/make_icons.sh              # design/icon.png -> everything below
sh cpp/make_icons.sh other.png    # or build them from a file you name
```

* `appimage/icon.png` is a byte-for-byte copy of the artwork's pixels — only its
  metadata chunk is rewritten, to carry the two SPDX lines — and `appimage.sh`
  stages it as the image's `.DirIcon` and its `zvuk.png`.
* `appimage/icons/{16,24,32,48,64,128,256}.png` are the same image scaled down, and
  `appimage.sh` installs them into the matching
  `usr/share/icons/hicolor/<size>x<size>/apps/zvuk`, which is what an integrated
  AppImage reads.  They are committed instead of rasterised at packaging time, so
  `appimage.sh` needs no image tooling: it copies files or says which one is missing
  and points at `make_icons.sh`.
* `src/appicon.{h,cpp}` is the 64 px copy as a `static const unsigned char[]` of
  RGBA bytes, which `Ui::init()` wraps in a surface and hands to
  `SDL_SetWindowIcon` as soon as the window exists — the same artwork in the window
  decoration, the taskbar and window switchers.  A generated array costs one
  compiled file and keeps SDL2_image out of the dependency list; the array and
  `icons/64.png` are the same pixels by construction, because the generator
  rasterises once and writes the array out of that file.

So changing the icon is one command and one commit: the desktop entry already asks
for `Icon=zvuk`, the window icon comes from the generated array, and both show the
pixels `make_icons.sh` wrote.

## Controls

Press **F1** in the app for the in-window list.  That list is the exact behaviour,
including the details that used to differ between builds, as one scrolling column in
three groups - the window's own keys (`F1`, `Tab`, `S / Esc`, `L`) with no heading over
them, then **PLAYBACK**, **SPEED AND PITCH** and **OTHER**.  The table here is the same
behaviour in the order this document tells it, with the two mouse actions the window
leaves out - seeking with a left click, and quitting with the **X** - written down too.

| Key / mouse | Action |
|---|---|
| `Space` | Play / pause — in the tools band it is START/STOP instead: it starts the metronome, and stops it again |
| `Left click` | Seek to that position |
| `Left` / `Right` arrow | Skip back / forward by whole seconds — 1 s by default, `1`–`60` in the settings panel (**Skip step (sec)**) |
| `L` | Load a different file (the same dialog as the **Load** button) |
| `R` | Reset to the loop-in point if one is set, otherwise to the start |
| `0` / `Num 0` | Reset speed to 1.00× — with `Ctrl` held, the pitch goes back to 0 semitones too |
| `Mouse wheel` | Zoom in / out around the cursor |
| `Middle drag` | Pan the timeline |
| `+` / `-` | Speed ± one step from 1.00× — 3 percentage points by default, `1`–`10` in the settings panel (clamped to 0.25×–4.00×).  With the tools band open these keys belong to the click instead: the tempo ±1 BPM |
| `Ctrl` + `+` / `-` | Pitch ±1 semitone (clamped to ±24); in the tools band, the tempo ±5 BPM |
| `Ctrl` + `Shift` + `+` / `-` | Fine pitch, ±10 cents; in the tools band, the tempo ±10 BPM |
| `Up` / `Down` arrow | The same three steps on the arrow keys: `Up` is `+` and `Down` is `-`, so this pair is speed ± one step (or tempo ±1 BPM in the tools band), and neither arrow moves the playhead |
| `Ctrl` + `Up` / `Down` | Pitch ±1 semitone (clamped to ±24); in the tools band, the tempo ±5 BPM |
| `Ctrl` + `Shift` + `Up` / `Down` | Fine pitch, ±10 cents; in the tools band, the tempo ±10 BPM |
| `I` / `O` | Loop-in / loop-out at the playhead (plain `O`, not `Ctrl` + `O`) |
| `K` / `Backspace` | Clear loop points |
| `P` | Practice mode on / off (the same as the **Practice** button) — a song ramps by percent a repetition, the click by BPM a bar |
| `B` | **Get song BPM** (the same as that button, which is only live with the tools band open): measure the loaded song's pulse and set the metronome's tempo to it — see **Tools: the metronome** |
| `F1` | Toggle the help overlay (moved here from `H`) |
| `S` | Toggle the settings panel (per-file speed/pitch saving, remembered window) |
| `PageUp` / `PageDown` | Window scale ×1.10 / ÷1.10 |
| `Tab` | Swap the waveform band for the **tools** band (the metronome), and back again — a playing song is paused on the way in, the click stops on the way back |
| click a settings or tools number, then digits | Type a new value: `Enter` saves it, `Tab` saves it and stops there, `Backspace` deletes a digit |
| click a settings or tools row's `-` / `+` box | Move that row by one, clamped to its range |
| drag a tools bar | Set the tempo, the BPM a practice ramp stops climbing at, or the beats in a bar, from wherever the press lands |
| `Esc` | Cancel a number being typed, else close the settings panel; it no longer quits |
| the **X** in the window's top-right corner | Quit (the same as the window manager's close button) |

**Speed steps** — each `+` or `-` moves by a fixed step measured from 1.00×, not
by a percentage of whatever the speed currently is.  `Up` and `Down` are the same
keys on the arrow row: `Up` is `+`, `Down` is `-`, and `Ctrl` or `Ctrl` + `Shift`
held with them does exactly what it does with the `+` / `-` keys.  The step is the
**Speed step %** row of the settings panel (an integer from 1 to 10, 3 by default),
so with the default:

```
+ : 1.00  1.03  1.06  1.09 ... 3.94  3.97  4.00  4.00 ...
- : 1.00  0.97  0.94  0.91 ... 0.28  0.25  0.25 ...
```

So 100 `+` presses reach 4.00× from the start, and pressing `-` the same number
of times lands back on exactly 1.00× (no drift, because the value is snapped to
that grid on every press).  The grid is anchored at 1.00 with the step currently
in use: change **Speed step %** to 5 and the reachable values become 1.00, 1.05,
1.10 … (1.11 is never one of them), which is also what a **practice** ramp of the
same size walks through.

**Speed / pitch reset** — `0` (main row) or numpad `0` puts the speed back to 1.00×
from wherever the speed ladder currently is, and the `+` / `-` ladder then continues
from 1.00×; the pitch keeps whatever it was taken to, a fine tuning in cents included.
`Ctrl` + `0` is the one that clears the pitch as well, back to 0 semitones.  A reset
drops the file's stored value for what it resets — the speed for `0`, the stored pitch
too for `Ctrl` + `0` — and only where the matching save toggle is on.  The
implementation is `Player::reset_speed()` and `Player::reset_pitch()`, with
`Player::reset_speed_pitch()` being both halves at once.

**Reset semantics** — where `R` and a replay after the end land:

* `R` jumps to the loop-in point set by `I`, or to the start when none is set.
* Pressing `Space` once playback has run off the end of the file resumes at that
  same point: the loop-in point if one is set, otherwise 0.
* `K` (or `Backspace`) clears both points, so resets go back to 0 again.
* Auto-looping still needs both `I` and `O`. With only `I` set, playback stops at
  the end of the file — but the next `Space` restarts from the loop-in point.

**Arrow skips** — `Left` and `Right` move the playhead by whole seconds, the
**Skip step (sec)** row of the settings panel (an integer from 1 to 60, 1 by
default):
with the default `Right` goes forward one second and `Left` back one, and setting
the row to 5 makes the same presses move five seconds.  The number is read on
every press, so the keys always follow what the panel says.  Both ends of the file
stop the playhead instead of wrapping it, and it moves whether the player is
playing or paused: the skip is the same `Player::seek()` a waveform click uses, so
it also re-seeds the overshoot trim at the new position ("A stretch overshoots, and
what fixing that costs" above).  The view pans only when a skip lands the playhead
outside it, which drags the view with it rather than jumping to some other place.
`Up` and `Down` do **not** skip: they are the `+` / `-` keys, so no arrow key here
touches the playhead.

**Practice mode** — the **Practice** button (between **Load** and **Settings**) or
`P` turns it on, for training a passage by repeating it ever so slightly faster.
While it is on and both loop points are set, each repetition of that segment plays
a little faster than the one before it:

* the ramp starts from the speed you had just set, and every wrap adds the
  **Practice step** row (an integer from 1 to 5, 1 by default);
* it stops climbing at **Practice max %** (50–150, 100 by default), and a cap below
  the speed you started from simply holds that speed;
* the bottom-left readout counts the repetitions — `PRACTICE: rep 7` while it runs,
  `PRACTICE: -` while it does not, starting from rep 1;
* a wrap at the end of the file counts too, so with only one loop point the whole
  file ramps.  With no loop point at all the mode waits: nothing ramps until both
  points are set, and setting or clearing them restarts the ladder at rep 1.

The ramp lives in `Player` (`set_practice()`, `practice_rep()`, `manual_speed()`)
and is **transient**: the speeds it produces are never written to the per-file
settings entry even when **Save speed** is on, and the mode itself is not
remembered between runs.  `manual_speed()` is the speed you asked for — what the
next `+` or `-` continues from and what gets saved — while `speed()` is the ramped
speed actually playing, which is what the `SPEED:` line in the bottom-left readout
shows.
Pressing `+` or `-`, pressing `0`, or turning the mode off and on again restarts the
ladder from that speed; `r` and clicking the waveform leave the ladder where it is.

**The same switch practises the click** — with the tools band open, `P` or the
**Practice** button puts the metronome on a ladder of its own, using the same
**Practice step** row read a different way: not a percent per repetition but **that
many BPM per bar**.  The tempo `START` runs at is the first bar, every bar that
finishes adds the step, and the click holds there once it reaches the **BPM practice cap** row
of the tools panel (250 BPM by default, which is also this metronome's fastest tempo) —
which is why the ramp does not stop at **Practice max %**: that row caps a song's
speed, and a percentage of it means nothing to a tempo.  A tempo above the ceiling is
not dragged down by it — 200 BPM with a cap of 120 plays at 200, and the cap only says
where a climb stops.  With practice off the click simply holds the tempo it was given.
The line under **START** says which bar is playing (`Practice bar 3 at 126 BPM, Space
stops`), and where a file is open the bottom-left `PRACTICE: rep 3` counts whichever
ladder is actually running — the click's bar while the click runs, the song's
repetition otherwise.

The click's ramp lives in `Metronome` (`set_practice()`, `set_practice_ramp()`,
`set_practice_cap()`, `base_bpm()`, `practice_rep()`) and is a property of the run rather
than of the settings: `STOP` puts back the tempo the run started at, and a climb never
rewrites the saved `metro_bpm`, so the next `START` begins again from the tempo you set.
Naming a tempo while a practising click runs — typing it, dragging its bar, pressing
`+` / `-` there, or `Tap tempo` — restarts the ladder from there.  Editing **Practice
step** mid-run re-anchors the ladder on the tempo it has already reached, so it never
drops the click back down, and as with a song the bar playing now is left alone: the new
step takes over from the next bar.  Changing **BPM practice cap** mid-run is not a re-anchor: the
bar playing now finishes at the tempo it started at, and the new ceiling is what the next
bar is measured against.

## Tools: the metronome

`Tab` replaces the waveform with the **tools** band: a panel a third of the window
wide, and never narrower than the tempo's row needs to show all of itself at once,
centred in the space the waveform had.  Every number in it is drawn on the panel's own
middle line - the tempo, the practice ceiling and the meter stand in one column, one
above the other, whatever they currently read - with `half` and `double` hung on either
side of the tempo's digits rather than pushing them along, and `[-]`/`[+]` against the
panel's right edge.  Nothing else moves — the bottom panel,
the window size the settings remember and the readouts are where they were — and `Tab`
again puts the waveform back.  The settings panel and the help overlay sit *on top of*
whichever band is showing rather than being a third thing to switch between: `S` and
`F1` work the same with the tools open, and they close the same way whether the
waveform or the tools are underneath them.  What a half-typed number does with `Tab` is
the same in either band too — it finishes the number and stops there, whatever is
showing stays showing.

| control | range | what it does |
|---|---|---|
| **BPM** bar and box | 30–250 | the tempo.  Drag the bar or type in the box, either one sets the other.  With the band open, `+` / `-` / `Up` / `Down` move it too — ±1 BPM, or ±5 with `Ctrl` and ±10 with `Ctrl` + `Shift`, which are then not speed and pitch keys |
| **BPM practice cap** bar and box | 30–250 | the BPM a practising click climbs up to, one row under the tempo.  It is drawn dim while **Practice** is off, and editing it works while the click runs: the bar playing now finishes at its own tempo and the new ceiling counts from the next bar |
| **half** / **double** | 30–250 | the tempo an octave down or up, beside its own number: which of two readings a whole octave apart the click runs at is settled here (see **One beat and its subdivision are not distinguishable from onsets**, below) |
| **Tap tempo** | — | sets the tempo from the rate of the clicks instead.  It sits to the left of **START**, because its taps feed the number **START** runs at |
| **Beats in a bar** bar and box | 1–13 | the meter.  The first beat of every bar is accented |
| the beat panels | — | the meter drawn a second time, one panel per beat, the panel of the click that has just sounded being the lit one |
| **START** / **STOP** | — | runs the click, and stops it |
| **Get song BPM** | 30–250 | measures the pulse of the loaded song (or of its loop) and sets the tempo to it, and sets **BPM practice cap** to that reading too whether or not **Practice** is on, so the ladder stops at the song's own tempo and is holding it the moment practice is switched on; it names a tempo, it never starts the click |
| `B` | 30–250 | the same key as that button |
| `Space` | — | the same key as that button: it runs the click, and stops it again.  Over the waveform it is still play / pause |
| `P` / the **Practice** button | 1–5 | practises the click: every bar that finishes adds that many BPM to the tempo (see **Practice mode** above) |

A bar and its box are one value drawn twice, not two controls that have to be kept in
step: the knob, the filled part of the bar and the digits in the box are each read from
the stored value every frame.  A bar is set by a press anywhere on it — it takes the
value that position stands for, at either end included — and dragging while the button
is held follows the cursor; a press that lands between the bars is not a drag.  What is
typed into a box is clamped to the bar's range exactly as a settings row is, and all
three values are saved: the tempo as `metro_bpm`, the practice ceiling as
`metro_cap_bpm`, the meter as `metro_beats`.  None has a row in the settings panel; the
tools band is what sets them.  None prints the bounds it covers either: a bar and its
`[-]`/`[+]` go quiet at an end of a range, and a quiet **half** or **double** answers
nothing, which is what says where an end is.

How quiet a row that this run does not use looks is one number: `kRowDimPercent` at the
top of `src/ui.cpp`.  It is the percent of the panel's own face (`kPanelFace`, the colour
every panel is filled with) mixed into each of the row's live colours — label, digits,
both steppers, the filled part of the bar and its knob all go through it, so the whole
row fades as one and stays recognisably the row beside it.  The only row drawn quiet this
way is **BPM practice cap** while **Practice** is off.  `0` leaves it as lit as the rows above and
below it, `100` buries it in the panel; `77` is what it ships with.

Under these bars the meter appears again as the bar it is counted in: one panel per beat,
in beat order, the panels filling the panel's width edge to edge.  The panel whose click
just sounded is the bright one, so the light walks along the row at the tempo and returns
to the first panel at every downbeat; the first panel is green because its click sounds
different from the rest, the others are grey, and none is lit while the click is stopped.
It is the meter's only row: the bar and box above it are what set the meter, and a
click on a panel does nothing.

At the foot of the panel sit two lines: the tempo a reading found said back, and under
it the line that says what to do next ("Type, drag a bar, or press +/-, then START or
Space", or which practice bar is playing while one is).  The panel is only as wide as
the tempo's row needs, which is not always as wide as a whole sentence is long, so a
sentence that would be cut off in the middle of a word at the border is told the short
way instead - the same line with the key names the row of buttons above it already shows
left out ("Type, drag a bar, or press +/-, then START", "Space or STOP stops it").  Both
lines are centred in the panel, and where a window is too short for both it is the
reading that goes un-drawn rather than the buttons being covered by it.

**It runs with no file loaded.**  A click is synthesised, not played from the file, so
the metronome has its own output stream — `src/metronome.{h,cpp}`, 44.1 kHz stereo, its
device opened when it starts and released when it stops — and the tempo is its own
clock: 100 BPM is one click every 26460 frames, and `Metronome::render()` counts beats
from the frames it has been given rather than from wall time.  Starting it mid-run at a
new tempo re-anchors the next beat one full new period ahead, so changing BPM or the
meter while it runs does not stutter or drop a beat.

**A click and a song are never audible together.**  `Tab` into the band pauses a playing
song on the way in — paused rather than silenced, so the card is still the player's until
the click actually needs it — and `Tab` back stops the click, so neither band is ever
sounding under the other.  `START` pauses the player and hands the sound card to the
metronome (`Player::pause_output()`, which closes the player's device and makes its
`consume()` answer silence); stopping hands the card back (`resume_output()`) and leaves the
song paused where it was, because taking the card back opens the gate rather than starting a
run.  With the tools band open `Space` is the button's key, so it is not what continues the
song: `Tab` back to the waveform and `Space` there continues from that position.  `Tab`
away, `L` / the **Load** button, and quitting all stop the click; the last two do not open
the player's device again, since nothing is about to play.  Only `Space` leaves the band
open with the song still paused where the click interrupted it.

**Get song BPM** measures the loaded song and puts the metronome at what it measured.
It is the button at the right end of the **START** band, `B` is its key, and it is dim and
does nothing with no file loaded.  What it measures is the loop where a loop is set —
`I` and `O` over the waveform first, then `Tab` — and otherwise the song from where it
starts.  It is read in 30 s pieces, in order, up to eight of them, because four minutes is
long enough to reach a beat an intro, a break or a quiet first half hides, and the piece
that read most certainly is the one kept while a piece that answers nothing is passed over.
When the answer is not from the beginning of what was asked for, the footer names the place
(“Song suggests 156.6 BPM at 2:00, was 100”).  A song, or a loop, shorter than four seconds
is too short to hold a beat grid, and a loop shorter than that but with a song behind it is
measured on further into the song instead of answering the subdivision it barely contains.
Naming a tempo is all it does: the click is not started, so `START` (or `Space`) runs the
song's tempo whenever you want to hear it against the click, and a practising click keeps
its ladder from the new tempo.

It finds the pulse the way a hand keeping time does — by watching where the sound
*suddenly gets louder* rather than what pitch is in it — so it works on the waveform the
window already has at full rate, needs nothing installed, and is `src/tempo.{h,cpp}`, a
function you call with samples and a span and that answers a tempo or nothing at all.  It
listens to four bands of the sound at once (the band a kick lives in and the three above it,
where snares and hats live), compares each band with how loud it has generally been a moment
before, and subtracts the ordinary running level of the whole file, so a pad that never stops
or a room tone does not count as a struck thing.  Where the loudness jumps are lined up in a
regular grid is the tempo: 128 BPM is a jump every 0.47 s, which at 44.1 kHz is 40 analysis
hops of 512 samples.  That grid is searched finely — first by fractions of the hop, then
corrected against the exact samples the jumps actually landed on — so the number it reports is
not a rounded guess.

**One beat and its subdivision are not distinguishable from onsets, and the detector says
so rather than pretending otherwise.**  A grid of hi-hats on every eighth note marks the same
striking as the beat at half that rate, and nothing in the waveform separates the two claims:
so among the readings that are octaves of one another, the one kept is the tempo the click is
*already at* — 120 already on the metronome makes a 60 BPM song answer 120, and 60 makes the
same twelve seconds answer 60 — while the nearest of those readings that marks the striking in
its own right is named beside it (`Song suggests 120.0 BPM (or 60.2), was 120`).  A reading that
is not an octave away is a different claim, not the same one seen closer or further, so it is
never drifted to: a song whose only grid is a sparse kick answers the spacing the waveform
really marks even when the click sits at double it.  **half** and **double** are how you take
the other reading when you want it: each one is the tempo beside it an octave away, and either
one is quiet, and answers nothing, where it would leave the range.  `Tap tempo` is unaffected
by any of this.

It answers nothing — `no beat found` — rather than guessing, for silence, a file with no
variation in it, a held tone or a drone with no striking in it, noise with no pattern, a span
too short, and for pulse too weak to tell from noise.  A file that reads no tempo leaves the
number you already had exactly where it was, and the footer names no tempo it did not
measure: `no beat found` is the whole of what it says in that case.
**Tap tempo** reads a rate rather than the gap between two clicks, so it does not care
how fast the hand is: taps older than two and a half seconds are dropped, the remaining
gaps are compared against their median so a tap missed or doubled cannot swing the
result, and the first tap alone changes nothing — it takes two to measure anything.  The
result is clamped to the same 30–250 as the bar, and a tap mid-run retunes it.

`src/metronome.{h,cpp}` is the metronome, and the window does not own it: `main.cpp`
builds one, hands it to `Ui::set_metronome()` and keeps it alive across every file the
**Load** button brings in — the same reason the window does not own the `Player`.  A
harness hands itself a silent one (`Metronome(kMetroSampleRate, /*no_audio=*/true)`,
which opens no device at all) and pumps `render()` by hand.

## Settings

Press `S` (or the **Settings** button in the bottom-right panel) for a small panel:
three toggles — **Save speed**, **Save pitch**, **Remember window** — four numbers,
each with a `[-]` `[+]` pair beside it — and a **Reset all saved speeds and
pitches** button.  The window toggle has no key of its own: **Remember window** in this
panel is the only way to reach it.

| row | range | default | what it decides |
|---|---|---|---|
| **Speed step %** | 1–10 | 3 | how far one `+`, `-`, `Up` or `Down` press moves the speed |
| **Practice step** | 1–5 | 1 | how much a practice repetition adds — a percent for a song, so many BPM a bar for the click |
| **Practice max %** | 50–150 | 100 | the speed a practice ramp stops at |
| **Skip step (sec)** | 1–60 | 1 | how many seconds `Left` / `Right` move the playhead — the only arrows that skip |

A number row is edited by clicking it: a caret appears, you type up to three
digits, `Backspace` deletes one of them, and `Enter` or `Tab` commits the value
clamped into its range.  `Tab` stops there: it neither closes the panel it was typed
in nor swaps the band underneath it, so a panel open over the tools stays open and the
tools stay where they were.  Clicking another row, pressing `S`, or clicking outside the
panel commits it first;
`Escape` drops the edit only and leaves the panel open.  Nothing is quit by a key
any more: the **X** in the top-right corner, or the window's own close button, ends
the program.  The `[-]` `[+]` boxes step
the same value by one and dim when it reaches an end of its range.  Changing **the
two practice rows while a practice run is going** applies from the next repetition
on — the one playing now is left alone.

* The store is one JSON file: `~/.config/zvuk/settings.json` on Linux
  (`$XDG_CONFIG_HOME` is honoured) or `%APPDATA%\zvuk\settings.json` on Windows;
  `--settings-path <file>` redirects it either way:

  ```json
  {
    "version": 1,
    "save_speed": false,
    "save_pitch": true,
    "speed_step_pct": 3,
    "practice_step_pct": 1,
    "practice_max_pct": 100,
    "skip_step_sec": 1,
    "metro_bpm": 100,
    "metro_cap_bpm": 250,
    "metro_beats": 4,
    "last_dir": "/home/you/music",
    "remember_window": true,
    "window": {"x": 240, "y": 180, "width": 1440, "height": 720, "has_position": true},
    "files": {
      "song.mp3": {"speed": 1.06, "pitch": -1.5 }
    }
  }
  ```

  `last_dir` and `window` are left out entirely when there is nothing to remember,
  which is also how a store written before those settings existed reads: an absent
  key is a default, not a broken file.  The seven numbers are the exception: they
  are always written, a store written before one of them existed reads that one as
  its default, and a value out of range reads back clamped, so a hand-edited file
  cannot put the player somewhere the keys could not take it.  The panel's four
  rows are four of them; the last three are the metronome's tempo, its practice
  ceiling and its meter, which have no row in that panel at all — the tools panel is
  what sets them and saves them, and their bounds are the metronome's own (30–250 BPM
  for both tempo numbers, 1–13 beats).  Only
  the numbers are stored: whether the click is running at the moment you quit is a
  state of the window, like practice mode, and the next run opens with it stopped.

* Each file is keyed by its **name**, not its full path, so the same song found in
  another folder keeps its speed and pitch.
* A speed or pitch change is written immediately when the matching toggle is on.
  Turning a toggle on stores the value you are using right now; turning it off
  stops saving but leaves the old number in the file until `0` or the reset button
  clears it.
* On open, a stored value is applied only if its toggle is on, and the `+` / `-`
  ladders continue from it.
* Speed saving is **off** by default, pitch saving is **on** (speed is the easier
  one to change by accident while listening).  Practice is not part of that: the
  mode starts off at every launch, and the speeds a practice ramp produced are
  never written — the stored entry keeps the speed you set with `+` / `-`.
* **Remember window** is off by default.  Turning it on writes the window's size
  and place as they are at that moment; moving or resizing it afterwards writes
  again (a burst of drag events collapses to one write), turning it off drops what
  was kept and stops writing.  A remembered place that no longer lands on any
  display is ignored while the remembered size is still used.
* The reset button wipes every stored speed and pitch but leaves the toggles, the
  remembered folder and the window alone: it clears the per-file memory only.
  Nothing is deleted when the settings file simply does not exist yet, and a
  corrupt file is treated as an empty store rather than an error.

`src/settings.{h,cpp}` is the whole feature: a small hand-written JSON
reader/writer (no JSON dependency), the `Settings` class, and an atomic save (write
`settings.json.tmp`, then rename). `tests/storecheck.sh` writes a fixture with that
writer and reads it back, which is what keeps the two sides of the file in agreement.

## Window size

The window opens **75% of the display's width** wide and **50% of its height**
tall.  Each half comes straight from the display, so the shape is what the screen
says rather than a fixed 16:9, and neither half goes under the **600x560** floor:

```
2560x1440 -> 1920x720        1366x768 -> 1024x560        1920x1080 -> 1440x560
```

600 wide is what the waveform plus the bottom panel needs; 560 tall is what the
tools band needs.  Its rows ask for 532 px at their easy spacing, and a 560 px
window leaves 416 px for the band above the 132 px bottom panel, so 116 px has to
come off somewhere.  It comes off the band's gaps, in stages and a little at a time:
first the four gaps it keeps between blocks - under the group name and under each of
the three bars - from 22 px down to 8, then the gap above START from 34 px to 14,
then the gap under each bar from 12 px to 6, then the gap under the group name, then
the band's own margins at the top and the foot.  The rows keep their order at the
tighter spacing, and the line that reads the tempo back is still drawn above the
footer at every height in between - which is what `tests/src/toolstest.cpp` holds the
band to, part by part, at the opening size, at the 560 px floor and on the way back up.
The four beat panels - the last thing allowed to give way - keep their 113-114 x 84 px
boxes, so their numbers are drawn at the smallest
window exactly as they are at the largest.  A display that cannot be measured at all
falls back to 1280x720 (that is what the headless test driver gets, on purpose —
`SDL_GetCurrentVideoDriver()` says `dummy`, and sizing a real window from its
stand-in 1024x768 would be meaningless).  `PageUp` / `PageDown` scale from there and
stop at the floor, and with **Remember window** on the size and place you last left
the window are the ones it opens at.  A height stored before this floor existed -
506 px, say - comes back at the floor with its width and its place kept, because the
only part of it that has to change is the part that would have lost the beat panels;
a size too big for the screen it is being restored on is passed over for that
display's own, rather than opening a window off the monitor.

`window_size_for()` and `remembered_size_usable()` in `src/ui.cpp` hold that
arithmetic as free functions, so `tests/src/settingstest.cpp` checks them without a
display in front of it, and `tests/appcheck.sh` checks the remembered geometry
against the whole program.

## Overlays

The help table and the settings panel are sized by the text they hold, measured in
the fonts they are drawn in: a box is as wide as its widest label, its value or key
column, and the description or hint beside it.  Nothing is stretched to fit - a
window too small for a line clips the tail of that line instead of squeezing it, and
the gap between a key and its description gives way before any text loses pixels.

* The help table is **one column that scrolls**: 24 lines in the order the menu shows
  them - four shortcuts with no heading over them, then `--- PLAYBACK ---`,
  `--- SPEED AND PITCH ---` and `--- OTHER ---`, each heading a line of its own in the
  title's bold white, centered across the box.  The box is as wide as its widest key
  and its widest description need - 1054 px: 24 px of padding, 264 px of keys, a 20 px
  gap, 726 px of description, 20 px of padding - and no wider than the window.
* The air between those lines belongs to the table, not to the window: `kHelpRowAir`,
  `kHelpSectionAir` and `kHelpGroupAir` at the top of `src/ui.h` keep 7 px above every
  line on top of a 21 px line, 55 px above a section heading and 20 px more at a break
  between two subsections.  Lines therefore sit 28 px apart, a heading leaves 83 px
  above itself and 28 px below, a subsection break 48 px, and the whole table wants
  965 px of height at every window size.  Those three numbers are the knobs -
  `kHelpSectionAir` is the one that decides how the sections read, and 11 px rather
  than 55 brings the table down to 833 px at heading gaps barely wider than the gaps
  between lines - but all three are the same at 1280x720 and at 560 px, and no window
  buys lines by tightening them.  No window the player opens by default is that tall -
  720 px is the size the headless test driver falls back to, and a 1920x1080 display
  gives 560 px - so the table is normally shown in parts and the scrollbar shows the
  rest: a 1280x720 window draws 15 lines and scrolls through 9, a 932x560 one draws 11
  lines and scrolls through 13, a 1440x900 window draws 20, and only a window grown
  past 985 px shows all 24 at once.  The box is never taller than the window, so a
  table that cannot be made to fit ends where the box ends rather than hanging off the
  screen.
* That scrollbar only exists when there is something to scroll: a 12 px trough at the
  right edge of the box, with a thumb as tall as the share of the table the window
  shows (213 px of a 465 px trough in the 932x560 window).  The wheel moves the table
  a row at a time while the overlay is open, never past its first or last row; a press
  on the thumb grabs it and dragging follows the mouse, keeping the point the press
  landed on under the cursor; a press in the trough above or below the thumb pages a
  screenful - what the window shows - and stops at the end of the table when that
  screenful would run past it.  A window that scrolls pays for its bar out of the box:
  the box grows by the 20 px the trough and its margin need, so the descriptions keep
  the width the text measured (1054 px becomes 1074 px), and only a window with no room
  to spare clamps the box to its own margin instead.  A click anywhere else in the
  window closes the table, and so do `Esc` and `F1`.  A window that shows every line
  draws no bar at all, and the wheel has nothing to scroll there.
* The settings panel's rows are `label  ON/OFF  hint` for a toggle and
  `label  4  [-] [+]  hint` for a number, the panel as wide as the widest of the
  columns, so a hint such as "auto-save speed" is drawn at the width its own text
  measures.

Neither panel is ever wider than the window it is drawn in.  A help table that does
not fit gives up its gap first - the 20 px between a key and its description tightens
to 8 - and only then the tails of the longest descriptions.  Keys are never cut: the
key column is as wide as the widest key at every window size, so at the 600x560
minimum 17 descriptions lose their tails and no key does, while a 1440x560 window has
room for every one of them.  The settings panel keeps its labels and their
values whole and lets the hint column take the loss, which is what
`settings_columns_for()` reports as `hint_room`.  The `[-]` `[+]` boxes are 33 px
each and never give way: they belong to the value column, not to the hint.

`help_layout_for()`, `help_scroll_max_for()`, `settings_columns_for()` and
`modal_box_for()` in `src/ui.cpp` hold that layout as free functions, which
`tests/src/helpcheck.cpp` checks over a range of window sizes without a display in
front of it; `tests/src/settingstest.cpp` drives a real window at 700x560 and at
1280x1000 through the wheel, a thumb drag, a trough click and a click away, and checks
what each of them does to the table.

## Fonts

Looks for Consolas-style monospace fonts and falls back to DejaVu Sans
Mono, Liberation Mono, FreeMono, Noto Sans Mono.  The same list is tried on both
platforms, with the Windows locations first: `C:/Windows/Fonts/consola.ttf` (Consolas),
then `consol.ttf`, then `cour.ttf` (Courier New) if Windows somehow lacks Consolas.
Override with
`WAVEFORM_FONT=/path/to.ttf` and `WAVEFORM_FONT_BOLD=/path/to.ttf`.

## Command line

```
zvuk [audio file] [--no-audio] [--settings-path <file>]
```

With a file argument it opens that file.  With none it still starts the player:
it first looks for `sample.mp3`, `audio.mp3`, `test.mp3`, `sample.wav`,
`audio.wav`, `test.wav` in the current directory, and when none of those is there
it opens the window with nothing loaded and waits for the **Load** button or
`L` - the console keeps printing the same `Usage:` / "no default found"
lines it always did.
Audio is decoded once into memory as interleaved float at the file's own sample
rate and channel count (stereo stays stereo; a file with more than two channels
is folded to stereo), and the output device is opened at that rate and that
channel count.

Extra flags used for automated testing, harmless to leave in:

- `--no-audio` — no output device; an internal silent pump consumes audio at
  the sample rate so playback timing is still faithful.
- `--autoexit <seconds>` — quit after N seconds.
- `--dump-frame <file.bmp>` / `--dump-help <file.bmp>` / `--dump-settings
  <file.bmp>` — save one rendered frame to disk (with the help overlay, or with
  the settings panel open, for the last two). A `.png` name still writes a BMP.
- `--settings-path <file>` — use this settings file instead of
  `~/.config/zvuk/settings.json`. The test scripts use it so they never touch the
  real config.
- `--show-tools` — open the tools band before the first frame, the way `Tab` does.
  `tests/appcheck.sh` and the wine gate use it to have the built program itself draw
  the band, over a file and over an empty window, since no visible key press is
  available to a headless run.
- `--help-scroll <rows>` — scroll the help table down by that many rows before the
  frame is saved, so `--dump-help` can show the bottom of the table in a window too
  short for all of it.
- `--open-dialog` — open the file dialog immediately, the way pressing the **Load**
  button does.  With `ZVUK_FILE_PICKER=<script>` standing in for zenity/kdialog,
  that is how `tests/appcheck.sh` drives the dialog headlessly.  `ZVUK_FILE_PICKER`
  is read on Linux only: the Windows build calls `GetOpenFileNameW` directly, so
  `--open-dialog` there opens the real dialog.

Those make headless runs possible, which is handy over SSH or for screenshots:

```bash
SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy ./build/zvuk song.wav \
    --dump-frame frame.bmp --autoexit 2
```

## Layout

| File | Role |
|---|---|
| `src/main.cpp` | argument parsing, default file candidates, the `AudioData`/`Player` lifetime the loader shares with the window, and the one `Metronome` the window is handed |
| `src/appinfo.h` | the app name (`kAppName`), shared by the window title and the CMake target name; also `kAppVersion` and `kAppAuthor`, the two lines the window prints above its help hint |
| `src/appicon.{h,cpp}` | the 64x64 RGBA window icon as a byte array, generated by `make_icons.sh` and set with `SDL_SetWindowIcon` |
| `src/decoder.{h,cpp}` | WAV/MP3 → interleaved float frames plus a channel count; peak-normalised with headroom, more than two channels folded to stereo (dr_wav, minimp3) |
| `src/stretcher.{h,cpp}` | Bungee Basic streaming wrapper (`Bungee::Stream<Bungee::Basic>`): one planar buffer per channel, a spill buffer for what the engine releases, and a closing pump that feeds silence until the frame count it owes is met |
| `src/player.{h,cpp}` | feeder thread, output chunk queue, miniaudio device / pump fallback, speed-pitch-loop-seek state, the practice ramp, settings auto-save, the output handover the metronome uses (`pause_output` / `resume_output`) |
| `src/metronome.{h,cpp}` | the click and its clock: its own miniaudio device opened on `start()` and released on `stop()`, beats counted from rendered frames, one synthesised click per beat with the bar's first one accented, bpm 30–250 and 1–13 beats, `set_bpm()` re-anchoring the next beat mid-run, the practice ladder and the BPM it climbs up to (`set_practice()`, `set_practice_ramp()`, `set_practice_cap()`, `base_bpm()`, `practice_rep()`), `last_beat()` naming which beat in the bar the click that just sounded was |
| `src/settings.{h,cpp}` | per-file speed/pitch store: JSON read/write, `save_speed` / `save_pitch` toggles, the speed-step and practice-step/max percentages, the left/right arrow skip step in seconds, `last_dir`, the `remember_window` toggle and stored window geometry, the metronome's `metro_bpm`, `metro_cap_bpm` and `metro_beats`, reset |
| `src/filepicker.{h,cpp}` | the system file dialog: on Linux, finds zenity or kdialog (or `$ZVUK_FILE_PICKER`), builds the command line starting at the folder of the file that was open, reads the answer back, empty for a cancel or for a machine with no picker; on Windows, one `GetOpenFileNameW` call over UTF-16, starting at the same folder and returning the choice as UTF-8 |
| `src/waveform.{h,cpp}` | per-pixel min/max sample buckets for the visible window |
| `src/tempo.{h,cpp}` | the beat detector, onsets only: four loudness bands followed over 512-sample hops, a grid searched across 30–250 BPM and corrected against the samples the onsets actually landed on, octave relatives settled by the tempo the click is already at and the nearest one that marks the striking in its own right named beside it, `estimate_bpm` over one span and `estimate_bpm_across_song` over up to eight 30 s pieces |
| `src/ui.{h,cpp}` | SDL2 window, drawing, keyboard/mouse handling, help and settings overlays, the waveform band and the tools band `Tab` puts in its place (the metronome's bars, boxes, `[-]`/`[+]`, `half` and `double`, the beat panels, Tap tempo, START and Get song BPM, the tap-rate averaging, and the `+` / `-` / arrow tempo steps that band takes over from speed and pitch), the Load button and the file it hands to the loader, the practice-mode button, the default window size and the remembered geometry, the window icon |
| `src/vendor_impl.cpp` | defines the `MINIAUDIO_IMPLEMENTATION` / `MINIMP3_IMPLEMENTATION` / `DR_WAV_IMPLEMENTATION` macros exactly once |
| `build.sh` | configure + build (and optionally install / test / clean); every path is derived from its own location |
| `deps.sh` | answers "which dependency prefix should we build against?" (env, `deps.txt`, a `cpp/deps` prefix in the repository, or an existing cmake cache) |
| `bundle_libs.sh` | post-build step that copies prefix-provided `.so` files (and what they need) into `build/lib` |
| `appimage.sh` | packs the install output into one distributable `.AppImage` and smoke-tests it |
| `make_icons.sh` | regenerates `appimage/icon.png`, `appimage/icons/` and `src/appicon.{h,cpp}` from the icon artwork |
| `appimage/` | the AppDir assets `appimage.sh` fills in: `AppRun`, `.desktop`, metainfo, `icon.png`, `icons/` |
| `vendor/` | third-party code kept in the tree: the single-header audio libraries, and `vendor/bungee/` plus `vendor/lib/libbungee.so` - the released Bungee SDK, its licence text and its notices |

Thread model: the **feeder thread** owns all Bungee
calls and pushes `Chunk{data, speed_used, offset}` into the queue; the
**miniaudio callback** (or the fallback pump thread) only consumes from the
queue under a mutex. Seek and loop-back set `seek_pending_`, clear the queue and
reset the stretcher, so they are heard on the next chunk as well.

The metronome does not join that pipeline: it opens its own miniaudio device, and its
own callback renders its own click, so the two never share a queue or a mutex.  What
they share is the output device, and that is handed over rather than mixed —
`Player::pause_output()` / `Player::resume_output()`, which is why a click and a song
cannot be audible at the same time (see **Tools: the metronome**).

## Licence

Zvuk is copyright (c) 2026 Ivan Arsic, GPL-2.0-or-later (see `LICENSE` at the
repository root); every source file in `src/`, `tests/`, the build scripts and the
four Markdown documents carries an `SPDX-License-Identifier` line naming it.
`THIRD_PARTY.md` lists the libraries it links and what each one is under.

GPL-2.0-or-later is a deliberate choice rather than an accident of the engine.  The
vendored Bungee Basic is MPL-2.0, a file-per-file copyleft, and `CMakeLists.txt`
makes it a build requirement.  Linking it against GPL-2.0-or-later code is exactly
what MPL-2.0's Secondary License clause (2.3) permits, and it keeps anything
distributed here - an AppImage included, which carries `libbungee.so` next to the
binary - under terms neither licence can object to.  Bungee's own files stay
MPL-2.0, so `cpp/vendor/bungee/` holds its licence text and the notices its
bundled FFTPACK-derived code requires when a binary is redistributed, and
`appimage.sh` ships all of that in `usr/share/licenses/zvuk/bungee/`.  The Windows
build redistributes `bungee.dll` under the same MPL-2.0 (its import library lives in
`cpp/vendor/win/`), and the SDL2 pair it links is zlib-licensed, so `winbuild.sh`
packs the MPL-2.0 text, Bungee's notice and the two SDL licences into the zip's
`notices/`.

The single-header audio libraries in `vendor/` are public-domain (dr_wav and
miniaudio additionally offer MIT-0) and are shipped unmodified, with their own
notices intact.
