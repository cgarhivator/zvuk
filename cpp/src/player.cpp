// SPDX-License-Identifier: GPL-2.0-or-later
// SPDX-FileCopyrightText: 2026 Ivan Arsic
#include "player.h"
#include "settings.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>

#include "miniaudio.h"

namespace {

double buffer_seconds_from_env() {
    const char* env = std::getenv("WAVEFORM_BUFFER_SECONDS");
    if (!env || !*env)
        return kDefaultMaxBufferSeconds;
    double v = std::atof(env);
    if (v <= 0.0 || v > 10.0)
        return kDefaultMaxBufferSeconds;
    return v;
}

// Overshoot trim for the stretched path (see Player::apply_headroom).  The peak the
// stretcher hands back is not the peak it was given.  tests/src/headroom.cpp writes 26 s of
// stacked sawtooth partials that overshoot on purpose and measures it the way this player
// paces a device: at 0.50x that fixture's 0.891 peak comes back at 3.66, +12.3 dB, while
// its RMS moves by 0.1 dB - the stretch made the material spikier, not louder.  Four
// recordings through the same stretcher seam, fed the way it is fed here (112 renders,
// 0.25x to 4.00x speed, -12 st to +12 st; the tool and the renders are scratch work under
// cpp/build/scratch, not part of the tree), come back at up to 1.40 from inputs peaking at
// 0.80-0.85, 47 of the 112 over full scale, 109113 samples in all.  64526 of those samples
// are one mix and 44531 one pad - sustained material at the slow end of the range - against
// 56 in struck drums, whose peak was already high going in.  So the stretched path is turned
// down to a ceiling by a gain taken from those peaks, 1.00x with 0 st excepted: that audio
// is copied out without ever passing through here.
//
// Two demands set the gain (see Player::apply_headroom): a *lookahead* one, from the
// input that lies between the listener and the feeder - what the engine has been given
// and not yet rendered - which is what starts a fall while there is still room for one,
// and a *measured* one, from the block in hand, which catches an overshoot the window
// did not cover.  Either way the gain moves at kTrimAttackDbPerSec,
// kTrimFastAttackDbPerSec or kTrimReleaseDbPerSec - dB per second of output audio, so a
// ramp takes the same time at 22050 Hz as at 48000 Hz - and it glides across a block
// instead of switching at its start.
constexpr double kTrimCeilingDb = -0.176;  // 0.98 linear: a hair under full scale
// A demand this far under the ceiling is not worth a move: leave the gain where it is.
constexpr double kTrimDeadbandDb = 0.3;
// The deepest cut the trim may take.  What the measured files ask for is 3.0 dB (their
// 1.40 peak against the 0.98 ceiling), and the widest demand this trim is allowed to
// form is kTrimRatioMax over a peak sitting on the ceiling, which is the same 12 dB: a
// cap this wide never decides the answer for the measured material.  A file hot enough
// to reach it is heard as a quieter render rather than as a clipped one.
constexpr double kTrimMaxCutDb = 12.0;
constexpr double kTrimFloorGain = 0.251189;  // 10^(-kTrimMaxCutDb / 20)
// What this stretch is assumed to add to a peak before the lookahead has any measurement
// to go on: it multiplies the loudest input between the listener and the feeder, so it is
// what makes the trim fall for a passage it can see and has not yet heard, and it is the
// floor under that multiplier for the whole render.  Measured as the peak of a stretched
// render over the peak of the same file going in (both after the decoder's peak
// normalisation, four fixtures of 3 s at 22050 Hz - percussive bursts, a sustained tone,
// filtered noise, a slow swell - at 0.25x, 0.50x, 2.00x and 4.00x, trim switched off):
// 0.82 to 1.25 for the bursts, 1.22 to 1.41 for the tone, 1.33 to 1.52 for the noise, 0.93
// to 1.10 for the swell, and 1.57 for the 60 s mix in tests/data.  The ratio is a property
// of the material far more than of the ratio being stretched: it is 1.52 at 0.50x and 1.40
// at 4.00x on the same fixture, so the floor here is nearly flat, with only a small rise
// per octave away from 1.00x and per semitone of pitch.  A floor above what a file
// measures costs level; one below it costs a step at a block boundary, so it errs high.
// The 60 s mix is the loudest measured case and sits just under 1.6.
constexpr double kTrimRatioMax = 4.0;
double trim_ratio_floor(double speed, double pitch) {
    const double octave = std::fabs(std::log2(speed));
    const double semitone = std::fabs(pitch) / 12.0;
    double floor = 1.45 + 0.05 * octave + 0.10 * semitone;
    if (floor > kTrimRatioMax)
        floor = kTrimRatioMax;
    return floor;
}
// How long a trimmed output peak is remembered, so the gain does not climb back the
// moment a hot passage ends while its audio is still queued in front of the device.
constexpr double kTrimPeakHoldSeconds = 0.4;
// A fall the lookahead warned about has the whole window in flight to travel in, so it
// can take the gentle rate: 12 dB in 0.2 s of output.  A fall the block in hand
// demanded is late already, and the fast rate is what keeps an unforeseen overshoot
// from running on.
constexpr double kTrimAttackDbPerSec = 60.0;
constexpr double kTrimFastAttackDbPerSec = 300.0;
constexpr double kTrimReleaseDbPerSec = 6.0;  // a level climbing back must be heard slowly
// A release at kTrimReleaseDbPerSec is right for a cut some measured peak asked for: the
// overshoot is real and its audio is still in front of the listener.  It is wrong for a cut
// that only a *predicted* ratio asked for, because that cut is a guess about a file the trim
// has not heard yet, and a render that turns out to be gentle should be heard at its own
// level.  So a cut nothing has confirmed climbs back at the rate it was assumed at: a seed
// that turns out to be a false alarm is undone within a few blocks, which is what keeps a
// short render from playing quietly for no reason.
constexpr double kTrimUnconfirmedReleaseDbPerSec = 60.0;
// A peak below this is silence, with nothing above it to protect.
constexpr double kTrimSilencePeak = 0.01;
// Input blocks one lookahead window may span.  It is a bound on the scan, not on the
// coverage: the outstanding span is how much input the engine has been handed and has not
// rendered, and that is engine latency plus whatever output is queued in front of the
// listener, not the queue gate alone.  Measured on this seam at 0.25x, the gap between the
// listener and the feeder is 399232 input frames, 779 blocks, because the engine releases no
// output for a long stretch and the gate therefore never closes; at 2x the same gap is some
// 22 blocks.  The window is anchored at the listener and truncates at its *old* end, so what
// the cap drops is the audio whose output is already on its way out of the engine and is
// covered by the measurement of the block in hand instead.  192 blocks is 98304 frames, 4.5 s
// of input, which at 0.25x is already 18 s of output a glide has time to travel into.
// Reading further ahead than that buys nothing at 0.25x either: the gap there is 779 blocks,
// so the lookahead cannot reach the listener's own future at that speed no matter the cap,
// and it is the remembered measured peak - not the window - that carries the trim across a
// slow render.  That is deliberate, see Player::apply_headroom.
constexpr int kTrimMaxWindowBlocks = 192;

// How far ahead of a seek, or of a stretch that starts at a new ratio, the decoded input is
// scanned for the gain to start at.  128 blocks is 65536 frames: about 3 s of input at
// 22050 Hz, which comfortably covers the first hot passage of these fixtures (the loud
// onset of long22.wav sits 158 frames into 220500).
constexpr int kTrimScanBlocks = 128;
// How far a seed is allowed to move the gain in one step in the middle of a stream.  A seek
// throws the output away anyway, so only a reconfigure needs the cap; a level step larger
// than this is the kind a listener hears as a join rather than as a stretch.
constexpr double kTrimSeedJumpDb = 6.0;

// The ceiling, per Player, so tests can build one player with the trim off and another
// with it on and compare what each hands back.  ZVUK_HEADROOM is the knob: "raw" (or
// "off") switches the trim off, a dB figure like -3 moves the ceiling, anything else
// leaves the default.
double trim_ceiling_from_env() {
    const char* env = std::getenv("ZVUK_HEADROOM");
    if (!env || !*env)
        return std::pow(10.0, kTrimCeilingDb / 20.0);
    if (std::strcmp(env, "raw") == 0 || std::strcmp(env, "off") == 0)
        return std::numeric_limits<double>::infinity();
    const double db = std::atof(env);
    if (db < -40.0 || db > 0.0)
        return std::pow(10.0, kTrimCeilingDb / 20.0);
    return std::pow(10.0, db / 20.0);
}

ma_device_config make_device_config(int sample_rate, int channels) {
    ma_device_config cfg = ma_device_config_init(ma_device_type_playback);
    cfg.playback.format = ma_format_f32;
    // Playback follows the file: a stereo file is written to a stereo stream, a
    // mono file to a mono one.  Nothing resamples or merges the channels on the
    // way out, which is what makes a stereo file reach the sound card in stereo.
    cfg.playback.channels = static_cast<ma_uint32>(channels < 1 ? 1 : channels);
    cfg.sampleRate = static_cast<ma_uint32>(sample_rate);
    // Small period keeps output latency around ~10 ms.
    cfg.periodSizeInFrames = 512;
    return cfg;
}

}  // namespace

Player::Player(const AudioData& audio, bool no_audio, bool internal_pump)
    : orig_(audio.samples),
      channels_(audio.channels < 1 ? 1 : audio.channels),
      sr_(audio.sample_rate),
      duration_(audio.samples.empty()
                    ? 0.0
                    : static_cast<double>(total_frames()) / sr_),
      max_buffer_frames_(static_cast<long>(buffer_seconds_from_env() * sr_)),
      stretcher_(static_cast<unsigned int>(audio.sample_rate),
                 static_cast<unsigned int>(channels_)),
      headroom_ceiling_(trim_ceiling_from_env()),
      no_audio_(no_audio),
      pump_allowed_(internal_pump) {
    build_waveform_view();

    stage_.assign(static_cast<size_t>(channels_), std::vector<float>(kFeedChunk));
    stage_read_.assign(static_cast<size_t>(channels_), nullptr);
    stage_write_.assign(static_cast<size_t>(channels_), nullptr);
    for (int c = 0; c < channels_; ++c) {
        stage_read_[static_cast<size_t>(c)] = stage_[static_cast<size_t>(c)].data();
        stage_write_[static_cast<size_t>(c)] = stage_[static_cast<size_t>(c)].data();
    }

    feeder_thread_ = std::thread(&Player::feeder_loop, this);

    if (!no_audio_) {
        if (open_output_device())
            return;
        std::fprintf(stderr,
                     "Warning: could not open an audio output device; "
                     "running with an internal silent pump.\n");
    }
    start_internal_pump();
}

// The output device: opened at the file's own rate and channel count, closed and
// released entirely when something else needs the card.  Shared by the constructor
// and resume_output() so the handover cannot end up with a device configured any
// differently from the one playback started with.
bool Player::open_output_device() {
    device_ = new ma_device();
    ma_device_config cfg = make_device_config(sr_, channels_);
    cfg.dataCallback = [](ma_device* dev, void* output, const void*,
                          ma_uint32 frames) {
        static_cast<Player*>(dev->pUserData)->consume(
            static_cast<float*>(output), frames);
    };
    cfg.pUserData = this;
    if (ma_device_init(nullptr, &cfg, device_) == MA_SUCCESS &&
        ma_device_start(device_) == MA_SUCCESS)
        return true;
    ma_device_uninit(device_);
    delete device_;
    device_ = nullptr;
    return false;
}

void Player::close_output_device() {
    if (!device_)
        return;
    // Joins the callback thread, so no consume() is in flight after this returns.
    ma_device_uninit(device_);
    delete device_;
    device_ = nullptr;
}

void Player::start_internal_pump() {
    if (!pump_allowed_ || pump_thread_.joinable())
        return;
    pump_thread_ = std::thread(&Player::pump_loop, this);
}

Player::~Player() {
    shutdown_.store(true);
    if (feeder_thread_.joinable())
        feeder_thread_.join();
    if (pump_thread_.joinable())
        pump_thread_.join();
    close_output_device();
}

// Waveform view: one value per frame.  A mono file needs none - waveform_ref()
// returns the decoded audio itself, so no second copy of the file is held.  More
// channels are averaged down to one, so the waveform drawing (src/waveform.cpp)
// never has to think about channels and looks exactly like it did for mono files.
void Player::build_waveform_view() {
    long frames = total_frames();
    if (frames <= 0 || channels_ == 1) {
        mono_.clear();
        return;
    }
    mono_.assign(static_cast<size_t>(frames), 0.0f);
    for (long f = 0; f < frames; ++f) {
        double sum = 0.0;
        size_t base = static_cast<size_t>(f) * static_cast<size_t>(channels_);
        for (int c = 0; c < channels_; ++c)
            sum += orig_[base + static_cast<size_t>(c)];
        mono_[static_cast<size_t>(f)] =
            static_cast<float>(sum / static_cast<double>(channels_));
    }
}

// ---------------------------------------------------------------------------
// Overshoot trim, the part that runs per block (see the constants above).
// ---------------------------------------------------------------------------

// One input block handed the engine and not yet heard.
namespace {
constexpr long kFeedBlock(long frame) {
    return frame >= 0 ? frame / static_cast<long>(kFeedChunk) : 0;
}
}  // namespace

// Records the peak of the input block that starts at block_start, keeping the pending
// blocks in decreasing order of peak.  A block is dropped from the back when a newer block
// is at least as loud, because the newer one outlives it: while both are outstanding the
// newer one is the demand, and once the newer one is heard the older one is heard too.
// That is what makes the maximum of the outstanding set O(1) to read.
void Player::record_input_peak(long block_start, double peak) {
    const PeakBlock entry{kFeedBlock(block_start), peak > 0.0 ? peak : 0.0};
    while (!pending_peaks_.empty() && pending_peaks_.back().peak <= entry.peak)
        pending_peaks_.pop_back();
    pending_peaks_.push_back(entry);
    const size_t cap = static_cast<size_t>(2 * kTrimMaxWindowBlocks);
    if (pending_peaks_.size() > cap)
        pending_peaks_.pop_front();
}

// The gain to start a stretch at: the loudest decoded input in the first kTrimScanBlocks
// blocks ahead of a position, scaled by the ratio floor for the stretch about to run.  A
// stretch starts at unity because nothing has been measured yet, and the slew cannot reach
// the right gain inside the first block: at 0.25x the slew allows 0.35 dB per 128-frame
// block, so a first block that needs 4 dB of cut is heard clipped for a dozen blocks.  The
// seed is a *starting point* only - the release ramp takes the gain back up as soon as the
// measured and outstanding peaks say the audio is cool - and it never goes below the cut
// cap or above unity.
double Player::trim_seed_gain(long from_frame, double speed, double pitch, long total_frames) const {
    long last = from_frame + static_cast<long>(kTrimScanBlocks) * static_cast<long>(kFeedChunk);
    if (last > total_frames)
        last = total_frames;
    double peak = 0.0;
    const size_t first = static_cast<size_t>(from_frame < 0 ? 0 : from_frame);
    for (size_t f = first; f < static_cast<size_t>(last); ++f) {
        for (int c = 0; c < channels_; ++c) {
            const double mag = std::fabs(static_cast<double>(orig_[f * static_cast<size_t>(channels_) + static_cast<size_t>(c)]));
            if (mag > peak)
                peak = mag;
        }
    }
    if (peak <= kTrimSilencePeak)
        return 1.0;
    double gain = headroom_ceiling_ / (peak * trim_ratio_floor(speed, pitch));
    if (gain < kTrimFloorGain)
        gain = kTrimFloorGain;
    if (gain > 1.0)
        gain = 1.0;
    return gain;
}

// The loudest outstanding input peak, that is, the largest peak among the blocks whose
// input lies between the listener (heard_frame) and the feeder.  Blocks the listener has
// already reached leave the front, so the set is anchored where the *listener* stands
// rather than at the newest recorded block: at 0.25x the engine holds some 780 blocks and a
// window taken from the newest end would read audio 15 s ahead of what is about to be heard.
// The window truncates at the old end, the part whose output is already being drained.
//
// Leaving the front is also how heard_peak_ learns the decoded peak of the part of the file
// the listener has been through, which is the denominator of the measured stretch ratio: an
// output peak and the input peak it came from have to be counted over the same stretch of
// the file, and the blocks whose output has been observed are exactly the ones leaving here.
// A block dropped from the back is not lost, because the block that displaced it is at least
// as loud and leaves the front later.
double Player::drain_input_peaks(long heard_frame, long& blocks_out) {
    const long heard_block = kFeedBlock(heard_frame);
    while (!pending_peaks_.empty() && pending_peaks_.front().block < heard_block) {
        if (pending_peaks_.front().peak > heard_peak_)
            heard_peak_ = pending_peaks_.front().peak;  // this block's output is on its way
        pending_peaks_.pop_front();
    }
    long oldest = 0;
    if (!pending_peaks_.empty())
        oldest = pending_peaks_.back().block - static_cast<long>(kTrimMaxWindowBlocks) + 1;
    while (!pending_peaks_.empty() && pending_peaks_.front().block < oldest)
        pending_peaks_.pop_front();
    blocks_out = static_cast<long>(pending_peaks_.size());
    return pending_peaks_.empty() ? 0.0 : pending_peaks_.front().peak;
}


// How far a gain has to travel to reach target, at a rate in dB per second of output
// audio.  A demand only a lookahead can see is heard a whole window later, so it gets
// the gentle rate; a demand from the block in hand arrives after that audio was made,
// so it gets the fast one.
double Player::trim_gain_slew(double gain, double target, double frames, double rate) {
    const double delta = std::log10(target / gain) * 20.0;  // signed dB to travel
    const double limit = rate * frames / static_cast<double>(sr_);
    double moved = delta;
    if (moved > limit)
        moved = limit;
    if (moved < -limit)
        moved = -limit;
    return gain * std::pow(10.0, moved / 20.0);
}

// Overshoot guard for the stretched path: the peak the stretcher hands back is not the
// peak it was given, so the block is turned down to headroom_ceiling_ by a factor
// shared by every channel.  A common factor keeps the balance between the channels
// exactly as the stretcher set it, and it is the only multiplication applied to the
// samples: no clamp, no limiter knee, nothing that reshapes a waveform.  The gain
// glides across the block instead of switching at its start, so a change is a level
// ramp rather than a step.  It only goes down.
//
// heard_frame is where the listener has got to, in input frames (floor of
// current_logical_time()), and fed_frame where the feeder has got to, in the same
// units.  The input in between is exactly the audio that has been handed the engine
// and not yet heard: this engine pairs input with output by position, not by a count
// of frames it is believed to be buffering, so the two cursors are what the seam
// already knows exactly.
void Player::apply_headroom(float* out, unsigned int frames, double speed, double pitch,
                            long heard_frame, long fed_frame) {
    if (!std::isfinite(headroom_ceiling_) || frames == 0)
        return;  // trim switched off: the stretched audio is handed back unchanged
    const double sr = static_cast<double>(sr_);

    // What the block in hand actually measures.
    double out_peak = 0.0;
    const size_t count = static_cast<size_t>(frames) * static_cast<size_t>(channels_);
    for (size_t i = 0; i < count; ++i) {
        const double mag = std::fabs(static_cast<double>(out[i]));
        if (mag > out_peak)
            out_peak = mag;
    }

    // The lookahead: the loudest peak among the input blocks the engine has been given and
    // has not rendered yet.  Reading it prunes the blocks the listener has already reached,
    // so it costs one walk of a deque that is short in practice and does not grow with the
    // backlog.
    long blocks = 0;
    const double window_peak = drain_input_peaks(heard_frame, blocks);

    // The block in hand arrives from the stretcher untrimmed, so what it measures is the
    // peak the stretch actually makes, not one inferred through the gain about to be applied.
    // Dividing by that gain instead would report the demand a factor larger every time the
    // trim is doing its work, and the factor would grow with the cut.
    const double observed = out_peak;

    const double floor_ratio = trim_ratio_floor(speed, pitch);
    // What the stretch is expected to do to the input that is still in front of the
    // listener.  Before anything has been measured it is the floor for the settings in use,
    // a guess that errs towards protecting the first hot passage of a render.  After that a
    // measurement can raise it: the loudest stretched peak this run has made, over the loudest
    // decoded input among the blocks the listener has been through.  Both are maxima over that
    // span, so the quotient is a *lower* bound on what the stretch does to a quieter passage -
    // the loudest input traversed is at least as loud as the passage in hand - and a bound that
    // errs low is the direction that cannot clip, because the demand from the block in hand
    // always covers what the lookahead failed to foresee.  The floor stands under the
    // measurement rather than being replaced by it: a measurement describes the part of the
    // file that has already gone past the listener, and the lookahead exists for the part that
    // has not.  The price is that a stretch which turns out to be gentler than the floor is
    // assumed as loud as the floor until the release ramp has climbed back out of it, which is
    // what kTrimUnconfirmedReleaseDbPerSec is for.
    //
    // That memory is for the whole stretch, not a window over the last few seconds, and it is
    // what keeps a trim sitting at one reduced level through a quiet body instead of climbing
    // back to 1.000 once the loud passage is behind the listener.  Measured on the 60 s 22050 Hz
    // fixture (tests/data/long22.wav), as the weakest gain applied anywhere in the stretch and the
    // strongest one applied to any sample above a tenth of full scale - which come out equal, so
    // the whole of it, body included, sits at that one level: 0.7096 at 0.25x, which is 3.0 dB
    // down, 0.7332 at 0.50x and at 2.00x (2.7 dB), 0.7096 at 4.00x, 0.6874 at 2.00x with the pitch
    // moved 12 semitones, and no trim at all at 1.00x, where the render is bit for bit the file as
    // it was decoded.  The cut holds through parts of the file the per-block clamp would never have
    // touched on its own: at 2.00x with the pitch moved +12 the same stretch peaks at 0.8916, never
    // over the ceiling anywhere, and the whole of it is still held at 0.687 because the deepest
    // peak it measured came earlier in the file.  A constant level that is a little low is
    // inaudible as a change; the alternative is not.  A gain that climbed back in the quiet body
    // would meet the next hot block with the per-block clamp below, which is a level step at a
    // block boundary - exactly the sound this trim exists to avoid - and at 0.25x it would have to
    // rely on that clamp, because the lookahead there cannot reach the listener's own future at
    // all: the gap between the listener and the feeder is 779 blocks against a window that spans
    // 192.  What a remembered measurement buys is the fall *before* a hot passage, at the gentle
    // rate.
    // The floor is a lower bound under the multiplier, never a placeholder for a
    // measurement.  A measurement can raise it - that is how a file that proves itself
    // louder than the floor gets a deeper fall - but it cannot replace it, because the
    // lookahead is at its most useful exactly when a hot passage is in the window and has
    // not been heard yet, and a quotient measured over what has been heard says nothing
    // about that passage.  Measured on a fixture with a quiet pre-roll at 0.25x, where the
    // feeder runs ahead of the listener: the loud passage is recorded while the loudest
    // thing heard so far is still pre-roll, so the quotient sits near unity, the demand
    // lands in the deadband, and the gain stays at 1.0.  With the floor at 1.55 the same
    // run asks for 2.6 dB at heard frame 8064 and the gain is under unity 0.19 s of
    // listening before the untrimmed render of the same file passes full scale.
    //
    // heard_peak_ rather than the loudest block fed so far, because the two peaks have to
    // describe the same stretch of the file.  Dividing by the loudest block the feeder has
    // been given reads the whole file against the part the listener has reached: on the same
    // 0.25x fixture that quotient was 0.27 in one trace and 1.26 in another, depending only
    // on how far the feeder had run ahead.
    double ratio = floor_ratio;
    if (measured_peak_ > kTrimSilencePeak && heard_peak_ > kTrimSilencePeak) {
        const double measured = measured_peak_ / heard_peak_;
        if (measured > ratio)
            ratio = measured;
    }
    if (observed > measured_peak_)
        measured_peak_ = observed;
    if (ratio > kTrimRatioMax)
        ratio = kTrimRatioMax;
    if (ratio <= 0.0)
        ratio = 1.0;

    // The lookahead is only worth having with a multiplier that is not zero.
    const double lookahead_peak = window_peak * ratio;

    // A measured peak keeps counting for kTrimPeakHoldSeconds after the block that measured
    // it, at the value it measured: the gain must not climb back while the audio that
    // produced it is still queued in front of the device, and a quiet block following a hot
    // one must not answer as if the hot one had never happened.  The engine's own peak
    // inside a block is not the last word either - the block is handed back with its own
    // dither at 3 dB below the level the same stretch measured a block earlier - so what was
    // measured stays what is demanded until the hold runs out.
    const double stream_seconds = static_cast<double>(trimmed_frames_) / sr;
    if (observed > kTrimSilencePeak && stream_seconds + kTrimPeakHoldSeconds > peak_hold_) {
        peak_hold_ = stream_seconds + kTrimPeakHoldSeconds;
        peak_value_ = observed;
    }
    const double held_peak = stream_seconds < peak_hold_ ? peak_value_ : 0.0;

    // Both demands answer in dB against the ceiling and the deeper one wins.  The demand is
    // the demand: the ceiling is what it is compared against, not a floor under it, because a
    // demand that lands *on* the ceiling is the case that has to be able to say "nothing to do
    // here, let the gain climb back".  A fall shallower than the deadband is not worth making;
    // a climb back toward unity shallower than the deadband is not worth making either, which
    // is what stops the gain inching up and down around a target it cannot quite reach.  The
    // cut is capped: a file hot enough to reach the cap is heard as a quieter render rather
    // than as a clipped one.
    double seen = observed > held_peak ? observed : held_peak;
    double demand = seen > lookahead_peak ? seen : lookahead_peak;
    const double demand_db = demand > 0.0 ? 20.0 * std::log10(demand) : -1.0e9;
    const double ceiling_db = 20.0 * std::log10(headroom_ceiling_);
    double target = headroom_ceiling_ / demand;  // the gain that puts this demand on the ceiling
    if (demand_db > ceiling_db + kTrimDeadbandDb)
        ;  // clearly hot: the cut the demand asks for, however deep it is
    else if (demand_db < ceiling_db - kTrimDeadbandDb)
        target = 1.0;  // clearly cool: release the whole cut
    // Inside the deadband the target stays the one the demand asks for, which is a gain
    // within 0.3 dB of the ceiling: a trim already sitting there makes a move too shallow to
    // be worth making - that is what stops it inching up and down around a target it cannot
    // quite reach - while a gain left deeper than the demand asks for, from a seed the render
    // never turned out to need, climbs back out of it.
    if (target < kTrimFloorGain)
        target = kTrimFloorGain;
    if (target > 1.0)
        target = 1.0;

    // A block that measures hotter than the ceiling on its way in is the trim's only hard
    // evidence that this stretch overshoots, as opposed to a ratio that was predicted.  It is
    // what decides how a released cut is climbed back out of, and a seek is the only thing that
    // takes that evidence away: whether an overshoot comes from the file or from the stretch
    // ratio, a speed change on the way through the same file has no reason to make it stop.
    if (observed > headroom_ceiling_)
        trim_confirmed_ = true;

    // The most any sample in this block may be played at.  The peak of the block in hand is the
    // only demand that arrives with no time to travel: it is already in the samples about to be
    // handed to the device, so the cut it asks for has to cover the block from its first sample.
    // Gliding down to it would leave the samples before the arrival at the old level, and those
    // are the ones the listener hears clipped.  Both other demands are clamped on the slew
    // instead, and that distinction is what keeps the gain smooth:
    //   * a peak the lookahead saw has the whole window in flight to travel in;
    //   * a peak the hold is remembering was scaled when the block that measured it went out, so
    //     its samples are already safe.  Clamping a cool block to a held peak would step the gain
    //     down in one sample at a block boundary for audio that does not need it, which is a click
    //     the trim made for no reason; it still keeps the target deep, which the slew walks to.
    // Measured on the shaped fixture, the held clamp accounted for every gain step larger than the
    // slew allows in a period that was never over full scale (2.5 to 3.0 dB in one sample at 2.00x
    // and 4.00x, in the quiet stretch right after a loud passage).
    double block_gain = 1.0;
    if (observed > headroom_ceiling_) {
        block_gain = headroom_ceiling_ / observed;
        if (block_gain < kTrimFloorGain)
            block_gain = kTrimFloorGain;
    }

    // Travel at the rate the demand deserves, then glide: the slew says how far the
    // gain may move over the whole block, the samples are walked between where it was
    // and where it has got to.
    double rate = kTrimAttackDbPerSec;
    if (target > trim_gain_)
        rate = trim_confirmed_ ? kTrimReleaseDbPerSec : kTrimUnconfirmedReleaseDbPerSec;
    if (target < trim_gain_ && observed > headroom_ceiling_ && observed > lookahead_peak)
        rate = kTrimFastAttackDbPerSec;  // late demand: it is already on its way out
    double start_gain = trim_gain_;
    if (block_gain < start_gain)
        start_gain = block_gain;
    double end_gain = trim_gain_slew(start_gain, target, static_cast<double>(frames), rate);
    if (end_gain > block_gain)
        end_gain = block_gain;  // never let a glide climb above what this block needs
    trim_gain_ = end_gain;
    trimmed_frames_ += static_cast<long>(frames);
    // The gain is the level this block is played at, not a correction on top of one already
    // applied: a stretch that sits at one cut for a thousand blocks has to be scaled on every
    // one of them, so a steady gain is applied too.  Only a steady unity gain is skipped, and
    // only because multiplying by 1.0 cannot change a sample.
    const double span = end_gain - start_gain;
    if (span == 0.0 && end_gain == 1.0)
        return;
    const double inv = 1.0 / static_cast<double>(frames);
    for (unsigned int i = 0; i < frames; ++i) {
        const double gain = start_gain + span * (static_cast<double>(i) + 1.0) * inv;
        for (int c = 0; c < channels_; ++c) {
            const size_t idx = static_cast<size_t>(i) * static_cast<size_t>(channels_) +
                               static_cast<size_t>(c);
            out[idx] = static_cast<float>(static_cast<double>(out[idx]) * gain);
        }
    }
}

// A position change throws away everything the trim has learned about the stretch in
// progress: the queue, the engine's backlog and the window all belonged to the place
// the player left.  Only the feeder calls it, when it applies a seek, and it is the
// only thing that lifts the gain toward 1.0 from anywhere but the release ramp.
void Player::reset_headroom() {
    trim_gain_ = 1.0;
    measured_peak_ = 0.0;
    heard_peak_ = 0.0;
    trim_confirmed_ = false;
    peak_hold_ = 0.0;
    peak_value_ = 0.0;
    trimmed_frames_ = 0;
    pending_peaks_.clear();
}

// ---------------------------------------------------------------------------
// Feeder thread: stretches the original frames into out_chunks_, at most
// max_buffer_frames_ of stretched output ahead of consumption.
// ---------------------------------------------------------------------------

// Feeds everything the stretcher still holds into the output queue and hands the
// engine back to the caller ready for reuse. The caller holds stretcher_mtx_, so
// taking mtx_ here follows the usual stretcher_mtx_ -> mtx_ order. 'speed' is the
// ratio the engine was running at, not the one being switched to: these samples
// are as much its output
// as the ones already queued, and consume() accounts them against the input they
// came from. 'seq' is the caller's seek generation, and a seek that happened
// meanwhile drops the tail.
//
// The final flush is what makes the stretcher/bypass switch seamless: even at
// unity the engine holds a backlog - the seam's available() reports 0 after the
// last chunk at every speed, and the final call is what releases 9728 frames at
// 1.00x, 18432 at 0.50x, 34816 at 0.25x, 5632 at 2.00x, 3584 at 4.00x. That is
// audio the engine had been given but had not yet rendered: between 197 and
// 325 ms of input at 44100 Hz, the grain window it needed to render its last
// pass. Dropping it cuts that much off the end of the file, and
// starting the raw copy at the position the feeder reached while that backlog was
// still inside the engine leaves a step at the seam that comes out as a click.
// The final call releases the whole backlog; reset() comes last, because it would
// throw the pending output away, and the caller states the new settings on the
// fresh engine.

// Returns true when a seek interrupted the drain.
bool Player::drain_stretcher_to_queue(std::vector<float>& out, double speed,
                                      long seq, long fed_frame) {
    // Zero frames: the buffers are named but not read.  A final call carries no
    // audio of its own - the seam only closes the stream with it and pulls out
    // what the engine is holding - and stage_read_ is handed over because it is
    // the pointer array the feeder always uses.
    stretcher_.process(stage_read_.data(), 0, true);
    int avail;
    while ((avail = stretcher_.available()) > 0) {
        unsigned int want = static_cast<unsigned int>(avail);
        if (want > static_cast<unsigned int>(kFeedChunk))
            want = static_cast<unsigned int>(kFeedChunk);
        unsigned int got = stretcher_.retrieve(stage_write_.data(), want);
        if (got == 0)
            break;
        {
            std::lock_guard<std::mutex> lock(mtx_);
            if (seek_seq_ != seq) {
                stretcher_.reset();
                return true;  // the caller's position moved: drop this tail
            }
            // planar -> interleaved
            for (unsigned int f = 0; f < got; ++f) {
                for (int c = 0; c < channels_; ++c) {
                    out[static_cast<size_t>(f) * static_cast<size_t>(channels_) +
                        static_cast<size_t>(c)] =
                        stage_write_[static_cast<size_t>(c)][f];
                }
            }
            // The backlog this releases is stretched audio like everything else the
            // engine produced, so it goes through the same headroom trim.  The block
            // in hand has not been fed yet, so 'pos' is where the feeder stands.
            const long heard = static_cast<long>(std::floor(played_frames_));
            apply_headroom(out.data(), got, speed, stretcher_pitch_, heard, fed_frame);
            Chunk chunk;
            chunk.data.assign(out.begin(),
                              out.begin() + static_cast<size_t>(got) *
                                                static_cast<size_t>(channels_));
            chunk.speed_used = speed;
            chunk.offset = 0;
            out_chunks_.push_back(std::move(chunk));
            out_total_ += static_cast<long>(got);
        }
    }
    stretcher_.reset();
    return false;
}

void Player::feeder_loop() {
    const long n = total_frames();  // frames, not samples
    std::vector<float> out(static_cast<size_t>(kFeedChunk) *
                           static_cast<size_t>(channels_));

    while (!shutdown_.load()) {
        bool has_req = false;
        long req = 0;
        double req_speed = 1.0, req_pitch = 0.0;
        {
            std::lock_guard<std::mutex> lock(mtx_);
            has_req = seek_pending_;
            seek_pending_ = false;
            req = seek_frame_;
            // What the settings say *now*, not what they said when the previous
            // engine was built: practice mode changes the speed at the loop wrap
            // itself, and this is the one place the wrap hands the stream over.
            req_speed = std::max(kSpeedMin, std::min(kSpeedMax, target_speed_));
            req_pitch = std::max(kPitchMin, std::min(kPitchMax, target_pitch_));
        }
        if (has_req) {
            {
                std::lock_guard<std::mutex> sl(stretcher_mtx_);
                stretcher_.reset();
                // The audio after a seek is new audio, and the level the trim had
                // glided down to belongs to the part being thrown away: start the
                // stretch at unity again instead of carrying that trim over.
                reset_headroom();
                // The engine is brand new again: state the settings it must run at
                // (a fresh handle defaults to 1.00x / 0 st).  The bypass flag is
                // feeder-owned state too, so stating it here is what lets the feed
                // step below skip a reconfigure it has already been given.
                stretcher_speed_ = req_speed;
                stretcher_pitch_ = req_pitch;
                unity_bypass_ = (stretcher_speed_ == 1.0 && stretcher_pitch_ == 0.0);
                stretcher_.set_time_ratio(1.0 / stretcher_speed_);
                stretcher_.set_pitch_scale(std::pow(2.0, stretcher_pitch_ / 12.0));
            }
            long seek_pos = 0;
            {
                std::lock_guard<std::mutex> lock(mtx_);
                seek_pos = std::max(0L, std::min(req, n));
                input_pos_ = seek_pos;
                out_chunks_.clear();
                out_total_ = 0;
                played_frames_ = static_cast<double>(input_pos_);
                final_fed_ = false;
            }
            {
                // A seek is where a listener hears the first block of a new stretch, and a
                // first block is where an overshoot is loudest: the engine starts with its
                // whole impulse in front of the cursor, and the slew cannot travel the needed
                // cut inside 128 frames of output at 0.25x.  Start at the level the decoded
                // input ahead says the stretch needs, scaled by the ratio floor for it.  The
                // release ramp takes the gain back up when the audio says it is not needed.
                std::lock_guard<std::mutex> sl(stretcher_mtx_);
                trim_seed_ = trim_seed_gain(seek_pos, req_speed, req_pitch, n);
                trim_gain_ = trim_seed_;
            }
            continue;
        }

        bool room = false;
        bool done = false;
        {
            std::lock_guard<std::mutex> lock(mtx_);
            room = out_total_ < max_buffer_frames_;
            done = final_fed_;
        }
        if (done || !room) {
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
            continue;
        }

        long pos = 0;
        double speed = 1.0;
        double pitch = 0.0;
        long seq = 0;
        bool unity = false;
        {
            std::lock_guard<std::mutex> lock(mtx_);
            pos = input_pos_;
            speed = target_speed_;
            pitch = target_pitch_;
            seq = seek_seq_;
            // '1.00x and 0 st' is the one setting where the stretcher has nothing
            // useful to do. It is very nearly transparent there - over 2 s of tone,
            // noise and clicks it returns the same frame count it was given, with
            // nothing more than its own dither in the samples (max deviation
            // 0.0023) - but it still holds about 220 ms of input before it emits
            // its first frame, and pays for analysis that changes nothing. There
            // the decoded frames are copied straight out instead.
            unity = (speed == 1.0 && pitch == 0.0);
        }

        long end = std::min(pos + kFeedChunk, n);
        bool is_final = end >= n;

        bool moved = false;  // position changed while this block was in the engine
        {
            std::lock_guard<std::mutex> sl(stretcher_mtx_);

            // The controls only record what the user asked for; the engine is
            // reconfigured here, at the point in the stream where a change takes
            // effect. The drain below runs while the engine still works at the
            // ratio that produced its backlog, and for this engine that order is
            // not what keeps the seam exact: measured over identical blocks, the
            // drain answers within 512 frames (12 ms, one feed chunk) of the input
            // still pending in either order, and is exact for every whole ratio
            // pair tested. The order is kept because it costs nothing and an engine
            // that buffers its output internally needs it - the one this seam
            // carried measured up to 10726 frames (243 ms) off when the new ratio
            // was stated before the drain.
            if (stretcher_speed_ != speed || stretcher_pitch_ != pitch) {
                if (unity_bypass_ != unity) {
                    // Both directions cross the same seam. Whatever the engine still
                    // holds belongs to input the feeder already passed, so it is
                    // flushed into the queue first: dropping it would cut the audio
                    // out for tens of milliseconds, and starting the raw copy without
                    // it would jump ahead of the last stretched sample.
                    if (drain_stretcher_to_queue(out, stretcher_speed_, seq, pos))
                        moved = true;
                }
                stretcher_.set_time_ratio(1.0 / speed);
                stretcher_.set_pitch_scale(std::pow(2.0, pitch / 12.0));
                stretcher_speed_ = speed;
                stretcher_pitch_ = pitch;
                unity_bypass_ = unity;
                // A stretch that is starting again at a new ratio: what the gain starts
                // from is worked out for the ratio being entered, from the decoded level
                // the listener has yet to hear.  What the trim has *measured* about this
                // file is kept - both sides of that pairing are peaks of the part of the
                // file the listener has been through, and a change of ratio part-way through
                // a file has no reason to stop an
                // overshoot that was measured in it.  The scan starts where the *listener*
                // stands rather than where the feeder does, because the output about to be
                // heard is the backlog the engine is holding, and at 0.25x that backlog
                // reaches 779 blocks behind the cursor.  A mid-stream change is continuous
                // output, so the seed is allowed to move the gain down no further than a
                // jump that a listener can hear as one.
                long seed_from = pos;
                {
                    std::lock_guard<std::mutex> lock(mtx_);
                    seed_from = static_cast<long>(std::floor(played_frames_));
                }
                trim_seed_ = trim_seed_gain(seed_from, speed, pitch, n);
                if (trim_seed_ < trim_gain_) {
                    const double least = trim_gain_ * std::pow(10.0, -kTrimSeedJumpDb / 20.0);
                    trim_gain_ = trim_seed_ > least ? trim_seed_ : least;
                }
            }

            if (unity_bypass_) {
                std::lock_guard<std::mutex> lock(mtx_);
                // A seek (click, 'r', replay, loop wrap) moved the position under
                // us: this block belongs to the place we left, so drop it.
                if (seek_seq_ != seq) {
                    moved = true;
                } else {
                    // Straight copy: orig_ is already interleaved the way the
                    // device wants it, so a stereo file keeps its channel balance
                    // without ever touching the stretcher.
                    size_t first = static_cast<size_t>(pos) * static_cast<size_t>(channels_);
                    size_t last = static_cast<size_t>(end) * static_cast<size_t>(channels_);
                    Chunk chunk;
                    chunk.data.assign(orig_.data() + first, orig_.data() + last);
                    chunk.speed_used = 1.0;
                    chunk.offset = 0;
                    out_chunks_.push_back(std::move(chunk));
                    out_total_ += static_cast<long>(end - pos);
                }
            } else {
                // interleaved -> planar, and the peak of the block on the way:
                // samples that are in hand anyway, read once for the lookahead.
                double block_peak = 0.0;
                for (long f = pos; f < end; ++f) {
                    size_t base = static_cast<size_t>(f) * static_cast<size_t>(channels_);
                    for (int c = 0; c < channels_; ++c) {
                        const float v = orig_[base + static_cast<size_t>(c)];
                        stage_[static_cast<size_t>(c)][static_cast<size_t>(f - pos)] = v;
                        const double mag = std::fabs(static_cast<double>(v));
                        if (mag > block_peak)
                            block_peak = mag;
                    }
                }
                record_input_peak(pos, block_peak);

                stretcher_.process(stage_read_.data(),
                                   static_cast<unsigned int>(end - pos), is_final);
                int avail;
                while (!moved && (avail = stretcher_.available()) > 0) {
                    unsigned int want = static_cast<unsigned int>(avail);
                    if (want > static_cast<unsigned int>(kFeedChunk))
                        want = static_cast<unsigned int>(kFeedChunk);
                    unsigned int got = stretcher_.retrieve(stage_write_.data(), want);
                    if (got > 0) {
                        std::lock_guard<std::mutex> lock(mtx_);
                        // A seek (click, 'r', replay, loop wrap) moved the
                        // position under us: this stretched audio belongs to the
                        // place we left, so drop it. The engine is reset for the
                        // new position when the seek is applied at the top of
                        // the loop.
                        if (seek_seq_ != seq) {
                            moved = true;
                            break;
                        }
                        // planar -> interleaved
                        for (unsigned int f = 0; f < got; ++f) {
                            for (int c = 0; c < channels_; ++c) {
                                out[static_cast<size_t>(f) *
                                        static_cast<size_t>(channels_) +
                                    static_cast<size_t>(c)] =
                                    stage_write_[static_cast<size_t>(c)][f];
                            }
                        }
                        // The block in hand is fed by this very step, so 'end' is
                        // where the feeder stands once it has handed it over.
                        const long heard = static_cast<long>(std::floor(played_frames_));
                        apply_headroom(out.data(), got, speed, pitch, heard, end);
                        Chunk chunk;
                        chunk.data.assign(out.begin(),
                                          out.begin() + static_cast<size_t>(got) *
                                                            static_cast<size_t>(channels_));
                        chunk.speed_used = speed;
                        chunk.offset = 0;
                        out_chunks_.push_back(std::move(chunk));
                        out_total_ += static_cast<long>(got);
                    }
                }
            }
        }
        if (moved)
            continue;

        {
            std::lock_guard<std::mutex> lock(mtx_);
            input_pos_ = end;
            if (is_final)
                final_fed_ = true;
        }
    }
}

// ---------------------------------------------------------------------------
// Consumption (runs on the miniaudio callback thread, or on a pump thread
// when no audio device is available).
// ---------------------------------------------------------------------------

unsigned int Player::consume(float* out, unsigned int frames) {
    // Checked before the lock: pause_output() closes the device (which joins this
    // callback) without holding mtx_ precisely so the two can't deadlock, and a
    // callback that is already in flight has to reach the door on its own.
    if (output_paused_.load(std::memory_order_relaxed)) {
        std::memset(out, 0, static_cast<size_t>(frames) *
                                static_cast<size_t>(channels_) * sizeof(float));
        return 0;
    }

    std::lock_guard<std::mutex> lock(mtx_);

    if (!playing_) {
        std::memset(out, 0, static_cast<size_t>(frames) *
                                static_cast<size_t>(channels_) * sizeof(float));
        return 0;
    }

    bool loop_active = loop_start_.has_value() && loop_end_.has_value();
    double loop_start_frame = 0.0, loop_end_frame = 0.0;
    if (loop_active) {
        double lo = std::min(*loop_start_, *loop_end_);
        double hi = std::max(*loop_start_, *loop_end_);
        loop_start_frame = lo * sr_;
        loop_end_frame = hi * sr_;
    }

    unsigned int filled = 0;
    while (filled < frames && !out_chunks_.empty()) {
        if (loop_active && played_frames_ >= loop_end_frame) {
            loop_back_locked(static_cast<long>(loop_start_frame));
            continue;
        }

        Chunk& chunk = out_chunks_.front();
        long chunk_frames = static_cast<long>(chunk.data.size()) / channels_;
        long max_take = chunk_frames - static_cast<long>(chunk.offset);
        if (loop_active && chunk.speed_used > 0.0) {
            double remaining_input = loop_end_frame - played_frames_;
            max_take = std::min(max_take,
                                std::max(0L, static_cast<long>(
                                    remaining_input / chunk.speed_used)));
            if (max_take <= 0) {
                loop_back_locked(static_cast<long>(loop_start_frame));
                continue;
            }
        }

        long take = std::min(max_take, static_cast<long>(frames - filled));
        std::memcpy(out + static_cast<size_t>(filled) * static_cast<size_t>(channels_),
                    chunk.data.data() + static_cast<size_t>(chunk.offset) *
                                            static_cast<size_t>(channels_),
                    static_cast<size_t>(take) * static_cast<size_t>(channels_) *
                        sizeof(float));
        played_frames_ += take * chunk.speed_used;
        chunk.offset += static_cast<size_t>(take);
        filled += static_cast<unsigned int>(take);

        if (chunk.offset >= static_cast<size_t>(chunk_frames)) {
            out_total_ -= chunk_frames;
            out_chunks_.pop_front();
        }
    }

    if (filled < frames) {
        std::memset(out + static_cast<size_t>(filled) * static_cast<size_t>(channels_),
                    0, static_cast<size_t>(frames - filled) *
                           static_cast<size_t>(channels_) * sizeof(float));
        if (!loop_active && final_fed_ && out_total_ == 0 && out_chunks_.empty())
            playing_ = false;
    }
    return filled;
}

// Caller must hold mtx_.
void Player::loop_back_locked(long target_frame) {
    target_frame = std::max(0L, target_frame);
    seek_pending_ = true;
    seek_frame_ = target_frame;
    ++seek_seq_;
    played_frames_ = static_cast<double>(target_frame);
    out_chunks_.clear();
    out_total_ = 0;
    // The end of the file is no longer the end of the timeline: re-filling the
    // queue must not be mistaken for "playback finished" (consume() and
    // toggle_play() both test final_fed_).
    final_fed_ = false;

    // A repetition just finished, so practice mode plays the next one faster.
    // Only the speed is written here, never the stretcher: the seek above makes
    // the feeder rebuild the engine, and feeder_loop() reads target_speed_ when
    // it refills.  Calling the stretcher from this lock would run against the
    // order the rest of the class uses (mtx_, then stretcher_mtx_).
    if (practice_)
        target_speed_ = practice_advance_locked();
}

// Caller must hold mtx_.  A new speed by hand is a new run anchored at it.
void Player::restart_practice_locked(double speed) {
    practice_base_ = std::max(kSpeedMin, std::min(kSpeedMax, speed));
    practice_speed_ = practice_base_;
    practice_rep_ = 1;
}

// Caller must hold mtx_.  A new in/out point is the same chosen speed counting a
// different segment, so the ladder rewinds to its first rung instead of picking up
// whatever speed the previous run had climbed to: the base stays the speed the user
// set, which is also the one the settings file holds.
void Player::rewind_practice_locked() {
    practice_speed_ = practice_base_;
    practice_rep_ = 1;
    if (practice_)
        target_speed_ = practice_base_;
}

// Caller must hold mtx_.  Percentage points measured from 1.00x, counted from the
// speed practice mode started at: with 50% and a 1% step the repetitions run
// 50, 51, 52 ... The ceiling stops the increases; it never pulls a speed the user
// chose by hand back down, and the values are snapped to whole hundredths so the
// readout cannot drift.
double Player::practice_advance_locked() {
    ++practice_rep_;
    double next = practice_base_ + static_cast<double>(practice_rep_ - 1) *
                                      static_cast<double>(practice_step_pct_) / 100.0;
    double cap = std::min(kSpeedMax, static_cast<double>(practice_max_pct_) / 100.0);
    next = std::min(next, cap);
    next = std::max(next, practice_base_);
    practice_speed_ = std::round(next * 100.0) / 100.0;
    return practice_speed_;
}

void Player::set_practice(bool on, int step_pct, int max_pct) {
    double before = 1.0;
    double after = 1.0;
    {
        std::lock_guard<std::mutex> lock(mtx_);
        practice_step_pct_ = std::max(1, step_pct);
        practice_max_pct_ = std::max(1, max_pct);
        before = target_speed_;
        if (on != practice_) {
            practice_ = on;
            // Switching on anchors the ladder at the speed playing right now;
            // switching off hands back the speed it started from, which is the one
            // the user set and the one the settings file holds: a practice speed
            // is never kept.
            restart_practice_locked(on ? target_speed_ : practice_base_);
            target_speed_ = practice_base_;
        }
        after = target_speed_;
    }
    if (after != before) {
        std::lock_guard<std::mutex> sl(stretcher_mtx_);
        stretcher_.set_time_ratio(1.0 / after);
    }
}

void Player::set_practice_ramp(int step_pct, int max_pct) {
    std::lock_guard<std::mutex> lock(mtx_);
    practice_step_pct_ = std::max(1, step_pct);
    practice_max_pct_ = std::max(1, max_pct);
    // The repetition playing now keeps its speed: the new ramp takes effect at the
    // next wrap, so editing the settings does not interrupt the audio.
}

bool Player::practice_mode() {
    std::lock_guard<std::mutex> lock(mtx_);
    return practice_;
}

int Player::practice_rep() {
    std::lock_guard<std::mutex> lock(mtx_);
    // With practice mode off there is no run to count: the ladder is only reported
    // while it is running, so the UI can show a dash without asking two questions.
    return practice_ ? practice_rep_ : 0;
}

void Player::pump_loop() {
    // Silent stand-in for the audio device: consume at the same rate the
    // sound card would, so playback timing stays faithful without one.
    static constexpr unsigned int kPumpFrames = 512;
    std::vector<float> dummy(kPumpFrames * static_cast<size_t>(channels_), 0.0f);
    const auto period = std::chrono::microseconds(
        static_cast<long long>(kPumpFrames * 1000000LL / std::max(1, sr_)));
    auto next = std::chrono::steady_clock::now();
    while (!shutdown_.load()) {
        consume(dummy.data(), kPumpFrames);
        next += period;
        std::this_thread::sleep_until(next);
    }
}

// ---------------------------------------------------------------------------
// Controls
//
// These run on the UI thread and only record what the user asked for; the
// feeder thread is the one that hands the new settings to the engine, at the
// point in the stream where they take effect (see feeder_loop).  The engine's
// backlog is drained at the ratio that produced it before the new ratio is
// stated, which is what keeps the handover to the raw copy free of a smear.
// ---------------------------------------------------------------------------

void Player::toggle_play() {
    bool at_end = false;
    bool going_to_play = false;
    {
        std::lock_guard<std::mutex> lock(mtx_);
        at_end = final_fed_ && out_total_ == 0 && input_pos_ >= total_frames();
        going_to_play = !playing_;
    }
    if (going_to_play && at_end)
        reset_position();  // restart at the loop-in point, or from the start
    std::lock_guard<std::mutex> lock(mtx_);
    playing_ = going_to_play;
}

void Player::pause() {
    std::lock_guard<std::mutex> lock(mtx_);
    playing_ = false;
}

// Handing the sound card to the metronome, and taking it back.
//
// output_paused_ is set and cleared *outside* mtx_, and that is not a detail:
// ma_device_uninit() joins the callback thread, and a callback that is inside
// consume() at that moment is blocked on mtx_.  Take the lock here and the two
// threads wait on each other forever.  Setting the flag first instead lets every
// in-flight consume() return at once, so the join has nothing to wait for.
//
// The flag is what keeps a click and a song apart at the sample level: with the
// device closed nothing is asked for samples, but the internal pump (and a harness
// pumping consume() directly) keeps asking, and it gets silence for as long as the
// metronome holds the card.  The position is untouched throughout, so taking the
// card back resumes the same run rather than restarting it.
void Player::pause_output() {
    output_paused_.store(true, std::memory_order_relaxed);
    close_output_device();
    std::lock_guard<std::mutex> lock(mtx_);
    playing_ = false;
}

void Player::resume_output() {
    if (!output_paused_.exchange(false, std::memory_order_relaxed))
        return;  // never handed over, or already taken back
    if (no_audio_)
        return;  // there was no card to hand over in the first place
    if (open_output_device())
        return;
    std::fprintf(stderr,
                 "Warning: could not reopen the audio output device; "
                 "running with an internal silent pump.\n");
    // The card is gone for good, so this falls back the way the constructor did:
    // the silent pump keeps the clock and the position moving, and the metronome
    // never has to wait for a card either.
    start_internal_pump();
}

void Player::seek(double logical_time) {
    const long n = total_frames();
    logical_time = std::max(0.0, std::min(duration_, logical_time));
    long target = duration_ > 0.0
                      ? static_cast<long>((logical_time / duration_) * n)
                      : 0;
    std::lock_guard<std::mutex> lock(mtx_);
    seek_pending_ = true;
    seek_frame_ = target;
    ++seek_seq_;
    played_frames_ = static_cast<double>(target);
    out_chunks_.clear();
    out_total_ = 0;
    final_fed_ = false;  // see loop_back_locked(): a seek restarts the timeline
}

// 'r' (and replaying past the end) goes back to the loop-in point when one is
// set; with no loop-in point it goes back to the very beginning.
void Player::reset_position() {
    double target;
    {
        std::lock_guard<std::mutex> lock(mtx_);
        target = loop_start_.value_or(0.0);
    }
    seek(target);
}

void Player::mark_loop_start() {
    std::lock_guard<std::mutex> lock(mtx_);
    double t = std::min(duration_, std::max(0.0, played_frames_ / sr_));
    loop_start_ = t;
    // New in point, new run: practice mode counts repetitions of *this* segment.
    rewind_practice_locked();
}

void Player::mark_loop_end() {
    std::lock_guard<std::mutex> lock(mtx_);
    double t = std::min(duration_, std::max(0.0, played_frames_ / sr_));
    loop_end_ = t;
    rewind_practice_locked();
}

void Player::clear_loop() {
    std::lock_guard<std::mutex> lock(mtx_);
    loop_start_.reset();
    loop_end_.reset();
    rewind_practice_locked();
}

void Player::bump_speed(double delta) {
    if (delta == 0.0)
        return;
    double previous = 1.0;
    double speed = 1.0;
    {
        std::lock_guard<std::mutex> lock(mtx_);
        // Fixed percentage points measured from 1.00x rather than a percentage of
        // whatever is playing: with the default 3 the ladder is 1.00, 1.03, 1.06
        // ... 4.00, and a press from an odd stored speed like 1.50 lands on the
        // ladder (1.54) rather than off it.  How far a press is from the next
        // rung is the "speed step %" setting; the snap is what keeps binary
        // floating point from drifting the displayed value.
        previous = target_speed_;
        // The size of the press is the setting, clamped to the range the settings
        // allow; only its sign is taken from the caller, so a press always moves a
        // whole step and never a stray amount.
        double step = std::max(kSpeedStepMin, std::min(kSpeedStepMax, std::fabs(delta)));
        double next = previous + (delta < 0.0 ? -step : step);
        // Snap onto the ladder the step walks, anchored at 1.00x: 100 presses of
        // 0.03 would otherwise drift, and a press from an odd speed the file
        // remembered lands on the ladder instead of off it.
        next = std::round((next - 1.0) / step) * step + 1.0;
        target_speed_ = std::max(kSpeedMin, std::min(kSpeedMax, next));
        speed = target_speed_;
        // A press by hand is the user speaking: it re-anchors the practice ladder
        // at the new speed and starts that run over.
        restart_practice_locked(target_speed_);
    }
    if (speed == previous)
        return;  // sitting on the clamp: nothing changed, nothing to record
    if (settings_ && settings_->save_speed())
        settings_->set_speed(settings_key_, speed);
}

void Player::bump_pitch(double semitones) {
    if (semitones == 0.0)
        return;
    double previous = 0.0;
    double pitch = 0.0;
    {
        std::lock_guard<std::mutex> lock(mtx_);
        previous = target_pitch_;
        target_pitch_ = std::max(kPitchMin, std::min(kPitchMax, previous + semitones));
        pitch = target_pitch_;
    }
    if (pitch == previous)
        return;
    {
        std::lock_guard<std::mutex> sl(stretcher_mtx_);
        stretcher_.set_pitch_scale(std::pow(2.0, pitch / 12.0));
    }
    if (settings_ && settings_->save_pitch())
        settings_->set_pitch(settings_key_, pitch);
}

// Absolute speed/pitch, used at startup to apply what the settings file holds.
// Deliberately *not* recorded back: it is the value we just read from there.
void Player::set_speed(double speed) {
    speed = std::max(kSpeedMin, std::min(kSpeedMax, speed));
    {
        std::lock_guard<std::mutex> lock(mtx_);
        target_speed_ = speed;
        restart_practice_locked(target_speed_);
    }
    std::lock_guard<std::mutex> sl(stretcher_mtx_);
    stretcher_.set_time_ratio(1.0 / speed);
}

void Player::set_pitch(double semitones) {
    semitones = std::max(kPitchMin, std::min(kPitchMax, semitones));
    {
        std::lock_guard<std::mutex> lock(mtx_);
        target_pitch_ = semitones;
    }
    std::lock_guard<std::mutex> sl(stretcher_mtx_);
    stretcher_.set_pitch_scale(std::pow(2.0, semitones / 12.0));
}

void Player::reset_speed() {
    {
        std::lock_guard<std::mutex> lock(mtx_);
        target_speed_ = 1.0;
        // The practice ladder climbs from the chosen speed, so a speed reset starts
        // it again at 1.00x rather than leaving it where it had got to.
        restart_practice_locked(1.0);
    }
    {
        std::lock_guard<std::mutex> sl(stretcher_mtx_);
        stretcher_.set_time_ratio(1.0);
    }
    // '0' means "this file starts fresh" about its speed, so the stored speed goes too.
    if (settings_ && settings_->save_speed())
        settings_->clear_speed(settings_key_);
}

void Player::reset_pitch() {
    {
        std::lock_guard<std::mutex> lock(mtx_);
        target_pitch_ = 0.0;
    }
    {
        std::lock_guard<std::mutex> sl(stretcher_mtx_);
        stretcher_.set_pitch_scale(1.0);
    }
    // The same for the pitch: only its own stored value is dropped, and only when
    // the store is keeping pitches at all.
    if (settings_ && settings_->save_pitch())
        settings_->clear_pitch(settings_key_);
}

void Player::reset_speed_pitch() {
    reset_speed();
    reset_pitch();
}

double Player::current_logical_time() {
    std::lock_guard<std::mutex> lock(mtx_);
    return std::min(duration_, std::max(0.0, played_frames_ / sr_));
}

bool Player::is_playing() {
    std::lock_guard<std::mutex> lock(mtx_);
    return playing_;
}

double Player::speed() {
    std::lock_guard<std::mutex> lock(mtx_);
    return target_speed_;
}

double Player::manual_speed() {
    std::lock_guard<std::mutex> lock(mtx_);
    // practice_base_ is kept in step with every speed a hand can set (see
    // restart_practice_locked), so it is the chosen speed even while practice
    // mode has ramped target_speed_ away from it.
    return practice_ ? practice_base_ : target_speed_;
}

double Player::pitch() {
    std::lock_guard<std::mutex> lock(mtx_);
    return target_pitch_;
}

std::optional<double> Player::loop_start() {
    std::lock_guard<std::mutex> lock(mtx_);
    return loop_start_;
}

std::optional<double> Player::loop_end() {
    std::lock_guard<std::mutex> lock(mtx_);
    return loop_end_;
}
