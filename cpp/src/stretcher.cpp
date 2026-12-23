// SPDX-License-Identifier: GPL-2.0-or-later
// SPDX-FileCopyrightText: 2026 Ivan Arsic
#include "stretcher.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <limits>

namespace {

// Bungee re-anchors and analyses a grain every `maxInputFrameCount` frames it
// chooses internally, and it derives the playback speed of a segment from the
// ratio between the frames given to it and the frames asked for.  Feeding in
// pieces this size matches the reference command line (its --push 512 default),
// which is also what keeps a speed or pitch change audible within a chunk.
constexpr int kFeedChunk = 512;

// Grain size, as a power-of-two adjustment to Bungee's internal synthesis hop.
// 0 is the reference tuning: 220 ms of analysis latency, and the preroll trim
// discards 9728 output frames at 44100 Hz.  -1 halves both, at the cost of twice
// the grains (lower latency, more CPU); +1 doubles both.  Bungee supports
// nothing else.  ZVUK_BUNGEE_GRAIN overrides it while the engine is being judged.
int grain_adjust()
{
    const char* text = std::getenv("ZVUK_BUNGEE_GRAIN");
    if (!text)
        return 0;
    const int value = std::atoi(text);
    return std::clamp(value, -1, 1);
}

} // namespace

Stretcher::Stretcher(unsigned int sample_rate, int channels)
    : sample_rate_(sample_rate), channels_(channels > 0 ? channels : 1)
{
    rebuild();
    spill_.resize(size_t(channels_));
}

Stretcher::~Stretcher() = default;

void Stretcher::rebuild()
{
    // A stream owns its stretcher instance: see the note in the header.  Building
    // one takes about 60 microseconds for a stereo pair at 44100 Hz, and it is the
    // only way back to a state where a stream may be constructed.  Dropping the old
    // stream first also gets rid of the analysis window it had collected, which is
    // what makes a seek start over on the new position instead of blending the old
    // audio into the new one.
    stream_.reset();
    engine_ = std::make_unique<Engine>(
        Bungee::SampleRates{int(sample_rate_), int(sample_rate_)}, channels_,
        grain_adjust());
    stream_ = std::make_unique<Bungee::Stream<Bungee::Basic>>(
        *engine_, kFeedChunk, channels_);
    in_.assign(size_t(channels_), nullptr);
    out_.assign(size_t(channels_), nullptr);
    reserve_output(kFeedChunk * 4);
}

void Stretcher::reset()
{
    for (auto& channel : spill_)
        channel.clear();
    spill_read_ = 0;
    kept_ = 0;
    ideal_ = 0.0;

    rebuild();
}

void Stretcher::set_time_ratio(double ratio)
{
    // The seam keeps the meaning Player was written against: `ratio` is the
    // duration ratio, so 2.0 means "play everything at half speed" and 0.5 means
    // double speed.  Bungee wants the playback speed, which is its reciprocal.
    // Zero would divide by zero.
    speed_ = ratio > 0.0 ? 1.0 / ratio : 1.0;
}

void Stretcher::set_pitch_scale(double scale)
{
    pitch_ = scale > 0.0 ? scale : 1.0;
}

void Stretcher::process(const float* const* planar, unsigned int frames, bool final)
{
    // Bungee works out the speed of a segment from frames-in over frames-out, so
    // it cannot be handed an empty segment: Player's final call has no audio, and
    // only closes the stream here.
    for (unsigned int offset = 0; offset < frames; offset += kFeedChunk) {
        const int count = int(std::min<unsigned int>(frames - offset, kFeedChunk));

        // Asking for the exact fraction lets the Stream reproduce `speed_`
        // exactly and carry the rounding over to the next segment.  Demanding
        // more frames than this makes Bungee walk its grain positions backwards
        // and reset the whole pipeline.
        const double want = double(count) / speed_;
        ideal_ += want;

        in_.assign(size_t(channels_), nullptr);
        for (int c = 0; c < channels_; ++c)
            in_[c] = planar[c] + offset;

        reserve_output(int(std::ceil(want)));
        const int got = stream_->process(in_.data(), out_.data(), count, want, pitch_);
        accept(got);
    }

    if (final)
        pump_to(ideal_);
}

int Stretcher::available() const
{
    return int(spill_[0].size() - spill_read_);
}

unsigned int Stretcher::retrieve(float* const* planar, unsigned int max_frames)
{
    const size_t count = std::min<size_t>(max_frames, spill_[0].size() - spill_read_);
    for (int c = 0; c < channels_; ++c)
        std::copy_n(spill_[c].data() + spill_read_, count, planar[c]);
    spill_read_ += count;
    if (spill_read_ == spill_[0].size()) {
        for (auto& channel : spill_)
            channel.clear();
        spill_read_ = 0;
    }
    return unsigned(count);
}

void Stretcher::accept(int frames)
{
    if (frames <= 0)
        return;

    // NaN until the stretcher has rendered its first frame.
    const double position_end = stream_->outputPosition();
    if (std::isnan(position_end))
        return;

    // Positions are in input frames, and each output frame advances one by
    // `speed_`, so this chunk covers [position_end - frames * speed_,
    // position_end).  Everything before position 0 belongs to before the start of
    // the stream: Bungee had to analyse ahead before it could render the first
    // grain, and those frames are silence or leftovers.
    const double position_begin = position_end - double(frames) * speed_;
    int skip = 0;
    if (position_begin < 0.0) {
        skip = int(std::lround(-position_begin / speed_));
        skip = std::clamp(skip, 0, frames);
    }

    for (int c = 0; c < channels_; ++c) {
        const float* const first = out_buf_[c].data() + skip;
        const float* const last = out_buf_[c].data() + frames;
        spill_[c].insert(spill_[c].end(), first, last);
    }
    kept_ += size_t(frames) - size_t(skip);
}

void Stretcher::pump_to(double target)
{
    // Bungee has no flush call.  Audio it has analysed but not yet rendered sits
    // in its grain windows and only comes out while it is being fed, so the tail is
    // pulled out of it with silent segments, exactly as the reference command line
    // does once it runs out of input audio.  A silent segment is signalled by
    // handing process() a null pointer array; `in_`, an array of null channel
    // pointers, would instead make it copy from address zero.  In total this is one
    // preroll's worth of silence - about a third of a second at 44100 Hz - and
    // silent grains are cheap.
    const int limit = 8 * engine_->maxInputFrameCount();
    for (int silent = 0; silent < limit && double(kept_) < target;
         silent += kFeedChunk) {
        const double want = double(kFeedChunk) / speed_;
        reserve_output(int(std::ceil(want)));
        const int got =
            stream_->process(nullptr, out_.data(), kFeedChunk, want, pitch_);
        accept(got);
    }
}

void Stretcher::reserve_output(int frames)
{
    if (out_buf_.empty() || size_t(frames) > out_buf_[0].size()) {
        const size_t capacity = size_t(frames > 0 ? frames : 1) + 4096;
        out_buf_.assign(size_t(channels_), std::vector<float>(capacity));
    }
    // Written every time, because `rebuild` clears these pointers and a rebuilt
    // engine may reuse the buffers it already had.
    for (int c = 0; c < channels_; ++c)
        out_[c] = out_buf_[c].data();
}
