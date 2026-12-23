// SPDX-License-Identifier: GPL-2.0-or-later
// SPDX-FileCopyrightText: 2026 Ivan Arsic
// Stereo end to end: the decoder, the stretcher and the Player must all keep left
// and right apart, and everything the controls do to a mono file must do to a
// stereo file.
//
// Four things this pins down:
//
//  * A file wider than stereo is folded to left and right by averaging alternate
//    channels (mono stays mono, two channels pass through untouched), so a surround
//    file keeps some width instead of collapsing to one channel.
//  * At 1.00x / 0 st the frames handed to the device are the decoded frames,
//    interleaved, both sides intact.
//  * With the stretcher running, each side of a stereo file keeps the audio and the
//    energy the same side would have had through a mono player, and a side is never
//    filled with its neighbour's audio: a stereo file is two runs, not one mono run
//    with the buffer written twice.
//  * The waveform view stays one value per frame - a mono downmix - so the drawing
//    code never has to know about channels.
//
// The tempo itself (how much input a given speed consumes) is bypasstest's job;
// here the point is that stereo does not change it and does not mix the sides.
//
// Two stereo fixtures are used, because they prove different things:
//
//   stereo_lr.wav          two unrelated tones, one per side.  Nothing matches
//                          between the sides, so it catches a channel being fed
//                          with its neighbour, and its two pitch marks show which
//                          pitch the engine really applied.
//   correlated_stereo.wav  the same source in both sides at two levels, which is
//                          the shape of a real stereo mix.  Two sides of one source:
//                          this is the fixture held to sample-for-sample agreement,
//                          and to keeping the image it was written with.
//
// Comparing a stretched stereo side with a stretched mono run is not a comparison of
// sample values, and it is worth spelling out why.  A time stretcher analyses a grain of
// input and hands back windowed, phase-shifted pieces: how much the two sides of a stereo
// file influence each other, and how the phases of those pieces line up, are properties
// of the engine, not promises the player can make.  Measured with the engines tried here,
// the sample-for-sample distance between a stretched stereo side and the same side played
// alone ranges from indistinguishable to a large part of the side's own level - the
// second of those on two unrelated tones, where the difference is only which way the tone
// came out phased.  So the comparison is made in the terms an ear can hear: a side keeps
// the level a mono run would have put on that side, to a few percent; a side keeps its own
// audio rather than its neighbour's, measured in the frequency band of its own tone; two
// sides of one source come back sample for sample, up to engine dither; and the
// correlation between the two sides, which is what holds a stereo image together, survives
// at the value the file was written at.
//
// On top of that, a side is held to the balance between the sides and the pitch that was
// asked for.
//
// The overshoot trim (Player::apply_headroom) is switched off for the comparisons that put
// a mono run next to a stereo run, and only for those.  Its gain is shared by the channels
// - which is what keeps a stereo image together - and it is taken from the peaks the run
// sees, so a run of one side and a run of both sides of the same material legitimately come
// out at different levels: the stereo run is trimmed by the louder side.  Asking a side to
// hold the level its own mono run had, sample for sample, is asking the stretcher seam, so
// the trim is out of that comparison.  What the trim owes a stereo file - one gain for both
// sides, balance intact, no channel trimmed against its neighbour - is t_headroom's job.
//
//   t_stereo <data directory> [directory to write generated fixtures into]
#include "decoder.h"
#include "player.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <thread>
#include <vector>

namespace {

int failures = 0;

void expect(bool ok, const char* what, double got, double want) {
    if (!ok)
        ++failures;
    std::printf("  %-52s got=%10.4f want=%10.4f %s\n", what, got, want, ok ? "OK" : "FAIL");
}

long frames_of(const AudioData& a) { return static_cast<long>(a.samples.size()) / a.channels; }

double absmax(const std::vector<float>& v) {
    double m = 0.0;
    for (float x : v)
        m = std::max(m, std::fabs((double)x));
    return m;
}

// Largest deviation from 'want' anywhere in v: a channel that holds one constant
// value has a spread of 0.
double spread(const std::vector<float>& v, double want) {
    double d = 0.0;
    for (float x : v)
        d = std::max(d, std::fabs((double)x - want));
    return d;
}

double maxdiff(const std::vector<float>& a, const std::vector<float>& b) {
    double d = 0.0;
    size_t n = std::min(a.size(), b.size());
    for (size_t i = 0; i < n; ++i)
        d = std::max(d, std::fabs((double)a[i] - (double)b[i]));
    return d;
}

double rms(const std::vector<float>& v) {
    double s = 0.0;
    for (float x : v)
        s += (double)x * (double)x;
    return std::sqrt(s / (double)std::max<size_t>(1, v.size()));
}

// How far a side's level moved from the same side played alone, as a fraction of that
// mono run's level.  Sample values are the wrong thing to ask a phase vocoder about: a
// stretched tone can come back with its phase moved, which reverses individual samples
// while leaving the sound the same.  The level a side carries is the audible question,
// and it is the one that means the same thing for every engine.
double level_drift(const std::vector<float>& a, const std::vector<float>& b) {
    return std::fabs(rms(a) / std::max(rms(b), 1e-9) - 1.0);
}

// Normalised cross-correlation: 1 when one side is a scaled copy of the other, 0 when
// they share nothing.  For a mix it is the stereo image - how much the two sides still
// belong to the same source.
double corr(const std::vector<float>& a, const std::vector<float>& b) {
    const size_t n = std::min(a.size(), b.size());
    double sab = 0.0, sa = 0.0, sb = 0.0;
    for (size_t i = 0; i < n; ++i) {
        const double x = a[i], y = b[i];
        sab += x * y;
        sa += x * x;
        sb += y * y;
    }
    if (sa < 1e-12 || sb < 1e-12)
        return 0.0;
    return sab / std::sqrt(sa * sb);
}

// Goertzel: how much of v sits at 'hz'.  Maxed over a handful of neighbouring
// frequencies, so a stretcher that lands a tone a percent or two off the exact number
// is still counted as holding it.  A magnitude, comparable between two runs of the same
// tone; it is unaffected by the phase a phase vocoder may have moved.
double goertzel(const std::vector<float>& v, int rate, double hz) {
    const double coeff = 2.0 * std::cos(2.0 * M_PI * hz / (double)rate);
    double s1 = 0.0, s2 = 0.0;
    for (float x : v) {
        const double s0 = coeff * s1 - s2 + x;
        s2 = s1;
        s1 = s0;
    }
    return std::sqrt(s1 * s1 + s2 * s2 - coeff * s1 * s2);
}

double tone_energy(const std::vector<float>& v, int rate, double hz) {
    double best = 0.0;
    for (int k = -8; k <= 8; ++k)
        best = std::max(best, goertzel(v, rate, hz * (1.0 + k / 64.0)));
    return best;
}

// Interleaved frames -> one side on its own.
std::vector<float> channel_of(const std::vector<float>& in, int channels, int ch) {
    std::vector<float> out(in.size() / (size_t)channels);
    for (size_t i = 0; i < out.size(); ++i)
        out[i] = in[i * channels + ch];
    return out;
}

// Cycles per second in v, from positive-going zero crossings: crude, but a tone is
// exactly the kind of signal it answers, and it says what pitch the audio actually
// came out at without assuming anything about timing.
double tone_hz(const std::vector<float>& v, int rate) {
    long crossings = 0, counted = 0;
    for (size_t i = 1; i < v.size(); ++i) {
        if (v[i - 1] < 0.0f && v[i] >= 0.0f)
            ++crossings;
        ++counted;
    }
    if (!counted)
        return 0.0;
    return (double)crossings * rate / (double)counted;
}

// --------------------------------------------------------- a hand-written WAV ---
void w16(std::FILE* f, unsigned v) {
    std::fputc(v & 255, f);
    std::fputc((v >> 8) & 255, f);
}
void w32(std::FILE* f, unsigned v) {
    for (int i = 0; i < 4; ++i)
        std::fputc((v >> (8 * i)) & 255, f);
}

void wav_header(std::FILE* f, int rate, int channels, long frames) {
    const long bytes = frames * channels * 2;
    std::fwrite("RIFF", 1, 4, f);
    w32(f, 4u + 8u + 16u + 8u + (unsigned)bytes);
    std::fwrite("WAVEfmt ", 1, 8, f);
    w32(f, 16u);
    w16(f, 1u);                       // PCM
    w16(f, (unsigned)channels);
    w32(f, (unsigned)rate);
    w32(f, (unsigned)(rate * channels * 2));
    w16(f, (unsigned)(channels * 2)); // block align
    w16(f, 16u);                      // bits
    std::fwrite("data", 1, 4, f);
    w32(f, (unsigned)bytes);
}

bool write_pcm_file(const std::string& path, int channels, long frames) {
    // Every channel is one constant value, so the fold rule has exact numbers to
    // check against.  The values are chosen so that every case below lands on a
    // different answer.
    static const float val[8] = {0.40f, -0.30f, 0.20f, -0.10f, 0.05f, -0.05f, 0.02f, -0.02f};
    std::FILE* f = std::fopen(path.c_str(), "wb");
    if (!f)
        return false;
    wav_header(f, 22050, channels, frames);
    for (long i = 0; i < frames; ++i)
        for (int c = 0; c < channels; ++c)
            w16(f, (unsigned)(((int)std::lround((double)val[c] * 32767.0)) & 0xffff));
    std::fclose(f);
    return true;
}

// A deterministic pseudo-random generator, so the generated fixtures are the same
// file every run.
unsigned int lcg(unsigned int& s) {
    s = s * 1664525u + 1013904223u;
    return s >> 8;
}

// Six harmonics of 220 Hz, amplitude modulated, with a little noise: broadband and
// peak-rich, like a mix rather than like a test tone.  Normalised to -1 dBFS.
std::vector<float> mix_source(long frames, long rate) {
    std::vector<float> out(frames, 0.0f);
    unsigned int s = 12345u;
    for (long i = 0; i < frames; ++i) {
        double v = 0.0;
        for (int k = 1; k <= 6; ++k)
            v += (1.0 / k) * std::sin(2.0 * M_PI * 220.0 * k * (double)i / (double)rate + 0.7 * k);
        v *= 0.6 + 0.4 * std::sin(2.0 * M_PI * 2.5 * (double)i / (double)rate);
        v += 0.05 * ((double)lcg(s) / 16777216.0 - 0.5);
        out[i] = (float)v;
    }
    double peak = absmax(out);
    for (float& x : out)
        x = (float)((double)x / peak * 0.891);
    return out;
}

// The same source written to both sides at two different levels, which is what a
// stereo mix is: correlated, with the balance the mixer set.
bool write_mix_file(const std::string& path, long frames) {
    const long rate = 44100;
    std::vector<float> src = mix_source(frames, rate);
    std::FILE* f = std::fopen(path.c_str(), "wb");
    if (!f)
        return false;
    wav_header(f, (int)rate, 2, frames);
    for (long i = 0; i < frames; ++i)
        for (int c = 0; c < 2; ++c) {
            double v = src[i] * (c == 0 ? 1.0 : 0.45);
            w16(f, (unsigned)(((int)std::lround(v * 32767.0)) & 0xffff));
        }
    std::fclose(f);
    return true;
}

// ------------------------------------------------------------------ pumping ----
// Deliver up to 'frames' frames of the player's output, waiting out the moments
// where the feeder has not caught up, and stop at the end of the file.
unsigned int pump(Player& p, int channels, unsigned int frames, std::vector<float>& into,
                  bool* at_end) {
    unsigned int left = frames, total = 0;
    int starved = 0;
    while (left > 0) {
        unsigned int want = left < 1024 ? left : 1024;
        std::vector<float> buf(want * channels);
        unsigned int got = p.consume(buf.data(), want);
        if (got == 0) {
            if (!p.is_playing()) {
                if (at_end)
                    *at_end = true;
                break;  // end of file: consume() switched to silence
            }
            if (++starved > 20000) {
                std::printf("  pump starved after %zu frames\n", into.size() / channels);
                ++failures;
                return total;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
            continue;
        }
        starved = 0;
        into.insert(into.end(), buf.begin(), buf.begin() + got * channels);
        left -= got;
        total += got;
    }
    return total;
}

// One player, one fixed schedule: play 'warm' frames at 1.00x, then switch to
// 'speed'/'pitch' and play 'after' more.  Runs are always driven with the same
// schedule so that two players can be compared frame for frame.
std::vector<float> play_schedule(const AudioData& audio, double speed, double pitch,
                                 unsigned int warm, unsigned int after) {
    Player p(audio, true, false);
    p.toggle_play();
    std::vector<float> out;
    pump(p, audio.channels, warm, out, nullptr);
    p.set_speed(speed);
    p.set_pitch(pitch);
    pump(p, audio.channels, after, out, nullptr);
    return out;
}

AudioData mono_of(const AudioData& a, int ch) {
    AudioData m;
    m.samples = channel_of(a.samples, a.channels, ch);
    m.sample_rate = a.sample_rate;
    m.channels = 1;
    return m;
}

// ---------------------------------------------------------------- fold rules ----
void fold_checks(const std::string& tmp) {
    std::printf("=== fold rules (files with 1, 3, 4 and 5 channels)\n");
    // Channels hold 0.40, -0.30, 0.20, -0.10, 0.05 in that order.  Even channels
    // average into left, odd channels into right.
    struct Case {
        int channels;
        bool stereo;
        double want_l, want_r;  // as decoded, before the peak headroom
    };
    const Case cases[] = {
        {1, false, 0.40, 0.0},         // mono stays mono
        {3, true, 0.30, -0.30},        // (ch0+ch2)/2, ch1
        {4, true, 0.30, -0.20},        // (ch0+ch2)/2, (ch1+ch3)/2
        {5, true, 0.65 / 3.0, -0.20},  // (ch0+ch2+ch4)/3, (ch1+ch3)/2
    };
    for (const Case& c : cases) {
        std::string path = tmp + "/fold" + std::to_string(c.channels) + ".wav";
        if (!write_pcm_file(path, c.channels, 441)) {
            std::printf("  could not write %s\n", path.c_str());
            ++failures;
            continue;
        }
        AudioData a = load_audio(path);
        int want_channels = c.stereo ? 2 : 1;
        char label[96];
        std::snprintf(label, sizeof label, "%dch stays %d channel(s)", c.channels, want_channels);
        expect(a.channels == want_channels, label, a.channels, want_channels);
        if (a.channels != want_channels)
            continue;

        // Headroom is one gain over the whole file, applied after the fold, so the
        // two sides keep the balance the fold gave them.
        double scale = 0.891 / std::max(std::fabs(c.want_l), std::fabs(c.want_r));
        expect(std::fabs(absmax(a.samples) - 0.891) < 0.002, "  peak normalised to -1 dBFS",
               absmax(a.samples), 0.891);
        if (!c.stereo)
            continue;

        std::vector<float> l = channel_of(a.samples, 2, 0), r = channel_of(a.samples, 2, 1);
        std::snprintf(label, sizeof label, "  %dch left  = average of channels 0,2,..", c.channels);
        expect(spread(l, c.want_l * scale) < 0.002, label, spread(l, c.want_l * scale), 0.0);
        std::snprintf(label, sizeof label, "  %dch right = average of channels 1,3,..", c.channels);
        expect(spread(r, c.want_r * scale) < 0.002, label, spread(r, c.want_r * scale), 0.0);
        // The point of the rule: width survives.
        expect(std::fabs(c.want_l - c.want_r) > 1e-9 && maxdiff(l, r) > 0.01,
               "  the two sides come out different", maxdiff(l, r), 0.01);
    }
}

// ------------------------------------------------------------------- stereo -----
// What a stereo file owes the player before any control is moved: the two channels
// kept apart, the frames stored as decoded, one waveform value per frame, and 1.00x
// handing the decoded frames straight back.
void file_checks(const AudioData& a) {
    const int C = a.channels;
    const long n = frames_of(a);
    std::vector<float> left = channel_of(a.samples, C, 0), right = channel_of(a.samples, C, 1);
    std::printf("  %d Hz, %d channels, %ld frames, %.2f s, peaks L %.4f R %.4f\n", a.sample_rate,
                C, n, (double)n / a.sample_rate, absmax(left), absmax(right));
    if (C != 2) {
        std::printf("  FAIL: this fixture must be stereo\n");
        ++failures;
        return;
    }
    expect(absmax(left) > 0.1 && absmax(right) > 0.1, "both channels carry signal", absmax(right),
           0.1);
    expect(maxdiff(left, right) > 0.1, "left and right hold different content",
           maxdiff(left, right), 0.1);

    Player p(a, true, false);
    expect(p.channels() == 2, "player keeps two channels", p.channels(), 2);
    expect(p.total_frames() == n, "length counts frames, not samples", (double)p.total_frames(),
           (double)n);
    expect(p.sample_rate() == a.sample_rate, "player uses the file's rate", p.sample_rate(),
           a.sample_rate);
    expect(maxdiff(p.orig_ref(), a.samples) == 0.0, "player stores the decoded frames",
           maxdiff(p.orig_ref(), a.samples), 0.0);

    // The waveform view is one value per frame: a downmix, never an interleaved pair.
    const std::vector<float>& wf = p.waveform_ref();
    expect((long)wf.size() == n, "waveform is one value per frame", (double)wf.size(), (double)n);
    double worst = 0.0;
    for (long i = 0; i < n; ++i) {
        double downmix = 0.5 * ((double)left[i] + (double)right[i]);
        worst = std::max(worst, std::fabs((double)wf[i] - downmix));
    }
    expect(worst < 1e-6, "waveform is the mono downmix", worst, 0.0);

    // 1.00x / 0 st: what comes out is the decoded file, interleaved, frame for
    // frame, without ever touching the stretcher.
    {
        p.toggle_play();
        std::vector<float> all;
        pump(p, C, 4096, all, nullptr);
        expect((long)all.size() / C == 4096, "4096 frames come back as 4096 frames",
               (double)(all.size() / C), 4096.0);
        std::vector<float> want(a.samples.begin(), a.samples.begin() + 4096 * C);
        expect(maxdiff(all, want) == 0.0, "1.00x copies the interleaved frames",
               maxdiff(all, want), 0.0);
        std::vector<float> gl = channel_of(all, C, 0), gr = channel_of(all, C, 1);
        expect(maxdiff(gl, left) == 0.0 && maxdiff(gr, right) == 0.0,
               "each side is its own channel of the file", maxdiff(gl, left), 0.0);
        expect(maxdiff(gl, gr) > 0.1, "the two sides stay apart in the output", maxdiff(gl, gr),
               0.1);
    }
}

// Controls moved, stretcher running: every case runs the same schedule twice, once
// on the stereo file and once on each side through a plain mono player.  A stereo
// file is meant to be two such runs, so the two have to agree.
struct Setting {
    const char* name;
    double speed, pitch;
    double parity;                // how far a side's level may move from its own mono run,
                                  // as a fraction of that run's level
    double sample;                // how far its sample values may move from the same run,
                                  // as a fraction of the louder side's peak.  Negative skips
                                  // it: a phase vocoder is free to hand a stretched tone
                                  // back with its phase moved, which changes samples and
                                  // leaves the sound alone
    double coherence;             // how far the correlation between the two sides may move
    double want_l_hz, want_r_hz;  // 0 when the fixture is not a pair of tones
};

// The feeder is allowed to buffer a slice of stretched audio ahead of whoever is
// consuming it, so a switch made after 'warm' frames is only heard once that backlog
// has drained.  main() sets WAVEFORM_BUFFER_SECONDS low (a couple of thousand frames
// here); every case then pumps far more than the backlog after the switch and judges
// only the tail of it, so the audio it judges can only have come out of the engine.
const unsigned int kWarm = 2048, kAfter = 12288, kMeasured = 6000;

// Switches the overshoot trim off for as long as it is alive: the gain is shared by the
// channels and taken from the peaks the run sees, so a mono run and a stereo run of one
// piece of material are trimmed by different amounts.  Every claim that measures a side
// against its own mono run therefore runs with the trim off (see the header).
struct TrimOff {
    TrimOff() { setenv("ZVUK_HEADROOM", "raw", 1); }
    ~TrimOff() { unsetenv("ZVUK_HEADROOM"); }
};

void stereo_against_mono(const AudioData& a, const Setting& s) {
    const int C = a.channels;
    std::printf("=== %s\n", s.name);
    TrimOff trim_off;
    std::vector<float> st = play_schedule(a, s.speed, s.pitch, kWarm, kAfter);
    std::vector<float> ml = play_schedule(mono_of(a, 0), s.speed, s.pitch, kWarm, kAfter);
    std::vector<float> mr = play_schedule(mono_of(a, 1), s.speed, s.pitch, kWarm, kAfter);
    long got = (long)st.size() / C;
    expect(got == (long)ml.size() && got == (long)mr.size(),
           "stereo and mono deliver equal frame counts", (double)got, (double)ml.size());
    if (got < (long)(kWarm + kMeasured)) {
        std::printf("  FAIL: only %ld frames delivered, %u needed\n", got, kWarm + kMeasured);
        ++failures;
        return;
    }

    std::vector<float> outL = channel_of(st, C, 0), outR = channel_of(st, C, 1);
    // Only the part after the switch went through the engine.
    std::vector<float> sl(outL.begin() + kWarm, outL.end()), sr(outR.begin() + kWarm, outR.end());
    std::vector<float> wl(ml.begin() + kWarm, ml.end()), wr(mr.begin() + kWarm, mr.end());

    std::printf("  levels: stretched L %.4f R %.4f | mono L %.4f R %.4f\n", rms(sl), rms(sr),
                rms(wl), rms(wr));
    double dr_l = level_drift(sl, wl), dr_r = level_drift(sr, wr);
    expect(dr_l <= s.parity, "left channel keeps the level of its own mono run", dr_l, s.parity);
    expect(dr_r <= s.parity, "right channel keeps the level of its own mono run", dr_r, s.parity);
    // Content that came from one source has no excuse for changing shape: two sides of a
    // mix are the same signal at two levels, so a stretched side is its own mono run
    // sample for sample, up to the small engine dither.  Dither has the same absolute
    // size on both sides, so it is measured against the louder side's peak.
    if (s.sample >= 0.0) {
        const double peak = std::max(absmax(wl), absmax(wr));
        expect(maxdiff(sl, wl) <= s.sample * peak,
               "left channel is its own mono run sample for sample", maxdiff(sl, wl), s.sample * peak);
        expect(maxdiff(sr, wr) <= s.sample * peak,
               "right channel is its own mono run sample for sample", maxdiff(sr, wr), s.sample * peak);
    }
    double crossed = std::min(maxdiff(sl, wr), maxdiff(sr, wl));
    expect(crossed > 0.1, "a channel is not filled with its neighbour's audio", crossed, 0.1);
    expect(absmax(sr) > 0.1, "the quieter channel survives the stretcher", absmax(sr), 0.1);

    // Whatever relationship the two sides had in the file - a mix that shares one
    // source, or two tones that share nothing - they still have it after the stretcher.
    double want_corr = corr(channel_of(a.samples, C, 0), channel_of(a.samples, C, 1));
    double got_corr = corr(sl, sr);
    expect(std::fabs(got_corr - want_corr) < s.coherence,
           "the relationship between the two sides survives the stretcher", got_corr, want_corr);

    // Whatever balance the file was mixed at has to come out the other side: the
    // stretcher may move both sides, but it may not move one of them more.
    double want_ratio = absmax(channel_of(a.samples, C, 0)) / absmax(channel_of(a.samples, C, 1));
    double got_ratio = absmax(sl) / absmax(sr);
    expect(std::fabs(got_ratio - want_ratio) < 0.05 * want_ratio,
           "the balance between the two sides survives the stretcher", got_ratio, want_ratio);

    // And the engine really ran: far enough past the switch that none of the audio
    // from before it is left, each side holds its own tone at the pitch asked for.
    if (s.want_l_hz > 0.0) {
        std::vector<float> tl(sl.end() - kMeasured, sl.end()), tr(sr.end() - kMeasured, sr.end());
        double hz_l = tone_hz(tl, a.sample_rate), hz_r = tone_hz(tr, a.sample_rate);
        expect(std::fabs(hz_l - s.want_l_hz) < 0.05 * s.want_l_hz, "left tone is at the pitch set",
               hz_l, s.want_l_hz);
        expect(std::fabs(hz_r - s.want_r_hz) < 0.05 * s.want_r_hz, "right tone is at the pitch set",
               hz_r, s.want_r_hz);
        // The two tones in this fixture are far apart, so a side carrying its
        // neighbour's tone instead of its own would show up as energy in the wrong
        // frequency band.  Each side's own band has to hold both the level it had alone
        // and clearly more than the neighbour's band.
        double own_l = tone_energy(sl, a.sample_rate, s.want_l_hz);
        double own_r = tone_energy(sr, a.sample_rate, s.want_r_hz);
        double cross_l = tone_energy(sl, a.sample_rate, s.want_r_hz);
        double cross_r = tone_energy(sr, a.sample_rate, s.want_l_hz);
        std::printf("  own tone band L %.1f R %.1f | neighbour's band L %.1f R %.1f\n", own_l, own_r,
                    cross_l, cross_r);
        expect(own_l > 5.0 * cross_l, "the left side holds its own tone, not the right side's",
               own_l / std::max(cross_l, 1e-9), 5.0);
        expect(own_r > 5.0 * cross_r, "the right side holds its own tone, not the left side's",
               own_r / std::max(cross_r, 1e-9), 5.0);
        expect(std::fabs(own_l / std::max(tone_energy(wl, a.sample_rate, s.want_l_hz), 1e-9) - 1.0) <=
                   s.parity,
               "the left tone's band holds the level of its own mono run",
               own_l / std::max(tone_energy(wl, a.sample_rate, s.want_l_hz), 1e-9), 1.0 + s.parity);
        expect(std::fabs(own_r / std::max(tone_energy(wr, a.sample_rate, s.want_r_hz), 1e-9) - 1.0) <=
                   s.parity,
               "the right tone's band holds the level of its own mono run",
               own_r / std::max(tone_energy(wr, a.sample_rate, s.want_r_hz), 1e-9), 1.0 + s.parity);
    }
}

// The fixture with two unrelated tones: nothing is shared between the sides, which is
// the worst case for the stretcher's shared analysis, and the case where a channel
// being fed its neighbour's audio would be obvious.
void tone_checks(const std::string& path) {
    std::printf("=== %s: two unrelated tones, one per side\n", path.c_str());
    AudioData a = load_audio(path);
    if (a.channels != 2) {
        std::printf("  FAIL: this fixture must be stereo\n");
        ++failures;
        return;
    }
    file_checks(a);
    // 440 Hz on the left, 1310 Hz on the right, at the pitch each case asks for.
    const Setting settings[] = {
        {"0.70x 0 st", 0.70, 0.0, 0.05, -1.0, 0.05, 440.0, 1310.0},
        {"1.00x +3 st", 1.0, 3.0, 0.05, -1.0, 0.05, 440.0 * 1.1892, 1310.0 * 1.1892},
        {"0.70x -2 st", 0.70, -2.0, 0.05, -1.0, 0.05, 440.0 * 0.8909, 1310.0 * 0.8909},
    };
    for (const Setting& s : settings)
        stereo_against_mono(a, s);
}

// The fixture with the shape of real music: one source, two levels.  A stretch that
// pulled the two sides apart in time would show up here as the image falling apart.
void mix_checks(const std::string& path) {
    std::printf("=== %s: one source, mixed to two levels\n", path.c_str());
    if (!write_mix_file(path, 44100)) {
        std::printf("  FAIL: could not write %s\n", path.c_str());
        ++failures;
        return;
    }
    AudioData a = load_audio(path);
    if (a.channels != 2) {
        std::printf("  FAIL: the generated mix came out as %d channels\n", a.channels);
        ++failures;
        return;
    }
    file_checks(a);

    // The fixture itself: the same thing on both sides, at the balance it was written
    // at.  16 bit rounding and the decoder's own headroom are allowed for.
    std::vector<float> l = channel_of(a.samples, 2, 0), r = channel_of(a.samples, 2, 1);
    double scale = absmax(r) / absmax(l);
    double worst = 0.0;
    for (size_t i = 0; i < l.size(); ++i)
        worst = std::max(worst, std::fabs((double)r[i] - (double)l[i] * scale));
    expect(worst < 0.002, "both sides hold the same source", worst, 0.0);
    expect(std::fabs(scale - 0.45) < 0.01, "and the mix balance the file was written at", scale, 0.45);

    const Setting settings[] = {
        {"1.00x +3 st", 1.0, 3.0, 0.05, 0.005, 0.05, 0.0, 0.0},
        {"0.70x 0 st", 0.70, 0.0, 0.05, 0.005, 0.05, 0.0, 0.0},
        {"0.70x +2 st", 0.70, 2.0, 0.05, 0.005, 0.05, 0.0, 0.0},
    };
    for (const Setting& s : settings)
        stereo_against_mono(a, s);
}

}  // namespace

int main(int argc, char** argv) {
    // Keep the feeder's lookahead small so the schedules below are easy to reason
    // about: the audio after a speed/pitch switch arrives after a couple of
    // thousand frames rather than a fifth of the file.
    setenv("WAVEFORM_BUFFER_SECONDS", "0.05", 1);
    std::string data = argc > 1 ? argv[1] : "data";
    std::string tmp = argc > 2 ? argv[2] : data;
    fold_checks(tmp);
    tone_checks(data + "/stereo_lr.wav");
    mix_checks(tmp + "/correlated_stereo.wav");
    if (failures) {
        std::printf("STEREO: FAIL (%d)\n", failures);
        return 1;
    }
    std::printf("all stereo checks clean\n");
    return 0;
}
