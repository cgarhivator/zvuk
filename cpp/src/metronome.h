// SPDX-License-Identifier: GPL-2.0-or-later
// SPDX-FileCopyrightText: 2026 Ivan Arsic
#pragma once

#include <atomic>
#include <vector>

typedef struct ma_device ma_device;

// Metronome ranges.  30 to 250 BPM covers everything from a slow practice
// rendition to the fastest reasonable tempo, and 1 to 13 beats per measure covers
// every meter in normal use, the 13 being an odd one people actually count
// (7 + 6 or 5 + 3 + 5).  The defaults are the pair most people expect a
// metronome to open with.
inline constexpr int kDefaultMetroBpm = 100;
inline constexpr int kMinMetroBpm = 30, kMaxMetroBpm = 250;
inline constexpr int kDefaultMetroBeats = 4;
inline constexpr int kMinMetroBeats = 1, kMaxMetroBeats = 13;

// What a practice ladder climbs to when nothing is asked of it: its own ceiling, which
// is what practice mode did before the tools panel had a "BPM practice cap" row of its own.
inline constexpr int kDefaultMetroCapBpm = kMaxMetroBpm;

// The three rungs the '+'/'-' and Up/Down keys move the click by while the tools band
// is showing, one per modifier the way those keys move a song's speed and pitch in the
// waveform: plain, Ctrl, Ctrl+Shift.  A BPM is a whole number, so the finest rung a
// tempo has is 1 and the rungs get coarser as the modifiers stack.
inline constexpr int kMetroKeyStep = 1;
inline constexpr int kMetroKeyStepCtrl = 5, kMetroKeyStepCtrlShift = 10;

// The metronome's own output stream.  It is nothing to do with the loaded file:
// a click is synthesised, not played, so the metronome has a rate of its own and
// works with no file loaded at all.  44100 Hz stereo is what every sound card
// will take without converting.
inline constexpr int kMetroSampleRate = 44100;
inline constexpr int kMetroChannels = 2;

// A metronome: its own audio output device and a click synthesised from a
// decaying sine, so the app needs no sample file and no asset.
//
// The metronome and a playing file are never sounding at the same time, so
// nothing here mixes with Player's audio: while this runs, the UI pauses
// playback and hands the sound card over (Player::pause_output()).  That keeps
// both paths simple -- the click never rides on top of the file, and the file is
// never trimmed around a click.
//
// Everything counts FRAMES, like Player: one sample of every channel.  Beat
// times live on an exact frame grid (see render()), which keeps 30..250 BPM
// values that do not divide into whole sample counts from drifting over a long
// run: the rounding error never accumulates, because each beat is placed from
// the grid rather than from the end of the previous one.
//
// Practice mode hands that tempo to the bar count: the click starts at the tempo it
// was given and every bar it finishes adds the practice step to it, so a metronome
// practises a passage the way a looped segment does, in BPM rather than in percent.
// The ladder is a run rather than a setting -- START starts it at the tempo that was
// set, STOP puts that tempo back -- so a practice run never leaves a different BPM
// behind it.
class Metronome {
public:
    // 'no_audio' opens no sound card: render() still advances the beat clock, so
    // a test harness can pump frames and measure the spacing without a device.
    Metronome(int sample_rate = kMetroSampleRate, bool no_audio = false);
    ~Metronome();

    Metronome(const Metronome&) = delete;
    Metronome& operator=(const Metronome&) = delete;

    // Tempo and meter, clamped into the ranges above.  Changing either while the
    // metronome runs takes effect on the next beat rather than restarting the
    // run, so dragging a slider does not stutter or machine-gun clicks.  Setting a
    // tempo is also where a practice ladder starts, so it restarts the ladder.
    void set_bpm(int bpm);
    int bpm() const;
    void set_beats(int beats);
    int beats() const;

    // Practice mode: the tempo walks itself.  The ladder starts at the tempo that
    // was set and every bar that finishes adds `step_bpm` to it -- the practice
    // step of a song, which adds a percent per repetition, read here as so many
    // BPM per bar.  `max_bpm` is where it stops climbing, the tools panel's "BPM practice cap"
    // row; left alone it is this class's own ceiling (kMaxMetroBpm).  A cap lower than
    // the tempo the ladder starts from simply holds that tempo: the click runs at the
    // base and does not climb, exactly as a song's practice cap holds its speed.
    // `base_bpm()` is the tempo the ladder started from: START
    // begins at it and STOP puts it back, so a run leaves the tempo it was given.
    void set_practice(bool on, int step_bpm, int max_bpm = kDefaultMetroCapBpm);
    // A different step from here on: the ladder is re-anchored on the tempo it has
    // already reached, so changing the step mid-run never drops the click back down.
    void set_practice_ramp(int step_bpm);
    // A different ceiling from here on, taken at the next bar: a ladder that has
    // already climbed past the new cap comes back down to it rather than keeping a
    // tempo the cap now says is too high.
    void set_practice_cap(int max_bpm);
    bool practice_mode() const;
    int practice_step_bpm() const;
    int practice_cap() const;
    int base_bpm() const;
    // Which bar of the ladder is playing, counting from 1; 0 with practice off.
    int practice_rep() const;

    // The device is opened in start() and released in stop(), so a metronome that
    // is not running holds nothing: the sound card stays free for playback.
    // start() returns false when no output could be opened, leaving the metronome
    // stopped.
    bool start();
    void stop();
    bool running() const;

    // Body of the device callback: zeroes 'frames' frames of stereo output and
    // writes whatever clicks fall in them, returning how many frames were filled.
    // Public because the test harnesses pump it directly, the same way they pump
    // Player::consume().  Only the audio thread (or a test) calls it.
    unsigned int render(float* out, unsigned int frames);

    int sample_rate() const { return sr_; }

    // Frames per beat at the current tempo: 44100 * 60 / 100 is 26460 at 100 BPM.
    // Beat times are placed on round(this * beat number), so this is the exact
    // spacing render() aims for rather than what it happens to produce.
    double beat_period_frames() const;

    // How many clicks render() has placed since start().  Tests count them; the
    // UI does not need them.
    unsigned long clicks() const { return clicks_.load(std::memory_order_relaxed); }

    // Which beat in the bar the last of those clicks was: 0 for the accented beat, so a UI
    // element that lights per beat knows which one to light without timing anything.  -1
    // when no click has been placed since start(), which is how 'not running' looks.
    int last_beat() const { return last_beat_.load(std::memory_order_relaxed); }

private:
    void build_clicks();
    void reset_clock();

    const int sr_;
    const bool no_audio_;

    // Read by the audio thread, written by the UI thread.
    std::atomic<int> bpm_{kDefaultMetroBpm};
    std::atomic<int> beats_{kDefaultMetroBeats};
    std::atomic<bool> running_{false};
    // Set by the setters, taken by render(): the beat grid moves to the new
    // tempo on the audio thread, so the grid below stays single-threaded.
    std::atomic<bool> realign_{false};
    std::atomic<unsigned long> clicks_{0};
    std::atomic<int> last_beat_{-1};

    // The practice ladder, read once per bar by render(): the step it adds, the
    // tempo it started from, where it stops climbing, and which bar is playing.  Only
    // render() advances `practice_rep_`, so a bar is never counted twice or skipped.
    std::atomic<bool> practice_{false};
    std::atomic<int> step_bpm_{1};
    std::atomic<int> base_bpm_{kDefaultMetroBpm};
    std::atomic<int> cap_bpm_{kDefaultMetroCapBpm};
    std::atomic<int> practice_rep_{1};

    // One click each, laid out at construction from sr_: an accented downbeat and
    // a plain beat.  Mono; render() writes the same value to every channel.
    std::vector<float> click_accent_;
    std::vector<float> click_plain_;

    ma_device* device_ = nullptr;

    // Only the audio thread (or a test pumping render()) touches these: where the
    // first frame of the current buffer sits on the frame timeline, when the next
    // click starts on that timeline, and which beat of the measure it is.
    long long frame_ = 0;
    double next_beat_ = 0.0;
    int beat_index_ = 0;
    // The part of a click that ran past the end of the buffer being filled.  A
    // click is 1234 frames at 44100 Hz against a 512 frame buffer, so nearly
    // every click is written across two or three buffers; this is what carries it
    // instead of cutting it, which would cut a sine mid-cycle and click.
    std::vector<float> tail_;
};
