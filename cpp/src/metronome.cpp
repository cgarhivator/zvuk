// SPDX-License-Identifier: GPL-2.0-or-later
// SPDX-FileCopyrightText: 2026 Ivan Arsic
#include "metronome.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

#include "miniaudio.h"

namespace {

// The click: one decaying sine, started at its zero crossing so the moment it
// begins is not itself a discontinuity, and faded out at the end so neither end
// of the table pops.  Two of them, an accented downbeat and a plain beat, are
// what a metronome needs; nothing about them needs a sample file.
//
// The pitches are far apart enough to hear as two different sounds rather than
// the same sound at two volumes: 1600 Hz against 1000 Hz.  Levels are 0.90 and
// 0.55, both under full scale by construction - the envelope is 1 at its first
// sample and only falls from there, so a table's peak is its level, and no
// clipping logic is needed anywhere in this file.
// M_PI is a POSIX extension rather than standard C++, and nothing else in src/
// needs a pi, so it is spelled out once here.
inline constexpr double kPi = 3.14159265358979323846;

inline constexpr double kAccentHz = 1600.0;
inline constexpr double kPlainHz = 1000.0;
inline constexpr double kAccentLevel = 0.90;
inline constexpr double kPlainLevel = 0.55;

// 28 ms long with a 6 ms time constant: by the last sample the envelope is down
// to 0.9% of the peak, so the click has a clear onset and is finished long
// before the shortest beat we allow - 250 BPM is 10584 frames, 240 ms.  A click
// can never overlap the next beat, whatever the tempo.
inline constexpr double kClickSeconds = 0.028;
inline constexpr double kClickTauSeconds = 0.006;

std::vector<float> make_click(double freq_hz, double level, int sample_rate) {
    const size_t n = std::max<size_t>(2, static_cast<size_t>(kClickSeconds * sample_rate));
    std::vector<float> tab(n);
    // The last eighth of the table ramps to exactly zero, which keeps the
    // truncation of the exponential tail inaudible.
    const size_t fade = std::max<size_t>(1, n / 8);
    for (size_t i = 0; i < n; ++i) {
        double env = std::exp(-static_cast<double>(i) / (kClickTauSeconds * sample_rate));
        if (i >= n - fade)
            env *= static_cast<double>(n - i) / static_cast<double>(fade);
        tab[i] = static_cast<float>(level * env *
                                    std::sin(2.0 * kPi * freq_hz * i / sample_rate));
    }
    return tab;
}

ma_device_config make_device_config(int sample_rate, int channels) {
    ma_device_config cfg = ma_device_config_init(ma_device_type_playback);
    cfg.playback.format = ma_format_f32;
    cfg.playback.channels = static_cast<ma_uint32>(channels);
    cfg.sampleRate = static_cast<ma_uint32>(sample_rate);
    // The same small period Player uses: about 10 ms of output latency, which is
    // what decides whether a metronome feels tight or mushy.
    cfg.periodSizeInFrames = 512;
    return cfg;
}

}  // namespace

Metronome::Metronome(int sample_rate, bool no_audio)
    : sr_(sample_rate < 1 ? kMetroSampleRate : sample_rate), no_audio_(no_audio) {
    build_clicks();
    reset_clock();
}

Metronome::~Metronome() {
    stop();
}

void Metronome::build_clicks() {
    click_accent_ = make_click(kAccentHz, kAccentLevel, sr_);
    click_plain_ = make_click(kPlainHz, kPlainLevel, sr_);
}

void Metronome::reset_clock() {
    frame_ = 0;
    next_beat_ = 0.0;  // the downbeat sounds immediately on start()
    beat_index_ = 0;
    tail_.clear();
    clicks_.store(0, std::memory_order_relaxed);
    last_beat_.store(-1, std::memory_order_relaxed);
}

void Metronome::set_bpm(int bpm) {
    bpm = std::max(kMinMetroBpm, std::min(kMaxMetroBpm, bpm));
    // The tempo that is asked for is the one a practice ladder climbs from, so
    // naming a tempo restarts the ladder there.
    base_bpm_.store(bpm, std::memory_order_relaxed);
    practice_rep_.store(1, std::memory_order_relaxed);
    if (bpm == bpm_.exchange(bpm))
        return;
    realign_.store(true, std::memory_order_relaxed);
}

int Metronome::bpm() const {
    return bpm_.load(std::memory_order_relaxed);
}

void Metronome::set_beats(int beats) {
    beats = std::max(kMinMetroBeats, std::min(kMaxMetroBeats, beats));
    // No realign: the beat grid is a spacing, and a measure length only decides
    // which click is accented.  The new count applies to the next beat.
    beats_.store(beats, std::memory_order_relaxed);
}

int Metronome::beats() const {
    return beats_.load(std::memory_order_relaxed);
}

double Metronome::beat_period_frames() const {
    return static_cast<double>(sr_) * 60.0 / static_cast<double>(bpm());
}

void Metronome::set_practice(bool on, int step_bpm, int max_bpm) {
    step_bpm_.store(std::max(1, step_bpm), std::memory_order_relaxed);
    cap_bpm_.store(std::max(kMinMetroBpm, std::min(kMaxMetroBpm, max_bpm)),
                   std::memory_order_relaxed);
    if (practice_.load(std::memory_order_relaxed) == on)
        return;
    // Turning the mode on or off takes the tempo the click is at as the one the
    // ladder starts from: a click that is already running does not jump when it
    // starts practising, and one that stops practising stays at the tempo it got to
    // rather than dropping back to where the run began.
    practice_.store(on, std::memory_order_relaxed);
    base_bpm_.store(bpm(), std::memory_order_relaxed);
    practice_rep_.store(1, std::memory_order_relaxed);
}

void Metronome::set_practice_ramp(int step_bpm) {
    step_bpm_.store(std::max(1, step_bpm), std::memory_order_relaxed);
    // Only the size of the steps changes, so the ladder is re-anchored on the tempo
    // it has already reached rather than left where it started: a step made bigger
    // or smaller mid-run keeps the click at the tempo it is at and walks from there,
    // rather than dropping back down a rung it has already climbed.
    if (!practice_.load(std::memory_order_relaxed))
        return;
    base_bpm_.store(bpm(), std::memory_order_relaxed);
    practice_rep_.store(1, std::memory_order_relaxed);
}

void Metronome::set_practice_cap(int max_bpm) {
    // Only where the ladder stops changes, so it is not re-anchored the way a new step
    // is: a run that has climbed to 140 keeps the bars it has, and the ceiling it is
    // now under is applied to the bar after the one playing.
    cap_bpm_.store(std::max(kMinMetroBpm, std::min(kMaxMetroBpm, max_bpm)),
                   std::memory_order_relaxed);
}

bool Metronome::practice_mode() const {
    return practice_.load(std::memory_order_relaxed);
}

int Metronome::practice_step_bpm() const {
    return step_bpm_.load(std::memory_order_relaxed);
}

int Metronome::practice_cap() const {
    return cap_bpm_.load(std::memory_order_relaxed);
}

int Metronome::base_bpm() const {
    return base_bpm_.load(std::memory_order_relaxed);
}

int Metronome::practice_rep() const {
    if (!practice_.load(std::memory_order_relaxed))
        return 0;
    return practice_rep_.load(std::memory_order_relaxed);
}

bool Metronome::start() {
    if (running_.load(std::memory_order_relaxed))
        return true;
    reset_clock();
    // A run starts at the tempo that was set, which is also where its practice
    // ladder starts: one that climbed on the run before does not carry over.
    if (practice_.load(std::memory_order_relaxed)) {
        bpm_.store(base_bpm_.load(std::memory_order_relaxed), std::memory_order_relaxed);
        practice_rep_.store(1, std::memory_order_relaxed);
    }
    if (!no_audio_ && !device_) {
        device_ = new ma_device();
        ma_device_config cfg = make_device_config(sr_, kMetroChannels);
        cfg.dataCallback = [](ma_device* dev, void* output, const void*, ma_uint32 frames) {
            static_cast<Metronome*>(dev->pUserData)->render(
                static_cast<float*>(output), frames);
        };
        cfg.pUserData = this;
        // The callback is handed frames and samples at sr_ - miniaudio resamples
        // to whatever the backend actually runs - which is why the click tables,
        // built from sr_, need no adjustment for the opened device.
        if (ma_device_init(nullptr, &cfg, device_) == MA_SUCCESS &&
            ma_device_start(device_) == MA_SUCCESS) {
            running_.store(true, std::memory_order_relaxed);
            realign_.store(false, std::memory_order_relaxed);
            return true;
        }
        ma_device_uninit(device_);
        delete device_;
        device_ = nullptr;
        std::fprintf(stderr, "Warning: could not open an audio output device "
                             "for the metronome.\n");
        return false;
    }
    // no_audio: the beat clock runs with no sound card, which is what the test
    // harnesses pump, and what lets the metronome work on a machine with no
    // output at all.
    running_.store(true, std::memory_order_relaxed);
    realign_.store(false, std::memory_order_relaxed);
    return true;
}

void Metronome::stop() {
    running_.store(false, std::memory_order_relaxed);
    if (device_) {
        // ma_device_uninit() stops the device and waits for the callback to
        // return, so nothing is counting frames after this point.
        ma_device_uninit(device_);
        delete device_;
        device_ = nullptr;
    }
    reset_clock();
    // The ladder is a property of the run, not of the settings: whatever tempo a
    // practice ramp climbed to, stopping leaves the tempo the run started at.
    bpm_.store(base_bpm_.load(std::memory_order_relaxed), std::memory_order_relaxed);
    practice_rep_.store(1, std::memory_order_relaxed);
}

bool Metronome::running() const {
    return running_.load(std::memory_order_relaxed);
}

unsigned int Metronome::render(float* out, unsigned int frames) {
    const int ch = kMetroChannels;
    std::memset(out, 0, sizeof(float) * static_cast<size_t>(frames) * ch);
    if (!frames)
        return 0;
    if (!running_.load(std::memory_order_relaxed))
        return frames;

    const int beats = std::max(kMinMetroBeats, beats_.load(std::memory_order_relaxed));
    int bpm = std::max(kMinMetroBpm, std::min(kMaxMetroBpm, bpm_.load(std::memory_order_relaxed)));
    double period = static_cast<double>(sr_) * 60.0 / static_cast<double>(bpm);
    const bool practice = practice_.load(std::memory_order_relaxed);
    // A tempo change is taken here rather than in set_bpm(), so the grid stays
    // something only this thread moves: the next click lands a full new period
    // from where the grid currently is.  That is what keeps a slider drag from
    // machine-gunning - a new, shorter period never makes a click arrive sooner
    // than one period after the last one.
    if (realign_.exchange(false, std::memory_order_relaxed))
        next_beat_ = static_cast<double>(frame_) + period;

    // A click is longer than the buffer it starts in (1234 frames against 512), so
    // most of them end in the buffer after the one they opened.  Cutting them at
    // the buffer edge would stop a sine mid-cycle, which is itself a click, so the
    // rest of it is carried here and written from the first frame of this buffer.
    // The shortest beat period (10584 frames at 250 BPM) is far longer than the
    // longest click, so a carried tail and a new click can never want the same
    // frame, and this never has to overlap anything.
    if (!tail_.empty()) {
        const size_t take = std::min(tail_.size(), static_cast<size_t>(frames));
        for (size_t i = 0; i < take; ++i) {
            float* s = out + i * ch;
            for (int c = 0; c < ch; ++c)
                s[c] += tail_[i];
        }
        tail_.erase(tail_.begin(), tail_.begin() + take);
    }

    const long long buf_end = frame_ + static_cast<long long>(frames);
    // The loop tests the ROUNDED beat frame against the end of this buffer, not the
    // fractional grid position: a beat that rounds onto the boundary frame sounds
    // in the next buffer, so it waits for it rather than being written halfway or
    // dropped.  That also keeps every beat this loop takes starting at or after
    // this buffer's first frame.
    for (long long at = std::llround(next_beat_); at < buf_end; at = std::llround(next_beat_)) {
        const std::vector<float>& click =
            beat_index_ == 0 ? click_accent_ : click_plain_;
        const long long first = std::max(at, frame_);
        const long long last = std::min(at + static_cast<long long>(click.size()), buf_end);
        for (long long f = first; f < last; ++f) {
            const float v = click[static_cast<size_t>(f - at)];
            float* s = out + static_cast<size_t>(f - frame_) * ch;
            for (int c = 0; c < ch; ++c)
                s[c] += v;
        }
        // Whatever is left over is the click's tail, and it starts on the frame
        // after the last one written here, which is this buffer's last frame: the
        // next buffer's first.
        tail_.assign(click.begin() + static_cast<long long>(last - at), click.end());
        clicks_.fetch_add(1, std::memory_order_relaxed);
        // Which beat in the bar this click was, taken before 'beat_index_' moves on below,
        // so 0 is the accented beat the UI paints green.
        last_beat_.store(beat_index_, std::memory_order_relaxed);
        // The next beat is one period of the bar this one is in away, so a bar of N
        // beats is N of those and its span does not shrink when the ladder steps up:
        // a new tempo starts at the next bar's downbeat rather than eating a quarter
        // of the bar it is reached in.  Adding the period before the bar wrap below
        // is what makes that true.
        next_beat_ += period;
        if (++beat_index_ >= beats) {
            beat_index_ = 0;
            // A bar has finished, which is one repetition of the practice ladder:
            // the bar after it plays `practice_step_bpm` higher.  The tempo moves
            // here, on the thread that owns the grid, and `period` with it - the
            // loop reads `period` again on the next beat, so every gap of the next
            // bar is measured at the new tempo.
            // The ladder climbs to its cap and stays there.  The cap is the tools
            // panel's "BPM practice cap" row and defaults to this class's own fastest tempo,
            // so it is the practice ramp of a song that decides how high the click
            // is asked to go.  A cap under the tempo the run started from is read as
            // the base itself: the click holds that tempo rather than being pulled
            // down below where it began.
            if (practice) {
                const int step = std::max(1, step_bpm_.load(std::memory_order_relaxed));
                const int base = base_bpm_.load(std::memory_order_relaxed);
                const int ceiling = std::max(base, cap_bpm_.load(std::memory_order_relaxed));
                const int rep = practice_rep_.fetch_add(1, std::memory_order_relaxed);
                const int rung = std::min(ceiling, base + step * rep);
                if (rung != bpm) {
                    bpm = rung;
                    bpm_.store(rung, std::memory_order_relaxed);
                    period = static_cast<double>(sr_) * 60.0 / static_cast<double>(rung);
                }
            }
        }
        // The grid advances by the period instead of being re-derived from the
        // beat number, but it advances as a fractional frame count: 130 BPM is
        // 20353.846 frames, and rounding each beat off the running grid leaves
        // the rounding error where it came in rather than letting it add up.
    }

    frame_ = buf_end;
    return frames;
}
