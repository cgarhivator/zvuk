// SPDX-License-Identifier: GPL-2.0-or-later
// SPDX-FileCopyrightText: 2026 Ivan Arsic
// Unity bypass: at 1.00x and 0 st the player must copy the decoded samples straight
// out instead of pushing them through the stretcher.
//
// Three measurements carry the proof, and none of them goes through the player's
// own speed bookkeeping (consume() counts samples against the nominal speed, so it
// can only ever agree with what it was told):
//  - bit-identity. Stretched audio never matches the decoded input sample for
//   sample, and the raw copy always does, so a long window that matches exactly
//   can only have come from the bypass - and an exact copy pins the rate too.
//  - throughput over a whole file. Walking from the first sample of the file to
//   the last pins both ends, so whatever the engine buffered on the way cancels
//   out: n input samples have to come out as n / speed samples.
//  - the seam. Walking backwards from the last sample delivered pins the copied
//   part's position in the input exactly, which says where the stretcher handed
//   over. A hole at the hand-over is a step in the waveform, and a step is a click.
//
// Everything is pumped by hand with the internal silent pump switched off: no wall
// clock and no audio device take part, so the numbers are deterministic.
#include "decoder.h"
#include "player.h"

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <thread>
#include <vector>

static int failures = 0;

static void expect(bool ok, const char* what, double got, double want) {
    if (!ok)
        ++failures;
    std::printf("  %-46s got=%10.4f want=%10.4f %s\n", what, got, want,
                ok ? "OK" : "FAIL");
}

static constexpr unsigned int kStep = 1024;

// Delivers up to 'frames' samples into 'into'. consume() answers "nothing ready
// yet" with a silent block, which is either the feeder not having caught up
// (wait) or the end of the file (stop); it also reports how much it really
// filled, so padding is never mistaken for audio. Returns samples delivered.
static unsigned int pump(Player& p, unsigned int frames, std::vector<float>& into,
                         bool* at_end) {
    unsigned int left = frames, total = 0;
    int starved = 0;
    while (left > 0) {
        unsigned int want = left < kStep ? left : kStep;
        std::vector<float> buf(want);
        unsigned int got = p.consume(buf.data(), want);
        if (got == 0) {
            if (!p.is_playing()) {
                if (at_end)
                    *at_end = true;
                break;  // end of file: consume() switched to silence
            }
            if (++starved > 20000) {
                std::printf("  pump starved after %zu samples\n", into.size());
                ++failures;
                return total;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
            continue;
        }
        starved = 0;
        into.insert(into.end(), buf.begin(), buf.begin() + got);
        left -= got;
        total += got;
    }
    return total;
}

// Pump to the end of the file and report how many output samples it took to walk
// the whole thing. 'speed' is what the player was asked for; the answer must be
// n / speed samples, whatever the engine buffered on the way.
static long traverse(Player& p, std::vector<float>& into) {
    long total = 0;
    int starved = 0;
    while (p.is_playing()) {
        std::vector<float> buf(4096);
        unsigned int got = p.consume(buf.data(), 4096);
        if (got == 0) {
            if (!p.is_playing())
                break;
            if (++starved > 20000) {
                std::printf("  traverse starved after %ld samples\n", total);
                ++failures;
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
            continue;
        }
        starved = 0;
        into.insert(into.end(), buf.begin(), buf.begin() + got);
        total += static_cast<long>(got);
    }
    return total;
}

// One crossing, measured sharply. The caller has been delivering stretched audio at
// 'speed'; the caller then switches back to 1.00x, and the raw copy runs to the end of
// the file, so both sides of the hand-over are pinned without measuring any timing:
//  - walking backwards from the last sample delivered stops at the first stretched
//   sample, which pins the input position 'resume' the copy restarted at;
//  - 'made' counts everything the stretcher delivered before that sample.
// The stretcher had been given 'resume' samples at a time ratio of 1/speed, so the
// stretched side covers resume / speed output samples. The copy starts at the position
// the feeder had reached, which is 'resume'; if the stretcher still held a backlog when
// the copy took over, the audio jumps forward by 'hole' input samples - 221 ms of
// music missing at the test file's 22050 Hz, which is the click a dropped backlog makes.
// The flush is allowed to overshoot slightly (the extra a final flush releases is a
// few hundred samples at most), but it must not fall short: feeders that drop the
// backlog land 4887 samples ahead.
static void expect_seam(Player& p, const std::vector<float>& orig, long n, const char* label,
                        std::vector<float>& all, double speed) {
    long fed_at_seam = p.fed_frames();  // input the stretcher had been given
    traverse(p, all);  // the rest of the file: backlog, then the raw copy

    long total = static_cast<long>(all.size());
    long i = total - 1;
    long k = n - 1;
    while (i >= 0 && k >= 0 && all[static_cast<size_t>(i)] == orig[static_cast<size_t>(k)]) {
        --i;
        --k;
    }
    long copied = n - 1 - k;                            // samples that came out as a copy
    long resume = k + 1;                                // input position it restarted at
    long made = total - copied;                         // stretcher samples before that
    double hole = static_cast<double>(resume) - static_cast<double>(made) * speed;

    char name[128];
    std::snprintf(name, sizeof name, "%s: raw copy runs to the end", label);
    expect(copied == n - resume && copied > 4 * 1024, name, static_cast<double>(copied),
           static_cast<double>(n - resume));

    // Nothing may be missing at the seam. The bound is generous in the harmless
    // direction (a flush may hand back a little more than the backlog it was holding:
    // the player lands between -387 and -232 samples here) and tight in the direction
    // that drops audio: a feeder that leaves the backlog in the engine hands over
    // 4887 samples later, which is what tests/bypasscheck.sh measures.
    std::snprintf(name, sizeof name, "%s: no hole at the seam", label);
    expect(hole <= 900.0 && hole > -3000.0, name, hole, 900.0);

    // The copy picks up at the position the feeder had reached, not somewhere else in
    // the file. The two snapshots can straddle one chunk still in flight (512) and the
    // output queue the listener had not drained yet (at most the 0.2 s buffer).
    std::snprintf(name, sizeof name, "%s: it restarts where it left off", label);
    long straddle = fed_at_seam - resume;
    expect(straddle >= -512 && straddle <= 4410, name, static_cast<double>(resume),
           static_cast<double>(fed_at_seam));

    std::snprintf(name, sizeof name, "%s: the file is read once, no gap", label);
    expect(p.fed_frames() == n, name, static_cast<double>(p.fed_frames()),
           static_cast<double>(n));
}

// Frequency with the strongest component between 'lo' and 'hi' Hz, over a Hann-windowed
// stretch of 'len' samples starting at 'from'. One Hertz resolution is plenty here: the
// tones in the test file are 440 Hz apart from where a shifted one lands.
static double dominant_freq(const std::vector<float>& x, long from, long len, int sr, double lo,
                            double hi) {
    long count = std::min(len, static_cast<long>(x.size()) - from);
    double best_f = lo, best_mag = -1.0;
    for (double f = lo; f <= hi; f += 1.0) {
        double re = 0.0, im = 0.0;
        for (long i = 0; i < count; ++i) {
            double w = 0.5 - 0.5 * std::cos(2.0 * M_PI * static_cast<double>(i) / (count - 1));
            double v = x[static_cast<size_t>(from + i)] * w;
            double angle = 2.0 * M_PI * f * static_cast<double>(i) / sr;
            re += v * std::cos(angle);
            im -= v * std::sin(angle);
        }
        double mag = std::sqrt(re * re + im * im);
        if (mag > best_mag) {
            best_mag = mag;
            best_f = f;
        }
    }
    return best_f;
}

int main(int argc, char** argv) {
    // long22.wav (60 s at 22050 Hz): the checks below walk whole files, and
    // running into the end mid-check would be a false failure.
    AudioData audio = load_audio(argv[1]);
    Player p(audio, /*no_audio=*/true, /*internal_pump=*/false);
    const int sr = p.sample_rate();
    const long n = p.total_frames();
    const long sec = sr;
    const std::vector<float>& orig = audio.samples;
    std::printf("file: %s  %d Hz  %d channel%s  %ld frames\n", argv[1], sr, p.channels(),
                p.channels() == 1 ? "" : "s", n);
    // This harness reads every array as a stream of single samples, which is only
    // true of a mono file.  long22.wav is mono; the stereo checks are stereotest's job.
    expect(p.channels() == 1, "fixture is mono", p.channels(), 1.0);

    // 1) Straight through at 1.00x / 0 st: the whole file arrives bit identical to
    // the decoded input - no startup delay, no resampling, no time stretch, and
    // exactly n samples of output for n samples of input.
    p.toggle_play();
    std::vector<float> whole;
    long out = traverse(p, whole);
    bool identical = out == n && std::memcmp(whole.data(), orig.data(),
                                             static_cast<size_t>(n) * sizeof(float)) == 0;
    expect(identical, "unity: whole file bit-identical to input",
           static_cast<double>(whole.size()), static_cast<double>(n));
    expect(p.fed_frames() == n, "unity: the file is read once, no gap",
           static_cast<double>(p.fed_frames()), static_cast<double>(n));
    std::vector<float> extra(kStep, 1.0f);
    expect(p.consume(extra.data(), kStep) == 0 && !p.is_playing(),
           "unity: the pass ends at the file end", 0.0, 0.0);

    // 2) 1.03x to the end: n / 1.03 output samples, i.e. the stretcher really
    // moves through the file faster. A bypass left switched on here would answer
    // with n samples.
    {
        p.seek(0.0);
        p.toggle_play();  // paused at the end: rewind first, then play
        p.bump_speed(kSpeedStep);  // 1.00 -> 1.03
        double speed = p.speed();
        std::vector<float> fast;
        long fast_out = traverse(p, fast);
        double want = static_cast<double>(n) / speed;
        expect(std::abs(fast_out / want - 1.0) < 0.015, "1.03x: output samples",
               static_cast<double>(fast_out), want);
        expect(p.fed_frames() == n, "1.03x: the file is read once, no gap",
               static_cast<double>(p.fed_frames()), static_cast<double>(n));
    }

    // 3) Pitch only, speed still 1.00x: the engine has real work to do, so the
    // bypass must stay off, yet the time must not change - n samples out.
    {
        p.seek(0.0);
        p.reset_speed_pitch();
        p.toggle_play();
        for (int i = 0; i < 2; ++i)
            p.bump_pitch(kPitchStep);  // +2 st at 1.00x
        std::vector<float> shifted;
        long shifted_out = traverse(p, shifted);
        expect(std::abs(shifted_out / static_cast<double>(n) - 1.0) < 0.015,
               "pitch +2 st at 1.00x: output samples",
               static_cast<double>(shifted_out), static_cast<double>(n));

        // The stretcher really retuned the audio: the file's tone sits at 440 Hz, and two
        // semitones up is a factor of 2^(2/12) = 1.1225, so it lands near 494 Hz. With the
        // bypass wrongly left switched on the output would be a copy of the input and the
        // tone would still be at 440 Hz.
        double was = dominant_freq(orig, sec, 2 * sec, sr, 300.0, 700.0);
        double now = dominant_freq(shifted, sec, 2 * sec, sr, 300.0, 700.0);
        double moved_to = was * std::pow(2.0, 2.0 / 12.0);
        std::printf("  tone: %d Hz in the file, %d Hz after +2 st (want %d Hz)\n",
                    static_cast<int>(was + 0.5), static_cast<int>(now + 0.5),
                    static_cast<int>(moved_to + 0.5));
        expect(std::abs(now - moved_to) <= 8.0, "pitch +2 st: the tone moves up a tone", now,
               moved_to);
    }

    // 4) The hand-over, at four different places in the file. Each run plays stretched
    // audio up to a point and switches back to 1.00x while playing, and every one of
    // them pays for its seam on its own: the stretcher holds output it has not handed
    // back yet - Bungee keeps its whole analysis window in hand, and `available`
    // reports 0 while frames are still inside the engine - so the crossing has to
    // close the stream and pull those frames into the output queue before the raw
    // copy starts. Four places, early and late, so the proof does not rest on where a
    // single crossing happened to fall.
    {
        const double crossing[] = {4.0, 12.0, 24.0, 40.0};
        for (double at : crossing) {
            p.seek(0.0);
            p.reset_speed_pitch();
            p.bump_speed(kSpeedStep);  // 1.03x from the first sample on
            double speed = p.speed();
            p.toggle_play();

            std::vector<float> delivered;
            pump(p, static_cast<unsigned int>(at * sec), delivered, nullptr);
            p.reset_speed_pitch();  // 1.03 -> 1.00: the crossing under test

            char label[64];
            std::snprintf(label, sizeof label, "seam at %3.0fs", at);
            expect_seam(p, orig, n, label, delivered, speed);
        }
    }

    std::printf("%s\n", failures ? "BYPASS TEST FAILED" : "bypass test ok");
    return failures ? 1 : 0;
}
