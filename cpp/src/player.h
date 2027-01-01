// SPDX-License-Identifier: GPL-2.0-or-later
// SPDX-FileCopyrightText: 2026 Ivan Arsic
#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <mutex>
#include <optional>
#include <thread>
#include <utility>
#include <vector>

#include "decoder.h"
#include "stretcher.h"

typedef struct ma_device ma_device;

class Settings;  // src/settings.h: per-file speed/pitch memory

// Playback speed / pitch constants.
// A '+' or '-' press moves the speed by a fixed number of percentage points of
// 1.00x, never by a percentage of whatever the speed currently is: with the
// default 3 that walks 1.00, 1.03, 1.06 ... up to 4.00, and 1.00, 0.97, 0.94 ...
// down to 0.25.  The number of points is the "speed step %" setting; kSpeedStep
// is what it defaults to, and what the test harnesses use.
inline constexpr double kSpeedStep = 0.03;   // 3 percentage points per keypress
inline constexpr double kSpeedStepMin = 0.01;  // a step may be 1% to 10%: the
inline constexpr double kSpeedStepMax = 0.10;  // "speed step %" setting (Settings)
inline constexpr double kSpeedMin = 0.25;
inline constexpr double kSpeedMax = 4.0;
inline constexpr double kPitchStep = 1.0;    // semitones per Ctrl+/- keypress
inline constexpr double kCentsStep = 0.1;    // semitones per Ctrl+Shift+/- (10 cents)
inline constexpr double kPitchMin = -24.0;
inline constexpr double kPitchMax = 24.0;

// Frames fed to the stretcher per feeder iteration. Small chunks keep the
// queue short, so a speed change shows up in the next few milliseconds of audio.
inline constexpr long kFeedChunk = 512;

// How far ahead the feeder may buffer *stretched* audio. This is the latency
// knob: everything inside this window was stretched at the old speed, so a
// keypress becomes audible after roughly this much audio has been played.
// 0.2 s here; override with WAVEFORM_BUFFER_SECONDS.
inline constexpr double kDefaultMaxBufferSeconds = 0.2;

// Player holds the decoded file, the time stretcher, and the audio device.
//
// Everything that counts audio counts FRAMES: one sample of every channel.
// orig_ and the device buffers are interleaved (samples[frame * channels +
// channel]) because that is what minimp3/dr_wav hand over and what an audio
// device wants; the stretcher is fed and read through planar per-channel
// buffers, because that is the layout the stretcher API asks for.  Player
// converts between the two in feeder_loop().
class Player {
public:
    // 'no_audio' skips the sound card. 'internal_pump' keeps the silent
    // stand-in consumer that paces playback like a sound card would; tests that
    // pump consume() by hand turn it off so nothing else eats the queue.
    Player(const AudioData& audio, bool no_audio, bool internal_pump = true);
    ~Player();

    Player(const Player&) = delete;
    Player& operator=(const Player&) = delete;

    // Controls (called from the UI thread).
    void toggle_play();
    // The deterministic half of toggle_play(): stop, position kept where it is.
    // The metronome handover needs "make sure it is not sounding" rather than
    // "flip whatever state it happens to be in".
    void pause();
    void seek(double logical_time);
    // 'r' and replay-after-end: back to the loop-in point when one is set,
    // otherwise to the very beginning of the file.
    void reset_position();
    void mark_loop_start();
    void mark_loop_end();
    void clear_loop();
    // A '+' or '-' press: the sign chooses the direction, and the size of the press
    // is the "speed step %" setting the UI passes (1..10 percentage points of 1.00x).
    void bump_speed(double delta);
    void bump_pitch(double semitones);
    // '0' / numpad 0: back to 1.00x speed.  The stored speed of the file goes with it,
    // because a speed reset says "this file starts fresh" about the speed.
    void reset_speed();
    // 'Ctrl+0': the pitch half as well, back to 0 semitones and its stored value too.
    void reset_pitch();
    // Both halves, which is what 'Ctrl+0' is.
    void reset_speed_pitch();

    // Practice mode: every repetition of the in/out loop is played a little
    // faster, measured in percentage points of 1.00x (so 1 is 50%, 51%, 52%).
    // step_pct and max_pct come from the settings rather than from a Settings
    // object, so the ladder is testable with no settings file attached.
    //
    // The ladder starts from the speed it is switched on at; each loop wrap adds
    // step_pct points, up to max_pct (or the kSpeedMax ceiling), and it never
    // writes the new speed to the settings file.  Switching practice on, marking
    // or clearing the loop, or setting a speed by hand all start it over.
    void set_practice(bool on, int step_pct, int max_pct);
    void set_practice_ramp(int step_pct, int max_pct);  // edits, keeping the run
    bool practice_mode();
    int practice_rep();  // 1 for the first pass at the speed you set

    // Absolute speed/pitch, used at startup to apply the stored values from the
    // settings file. Clamped to the same range the +/- steps use, and not
    // recorded back to the file.
    void set_speed(double speed);
    void set_pitch(double semitones);

    // Per-file speed/pitch memory (src/settings.h). While attached, every speed
    // and pitch change is written to the settings file, but only for the
    // dimension whose "save speed" / "save pitch" toggle is on.  The practice
    // mode's ramp is the one speed change that is never recorded: it is a run,
    // not a choice.  main.cpp attaches it right after the player is built, before
    // applying any stored value.  nullptr (the test harnesses) turns recording off.
    void attach_settings(Settings* settings, std::string key) {
        settings_ = settings;
        settings_key_ = std::move(key);
    }
    const std::string& settings_key() const { return settings_key_; }

    // State getters for drawing.
    double current_logical_time();
    bool is_playing();
    double speed();  // playing now, practice ramp included
    // The speed the user chose: what '+', '-', '0' or a stored value produced.
    // Practice mode ramps speed() away from this without touching it, which is
    // what the settings file keeps and what switching practice off hands back.
    double manual_speed();
    double pitch();
    std::optional<double> loop_start();
    std::optional<double> loop_end();

    double duration() const { return duration_; }
    long total_frames() const { return static_cast<long>(orig_.size()) / channels_; }
    int channels() const { return channels_; }
    int sample_rate() const { return sr_; }

    // The waveform is drawn from a mono view of the file (see build_waveform_view)
    // so the drawing code in src/waveform.cpp stays one-channel no matter how many
    // channels the file has.  A mono file has no view to build: its audio *is* the
    // mono view, which is why mono_ is only allocated for more than one channel.
    // orig_ref() is the interleaved audio as decoded.
    const std::vector<float>& waveform_ref() const { return channels_ == 1 ? orig_ : mono_; }
    const std::vector<float>& orig_ref() const { return orig_; }

    // Body of the audio-device callback: fills 'frames' frames of the device
    // buffer out of the output queue and returns how many were actually filled
    // (the rest of 'out' is silence because the queue ran dry). Public because
    // pump_loop() and the test harnesses drive it directly
    // (tests/src/bypasstest.cpp pumps through it to measure exact rates).
    unsigned int consume(float* out, unsigned int frames);

    // The sound card, handed over and taken back.  The metronome (src/metronome.h)
    // has an output device of its own, so what keeps a click and a song apart is
    // which of the two holds the card: pause_output() closes this player's device
    // and makes consume() hand back silence instead of the file, resume_output()
    // opens the device again -- or, if the card is gone for good, falls back to the
    // silent pump the constructor fell back to.  Neither of them starts a run: a
    // file sounds again only when the listener asks, which is the whole point of a
    // handover that keeps a click and a song from ever sounding together.  Nothing
    // is mixed, and a metronome that is not running leaves the card free.  Both are
    // for the UI thread.  A player built with no_audio, or one already paced by the
    // internal pump because no card could be opened, has no card to hand over:
    // pause_output() only silences it, and resume_output() does not go looking for
    // one.  The position is untouched by both.
    void pause_output();
    void resume_output();
    bool output_paused() const { return output_paused_.load(std::memory_order_relaxed); }
    // Whether this player is the one holding the sound card.  The two accessors
    // together say what the handover is for: paused with no device is the state a
    // metronome needs, and the pair that does not hold a card at all -- a harness,
    // or a machine with no output -- is the case where there is nothing to hand over.
    bool output_device_open() const { return device_ != nullptr; }

    // How far the feeder thread has read into the decoded file, in frames.
    // Unlike current_logical_time(), which is the position the listener hears,
    // this is the position the *input* is at: the difference between the two is
    // what the stretcher has taken out (or put in) so far.
    long fed_frames() {
        std::lock_guard<std::mutex> lock(mtx_);
        return input_pos_;
    }

private:
    // Output chunk: stretched (or, at unity, copied) audio waiting for the
    // device.  data holds interleaved frames * channels; offset counts the
    // frames already handed over.  speed_used is the speed that produced it, so
    // played_frames_ can be converted back to input frames without assuming a
    // constant speed.
    struct Chunk {
        std::vector<float> data;
        double speed_used;
        size_t offset;
    };

    void feeder_loop();
    // 'fed_frame' is where the feeder stands when the drain starts: the block it was
    // about to hand the engine has not been fed, so the drain is the only step that
    // renders input behind that cursor, and the trim's window needs to know it.
    bool drain_stretcher_to_queue(std::vector<float>& out, double speed,
                                  long seq, long fed_frame);
    void pump_loop();  // fallback consumer when no audio device is available
    // The output device, opened by the constructor and by resume_output(), closed
    // by the destructor and by pause_output().  open_output_device() returns false
    // when the card refused it, leaving device_ null; the caller decides whether
    // that means a warning and the internal pump (constructor, resume_output) or
    // nothing at all.  Neither touches mtx_: ma_device_uninit() waits for the
    // callback thread, whose consume() is the one that takes that lock.
    bool open_output_device();
    void close_output_device();
    void start_internal_pump();
    void loop_back_locked(long target_frame);
    // Practice mode bookkeeping; both need mtx_ held.  restart drops the ladder
    // and re-anchors it at `speed`, rewind starts the same ladder over from its
    // first rung, advance takes one step of it and returns the speed the next
    // repetition should play at.
    void restart_practice_locked(double speed);
    void rewind_practice_locked();
    double practice_advance_locked();
    void build_waveform_view();

    const std::vector<float>& orig_;  // decoded file, interleaved
    std::vector<float> mono_;         // waveform view, built only above one channel
    int channels_ = 1;
    int sr_ = 0;
    double duration_;
    long max_buffer_frames_;

    Stretcher stretcher_;
    // Guards every stretcher_ call. Today only the feeder thread touches the
    // engine (the controls just record target_speed_/target_pitch_ and the feeder
    // hands them over, see feeder_loop), but the stretcher is a stateful stream:
    // its grain analysis runs in a fixed call order and it keeps buffers between
    // calls, so overlapping calls from two threads would corrupt it or trip that
    // order check, and the lock stays.
    // Lock order is always stretcher_mtx_ -> mtx_.
    std::mutex stretcher_mtx_;
    // The settings the engine is actually running at, and whether it is being
    // bypassed at all. The engine's own state, like stretcher_: only the feeder
    // thread reads or writes these, under stretcher_mtx_. A change in
    // target_speed_/target_pitch_ is applied to the engine at a point in the
    // stream where it is safe to apply it, and these say when that point has come.
    double stretcher_speed_ = 1.0;
    double stretcher_pitch_ = 0.0;
    bool unity_bypass_ = true;

    // The stretcher API takes planar per-channel buffers; orig_ is interleaved.
    // These staging buffers are allocated once in the constructor and used only by
    // the feeder thread, so the pointer arrays below stay valid for the whole run.
    // One buffer serves both directions: the engine consumes what process() hands
    // it before that call returns, so retrieve() may overwrite the frames that
    // were just fed.  Checked against a version with separate input and output
    // buffers (mono and stereo, 0.25x / 1.00x / 4.00x, at 1.00 and +6 st): the
    // retrieved samples are identical, frame for frame.
    std::vector<std::vector<float>> stage_;     // kFeedChunk frames per channel
    std::vector<const float*> stage_read_;      // for Stretcher::process
    std::vector<float*> stage_write_;           // for Stretcher::retrieve

    // Overshoot trim (see apply_headroom).  All of it is feeder-thread state like
    // unity_bypass_: read and written only under stretcher_mtx_, by the feeder.
    // How far the trim has already taken the stretched path down, as a linear gain.
    // It carries across a speed change, so the level glides instead of jumping; a
    // seek resets it, because a seek throws away everything it had been gliding
    // through.
    double trim_gain_ = 1.0;
    // What this stretch has been measured to do to a peak, for the lookahead: the loudest
    // stretched output peak over the loudest decoded input peak among the blocks the listener
    // has already been through, so that the two describe the same stretch of the file.  Both
    // are maxima over that span, which makes the quotient a lower bound on what the stretch
    // does to a quieter passage - the loudest input traversed is at least as loud as it - the
    // safe direction to be wrong in, because the demand from the block in hand covers a
    // lookahead that under-predicted.  The ratio floor for the settings in use stands under it
    // until a passage has been measured, and a seek clears both.
    double measured_peak_ = 0.0;
    double heard_peak_ = 0.0;
    // Whether a block has ever measured hotter than the ceiling on its way in, which is the
    // difference between a cut that was seen and a cut that was only predicted.  It decides
    // how fast a released cut climbs back (see kTrimUnconfirmedReleaseDbPerSec).  A seek
    // clears it; a speed or pitch change does not, because a change of ratio part-way through
    // the same file has no reason to stop an overshoot that was measured in it.
    bool trim_confirmed_ = false;
    // The gain a stretch or a seek starts at, from trim_seed_gain(): the decoded level
    // ahead of the position, scaled by the ratio floor.  Needed because the slew cannot
    // travel far enough inside the very first block - 0.35 dB of it at 0.25x - and the
    // loud onset of a file is the first thing the render plays.
    double trim_seed_ = 1.0;
    // Until when the last output peak keeps counting, in seconds of trimmed output, so
    // the gain does not climb back while the audio that peak came from is still queued
    // in front of the device.
    double peak_hold_ = 0.0;
    // The peak that is being held: how loud the engine has recently been measured to
    // run, which is what the next block's demand is worked from while the hold lasts.
    double peak_value_ = 0.0;
    // Trimmed output frames since the engine last started: the clock the peak hold and
    // the release ramp are measured on.
    long trimmed_frames_ = 0;
    // The lookahead the trim reads: the input blocks handed the engine and not yet
    // heard, as a monotonic max-deque of (input block, |peak|) in increasing block order
    // with the peaks decreasing, so the loudest outstanding peak is the front entry and
    // blocks leave the front as the listener reaches them.  Feeder-written, drained where
    // the window is read; cleared by a seek.
    struct PeakBlock {
        long block;
        double peak;
    };
    std::deque<PeakBlock> pending_peaks_;
    // The peak the trimmed output is held under, read from the environment once so a
    // test can build one Player with the trim off and another with it on.  Declared
    // after stretcher_, which is the order the constructor initialises them in.
    double headroom_ceiling_;

    void record_input_peak(long block_start, double peak);
    double drain_input_peaks(long heard_frame, long& blocks_out);
    double trim_seed_gain(long from_frame, double speed, double pitch, long total_frames) const;
    double trim_gain_slew(double gain, double target, double frames, double rate);
    void reset_headroom();
    void apply_headroom(float* out, unsigned int frames, double speed, double pitch,
                        long heard_frame, long fed_frame);

    std::mutex mtx_;
    long input_pos_ = 0;  // next frame in orig_ to feed
    std::deque<Chunk> out_chunks_;
    long out_total_ = 0;  // frames currently in the queue
    double played_frames_ = 0.0;
    bool playing_ = false;
    bool seek_pending_ = false;
    long seek_frame_ = 0;
    // Counts seeks (click, 'r', loop wrap). The feeder stamps the blocks it is
    // stretching with this value and throws away the result if the count moved
    // meanwhile, so audio from the position we just left never reaches the
    // output queue.
    long seek_seq_ = 0;
    bool final_fed_ = false;  // every input frame has been fed to the engine
    double target_speed_ = 1.0;
    double target_pitch_ = 0.0;

    // Set by attach_settings(): where to record speed/pitch changes. Only the
    // UI thread touches these, and only outside mtx_ (a settings write must not
    // stall the audio callback, which takes the same lock).
    Settings* settings_ = nullptr;
    std::string settings_key_;
    // Practice mode (see set_practice).  All of it is behind mtx_, like the rest
    // of the playback state; practice_speed_ is what the next repetition plays at
    // and is only ever written to target_speed_ under that same lock.
    bool practice_ = false;
    int practice_step_pct_ = 1;
    int practice_max_pct_ = 100;
    int practice_rep_ = 1;       // the repetition being heard now
    double practice_base_ = 1.0;  // the speed practice started from
    double practice_speed_ = 1.0;  // what the ladder has reached so far

    std::optional<double> loop_start_;  // seconds
    std::optional<double> loop_end_;    // seconds

    std::atomic<bool> shutdown_{false};
    std::thread feeder_thread_;
    std::thread pump_thread_;

    ma_device* device_ = nullptr;
    // From the constructor: no sound card at all (the test harnesses), and whether
    // the silent pump may stand in for one when a card cannot be opened.
    bool no_audio_ = false;
    bool pump_allowed_ = true;
    // Set before the output device closes, cleared once it is open again, so the
    // callback never hands over file audio in the gap where the metronome takes the
    // card over.  consume() reads it on the audio thread; only the UI thread writes
    // it, and never while holding mtx_, because closing a device waits for the
    // callback thread and that thread is blocked on the lock.
    std::atomic<bool> output_paused_{false};
};
