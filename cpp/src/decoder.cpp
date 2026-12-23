// SPDX-License-Identifier: GPL-2.0-or-later
// SPDX-FileCopyrightText: 2026 Ivan Arsic
#include "decoder.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <stdexcept>

#include "minimp3.h"
#include "minimp3_ex.h"
#include "dr_wav.h"

namespace {

// Decoded files are normalised to this peak rather than to full scale.
//
// A time stretcher rings above its input level, and the ring depends on the
// setting rather than on the signal: measured through the stretcher seam at
// 44100 Hz, output peak over input peak for a full-scale input is
//
//   1.00x       1.00, for tones and for noise alike
//   4.00x       1.19 - 1.61 (tone)   2.12 (white noise)
//   0.25x       1.31 - 2.25 (tone)   2.17 (white noise)
//   0.25x +12   1.22 - 2.03
//
// It is the peaks that ring, not the level: the output rms equals the input rms at
// every one of those settings, so what overshoots is the crest factor the phase
// reconstruction adds.  The ratio is exactly linear in the input level - the same
// ratio at amplitudes 1.0, 0.5 and 0.25 - so there is no limiter in the engine to
// catch it, and the engine this one replaced measured the same kind of ring (1.12
// at unity, 1.43 - 2.08 at 0.25x, 1.04 - 1.59 at 4.00x): a property of phase
// reconstruction rather than of either engine.
//
// Unity is the safe setting, and it is bypassed before the engine is reached
// anyway.  Normalising to 1.0 put every file right on that ceiling and clipped the
// stretched peaks flat, which is what made the sound "a bit low" next to other
// players.  -1 dBFS (0.891) covers unity and everything close to it, and leaves the
// extremes of speed to ring over full scale only on already peaky material.
//
// One gain is applied to every channel, so a stereo file keeps the balance it was
// mixed with.
constexpr float kPeakTarget = 0.891f;

// Peak of a decoded file, and the gain that brings it to kPeakTarget.  Silence
// (or a file whose samples are all denormal) is left as it is rather than
// amplified out of the noise floor.
void apply_peak_headroom(std::vector<float>& samples) {
    float peak = 0.0f;
    for (float v : samples)
        peak = std::max(peak, std::fabs(v));
    if (peak <= 0.0f || !std::isfinite(peak))
        return;
    const float scale = kPeakTarget / peak;
    for (float& v : samples)
        v *= scale;
}

// Interleaved frames -> interleaved frames with at most two channels.  Mono stays
// mono; two channels are copied unchanged so left and right reach the device
// exactly as they were mixed; anything wider (a 5.1 surround file, say) is folded
// by averaging alternate channels into left and right, which keeps some width
// instead of collapsing to mono.
std::pair<std::vector<float>, int> fold_to_stereo(const std::vector<float>& raw,
                                                  int channels) {
    if (channels <= 2) {
        std::vector<float> out = raw;
        return {std::move(out), channels};
    }
    const size_t frames = raw.size() / static_cast<size_t>(channels);
    std::vector<float> out(frames * 2);
    for (size_t i = 0; i < frames; ++i) {
        const float* frame = raw.data() + i * channels;
        double left = 0.0, right = 0.0;
        int n_left = 0, n_right = 0;
        for (int c = 0; c < channels; ++c) {
            if (c & 1) {
                right += frame[c];
                ++n_right;
            } else {
                left += frame[c];
                ++n_left;
            }
        }
        out[i * 2] = static_cast<float>(left / n_left);
        out[i * 2 + 1] = static_cast<float>(right / n_right);
    }
    return {std::move(out), 2};
}

struct Decoded {
    std::vector<float> samples;  // interleaved, the file's own channel count
    int channels = 0;
    int sample_rate = 0;
};

Decoded load_mp3(const std::string& path) {
    mp3dec_ex_t dec;
    if (mp3dec_ex_open(&dec, path.c_str(), 0) != 0)
        throw std::runtime_error("Failed to open MP3: " + path);

    // Read the sample rate and channel count BEFORE closing: mp3dec_ex_close()
    // memsets the whole struct, so `dec.info` is all zeros afterwards.  Reading it
    // after the close made every MP3 look like 44100 Hz mono, which played a
    // 48 kHz file 8.8% slow and 8.8% low in pitch.  The frame headers repeat the
    // same values, so they are refreshed from every read as well.
    int channels = dec.info.channels > 0 ? dec.info.channels : 1;
    int sample_rate =
        dec.info.hz > 0 ? dec.info.hz : 44100;  // fallback for headers we can't read

    // `dec.samples` counts samples, not frames: stereo files report twice as many.
    std::vector<float> samples;
    if (dec.samples > 0)
        samples.reserve(static_cast<size_t>(dec.samples));

    mp3d_sample_t buf[8192];
    for (;;) {
        size_t got = mp3dec_ex_read(&dec, buf, sizeof(buf) / sizeof(buf[0]));
        if (got == 0)
            break;
        samples.insert(samples.end(), buf, buf + got);
        if (dec.info.channels > 0)
            channels = dec.info.channels;
        if (dec.info.hz > 0)
            sample_rate = dec.info.hz;
    }
    mp3dec_ex_close(&dec);

    if (samples.empty())
        throw std::runtime_error("MP3 file contains no audio: " + path);

    return {std::move(samples), channels, sample_rate};
}

Decoded load_wav(const std::string& path) {
    unsigned int channels = 0;
    unsigned int sample_rate = 0;
    drwav_uint64 total_frames = 0;
    float* data = drwav_open_file_and_read_pcm_frames_f32(path.c_str(), &channels,
                                                          &sample_rate, &total_frames,
                                                          nullptr);
    if (!data || channels == 0 || total_frames == 0) {
        if (data)
            drwav_free(data, nullptr);
        throw std::runtime_error("Failed to read WAV: " + path);
    }

    std::vector<float> samples(data, data + total_frames * channels);
    drwav_free(data, nullptr);
    return {std::move(samples), static_cast<int>(channels),
            static_cast<int>(sample_rate)};
}

bool has_extension(const std::string& path, const char* ext) {
    if (path.size() < strlen(ext))
        return false;
    std::string tail = path.substr(path.size() - strlen(ext));
    std::transform(tail.begin(), tail.end(), tail.begin(), ::tolower);
    return tail == ext;
}

}  // namespace

AudioData load_audio(const std::string& path) {
    Decoded raw;
    if (has_extension(path, ".wav")) {
        raw = load_wav(path);
    } else if (has_extension(path, ".mp3")) {
        raw = load_mp3(path);
    } else {
        // Any other extension, or none: mp3dec_ex_open probes the format, so it
        // goes first, and a file that is really a WAV without the .wav suffix
        // still plays.  Neither reader taking it is reported as one clear error.
        try {
            raw = load_mp3(path);
        } catch (const std::runtime_error& mp3_ex) {
            try {
                raw = load_wav(path);
            } catch (const std::runtime_error&) {
                throw std::runtime_error(std::string("Unsupported audio file: ") + path +
                                         " - " + mp3_ex.what());
            }
        }
    }
    if (raw.channels <= 0)
        raw.channels = 1;

    AudioData out;
    std::tie(out.samples, out.channels) = fold_to_stereo(raw.samples, raw.channels);
    apply_peak_headroom(out.samples);
    out.sample_rate = raw.sample_rate;
    return out;
}
