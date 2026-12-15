// SPDX-License-Identifier: GPL-2.0-or-later
// SPDX-FileCopyrightText: 2026 Ivan Arsic
#pragma once

#include <rubberband/rubberband-c.h>

// RAII wrapper around Rubber Band's real-time C API (realtime mode, formant
// preservation on, faster engine preferred).
//
// Rubber Band wants one planar buffer per channel: `process` and `retrieve`
// exchange arrays of pointers, and every count they report is in FRAMES, not
// samples.  The caller owns those buffers; a stereo caller keeps two vectors and
// hands over their data pointers.
//
// process/available/retrieve/reset/set_time_ratio/set_pitch_scale must all be
// serialised against each other: Rubber Band's realtime mode reallocates its
// internal windows when a parameter change needs a larger window.  The Player
// achieves this by calling them only from its feeder thread.
class Stretcher {
public:
    explicit Stretcher(unsigned int sample_rate, int channels = 1);
    ~Stretcher();

    Stretcher(const Stretcher&) = delete;
    Stretcher& operator=(const Stretcher&) = delete;

    int channels() const { return channels_; }

    void reset();
    void set_time_ratio(double ratio);
    void set_pitch_scale(double scale);

    // Feed `frames` frames laid out as `planar[c][0 .. frames)`.
    void process(const float* const* planar, unsigned int frames, bool final);

    // Frames currently readable from the engine.
    int available() const;

    // Read up to `max_frames` frames into `planar[c][0 .. max_frames)`.
    unsigned int retrieve(float* const* planar, unsigned int max_frames) const;

private:
    RubberBandState handle_ = nullptr;
    int channels_ = 1;
};
