// SPDX-License-Identifier: GPL-2.0-or-later
// SPDX-FileCopyrightText: 2026 Ivan Arsic
#pragma once

#include <map>
#include <mutex>
#include <string>
#include <utility>
#include <vector>


// Per-file speed/pitch memory, kept in ~/.config/zvuk/settings.json (folder name
// from appinfo.h; $XDG_CONFIG_HOME is honoured when set).
//
//   * save_speed / save_pitch are two global toggles. A toggle decides both
//     whether a value is recorded when speed/pitch changes and whether a stored
//     value is applied when the file is opened. Turning one off therefore makes
//     that dimension "always start fresh" again, while the stored numbers stay
//     in the file for when it is turned back on.
//   * entries are keyed by the file *name* only: the same basename in another
//     directory shares its stored speed/pitch.
class Settings {
public:
    struct Entry {
        bool has_speed = false;
        double speed = 1.0;
        bool has_pitch = false;
        double pitch = 0.0;
    };

    Settings() : path_(default_path()) {}
    explicit Settings(std::string path) : path_(std::move(path)) {}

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

    // Forgets every stored speed and pitch. The two toggles are kept.
    void reset_all();

    bool save_speed() const;
    bool save_pitch() const;
    void set_save_speed(bool on);   // records then writes
    void set_save_pitch(bool on);

    size_t file_count() const;

    // Stored entries, name order: for the settings panel.
    std::vector<std::pair<std::string, Entry>> entries() const;

private:
    std::string path_;
    bool save_speed_ = false;
    bool save_pitch_ = true;
    std::map<std::string, Entry> files_;
    mutable std::mutex mtx_;
};

