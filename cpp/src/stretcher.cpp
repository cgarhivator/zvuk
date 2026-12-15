// SPDX-License-Identifier: GPL-2.0-or-later
// SPDX-FileCopyrightText: 2026 Ivan Arsic
#include "stretcher.h"

#include <stdexcept>

Stretcher::Stretcher(unsigned int sample_rate, int channels)
    : channels_(channels < 1 ? 1 : channels) {
    // RubberBandOptionChannelsTogether is the alternative here: leaving it out is
    // Rubber Band's own default, ChannelsApart, which stretches each channel with
    // its own windows.  That is the one that keeps a stereo file sounding like its
    // two channels: measured straight against the C API, a correlated pair - one
    // source written to both sides at different levels, which is what a mix is -
    // comes out of ChannelsApart bit for bit like the same side played as a mono
    // file, at 0.70x and at +3 st alike.  ChannelsTogether moves both sides even
    // for that content (0.000014 at unity, 0.0022 at 0.70x), and moves the quieter
    // side of two unrelated tones far more.  t_stereo pins the first behaviour.
    RubberBandOptions opts = RubberBandOptionProcessRealTime |
                             RubberBandOptionFormantPreserved |
                             RubberBandOptionEngineFaster;
    handle_ = rubberband_new(sample_rate, static_cast<unsigned int>(channels_), opts,
                             1.0, 1.0);
    if (!handle_)
        throw std::runtime_error("rubberband_new failed");
}

Stretcher::~Stretcher() {
    if (handle_)
        rubberband_delete(handle_);
}

void Stretcher::reset() {
    rubberband_reset(handle_);
}

void Stretcher::set_time_ratio(double ratio) {
    rubberband_set_time_ratio(handle_, ratio);
}

void Stretcher::set_pitch_scale(double scale) {
    rubberband_set_pitch_scale(handle_, scale);
}

void Stretcher::process(const float* const* planar, unsigned int frames, bool final) {
    rubberband_process(handle_, planar, frames, final ? 1 : 0);
}

int Stretcher::available() const {
    return rubberband_available(handle_);
}

unsigned int Stretcher::retrieve(float* const* planar, unsigned int max_frames) const {
    return rubberband_retrieve(handle_, planar, max_frames);
}
