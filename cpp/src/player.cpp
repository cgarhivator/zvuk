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
                 static_cast<unsigned int>(channels_)) {
    build_waveform_view();

    stage_.assign(static_cast<size_t>(channels_), std::vector<float>(kFeedChunk));
    stage_read_.assign(static_cast<size_t>(channels_), nullptr);
    stage_write_.assign(static_cast<size_t>(channels_), nullptr);
    for (int c = 0; c < channels_; ++c) {
        stage_read_[static_cast<size_t>(c)] = stage_[static_cast<size_t>(c)].data();
        stage_write_[static_cast<size_t>(c)] = stage_[static_cast<size_t>(c)].data();
    }

    feeder_thread_ = std::thread(&Player::feeder_loop, this);

    if (!no_audio) {
        device_ = new ma_device();
        ma_device_config cfg = make_device_config(sr_, channels_);
        cfg.dataCallback = [](ma_device* dev, void* output, const void*,
                              ma_uint32 frames) {
            static_cast<Player*>(dev->pUserData)->consume(
                static_cast<float*>(output), frames);
        };
        cfg.pUserData = this;
        if (ma_device_init(nullptr, &cfg, device_) == MA_SUCCESS &&
            ma_device_start(device_) == MA_SUCCESS) {
            return;
        }
        ma_device_uninit(device_);
        delete device_;
        device_ = nullptr;
        std::fprintf(stderr,
                     "Warning: could not open an audio output device; "
                     "running with an internal silent pump.\n");
    }
    if (internal_pump)
        pump_thread_ = std::thread(&Player::pump_loop, this);
}

Player::~Player() {
    shutdown_.store(true);
    if (feeder_thread_.joinable())
        feeder_thread_.join();
    if (pump_thread_.joinable())
        pump_thread_.join();
    if (device_) {
        ma_device_uninit(device_);
        delete device_;
        device_ = nullptr;
    }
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
// Feeder thread: stretches the original frames into out_chunks_, at most
// max_buffer_frames_ of stretched output ahead of consumption.
// ---------------------------------------------------------------------------

// Feeds everything Rubber Band still holds into the output queue and hands the
// engine back to the caller ready for reuse. The caller holds stretcher_mtx_, so
// taking mtx_ here follows the usual stretcher_mtx_ -> mtx_ order. 'speed' is the
// ratio the engine was running at, not the one being switched to: these samples
// are as much its output
// as the ones already queued, and consume() accounts them against the input they
// came from. 'seq' is the caller's seek generation, and a seek that happened
// meanwhile drops the tail.
//
// The final flush is what makes the stretcher/bypass switch seamless: even at
// unity the engine holds a backlog - the 1024-frame start delay, measured up
// to 1792 frames while parameters were moving - and available() alone under-
// reports it (it returns 0 while 1536 frames are still pending). Dropping that
// backlog cuts the audio out for 32 ms, and starting the raw copy at the
// position the feeder reached while that backlog was still inside the engine
// leaves a step at the seam that comes out as a click. process(0, final)
// releases the whole backlog; reset() comes last, because it would throw the
// pending output away, and the caller states the new settings on the fresh
// engine.
//
// Returns true when a seek interrupted the drain.
bool Player::drain_stretcher_to_queue(std::vector<float>& out, double speed,
                                      long seq) {
    // Zero frames: the buffers are named but not read.  stage_read_ is used
    // because Rubber Band indexes its channel array even for an empty call, and
    // these pointers are the ones the feeder always hands it.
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
            {
                std::lock_guard<std::mutex> lock(mtx_);
                input_pos_ = std::max(0L, std::min(req, n));
                out_chunks_.clear();
                out_total_ = 0;
                played_frames_ = static_cast<double>(input_pos_);
                final_fed_ = false;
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
            // '1.00x and 0 st' is the one setting where Rubber Band has nothing
            // useful to do: it only adds its startup delay and resamples the
            // signal through its time-stretch pipeline. There the decoded
            // frames are copied straight out instead.
            unity = (speed == 1.0 && pitch == 0.0);
        }

        long end = std::min(pos + kFeedChunk, n);
        bool is_final = end >= n;

        bool moved = false;  // position changed while this block was in the engine
        {
            std::lock_guard<std::mutex> sl(stretcher_mtx_);

            // The controls only record what the user asked for; the engine is
            // reconfigured here, at the point in the stream where a change takes
            // effect. Doing it in this order is what makes the seam exact: Rubber
            // Band flushes its backlog at the ratio that produced it, and measured
            // over the same blocks, changing the time ratio *first* makes that
            // flush answer with 330-550 frames too many for the input that was
            // fed - a smear of a few tens of milliseconds where the stretcher hands
            // over to the raw copy.
            if (stretcher_speed_ != speed || stretcher_pitch_ != pitch) {
                if (unity_bypass_ != unity) {
                    // Both directions cross the same seam. Whatever the engine still
                    // holds belongs to input the feeder already passed, so it is
                    // flushed into the queue first: dropping it would cut the audio
                    // out for tens of milliseconds, and starting the raw copy without
                    // it would jump ahead of the last stretched sample.
                    if (drain_stretcher_to_queue(out, stretcher_speed_, seq))
                        moved = true;
                }
                stretcher_.set_time_ratio(1.0 / speed);
                stretcher_.set_pitch_scale(std::pow(2.0, pitch / 12.0));
                stretcher_speed_ = speed;
                stretcher_pitch_ = pitch;
                unity_bypass_ = unity;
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
                // interleaved -> planar
                for (long f = pos; f < end; ++f) {
                    size_t base = static_cast<size_t>(f) * static_cast<size_t>(channels_);
                    for (int c = 0; c < channels_; ++c)
                        stage_[static_cast<size_t>(c)][static_cast<size_t>(f - pos)] =
                            orig_[base + static_cast<size_t>(c)];
                }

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
// feeder thread is the one that hands the new settings to Rubber Band, at the
// point in the stream where they take effect (see feeder_loop). Changing the
// time ratio while the engine still holds output from the old one makes that
// backlog come out at the new ratio, which is a smear at the seam.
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

void Player::reset_speed_pitch() {
    {
        std::lock_guard<std::mutex> lock(mtx_);
        target_speed_ = 1.0;
        target_pitch_ = 0.0;
        restart_practice_locked(1.0);
    }
    {
        std::lock_guard<std::mutex> sl(stretcher_mtx_);
        stretcher_.set_time_ratio(1.0);
        stretcher_.set_pitch_scale(1.0);
    }
    // '0' means "this file starts fresh", so the stored values go too.
    if (settings_) {
        if (settings_->save_speed())
            settings_->clear_speed(settings_key_);
        if (settings_->save_pitch())
            settings_->clear_pitch(settings_key_);
    }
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
