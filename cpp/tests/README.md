<!-- SPDX-License-Identifier: GPL-2.0-or-later -->
<!-- SPDX-FileCopyrightText: 2026 Ivan Arsic -->

# Zvuk tests

Headless harnesses for the C++ player.  They link the objects cmake builds in
`cpp/build`, so they always test the current sources.

```sh
sh cpp/tests/run.sh            # configure/build cpp/, run every pass/fail harness
sh cpp/tests/run.sh --all      # also the latency and sustained-rate reports
sh cpp/tests/run.sh --asan     # also stress + seekrace + settings with AddressSanitizer
sh cpp/tests/racecheck.sh      # prove the seek fix: the pre-fix sources must FAIL
sh cpp/tests/storecheck.sh     # prove the settings store matches the documented layout
sh cpp/tests/appcheck.sh       # the built binary: no argument, a file argument, the Load dialog
```

Nothing needs a display or a sound card: `SDL_VIDEODRIVER=dummy`,
`SDL_AUDIODRIVER=dummy` are set by the scripts and `Player` is built with
`no_audio=true`.  One consequence of the dummy driver worth knowing when a
harness looks at window size: it reports a stand-in 1024x768 "display", so
`Ui::default_window_size()` (the 75%-wide, 50%-tall default) skips it and the
dumped frames keep the historical 1280x720, while `settingstest` checks that rule
against a real display list and `helpcheck` checks the overlay layout as plain
numbers.  Compiled harnesses go to `bin/`, run logs to
`tmp/`, and both directories are safe to delete.  `run.sh` exits non-zero if any
harness fails.

Run them from any working directory: each script finds `cpp/` through its own
location, and the compile/link flags for the hand-linked objects come from
`tests/flags.sh`, which asks `cpp/deps.sh` for the dependency prefix (nothing
here hardcodes a machine path).

## Harnesses

| source | checks |
| --- | --- |
| `src/speedladder.cpp` | `+`/`-` walk fixed steps anchored at 1.00 (1.00, 1.03 ... 4.00 / 0.97 ... 0.25) with no float drift, clamps at both ends, pitch untouched, and the same ladder when the step comes from the settings (`Player::bump_speed(delta, step)`, including a step outside the usable range) |
| `src/practicetest.cpp` | practice mode driven straight on the Player, wrapping a segment by hand and counting both the rep number and the output samples each rung comes out at: the ladder climbs one configured step per repetition, the ceiling holds it and a ceiling below the chosen speed never pulls that speed down, `seek()` leaves the rung in place, a hand press re-anchors the ramp at the speed now playing, new loop points rewind it to rep 1, switching off hands the chosen speed back and switching on starts again at rep 1, and a ramped speed is never written to the settings file even with `save_speed` on |
| `src/zerotest.cpp` | the `0` / numpad-0 reset returns to exactly 1.00x and 0 semitones from anywhere on the ladder, and `+`/`-` continue from 1.00x |
| `src/zeroui.cpp` | same reset driven through the real SDL key path (dummy video), dumps `zero_panel.bmp` showing the panel after the reset |
| `src/resettest.cpp` | `r`, `i`/`o`/`k` and replay-after-end semantics: 8 scenarios (A-H) covering loop-in/loop-out combinations and the EOF replay point |
| `src/seekrace.cpp` | rapid seeks while the feeder is mid-block: playback keeps running at the new position, and play-after-EOF restarts from the right point |
| `src/stress.cpp` | randomised speed/pitch/seek/loop hammering from the "UI" side while the feeder stretches (the old Rubber Band reconfigure segfault) |
| `src/titletest.cpp` | the window caption comes from the single `kAppName` definition in `src/appinfo.h` |
| `src/settingstest.cpp` | the settings store end to end: JSON round trip, key-is-filename (same name in another folder, different names apart), Player auto-save gated on `save_speed`/`save_pitch`, a corrupt file read as empty, `reset_all()`, and clicking the panel (rows, reset button, click outside, `S`, `Esc` closes the panel before quitting) through real SDL events, plus the help key: `F1` opens the overlay and takes the modal slot from the settings panel, plain `h` does nothing, and the remembered window geometry (`W`, stored on a size or move, restored on the next start, with `window_size_for` and `remembered_size_usable` checked as plain numbers no display is involved in).  It also drives the three number rows as a user does: click a row and type digits (clamped to the row's range, `Enter` and `Tab` commit, `Esc` cancels the edit and keeps the panel open, `S` or a click on another row commits first), `Backspace` deletes a typed digit, the `[-]`/`[+]` boxes step by one and hold at the ends of the range, and what the file holds afterwards is read back from disk.  Its key section drives the keys that carry no settings of their own: `L` brings up the load dialog (a cancelled `ZVUK_FILE_PICKER` stand-in proves the dialog ran and that a cancel leaves the file and its loop points alone), `K` and `Backspace` clear the loop points while plain `O` still marks the loop-out point, `P` toggles practice mode, and the retired `Ctrl + O` and `F5` do nothing.  Its practice section drives the **Practice** button and `P` through real SDL events too: the button sits between **Load** and **Settings**, the `PRACTICE:` line counts the repetitions, the ramp climbs with the percentages the rows hold (including step and ceiling typed in **while a run is going**, which apply from the next repetition), a waveform click leaves the rung alone, new loop points rewind to rep 1, a ceiling at or below the chosen speed holds that speed while the repetitions keep counting, switching off hands the chosen speed back, and a `Player` attached later (what **Load** does) inherits the mode.  Every file it writes is under `/tmp` |
| `src/storecheck.cpp`, `storecheck.sh` | settings-store format: the fixture is written by the C++ writer, read back by the C++ reader, and the summary is matched against the values documented in `src/settings.h` and against a fixed reference file; a missing file must read as empty |
| `src/opentest.cpp` | loading a file from inside the window: the Load button and `L` launch the dialog, an answer replaces the file the window shows (waveform, caption, loop bounds, the speed stored for that file's name), a cancel and an unreadable answer leave the current file alone.  Injected into `Ui` through `set_player()` and `set_loader()`, with a fake dialog and a fake picker |
| `src/pickertest.cpp`, `pickertest.sh` | the picker helper in `src/filepicker.cpp`: which desktop tool it picks, the command line it builds (the folder it starts in comes from the file that was open), and how an answer, a cancel, and a machine with no picker at all come back.  Stand-in picker scripts under `tmp/` keep it headless |
| `src/helpcheck.cpp` | the help table and the settings panel measured against a range of window sizes (1920x1080 down to the 600x400 minimum): the box is never bigger than the window, the help table keeps **one** column at the default 1440x720 window so its descriptions sit at the width they measured, splits to two columns only when one column cannot fit, and both gaps hit their floors before any description loses pixels; the settings panel is as wide as its widest label, value and hint, so a hint has room at its natural width (`modal_box_for`, `help_layout_for`, `settings_columns_for` as plain numbers, no window involved) |
| `src/decodertest.cpp` | every fixture decodes at its **own** sample rate and length (22.05 kHz and 48 kHz MP3s, mono and stereo, plus mono WAVs — the `mp3dec_ex_close()` before reading `dec.info` bug made every MP3 play at 44.1 kHz), and with peak normalisation that leaves headroom (`<= 0.90`, at the -1 dBFS target) so Rubber Band's ~1 dB ring cannot clip |
| `src/bypasstest.cpp` | 1.00x / 0 st plays **without** Rubber Band: the whole file arrives bit-identical to the decoded input (n samples out for n in, no startup delay), pitch-only changes still retune the audio (440 Hz -> 494 Hz at +2 st) while the length is untouched, and four crossings back to 1.00x mid-file each leave **no hole** at the hand-over from the stretcher to the raw copy |
| `src/stereotest.cpp` | stereo end to end: a file with 1/3/4/5 channels folds to 1/2/2/2 by the documented rule (mean of the even channels on the left, of the odd ones on the right, peak kept at -1 dBFS), `Player` keeps two channels and counts **frames**, the waveform is the mono downmix it drew before, 1.00x hands back the interleaved decoded frames, and each stretched side matches the same side played through a plain mono `Player` - exactly for the correlated fixture (one source mixed to two levels, which is what real music is), within a documented bound for the deliberately uncorrelated pair of tones, because Rubber Band shares its analysis between the channels.  Its 3-5 channel fixtures are written into `tmp/` |
| `src/latencytest.cpp` | report only: how fast a speed change becomes audible, seek accuracy, loop bounds |
| `src/ratetest.cpp` | report only: sustained playback rate at several speeds (error should stay under ~1%) |

## Starting the program the way a desktop does (`appcheck.sh`)

The other harnesses link library objects; this one drives the finished
`cpp/build/zvuk` binary through the three ways it can start, because "running
the executable alone opens the player" and "the dialog opens in the folder of
the file that was open" are properties of the whole program:

* with **no** argument it opens a window instead of refusing to start, exits
  cleanly, and still prints the same console message (including the line about
  no default file);
* with a **file** argument the file opens as it always did, and its folder is
  the one stored for the next dialog;
* with a **stand-in picker** on `PATH` (`tmp/app/fakepicker.sh`, which records
  the arguments it was given) the Load button's dialog brings that file into
  the window that started empty, an empty answer (a cancel) leaves the window
  as it was, and a machine with no zenity or kdialog reports that on the console
  and inside the window without crashing;
* with the **window setting** on, a stored size and place are the ones the window
  opens at (read out of the dump's BMP header), a place that no longer lands on a
  display is dropped while the size is kept, and a session that remembers writes
  both back; with it off, a stored size is ignored and nothing about the window is
  written.

Each case runs under `HOME=tmp/app/home` with `--settings-path` pointing at a
throwaway file, so nothing reaches the settings of the machine running the
tests, and `--dump-frame` compares what the window shows: the frame reached
through the dialog and the frame reached by naming the same file on the command
line have to be the same image, so the dialog cannot leave a half-loaded file,
a stale waveform, or the previous caption behind.  `SDL_VIDEODRIVER=dummy`
keeps it headless: the real window code runs, it just draws to a null driver.
The window-size checks therefore measure the fallback an unmeasurable display
gets (the dummy driver reports a stand-in 1024x768 screen, which `ui.cpp`
deliberately does not size a window from); the 75% arithmetic itself is checked
as a plain function in `settingstest`.

## The race proof (`racecheck.sh`)

The seek fix (clearing the "input finished" flag on a seek/loop-back, plus the
"position moved while this block was in the engine" guard) is only meaningful if
the tests fail without it.  `racecheck.sh` derives pre-fix copies from the live
sources automatically:

* `cpp/src/player.cpp` with the `final_fed_ = false;` resets in
  `seek()`/`loop_back_locked()` removed (the feeder's own reset is kept, since
  without it the queue never refills) and the moved-guard replaced by
  `if (false)`.  A second variant also drops the feeder's reset.

Each variant runs three times: the current code must be **clean**, the pre-fix
copy must **fail**.  The fix lines are found by their shape, and if they are not
where the script expects them it aborts with a message instead of deriving a copy
that passes for the wrong reason.

## The settings store proof (`storecheck.sh`)

The store layout is documented in `cpp/README.md` and written by
`cpp/src/settings.cpp`.  The proof is that the writer and the reader agree on it:

* `src/storecheck.cpp write <path>` writes a fixture (two toggles, the folder last
  opened, the "remember window" toggle with a size and place, two file keys, one
  entry with only a pitch) with the C++ writer;
  `storecheck read <path>` prints any store in a canonical, diffable form.
* `storecheck.sh` writes the fixture, reads it back, and compares the summary with
  the values documented in `cpp/src/settings.h`.  A missing file must read as
  empty, not as defaults; a store written **before** the window settings existed
  must read as defaults of its own (`remember_window` off, no geometry) rather than
  as a broken file; and a store with nothing worth remembering must not carry the
  `last_dir` or `window` keys at all.

`run.sh` runs this as part of every suite, including under `--asan`.

## Notes

* Timing scenarios tolerate ~0.1-0.15 s of drift per stage (`Ui::run(seconds)`
  waits a little long under the dummy driver), so assertions use wide bounds.
* `data/` holds the fixtures: `test.wav` and `test.mp3` (6 s, 44.1 kHz mono),
  `long22.wav` (60 s, 22.05 kHz mono), `sr22050.mp3`, `sr48000.mp3` and
  `sr48000_st.mp3` (2 s each at their own rate, the last one stereo), and
  `stereo_lr.wav` (4 s stereo: a 440 Hz tone on the left, a 1310 Hz tone on the
  right - deliberately uncorrelated).  Every one of them is a synthesised tone,
  not a recording, so the suite works the same on any machine (see
  `THIRD_PARTY.md`).  The stereo harness writes its own
  multi-channel and correlated fixtures into `tmp/`.
* The `RubberBand: WARNING: reconfigure(): window allocation required in
  realtime mode` line is expected on the first speed/pitch change.
* `zeroui.cpp` writes `zero_panel.bmp` into the current directory.
