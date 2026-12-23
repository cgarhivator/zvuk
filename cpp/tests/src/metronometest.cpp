// SPDX-License-Identifier: GPL-2.0-or-later
// SPDX-FileCopyrightText: 2026 Ivan Arsic
// The metronome is a clock with a click on every beat: the clicks must land on an
// exact beat grid, put the accent on the first beat of the measure and a plain
// click on the rest, follow the tempo and bar length it is given, keep playing a
// click that runs across several output buffers, follow a tempo change mid-run, and
// be silent when it is not running.  Nothing here opens a sound card.
//
//   t_metronome
#include "metronome.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

namespace {

int failures = 0;

void fail(const std::string& what) {
    std::printf("  FAIL %s\n", what.c_str());
    ++failures;
}

using Samples = std::vector<float>;

// 'calls' renders of 'frames' frames each, appended end to end into one array:
// which is how miniaudio asks for them, and how a click that runs across three
// buffers shows up as one click rather than as three.  render() is called with no
// device attached, so the beat clock advances exactly as it would in the app.
void pump(Metronome& m, Samples& out, unsigned int calls, unsigned int frames) {
    const size_t block = static_cast<size_t>(frames) * kMetroChannels;
    const size_t base = out.size();
    out.resize(base + static_cast<size_t>(calls) * block);
    for (unsigned int i = 0; i < calls; ++i)
        m.render(out.data() + base + i * block, frames);
}

// Where each click starts, how loud its loudest sample is, how long it lasts, and
// whether both channels carry the same thing.  Everything between clicks is exactly
// zero, so a click is one onset; the first sample of a click is its sine at zero, so
// an onset sits one frame after the grid frame the click was placed on.
struct Onset {
    long long frame = -1;
    long long length = 0;
    double peak = 0.0;
    bool stereo = true;
};

std::vector<Onset> onsets(const Samples& s) {
    const double threshold = 1e-3;  // the quietest sample of a click is about 0.005
    std::vector<Onset> got;
    size_t i = 0;
    while (i < s.size()) {
        if (std::fabs(s[i]) <= threshold) {
            if (s[i] != 0.0f && !got.empty())
                fail("a non-zero sample with no click in front of it");
            ++i;
            continue;
        }
        if (i % kMetroChannels != 0)
            fail("a click starts part way into a frame");
        Onset o;
        o.frame = static_cast<long long>(i / kMetroChannels);
        // Read on to where the sample is zero again, which is where the click ends.
        double peak = 0.0;
        size_t j = i;
        while (j < s.size() && s[j] != 0.0f) {
            peak = std::max(peak, static_cast<double>(std::fabs(s[j])));
            ++j;
        }
        for (size_t f = i; f < j; f += kMetroChannels)
            for (int c = 1; c < kMetroChannels; ++c)
                if (s[f] != s[f + c])
                    o.stereo = false;
        o.peak = peak;
        o.length = static_cast<long long>(j / kMetroChannels) - o.frame;
        got.push_back(o);
        i = j;
    }
    return got;
}

// Beats per minute, counted the way a listener would: the span the onsets cover,
// divided by how many gaps that is.
double measured_bpm(const std::vector<Onset>& got) {
    if (got.size() < 2)
        return 0.0;
    const double span = static_cast<double>(got.back().frame - got.front().frame);
    return 60.0 * kMetroSampleRate * static_cast<double>(got.size() - 1) / span;
}

// The downbeat click is clearly louder than a plain one, so anything close to the
// loudest peak is an accent.  Measured against the loudest rather than against an
// absolute level, which is also what makes a one-beat measure work: there every
// click is an accent, so no plain click is there to compare with.
std::vector<Onset> accents(const std::vector<Onset>& got) {
    double loudest = 0.0;
    for (const Onset& o : got)
        loudest = std::max(loudest, o.peak);
    std::vector<Onset> out;
    for (const Onset& o : got)
        if (o.peak > loudest * 0.8)
            out.push_back(o);
    return out;
}

long long period_at(int bpm) { return 60LL * kMetroSampleRate / bpm; }

// The beats must sit on one grid across the whole run: each one a whole number of
// periods from the first, within a frame, and each gap the beat period.  130 BPM is
// 20353.846 frames, so a clock that timed each beat from the end of the previous one
// would wander off the grid instead.
void check_grid(const std::vector<Onset>& got, double period, const std::string& label) {
    if (got.size() < 2) {
        fail(label + ": fewer than 2 clicks");
        return;
    }
    const long long whole = std::llround(period);
    for (size_t i = 1; i < got.size(); ++i) {
        const long long gap = got[i].frame - got[i - 1].frame;
        if (std::llabs(gap - whole) > 1)
            fail(label + ": beat gap " + std::to_string(gap) + " frames, expected " +
                 std::to_string(whole));
        const long long grid = got[0].frame + std::llround(static_cast<double>(i) * period);
        if (std::llabs(got[i].frame - grid) > 1)
            fail(label + ": beat " + std::to_string(i) + " sits " +
                 std::to_string(got[i].frame - grid) + " frames off the beat grid");
    }
}

// What a tempo change while running has to do.  The new grid is anchored at the play
// head where the change was taken, so no click arrives sooner than one new period
// after the one before it (sooner is the stutter, the machine-gun a dragged slider
// would make), the click after the change is a new period from that play head rather
// than a leftover from the old tempo, and both halves of the run keep their spacing.
void check_change(const std::vector<Onset>& got, long long changed, long long old_period,
                  long long new_period, const std::string& label) {
    size_t at = 0;  // the first click at or after the change
    while (at < got.size() && got[at].frame < changed)
        ++at;
    if (at < 2 || at == got.size()) {
        fail(label + ": the run does not cover both the old and the new tempo");
        return;
    }
    for (size_t i = 1; i < at; ++i)
        if (std::llabs(got[i].frame - got[i - 1].frame - old_period) > 1)
            fail(label + ": a gap before the change is not " + std::to_string(old_period) +
                 " frames");
    for (size_t i = at + 1; i < got.size(); ++i)
        if (std::llabs(got[i].frame - got[i - 1].frame - new_period) > 1)
            fail(label + ": a gap after the change is not " + std::to_string(new_period) +
                 " frames");
    const long long previous = got[at - 1].frame;
    if (got[at].frame < previous + new_period)
        fail(label + ": a click " + std::to_string(got[at].frame - previous) +
             " frames after the last one, less than one beat at the new tempo");
    if (got[at].frame > changed + new_period + 1)
        fail(label + ": the first click after the change is " +
             std::to_string(got[at].frame - changed) + " frames after the play head, "
             "more than one beat at the new tempo");
}

}  // namespace

int main() {
    // 130 BPM, four beats a bar, for a minute.  130 does not divide into a whole
    // number of frames, so this is the run a drifting clock would fail.
    {
        Metronome m(kMetroSampleRate, true);
        m.set_bpm(130);
        m.set_beats(4);
        if (!m.start())
            fail("130 BPM: start() failed");
        const unsigned int frames = 512;
        // Whole 512 frame buffers in a minute, which is a fraction of a second short
        // of one: 2645504 frames.  Beats start on the first frame, so the beats
        // inside that run are 0 through 129, which is 130 clicks.
        const unsigned int calls = static_cast<unsigned int>(60.0 * kMetroSampleRate) / frames;
        Samples s;
        pump(m, s, calls, frames);
        const unsigned long counted = m.clicks();  // stop() clears it
        m.stop();
        const std::vector<Onset> got = onsets(s);
        const double period = 60.0 * kMetroSampleRate / 130.0;
        check_grid(got, period, "130 BPM for a minute");
        if (got.size() != 130)
            fail("130 BPM: " + std::to_string(got.size()) + " clicks in a minute, expected 130");
        const double bpm = measured_bpm(got);
        if (std::fabs(bpm - 130.0) > 0.02)
            fail("130 BPM: measured " + std::to_string(bpm));
        // The 1st, 5th, 9th ... 129th click of the minute is a downbeat, so 33
        // accents, each exactly one bar from the last.
        const std::vector<Onset> acc = accents(got);
        if (acc.size() != 33)
            fail("130 BPM: " + std::to_string(acc.size()) + " accents, expected 33");
        for (size_t i = 1; i < acc.size(); ++i)
            if (std::llabs(acc[i].frame - acc[i - 1].frame - std::llround(4.0 * period)) > 1)
                fail("130 BPM: accents not exactly one bar apart");
        for (const Onset& o : got) {
            if (o.peak > 1.0)
                fail("130 BPM: a click above full scale");
            if (!o.stereo)
                fail("130 BPM: the two channels differ");
        }
        if (counted != got.size())
            fail("130 BPM: clicks() said " + std::to_string(counted) + ", heard " +
                 std::to_string(got.size()));
        std::printf("  OK  130 BPM 4 beats: %zu clicks in a minute, %.4f BPM measured, "
                    "%zu accents a bar apart\n", got.size(), bpm, acc.size());
    }

    // Every bar length, at the fastest tempo: whatever 'beats' is, the first click of
    // each measure is the accent and the rest are plain.
    {
        Metronome m(kMetroSampleRate, true);
        m.set_bpm(kMaxMetroBpm);
        for (int beats = kMinMetroBeats; beats <= kMaxMetroBeats; ++beats) {
            m.set_beats(beats);
            m.start();
            Samples s;
            pump(m, s, 200, 512);
            m.stop();
            const std::vector<Onset> got = onsets(s), acc = accents(got);
            const std::string label = std::to_string(beats) + " beats at 250 BPM";
            check_grid(got, static_cast<double>(period_at(kMaxMetroBpm)), label);
            size_t expected = got.size() / static_cast<size_t>(beats);
            if (got.size() % static_cast<size_t>(beats) != 0)
                ++expected;  // a measure cut short still opens with its accent
            if (acc.size() != expected)
                fail(label + ": " + std::to_string(acc.size()) + " accents, expected " +
                     std::to_string(expected));
        }
        std::printf("  OK  %d to %d beats, each one accents its first beat\n",
                    kMinMetroBeats, kMaxMetroBeats);
    }

    // A click is about 1234 frames long against a 512 frame output buffer, so nearly
    // every click ends in the buffer after the one it started in.  Cutting it there
    // would stop a sine mid-cycle, which is itself a click, so every click here has
    // to run longer than two buffers.
    {
        Metronome m(kMetroSampleRate, true);
        m.set_bpm(100);
        m.set_beats(1);
        m.start();
        const unsigned int frames = 512;
        Samples s;
        pump(m, s, 200, frames);
        m.stop();
        const std::vector<Onset> got = onsets(s);
        check_grid(got, static_cast<double>(period_at(100)), "512 frame buffers");
        if (got.size() < 3)
            fail("512 frame buffers: only " + std::to_string(got.size()) + " clicks");
        for (const Onset& o : got) {
            if (o.length <= static_cast<long long>(2 * frames))
                fail("512 frame buffers: a click ends after " + std::to_string(o.length) +
                     " frames, cut short at a buffer boundary");
        }
        std::printf("  OK  %zu clicks across 512 frame buffers, none cut at a boundary\n",
                    got.size());
    }

    // Tempo changes while running, which is what dragging the BPM slider does.
    {
        Metronome m(kMetroSampleRate, true);
        m.set_bpm(100);
        m.set_beats(4);
        m.start();
        const unsigned int frames = 512, split = 120, rest = 200;
        Samples s;
        pump(m, s, split, frames);
        m.set_bpm(200);
        pump(m, s, rest, frames);
        const std::vector<Onset> got = onsets(s);
        m.stop();
        check_change(got, static_cast<long long>(split) * frames, period_at(100),
                     period_at(200), "100 -> 200 BPM mid-run");
        std::printf("  OK  100 -> 200 BPM mid-run: %zu clicks, no stutter and no leftover\n",
                    got.size());
    }

    // The ranges the sliders and line edits are held to, and what happens at their
    // limits: a value outside them is clamped, and a change at a limit while running
    // re-anchors the grid rather than leaving the old spacing in the run.
    {
        Metronome m(kMetroSampleRate, true);
        m.set_bpm(kMinMetroBpm - 20);
        if (m.bpm() != kMinMetroBpm)
            fail("bpm below the range: got " + std::to_string(m.bpm()));
        m.set_bpm(kMaxMetroBpm * 20);
        if (m.bpm() != kMaxMetroBpm)
            fail("bpm above the range: got " + std::to_string(m.bpm()));
        m.set_beats(0);
        if (m.beats() != kMinMetroBeats)
            fail("beats below the range: got " + std::to_string(m.beats()));
        m.set_beats(kMaxMetroBeats + 86);
        if (m.beats() != kMaxMetroBeats)
            fail("beats above the range: got " + std::to_string(m.beats()));
        if (m.beat_period_frames() != static_cast<double>(period_at(kMaxMetroBpm)))
            fail("beat_period_frames(): " + std::to_string(m.beat_period_frames()));
        m.start();
        const unsigned int frames = 512, split = 60, rest = 400;
        Samples s;
        pump(m, s, split, frames);
        m.set_bpm(kMinMetroBpm);  // 250 BPM to 30 BPM, the longest jump there is
        pump(m, s, rest, frames);
        const std::vector<Onset> got = onsets(s);
        m.stop();
        check_change(got, static_cast<long long>(split) * frames, period_at(kMaxMetroBpm),
                     period_at(kMinMetroBpm), "250 -> 30 BPM mid-run");
        std::printf("  OK  bpm %d-%d and beats %d-%d clamped, re-anchored while running\n",
                    kMinMetroBpm, kMaxMetroBpm, kMinMetroBeats, kMaxMetroBeats);
    }

    // Silence at both ends of the contract, which is what makes START and STOP
    // predictable from the UI: nothing comes out while stopped, and stopping clears
    // the count and puts the downbeat back on the first frame.
    {
        Metronome m(kMetroSampleRate, true);
        const unsigned int frames = 512;
        Samples buf(frames * kMetroChannels, 1.0f);
        if (m.render(buf.data(), frames) != frames)
            fail("render() did not fill the block while stopped");
        for (float v : buf)
            if (v != 0.0f)
                fail("render() left something in the block while stopped");
        if (!m.start())
            fail("start() failed");
        m.render(buf.data(), frames);
        m.stop();
        if (m.clicks() != 0)
            fail("clicks() survived stop(): " + std::to_string(m.clicks()));
        m.set_bpm(kMinMetroBpm);  // the longest beat period there is, set before start
        m.start();  // so the downbeat is the first frame of the first block
        std::fill(buf.begin(), buf.end(), 1.0f);
        m.render(buf.data(), frames);
        bool heard = false;
        for (size_t i = 0; i < buf.size(); i += kMetroChannels)
            if (buf[i] != 0.0f)
                heard = true;
        if (!heard)
            fail("no downbeat in the first block after start()");
        m.stop();
        std::fill(buf.begin(), buf.end(), 1.0f);
        if (m.render(buf.data(), frames) != frames)
            fail("render() did not fill the block after stop()");
        for (float v : buf)
            if (v != 0.0f)
                fail("a click sounded after stop()");
        std::printf("  OK  silent while stopped, downbeat on the first block after start\n");
    }

    if (failures) {
        std::printf("metronome test: %d FAIL\n", failures);
        return 1;
    }
    std::printf("metronome test: all checks passed\n");
    return 0;
}
