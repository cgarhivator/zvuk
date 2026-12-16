<!-- SPDX-License-Identifier: GPL-2.0-or-later -->
<!-- SPDX-FileCopyrightText: 2026 Ivan Arsic -->

# Zvuk (C++ waveform player)

A waveform player: the whole file is drawn as a waveform, clicking it seeks, `+`
and `-` (with `Ctrl` for pitch) change speed and pitch, and **F1** lists the keys.
`.wav` and `.mp3`.

```bash
./build/zvuk /path/to/song.mp3      # .wav and .mp3
./build/zvuk                        # an empty window: load a file with L
```

Run it without a file and the window still opens - empty, waiting for the **Load**
button (between **Practice** and **Settings**, in the panel at the bottom right) or
the `L` key, which ask the desktop's own file dialog (zenity or kdialog, whichever is
installed) and start it in the folder the last file came from.  Nothing is linked
for that: the dialog is a short-lived child process, and if no such tool exists the
window says so instead of failing.

**The name lives in one line.** `src/appinfo.h` defines `kAppName = "Zvuk"`: the
window title is `Zvuk - <file>`, and `CMakeLists.txt` reads that same constant to
name the executable (lower-cased, so `zvuk`). Change it, re-run cmake, and both
follow.  The same header holds `kAppVersion`, the version the window prints as a
small `Zvuk v0.6` label above its `Press F1 for help` hint; bump it in the commit
you tag, and `appimage.sh` checks the two agree.

## Why speed/pitch changes are fast

Rubber Band runs in real-time mode, so the pitch/time engine itself reacts
instantly.  What decides how quickly a keypress is *heard* is how much already
stretched audio sits in the output queue: audio stretched at the old speed still
has to be played before the new speed becomes audible.

| knob | value |
|---|---|
| stretched audio buffered ahead | `kDefaultMaxBufferSeconds = 0.2` (`kMaxBufferSeconds`, overridden by `WAVEFORM_BUFFER_SECONDS`) |
| frames fed to the engine per step | 512 (`kFeedChunk`) |
| audio callback period | miniaudio `periodSizeInFrames = 512` (~10 ms) |

All Rubber Band `process()`/`retrieve()` calls live on one *feeder* thread. The
`set_time_ratio()` / `set_pitch_scale()` calls come from the UI thread but are
serialised against that loop by a mutex (`Player::stretcher_mtx_`): Rubber Band's
real-time reconfigure path reallocates its internal windows — a large pitch
change triggers it — and overlapping that with `process()` segfaults inside
`librubberband`. The wait is under one 512-sample chunk, so a new tempo still
lands on the very next chunk (~12 ms of stretched audio).

A seek — a waveform click, `r`, a loop wrap, or replaying after the end — clears
the queue and bumps a counter (`Player::seek_seq_`) that the feeder stamps each
block with, so audio the feeder was mid-way through stretching for the position
just left gets dropped rather than played. A seek also clears the
"every input sample has been fed" flag: an empty queue right after a seek is not
the end of the file. (Before that, `SPACE` to replay from the end frequently
stopped instead of restarting.)

Measured with the real audio device (ALSA/Pulse) at 44.1 kHz: after seven speed
keypresses the audible rate settled within **0.22 s**, and sustained playback
rates match the requested speed (0.25×, 0.5×, 2.93×, 3.95×) with no underruns.
The engine is not the bottleneck either: at 44.1 kHz with 512-sample chunks it
spends about 6 ms of CPU per second of source audio at speed 3 (≈170× realtime
headroom), so the 0.2 s queue is refilled thousands of times per second.

Trade-off: a 0.2 s buffer is less forgiving if the machine hiccups (a brief
dropout instead of a hidden one). Raise it with an environment variable — the
latency scales with it:

```bash
WAVEFORM_BUFFER_SECONDS=0.5 ./build/zvuk song.mp3   # smoother, 0.5 s lag
WAVEFORM_BUFFER_SECONDS=2.0 ./build/zvuk song.mp3   # the old buffering that caused the lag
```

## Building

Dependencies: SDL2 + SDL2_ttf (window, drawing, text), Rubber Band ≥ 3
(`rubberband-c.h`; tested against 4.0.0), and a C++17 compiler. Audio decoding
is vendored in [`vendor/`](vendor) — [miniaudio](https://github.com/mackron/miniaudio)
for output, [minimp3](https://github.com/laylATF/minimp3) and
[dr_wav](https://github.com/mackron/dr_libs) for decoding — so ffmpeg is not
needed.

With system packages (Debian/Ubuntu):

```bash
sudo apt install libsdl2-dev libsdl2-ttf-dev librubberband-dev cmake g++
sh cpp/build.sh              # from anywhere: paths are derived from build.sh's own location
```

`cpp/build.sh` configures (once) and builds `cpp/build`, and takes
`--prefix <path>` (a local dependency prefix, see below), `--reconfigure`,
`--install`, `--tests`, `--clean`. Nothing in the repository names a machine's
absolute path: the prefix to build against is resolved by `cpp/deps.sh` from
`WF_DEPS_PREFIX` in the environment, else `cpp/deps.txt` (written by
`--prefix`, not committed), else the prefix an existing `cpp/build` cache was
configured with. So the folder can be renamed, moved to another machine, or built
from any working directory.

Without root access, download the `.deb`s and extract them into a prefix, then
record that prefix once:

```bash
sh cpp/build.sh --prefix /path/to/prefix      # remembered in cpp/deps.txt
```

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
- Rubber Band needs `libsamplerate`; the runtime package ships only
  `libsamplerate.so.0`, so a `libsamplerate.so → libsamplerate.so.0` symlink is
  required in the prefix for linking.
- A prefix recorded in `cpp/deps.txt` that no longer exists is reported and
  ignored, and the build falls back to the system packages instead of failing.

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
what those libraries need is bundled too — `libsamplerate.so.0` and
`libfftw3.so.3` for Rubber Band, `libstdc++` only if it happens to live in the
prefix. Each copy also gets a runpath of `$ORIGIN`, which is what makes the copies
find *each other* rather than the system versions. So the binary is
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

`cpp/appimage.sh` builds (if needed), installs into a staging `cpp/appdir`, adds
what an AppImage needs around the binary (`AppRun`, `zvuk.desktop`, its icons,
metainfo), and packs the whole thing with
[appimagetool](https://github.com/AppImage/appimagetool) into a single
self-mounting executable:

```bash
git tag -a v0.5 -m "Zvuk 0.5"        # tag the commit you intend to ship
sh cpp/appimage.sh                   # cpp/dist/zvuk-v0.5-x86_64.AppImage
VERSION=1.0 sh cpp/appimage.sh       # or name it whatever you want
./cpp/dist/zvuk-v0.5-x86_64.AppImage song.mp3
```

The middle part of that name is the version, taken from `git describe --always
--dirty`: an **annotated** tag on the commit you are building (`v0.5`), otherwise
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
is `zvuk-1a67f45`, the window says `Zvuk v0.6`. `appimage.sh` never deletes earlier
builds, so a superseded `.AppImage` in `cpp/dist` is yours to remove.

The layout inside the image is `usr/bin/zvuk` + `usr/lib/*.so` +
`usr/share/licenses/zvuk/`, which is exactly what the installed
`$ORIGIN/../lib` runpath expects — the AppImage needs no
patching of the binary. `appimagetool` (and its `mksquashfs`) is not in the
repository: the script downloads the static build into the gitignored
`cpp/tools/` once, or uses `APPIMAGETOOL=/usr/bin/appimagetool` / `NO_DOWNLOAD=1`.
Finally it runs the finished image headless on `tests/data/test.wav` to prove the
bundle is complete (`VERIFY=0` skips that).

What is inside, and what is not: bundled are the prefix-provided libraries and
what they need (SDL2, SDL2_ttf, Rubber Band, libsamplerate, libfftw3). Left to the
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

Press **F1** in the app for the in-window list.  The table is the exact behaviour,
including the details that used to differ between builds.

| Key / mouse | Action |
|---|---|
| `Space` | Play / pause |
| `Left click` | Seek to that position |
| `L` | Load a different file (the same dialog as the **Load** button) |
| `R` | Reset to the loop-in point if one is set, otherwise to the start |
| `0` / `Num 0` | Reset speed to 1.00× and pitch to 0 semitones |
| `Mouse wheel` | Zoom in / out around the cursor |
| `Middle drag` | Pan the timeline |
| `+` / `-` | Speed ± one step from 1.00× — 3 percentage points by default, `1`–`10` in the settings panel (clamped to 0.25×–4.00×) |
| `Ctrl` + `+` / `-` | Pitch ±1 semitone (clamped to ±24) |
| `Ctrl` + `Shift` + `+` / `-` | Fine pitch, ±10 cents |
| `I` / `O` | Loop-in / loop-out at the playhead (plain `O`, not `Ctrl` + `O`) |
| `K` / `Backspace` | Clear loop points |
| `P` | Practice mode on / off (the same as the **Practice** button) |
| `F1` | Toggle the help overlay (moved here from `H`) |
| `S` | Toggle the settings panel (per-file speed/pitch saving, remembered window) |
| `W` | Remember window position and size, on / off (the same as the panel's **Remember window** row) |
| `PageUp` / `PageDown` | Window scale ×1.10 / ÷1.10 |
| click a settings number, then digits | Type a new value: `Enter` saves it, `Tab` saves it and moves to the next row, `Backspace` deletes a digit |
| click a settings row's `-` / `+` box | Move that row by one, clamped to its range |
| `Esc` | Cancel a number being typed, else close the settings panel, else quit (`Esc` also quits while the help overlay is open) |

**Speed steps** — each `+` or `-` moves by a fixed step measured from 1.00×, not
by a percentage of whatever the speed currently is.  The step is the **Speed
step %** row of the settings panel (an integer from 1 to 10, 3 by default), so
with the default:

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

**Speed / pitch reset** — `0` (main row) or numpad `0` puts the speed back to
1.00× and the pitch back to 0 semitones from wherever the two ladders currently
are, and the `+` / `-` ladders then continue from 1.00×. The implementation is
`Player::reset_speed_pitch()`.

**Reset semantics** — where `R` and a replay after the end land:

* `R` jumps to the loop-in point set by `I`, or to the start when none is set.
* Pressing `Space` once playback has run off the end of the file resumes at that
  same point: the loop-in point if one is set, otherwise 0.
* `K` (or `Backspace`) clears both points, so resets go back to 0 again.
* Auto-looping still needs both `I` and `O`. With only `I` set, playback stops at
  the end of the file — but the next `Space` restarts from the loop-in point.

**Practice mode** — the **Practice** button (between **Load** and **Settings**) or
`P` turns it on, for training a passage by repeating it ever so slightly faster.
While it is on and both loop points are set, each repetition of that segment plays
a little faster than the one before it:

* the ramp starts from the speed you had just set, and every wrap adds the
  **Practice step %** row (an integer from 1 to 5, 1 by default);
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

## Settings

Press `S` (or the **Settings** button in the bottom-right panel) for a small panel:
three toggles — **Save speed**, **Save pitch**, **Remember window** — three numbers,
each with a `[-]` `[+]` pair beside it — and a **Reset all saved speeds and
pitches** button.  `W` flips the window toggle without opening the panel.

| row | range | default | what it decides |
|---|---|---|---|
| **Speed step %** | 1–10 | 3 | how far one `+` or `-` moves the speed |
| **Practice step %** | 1–5 | 1 | how much a practice repetition adds |
| **Practice max %** | 50–150 | 100 | the speed a practice ramp stops at |

A number row is edited by clicking it: a caret appears, you type up to three
digits, `Backspace` deletes one of them, and `Enter` or `Tab` commits the value
clamped into its range.  Clicking
another row, pressing `S`, or clicking outside the panel commits it first;
`Escape` drops the edit only and leaves the panel open.  The `[-]` `[+]` boxes step
the same value by one and dim when it reaches an end of its range.  Changing **the
two practice rows while a practice run is going** applies from the next repetition
on — the one playing now is left alone.

* The store is one JSON file: `~/.config/zvuk/settings.json` (`$XDG_CONFIG_HOME`
  is honoured, `--settings-path <file>` redirects it):

  ```json
  {
    "version": 1,
    "save_speed": false,
    "save_pitch": true,
    "speed_step_pct": 3,
    "practice_step_pct": 1,
    "practice_max_pct": 100,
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
  key is a default, not a broken file.  The three percentages are the exception:
  they are always written, and a value out of range reads back clamped, so a
  hand-edited file cannot put the player somewhere the keys could not take it.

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
says rather than a fixed 16:9:

```
2560x1440 -> 1920x720        1366x768 -> 1024x400        1920x600 -> 1440x400
```

Never smaller than 600x400, which is what the waveform plus the bottom panel needs;
a display that cannot be measured at all falls back to 1280x720 (that is what the
headless test driver gets, on purpose — `SDL_GetCurrentVideoDriver()` says `dummy`,
and sizing a real window from its stand-in 1024x768 would be meaningless).
`PageUp` / `PageDown` scale from there, and with **Remember window** on the size and
place you last left the window are the ones it opens at - except a size that does not
fit the screen it is being restored on, which stays where it belongs instead of
opening a window too big for the monitor.

`window_size_for()` and `remembered_size_usable()` in `src/ui.cpp` hold that
arithmetic as free functions, so `tests/src/settingstest.cpp` checks them without a
display in front of it, and `tests/appcheck.sh` checks the remembered geometry
against the whole program.

## Overlays

The help table and the settings panel are sized by the text they hold, measured in
the fonts they are drawn in: a box is as wide as its widest label, its value or key
column, and the description or hint beside it.  Nothing is stretched to fit - a
window too small for a line clips the tail of that line instead of squeezing it, and
the gaps between columns give way before any text loses pixels.

* The help table lists its 18 shortcuts in **one column** when that column fits the
  window at its natural width, and splits into **two columns** when the window is
  too narrow or too short for it (the default 1440x720 window takes one column; the
  1440x540 window a 1920x1080 screen gets takes two).
* The settings panel's rows are `label  ON/OFF  hint` for a toggle and
  `label  4  [-] [+]  hint` for a number, the panel as wide as the widest of the
  columns, so a hint such as "auto-save speed" is drawn at the width its own text
  measures.

Neither panel is ever wider than the window it is drawn in.  A help table that does
not fit gives up its gaps first - 20 px between a key and its description and 20 px
between two columns, never below 8 and 10 - and only then the tails of the longest
descriptions; at the 600x400 minimum window the 18 shortcuts cannot all keep their
natural width, so some tails clip there.  A window too short for the table simply
ends the column where the box ends.  The settings panel keeps its labels and their
values whole and lets the hint column take the loss, which is what
`settings_columns_for()` reports as `hint_room`.  The `[-]` `[+]` boxes are 33 px
each and never give way: they belong to the value column, not to the hint.

`help_layout_for()`, `settings_columns_for()` and `modal_box_for()` in `src/ui.cpp`
hold that layout as free functions, which `tests/src/helpcheck.cpp` checks over a
range of window sizes without a display in front of it.

## Fonts

Looks for Consolas-style monospace fonts and falls back to DejaVu Sans
Mono, Liberation Mono, FreeMono, Noto Sans Mono. Override with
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
- `--open-dialog` — open the file dialog immediately, the way pressing the **Load**
  button does.  With `ZVUK_FILE_PICKER=<script>` standing in for zenity/kdialog,
  that is how `tests/appcheck.sh` drives the dialog headlessly.

Those make headless runs possible, which is handy over SSH or for screenshots:

```bash
SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy ./build/zvuk song.wav \
    --dump-frame frame.bmp --autoexit 2
```

## Layout

| File | Role |
|---|---|
| `src/main.cpp` | argument parsing, default file candidates, the `AudioData`/`Player` lifetime the loader shares with the window |
| `src/appinfo.h` | the app name (`kAppName`), shared by the window title and the CMake target name |
| `src/appicon.{h,cpp}` | the 64x64 RGBA window icon as a byte array, generated by `make_icons.sh` and set with `SDL_SetWindowIcon` |
| `src/decoder.{h,cpp}` | WAV/MP3 → interleaved float frames plus a channel count; peak-normalised with headroom, more than two channels folded to stereo (dr_wav, minimp3) |
| `src/stretcher.{h,cpp}` | Rubber Band real-time C API wrapper: one planar buffer per channel |
| `src/player.{h,cpp}` | feeder thread, output chunk queue, miniaudio device / pump fallback, speed-pitch-loop-seek state, the practice ramp, settings auto-save |
| `src/settings.{h,cpp}` | per-file speed/pitch store: JSON read/write, `save_speed` / `save_pitch` toggles, the speed-step and practice-step/max percentages, `last_dir`, the `remember_window` toggle and stored window geometry, reset |
| `src/filepicker.{h,cpp}` | the system file dialog: finds zenity or kdialog (or `$ZVUK_FILE_PICKER`), builds the command line starting at the folder of the file that was open, reads the answer back, empty for a cancel or for a machine with no picker |
| `src/waveform.{h,cpp}` | per-pixel min/max sample buckets for the visible window |
| `src/ui.{h,cpp}` | SDL2 window, drawing, keyboard/mouse handling, help and settings overlays, the Load button and the file it hands to the loader, the practice-mode button, the default window size and the remembered geometry, the window icon |
| `src/vendor_impl.cpp` | defines the `MINIAUDIO_IMPLEMENTATION` / `MINIMP3_IMPLEMENTATION` / `DR_WAV_IMPLEMENTATION` macros exactly once |
| `build.sh` | configure + build (and optionally install / test / clean); every path is derived from its own location |
| `deps.sh` | answers "which dependency prefix should we build against?" (env, `deps.txt`, or an existing cmake cache) |
| `bundle_libs.sh` | post-build step that copies prefix-provided `.so` files (and what they need) into `build/lib` |
| `appimage.sh` | packs the install output into one distributable `.AppImage` and smoke-tests it |
| `make_icons.sh` | regenerates `appimage/icon.png`, `appimage/icons/` and `src/appicon.{h,cpp}` from the icon artwork |
| `appimage/` | the AppDir assets `appimage.sh` fills in: `AppRun`, `.desktop`, metainfo, `icon.png`, `icons/` |
| `vendor/` | single-header third-party libraries |

Thread model: the **feeder thread** owns all Rubber
Band calls and pushes `Chunk{data, speed_used, offset}` into the queue; the
**miniaudio callback** (or the fallback pump thread) only consumes from the
queue under a mutex. Seek and loop-back set `seek_pending_`, clear the queue and
reset the stretcher, so they are heard on the next chunk as well.

## Licence

Zvuk is copyright (c) 2026 Ivan Arsic, GPL-2.0-or-later (see `LICENSE` at the
repository root); every source file in `src/`, `tests/`, the build scripts and the
four Markdown documents carries an `SPDX-License-Identifier` line naming it.
`THIRD_PARTY.md` lists the libraries it links and what each one is under.

The version is not an arbitrary preference: Rubber Band is GPL-2.0-or-later and
`CMakeLists.txt` makes it a build requirement, so anything distributed here - an
AppImage included - is a combined work that must be conveyed under those terms.
Its "or later" clause is also what makes GPL-2.0-or-later legal to combine with
in the first place.

The four single-header libraries in `vendor/` are public-domain (dr_wav and
miniaudio additionally offer MIT-0) and are shipped unmodified, with their own
notices intact.
