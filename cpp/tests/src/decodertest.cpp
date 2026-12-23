// SPDX-License-Identifier: GPL-2.0-or-later
// SPDX-FileCopyrightText: 2026 Ivan Arsic
// Every fixture must decode at its own sample rate, at its own length, and with
// headroom below full scale.
//
// Two regressions this pins down:
//
//  * mp3dec_ex_close() memsets dec.info, so reading dec.info.hz *after* the
//    close always yielded 0 and the code fell back to 44100 for every MP3.  A
//    48 kHz file then played 8.7% too slow and flat, a 22 kHz file at double
//    speed - "some songs play slower and lower pitch by default" with speed and
//    pitch at 1.00x / 0 st.  The rate and the duration below are the symptom.
//  * Peak-normalising to 1.0 left no headroom for the stretcher, which overshoots
//    a full-scale input at the speed and pitch extremes, so the stretched output
//    clipped flat.  Normalisation now targets -1 dBFS (kPeakTarget in
//    decoder.cpp).
//
//   t_decode <directory with the test data>
#include "decoder.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <string>

namespace {

int failures = 0;

struct Expect {
    const char* file;
    int sample_rate;
    int channels;  // 1 or 2; anything wider is folded to stereo by the decoder
    long frames;  // generated fixtures decode to exactly this; +/-2 for MP3 padding
};

const Expect kFixtures[] = {
    {"test.wav", 44100, 1, 264600},
    {"test.mp3", 44100, 1, 264600},
    {"long22.wav", 22050, 1, 1323000},  // 60 s at 22.05 kHz
    {"sr22050.mp3", 22050, 1, 44100},
    {"sr48000.mp3", 48000, 1, 96000},
    {"sr48000_st.mp3", 48000, 2, 96000},  // 2 s stereo: 96000 frames, 192000 samples
    {"stereo_lr.wav", 44100, 2, 176400},  // 4 s stereo WAV
};

void check(const char* what, bool ok, const char* detail) {
    if (!ok)
        ++failures;
    std::printf("  %-22s %-14s %s\n", what, detail, ok ? "OK" : "FAIL");
}

void one(const std::string& dir, const Expect& e) {
    std::string path = dir + "/" + e.file;
    AudioData audio;
    try {
        audio = load_audio(path);
    } catch (const std::exception& ex) {
        ++failures;
        std::printf("  %-22s DECODE FAILED: %s\n", e.file, ex.what());
        return;
    }

    const long n = static_cast<long>(audio.samples.size()) / audio.channels;

    char buf[96];
    std::snprintf(buf, sizeof buf, "rate %d", audio.sample_rate);
    check(e.file, audio.sample_rate == e.sample_rate, buf);

    std::snprintf(buf, sizeof buf, "channels %d", audio.channels);
    check("  channels", audio.channels == e.channels, buf);

    // samples.size() counts every channel: a stereo file must still be read as
    // 'frames' long, or it would play at half length and double speed.
    std::snprintf(buf, sizeof buf, "frames %ld", n);
    check("  length", std::labs(n - e.frames) <= 2, buf);

    const double duration = static_cast<double>(n) / audio.sample_rate;

    std::snprintf(buf, sizeof buf, "duration %.4f s", duration);
    check("  duration", std::fabs(duration - (double)e.frames / e.sample_rate) < 1e-3, buf);

    float peak = 0.0f;
    float lowest = 0.0f;
    for (float v : audio.samples) {
        peak = std::max(peak, std::fabs(v));
        lowest = std::min(lowest, v);
    }
    std::snprintf(buf, sizeof buf, "peak %.4f", peak);
    // Normalised to the -1 dBFS target: not at full scale, and not unnormalised.
    check("  headroom", peak <= 0.90f && std::fabs(peak - 0.891) < 0.002, buf);
    std::snprintf(buf, sizeof buf, "floor %.4f", lowest);
    check("  range", lowest >= -0.90f, buf);
}

bool copy_file(const std::string& from, const std::string& to) {
    std::ifstream in(from, std::ios::binary);
    std::ofstream out(to, std::ios::binary);
    if (!in || !out)
        return false;
    out << in.rdbuf();
    return out.good();
}

// How a file is recognised: by its extension (in any case), and for anything
// else by probing - MP3 first, then WAV.  'zvuk mySong' or a WAV saved as
// 'song.ogg' have to work, because that is what people type.
void name_dispatch(const std::string& data, const std::string& tmp) {
    struct Named {
        const char* src;
        const char* copy_to;
        int sample_rate;
        int channels;
        long frames;
    };
    const Named cases[] = {
        {"test.wav", "/wav_no_extension", 44100, 1, 264600},
        {"stereo_lr.wav", "/stereo_no_extension", 44100, 2, 176400},
        {"test.wav", "/test_upper.WAV", 44100, 1, 264600},
        {"test.mp3", "/mp3_no_extension", 44100, 1, 264600},
    };
    for (const Named& c : cases) {
        std::string path = tmp + c.copy_to;
        if (!copy_file(data + "/" + c.src, path)) {
            ++failures;
            std::printf("  %-22s COPY FAILED: %s\n", c.copy_to, path.c_str());
            continue;
        }
        AudioData audio;
        try {
            audio = load_audio(path);
        } catch (const std::exception& ex) {
            ++failures;
            std::printf("  %-22s DECODE FAILED: %s\n", c.copy_to, ex.what());
            continue;
        }
        const long n = static_cast<long>(audio.samples.size()) / audio.channels;
        char buf[96];
        std::snprintf(buf, sizeof buf, "%d Hz %d ch %ld frames", audio.sample_rate,
                      audio.channels, n);
        check(c.copy_to,
              audio.sample_rate == c.sample_rate && audio.channels == c.channels &&
                  std::labs(n - c.frames) <= 2,
              buf);
    }

    // Something that is neither must say so instead of decoding noise.
    std::string junk = tmp + "/not_audio";
    {
        std::ofstream out(junk, std::ios::binary);
        out << "this is not audio at all";
    }  // closed and flushed before the decoder looks at it
    {
        bool threw = false;
        std::string message;
        try {
            load_audio(junk);
        } catch (const std::exception& ex) {
            threw = true;
            message = ex.what();
        }
        check("  not_audio", threw && message.find("Unsupported audio file") != std::string::npos,
              threw ? message.c_str() : "decoded something it should not have");
    }
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 3) {
        std::fprintf(stderr, "usage: %s <test data directory> <scratch directory>\n", argv[0]);
        return 2;
    }
    for (const Expect& e : kFixtures)
        one(argv[1], e);
    name_dispatch(argv[1], argv[2]);

    std::printf("%s\n", failures ? "DECODE CHECKS FAILED" : "all decode checks clean");
    return failures ? 1 : 0;
}
