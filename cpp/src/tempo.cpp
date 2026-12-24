// SPDX-License-Identifier: GPL-2.0-or-later
// SPDX-FileCopyrightText: 2026 Ivan Arsic
// Beat detection out of an already decoded song.  The envelope is a spectral flux: the
// rise of energy in four bands from bass to sizzle, measured every hop and cleared of
// the level it is sitting on.  The tempo is then a comb of teeth, scored by how much of
// the striking it explains and by how well its teeth stand on it.  No transform and no
// thread: the button that asks for this is pressed once.

#include "tempo.h"

#include <algorithm>
#include <cmath>
#include <vector>

namespace {

// Bass, low mid, high mid and sizzle.  A kick lives in the first, a hi-hat in the last,
// and an envelope that only watched the whole spectrum would be written by the loudest
// instrument in the song rather than by the beat.
constexpr int kBandCount = 4;
constexpr double kBandCutoffs[kBandCount] = {110.0, 440.0, 1760.0, 7040.0};

// A beat has to be repeated before it is a beat, and a window has to hold enough of
// them for the repetition to be seen rather than guessed.
constexpr int kMinRepeatsInWindow = 4;

// The onset envelope is cleared of a running median: a loud section raises the whole
// envelope, and a beat has to stand out of it rather than out of silence.
constexpr int kMedianReach = 15;  // hops each way, about 175 ms

// Strikes, and how close a tooth has to stand to one to count.
constexpr double kStrikeLevelFactor = 2.0;  // a strike is this much above the level around it
constexpr double kStrikeMinHeight = 0.03;   // ... and at least this tall in its own right
constexpr int kStrikeMinGap = 2;            // hops, so one hit is not counted twice
constexpr int kStrikeReach = 3;             // a tooth this far from a strike is on it
constexpr double kStrikeReachPart = 0.12;   // ... or within this share of the period

// How many teeth a comb is allowed to have before it is said to be filling space rather
// than keeping time, as a multiple of the average height of a strike.  Above this the
// comb is credited with landing on hits it is only grazing, which is how a subdivision
// used to out-score the beat it subdivided.
constexpr double kWeightCap = 1.25;

// Autocorrelation: structure a period has to carry before it counts as a pulse, and a
// limit on how many periods are worth measuring.
constexpr double kMinStructure = 0.10;
constexpr double kMinStructureShare = 0.10;  // ... or this share of the strongest one
constexpr int kMaxPeaks = 24;

// Periods are not whole hops: 128 BPM at this hop size is 40.4 hops.  Peaks in the
// correlation are coarse, then walked finely around themselves.
constexpr double kScanStep = 1.0 / 16.0;
constexpr double kScanReach = 1.5;
constexpr double kRefineStep = 1.0 / 64.0;

// A grid has a tooth on the onsets, so its phase is taken from them: a few spread
// across the window, each nudged a hop either way for the width of a strike.  Each of them
// is tried again a strike or two later, because a grid standing at twice the spacing of the
// hits sits either on the even hits or on the odd ones, and only one of those is on the
// kick rather than on the hi-hat between kicks.
constexpr int kPhaseProbes = 6;
constexpr int kPhaseStrikes = 3;
constexpr double kPhaseNudge = 1.0;

// How far a period may move when it is fitted to the strikes it lands on before that counts
// as a different claim rather than a tighter reading of the same one.
constexpr double kRefineReach = 0.1;

// A half or double of the answer is the same reading at another grain, which onsets genuinely
// cannot tell apart.  It counts as that reading when its teeth land on strikes (a grid whose
// beats mostly fall in between is a different claim, not a coarser one) and when it marks a
// fair share of the striking (a grid that catches a quarter of the hits is not marking the
// pattern, it is catching an accident).  A quarter-tempo reading of a half-tempo song reaches
// recall by having its teeth land on alternate beats, which is exactly the case here.
constexpr double kOctaveAccAccept = 0.70;
constexpr double kOctaveRecallAccept = 0.45;

// The one case the rule above is too strict for: a window in which nothing marks the
// striking, where the best reading is a guess rather than a claim.  A sparse recording
// genuinely cannot tell its beat from its own subdivision, so there its exact half and
// double join the family and the metronome's tempo picks which grain to play.  An octave
// that is merely near, or that carries much less of the striking than the guess it is a
// relative of, still stays out.
constexpr double kOctaveExact = 0.02;   // an exact half or double, not merely near one
constexpr double kThinFitShare = 0.5;   // how much of a thin reading's fit an octave needs

// A window with no movement in it has no tempo, and no amount of comb scoring will make
// one honest.  A held note or a drone is exactly that: loud, but nothing struck.
constexpr double kTempoMinFlux = 0.01;
constexpr double kTempoMinPeakRatio = 3.0;

// One-pole lowpass, the whole "filter bank" this detector has.
struct Lowpass {
  double state = 0.0;
  double alpha = 0.0;

  void reset(double cutoff_hz, int rate) {
    const double nyquist = (double)rate * 0.5;
    const double cutoff = std::min(cutoff_hz, nyquist * 0.9);
    alpha = cutoff > 0.0 ? 1.0 - std::exp(-2.0 * M_PI * cutoff / (double)rate) : 1.0;
    state = 0.0;
  }

  void advance(double sample) { state += alpha * (sample - state); }
};

struct Envelope {
  int hops = 0;
  double hop_s = 0.0;
  std::vector<float> values;
  std::vector<int> strike_at;
  std::vector<float> strike_weight;
  double level = 0.0;        // average height of the envelope
  double peak = 0.0;
  double strike_level = 0.0; // how tall a hop has to be to count as a strike
  double strike_mean = 0.0;
  double strike_total = 0.0;

  // Energy of each band in each hop, which is what the flux is made of and what has to
  // be normalised band by band: sizzle carries far more energy than bass in most songs.
  std::vector<double> band_energy;  // kBandCount * hops
  std::vector<double> band_scale;   // kBandCount

  void build(const float* samples, long first, long last, int rate) {
    hop_s = (double)kTempoHop / (double)rate;
    hops = (int)((last - first) / kTempoHop);
    if (hops < 2) {
      hops = 0;
      return;
    }
    values.assign((size_t)hops, 0.0f);
    band_energy.assign((size_t)kBandCount * (size_t)hops, 0.0);
    band_scale.assign((size_t)kBandCount, 0.0);

    Lowpass lp[kBandCount];
    for (int b = 0; b < kBandCount; ++b) {
      lp[b].reset(kBandCutoffs[b], rate);
    }
    for (int h = 0; h < hops; ++h) {
      double sum[kBandCount] = {0.0, 0.0, 0.0, 0.0};
      const long base = first + (long)h * kTempoHop;
      for (int i = 0; i < kTempoHop; ++i) {
        const double s = (double)samples[base + i];
        for (int b = 0; b < kBandCount; ++b) {
          lp[b].advance(s);
        }
        for (int b = 0; b < kBandCount; ++b) {
          const double next = b + 1 < kBandCount ? lp[b + 1].state : 0.0;
          sum[b] += std::fabs(lp[b].state - next);
        }
      }
      for (int b = 0; b < kBandCount; ++b) {
        band_energy[(size_t)b * (size_t)hops + (size_t)h] = sum[b] / (double)kTempoHop;
        band_scale[(size_t)b] += sum[b] / (double)kTempoHop;
      }
    }
    for (int b = 0; b < kBandCount; ++b) {
      band_scale[(size_t)b] /= (double)hops;
      if (band_scale[(size_t)b] < 1e-12) {
        band_scale[(size_t)b] = 1e-12;
      }
    }

    // Flux: what each band gained in this hop, in units of that band's own average.
    std::vector<float> flux((size_t)hops, 0.0f);
    for (int h = 1; h < hops; ++h) {
      double gain = 0.0;
      for (int b = 0; b < kBandCount; ++b) {
        const double now = band_energy[(size_t)b * (size_t)hops + (size_t)h] / band_scale[(size_t)b];
        const double was = band_energy[(size_t)b * (size_t)hops + (size_t)(h - 1)] / band_scale[(size_t)b];
        if (now > was) {
          gain += now - was;
        }
      }
      flux[(size_t)h] = (float)gain;
    }

    // Subtract a running median: the level the hits are sitting on.
    std::vector<float> window((size_t)(2 * kMedianReach + 1));
    for (int h = 0; h < hops; ++h) {
      const int low = std::max(0, h - kMedianReach);
      const int high = std::min(hops - 1, h + kMedianReach);
      size_t n = 0;
      for (int i = low; i <= high; ++i) {
        window[n++] = flux[(size_t)i];
      }
      std::nth_element(window.begin(), window.begin() + (long)(n / 2), window.begin() + (long)n);
      const double baseline = (double)window[n / 2];
      const double v = (double)flux[(size_t)h] - baseline;
      values[(size_t)h] = (float)(v > 0.0 ? v : 0.0);
    }

    for (int h = 0; h < hops; ++h) {
      level += (double)values[(size_t)h];
      peak = std::max(peak, (double)values[(size_t)h]);
    }
    level /= (double)hops;
    strike_level = std::max(kStrikeMinHeight, kStrikeLevelFactor * level);
    collect_strikes();
    if (!strike_at.empty()) {
      strike_mean = strike_total / (double)strike_at.size();
    }
  }

  void collect_strikes() {
    for (int h = 1; h + 1 < hops; ++h) {
      const float v = values[(size_t)h];
      if (v < strike_level) {
        continue;
      }
      if (v < values[(size_t)(h - 1)] || v < values[(size_t)(h + 1)]) {
        continue;  // the middle of a strike, not the top of it
      }
      if (!strike_at.empty() && h - strike_at.back() < kStrikeMinGap) {
        continue;
      }
      strike_at.push_back(h);
      strike_weight.push_back(v);
      strike_total += v;
    }
  }

  // The height of the strike nearest this position, or nothing if it is a gap.
  float weight_near(double position) const {
    const int hop = (int)std::lround(position);
    const auto it = std::lower_bound(strike_at.begin(), strike_at.end(), hop - kStrikeReach);
    float best = 0.0f;
    for (auto i = it; i != strike_at.end() && *i <= hop + kStrikeReach; ++i) {
      const float w = strike_weight[(size_t)(i - strike_at.begin())];
      if (w > best) {
        best = w;
      }
    }
    return best;
  }

  double bpm_of(double lag_hops) const { return 60.0 / (lag_hops * hop_s); }
  double lag_of(double bpm) const { return 60.0 / (bpm * hop_s); }
};

// How well a comb of teeth standing at this phase and period matches the strikes.
//
// recall counts strikes: the share of them that some tooth lands on, so a comb at half
// the tempo, which passes over every other hit, cannot make up for the hits it skips by
// standing on the loud ones.
// accuracy is what a tooth that lands is standing on, against the height of an average
// strike, so a comb that spreads spare teeth into the gaps pays for them, and one that
// cherry-picks the loudest hits is capped.
// The product is the fit: a comb scores well only by landing, and by landing on most of
// what there is.
struct CombScore {
  double accuracy = 0.0;
  double recall = 0.0;
  double fit = 0.0;
  int teeth = 0;
  double phase = 0.0;
};

CombScore comb_score(const Envelope& env, double phase, double period) {
  CombScore score;
  if (period <= 0.0 || env.strike_at.empty()) {
    return score;
  }
  // Measured between the first strike and the last: a song that starts in silence is not
  // a song with extra beats in it.
  const double first = (double)env.strike_at.front();
  const double last = (double)env.strike_at.back();
  const double reach = std::min((double)kStrikeReach, std::max(1.0, kStrikeReachPart * period));

  double captured = 0.0;
  double steps = std::ceil((first - phase) / period);
  if (steps < 0.0) {
    steps = 0.0;
  }
  for (double pos = phase + steps * period; pos <= last + reach; pos += period) {
    if (pos < first - reach) {
      continue;
    }
    ++score.teeth;
    captured += (double)env.weight_near(pos);
  }
  if (score.teeth < kTempoMinRepeats) {
    return score;
  }
  int landed = 0;
  for (int hop : env.strike_at) {
    const double near = std::round((hop - phase) / period);
    const double tooth = phase + near * period;
    if (std::fabs(tooth - (double)hop) <= reach) {
      ++landed;
    }
  }
  score.accuracy = std::min(kWeightCap, captured / ((double)score.teeth * env.strike_mean));
  score.recall = (double)landed / (double)env.strike_at.size();
  score.fit = score.accuracy * score.recall;
  score.phase = phase;
  return score;
}

CombScore best_comb(const Envelope& env, double period) {
  CombScore best;
  const size_t count = env.strike_at.size();
  const int probes = std::min(kPhaseProbes, (int)count);
  for (int p = 0; p < probes; ++p) {
    const size_t pick = probes > 1 ? (size_t)((double)p * (double)(count - 1) / (double)(probes - 1)) : 0;
    for (int offset = 0; offset < kPhaseStrikes; ++offset) {
      const size_t index = std::min(count - 1, pick + (size_t)offset);
      const double anchor = (double)env.strike_at[index];
      double base = std::fmod(anchor, period);
      if (base < 0.0) {
        base += period;
      }
      for (int nudge = -1; nudge <= 1; ++nudge) {
        double phase = base + (double)nudge * kPhaseNudge;
        if (phase < 0.0) {
          phase += period;
        }
        if (phase >= period) {
          phase -= period;
        }
        const CombScore score = comb_score(env, phase, period);
        if (score.fit > best.fit) {
          best = score;
        }
      }
    }
  }
  return best;
}

// A comb that lands is a straight line through the strikes it lands on, so the line is
// fitted to them: least squares over beat number against hop.  Correlation peaks are a
// whole hop wide, and a hop at this grain is two BPM at 128, which is the difference
// between a useful answer and a metronome the user has to fight.
void refine_to_strikes(const Envelope& env, double& period, CombScore& score) {
  if (period <= 0.0 || env.strike_at.size() < 3 || score.teeth < kTempoMinRepeats) {
    return;
  }
  const double reach = std::min((double)kStrikeReach, std::max(1.0, kStrikeReachPart * period));
  double count = 0.0, sum_n = 0.0, sum_h = 0.0;
  for (int hop : env.strike_at) {
    const double n = std::round((hop - score.phase) / period);
    if (std::fabs(score.phase + n * period - (double)hop) > reach) {
      continue;
    }
    ++count;
    sum_n += n;
    sum_h += (double)hop;
  }
  if (count < 3.0) {
    return;  // two strikes define any line, which is not a tempo
  }
  const double mean_n = sum_n / count;
  const double mean_h = sum_h / count;
  double spread = 0.0, slope = 0.0;
  for (int hop : env.strike_at) {
    const double k = std::round((hop - score.phase) / period);
    if (std::fabs(score.phase + k * period - (double)hop) > reach) {
      continue;
    }
    const double dn = k - mean_n;
    spread += dn * dn;
    slope += dn * ((double)hop - mean_h);
  }
  if (spread < 1e-9) {
    return;
  }
  const double fitted = slope / spread;
  if (!(fitted > 0.0) || std::fabs(fitted - period) > kRefineReach * period) {
    return;  // a fit this far from the measured peak is a different claim
  }
  const CombScore better = comb_score(env, mean_h - mean_n * fitted, fitted);
  if (better.fit >= 0.9 * score.fit) {
    period = fitted;
    score = better;
  }
}

// Autocorrelation of the onset envelope only, so this stays a small fixed-size problem
// whatever the song: correlation is over the window, not over the file.
std::vector<double> autocorrelation(const Envelope& env, int min_lag, int max_lag) {
  std::vector<double> acf((size_t)(max_lag - min_lag + 1), 0.0);
  double energy = 0.0;
  for (float v : env.values) {
    energy += (double)v * (double)v;
  }
  if (energy <= 1e-12) {
    return acf;
  }
  for (int lag = min_lag; lag <= max_lag; ++lag) {
    double sum = 0.0;
    for (int h = 0; h + lag < env.hops; ++h) {
      sum += (double)env.values[(size_t)h] * (double)env.values[(size_t)(h + lag)];
    }
    acf[(size_t)(lag - min_lag)] = sum / energy;
  }
  return acf;
}

struct Candidate {
  CombScore score;
  double period = 0.0;
  double structure = 0.0;
};

bool octave_like(double a, double b) {
  const double steps = std::fabs(std::log2(a / b));
  return std::fabs(steps - std::round(steps)) < 0.12;  // a doubling or a halving, or that near
}

// Whether one period is a genuine half or double of another rather than merely inside the
// octave halo of it.  The octaves this detector seeds are exact; a peak refined onto a
// neighbouring grid can land near an octave without being the same claim at another grain.
bool whole_octave(double a, double b) {
  const double steps = std::log2(a / b);
  const double grain = std::round(steps);
  return std::fabs(grain) >= 1.0 && std::fabs(steps - grain) < kOctaveExact;
}

bool same_period(double a, double b) { return std::fabs(a - b) < std::max(1.0, 0.02 * b); }

// Whether a comb of this period stands on the striking itself rather than on a grid with
// spare teeth in the gaps.  A reading that does is the same beat at another grain; one
// that does not is a different claim, and neither the metronome's tempo nor the footer's
// parenthetical should pretend otherwise.
bool marks_the_strikes(const CombScore& score) {
  return score.accuracy >= kOctaveAccAccept && score.recall >= kOctaveRecallAccept;
}

// A peak in the correlation is a whole hop wide, so it is walked at a sixteenth of a
// hop and then fitted to the strikes it lands on.
Candidate follow_peak(const Envelope& env, double peak, int min_lag, int max_lag, double structure) {
  Candidate best;
  const double low = std::max((double)min_lag, peak - kScanReach);
  const double high = std::min((double)max_lag, peak + kScanReach);
  for (double lag = low; lag <= high; lag += kScanStep) {
    CombScore score = best_comb(env, lag);
    double period = lag;
    refine_to_strikes(env, period, score);
    if (score.fit > best.score.fit) {
      best.score = score;
      best.period = period;
      best.structure = structure;
    }
  }
  return best;
}

// Every comb has relatives at half and at double its period.  They are measured because
// the reading that is reported is the finest one the onsets support, and a peak that was
// found at 107 hops has a relative at 53.5 that the peak list may not have held.
void add_octave_relatives(const Envelope& env, const Candidate& from, int min_lag, int max_lag,
                          std::vector<Candidate>& field) {
  for (int step = -2; step <= 2; ++step) {
    if (step == 0) {
      continue;
    }
    const double seed = from.period * std::pow(2.0, (double)step);
    if (seed < (double)min_lag || seed > (double)max_lag) {
      continue;
    }
    Candidate relative;
    for (double lag = seed - kScanReach; lag <= seed + kScanReach; lag += kRefineStep) {
      if (lag < (double)min_lag || lag > (double)max_lag) {
        continue;
      }
      CombScore score = best_comb(env, lag);
      double period = lag;
      refine_to_strikes(env, period, score);
      if (score.fit > relative.score.fit) {
        relative.score = score;
        relative.period = period;
        relative.structure = from.structure;
      }
    }
    if (relative.period <= 0.0 || relative.score.fit <= 0.0) {
      continue;
    }
    bool held = false;
    for (const Candidate& other : field) {
      if (same_period(other.period, relative.period)) {
        held = true;
        break;
      }
    }
    if (!held) {
      field.push_back(relative);
    }
  }
}

}  // namespace

TempoGuess estimate_bpm(const std::vector<float>& mono, int sample_rate, long first_frame,
                        long last_frame, double preferred_bpm) {
  TempoGuess out;
  const long total = (long)mono.size();
  first_frame = std::max(0L, first_frame);
  last_frame = std::min(total, last_frame);
  if (last_frame - first_frame > (long)(kTempoMaxSpan * (double)sample_rate)) {
    last_frame = first_frame + (long)(kTempoMaxSpan * (double)sample_rate);
  }
  if (last_frame - first_frame < (long)(kTempoMinSpan * (double)sample_rate)) {
    // Too short to tell a tempo from a coincidence, unless the song is that short, in
    // which case the whole of it is read and the answer is allowed to be shy.
    last_frame = std::min(total, first_frame + (long)(kTempoMinSpan * (double)sample_rate));
  }
  out.frames = last_frame - first_frame;
  if (last_frame - first_frame < 2 * kTempoHop || sample_rate <= 0) {
    return out;
  }

  Envelope env;
  env.build(mono.data(), first_frame, last_frame, sample_rate);
  out.strikes = (int)env.strike_at.size();
  if (env.hops < 8) {
    return out;
  }
  if (env.level < kTempoMinFlux || env.peak / std::max(1e-9, env.level) < kTempoMinPeakRatio) {
    return out;  // a held note, a drone, or silence
  }

  const int min_lag = (int)std::ceil(env.lag_of(kTempoMaxBpm));
  int max_lag = std::min(env.hops / kMinRepeatsInWindow, (int)std::floor(env.lag_of(kTempoMinBpm)));
  max_lag = std::min(max_lag, env.hops - 2);
  if (max_lag < min_lag + 2) {
    return out;
  }

  const std::vector<double> acf = autocorrelation(env, min_lag, max_lag);
  double best_acf = 0.0;
  for (double v : acf) {
    best_acf = std::max(best_acf, v);
  }
  if (best_acf < kMinStructure) {
    return out;
  }

  // Every period the envelope correlates with, not only the strongest: a song whose beat
  // is marked once per bar correlates at the bar, and its beat lives in a relative.
  std::vector<int> peaks;
  for (int lag = min_lag + 1; lag < max_lag; ++lag) {
    const double v = acf[(size_t)(lag - min_lag)];
    if (v < kMinStructure || v < best_acf * kMinStructureShare) {
      continue;
    }
    if (v < acf[(size_t)(lag - 1 - min_lag)] || v <= acf[(size_t)(lag + 1 - min_lag)]) {
      continue;
    }
    peaks.push_back(lag);
  }
  std::sort(peaks.begin(), peaks.end(), [&](int a, int b) {
    return acf[(size_t)(a - min_lag)] > acf[(size_t)(b - min_lag)];
  });
  if ((int)peaks.size() > kMaxPeaks) {
    peaks.resize((size_t)kMaxPeaks);
  }

  std::vector<Candidate> field;
  for (int lag : peaks) {
    Candidate candidate = follow_peak(env, (double)lag, min_lag, max_lag, acf[(size_t)(lag - min_lag)]);
    if (candidate.period <= 0.0 || candidate.score.fit <= 0.0) {
      continue;
    }
    bool held = false;
    for (const Candidate& other : field) {
      if (same_period(other.period, candidate.period)) {
        held = true;
        break;
      }
    }
    if (!held) {
      field.push_back(candidate);
    }
  }
  if (field.empty()) {
    return out;
  }

  Candidate best = field[0];
  for (const Candidate& candidate : field) {
    if (candidate.score.fit > best.score.fit) {
      best = candidate;
    }
  }
  add_octave_relatives(env, best, min_lag, max_lag, field);

  // Onsets cannot tell a beat from its own subdivision: a grid on the beats and a grid on the
  // hi-hats both land on the same striking, and no score separates a song at 96 from the same
  // song read at 192.  The reading that explains the striking best is the answer, and the half-
  // and double-tempo readings that mark that same striking are the same answer at another
  // grain, so among them the tempo the metronome is already running at is the one kept.  A
  // relative that does not mark the striking is a different claim rather than another grain,
  // so the metronome's current tempo never drags a firm answer across an octave.
  //
  // A window in which nothing marks the striking is the thin case: there the best reading is
  // a guess about spacing rather than a claim about the hits, so its exact octaves join the
  // family and the click decides which grain to play.
  const bool best_marks = marks_the_strikes(best.score);
  std::vector<Candidate> family;
  for (const Candidate& candidate : field) {
    if (!octave_like(candidate.period, best.period)) {
      continue;
    }
    if (marks_the_strikes(candidate.score)) {
      family.push_back(candidate);
      continue;
    }
    const double bpm_at = env.bpm_of(candidate.period);
    const bool in_range = bpm_at >= kTempoMinBpm && bpm_at <= kTempoMaxBpm;
    const bool thin_share = candidate.score.fit >= kThinFitShare * best.score.fit;
    if (!best_marks && in_range && thin_share &&
        whole_octave(candidate.period, best.period)) {
      family.push_back(candidate);
    }
  }
  if (family.empty()) {
    family.push_back(best);
  }
  Candidate chosen = best;
  for (const Candidate& candidate : family) {
    const double here = std::fabs(std::log2(env.bpm_of(chosen.period) / preferred_bpm));
    const double there = std::fabs(std::log2(env.bpm_of(candidate.period) / preferred_bpm));
    if (there < here - 1e-9) {
      chosen = candidate;
    }
  }

  // How much better this reading is than the best reading at a spacing that is not an octave
  // away from it.  A grid at three halves of the beat, say, is a rival; a grid at twice the
  // beat is the same beat seen at a different grain.  It is measured at the grain that explains
  // the striking best rather than at the one the click picked: which grain to play is the
  // click's decision, the certainty belongs to the striking, so naming the tempo a person is
  // clicking at costs the answer nothing.
  double rival_fit = 0.0;
  for (const Candidate& candidate : field) {
    if (octave_like(candidate.period, best.period)) {
      continue;
    }
    if (candidate.score.fit > rival_fit) {
      rival_fit = candidate.score.fit;
    }
  }
  const double certainty = 1.0 - rival_fit / std::max(1e-9, best.score.fit);
  if (certainty < kTempoMinConfidence) {
    return out;
  }

  const double bpm = env.bpm_of(chosen.period);
  if (bpm < kTempoMinBpm || bpm > kTempoMaxBpm) {
    return out;
  }

  out.bpm = bpm;
  out.confidence = std::min(1.0, std::max(0.0, certainty));
  // The reading a person might have meant instead: a song that marks only every second beat
  // measures at the spacing of its marks, and a song driven by hi-hats measures on the hi-hats.
  // The nearest half or double of the answer that marks striking of its own is named in the
  // footer, because onsets genuinely cannot tell those readings apart; a grid whose beats fall
  // mostly in between the hits is left out, so a plain 4/4 kit carries no parenthetical.  A
  // thin answer names its exact octave too, because there the grain is the click's choice.
  double nearest_octaves = 1e30;
  double runner_up = 0.0;
  for (const Candidate& candidate : field) {
    if (same_period(candidate.period, chosen.period)) {
      continue;
    }
    const double octaves = std::fabs(std::log2(candidate.period / chosen.period));
    if (!octave_like(candidate.period, chosen.period)) {
      continue;
    }
    const double bpm_at = env.bpm_of(candidate.period);
    if (bpm_at < kTempoMinBpm || bpm_at > kTempoMaxBpm) {
      continue;
    }
    const bool marks = marks_the_strikes(candidate.score);
    const bool same_guess = !marks_the_strikes(chosen.score) &&
                            whole_octave(candidate.period, chosen.period) &&
                            candidate.score.fit >= kThinFitShare * chosen.score.fit;
    if ((!marks || candidate.score.fit < kTempoMinFit) && !same_guess) {
      continue;
    }
    const bool nearer = octaves < nearest_octaves - 1e-9;
    const bool same_grain = std::fabs(octaves - nearest_octaves) <= 1e-9;
    if (nearer || (same_grain && candidate.score.fit > runner_up)) {
      nearest_octaves = octaves;
      runner_up = candidate.score.fit;
      char buf[32];
      std::snprintf(buf, sizeof(buf), "%.1f", bpm_at);
      out.alternate = buf;
    }
  }
  return out;
}

TempoSpanGuess estimate_bpm_across_song(const std::vector<float>& mono, int sample_rate,
                                        double start_seconds, double preferred_bpm) {
  TempoSpanGuess answer;
  if (mono.empty() || sample_rate <= 0) {
    return answer;
  }
  const double rate = static_cast<double>(sample_rate);
  long first = static_cast<long>(start_seconds * rate);
  if (first < 0) {
    first = 0;
  }
  const long total = static_cast<long>(mono.size());
  if (first >= total) {
    return answer;  // the song ends before the place being read
  }
  const long window = static_cast<long>(kTempoScanWindow * rate);

  // Every piece is measured before one of them is chosen, so the choice can weigh the whole
  // of what was read rather than what the first piece to say anything said.
  struct Piece {
    TempoGuess guess;
    double start;
  };
  std::vector<Piece> heard;
  for (int piece = 0; piece < kTempoScanWindows; ++piece) {
    const long from = first + static_cast<long>(piece) * window;
    if (from >= total) {
      break;
    }
    long to = from + window;
    if (to > total) {
      to = total;
    }
    // A tail too short to hold a beat is not a piece, and there is nothing further in.
    if (static_cast<double>(to - from) / rate < kTempoMinSpan) {
      break;
    }
    const TempoGuess found = estimate_bpm(mono, sample_rate, from, to, preferred_bpm);
    // A piece that answers nothing is passed over: the beat may be further into the song.
    if (found.bpm > 0.0) {
      heard.push_back({found, static_cast<double>(from) / rate});
    }
    if (to >= total) {
      break;  // the whole of the song that gets read has been read
    }
  }

  double best = 0.0;
  for (const Piece& piece : heard) {
    if (piece.guess.confidence > best) {
      best = piece.guess.confidence;
    }
  }
  // The piece that read best, except that a piece which read within kTempoScanTie of the
  // best keeps the answer if it came first: pieces of one steady playing measure within a
  // hair of each other, and the beat the user hears first is worth crediting to the first
  // place it was heard.
  for (const Piece& piece : heard) {
    if (piece.guess.confidence + kTempoScanTie >= best) {
      answer.guess = piece.guess;
      answer.start_seconds = piece.start;
      break;
    }
  }
  return answer;
}
