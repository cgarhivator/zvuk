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
`no_audio=true` - except in `src/outputtest.cpp`, where the one player that is
allowed its real output device is never started, so the card it holds has
nothing to play and no harness is audible either way.  One consequence of the
dummy driver worth knowing when a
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
| `src/stress.cpp` | randomised speed/pitch/seek/loop hammering from the "UI" side while the feeder stretches (the pairing that used to segfault inside the old engine, and that Bungee's strict call order makes worth guarding just as much) |
| `src/titletest.cpp` | the window caption comes from the single `kAppName` definition in `src/appinfo.h` |
| `src/settingstest.cpp` | the settings store end to end: JSON round trip, key-is-filename (same name in another folder, different names apart), Player auto-save gated on `save_speed`/`save_pitch`, a corrupt file read as empty, `reset_all()`, and clicking the panel (rows, reset button, click outside, `S`, `Esc` closes the panel, and the **X** button in the top-right corner closes it too and then quits, its hit rect staying its own because a click in the same band beside it still seeks the waveform) through real SDL events, plus the help key: `F1` opens the overlay and takes the modal slot from the settings panel, plain `h` does nothing, and the remembered window geometry (`W`, stored on a size or move, restored on the next start, with `window_size_for` and `remembered_size_usable` checked as plain numbers no display is involved in - the 600x560 floor among them, where it is a clamp rather than a veto: a stored 900x500 still opens, at 900x560, and only a size with no usable number in it or one over this screen is passed over).  Its help section drives the scrolling column through real SDL events in a 700x560 window: the wheel moves the table one row and holds at both ends, a press on the thumb followed by mouse motion drags it, a press in the trough above or below the thumb pages a screenful, a click anywhere else closes the table, and a 1280x720 window shows all 24 rows with no bar drawn at all.  It also drives the four number rows as a user does: click a row and type digits (clamped to the row's range, including the skip step's 60 s ceiling, `Enter` and `Tab` commit, `Esc` cancels the edit and keeps the panel open, `S` or a click on another row commits first), `Backspace` deletes a typed digit, the `[-]`/`[+]` boxes step by one and hold at the ends of the range, and what the file holds afterwards is read back from disk.  Its key section drives the keys that carry no settings of their own: `L` brings up the load dialog (a cancelled `ZVUK_FILE_PICKER` stand-in proves the dialog ran and that a cancel leaves the file and its loop points alone), `K` and `Backspace` clear the loop points while plain `O` still marks the loop-out point, `P` toggles practice mode, `Left` and `Right` move the playhead by the whole seconds the **Skip step (sec)** row holds (the setting's own value changes the distance, both ends of the file stop the skip instead of wrapping it, and an arrow commits a number being typed before it skips), `Up` and `Down` carry every `+`/`-` step on the arrow keys - plain speed, `Ctrl` pitch and `Ctrl + Shift` fine pitch each read the value the mirrored key gives at the speed step the panel holds, and neither arrow moves the playhead nor commits a number being typed, and the retired `Ctrl + O` and `F5` do nothing.  Its practice section drives the **Practice** button and `P` through real SDL events too: the button sits between **Load** and **Settings**, the `PRACTICE:` line counts the repetitions, the ramp climbs with the percentages the rows hold (including step and ceiling typed in **while a run is going**, which apply from the next repetition), a waveform click leaves the rung alone, new loop points rewind to rep 1, a ceiling at or below the chosen speed holds that speed while the repetitions keep counting, switching off hands the chosen speed back, and a `Player` attached later (what **Load** does) inherits the mode.  Every file it writes is under `/tmp` |
| `src/storecheck.cpp`, `storecheck.sh` | settings-store format: the fixture is written by the C++ writer, read back by the C++ reader, and the summary is matched against the values documented in `src/settings.h` and against a fixed reference file; the six numbers (the percent steps, the seconds an arrow skips and the metronome's tempo and meter) are always written, a store that predates them reads them as defaults, a hand-edited number outside its range reads back clamped, and a missing file must read as empty |
| `src/opentest.cpp` | loading a file from inside the window: the Load button and `L` launch the dialog, an answer replaces the file the window shows (waveform, caption, loop bounds, the speed stored for that file's name), a cancel and an unreadable answer leave the current file alone.  Injected into `Ui` through `set_player()` and `set_loader()`, with a fake dialog and a fake picker |
| `src/pickertest.cpp`, `pickertest.sh` | the picker helper in `src/filepicker.cpp`: which desktop tool it picks, the command line it builds (the folder it starts in comes from the file that was open), and how an answer, a cancel, and a machine with no picker at all come back.  Stand-in picker scripts under `tmp/` keep it headless |
| `src/helpcheck.cpp` | the help table and the settings panel measured against a range of window sizes (1920x1080 down to the 600x560 minimum): the help table is **one scrolling column** - a box as wide as the widest key and description need, never stretched past that, never past the edge of the window, centered in it - a window with room for all 24 rows shows all of them and asks for no scrolling, a window too short for the table shows the rows its row pitch leaves room for and leaves out exactly as many rows as it can scroll down by, so the last row is always reachable; the row pitch stays between 4 and 7 px of air, the number of rows a short window shows does not depend on how wide it is, the key column is always as wide as the widest key so only description tails are ever cut, and descriptions stop short of the scrollbar, which costs description room only where it is drawn; the settings panel is as wide as its widest label, value, `[-]`/`[+]` column and hint, its stepper column sits between the number and the hint, a 600x560 window trims the panel to its own margin without moving a row, and a panel taller than the window is clamped to it (`modal_box_for`, `help_layout_for`, `help_scroll_max_for`, `settings_columns_for` as plain numbers, no window involved) |
| `src/decodertest.cpp` | every fixture decodes at its **own** sample rate and length (22.05 kHz and 48 kHz MP3s, mono and stereo, plus mono WAVs — the `mp3dec_ex_close()` before reading `dec.info` bug made every MP3 play at 44.1 kHz), and with peak normalisation that leaves headroom (`<= 0.90`, at the -1 dBFS target) so the stretcher's peak ring has room instead of clipping at once |
| `src/bypasstest.cpp` | 1.00x / 0 st plays **without** the stretcher at all: the whole file arrives bit-identical to the decoded input (n samples out for n in, no startup delay), pitch-only changes still retune the audio (440 Hz -> 494 Hz at +2 st) while the length is untouched, and four crossings back to 1.00x mid-file each leave **no hole** at the hand-over from the stretcher to the raw copy |
| `src/stereotest.cpp` | stereo end to end: a file with 1/3/4/5 channels folds to 1/2/2/2 by the documented rule (mean of the even channels on the left, of the odd ones on the right, peak kept at -1 dBFS), `Player` keeps two channels and counts **frames**, the waveform is the mono downmix it drew before, 1.00x hands back the interleaved decoded frames, and each stretched side matches the same side played through a plain mono `Player` - exactly for the correlated fixture (one source mixed to two levels, which is what real music is), within a documented bound for the deliberately uncorrelated pair of tones, because the stretcher shares its analysis between the channels.  Its 3-5 channel fixtures are written into `tmp/` |
| `src/toolstest.cpp` | the tools band `Tab` puts where the waveform is, driven through real SDL events: the band starts as the waveform and `Tab` swaps it (the bottom panel keeps its buttons, no settings row is mixed into the tools and the settings accessors report none of them), the two numbers each come with their own bar and their own `[-]`/`[+]`, the tempo bar spans 30–250 and the meter bar 1–13, and the parts do not overlap.  The numbers as a user reaches them: stepping holds at both ends, typing commits on `Enter` and on `Tab`, a typed value outside the range is clamped, `Escape` cancels a half-typed number instead of quitting; a bar takes the value wherever the press lands - both ends included - and holding it follows the cursor left and right without the release moving it again, while the bar drawn as a filled part of its track is the same value the box shows.  Tap tempo: one tap changes nothing, two taps give the tempo of that gap, a fresh burst gives its own, and a hesitation in an otherwise steady run is not counted as a beat.  And the two things that make it usable at all: **START runs the click with no file loaded** (its own clock produces clicks, and the clicks it counts are samples), `Space` on that band is the START button's key rather than play / pause - it runs the click with nothing loaded, stops it, and runs it again - and with a file open `START` pauses the player, takes the output and holds the file's place, `Space` stops the click, hands the output back without starting the file playing and leaves the band open, another `Space` on the band runs the click rather than the song, `Tab` away stops the click and leaves the file paused, where `Space` is play / pause again and continues from that place, opening another file stops the click and gives the new file the output, and closing the window stops the click.  And the fifth row: **Get song BPM** sits beside **START** - the same band height, to its right, wide enough to be a button - is dim and does nothing when no file is loaded (a click on it and `B` both leave the tempo where it was and start no click), and with a file open it reads a tempo out of the waveform the window actually has: a synthesised 128 BPM kit handed to the `Player` through the harness's own loader answers 128, the same bar synthesised at 96 BPM answers 192 with the click at 190 and 96 with it at 100 - `B` being driven for one of them - `data/test.wav` - which holds no beat grid - answers nothing and leaves the tempo exactly where it was, and a reading taken from one file is gone when a second one is opened while the tempo it set stays, and in every case the click did not start, the file did not start playing and the band is still open.  The `Metronome` here is built with `no_audio` so it opens no device, and the `Player` with `no_audio` too, so the handover is checked as state rather than as noise (`src/outputtest.cpp` is what checks the card); its `Settings` are pointed at throwaway files under `/tmp` |
| `src/metronometest.cpp` | the metronome clock and its clicks, pumped through `Metronome::render()` with `no_audio` so no sound card is involved, in the same 512 frame buffers miniaudio hands the callback: 130 BPM 4 beats over a minute gives exactly 130 clicks landing on the rounded beat grid with no drift, measured back as 130.0000 BPM from the gaps between them, with 33 accents one bar apart; every bar length 1 to 13 accents its own first beat at 250 BPM and nothing else; a click of ~1235 samples survives a 512 frame buffer whole rather than being cut at the edge, and `clicks()` agrees with the number of clicks that can actually be heard; `set_bpm()` mid-run re-anchors the next beat one full new period ahead, with no stutter, no extra click and no leftover of the old tempo; bpm 30-250 and beats 1-13 clamped; silence while stopped, and the downbeat on the very first block after `start()` |
| `src/bpmtest.cpp` | the tempo detector (`src/tempo.cpp`), against ground truth the harness itself synthesises: an ordinary rock bar - kick on 1 and 3, snare on 2 and 4, hat on every eighth - measured back at 96, 128, 150, 174 and 220 BPM, and the two traps a naive detector falls into: a bar whose only grid is the hi-hat subdivision must be read at the beat rather than at double the tempo, and a sparse kick must be read at the spacing the waveform really marks rather than at whatever the metronome happens to be running at.  Onsets genuinely cannot tell a beat from its own subdivision, so the harness pins the contract instead of an idealised number: among the half- and double-tempo readings of one striking the tempo the click is already at is the one kept - the same twelve seconds of a 60 BPM kit answer 120 to a click at 120 and 60 to a click at 60, and a 96 BPM kit answer 96 to a click at 100 and 192 to a click at 190 - while a reading that puts its clicks mostly in the gaps is a different claim and is not drifted to, and the nearest reading that marks the striking of its own is named as `alternate` (a 96 BPM kit names 192, the 220 BPM one names nothing).  Human timing a few milliseconds off, a second of punched silence in the middle, and drums under a pad that never stops all still measure their tempo; silence, a DC offset, a held tone, arrhythmic noise and a span too short to hold a bar produce no answer at all rather than a guess; the metronome's own click, rendered through `render()` with `no_audio` and folded to mono, is read back at the tempo it was set to; and a window rather than the whole file is measured where it is, with a window shorter than a beat grid needs taken as far into the song as the song goes - two and a half seconds of a 96 BPM kit is read at 96 rather than at the 192.8 its hi-hats alone suggest, which is what the four second floor is for.  Every fixture in `data/` is walked at the end, whole and from a third of the way in, for a repeatable answer inside the metronome's 30-250 rather than a particular number |
| `src/outputtest.cpp` | the output handover the metronome needs (`Player::pause_output()` / `Player::resume_output()`), in both directions and **under a thread that keeps calling `consume()` the way a sound card does**: a player that really holds its device gives it up and takes it back with the position held and nothing handed back audible; asking again while already handed over changes nothing; `resume_output()` opens the gate without starting the file on the listener's behalf; `toggle_play()` afterwards carries on from the held position rather than jumping.  The cardless case too, where the constructor's silent stand-in consumer is what paces the player: a whole give-and-take cycle leaves it silent and held, and a take-back with nothing to take back is harmless.  Plus the bar the tools panel depends on: a metronome pumped through `render()` beside a handed-over player still gives 12 beats of click in 3 s while the song holds.  These are timing bars, so it runs three times, and a `close_output_device()` that deadlocked against the callback it joins would hang until the harness timeout reports it.  Only a player that is never started is allowed a real output device here, so nothing is audible |
| `src/latencytest.cpp` | report only: how fast a speed change becomes audible, seek accuracy, loop bounds.  Each rate line starts from a known position, waits for the stream to settle at the speed that is set, and prints the speed it measured, because a window taken straight after a press still holds the handover transient |
| `src/ratetest.cpp` | report only: sustained playback rate at several speeds.  Each speed is measured over four consecutive windows and the settled one is the reported rate, so a slow first window says the transient has not finished rather than that the rate is wrong |
| `src/realtime.cpp` | the real-time bars, one per fixture, with a verdict: the harness drains the output queue the way `src/player.cpp`'s miniaudio callback does - one 512-frame period at a time, paced on a steady clock - so `consume()` coming back short is a hole a sound card would play, and the CPU over such a run is the cost of keeping up with a device.  Sustained runs at 1.00x (the raw copy), 1.01x, 2.00x and 4.00x; three runs where key presses land every 0.2-0.3 s **while the pace stays real time**, two of which cross the 1.00x seam in both directions; a seek probe that counts the periods with nothing queued, the periods of silence, and the time until the new position is audible; and the stretcher alone at the same 512-frame contract, which is the part of the cost the engine itself is responsible for.  Bars: no holes, sustained rate within 1% of the setting, under 250 ms CPU per played second, a seek audible within 0.15 s.  The numbers are what `cpp/README.md` quotes, so a failure here is a failure of what the README is allowed to claim |
| `src/headroom.cpp` | the overshoot trim (`Player::apply_headroom`) end to end, with a verdict.  It writes its own fixtures into `tmp/headroom/`: 26 s of stacked sawtooth partials - quiet / hot / quiet / hot / quiet, at 4 s, 8 s, 12 s and 20 s - as 22.05 kHz mono and 44.1 kHz stereo, written at peak 0.85.  Sustained coherent material is what measured worst over the engine renders documented in `src/player.cpp` (+12 to +14 dB in **peak** at 0.25-0.50x with the RMS unchanged), while struck and noise material barely overshoots at all, so the fixture is written to overshoot.  For each case it runs the same Player twice at the same speed, both paced like `src/realtime.cpp` paces its consumer - one with `ZVUK_HEADROOM=raw`, which switches the trim off - and compares the two takes sample for sample, so every number is an A/B of the same input rather than a claim about the engine.  Cases: 0.50x, 2.00x, 4.00x and pitch-only (+12 st at 1.00x) on the mono fixture, 2.00x on the stereo one, then unity, then 2.00x with the comfort ceiling moved down to -6 dB (mono) and -12 dB (stereo).  Bars: the untrimmed run really does overshoot (a case that does not is a broken fixture, not a pass); not one sample over full scale reaches the device; the gain sitting on the first period that goes over full scale is already below 1.0, which is the lookahead having seen the loud block coming rather than a reaction after the fact; no gain above unity; both sides of one stereo sample carry the same factor to within 0.01 dB, because the gain is picked from the loudest channel and applied to all of them; the cut never goes past the 12 dB cap; no period-to-period gain move bigger than the 6 dB the seed is allowed; no holes, sustained rate within 2% of the setting, under 30 ms CPU per played second - the trim keeps `src/realtime.cpp`'s contract rather than buying safety with dropouts.  The discontinuity bar is the one that matters for clicks, and it is measured as a **rate**: the gain each pair of neighbouring loud samples implies (trimmed over raw, on samples loud enough for the quotient to mean something) may travel 300 dB/s - `Player::trim_gain_slew`'s fastest slew - times the time between those two samples, with a 0.10 dB floor for samples that sit next to each other.  Steps in a period that was already over full scale untrimmed are exempt, because that is `Player::apply_headroom` clamping a block that would otherwise clip; a release across a quiet stretch is covered by the rate.  What is left is the step this bar exists to catch: a jump in a period that did not need one.  Unity bars: nothing over full scale, the gain never moved, and every frame bit-identical to the untrimmed run, because at 1.00x / 0 st the raw copy never consults the trim.  What it reports rather than bars: the peak, RMS and **crest factor** of the same span in the file, in the untrimmed take and in the trimmed one - the trim bounds the peak while the crest survives, which is why the fix has to be a gain and not a limiter; the CPU the trim itself adds, printed per case as the gap between the two paced takes of the same input (`trim adds N ms`), next to the trimmed take's own `ms per played second`; and the level a stretch is held at for the rest of the run once its loudest overshoot has passed - 2.00x on the same fixture with the comfort ceiling moved down, reported as `periods left below the untrimmed peak N of M`, where the second figure counts how many of those `N` sit in periods whose own untrimmed peak was already under the ceiling (`cut_periods_quiet`): the cut one measured peak asked for, still held through periods that on their own needed nothing, which is a level being held rather than a limiter being released.  The trim's constants are repeated in the harness rather than read from `src/common.h`, because a bar on a constant taken from the same header as the constant is no bar at all |

## Starting the program the way a desktop does (`appcheck.sh`)

The other harnesses link library objects; this one drives the finished
`cpp/build/zvuk` binary through the ways it can start and what it draws, because "running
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
* with **`--show-tools`** the tools band is what the finished program draws, rather than
  a harness that builds a `Ui` of its own: the band over a loaded file is not the waveform
  it replaces, the band with no file in it is not the band with one (which is the shape
  where **START** and **Get song BPM** are both dim and asking for nothing), and the same
  session draws the same band twice;
* with the **window setting** on, a stored size and place are the ones the window
  opens at (read out of the dump's BMP header), a height stored by a build that
  predates the 560 px floor comes back at the floor with its width and place kept,
  a place that no longer lands on a display is dropped while the size is kept, and a
  session that remembers writes both back; with it off, a stored size is ignored and
  nothing about the window is written.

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

* `src/storecheck.cpp write <path>` writes a fixture (two toggles, the six stored
  numbers, the folder last opened, the "remember window" toggle with a size and
  place, two file keys, one entry with only a pitch) with the C++ writer;
  `storecheck read <path>` prints any store in a canonical, diffable form.
* `storecheck.sh` writes the fixture, reads it back, and compares the summary with
  the values documented in `cpp/src/settings.h`.  A missing file must read as
  empty, not as defaults; a store written **before** the window setting and the
  panel numbers existed must read as defaults of its own (`remember_window` off, no
  geometry, every number its own default) rather than as a broken file; the six
  numbers are in the file every time, while a store with nothing worth remembering
  must not carry the `last_dir` or `window` keys at all; and every number of a
  hand-edited file that sits outside its range - including the metronome's, whose
  range comes from `src/metronome.h` - reads back clamped.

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
  multi-channel and correlated fixtures into `tmp/`, and `headroom` writes its
  overshoot fixtures into `tmp/headroom/`; both are generated by the harness that
  runs them, so nothing about them is committed.
* The suite is quiet.  The old engine's
  `WARNING: reconfigure(): window allocation required in realtime mode` line on the
  first speed change is gone; Bungee prints nothing while it streams.  A
  `FATAL: stretcher functions called in the wrong order` line in any of this output
  means the seam in `src/stretcher.cpp` is broken, not the test.
* `zeroui.cpp` writes `zero_panel.bmp` into the current directory.
