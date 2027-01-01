// SPDX-License-Identifier: GPL-2.0-or-later
// SPDX-FileCopyrightText: 2026 Ivan Arsic
#pragma once

#include <map>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "metronome.h"  // the metronome's ranges, which are written down once there

// Per-file speed/pitch memory, kept in the settings file:
// ~/.config/zvuk/settings.json, or %APPDATA%\zvuk\settings.json on Windows
// ($XDG_CONFIG_HOME and %APPDATA% are honoured when set; the folder name comes
// from appinfo.h).
//
//   * save_speed / save_pitch are two global toggles. A toggle decides both
//     whether a value is recorded when speed/pitch changes and whether a stored
//     value is applied when the file is opened. Turning one off therefore makes
//     that dimension "always start fresh" again, while the stored numbers stay
//     in the file for when it is turned back on.
//   * entries are keyed by the file *name* only: the same basename in another
//     directory shares its stored speed/pitch.
//   * last_dir remembers the folder of the last file opened, so the "Load"
//     picker already starts where the previous file was.
//   * speed_step_pct is how many percentage points one '+' or '-' press moves;
//     practice_step_pct / practice_max_pct are the practice mode's ramp and its
//     ceiling.  Practice speeds themselves are transient and never stored: the
//     entries keep only what the last manual speed of a file was.
//   * skip_step_sec is how many whole seconds the left/right arrows move the
//     playhead.
//   * metro_bpm / metro_cap_bpm / metro_beats are what the tools panel's metronome
//     last ran at: its tempo, the tempo its practice ladder stops climbing at, and
//     its meter.  Only those three are kept: whether the click is running, and
//     whether it is practising, are states of the window and are never stored.
//   * remember_window decides whether the window position and size are kept
//     across runs; window holds what was last kept.
class Settings {
public:
    struct Entry {
        bool has_speed = false;
        double speed = 1.0;
        bool has_pitch = false;
        double pitch = 0.0;
    };

    // Where the window last was and how big it was.  `has_position` is false
    // until a position has actually been seen, which is when the window should
    // open centered instead.
    struct Window {
        int x = 0;
        int y = 0;
        int width = 0;
        int height = 0;
        bool has_position = false;
    };

    Settings() : path_(default_path()) {}
    explicit Settings(std::string path) : path_(std::move(path)) {}

    // The ranges the numeric settings live in.  Values read from a settings file
    // -- hand-edited, or written by another build -- are clamped back into these,
    // so every getter can be trusted by the UI and the player.  The skip step is
    // capped at a minute: past that the arrows are a jump around a long file
    // rather than a way of walking through one.
    //
    // The metronome's numbers are the exception: their bounds belong to the
    // metronome rather than to the store, so they come from src/metronome.h and
    // are not repeated here.  The metronome, this store and the tools panel all
    // clamp to the same pair of numbers.
    static constexpr int kDefaultSpeedStepPct = 3;
    static constexpr int kMinSpeedStepPct = 1, kMaxSpeedStepPct = 10;
    static constexpr int kDefaultPracticeStepPct = 1;
    static constexpr int kMinPracticeStepPct = 1, kMaxPracticeStepPct = 5;
    static constexpr int kDefaultPracticeMaxPct = 100;
    static constexpr int kMinPracticeMaxPct = 50, kMaxPracticeMaxPct = 150;
    static constexpr int kDefaultSkipStepSec = 1;
    static constexpr int kMinSkipStepSec = 1, kMaxSkipStepSec = 60;

    // ~/.config/<app>/settings.json, or $XDG_CONFIG_HOME/<app>/settings.json.
    static std::string default_path();

    // The lookup key for an audio file: its name, without any directory part.
    static std::string key_for(const std::string& file_path);

    // Reads path_ if it exists. Returns false when there is nothing stored yet
    // or the file cannot be read/parsed; the store is empty in both cases.
    bool load();

    // Writes the whole store to path_, creating the folder and replacing the
    // file atomically. Returns false on failure.
    bool save();

    const std::string& path() const { return path_; }

    // Copies the stored speed/pitch for `key` into `out`. False if unrecorded.
    bool find(const std::string& key, Entry& out) const;

    // Each setter records the value and writes the file.
    void set_speed(const std::string& key, double value);
    void set_pitch(const std::string& key, double value);
    void clear_speed(const std::string& key);
    void clear_pitch(const std::string& key);

    // Forgets every stored speed and pitch.  The toggles, last_dir and the
    // window settings are kept: this clears the per-file memory only.
    void reset_all();

    bool save_speed() const;
    bool save_pitch() const;
    void set_save_speed(bool on);   // records then writes
    void set_save_pitch(bool on);

    // Directory the "Load" file picker starts in, remembered across runs.  Empty
    // when no file has been opened yet: the picker tool then picks its own
    // starting directory.
    std::string last_dir() const;
    void set_last_dir(std::string dir);   // records then writes

    // Whether the window position and size are remembered across runs.  Only
    // the toggling itself is recorded; "Reset all" leaves it alone, because it
    // clears the stored *speeds and pitches*, not the app's own settings.
    bool remember_window() const;
    void set_remember_window(bool on);   // records then writes

    // The remembered window geometry, and the setter that records it.  Writes
    // only when something actually changed, so dragging a window does not
    // rewrite the file on every event.
    Window window() const;
    void set_window(int x, int y, int width, int height, bool has_position);

    // How many percentage points one '+' or '-' press moves the speed, the
    // practice mode's ramp (points gained per loop repetition) and its ceiling,
    // and the whole seconds one left/right arrow press skips.
    // Each setter clamps to the matching kMin/kMax pair, records, and writes.
    int speed_step_pct() const;
    void set_speed_step_pct(int pct);   // records then writes
    int practice_step_pct() const;
    void set_practice_step_pct(int pct);
    int practice_max_pct() const;
    void set_practice_max_pct(int pct);
    // Whole seconds one left/right arrow press moves the playhead.
    int skip_step_sec() const;
    void set_skip_step_sec(int seconds);   // records then writes

    // The metronome's tempo, practice ceiling and meter, as the tools panel left
    // them.  Their bounds belong to the metronome rather than to this store, so they
    // are the kMinMetroBpm / kMaxMetroBpm and kMinMetroBeats / kMaxMetroBeats of
    // src/metronome.h; the setters clamp to them before recording.
    int metro_bpm() const;
    void set_metro_bpm(int bpm);   // records then writes
    // The tempo the metronome's practice ladder stops climbing at.  Its default is
    // the metronome's own fastest tempo, so a file written before this row existed
    // practises exactly as it did then.
    int metro_cap_bpm() const;
    void set_metro_cap_bpm(int bpm);   // records then writes
    int metro_beats() const;
    void set_metro_beats(int beats);   // records then writes

    size_t file_count() const;

    // Stored entries, name order: for the settings panel.
    std::vector<std::pair<std::string, Entry>> entries() const;

private:
    std::string path_;
    bool save_speed_ = false;
    bool save_pitch_ = true;
    std::string last_dir_;
    bool remember_window_ = false;
    Window window_;
    int speed_step_pct_ = kDefaultSpeedStepPct;
    int practice_step_pct_ = kDefaultPracticeStepPct;
    int practice_max_pct_ = kDefaultPracticeMaxPct;
    int skip_step_sec_ = kDefaultSkipStepSec;
    int metro_bpm_ = kDefaultMetroBpm;
    int metro_cap_bpm_ = kDefaultMetroCapBpm;
    int metro_beats_ = kDefaultMetroBeats;
    std::map<std::string, Entry> files_;
    mutable std::mutex mtx_;
};

