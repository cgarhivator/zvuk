// SPDX-License-Identifier: GPL-2.0-or-later
// SPDX-FileCopyrightText: 2026 Ivan Arsic
// Overshoot-trim harness: what the stretched path hands back, and how it got there.
//
//   headroom <directory to write generated fixtures into>
//
// The stretcher's output peak is not its input peak: over the renders measured in
// src/player.cpp, material that peaks at 0.85 going in comes back peaking at 1.40, and
// Player::apply_headroom answers that with a gain - one factor shared by every channel,
// gliding across a block, never above 1.00.  This harness is the bar on that answer.
//
// Every run here is paced the way tests/src/realtime.cpp paces its consumer, because the
// trim reads where the listener has got to: a consumer that never drains lets the feeder
// run ahead of a listener that does not exist, and the trim then answers a lookahead no
// listener would ever be protected by.  Each measurement is an A/B of two paced runs of
// the same fixture at the same speed - one with ZVUK_HEADROOM=raw, which switches the trim
// off, and one with it on - and the two takes are compared period by period.
//
// The fixture is shaped for what is being measured (see write_shape_fixture): a quiet lead
// long enough that the trim has nothing to cut, a loud passage the trim has to see coming,
// a quiet gap to travel through, a second loud passage, and a quiet tail long enough that a
// measured window can end inside real audio instead of inside the end-of-stream drain.  What
// stretches loud is sustained material: in the renders src/player.cpp describes, percussive
// peaks survive a stretch almost untouched, and it is the sustained tones and noise that come
// back over full scale.
//
// What is barred:
//
//   * the trim must answer before the device is handed a sample over full scale, not after:
//     at the first device period whose untrimmed peak is over the headroom ceiling, the gain
//     sitting on that period is already well below it;
//   * the trim never makes anything louder: no period of a trimmed run peaks above the same
//     period untrimmed, and no two neighbouring samples jump by more than a block of gain;
//   * the level moves at trim speeds: the gain one device period is held at never differs from
//     the next by more than the fastest slew, block clamp included;
//   * the trim costs no real-time guarantees: a paced run has no underruns, holds the
//     sustained rate, and stays under the CPU bar tests/src/realtime.cpp uses for the whole
//     pipeline;
//   * at unity speed and pitch nothing the trim does reaches the output at all.
//
// What is only reported, because it is a choice rather than a defect: the trim keeps the cut
// a measured peak asked for for the rest of the stretch, so a stretch that turns out to be
// gentle is heard at a constant level below the ceiling.  See Player::apply_headroom.  Each case
// also prints what the trim costs in CPU.  Both takes pace on the same wall clock and hand the
// consumer the same number of frames, so the gap between their CPU is the trim's own work: the
// scan of the block in hand, the deque of input peaks and the glide.
#include "decoder.h"
#include "player.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

namespace {

using clk = std::chrono::steady_clock;

// ------------------------------------------------------------ expectations ----
// The device period make_device_config() asks miniaudio for, and the rate a paced consumer
// has to drain it at: both live in Player and tests/src/realtime.cpp.
static constexpr unsigned int kPeriod = 512;
static constexpr double kMaxRateError = 0.02;  // sustained rate, relative to the setting
static constexpr double kMaxCpuMs = 30.0;      // ms of CPU per played second, whole pipeline

// The trim's own constants, from src/player.cpp: what the ceiling is, how low a cut may go,
// and how fast the gain is allowed to travel.  They are repeated here on purpose: a bar on a
// constant that is read from the same header as the constant is no bar at all.
static constexpr double kHeadroomCeiling = 0.982907;   // 10^(-kTrimCeilingDb / 20)
static constexpr double kTrimFloor = 0.251189;         // the 12 dB cut cap
static constexpr double kSafetyCeiling = 1.0;        // full scale, what the safety clamp holds to
// How far the level may move between one device period and the next.  Two things move it: the
// slew, whose fastest rate (Player::trim_gain_slew's attack, 300 dB/s) is 3.5 dB over one period
// at 44100 Hz, and the seed a stretch or a retune starts at, which kTrimSeedJumpDb in
// src/player.cpp holds to 6 dB below the gain already in place.  The seed is the bigger of the
// two, so it is the bar.
static constexpr double kMaxPeriodGainDb = 6.0;
// What a gain discontinuity actually looks like.  The gain is one factor applied per block, so
// comparing two neighbouring samples of the trimmed take measures the signal's own slew, which says
// nothing: a 220 Hz sawtooth at 44100 Hz moves far more per sample than a factor could.  The honest
// measure is the gain the two takes imply sample by sample - trimmed over raw, where raw is loud
// enough for the quotient to mean something - and how fast that moves between such samples.
//
// The allowance is a rate rather than a number: Player::trim_gain_slew never moves the gain faster
// than its fastest slew, so two samples a given time apart may see the gain travel that rate times
// the time between them, with a floor for two samples that sit right next to each other.
//
// Two things make a step acceptable.  Player::apply_headroom clamps a block's opening gain to
// whatever keeps that block's loudest sample at or under full scale - one step at a block boundary
// instead of a glide - and it only does that when the block in hand would otherwise clip, so a step
// in a period that was already over full scale untrimmed is the clamp doing its job.  And a run of
// samples loud enough to divide by begins and ends with a loud passage: the gain the trim holds
// across the quiet stretch between them legitimately travels (its release is 6 dB/s, so a
// four-second gap is 24 dB), which the rate allowance covers.  Only a step over what the slew allows
// in a period that was not already over full scale counts, which is the click this bar exists to
// catch.
static constexpr double kMaxGainJumpDb = 0.10;      // allowance between two adjacent samples
static constexpr double kGainSlewDbPerSec = 300.0;  // dB per second, Player's fastest slew
static constexpr double kQuietRawSample = 0.05;     // below this, a quotient is rounding noise
// Player::apply_headroom scales every channel at a sample by the same number, so the two sides of
// a stereo sample have to come back at the same factor.  Measured as b/a on one sample index in
// both takes, where both sides are loud enough to divide by, which is the only way a gain that was
// picked per channel would show up here.  Rounding a 0.25..1.0 gain through a float moves such a
// quotient by about 1e-6 dB, so a hundredth of a dB is room to spare.
static constexpr double kMaxChannelSpreadDb = 0.01;

static int g_failed = 0;

void bar(bool passed, const char* what) {
    std::printf("  %-52s %s\n", what, passed ? "OK" : "FAIL");
    if (!passed)
        ++g_failed;
}

double t_of(long i, long rate) {
    return (double)i / (double)rate;
}

// ---------------------------------------------------------------- fixture ----
// Regions of the shaped fixture, in seconds of source audio.  The quiet lead is longer than the
// lookahead Player scans ahead (Player::kTrimScanBlocks 512-frame blocks, which reaches 2.97 s of
// source at 22050 Hz and 1.48 s at 44100 Hz), so at the start of a run the trim is looking at real
// silence and has nothing to cut, and the first loud passage arrives with its overshoot still
// ahead of the listener.  The gap between the loud passages is long enough that even at 4.00x the
// device gets a whole second of it, and the tail is long enough for a measured window to end
// inside the file.
static constexpr double kLeadQuiet = 4.0;
static constexpr double kHotOne = 8.0;
static constexpr double kGapQuiet = 12.0;
static constexpr double kHotTwo = 20.0;
static constexpr double kShapeSeconds = 26.0;

// A sawtooth, in phase every cycle: the most coherent material there is.  Coherence is what a
// time stretch turns into overshoot - the grains of a stretched sawtooth add up in phase and the
// crest factor explodes while the average level does not move, which is what the measurements
// src/player.cpp describes (a sustained tone peaking at 0.8910 comes back at 3.67 with its RMS
// unchanged).  Sines and noise do not do this anywhere near as strongly, and mixing sources
// together buries it.
double saw(double phase) {
    const double p = phase - std::floor(phase);
    return 2.0 * p - 1.0;
}

// A sustained sawtooth with its second and third partial, held at a slow amplitude sway: the loud
// passage of the fixture.  Written at a 0.85 peak so the input never looks like it could overshoot.
std::vector<float> tone_source(long frames, long rate) {
    std::vector<float> out(static_cast<size_t>(frames), 0.0f);
    for (long i = 0; i < frames; ++i) {
        const double t = t_of(i, rate);
        const double ph = 220.0 * t;
        const double sway = 1.0 + 0.25 * std::sin(2.0 * M_PI * 0.7 * t + 1.1);
        out[(size_t)i] = (float)(sway * (saw(ph) + 0.2 * saw(2.0 * ph) + 0.12 * saw(3.0 * ph)));
    }
    return out;
}

// The same kind of material swelling from well below full scale to the peak of the fixture: a
// passage whose overshoot builds while the listener is already listening to it.
std::vector<float> swell_source(long frames, long rate) {
    std::vector<float> out(static_cast<size_t>(frames), 0.0f);
    const double total = (double)frames / (double)rate;
    for (long i = 0; i < frames; ++i) {
        const double t = t_of(i, rate);
        const double u = t / total;
        const double amp = 0.10 + 1.15 * u * u;
        const double ph = 220.0 * t;
        out[(size_t)i] = (float)(amp * (saw(ph) + 0.30 * saw(1.5 * ph) + 0.18 * saw(2.41 * ph)));
    }
    return out;
}

// A source brought to a 0.85 peak inside [from, to) and silent outside it.
std::vector<float> region(const std::vector<float>& src, long from, long to) {
    std::vector<float> out(src.size(), 0.0f);
    double peak = 0.0;
    for (long i = from; i < to; ++i)
        peak = std::max(peak, std::fabs((double)src[(size_t)i]));
    const double scale = peak > 0.0 ? 0.85 / peak : 1.0;
    for (long i = from; i < to; ++i)
        out[(size_t)i] = (float)((double)src[(size_t)i] * scale);
    return out;
}

void put16(std::ofstream& f, unsigned v) {
    f.put((char)(v & 0xff));
    f.put((char)((v >> 8) & 0xff));
}

void put32(std::ofstream& f, unsigned long v) {
    f.put((char)(v & 0xff));
    f.put((char)((v >> 8) & 0xff));
    f.put((char)((v >> 16) & 0xff));
    f.put((char)((v >> 24) & 0xff));
}

// One shaped fixture: quiet, loud, quiet, loud, quiet.  Both loud passages are sustained sawtooth
// material, each written on its own: mixing coherent material with noise, or with a second tone,
// lowers the fraction of the signal that adds up in phase, and the overshoot is exactly that
// fraction.  The right channel of the stereo fixture is a quieter copy, which is what one shared
// gain factor has to be honest about.
bool write_shape_fixture(const std::string& path, long rate, int channels) {
    const long frames = (long)(kShapeSeconds * rate);
    const long lead = (long)(kLeadQuiet * rate), hot1 = (long)(kHotOne * rate);
    const long gap = (long)(kGapQuiet * rate), hot2 = (long)(kHotTwo * rate);

    const std::vector<float> hot_a = region(tone_source(frames, rate), lead, hot1);
    const std::vector<float> hot_b = region(swell_source(frames, rate), gap, hot2);

    std::ofstream f(path, std::ios::binary);
    if (!f)
        return false;
    const unsigned long bytes = (unsigned long)frames * (unsigned)channels * 2u;
    f.write("RIFF", 4);
    put32(f, 4u + 8u + 16u + 8u + bytes);  // what follows the size field
    f.write("WAVEfmt ", 8);
    put32(f, 16u);                         // fmt chunk size
    put16(f, 1u);                          // PCM
    put16(f, (unsigned)channels);
    put32(f, (unsigned)rate);
    put32(f, (unsigned long)rate * channels * 2u);  // byte rate
    put16(f, (unsigned)(channels * 2));    // block align
    put16(f, 16u);                         // bits per sample
    f.write("data", 4);
    put32(f, bytes);

    double peak_in = 0.0;
    for (long i = 0; i < frames; ++i) {
        double v = 0.0;
        if (i >= lead && i < hot1)
            v = (double)hot_a[(size_t)i];
        else if (i >= gap && i < hot2)
            v = (double)hot_b[(size_t)i];
        peak_in = std::max(peak_in, std::fabs(v));
        for (int c = 0; c < channels; ++c) {
            const double s = v * (c == 0 ? 1.0 : 0.45);
            put16(f, (unsigned)(((int)std::lround(s * 32767.0)) & 0xffff));
        }
    }
    f.close();
    std::printf("fixture %s: %.0f s of %ld Hz %s audio, written peak %.4f; quiet to %.1f s, loud "
                "to %.1f s, quiet to %.1f s, loud to %.1f s, quiet after\n",
                path.c_str(), kShapeSeconds, rate, channels == 1 ? "mono" : "stereo", peak_in,
                kLeadQuiet, kHotOne, kGapQuiet, kHotTwo);
    return true;
}

// ------------------------------------------------------------------ takes ----
// One paced run of one Player: what a device would be handed, period by period, plus the clock
// and CPU cost of producing it.  Each period is stored the length the device was asked for,
// because that is what the device hears: a shortfall is silence at the end of a period, and a
// hole is a hole.
//
// The window is counted in periods rather than in wall seconds, and the pacing clock is started
// once for the whole run - warm-up and measured window on the same sequence of deadlines.  Two
// takes of the same file are then period-aligned by construction: take A and take B are both
// asked for the same periods of the same deterministic stretch, which is what makes comparing
// period N of one against period N of the other mean something.  A wall-clock window would let a
// period or two of jitter shift the second run's audio relative to the first.
//
// The discard periods are the queue filling and the engine spinning up - the same thing
// tests/src/realtime.cpp spends 'pump.run_for(1.0)' on before it measures anything - and they are
// thrown away.
struct Take {
    std::vector<float> out;              // periods back to back, channels interleaved
    std::vector<double> fed_at_period;   // Player::fed_frames() before each period, in source s
    std::vector<unsigned int> filled;    // frames consume() actually handed over
    unsigned long long periods = 0, holes = 0, missing_frames = 0;
    double wall = 0.0, cpu = 0.0;
    double source_seconds = 0.0;         // feeder advance across the measured periods
};

double cpu_ms() {
    timespec ts{};
    clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &ts);
    return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec / 1e6;
}

Take record_take(Player& p, int sr, int ch, double discard_seconds, double window_seconds) {
    Take t;
    std::vector<float> buf((size_t)kPeriod * ch, 0.0f);
    const unsigned long long n_discard =
        (unsigned long long)(discard_seconds * sr / kPeriod) + 1;
    const unsigned long long n_window = (unsigned long long)(window_seconds * sr / kPeriod) + 1;

    const clk::time_point begin = clk::now();
    auto next = begin;  // one clock for the whole run, never restarted
    unsigned long long consumed = 0;
    long fed_before = 0, fed_after = 0;
    double cpu0 = 0.0;
    while (consumed < n_discard + n_window) {
        if (consumed == n_discard) {  // the measured window starts on this consume
            fed_before = p.fed_frames();
            cpu0 = cpu_ms();
            t.wall = std::chrono::duration<double>(clk::now() - begin).count();
        }
        std::fill(buf.begin(), buf.end(), 0.0f);
        const unsigned int filled = p.consume(buf.data(), kPeriod);
        if (consumed >= n_discard) {
            t.fed_at_period.push_back((double)p.fed_frames() / (double)sr);
            t.filled.push_back(filled);
            for (size_t i = 0; i < buf.size(); ++i)
                t.out.push_back(buf[i]);
            t.periods += 1;
            if (filled < kPeriod) {
                t.holes += 1;
                t.missing_frames += kPeriod - filled;
            }
            fed_after = p.fed_frames();
        }
        ++consumed;
        next += std::chrono::microseconds(static_cast<long long>(kPeriod * 1000000LL / sr));
        std::this_thread::sleep_until(next);
    }
    t.wall = std::chrono::duration<double>(clk::now() - begin).count() - t.wall;
    t.cpu = cpu_ms() - cpu0;
    t.source_seconds = (fed_after - fed_before) / (double)sr;
    return t;
}

// --------------------------------------------------------------- comparison ----
struct Compare {
    long periods = 0;             // periods compared, both takes inside a full period
    double peak_raw = 0.0, peak_trim = 0.0;
    long clip_raw = 0, clip_trim = 0;    // samples handed to the device over full scale
    double rms_raw_db = 0.0, rms_trim_db = 0.0;
    double gain_min = 1.0, gain_max = 1.0;
    double gain_at_first_fs = 1.0;       // gain on the first period untrimmed goes over full scale
    double first_fs_src = -1.0;          // and where in the source that period sits
    double first_over_src = -1.0;        // where it first goes over the ceiling that case runs under
    double gain_src = -1.0;              // and where the first cut of its own shows up
    double max_gain_step_db = 0.0;       // biggest jump between the gains two periods are held at
    double max_gain_step_src = -1.0;     // where that jump sits in the source
    double max_gain_jump_db = 0.0;       // worst gain step between samples loud enough to divide by
    double max_jump_gap_s = 0.0;         // how far apart that step's two samples sit
    double max_jump_src = -1.0;          // and where in the source it sits
    long hot_pairs = 0;                  // sample pairs that gain was measured on
    long shared_pairs = 0;               // samples loud enough on both sides of a stereo take
    double max_channel_spread_db = 0.0;  // how differently the two sides came back at one sample
    long slew_steps = 0;                 // steps over what the slew allows in that time
    long unjustified_steps = 0;          // ... in periods that were not already over full scale
    long cut_periods = 0;
    long cut_periods_quiet = 0;      // ... of which periods whose own untrimmed peak was under the
                                     // comfort ceiling: the level staying down after the need passed
};

// The two takes are paced independently, so their period counts differ by a period or two, and
// what is compared stops at the first period either take could not fill: a shortfall is a
// device hole, and frames one take is left holding at the end of a stretch are the engine's own
// drain.  Inside that prefix the two runs are the same deterministic stretch of the same file,
// so period N of one is period N of the other.
Compare compare_takes(const Take& raw, const Take& trim, int ch, int sr,
                      double case_ceiling = kHeadroomCeiling) {
    Compare c;
    const size_t both = std::min(raw.filled.size(), trim.filled.size());
    size_t usable = std::min(both, (size_t)std::min(raw.periods, trim.periods));
    for (size_t i = 0; i < both; ++i) {
        if (raw.filled[i] < kPeriod || trim.filled[i] < kPeriod) {
            usable = i;
            break;
        }
    }
    c.periods = (long)usable;
    std::vector<double> prev_gain((size_t)ch, -1.0);
    std::vector<size_t> prev_idx((size_t)ch, 0);
    double prev_gain_db = 0.0;
    double sq_raw = 0.0, sq_trim = 0.0;  // for the level the take actually plays at
    std::vector<double> sa((size_t)ch), sb((size_t)ch);  // one sample, both takes, both channels
    for (long i = 0; i < c.periods; ++i) {
        const size_t base = (size_t)i * kPeriod * ch;
        double amax = 0.0, bmax = 0.0;
        long abrupt_here = 0;
        for (unsigned int f = 0; f < kPeriod; ++f) {
            const size_t at = base + (size_t)f * (size_t)ch;
            for (int k = 0; k < ch; ++k) {
                const double v = std::fabs((double)raw.out[at + (size_t)k]);
                const double w = std::fabs((double)trim.out[at + (size_t)k]);
                sa[(size_t)k] = v;
                sb[(size_t)k] = w;
                amax = std::max(amax, v);
                bmax = std::max(bmax, w);
                sq_raw += v * v;
                sq_trim += w * w;
                if (v > 1.0)
                    ++c.clip_raw;
                if (w > 1.0)
                    ++c.clip_trim;
            }
            if (ch == 2 && sa[0] > kQuietRawSample && sa[1] > kQuietRawSample && sb[0] > 0.0 &&
                sb[1] > 0.0) {
                const double spread =
                    std::fabs(std::log10((sb[0] / sa[0]) / (sb[1] / sa[1]))) * 20.0;
                c.max_channel_spread_db = std::max(c.max_channel_spread_db, spread);
                ++c.shared_pairs;
            }
            for (int k = 0; k < ch; ++k) {
                const double a = sa[(size_t)k];
                const double b = sb[(size_t)k];
                const size_t idx = at + (size_t)k;
                if (a > kQuietRawSample) {
                    const double g = b / a;
                    const double last = prev_gain[(size_t)k];
                    if (last > 0.0) {
                        const double step_db = std::fabs(std::log10(g / last)) * 20.0;
                        const double gap_s =
                            (double)(idx - prev_idx[(size_t)k]) / (double)ch / (double)sr;
                        ++c.hot_pairs;
                        if (step_db > c.max_gain_jump_db) {
                            c.max_gain_jump_db = step_db;
                            c.max_jump_gap_s = gap_s;
                            c.max_jump_src = raw.fed_at_period[i];
                        }
                        if (step_db > std::max(kMaxGainJumpDb, kGainSlewDbPerSec * gap_s))
                            ++abrupt_here;
                    }
                    prev_gain[(size_t)k] = g;
                    prev_idx[(size_t)k] = idx;
                }
            }
        }
        c.peak_raw = std::max(c.peak_raw, amax);
        c.peak_trim = std::max(c.peak_trim, bmax);
        // A step is only excusable in a period that was over full scale on its own: that is the
        // situation Player::apply_headroom's clamp exists for.  Anywhere else the glide was affordable.
        c.slew_steps += abrupt_here;
        if (abrupt_here > 0 && amax <= kSafetyCeiling)
            c.unjustified_steps += abrupt_here;
        const double gain = amax > 1e-6 ? bmax / amax : 1.0;
        if (amax > 1e-6) {  // a period of silence says nothing about a gain
            c.gain_min = std::min(c.gain_min, gain);
            c.gain_max = std::max(c.gain_max, gain);
            const double db = std::log10(std::max(gain, 1e-9)) * 20.0;
            if (std::fabs(db - prev_gain_db) > c.max_gain_step_db) {
                c.max_gain_step_db = std::fabs(db - prev_gain_db);
                c.max_gain_step_src = raw.fed_at_period[i];
            }
            prev_gain_db = db;
        }
        if (gain < 1.0 - 1e-4) {
            ++c.cut_periods;
            if (amax <= kHeadroomCeiling)
                ++c.cut_periods_quiet;
            if (c.gain_src < 0.0)
                c.gain_src = raw.fed_at_period[i];
        }
        if (c.first_over_src < 0.0 && amax > case_ceiling)
            c.first_over_src = raw.fed_at_period[i];
        if (c.first_fs_src < 0.0 && amax > kSafetyCeiling) {
            c.first_fs_src = raw.fed_at_period[i];
            c.gain_at_first_fs = gain;
        }
    }
    const long frames = (long)c.periods * (long)kPeriod * ch;
    c.rms_raw_db = frames > 0 ? 20.0 * std::log10(std::sqrt(sq_raw / (double)frames) + 1e-12) : 0.0;
    c.rms_trim_db =
        frames > 0 ? 20.0 * std::log10(std::sqrt(sq_trim / (double)frames) + 1e-12) : 0.0;
    return c;
}

// ------------------------------------------------------------------- cases ----
struct TakePair {
    Take raw, trim;
    Compare cmp;
};

// Loudness and peak are different things, and the trim only deals with one of them.  A peak is the
// loudest single sample; RMS is what the ear takes as the level.  Their difference in dB - the
// crest - says whether a run got louder or merely spikier, which is the whole question about a
// stretch that overshoots.
struct Level {
    double peak = 0.0;
    double rms_db = 0.0;
    long samples = 0;
    double crest_db() const {
        return peak > 1e-9 ? 20.0 * std::log10(peak) - rms_db : 0.0;
    }
};

// Peak and RMS of the part of the decoded file that sits between two source seconds: the same
// material a paced run was stretching, read straight off the file.
Level file_level(const AudioData& a, double lo_s, double hi_s) {
    Level l;
    double sq = 0.0;
    const size_t n = a.samples.size();
    for (size_t i = 0; i < n; ++i) {
        const double s = (double)i / (double)a.channels / (double)a.sample_rate;
        if (s < lo_s)
            continue;
        if (s >= hi_s)
            break;
        const double v = std::fabs((double)a.samples[i]);
        l.peak = std::max(l.peak, v);
        sq += v * v;
        ++l.samples;
    }
    l.rms_db = l.samples > 0 ? 20.0 * std::log10(std::sqrt(sq / (double)l.samples) + 1e-12) : 0.0;
    return l;
}

// The same crest for a peak and an RMS measured in the comparison above.
double crest(double peak, double rms_db) {
    return peak > 1e-9 ? 20.0 * std::log10(peak) - rms_db : 0.0;
}


// 'ceiling_env' is what ZVUK_HEADROOM is set to for the trimmed take: unset for the normal
// cases, a dB figure to move the ceiling down when the point is to see the trim act on a stream
// that does not overshoot on its own.
TakePair run_case(const AudioData& a, double speed, double pitch, double warmup, double window,
                  const char* label, const char* ceiling_env = nullptr) {
    const int sr = a.sample_rate, ch = a.channels;
    TakePair r;
    {
        setenv("ZVUK_HEADROOM", "raw", 1);
        Player p(a, true, false);
        if (speed != 1.0)
            p.set_speed(speed);
        if (pitch != 0.0)
            p.set_pitch(pitch);
        p.toggle_play();
        r.raw = record_take(p, sr, ch, warmup, window);
    }
    if (ceiling_env)
        setenv("ZVUK_HEADROOM", ceiling_env, 1);
    else
        unsetenv("ZVUK_HEADROOM");
    {
        Player p(a, true, false);
        if (speed != 1.0)
            p.set_speed(speed);
        if (pitch != 0.0)
            p.set_pitch(pitch);
        p.toggle_play();
        r.trim = record_take(p, sr, ch, warmup, window);
    }
    unsetenv("ZVUK_HEADROOM");
    // The ceiling this case runs under, so the comparison says what the trim was actually asked to
    // hold rather than assuming the default one.
    double case_ceiling = kHeadroomCeiling;
    if (ceiling_env) {
        char* end = nullptr;
        const double db = std::strtod(ceiling_env, &end);
        if (end != ceiling_env && db <= 0.0)
            case_ceiling = std::pow(10.0, db / 20.0);
    }
    r.cmp = compare_takes(r.raw, r.trim, ch, sr, case_ceiling);

    // Sustained rate the way tests/src/realtime.cpp measures it: how far the feeder's input
    // position moved (Player::fed_frames, in source seconds) per wall second.  It says nothing
    // about the harness's own pacing and everything about whether the stretched path kept up.
    const double rate_raw = r.raw.source_seconds / r.raw.wall;
    const double rate_trim = r.trim.source_seconds / r.trim.wall;

    const Compare& c = r.cmp;
    std::printf("  %-16s speed %5.2f pitch %+4.1f : raw peak %.4f  trimmed peak %.4f  gain "
                "%.4f..%.4f\n",
                label, speed, pitch, c.peak_raw, c.peak_trim, c.gain_min, c.gain_max);
    std::printf("                   periods %5ld of %5llu  holes raw %2llu trim %2llu  wall %5.1f s  "
                "CPU %5.0f ms  cost %6.2f ms per played second\n",
                c.periods, r.trim.periods, r.raw.holes, r.trim.holes, r.trim.wall, r.trim.cpu,
                r.trim.cpu / r.trim.wall);
    // The two takes pace on the same wall clock and hand the consumer the same number of frames,
    // so the gap between their CPU is the trim's own work: the block scan, the deque of input peaks
    // and the glide.  A negative gap is the two runs landing on different cores, not the trim being
    // free, so the case that matters is that the trimmed take stays inside the CPU bar below.
    std::printf("                   trim adds %6.1f ms of CPU over the untrimmed take of the same "
                "input\n",
                r.trim.cpu - r.raw.cpu);
    std::printf("                   sustained rate raw %.4f trim %.4f (want %.2f)  periods cut %ld "
                "of %ld  first cut at source %.2f s\n",
                rate_raw, rate_trim, speed, c.cut_periods, c.periods, c.gain_src);
    std::printf("                   samples over full scale: raw %ld trim %ld   RMS of the take: raw "
                "%+.1f dB trim %+.1f dB\n",
                c.clip_raw, c.clip_trim, c.rms_raw_db, c.rms_trim_db);
    std::printf("                   gain %.4f on the first period that goes over full scale at "
                "source %.2f s (over the ceiling it runs under at %.2f s)\n",
                c.gain_at_first_fs, c.first_fs_src, c.first_over_src);
    std::printf("                   gain steps over what the slew allows in the time between them: "
                "%ld of %ld hot sample pairs, worst %.2f dB at source %.2f s across %.3f s, %ld of "
                "them in periods already over full scale\n",
                c.slew_steps, c.hot_pairs, c.max_gain_jump_db, c.max_jump_src, c.max_jump_gap_s,
                c.slew_steps - c.unjustified_steps);
    std::printf("                   biggest gain step between adjacent periods %.2f dB at source "
                "%.2f s\n",
                c.max_gain_step_db, c.max_gain_step_src);
    std::printf("                   one factor across the channels: %ld samples loud on both sides, "
                "the two sides came back %.4f dB apart at worst\n",
                c.shared_pairs, c.max_channel_spread_db);
    // Peak and RMS of the same material, on the way in and on the way out.  A peak that grows while
    // the RMS stays where it was means the stretch made the material spikier rather than louder,
    // which is what an overshooting stretch does and why turning the level down is the fix that
    // costs the least hearing.
    if (!r.trim.fed_at_period.empty()) {
        const Level src = file_level(a, r.trim.fed_at_period.front(), r.trim.fed_at_period.back());
        std::printf("                   that span in the file: peak %.4f RMS %+.1f dB crest %.1f dB; "
                    "stretched: peak %.4f RMS %+.1f dB crest %.1f dB; trimmed: peak %.4f RMS %+.1f dB "
                    "crest %.1f dB\n",
                    src.peak, src.rms_db, src.crest_db(), c.peak_raw, c.rms_raw_db,
                    crest(c.peak_raw, c.rms_raw_db), c.peak_trim, c.rms_trim_db,
                    crest(c.peak_trim, c.rms_trim_db));
    }
    std::fflush(stdout);
    return r;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        std::printf("usage: headroom <directory to write generated fixtures into>\n");
        return 2;
    }
    const std::string dir = argv[1];
    if (!write_shape_fixture(dir + "/shape22050.wav", 22050, 1) ||
        !write_shape_fixture(dir + "/shape44100s.wav", 44100, 2)) {
        std::printf("could not write the generated fixtures into %s\n", dir.c_str());
        return 2;
    }
    std::fflush(stdout);
    AudioData slow = load_audio(dir + "/shape22050.wav");
    AudioData hot = load_audio(dir + "/shape44100s.wav");
    if (slow.samples.empty() || hot.samples.empty()) {
        std::printf("the generated fixtures did not load back\n");
        return 2;
    }

    std::printf("\nshaped fixtures: does the trim answer a stretch that overshoots, and how\n");
    std::printf("bars: not one sample over full scale reaches the device, the cut is already there "
                "when the material first goes over full scale, no period is made louder, the gain "
                "only steps where a step was needed to avoid clipping, the level does not move "
                "faster than the slew allows, the cut never goes past the 12 dB cap, no underruns, "
                "sustained rate within %.0f%%, under %.0f ms CPU per played second\n",
                100.0 * kMaxRateError, kMaxCpuMs);
    std::printf("every run is a paced consumer at %u-frame periods (%.1f ms at 44100 Hz, %.1f ms "
                "at 22050 Hz)\n\n",
                kPeriod, 1000.0 * kPeriod / 44100.0, 1000.0 * kPeriod / 22050.0);

    // Windows are wall-clock seconds of paced consuming, after a paced warm-up.  Each one is
    // picked so the run stays inside the fixture: at 4.00x the feeder reads 4 source seconds per
    // wall second, so the window there is short, and at 0.50x it reads half a source second per
    // wall second, so the window is long.
    struct Case {
        const char* label;
        AudioData* audio;
        double speed, pitch, warmup, window;
        bool overshoots;  // whether the untrimmed stretch goes over full scale, which decides which
                          // bars apply: the ones about arriving early only mean something if there
                          // is an overshoot to arrive before.  Measured untrimmed peaks: 3.66 at
                          // 0.50x, 2.37 for +12 st at 1.00x speed, 1.18 at 2.00x, 1.10 at 4.00x,
                          // 1.15 in stereo - the fixture overshoots everywhere it is stretched.
    } cases[] = {
        {"mono 0.50x", &slow, 0.50, 0.0, 2.0, 20.0, true},
        {"mono 2.00x", &slow, 2.00, 0.0, 2.0, 9.0, true},
        {"mono 4.00x", &slow, 4.00, 0.0, 2.0, 4.0, true},
        {"mono pitch", &slow, 1.00, 12.0, 2.0, 20.0, true},
        {"stereo 2.00x", &hot, 2.00, 0.0, 2.0, 9.0, true},
    };
    for (auto& cs : cases) {
        TakePair r = run_case(*cs.audio, cs.speed, cs.pitch, cs.warmup, cs.window, cs.label);
        const Compare& c = r.cmp;
        bar(c.periods > 16, "too few periods were compared to say anything");
        bar(cs.overshoots ? c.peak_raw > 1.0 : true, "this case did not overshoot as expected");
        bar(c.clip_trim == 0, "this case still hands the device a sample over full scale");
        // The answer has to be there before the overshoot.  At the first period whose untrimmed
        // peak goes over full scale, the gain sitting on it has to be below 1.0000 already: the
        // lookahead saw the loud block coming and the slew got the gain down in time.  A trim that
        // only reacted would show 1.0000 here, and the samples would have been clipped on the way
        // to the reaction.
        bar(!cs.overshoots || (c.first_fs_src >= 0.0 && c.gain_at_first_fs < 1.0 - 1e-4),
            "the trim was not already cutting when the material first went over full scale");
        bar(c.gain_max <= 1.001, "the trim made a device period louder than it would have been");
        // The gain is picked from the loudest channel and applied to all of them, so at any one
        // sample both sides must come back at the same factor.
        bar(c.max_channel_spread_db <= kMaxChannelSpreadDb,
            "the two sides of one sample did not carry the same factor");
        bar(cs.audio->channels == 1 || c.shared_pairs > 0,
            "the stereo case had no sample loud on both sides to compare");
        // Steps over the glide allowance are only acceptable where the block in hand was over full
        // scale untrimmed, which is the one case Player::apply_headroom clamps for.  Everywhere else
        // the glide was affordable and a step is a click.
        bar(c.unjustified_steps == 0,
            "the gain stepped between two samples where the glide was affordable");
        bar(c.max_gain_step_db <= kMaxPeriodGainDb,
            "the level moved further between two periods than the trim may travel");
        bar(c.gain_min >= kTrimFloor - 1e-3, "the cut went below the 12 dB cap");
        bar(r.trim.holes == 0, "the trim made the player miss a device period");
        bar(std::fabs(r.trim.source_seconds / r.trim.wall / cs.speed - 1.0) <= kMaxRateError,
            "the trim changed the sustained rate");
        bar(r.trim.cpu / r.trim.wall <= kMaxCpuMs, "the trim put CPU per played second over the bar");
        std::printf("\n");
    }

    // --- what the unity path costs, and whether the trim touches it ----------------
    std::printf("unity speed and pitch: the raw-copy path, with the trim watching\n");
    struct UnityCase {
        const char* label;
        AudioData* audio;
    } unity[] = { { "mono", &slow }, { "stereo", &hot } };
    for (auto& uc : unity) {
        TakePair r = run_case(*uc.audio, 1.0, 0.0, 2.0, 20.0, uc.label);
        const Compare& c = r.cmp;
        bar(c.periods > 16, "too few periods were compared to say anything");
        bar(c.first_over_src < 0.0, "the unity path overshot at all");
        bar(c.cut_periods == 0, "the trim moved the gain on the unity path");
        long differing = 0;
        const size_t n = std::min(r.raw.out.size(), r.trim.out.size());
        for (size_t i = 0; i < n; ++i)
            if (r.raw.out[i] != r.trim.out[i])
                ++differing;
        std::printf("                   frames differing from the untrimmed run: %ld of %zu\n",
                    differing, n);
        bar(differing == 0, "the unity path is not the file as it was decoded");
        std::printf("\n");
    }

    // --- what a stretch that turns out to be gentle is heard at --------------------
    // Reported, not barred: the trim remembers the peak it measured for the whole stretch and
    // holds the level at the cut that peak asked for (see Player::apply_headroom).  A level a
    // constant factor lower is not audible as motion; the alternative - letting the cut expire -
    // trades a guaranteed ceiling for a guess about what is coming next.
    //
    // These runs have to be stretched: at unity speed and pitch the player copies the file
    // straight to the queue and the trim is never consulted at all.  The ceiling is moved down with
    // ZVUK_HEADROOM so a stretch that overshoots only a little is asked to hold a level too.
    std::printf("a stretch that turns out to be gentle, same fixture at 2.00x with the ceiling "
                "moved down:\n");
    std::printf("  what is held there is the cut the measured peak asked for, for the rest of the "
                "stretch\n");
    {
        struct Held {
            const char* label;
            const char* ceiling;
            AudioData* audio;
        } held[] = {
            { "ceiling -6 dB", "-6.0", &slow },
            { "ceiling -12 dB", "-12.0", &hot },
        };
        for (auto& hc : held) {
            TakePair r = run_case(*hc.audio, 2.00, 0.0, 2.0, 9.0, hc.label, hc.ceiling);
            std::printf("                   periods left below the untrimmed peak %ld of %ld,"
                        " %ld of them in periods whose own untrimmed peak was already under "
                        "the ceiling\n",
                        r.cmp.cut_periods, r.cmp.periods, r.cmp.cut_periods_quiet);
        }
    }

    if (g_failed == 0)
        std::printf("\n--- headroom checks clean\n");
    else
        std::printf("\n--- headroom checks FAILED (%d)\n", g_failed);
    return g_failed == 0 ? 0 : 1;
}
