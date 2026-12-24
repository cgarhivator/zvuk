// SPDX-License-Identifier: GPL-2.0-or-later
// SPDX-FileCopyrightText: 2026 Ivan Arsic
// Reads a beat out of an already decoded song: an onset envelope built from sub-band
// energy flux, then a comb of candidate periods scored by how much of the striking it
// explains and by how well its teeth stand on it.  No transform, no worker thread and
// nothing is cached, because the button that calls it is pressed once.

#pragma once

#include <string>
#include <vector>

// A hop is the grain the onset envelope is measured at: 512 frames is 11.6 ms at
// 44.1 kHz, about an eighth of a beat at 128 BPM, which is fine enough for a hit to
// land in one hop and coarse enough for a song to cost little to read.
constexpr int kTempoHop = 512;

// Both ends are the metronome's own range, so the detector can never suggest a BPM the
// app would refuse to run at.
constexpr double kTempoMinBpm = 30.0;
constexpr double kTempoMaxBpm = 250.0;

// Four seconds is the shortest span that measures a beat rather than its subdivision: two
// and a half seconds of a 96 BPM kit, read on their own, answer 192.8 BPM, where four
// seconds of the same recording answer 96.24 with 191.4 named beside it.  A minute is
// enough of any song, and a window longer than that is cut down rather than slowed up.
constexpr double kTempoMinSpan = 4.0;
constexpr double kTempoMaxSpan = 60.0;

// Tuning, out here so the harness can name the same numbers.
constexpr int kTempoMinRepeats = 3;          // beats a period needs inside the window
constexpr double kTempoMinFit = 0.45;        // fit an answer has to reach to be reported
constexpr double kTempoMinConfidence = 0.10; // how much better the answer fits than any unrelated grid

// A tempo, or bpm == 0.0 when the window has nothing to say.
struct TempoGuess {
  double bpm = 0.0;
  double confidence = 0.0;   // 0..1
  int strikes = 0;           // onsets the window held, 0 when the window was still
  long frames = 0;           // frames it actually read
  std::string alternate;     // the nearest half- or double-tempo reading, when there is one
};

// `mono` is single-channel samples at `sample_rate`; `first_frame` and `last_frame` pick
// the part of them to read, which need not start at the beginning of the song.  A window
// shorter than kTempoMinSpan is stretched forward as far as the samples go.
//
// Onsets cannot tell a beat from its own subdivision: a grid on the beats and a grid on the
// hi-hats both land on the same striking, and no score separates a song at 96 from the same
// song read at 192.  So the answer is the reading that explains the striking best, except
// that a half or a double of it which marks the striking too is the same answer at another
// grain, and among those `preferred_bpm` - the tempo the metronome is already running at -
// picks which one to keep.  `alternate` names the nearest such reading when it is not the
// answer, so the footer can say "128, or 64" instead of pretending the choice was certain.
TempoGuess estimate_bpm(const std::vector<float>& mono, int sample_rate, long first_frame,
                        long last_frame, double preferred_bpm = 120.0);

// A song is not one window: an intro, a break or a quiet verse can sit in front of the part
// that keeps time.  So a song is read in pieces this long, in order, and the answer is the
// piece that read most certainly rather than whichever piece comes first.
constexpr double kTempoScanWindow = 30.0;
constexpr int kTempoScanWindows = 8;  // four minutes of a song is enough to find its beat

// Pieces of one steady song read about equally well: thirty seconds of a 96 BPM kit answers
// 96.043 with 0.654 and the next thirty seconds the same tempo with 0.655.  So a later piece
// only takes the answer from an earlier one when it reads clearly better, by this much: a
// tenth of the certainty that kit reports, and over fifty times the gap between its own
// two pieces.  Without it a song that beats from its very first bar would have its answer
// credited to whichever middle piece measured a hair better.
constexpr double kTempoScanTie = 0.05;

// A reading and the piece of the song it was measured from.  guess.bpm == 0.0 when no piece
// of the song had anything to say.
struct TempoSpanGuess {
  TempoGuess guess;
  double start_seconds = 0.0;  // where in the song the answered piece began
};

// The same reading as estimate_bpm, taken over the song a piece at a time from
// start_seconds: kTempoScanWindows pieces of kTempoScanWindow seconds, each measured with
// estimate_bpm and each answering for itself.  A piece that answers nothing is passed over
// and the next one measured, which is what a song that only starts keeping time later on
// needs; `preferred_bpm` is held to the tempo it was given for every piece, so a reading
// found further in cannot drag the metronome's octave around by itself.  A tail shorter than
// kTempoMinSpan is not measured, and the song is not read past the last piece.
//
// The answer is the piece that read most certainly, with an earlier piece kept when a later
// one reads only marginally better (kTempoScanTie); start_seconds in the result is where in
// the song that piece began, so the footer can say where the reading came from.  Nothing
// is answered until a piece answers, and no answer is returned until the pieces that were
// measured are all measured.
TempoSpanGuess estimate_bpm_across_song(const std::vector<float>& mono, int sample_rate,
                                        double start_seconds = 0.0,
                                        double preferred_bpm = 120.0);
