// SPDX-License-Identifier: GPL-2.0-or-later
// SPDX-FileCopyrightText: 2026 Ivan Arsic
// The metronome is a clock with a click on every beat: the clicks must land on an
// exact beat grid, put the accent on the first beat of the measure and a plain
// click on the rest, follow the tempo and bar length it is given, keep playing a
// click that runs across several output buffers, follow a tempo change mid-run, and
// be silent when it is not running.  In practice mode every measure that finishes
// adds the practice step to the tempo the next one plays at, up to the cap the
// practice settings give the ladder (the metronome's 250 BPM when none is asked
// for), and stopping puts the tempo that was set back.  Nothing here opens a sound
// card.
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

// The clicks grouped into bars, a bar being from one downbeat to the frame before the
// next one.  Only bars that reach their own downbeat at the far end are whole, and a
// practice ladder is read bar by bar, so a half finished bar at the end of a run is
// left out of the measurement rather than guessed at.
struct Bar {
    std::vector<Onset> clicks;
    long long next_accent = 0;  // the frame of the downbeat of the bar after.  A frame
                                // rather than an iterator into the accent list: a Bar
                                // outlives the list it was cut from whenever that list
                                // was a temporary, and the compiler cannot warn about it.
};

std::vector<Bar> bars(const std::vector<Onset>& got, const std::vector<Onset>& acc) {
    std::vector<Bar> out;
    for (size_t i = 0; i + 1 < acc.size(); ++i) {
        Bar bar;
        for (const Onset& o : got) {
            if (o.frame < acc[i].frame)
                continue;
            if (o.frame >= acc[i + 1].frame)
                break;
            bar.clicks.push_back(o);
        }
        bar.next_accent = acc[i + 1].frame;
        out.push_back(bar);
    }
    return out;
}

// The tempo a whole bar was playing at: its length is the gap between its own downbeat
// and the next one, and at that tempo one beat is one period, so the bar is as many
// periods as it has clicks.  The gap that closes a bar already belongs to the new
// tempo - the ladder steps up on the downbeat, not part way through a bar - which is
// why a bar is measured by its length and not by the gaps between its own clicks.
double measured_bar_bpm(const Bar& bar) {
    if (bar.clicks.empty())
        return 0.0;
    const double span = static_cast<double>(bar.next_accent - bar.clicks.front().frame);
    return 60.0 * kMetroSampleRate * static_cast<double>(bar.clicks.size()) / span;
}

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

    // Practice mode: one bar is one repetition, the tempo that was set is bar one,
    // and every bar that finishes adds the step to the tempo the next one plays at.
    // The step is a number of BPM here rather than the percent a song's speed moves
    // by, but it is the same row in the settings behind both.
    {
        Metronome m(kMetroSampleRate, true);
        m.set_bpm(100);
        m.set_beats(4);
        if (m.practice_mode())
            fail("practice is on before it was asked for");
        if (m.practice_rep() != 0)
            fail("practice_rep() is " + std::to_string(m.practice_rep()) + " with practice off");
        m.set_practice(true, 3);
        if (!m.practice_mode())
            fail("practice mode did not turn on");
        if (m.practice_step_bpm() != 3)
            fail("practice_step_bpm(): " + std::to_string(m.practice_step_bpm()));
        if (m.base_bpm() != 100)
            fail("base_bpm(): " + std::to_string(m.base_bpm()));
        if (m.practice_rep() != 1)
            fail("practice_rep() at the start of a run: " + std::to_string(m.practice_rep()));
        m.start();
        // 506880 frames: five whole bars at 100, 103, 106, 109 and 112 BPM, and well
        // into the sixth bar, the one the click is on now at 115.
        Samples s;
        pump(m, s, 990, 512);
        const std::vector<Onset> got = onsets(s), acc = accents(got);
        const std::vector<Bar> bs = bars(got, acc);
        const int want[5] = {100, 103, 106, 109, 112};
        if (bs.size() != 5)
            fail("100 BPM practice: " + std::to_string(bs.size()) + " full bars, expected 5");
        for (size_t i = 0; i < bs.size() && i < 5; ++i) {
            if (bs[i].clicks.size() != 4)
                fail("100 BPM practice: bar " + std::to_string(i + 1) + " has " +
                     std::to_string(bs[i].clicks.size()) + " clicks, expected 4");
            const double bpm = measured_bar_bpm(bs[i]);
            if (std::fabs(bpm - want[i]) > 1.0)
                fail("100 BPM practice: bar " + std::to_string(i + 1) + " plays at " +
                     std::to_string(bpm) + " BPM, expected " + std::to_string(want[i]));
        }
        for (const Bar& bar : bs)
            for (const Onset& o : bar.clicks)
                if (o.frame != bar.clicks.front().frame && o.peak >= bar.clicks.front().peak)
                    fail("100 BPM practice: a bar has two clicks as loud as its downbeat");
        const int rep = m.practice_rep();
        const int bpm = m.bpm();
        if (rep != 6 || bpm != 115)
            fail("100 BPM practice: bar " + std::to_string(rep) + " at " + std::to_string(bpm) +
                 " BPM, expected bar 6 at 115 BPM");
        m.stop();
        if (m.bpm() != 100)
            fail("practice stop: bpm is " + std::to_string(m.bpm()) + ", expected the 100 it was set to");
        if (m.practice_rep() != 1)
            fail("practice stop: rep is " + std::to_string(m.practice_rep()));
        std::printf("  OK  100 BPM with 3 a bar walks %d, %d, %d, %d, %d BPM: %zu full bars, "
                    "%zu clicks, bar %d at %d BPM, and stop puts 100 back\n",
                    want[0], want[1], want[2], want[3], want[4], bs.size(), got.size(), rep, bpm);
    }

    // The ladder climbs to the fastest tempo the metronome goes to and stays there.
    // That ceiling is its own 250 BPM, not the "Practice max %" row, which is about
    // how fast a song may be taken.
    {
        Metronome m(kMetroSampleRate, true);
        m.set_bpm(248);
        m.set_beats(4);
        m.set_practice(true, 5);
        m.start();
        Samples s;
        pump(m, s, 400, 512);  // 204800 frames: a bar at 248, then bars at 250
        if (m.bpm() != kMaxMetroBpm)
            fail("the 250 BPM ceiling: bpm() is " + std::to_string(m.bpm()) + " mid-run");
        const int capped_rep = m.practice_rep();
        m.stop();
        const std::vector<Onset> got = onsets(s), acc = accents(got);
        const std::vector<Bar> bs = bars(got, acc);
        if (bs.size() < 3)
            fail("the 250 BPM ceiling: only " + std::to_string(bs.size()) + " full bars");
        for (size_t i = 1; i < bs.size(); ++i) {
            const double bpm = measured_bar_bpm(bs[i]);
            if (std::fabs(bpm - kMaxMetroBpm) > 1.0)
                fail("the 250 BPM ceiling: bar " + std::to_string(i + 1) + " plays at " +
                     std::to_string(bpm) + " BPM");
        }
        if (m.bpm() != 248)
            fail("the 250 BPM ceiling: stop left " + std::to_string(m.bpm()) +
                 " BPM, expected the 248 it was set to");
        std::printf("  OK  248 BPM with 5 a bar caps at %d BPM: %zu bars to bar %d, none "
                    "faster, and stop puts 248 back\n",
                    kMaxMetroBpm, bs.size(), capped_rep);
    }

    // The ceiling is a setting now, not the metronome's top speed: a lower cap stops
    // the ladder at the cap, and the tempo that was set is what stopping puts back.
    {
        Metronome m(kMetroSampleRate, true);
        m.set_bpm(100);
        m.set_beats(4);
        m.set_practice(true, 10, 140);
        m.start();
        if (m.practice_cap() != 140)
            fail("cap 140: practice_cap() is " + std::to_string(m.practice_cap()));
        Samples s;
        pump(m, s, 1200, 512);  // 12.8 s: 100, 110, 120, 130, then 140 and no further
        if (m.bpm() != 140)
            fail("cap 140: bpm() is " + std::to_string(m.bpm()) + " mid-run, expected the cap");
        const int capped_rep = m.practice_rep();
        m.stop();
        const std::vector<Onset> got = onsets(s), acc = accents(got);
        const std::vector<Bar> bs = bars(got, acc);
        if (bs.size() < 5)
            fail("cap 140: only " + std::to_string(bs.size()) + " full bars");
        for (size_t i = 1; i < bs.size(); ++i) {
            const double bpm = measured_bar_bpm(bs[i]);
            if (bpm > 141.0)
                fail("cap 140: bar " + std::to_string(i + 1) + " plays at " +
                     std::to_string(bpm) + " BPM, above the cap");
        }
        // The bars it has time for at the end are the capped ones.
        for (size_t i = bs.size() - 2; i < bs.size(); ++i) {
            const double bpm = measured_bar_bpm(bs[i]);
            if (std::fabs(bpm - 140) > 1.0)
                fail("cap 140: bar " + std::to_string(i + 1) + " plays at " +
                     std::to_string(bpm) + " BPM, expected the cap");
        }
        if (m.bpm() != 100)
            fail("cap 140: stop left " + std::to_string(m.bpm()) +
                 " BPM, expected the 100 it was set to");
        std::printf("  OK  100 BPM with 10 a bar and a cap of 140 climbs to bar %d at the "
                    "cap and no further\n", capped_rep);
    }

    // A cap only ever stops the ladder climbing.  A tempo faster than the cap is one
    // the player chose, so the cap does not pull it down.
    {
        Metronome m(kMetroSampleRate, true);
        m.set_bpm(200);
        m.set_beats(4);
        m.set_practice(true, 5, 120);
        m.start();
        Samples s;
        pump(m, s, 500, 512);  // 5.3 s at 200 BPM: several whole bars
        if (m.bpm() != 200)
            fail("a cap of 120 beside a tempo of 200: bpm() is " + std::to_string(m.bpm()));
        m.stop();
        const std::vector<Onset> got = onsets(s), acc = accents(got);
        const std::vector<Bar> bs = bars(got, acc);
        if (bs.size() < 4)
            fail("a cap of 120 beside a tempo of 200: only " + std::to_string(bs.size()) +
                 " full bars");
        for (const Bar& bar : bs) {
            const double bpm = measured_bar_bpm(bar);
            if (std::fabs(bpm - 200) > 1.0)
                fail("a cap of 120 beside a tempo of 200: a bar plays at " +
                     std::to_string(bpm) + " BPM");
        }
        if (m.bpm() != 200)
            fail("a cap of 120 beside a tempo of 200: stop left " + std::to_string(m.bpm()) +
                 " BPM");
        std::printf("  OK  a cap of 120 beside a tempo of 200 keeps 200: the cap is a "
                    "ceiling on the ladder, not a speed limit on the number\n");
    }

    // Raising or lowering the cap while a run is going takes the ladder over from the
    // next bar, and it does not restart the climb the way changing the step does.
    {
        Metronome m(kMetroSampleRate, true);
        m.set_bpm(100);
        m.set_beats(4);
        m.set_practice(true, 10);
        m.start();
        Samples s;
        pump(m, s, 100, 512);  // 2.34 s: still inside the first bar at 100 BPM
        m.set_practice_cap(120);
        pump(m, s, 900, 512);  // 9.6 s more: the ladder climbs 100, 110, stops at 120
        if (m.bpm() != 120)
            fail("a cap set mid-run: bpm() is " + std::to_string(m.bpm()) +
                 ", expected the 120 the cap is");
        const int rep = m.practice_rep();
        const int bpm = m.bpm();
        m.stop();
        const std::vector<Bar> bs = bars(onsets(s), accents(onsets(s)));
        if (bs.size() < 4)
            fail("a cap set mid-run: only " + std::to_string(bs.size()) + " full bars");
        for (size_t i = 2; i < bs.size(); ++i) {
            const double measured = measured_bar_bpm(bs[i]);
            if (std::fabs(measured - 120) > 1.0)
                fail("a cap set mid-run: bar " + std::to_string(i + 1) + " plays at " +
                     std::to_string(measured) + " BPM");
        }
        std::printf("  OK  a cap of 120 set during the first bar holds bar %d at %d BPM: "
                    "the ladder climbs 100, 110 and stops at the cap\n", rep, bpm);
    }

    // What a repetition is follows the bar length: with one beat to the bar every
    // click closes one, so the ladder steps on every click.
    {
        Metronome m(kMetroSampleRate, true);
        m.set_bpm(120);
        m.set_beats(1);
        m.set_practice(true, 2);
        m.start();
        Samples s;
        pump(m, s, 200, 512);  // 102400 frames: about five clicks even at 120 BPM
        if (m.bpm() <= 120)
            fail("one beat a bar: bpm() is " + std::to_string(m.bpm()) + " mid-run");
        const int stepped_bpm = m.bpm();
        m.stop();
        const std::vector<Onset> got = onsets(s);
        if (got.size() < 5)
            fail("one beat a bar: only " + std::to_string(got.size()) + " clicks");
        for (size_t i = 1; i < got.size(); ++i) {
            const int want = 120 + 2 * static_cast<int>(i - 1);
            const long long gap = got[i].frame - got[i - 1].frame;
            if (std::llabs(gap - period_at(want)) > 1)
                fail("one beat a bar: click " + std::to_string(i) + " is " + std::to_string(gap) +
                     " frames after the last one, expected " + std::to_string(period_at(want)) +
                     " for " + std::to_string(want) + " BPM");
        }
        std::printf("  OK  one beat a bar steps every click: %zu clicks, %d to %d BPM in %d BPM\n",
                    got.size(), 120, stepped_bpm, 2);
    }

    // Editing the step while a run is going keeps the bar playing now and walks on
    // from the tempo it reached, which is what the Player does to the repetition a
    // song is on: a ladder does not drop back down a rung it has already climbed.
    {
        Metronome m(kMetroSampleRate, true);
        m.set_bpm(120);
        m.set_beats(4);
        m.set_practice(true, 3);
        m.start();
        Samples s;
        pump(m, s, 450, 512);  // 230400 frames: two bar boundaries, so bar 3 at 126
        if (m.practice_rep() != 3)
            fail("step edit mid-run: bar " + std::to_string(m.practice_rep()) +
                 ", expected 3");
        if (m.bpm() != 126)
            fail("step edit mid-run: " + std::to_string(m.bpm()) + " BPM, expected 126");
        m.set_practice_ramp(1);
        if (m.practice_step_bpm() != 1)
            fail("set_practice_ramp(): step is " + std::to_string(m.practice_step_bpm()));
        if (m.bpm() != 126)
            fail("set_practice_ramp(): jumped the bar playing now to " + std::to_string(m.bpm()));
        if (m.base_bpm() != 126)
            fail("set_practice_ramp(): base is " + std::to_string(m.base_bpm()) +
                 ", expected the 126 it reached");
        pump(m, s, 480, 512);  // through bar 4 at 127, and into bar 5
        m.stop();
        const std::vector<Onset> got = onsets(s), acc = accents(got);
        const std::vector<Bar> bs = bars(got, acc);
        if (bs.size() != 5)
            fail("step edit mid-run: " + std::to_string(bs.size()) + " full bars, expected 5");
        if (bs.size() >= 5) {
            const double bar3 = measured_bar_bpm(bs[2]), bar4 = measured_bar_bpm(bs[3]);
            if (std::fabs(bar3 - 126) > 1.0)
                fail("step edit mid-run: the bar it was on plays at " + std::to_string(bar3));
            if (std::fabs(bar4 - 127) > 1.0)
                fail("step edit mid-run: the next bar plays at " + std::to_string(bar4) +
                     ", expected 127");
        }
        if (m.bpm() != 126)
            fail("step edit mid-run: stop left " + std::to_string(m.bpm()) +
                 " BPM, expected the re-anchored base 126");
        std::printf("  OK  step 3 to 1 mid-run: bar at 126 BPM holds, the next walks on at 127\n");
    }

    // Naming a tempo while a practice run is going restarts the ladder there, and a
    // step below one is still a step.
    {
        Metronome m(kMetroSampleRate, true);
        m.set_practice(true, 0);
        if (m.practice_step_bpm() != 1)
            fail("step 0: practice_step_bpm() is " + std::to_string(m.practice_step_bpm()));
        m.set_bpm(120);
        m.set_beats(4);
        m.start();
        Samples s;
        pump(m, s, 350, 512);  // 179200 frames: whole bars at 120 and 121, into the one at 122
        const std::vector<Onset> got = onsets(s), acc = accents(got);
        const std::vector<Bar> bs = bars(got, acc);
        if (bs.size() < 2)
            fail("one BPM a bar: only " + std::to_string(bs.size()) + " full bars");
        if (bs.size() >= 2) {
            if (std::fabs(measured_bar_bpm(bs[0]) - 120) > 1.0)
                fail("one BPM a bar: bar 1 at " + std::to_string(measured_bar_bpm(bs[0])));
            if (std::fabs(measured_bar_bpm(bs[1]) - 121) > 1.0)
                fail("one BPM a bar: bar 2 at " + std::to_string(measured_bar_bpm(bs[1])));
        }
        if (m.practice_rep() != 3 || m.bpm() != 122)
            fail("one BPM a bar: bar " + std::to_string(m.practice_rep()) + " at " +
                 std::to_string(m.bpm()) + " BPM, expected bar 3 at 122 BPM");
        m.set_bpm(150);  // renaming the tempo mid-run
        if (m.base_bpm() != 150)
            fail("renaming a tempo mid-run: base is " + std::to_string(m.base_bpm()));
        if (m.practice_rep() != 1)
            fail("renaming a tempo mid-run: bar " + std::to_string(m.practice_rep()) +
                 ", expected 1");
        pump(m, s, 110, 512);  // past the bar boundary after it, which climbs from the new base
        if (m.practice_rep() != 2 || m.bpm() != 151)
            fail("renaming a tempo mid-run: bar " + std::to_string(m.practice_rep()) + " at " +
                 std::to_string(m.bpm()) + " BPM, expected bar 2 at 151 BPM");
        m.stop();
        if (m.bpm() != 150)
            fail("renaming a tempo mid-run: stop leaves " + std::to_string(m.bpm()));
        std::printf("  OK  a step of 0 is 1 BPM, and naming a tempo mid-run restarts the "
                    "ladder there: 120, 121, then 150, 151\n");
    }

    // Switching practice on and off under a running click: a tempo already reached is
    // not dropped when the mode goes away, and START takes the ladder from the tempo
    // the click is actually at when the mode is switched on.
    {
        Metronome m(kMetroSampleRate, true);
        m.set_bpm(120);
        m.set_beats(4);
        m.start();
        Samples s;
        pump(m, s, 300, 512);  // 153600 frames at 120: three bars, and it climbs nowhere
        if (m.bpm() != 120)
            fail("practice off: the click moved to " + std::to_string(m.bpm()) + " BPM on its own");
        m.set_practice(true, 2);  // anchored at the 120 it is playing at
        pump(m, s, 91, 512);      // 46592 frames more: into the bar at 122, short of its end
        if (m.practice_rep() != 2)
            fail("practice on mid-run: bar " + std::to_string(m.practice_rep()) +
                 ", expected 2");
        if (m.bpm() != 122)
            fail("practice on mid-run: bar after it is at " + std::to_string(m.bpm()) +
                 " BPM, expected 122");
        m.set_practice(false, 2);
        if (m.practice_mode())
            fail("practice off: practice_mode() is still on");
        if (m.practice_rep() != 0)
            fail("practice off: practice_rep() is " + std::to_string(m.practice_rep()));
        if (m.bpm() != 122)
            fail("practice off: dropped the click to " + std::to_string(m.bpm()) +
                 " BPM, expected it to stay at 122");
        pump(m, s, 350, 512);  // a bar at 122 and its boundary: with the ladder off, nothing moves
        if (m.bpm() != 122)
            fail("practice off: moved to " + std::to_string(m.bpm()) + " BPM without the ladder");
        m.stop();
        if (m.bpm() != 122)
            fail("practice off: stop left " + std::to_string(m.bpm()) +
                 " BPM, expected the 122 it was switched off at");
        m.set_practice(true, 2);  // on again, so the ladder takes the 122 it was left at
        m.start();
        if (m.bpm() != 122)
            fail("a new practice run: starts at " + std::to_string(m.bpm()) +
                 " BPM, expected the 122 it was left at");
        pump(m, s, 800, 512);
        const int climbed_bpm = m.bpm();
        m.stop();
        if (climbed_bpm < 124 || climbed_bpm > kMaxMetroBpm)
            fail("a new practice run: climbed to " + std::to_string(climbed_bpm));
        if (m.bpm() != 122)
            fail("a new practice run: stop left " + std::to_string(m.bpm()) +
                 " BPM, expected the 122 the run started at");
        std::printf("  OK  practice on and off mid-run: 120 holds, 122 reached, 122 kept, "
                    "and a new run walks on from 122\n");
    }

    if (failures) {
        std::printf("metronome test: %d FAIL\n", failures);
        return 1;
    }
    std::printf("metronome test: all checks passed\n");
    return 0;
}
