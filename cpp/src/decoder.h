// SPDX-License-Identifier: GPL-2.0-or-later
// SPDX-FileCopyrightText: 2026 Ivan Arsic
#pragma once

#include <string>
#include <vector>

struct AudioData {
    // Interleaved float32 frames: samples[frame * channels + channel].
    // Peak-normalised with headroom (see kPeakTarget in decoder.cpp).
    std::vector<float> samples;
    int sample_rate = 0;  // the file's own rate, which the device uses
    int channels = 1;     // 1 or 2; a multi-channel file is folded to stereo
};

// Decode an MP3 or WAV file into interleaved float32 frames.  The sample rate is
// the one the file was recorded at, the peak is brought to -1 dBFS rather than to
// full scale, and a file with more than two channels is folded down to two.
// Throws std::runtime_error on failure.
AudioData load_audio(const std::string& path);
