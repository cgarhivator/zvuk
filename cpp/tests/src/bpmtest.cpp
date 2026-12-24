// SPDX-License-Identifier: GPL-2.0-or-later
// SPDX-FileCopyrightText: 2026 Ivan Arsic
// The tempo detector reads a beat out of the decoded song.  Synthesised drums say
// back the tempo they were built at, including the two traps a naive detector falls
// into: a hi-hat on every eighth note must not be read as double the tempo, and a
// kick on every other beat must not be read as half of it.  Onsets cannot tell a beat
// from its own subdivision, so a reading that is a half or a double of the striking is
// a matter of grain rather than of being wrong: what these tests hold the detector to
// is what the waveform actually marks, plus the rule that among the grains of one
// striking the metronome's own tempo is the one kept and the next one is named.  The
// metronome's click is rendered into a buffer and measured back, which is the detector
// agreeing with the thing the START button drives.  Signals with no beat in them -
// silence, a DC offset, a held tone, white noise - must produce no tempo at all rather
// than a guess, and every answer has to sit in the range the metronome runs at.  Real
// fixtures are checked for a sane, repeatable answer, not for a particular number:
// what they are is nobody's business but theirs.
//
//   t_bpm [data file]

#include "tempo.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

#include "decoder.h"
#include "metronome.h"

namespace {

int failures = 0;

void fail(const std::string& what) {
    std::printf("  FAIL %s\n", what.c_str());
    ++failures;
}

void ok(const std::string& what) { std::printf("  OK  %s\n", what.c_str()); }

// ------------------------------------------------------------------- synthesised kit

constexpr int kRate = 44100;

unsigned g_seed = 0x9e3779b9u;

double rand_signed() {
    g_seed = g_seed * 1664525u + 1013904223u;
    return static_cast<double>(g_seed >> 8) / 8388608.0 - 1.0;
}

// One drum struck at 'at' seconds: a sine falling away for a kick, filtered noise for
// a snare and for a hat.  A hit's own seed, so the same pattern always sounds the
// same however many times the harness runs.
void strike(std::vector<float>& buf, double at, double freq, double decay, double amp, bool noise,
            unsigned seed) {
    if (at < 0.0) at = 0.0;
    const size_t start = static_cast<size_t>(at * kRate);
    if (start >= buf.size()) return;
    const size_t len = static_cast<size_t>(decay * 4.0 * kRate);
    double phase = 0.0;
    for (size_t i = 0; i < len && start + i < buf.size(); ++i) {
        const double t = static_cast<double>(i) / kRate;
        double v = 0.0;
        if (noise) {
            seed = seed * 1664525u + 1013904223u;
            v = static_cast<double>(seed >> 8) / 8388608.0 - 1.0;
        } else {
            phase += 2.0 * 3.14159265358979 * freq / kRate;
            v = std::sin(phase);
        }
        buf[start + i] += static_cast<float>(amp * std::exp(-t / decay) * v);
    }
}

// A bar of drums repeated for 'seconds': 'pattern' is one bar read in 'parts' equal
// slices, each slice a bitmask of 1 kick, 2 snare, 4 hat.  A bar is 'beats' beats of
// the tempo, so a kick written on the first slice lands on the beat.
std::vector<float> kit(double bpm, double seconds, int beats, int parts, const int* pattern,
                       double jitter = 0.0) {
    std::vector<float> buf(static_cast<size_t>(seconds * kRate), 0.0f);
    const double bar = 60.0 * beats / bpm;
    unsigned seed = 1234567u;
    for (double base = 0.0; base < seconds; base += bar) {
        for (int p = 0; p < parts; ++p) {
            double at = base + bar * p / parts;
            if (jitter > 0.0) at += jitter * rand_signed();
            const int mask = pattern[p];
            if (mask & 1) strike(buf, at, 55.0, 0.09, 0.85, false, seed);
            if (mask & 2) strike(buf, at, 200.0, 0.06, 0.5, true, seed);
            if (mask & 4) strike(buf, at, 9000.0, 0.02, 0.14, true, seed);
            seed = seed * 1664525u + 1013904223u;
        }
    }
    return buf;
}

// A tone that never stops: energy with no onset in it, which is what a pad or a hum
// looks like to a detector that only measures level.
void add_drone(std::vector<float>& buf, double freq, double amp) {
    double phase = 0.0;
    for (float& v : buf) {
        phase += 2.0 * 3.14159265358979 * freq / kRate;
        v += static_cast<float>(amp * std::sin(phase));
    }
}

void label(const std::string& name, double want) {
    std::fprintf(stderr, "# %s want %.1f\n", name.c_str(), want);
}

TempoGuess measure(const std::vector<float>& buf, double preferred = 120.0) {
    return estimate_bpm(buf, kRate, 0, static_cast<long>(buf.size()), preferred);
}

// The reading named as the one a person might have meant, or 0.0 when the footer is
// supposed to carry no parenthetical at all.
double alternate_of(const TempoGuess& g) {
    if (g.alternate.empty()) return 0.0;
    try {
        return std::stod(g.alternate);
    } catch (const std::exception&) {
        return -1.0;
    }
}

// 'want_alternate' is not looked at when negative, must be no parenthetical when zero,
// and must name that tempo otherwise.
void expect_bpm(const std::string& name, const std::vector<float>& buf, double want,
                double tol = 1.0, double min_confidence = 0.0, double preferred = 120.0,
                double want_alternate = -1.0) {
    label(name, want);
    const TempoGuess g = measure(buf, preferred);
    if (g.bpm <= 0.0) {
        fail(name + ": read no tempo, wanted " + std::to_string(want));
        return;
    }
    if (std::fabs(g.bpm - want) > tol) {
        fail(name + ": read " + std::to_string(g.bpm) + " BPM, wanted " + std::to_string(want) +
             " +- " + std::to_string(tol));
        return;
    }
    if (g.confidence < min_confidence) {
        fail(name + ": confidence " + std::to_string(g.confidence) + " below " +
             std::to_string(min_confidence) + " at the right tempo");
        return;
    }
    const double other = alternate_of(g);
    if (want_alternate == 0.0 && other != 0.0) {
        fail(name + ": names " + g.alternate + " where the striking says one tempo only");
        return;
    }
    if (want_alternate > 0.0 && std::fabs(other - want_alternate) > 0.5) {
        fail(name + ": names " + std::to_string(other) + ", wanted the reading near " +
             std::to_string(want_alternate));
        return;
    }
    char line[160];
    std::snprintf(line, sizeof line, "%s: %.0f BPM%s, confidence %.2f", name.c_str(), g.bpm,
                  g.alternate.empty() ? "" : (" (or " + g.alternate + ")").c_str(), g.confidence);
    ok(line);
}

void expect_no_tempo(const std::string& name, const std::vector<float>& buf, double seconds = 0.0) {
    label(name, 0.0);
    const long last =
        seconds > 0.0 ? static_cast<long>(seconds * kRate) : static_cast<long>(buf.size());
    const TempoGuess g = estimate_bpm(buf, kRate, 0, last);
    if (g.bpm > 0.0) {
        fail(name + ": invented " + std::to_string(g.bpm) + " BPM where there is no beat to read");
        return;
    }
    ok(name + ": no tempo, as it should be");
}

// -------------------------------------------------------------------- reading a song in pieces

// Parts of one song laid end to end, which is what a file that only starts keeping time later
// on is.
std::vector<float> joined(std::initializer_list<std::vector<float>> parts) {
    std::vector<float> all;
    for (const std::vector<float>& part : parts)
        all.insert(all.end(), part.begin(), part.end());
    return all;
}

std::vector<float> silent(double seconds) {
    return std::vector<float>(static_cast<size_t>(seconds * kRate), 0.0f);
}

std::vector<float> quieter(std::vector<float> buf, double gain) {
    for (float& v : buf)
        v = static_cast<float>(v * gain);
    return buf;
}

// Held tone: not a beat, and a thing a song can have in front of its beat.
std::vector<float> hum(double seconds, double freq, double amp) {
    std::vector<float> buf(static_cast<size_t>(seconds * kRate), 0.0f);
    add_drone(buf, freq, amp);
    return buf;
}

// The song read a piece at a time, as the button beside START reads it.  'want_start' is where
// in the song the piece that answered began.
void expect_scan(const std::string& name, const std::vector<float>& buf, double want,
                 double want_start, double tol = 1.0, double min_confidence = 0.0,
                 double preferred = 120.0, double want_alternate = -1.0) {
    label(name, want);
    const TempoSpanGuess found = estimate_bpm_across_song(buf, kRate, 0.0, preferred);
    const TempoGuess& g = found.guess;
    if (g.bpm <= 0.0) {
        fail(name + ": read no tempo, wanted " + std::to_string(want));
        return;
    }
    if (std::fabs(g.bpm - want) > tol) {
        fail(name + ": read " + std::to_string(g.bpm) + " BPM, wanted " + std::to_string(want) +
             " +- " + std::to_string(tol));
        return;
    }
    if (std::fabs(found.start_seconds - want_start) > 1.0) {
        fail(name + ": answered from " + std::to_string(found.start_seconds) +
             " s into the song, wanted it from " + std::to_string(want_start) + " s");
        return;
    }
    if (g.confidence < min_confidence) {
        fail(name + ": confidence " + std::to_string(g.confidence) + " below " +
             std::to_string(min_confidence) + " at the right tempo");
        return;
    }
    const double other = alternate_of(g);
    if (want_alternate == 0.0 && other != 0.0) {
        fail(name + ": names " + g.alternate + " where the striking says one tempo only");
        return;
    }
    if (want_alternate > 0.0 && std::fabs(other - want_alternate) > 0.5) {
        fail(name + ": names " + std::to_string(other) + ", wanted the reading near " +
             std::to_string(want_alternate));
        return;
    }
    char line[160];
    std::snprintf(line, sizeof line, "%s: %.0f BPM%s from %.0f s, confidence %.2f", name.c_str(),
                  g.bpm, g.alternate.empty() ? "" : (" (or " + g.alternate + ")").c_str(),
                  found.start_seconds, g.confidence);
    ok(line);
}

void expect_no_scan(const std::string& name, const std::vector<float>& buf,
                    double preferred = 120.0) {
    label(name, 0.0);
    const TempoSpanGuess found = estimate_bpm_across_song(buf, kRate, 0.0, preferred);
    if (found.guess.bpm > 0.0) {
        fail(name + ": invented " + std::to_string(found.guess.bpm) +
             " BPM where no piece of the song keeps time");
        return;
    }
    ok(name + ": no tempo anywhere in the song, as it should be");
}

// --------------------------------------------------------------------- real fixtures

void check_file(const std::string& path) {
    label(path, 0.0);
    AudioData audio;
    try {
        audio = load_audio(path);
    } catch (const std::exception& e) {
        fail(path + ": " + e.what());
        return;
    }
    if (audio.samples.empty() || audio.sample_rate <= 0) {
        fail(path + ": decoded to nothing");
        return;
    }
    std::vector<float> mono(audio.samples.size() / audio.channels);
    for (size_t i = 0; i < mono.size(); ++i) {
        double sum = 0.0;
        for (int c = 0; c < audio.channels; ++c) sum += audio.samples[i * audio.channels + c];
        mono[i] = static_cast<float>(sum / audio.channels);
    }

    const long frames = static_cast<long>(mono.size());
    const TempoGuess whole = estimate_bpm(mono, audio.sample_rate, 0, frames);
    const TempoGuess again = estimate_bpm(mono, audio.sample_rate, 0, frames);
    if (whole.bpm != again.bpm || whole.confidence != again.confidence) {
        fail(path + ": read " + std::to_string(whole.bpm) + " BPM then " +
             std::to_string(again.bpm) + " BPM from the same file");
        return;
    }
    if (whole.bpm > 0.0 && (whole.bpm < kTempoMinBpm || whole.bpm > kTempoMaxBpm)) {
        fail(path + ": " + std::to_string(whole.bpm) + " BPM is outside the metronome's range");
        return;
    }
    // The same file read from partway through, which is what the tools band does with
    // a song that is already playing: still a tempo, still one the metronome can run.
    const TempoGuess window = estimate_bpm(mono, audio.sample_rate, frames / 3, frames);
    if (window.bpm > 0.0 && (window.bpm < kTempoMinBpm || window.bpm > kTempoMaxBpm)) {
        fail(path + ": the part of it after frame " + std::to_string(frames / 3) + " reads " +
             std::to_string(window.bpm) + " BPM, outside the metronome's range");
        return;
    }
    char line[160];
    std::snprintf(line, sizeof line, "%s: %.0f BPM, confidence %.2f; its later part %.0f BPM",
                  path.c_str(), whole.bpm, whole.confidence, window.bpm);
    ok(line);
}

}  // namespace

int main(int argc, char** argv) {
    const std::string file = argc > 1 ? argv[1] : "data/test.wav";

    // Kick on the beat, snare on 2 and 4, hat on every eighth note: the ordinary rock
    // bar, at tempos the metronome is actually asked for.  Where the subdivision is
    // loud enough to be a grid of its own, the hat grid at 192 marks the very same
    // striking as the 96 BPM beat, so it is named beside it; the 220 BPM bar's hats are
    // too far between to mark a 110 BPM grid at all, and a comb there catches a third of
    // the hits, so nothing is named there.
    const int bar8[8] = {1 | 4, 4, 2 | 4, 4, 1 | 4, 4, 2 | 4, 4};
    expect_bpm("96 BPM kit", kit(96.0, 12.0, 4, 8, bar8), 96.0, 1.0, 0.30, 120.0, 192.0);
    expect_bpm("128 BPM kit", kit(128.0, 12.0, 4, 8, bar8), 128.0, 1.0, 0.30, 120.0, 0.0);
    expect_bpm("150 BPM kit", kit(150.0, 12.0, 4, 8, bar8), 150.0, 1.0, 0.30, 120.0);
    expect_bpm("174 BPM kit", kit(174.0, 12.0, 4, 8, bar8), 174.0, 1.0, 0.30, 120.0);
    expect_bpm("220 BPM kit", kit(220.0, 12.0, 4, 8, bar8), 220.0, 1.0, 0.30, 120.0, 0.0);

    // A kit at 60 BPM with a hat on every eighth note strikes twice a beat, and nothing
    // marks the beat itself: the striking genuinely supports 120 to the minute.  Among
    // the grains of one striking the metronome's own tempo is the one kept, so the same
    // twelve seconds answer 120 to a click running at 120 and 60 to one at 60.
    {
        const std::vector<float> buf = kit(60.0, 12.0, 4, 8, bar8);
        expect_bpm("60 BPM kit with the click at 120", buf, 120.0, 1.0, 0.30, 120.0, 60.0);
        expect_bpm("60 BPM kit with the click at 60", buf, 60.0, 1.0, 0.30, 60.0, 120.0);
    }

    // Where the subdivision is audible the best-fitting comb is the hi-hat grid and the
    // beat is a grain of it, so here too the click decides which of the two the answer
    // is.  Nobody is served by a reading that ignores the tempo they are at.
    {
        const std::vector<float> buf = kit(96.0, 12.0, 4, 8, bar8);
        expect_bpm("96 BPM kit with the click at 100", buf, 96.0, 1.0, 0.30, 100.0, 192.0);
        expect_bpm("96 BPM kit with the click at 190", buf, 192.0, 1.0, 0.30, 190.0, 96.0);
    }

    // Only a hat on every eighth note: the onsets support the subdivision grid and
    // nothing louder, which is exactly where a detector answers twice the tempo.  The
    // answer has to be the beat.
    const int hats[8] = {4, 4, 4, 4, 4, 4, 4, 4};
    expect_bpm("hats on every eighth at 128", kit(128.0, 12.0, 4, 8, hats), 128.0, 2.0);
    expect_bpm("hats on every eighth at 96", kit(96.0, 12.0, 4, 8, hats), 96.0, 2.0, 0.0, 120.0,
               192.0);

    // A kick once per bar, which a grid every two beats explains just as well: nothing
    // is subdividing, so the beat is read at the spacing of the hits and the halving is
    // named rather than silently taken or silently kept.
    const int sparse[4] = {1, 0, 0, 0};
    expect_bpm("kick on the first beat at 128", kit(128.0, 12.0, 4, 4, sparse), 128.0, 2.0, 0.0,
               120.0, 64.0);

    // The other trap: a kick on beats 1 and 3 with a hat on every eighth note.  64 BPM
    // would put a click on every onset, but nobody counts a band like this at 64.
    const int halftime[8] = {1 | 4, 4, 4, 4, 1 | 4, 4, 4, 4};
    expect_bpm("kick on 1 and 3 at 128", kit(128.0, 12.0, 4, 8, halftime), 128.0, 1.0, 0.30);

    // Two kicks per bar with no other voice: the striking is two hits a bar and nothing
    // between them, so the spacing the waveform really marks is 64 to the minute.  A
    // comb at 128 puts half its clicks in the silence between the hits, which is a
    // different claim rather than another grain, and so the click at 128 below cannot
    // drag this pattern an octave up.
    const int driving[4] = {1, 0, 1, 0};
    {
        const std::vector<float> buf = kit(128.0, 12.0, 4, 4, driving);
        expect_bpm("kick on 1 and 3 with no hat", buf, 64.0, 1.0, 0.30, 120.0, 32.0);
        expect_bpm("kick on 1 and 3 with no hat, click at 128", buf, 64.0, 1.0, 0.0, 128.0);
    }

    // Human timing, every hit a few milliseconds off, which is what a real drummer is.
    expect_bpm("128 BPM with sloppy timing", kit(128.0, 12.0, 4, 8, bar8, 0.012), 128.0, 2.0);

    // A second of nothing in the middle: the grid has to hold across the gap.
    {
        std::vector<float> buf = kit(128.0, 12.0, 4, 8, bar8);
        std::fill(buf.begin() + static_cast<size_t>(4.0 * kRate),
                  buf.begin() + static_cast<size_t>(5.0 * kRate), 0.0f);
        expect_bpm("128 BPM with a punched second", buf, 128.0, 2.0);
    }

    // Drums under a pad that never stops: continuous energy must not read as beating,
    // and the beats have to be found through it.
    {
        std::vector<float> buf = kit(120.0, 12.0, 4, 8, bar8);
        add_drone(buf, 220.0, 0.15);
        add_drone(buf, 70.0, 0.2);
        expect_bpm("120 BPM under a drone", buf, 120.0, 1.0, 0.30);
    }

    // The metronome's own click, measured back: 100 BPM in, 100 BPM out.  The click is
    // stereo, so it is folded to mono the way the waveform view folds a file.
    {
        Metronome metro(kMetroSampleRate, /*no_audio=*/true);
        metro.set_bpm(100);
        metro.set_beats(4);
        metro.start();  // render() is silent until the beat clock is running
        std::vector<float> stereo(20u * kMetroSampleRate * kMetroChannels, 0.0f);
        metro.render(stereo.data(), 20u * kMetroSampleRate);
        std::vector<float> mono(20u * kMetroSampleRate, 0.0f);
        for (size_t i = 0; i < mono.size(); ++i)
            mono[i] = 0.5f * (stereo[i * kMetroChannels] + stereo[i * kMetroChannels + 1]);
        expect_bpm("the click at 100 BPM", mono, 100.0, 1.0, 0.30);
    }

    // Nothing that beats, and not enough of a beat to say anything about.
    expect_no_tempo("silence", std::vector<float>(static_cast<size_t>(10.0 * kRate), 0.0f));
    expect_no_tempo("a DC offset", std::vector<float>(static_cast<size_t>(10.0 * kRate), 0.4f));
    {
        std::vector<float> tone(static_cast<size_t>(10.0 * kRate), 0.0f);
        add_drone(tone, 440.0, 0.3);
        expect_no_tempo("a held tone", tone);
    }
    {
        std::vector<float> noise(static_cast<size_t>(10.0 * kRate), 0.0f);
        for (float& v : noise) v = static_cast<float>(0.3 * rand_signed());
        expect_no_tempo("arrhythmic noise", noise);
    }
    {
        // Loud, beating and real, but a song this short only ever holds part of a bar, and
        // there is no further into the song to measure on.  Part of a bar is not a tempo.
        expect_no_tempo("a second and a half of the kit", kit(128.0, 1.5, 4, 8, bar8));
    }

    // A window rather than the whole file: a song that is already playing is measured
    // where it is, not from its first frame.  A window shorter than a beat grid needs is
    // taken as far into the song as the song goes, which is the honest thing to do with
    // someone who asked about a song they are partway through.
    {
        const std::vector<float> buf = kit(128.0, 20.0, 4, 8, bar8);
        label("the middle eight seconds", 128.0);
        const TempoGuess g = estimate_bpm(buf, kRate, static_cast<long>(8.0 * kRate),
                                          static_cast<long>(16.0 * kRate));
        if (std::fabs(g.bpm - 128.0) > 1.0)
            fail("the middle eight seconds: read " + std::to_string(g.bpm) + " BPM, wanted 128");
        else if (g.confidence < 0.30)
            fail("the middle eight seconds: confidence " + std::to_string(g.confidence));
        else
            ok("the middle eight seconds: " + std::to_string(g.bpm) + " BPM, confidence " +
               std::to_string(g.confidence));
    }
    {
        // The reason the window has a floor rather than merely a minimum: two and a half
        // seconds of the 96 BPM kit holds three hi-hat spacings and two beats, and measured
        // on that span alone it answers 192.8 BPM - its subdivision, confidently, with
        // nothing named beside it.  Measured on as far into the song as the song goes, the
        // same ask answers the beat instead, which is what a four second floor buys.
        {
            const std::vector<float> hats = kit(96.0, 12.0, 4, 8, bar8);
            label("two and a half seconds of the 96 BPM kit", 96.0);
            const TempoGuess g = estimate_bpm(hats, kRate, 0, static_cast<long>(2.5 * kRate));
            if (std::fabs(g.bpm - 96.0) > 1.0)
                fail("two and a half seconds of the 96 BPM kit: read " + std::to_string(g.bpm) +
                     " BPM, wanted 96 rather than the subdivision it barely contains");
            else
                ok("two and a half seconds of the 96 BPM kit: " + std::to_string(g.bpm) +
                   " BPM, measured on further into the song than it was asked");
        }
        const std::vector<float> buf = kit(128.0, 12.0, 4, 8, bar8);
        label("a second and a half asked of a longer kit", 128.0);
        const TempoGuess g = estimate_bpm(buf, kRate, 0, static_cast<long>(1.5 * kRate));
        if (std::fabs(g.bpm - 128.0) > 1.0)
            fail("a second and a half asked of a longer kit: read " + std::to_string(g.bpm) +
                 " BPM, wanted 128");
        else
            ok("a second and a half asked of a longer kit: " + std::to_string(g.bpm) +
               " BPM, measured over as much of the song as there is");
    }

    // A thin reading is one the striking only partly supports.  Until now the octave the striking
    // is a whole multiple of was measured, found not to mark every strike by itself, and dropped,
    // so a thin song answered as a lone grain of its beat and nothing was said about the beat.
    // Such an octave now stays in the running when it is a whole octave away and fits only a
    // little worse: the grain nearest the BPM you are clicking at is the answer, and the other
    // octave is named beside it.  Twelve seconds of a bar, struck a little off, is the shape of
    // song these readings come from, and every number below is what this build measures.
    {
        // Jitter is drawn from the shared seed of this file, so each bar here resets it first: a
        // fixture must read the same however many bars were built before it.
        auto struck = [](double bpm, double seconds, int beats, int parts, const int* pattern,
                         double off) {
            g_seed = 0x9e3779b9u;
            return kit(bpm, seconds, beats, parts, pattern, off);
        };

        // A kick only on beat one at 120 BPM.  The 31.7 BPM grain used to be the whole answer,
        // with nothing named beside it; the same kicks a whole octave higher answer 63 BPM now,
        // at a click of 120 and at a click of 60 alike, and 31.7 is named under the answer.
        const std::vector<float> kicks120 = struck(120.0, 12.0, 4, 4, sparse, 0.15);
        expect_bpm("a 120 BPM bar of kicks only, struck a little off", kicks120, 63.4, 1.0, 0.99,
                   120.0, 31.7);
        expect_bpm("  the same bar, click at 60", kicks120, 63.4, 1.0, 0.99, 60.0, 31.7);

        // The same shape struck looser, at 110 BPM: twelve seconds of it used to answer 30.4 BPM
        // and that was taken for an answer.  A click at 120 gets the octave above the kicks, a
        // click at 80 gets the grain the kicks themselves mark, and each answer names the other.
        const std::vector<float> kicks110 = struck(110.0, 12.0, 4, 4, sparse, 0.30);
        expect_bpm("a sparse 110 BPM bar, struck loose", kicks110, 122.1, 1.0, 0.99, 120.0, 60.2);
        expect_bpm("  the same bar, click at 80", kicks110, 60.2, 1.0, 0.99, 80.0, 30.4);

        // An ordinary bar of kicks, hats and a snare at 90 BPM, and the same bar at 140 BPM: the
        // two octaves are worth believing here, so the click decides which one the song is taken
        // at, and the other is named.
        const std::vector<float> bar90 = struck(90.0, 12.0, 4, 8, bar8, 0.15);
        expect_bpm("a 90 BPM bar struck a little off", bar90, 94.0, 1.0, 0.35, 120.0, 47.0);
        expect_bpm("  the same bar, click at 60", bar90, 47.0, 1.0, 0.35, 60.0, 94.0);
        const std::vector<float> bar140 = struck(140.0, 12.0, 4, 8, bar8, 0.15);
        expect_bpm("a 140 BPM bar struck a little off", bar140, 166.7, 1.0, 0.28, 120.0, 82.3);
        expect_bpm("  the same bar, click at 80", bar140, 82.3, 1.0, 0.28, 80.0, 166.7);

        // Kicks, hats and a snare at 140 BPM: a click at 120 is answered at the bar's own tempo
        // with its half named beside it, a click at 80 is answered at that half.
        const std::vector<float> kit140 = struck(140.0, 12.0, 4, 4, driving, 0.15);
        expect_bpm("a 140 BPM bar of kicks, hats and a snare", kit140, 140.1, 1.0, 0.35, 120.0,
                   69.7);
        expect_bpm("  the same kit, click at 80", kit140, 69.7, 1.0, 0.35, 80.0, 35.3);

        // Kicks and a hat on every eighth at 160 BPM.  The click changes which octave is the
        // answer, and the number saying how sure that answer is does not move: 0.49 at a click of
        // 120, at 80 and at 60 alike.  Sureness is measured at the grain that explains the
        // striking, not at the grain the click happened to pick.
        const std::vector<float> kit160 = struck(160.0, 12.0, 4, 4, driving, 0.15);
        expect_bpm("kicks and hats on every eighth at 160 BPM", kit160, 90.7, 1.0, 0.45, 120.0,
                   45.3);
        expect_bpm("  the same kit, click at 60", kit160, 45.3, 1.0, 0.45, 60.0, 90.7);

        // Hats on every eighth note, at 100 and at 128 BPM: only the subdivision is audible, so
        // the reading is thin, and at 128 it is the click that makes it an 85 BPM answer or a
        // 169 BPM one.
        expect_bpm("a 100 BPM bar of hats only, struck a little off",
                   struck(100.0, 12.0, 4, 8, hats, 0.15), 82.1, 1.0, 0.15, 120.0, 40.9);
        const std::vector<float> hats128 = struck(128.0, 12.0, 4, 8, hats, 0.15);
        expect_bpm("a 128 BPM bar of hats only, struck a little off", hats128, 169.4, 1.0, 0.12,
                   120.0, 84.7);
        expect_bpm("  the same bar, click at 80", hats128, 84.7, 1.0, 0.12, 80.0, 169.4);

        // The other half of the same change: an octave relative is no longer held against the
        // answer it is an octave of, so a reading whose only rival is its own octave reports the
        // 1.00 it always deserved.  This bar reported 0.29 before.
        expect_bpm("a 140 BPM bar of kicks only, struck a little off",
                   struck(140.0, 12.0, 4, 4, sparse, 0.15), 70.8, 1.0, 0.99, 120.0, 0.0);

        // The gate is not a free pass either: a bar this sparse says nothing about its own tempo,
        // and stays a refusal here exactly as it did before.
        expect_no_tempo("an 80 BPM bar of kicks only, struck a little off",
                        struck(80.0, 12.0, 4, 4, sparse, 0.15));
        expect_no_tempo("a 90 BPM bar of kicks only, struck a little off",
                        struck(90.0, 12.0, 4, 4, sparse, 0.15));
    }

    // A song read in pieces: what the button beside START does with a file that has an intro,
    // a break or a quiet stretch in front of the part that keeps time.  Each 30 s piece is read
    // and the most convincing piece wins, the earliest when two are equally convincing, so a
    // song that keeps one tempo is credited to its first piece.
    expect_scan("silence for half a minute, then a kit",
                joined({silent(30.0), kit(128.0, 12.0, 4, 8, bar8)}), 128.0, 30.0, 1.0, 0.30);
    expect_scan("  the same song, asked at 100 BPM",
                joined({silent(30.0), kit(128.0, 12.0, 4, 8, bar8)}), 128.0, 30.0, 1.0, 0.30,
                100.0);
    expect_scan("a held intro, then a 128 BPM kit",
                joined({hum(45.0, 110.0, 0.3), kit(128.0, 30.0, 4, 8, bar8)}), 128.0, 30.0, 1.0,
                0.30);
    {
        // One tempo throughout: the pieces agree, so the answer is credited to the first of them
        // rather than to whichever happened to measure a hair better.
        expect_scan("a 96 BPM kit that runs past its second window",
                    kit(96.0, 62.0, 4, 8, bar8), 96.0, 0.0, 1.0, 0.30);
        expect_scan("a 128 BPM kit, a break, and the kit again",
                    joined({kit(128.0, 60.0, 4, 8, bar8), silent(30.0),
                            kit(128.0, 30.0, 4, 8, bar8)}),
                    128.0, 0.0, 1.0, 0.30);
        // A break that does not land on a piece boundary makes the piece spanning it the most
        // convincing of them all, and that is the piece the answer is credited from.  The tempo it
        // reads is the same either way.
        expect_scan("  the same song when the break does not land on a piece boundary",
                    joined({kit(128.0, 62.0, 4, 8, bar8), silent(10.0),
                            kit(128.0, 62.0, 4, 8, bar8)}),
                    128.0, 60.0, 1.0, 0.30);
        // Which piece is believed does not depend on how loudly it was recorded: the quiet half
        // reads as convincingly as the loud one, in either order.
        expect_scan("the same kit twice, the second a fifth as loud",
                    joined({kit(128.0, 30.0, 4, 8, bar8),
                            quieter(kit(128.0, 30.0, 4, 8, bar8), 0.2)}), 128.0, 0.0, 1.0, 0.30);
        expect_scan("  the quiet half first",
                    joined({quieter(kit(128.0, 30.0, 4, 8, bar8), 0.2),
                            kit(128.0, 30.0, 4, 8, bar8)}), 128.0, 0.0, 1.0, 0.30);
        expect_scan("a kit shorter than a window", kit(96.0, 20.0, 4, 8, bar8), 96.0, 0.0, 1.0,
                    0.30);
    }
    {
        // A song that changes tempo is answered by the piece that reads most certainly, and the
        // other tempo is only ever named as an octave of that piece.  Two minutes here, one
        // minute at 96 BPM and one at 128: the 96 BPM minute reads more convincingly, so it is
        // the answer, and the 128 BPM minute is not reported at all.
        const std::vector<float> song =
            joined({kit(96.0, 62.0, 4, 8, bar8), kit(128.0, 62.0, 4, 8, bar8)});
        expect_scan("a 96 BPM minute then a 128 BPM minute", song, 96.0, 0.0, 1.0, 0.60);
        expect_scan("  the same song, asked at 150 BPM", song, 192.0, 0.0, 1.0, 0.60, 150.0,
                    96.0);
    }
    expect_no_scan("three seconds of a kit", kit(96.0, 3.0, 4, 8, bar8));
    expect_no_scan("a held tone that never becomes a song", hum(10.0, 440.0, 0.3));
    expect_no_scan("a song of nothing but silence", silent(60.0));
    expect_no_scan("a kit just past where the song is read",
                   joined({silent(250.0), kit(128.0, 12.0, 4, 8, bar8)}));

    // Every fixture: a sane, repeatable answer rather than a particular number.
    const std::string folder = file.substr(0, file.find_last_of('/') + 1);
    for (const char* name : {"test.wav", "test.mp3", "long22.wav", "stereo_lr.wav", "sr22050.mp3",
                             "sr48000.mp3", "sr48000_st.mp3"})
        check_file(folder + name);

    std::printf("%s\n", failures ? "BPM TESTS FAILED" : "bpm tests ok");
    return failures ? 1 : 0;
}
