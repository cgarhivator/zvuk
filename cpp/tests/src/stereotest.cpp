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
//  * With the stretcher running, each side of a stereo file comes out exactly like
//    the same side played through a mono player, and a side is never filled with
//    its neighbour's audio: a stereo file is two independent runs, not one mono
//    run with the buffer written twice.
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
//                          the shape of a real stereo mix.  A mix is what the
//                          stretcher has to keep coherent, so this is the fixture
//                          that compares stretched stereo against stretched mono.
//
// Comparing a stretched stereo side with a stretched mono run is only exact for one
// of these fixtures, and that is worth spelling out.  Rubber Band runs its channels
// apart but shares the analysis between them, so what one channel does depends a
// little on what its neighbour holds.  Measured straight against the rubberband-c
// API: for the correlated pair - the real-mix case - each side comes out bit for bit
// like the same side played as a mono file, at 0.70x and at +3 st alike; for two
// unrelated tones the quieter side drifts, by a few percent of its own level.  So the
// correlated fixture is held to identical output, and the tone fixture is held to
// what has to hold whatever Rubber Band does: its own audio on its own side, its own
// level, and the pitch that was asked for.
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
    double parity;                // how far a side may be from its own mono run, as a
                                  // fraction of that side's level; 0 has to be identical
    double want_l_hz, want_r_hz;  // 0 when the fixture is not a pair of tones
};

// The feeder is allowed to buffer a slice of stretched audio ahead of whoever is
// consuming it, so a switch made after 'warm' frames is only heard once that backlog
// has drained.  main() sets WAVEFORM_BUFFER_SECONDS low (a couple of thousand frames
// here); every case then pumps far more than the backlog after the switch and judges
// only the tail of it, so the audio it judges can only have come out of the engine.
const unsigned int kWarm = 2048, kAfter = 12288, kMeasured = 6000;

void stereo_against_mono(const AudioData& a, const Setting& s) {
    const int C = a.channels;
    std::printf("=== %s\n", s.name);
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

    double bound_l = s.parity * absmax(wl), bound_r = s.parity * absmax(wr);
    expect(maxdiff(sl, wl) <= bound_l, "left channel matches the mono run of the same channel",
           maxdiff(sl, wl), bound_l);
    expect(maxdiff(sr, wr) <= bound_r, "right channel matches the mono run of the same channel",
           maxdiff(sr, wr), bound_r);
    double crossed = std::min(maxdiff(sl, wr), maxdiff(sr, wl));
    expect(crossed > 0.1, "a channel is not filled with its neighbour's audio", crossed, 0.1);
    expect(absmax(sr) > 0.1, "the quieter channel survives the stretcher", absmax(sr), 0.1);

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
        {"0.70x 0 st", 0.70, 0.0, 0.0, 440.0, 1310.0},
        {"1.00x +3 st", 1.0, 3.0, 0.10, 440.0 * 1.1892, 1310.0 * 1.1892},
        {"0.70x -2 st", 0.70, -2.0, 0.0, 440.0 * 0.8909, 1310.0 * 0.8909},
    };
    for (const Setting& s : settings)
        stereo_against_mono(a, s);
}

// The fixture with the shape of real music: one source, two levels.  This is the case
// the stretcher is held to exactly.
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
        {"1.00x +3 st", 1.0, 3.0, 0.0, 0.0, 0.0},
        {"0.70x 0 st", 0.70, 0.0, 0.0, 0.0, 0.0},
        {"0.70x +2 st", 0.70, 2.0, 0.0, 0.0, 0.0},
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
