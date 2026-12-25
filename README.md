<!-- SPDX-License-Identifier: GPL-2.0-or-later -->
<!-- SPDX-FileCopyrightText: 2026 Ivan Arsic -->

# Zvuk
![Descriptive alt text](screenshots/zvuk_ss.png)


Zvuk is an audio player designed to help musicians practice alongside audio tracks.

Main features:

Speed control – Speed up or slow down playback.  
Pitch control – Shift pitch up or down in semitones or cents.  
Looping – Mark a specific segment of a track and repeat it continuously.  
Practice mode – Combine looping with automatic speed increases after each repetition.  
Metronome – `Tab` swaps the waveform for a tools band: a click you set by tempo, by beats in a bar or by tapping the tempo out, and it runs even with no file open.  

More details below.

A waveform player that changes speed and pitch while you listen.  The whole file
is drawn as a waveform, clicking it seeks, `+`/`-` change speed and `Ctrl`+`+`/`-`
change pitch, `S` opens Settings, **F1** lists the keys in a column the mouse wheel
scrolls when the window is too short to show all of them.  Speed goes from 0.25x to
4x, in a step you set in Settings (3% by default), and keeps the pitch; pitch goes
in semitones and keeps the length.  **Practice** mode (`P`, or the button between
**Load** and **Settings**) then repeats a looped segment a little faster each time,
from the speed you set up to a cap you set.
Both are heard within tens of milliseconds, because the Bungee time-stretcher is
fed chunk by chunk while playback runs, rather than as an offline render.  `.wav`
and `.mp3`, mono or stereo.  Pass a file to open it, or run the program on its own
and open one from the window (**Load** button or `L`, which starts in the folder of
the file you had last, using the desktop's own zenity or kdialog; on Windows, its own
open dialog).  `Tab` swaps the waveform for a **tools** band holding a metronome —
tempo 30–250 BPM with **half** and **double** beside the number, beats in a bar, beat
panels that light one after another as the click runs, a **Tap tempo** button, and a
**Get song BPM** button that reads a tempo out of the loaded waveform — and it makes its
own click, so it runs with no file open at all; a click and a song are never audible
together.

```bash
sh cpp/build.sh --install          # cpp/dist/bin/zvuk
sh cpp/appimage.sh                # cpp/dist/zvuk-<version>-x86_64.AppImage
sh cpp/winbuild.sh                # cpp/dist/zvuk-<version>-win64.zip  (cross build)
./cpp/dist/zvuk-v0.9-x86_64.AppImage song.mp3
./cpp/dist/zvuk-v0.9-x86_64.AppImage          # or open the file from the window
```

- **[cpp/README.md](cpp/README.md)** - building, dependencies, controls, the
  saved-per-file settings and remembered window, how the AppImage and the Windows zip
  are put together, and the source layout.
- **[cpp/tests/run.sh](cpp/tests/run.sh)** - the test harnesses (`sh cpp/tests/run.sh --asan`).
- **[LICENSE](LICENSE)** - GPL-2.0-or-later.
- **[THIRD_PARTY.md](THIRD_PARTY.md)** - what the app links and why that fixes the licence.

There is no install step and no config daemon: settings (saved speeds and pitches,
the folder to start file dialogs in, window position and size - never below the
600x560 floor the waveform and the tools band need, the metronome's tempo
and meter) live in `~/.config/zvuk/settings.json` - `%APPDATA%\zvuk\settings.json` on
Windows - and desktop entries are only created by the AppImage's own "integrate"
action.

Copyright (C) 2026 Ivan Arsic.  Zvuk is free software under GPL-2.0-or-later,
with absolutely no warranty.  The seven audio files under `cpp/tests/data/` are
synthesised test tones, not recordings.
