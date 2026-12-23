// SPDX-License-Identifier: GPL-2.0-or-later
// SPDX-FileCopyrightText: 2026 Ivan Arsic
#pragma once

#include <bungee/Bungee.h>
#include <bungee/Stream.h>

#include <cmath>
#include <memory>
#include <vector>

// RAII wrapper around Bungee Basic (Parabola Research, MPL-2.0), the time
// stretcher/pitch shifter, using Bungee's streaming interface.
//
// Bungee wants one planar buffer per channel: `process` and `retrieve`
// exchange arrays of pointers, and every count they report is in FRAMES, not
// samples.  The caller owns those buffers; a stereo caller keeps two vectors
// and hands over their data pointers.
//
// Bungee does not hand audio back the way an engine with an internal output
// queue does: it writes its output chunk synchronously inside `process`, and
// it has no flush call at all.  What this wrapper does instead is:
//
//   * keep a per-channel spill buffer, which `available`/`retrieve` read at
//     the caller's pace (that is what `available` and `retrieve` are for
//     here);
//   * accumulate the frame count it should have produced for the audio it has
//     actually been given, and close a stream by feeding silence until that
//     target is met - the frames Bungee is already holding in its grain
//     windows come out only while it is being fed.  Measured at 44100 Hz with
//     the default grain, `available` reports 0 after the last real chunk at
//     every speed, and closing the stream releases 34816 frames at 0.25x,
//     18432 at 0.50x, 9728 at 1.00x, 5632 at 2.00x and 3584 at 4.00x.
//
// Bungee starts producing output before its analysis has reached the start of
// the fed audio, so the first frames it writes belong to positions before the
// beginning of the stream: silence or leftovers.  They are dropped here by
// output position - 34304 frames at 0.25x, 9728 at 1.00x, 3584 at 4.00x -
// which is why the closing pump has to top the frame count back up.
//
// Silence is fed by handing Bungee a null pointer *array*, not an array of null
// channel pointers: the latter makes it copy from address zero.
//
// process/available/retrieve/reset/set_time_ratio/set_pitch_scale must all be
// serialised against each other, and only ever from one thread: the Player
// achieves this by calling them from its feeder thread.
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

    // Feed `frames` frames laid out as `planar[c][0 .. frames)`.  `final` closes
    // the stream: it must be the last call before a `reset`.
    void process(const float* const* planar, unsigned int frames, bool final);

    // Frames currently readable from the spill buffer.
    int available() const;

    // Read up to `max_frames` frames into `planar[c][0 .. max_frames)`.
    unsigned int retrieve(float* const* planar, unsigned int max_frames);

private:
    using Engine = Bungee::Stretcher<Bungee::Basic>;

    // Append the frames of the most recent output chunk that are not before the
    // start of the stream.  A chunk that arrives before the stretcher has
    // reported any output position is discarded whole.
    void accept(int frames);

    // Feed silence, accepting output, until `target` frames have been kept.
    void pump_to(double target);

    // Make the output scratch buffers hold at least `frames` frames per channel.
    void reserve_output(int frames);

    // Build a stretcher instance and the one stream allowed to use it.
    void rebuild();

    // Bungee's stretcher instance insists that its grain calls come in a strict
    // cycle (specify, analyse, synthesise, specify, ...), and a stream finishes a
    // `process` partway through that cycle.  So a stream can only ever be built
    // on a stretcher of its own: reusing the instance for a second stream trips
    // Bungee's "stretcher functions called in the wrong order" abort.
    std::unique_ptr<Engine> engine_;
    std::unique_ptr<Bungee::Stream<Bungee::Basic>> stream_;

    unsigned int sample_rate_ = 44100;
    int channels_ = 1;

    double speed_ = 1.0;   // playback speed: frames out = frames in / speed_
    double pitch_ = 1.0;   // pitch multiplier, not semitones

    // Pointer arrays handed to Bungee.  `in_` points into the caller's planar
    // buffers, or is all nulls when feeding silence; `out_` points into
    // `out_buf_`.
    std::vector<const float*> in_;
    std::vector<float*> out_;
    std::vector<std::vector<float>> out_buf_;

    // Output waiting for `retrieve`, and how much of it has been read already.
    std::vector<std::vector<float>> spill_;
    size_t spill_read_ = 0;

    size_t kept_ = 0;       // output frames ever appended to `spill_`
    double ideal_ = 0.0;    // output frames the fed audio should have produced
};
