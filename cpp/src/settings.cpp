// SPDX-License-Identifier: GPL-2.0-or-later
// SPDX-FileCopyrightText: 2026 Ivan Arsic
#include "settings.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>

#include "appinfo.h"

namespace {

// ---------------------------------------------------------------------------
// Minimal JSON reader/writer: the store only ever holds booleans, numbers and
// objects of this shape, so there is no JSON dependency to pull in.
// ---------------------------------------------------------------------------

struct Value {
    enum Kind { kNull, kBool, kNumber, kString, kObject } kind = kNull;
    bool boolean = false;
    double number = 0.0;
    std::string text;
    std::vector<std::pair<std::string, Value>> members;

    const Value* member(const std::string& name) const {
        if (kind != kObject)
            return nullptr;
        for (const auto& kv : members)
            if (kv.first == name)
                return &kv.second;
        return nullptr;
    }
};

void append_utf8(std::string& out, unsigned cp) {
    if (cp < 0x80) {
        out += static_cast<char>(cp);
    } else if (cp < 0x800) {
        out += static_cast<char>(0xC0 | (cp >> 6));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    } else if (cp < 0x10000) {
        out += static_cast<char>(0xE0 | (cp >> 12));
        out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    } else {
        out += static_cast<char>(0xF0 | (cp >> 18));
        out += static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
        out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    }
}

struct Parser {
    const char* p = nullptr;
    const char* end = nullptr;
    bool ok = true;

    void skip_ws() {
        while (p < end && (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r'))
            ++p;
    }

    bool consume(char c) {
        skip_ws();
        if (p >= end || *p != c) {
            ok = false;
            return false;
        }
        ++p;
        return true;
    }

    bool literal(const char* word) {
        size_t n = std::strlen(word);
        if (static_cast<size_t>(end - p) < n || std::strncmp(p, word, n) != 0) {
            ok = false;
            return false;
        }
        p += n;
        return true;
    }

    int hex4() {
        int v = 0;
        for (int i = 0; i < 4 && p < end; ++i) {
            char c = *p++;
            int d;
            if (c >= '0' && c <= '9')
                d = c - '0';
            else if (c >= 'a' && c <= 'f')
                d = c - 'a' + 10;
            else if (c >= 'A' && c <= 'F')
                d = c - 'A' + 10;
            else {
                ok = false;
                return -1;
            }
            v = v * 16 + d;
        }
        return v;
    }

    Value string() {
        Value v;
        v.kind = Value::kString;
        if (!consume('"'))
            return v;
        while (p < end) {
            char c = *p++;
            if (c == '"')
                return v;
            if (c != '\\') {
                v.text += c;
                continue;
            }
            if (p >= end)
                break;
            char e = *p++;
            switch (e) {
                case '"': v.text += '"'; break;
                case '\\': v.text += '\\'; break;
                case '/': v.text += '/'; break;
                case 'b': v.text += '\b'; break;
                case 'f': v.text += '\f'; break;
                case 'n': v.text += '\n'; break;
                case 'r': v.text += '\r'; break;
                case 't': v.text += '\t'; break;
                case 'u': {
                    int cp = hex4();
                    if (cp < 0)
                        return v;
                    if (cp >= 0xD800 && cp <= 0xDBFF && end - p >= 6 && p[0] == '\\' && p[1] == 'u') {
                        p += 2;
                        int lo = hex4();
                        if (lo >= 0xDC00 && lo <= 0xDFFF)
                            cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                    }
                    if (cp >= 0)
                        append_utf8(v.text, static_cast<unsigned>(cp));
                    break;
                }
                default: v.text += e; break;
            }
        }
        ok = false;
        v.kind = Value::kNull;
        return v;
    }

    Value number() {
        Value v;
        const char* start = p;
        if (p < end && (*p == '-' || *p == '+'))
            ++p;
        while (p < end && (std::isdigit(static_cast<unsigned char>(*p)) || *p == '.' || *p == 'e' ||
                           *p == 'E' || *p == '-' || *p == '+'))
            ++p;
        if (p == start) {
            ok = false;
            return v;
        }
        try {
            v.kind = Value::kNumber;
            v.number = std::stod(std::string(start, p));
        } catch (...) {
            ok = false;
        }
        return v;
    }

    Value object() {
        Value v;
        v.kind = Value::kObject;
        if (!consume('{'))
            return v;
        skip_ws();
        if (p < end && *p == '}') {
            ++p;
            return v;
        }
        while (ok) {
            Value key = string();
            if (!ok || key.kind != Value::kString)
                break;
            if (!consume(':'))
                break;
            Value val = parse();
            if (!ok)
                break;
            v.members.emplace_back(key.text, std::move(val));
            skip_ws();
            if (p < end && *p == ',') {
                ++p;
                continue;
            }
            if (p < end && *p == '}') {
                ++p;
                return v;
            }
            ok = false;
            break;
        }
        ok = false;
        v.kind = Value::kNull;
        return v;
    }

    Value parse() {
        skip_ws();
        if (p >= end) {
            ok = false;
            return Value();
        }
        switch (*p) {
            case '{': return object();
            case '"': return string();
            case 't': {
                Value v;
                if (literal("true")) {
                    v.kind = Value::kBool;
                    v.boolean = true;
                }
                return v;
            }
            case 'f': {
                Value v;
                if (literal("false")) {
                    v.kind = Value::kBool;
                    v.boolean = false;
                }
                return v;
            }
            case 'n': {
                Value v;
                literal("null");
                return v;
            }
            default: return number();
        }
    }
};

std::string json_escape(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (char c : s) {
        if (c == '"' || c == '\\') {
            out += '\\';
            out += c;
        } else if (static_cast<unsigned char>(c) < 0x20) {
            char buf[8];
            std::snprintf(buf, sizeof(buf), "\\u%04x", c);
            out += buf;
        } else {
            out += c;
        }
    }
    return out;
}

std::string number_text(double v) {
    char buf[64];
    std::snprintf(buf, sizeof(buf), "%.10g", v);
    return buf;
}

// One optional whole-number field of the top-level object, rounded and kept
// inside `lo..hi`.  A hand-written 3.7 becomes 4; a string, a null, or an absurd
// number leaves the setting at the default it started with.
int read_number(const Value& root, const char* name, int lo, int hi, int fallback) {
    const Value* v = root.member(name);
    if (!v || v->kind != Value::kNumber || v->number <= -1e9 || v->number >= 1e9)
        return fallback;
    return std::max(lo, std::min(hi, static_cast<int>(std::lround(v->number))));
}

}  // namespace

std::string Settings::default_path() {
    std::string dir;
#ifdef _WIN32
    // Windows' per-user configuration folder: %APPDATA%, which is
    // C:\Users\<name>\AppData\Roaming.  Forward slashes are what the rest of the
    // program uses and the Windows file APIs accept them.
    if (const char* appdata = std::getenv("APPDATA"); appdata && *appdata) {
        dir = appdata;
    } else {
        return {};  // nowhere to put it: settings stay in memory only
    }
#else
    if (const char* xdg = std::getenv("XDG_CONFIG_HOME"); xdg && *xdg) {
        dir = xdg;
    } else if (const char* home = std::getenv("HOME"); home && *home) {
        dir = std::string(home) + "/.config";
    } else {
        return {};  // nowhere to put it: settings stay in memory only
    }
#endif
    dir += "/" + app_slug();
    return dir + "/settings.json";
}

std::string Settings::key_for(const std::string& file_path) {
    std::string s = file_path;
    while (s.size() > 1 && s.back() == '/')
        s.pop_back();
    const size_t slash = s.find_last_of('/');
    return slash == std::string::npos ? s : s.substr(slash + 1);
}

bool Settings::load() {
    std::lock_guard<std::mutex> lock(mtx_);
    files_.clear();
    last_dir_.clear();
    remember_window_ = false;
    window_ = Window{};
    speed_step_pct_ = kDefaultSpeedStepPct;
    practice_step_pct_ = kDefaultPracticeStepPct;
    practice_max_pct_ = kDefaultPracticeMaxPct;
    skip_step_sec_ = kDefaultSkipStepSec;
    metro_bpm_ = kDefaultMetroBpm;
    metro_cap_bpm_ = kDefaultMetroCapBpm;
    metro_beats_ = kDefaultMetroBeats;
    if (path_.empty())
        return false;

    std::ifstream in(path_, std::ios::binary);
    if (!in)
        return false;
    std::ostringstream buf;
    buf << in.rdbuf();
    const std::string text = buf.str();

    Parser parser;
    parser.p = text.data();
    parser.end = text.data() + text.size();
    Value root = parser.parse();
    if (!parser.ok || root.kind != Value::kObject) {
        std::fprintf(stderr, "Ignoring unreadable settings file %s\n", path_.c_str());
        return false;
    }

    if (const Value* v = root.member("save_speed"))
        if (v->kind == Value::kBool)
            save_speed_ = v->boolean;
    if (const Value* v = root.member("save_pitch"))
        if (v->kind == Value::kBool)
            save_pitch_ = v->boolean;
    if (const Value* v = root.member("last_dir"))
        if (v->kind == Value::kString)
            last_dir_ = v->text;
    if (const Value* v = root.member("remember_window"))
        if (v->kind == Value::kBool)
            remember_window_ = v->boolean;
    // Every field is optional and a damaged block only leaves the geometry
    // unset: the window then opens where this run would have opened it anyway.
    if (const Value* box = root.member("window"); box && box->kind == Value::kObject) {
        auto number = [box](const char* name, int& dst) {
            if (const Value* v = box->member(name))
                if (v->kind == Value::kNumber && v->number > -1e9 && v->number < 1e9)
                    dst = static_cast<int>(v->number);
        };
        number("x", window_.x);
        number("y", window_.y);
        number("width", window_.width);
        number("height", window_.height);
        if (const Value* v = box->member("has_position"))
            if (v->kind == Value::kBool)
                window_.has_position = v->boolean;
    }

    // The numeric settings, each clamped into its own range.  Practice mode
    // itself is not stored: its ladder and repetition count only make sense next
    // to in/out points that a finished run no longer has.
    speed_step_pct_ = read_number(root, "speed_step_pct", kMinSpeedStepPct,
                                  kMaxSpeedStepPct, kDefaultSpeedStepPct);
    practice_step_pct_ = read_number(root, "practice_step_pct", kMinPracticeStepPct,
                                     kMaxPracticeStepPct, kDefaultPracticeStepPct);
    practice_max_pct_ = read_number(root, "practice_max_pct", kMinPracticeMaxPct,
                                    kMaxPracticeMaxPct, kDefaultPracticeMaxPct);
    skip_step_sec_ = read_number(root, "skip_step_sec", kMinSkipStepSec,
                                 kMaxSkipStepSec, kDefaultSkipStepSec);
    // The metronome's bounds come from the metronome itself, so a settings file
    // that claims 300 BPM arrives as 250 rather than as something no click can do.
    metro_bpm_ = read_number(root, "metro_bpm", kMinMetroBpm, kMaxMetroBpm,
                             kDefaultMetroBpm);
    metro_cap_bpm_ = read_number(root, "metro_cap_bpm", kMinMetroBpm, kMaxMetroBpm,
                                 kDefaultMetroCapBpm);
    metro_beats_ = read_number(root, "metro_beats", kMinMetroBeats,
                               kMaxMetroBeats, kDefaultMetroBeats);

    if (const Value* files = root.member("files"); files && files->kind == Value::kObject) {
        for (const auto& kv : files->members) {
            if (kv.first.empty() || kv.second.kind != Value::kObject)
                continue;
            Entry e;
            if (const Value* v = kv.second.member("speed"))
                if (v->kind == Value::kNumber) {
                    e.has_speed = true;
                    e.speed = v->number;
                }
            if (const Value* v = kv.second.member("pitch"))
                if (v->kind == Value::kNumber) {
                    e.has_pitch = true;
                    e.pitch = v->number;
                }
            if (e.has_speed || e.has_pitch)
                files_[kv.first] = e;
        }
    }
    return true;
}

bool Settings::save() {
    std::lock_guard<std::mutex> lock(mtx_);
    if (path_.empty())
        return false;

    std::string out = "{\n";
    out += "  \"version\": 1,\n";
    out += std::string("  \"save_speed\": ") + (save_speed_ ? "true" : "false") + ",\n";
    out += std::string("  \"save_pitch\": ") + (save_pitch_ ? "true" : "false") + ",\n";
    // Omitted rather than written as "": an empty starting directory means "let
    // the picker decide", and it keeps the file tidy for hand-editing.
    if (!last_dir_.empty())
        out += "  \"last_dir\": \"" + json_escape(last_dir_) + "\",\n";
    out += std::string("  \"remember_window\": ") +
           (remember_window_ ? "true" : "false") + ",\n";
    // Always written: unlike last_dir or the window box, these have a default
    // rather than an "unset" state, and writing them keeps the file readable.
    out += "  \"speed_step_pct\": " + std::to_string(speed_step_pct_) + ",\n";
    out += "  \"practice_step_pct\": " + std::to_string(practice_step_pct_) + ",\n";
    out += "  \"practice_max_pct\": " + std::to_string(practice_max_pct_) + ",\n";
    out += "  \"skip_step_sec\": " + std::to_string(skip_step_sec_) + ",\n";
    out += "  \"metro_bpm\": " + std::to_string(metro_bpm_) + ",\n";
    out += "  \"metro_cap_bpm\": " + std::to_string(metro_cap_bpm_) + ",\n";
    out += "  \"metro_beats\": " + std::to_string(metro_beats_) + ",\n";
    // Same idea as last_dir: no geometry at all is left out rather than written
    // as a meaningless 0x0 box.
    if (window_.width > 0 && window_.height > 0) {
        out += "  \"window\": {\"x\": " + std::to_string(window_.x) +
               ", \"y\": " + std::to_string(window_.y) + ", \"width\": " +
               std::to_string(window_.width) + ", \"height\": " +
               std::to_string(window_.height) + ", \"has_position\": " +
               (window_.has_position ? "true" : "false") + "},\n";
    }
    out += "  \"files\": {";
    bool first = true;
    for (const auto& kv : files_) {
        out += first ? "\n" : ",\n";
        first = false;
        out += "    \"" + json_escape(kv.first) + "\": {";
        std::string fields;
        if (kv.second.has_speed)
            fields += "\"speed\": " + number_text(kv.second.speed);
        if (kv.second.has_pitch) {
            if (!fields.empty())
                fields += ", ";
            fields += "\"pitch\": " + number_text(kv.second.pitch);
        }
        out += fields + " }";
    }
    out += first ? "}\n" : "\n  }\n";
    out += "}\n";

    const std::filesystem::path target(path_);
    std::error_code ec;
    if (target.has_parent_path())
        std::filesystem::create_directories(target.parent_path(), ec);

    // Write next to the file and rename, so a crash mid-write cannot leave a
    // half-written store behind.  The staging name is built from the filename
    // component, not by appending to the whole path: path::native() is a
    // std::wstring on Windows, where "+ \".tmp\"" would not compile.
    const std::filesystem::path staging =
        target.parent_path() / (target.filename().generic_string() + ".tmp");
    {
        std::ofstream o(staging, std::ios::binary | std::ios::trunc);
        if (!o) {
            std::fprintf(stderr, "Could not write %s\n", staging.string().c_str());
            return false;
        }
        o << out;
        if (!o) {
            std::fprintf(stderr, "Could not write %s\n", staging.string().c_str());
            return false;
        }
    }
    std::filesystem::rename(staging, target, ec);
    if (ec) {
        std::fprintf(stderr, "Could not update %s: %s\n", path_.c_str(), ec.message().c_str());
        std::filesystem::remove(staging, ec);
        return false;
    }
    return true;
}

bool Settings::find(const std::string& key, Entry& out) const {
    std::lock_guard<std::mutex> lock(mtx_);
    auto it = files_.find(key);
    if (it == files_.end())
        return false;
    out = it->second;
    return true;
}

void Settings::set_speed(const std::string& key, double value) {
    if (key.empty())
        return;
    {
        std::lock_guard<std::mutex> lock(mtx_);
        Entry& e = files_[key];
        e.has_speed = true;
        e.speed = value;
    }
    save();
}

void Settings::set_pitch(const std::string& key, double value) {
    if (key.empty())
        return;
    {
        std::lock_guard<std::mutex> lock(mtx_);
        Entry& e = files_[key];
        e.has_pitch = true;
        e.pitch = value;
    }
    save();
}

void Settings::clear_speed(const std::string& key) {
    bool erase = false;
    {
        std::lock_guard<std::mutex> lock(mtx_);
        auto it = files_.find(key);
        if (it == files_.end())
            return;
        it->second.has_speed = false;
        erase = !it->second.has_pitch;
        if (erase)
            files_.erase(it);
    }
    save();
}

void Settings::clear_pitch(const std::string& key) {
    bool erase = false;
    {
        std::lock_guard<std::mutex> lock(mtx_);
        auto it = files_.find(key);
        if (it == files_.end())
            return;
        it->second.has_pitch = false;
        erase = !it->second.has_speed;
        if (erase)
            files_.erase(it);
    }
    save();
}

void Settings::reset_all() {
    {
        std::lock_guard<std::mutex> lock(mtx_);
        files_.clear();
    }
    save();
}

bool Settings::save_speed() const {
    std::lock_guard<std::mutex> lock(mtx_);
    return save_speed_;
}

bool Settings::save_pitch() const {
    std::lock_guard<std::mutex> lock(mtx_);
    return save_pitch_;
}

void Settings::set_save_speed(bool on) {
    {
        std::lock_guard<std::mutex> lock(mtx_);
        save_speed_ = on;
    }
    save();
}

void Settings::set_save_pitch(bool on) {
    {
        std::lock_guard<std::mutex> lock(mtx_);
        save_pitch_ = on;
    }
    save();
}

std::string Settings::last_dir() const {
    std::lock_guard<std::mutex> lock(mtx_);
    return last_dir_;
}

void Settings::set_last_dir(std::string dir) {
    // One shape for the stored value: no trailing slash.  Empty means "no
    // preference", which is stored by leaving the field out.
    while (dir.size() > 1 && dir.back() == '/')
        dir.pop_back();
    {
        std::lock_guard<std::mutex> lock(mtx_);
        if (dir == last_dir_)
            return;   // nothing changed: no rewrite
        last_dir_ = std::move(dir);
    }
    save();
}

bool Settings::remember_window() const {
    std::lock_guard<std::mutex> lock(mtx_);
    return remember_window_;
}

void Settings::set_remember_window(bool on) {
    {
        std::lock_guard<std::mutex> lock(mtx_);
        if (on == remember_window_)
            return;   // nothing changed: no rewrite
        remember_window_ = on;
    }
    save();
}

Settings::Window Settings::window() const {
    std::lock_guard<std::mutex> lock(mtx_);
    return window_;
}

void Settings::set_window(int x, int y, int width, int height, bool has_position) {
    {
        std::lock_guard<std::mutex> lock(mtx_);
        if (x == window_.x && y == window_.y && width == window_.width &&
            height == window_.height && has_position == window_.has_position)
            return;   // nothing changed: no rewrite
        window_ = Window{x, y, width, height, has_position};
    }
    save();
}

// The numeric settings.  Each clamps what it is given, so the UI can hand over
// whatever was typed and then read the value back; an unchanged value is not
// written again.
int Settings::speed_step_pct() const {
    std::lock_guard<std::mutex> lock(mtx_);
    return speed_step_pct_;
}

void Settings::set_speed_step_pct(int pct) {
    {
        std::lock_guard<std::mutex> lock(mtx_);
        pct = std::max(kMinSpeedStepPct, std::min(kMaxSpeedStepPct, pct));
        if (pct == speed_step_pct_)
            return;   // nothing changed: no rewrite
        speed_step_pct_ = pct;
    }
    save();
}

int Settings::practice_step_pct() const {
    std::lock_guard<std::mutex> lock(mtx_);
    return practice_step_pct_;
}

void Settings::set_practice_step_pct(int pct) {
    {
        std::lock_guard<std::mutex> lock(mtx_);
        pct = std::max(kMinPracticeStepPct, std::min(kMaxPracticeStepPct, pct));
        if (pct == practice_step_pct_)
            return;   // nothing changed: no rewrite
        practice_step_pct_ = pct;
    }
    save();
}

int Settings::practice_max_pct() const {
    std::lock_guard<std::mutex> lock(mtx_);
    return practice_max_pct_;
}

void Settings::set_practice_max_pct(int pct) {
    {
        std::lock_guard<std::mutex> lock(mtx_);
        pct = std::max(kMinPracticeMaxPct, std::min(kMaxPracticeMaxPct, pct));
        if (pct == practice_max_pct_)
            return;   // nothing changed: no rewrite
        practice_max_pct_ = pct;
    }
    save();
}

int Settings::skip_step_sec() const {
    std::lock_guard<std::mutex> lock(mtx_);
    return skip_step_sec_;
}

void Settings::set_skip_step_sec(int seconds) {
    {
        std::lock_guard<std::mutex> lock(mtx_);
        seconds = std::max(kMinSkipStepSec, std::min(kMaxSkipStepSec, seconds));
        if (seconds == skip_step_sec_)
            return;   // nothing changed: no rewrite
        skip_step_sec_ = seconds;
    }
    save();
}

int Settings::metro_bpm() const {
    std::lock_guard<std::mutex> lock(mtx_);
    return metro_bpm_;
}

// Clamped to the metronome's own 30..250: a tempo outside that is not a tempo the
// click can keep, and the panel's slider has no room for it either.
void Settings::set_metro_bpm(int bpm) {
    {
        std::lock_guard<std::mutex> lock(mtx_);
        bpm = std::max(kMinMetroBpm, std::min(kMaxMetroBpm, bpm));
        if (bpm == metro_bpm_)
            return;   // nothing changed: no rewrite
        metro_bpm_ = bpm;
    }
    save();
}

int Settings::metro_cap_bpm() const {
    std::lock_guard<std::mutex> lock(mtx_);
    return metro_cap_bpm_;
}

// Clamped to the same 30..250 as the tempo itself: the cap is a tempo the click could
// run at, even though it is only where a practice ladder is asked to stop.
void Settings::set_metro_cap_bpm(int bpm) {
    {
        std::lock_guard<std::mutex> lock(mtx_);
        bpm = std::max(kMinMetroBpm, std::min(kMaxMetroBpm, bpm));
        if (bpm == metro_cap_bpm_)
            return;   // nothing changed: no rewrite
        metro_cap_bpm_ = bpm;
    }
    save();
}

int Settings::metro_beats() const {
    std::lock_guard<std::mutex> lock(mtx_);
    return metro_beats_;
}

void Settings::set_metro_beats(int beats) {
    {
        std::lock_guard<std::mutex> lock(mtx_);
        beats = std::max(kMinMetroBeats, std::min(kMaxMetroBeats, beats));
        if (beats == metro_beats_)
            return;   // nothing changed: no rewrite
        metro_beats_ = beats;
    }
    save();
}

size_t Settings::file_count() const {
    std::lock_guard<std::mutex> lock(mtx_);
    return files_.size();
}

std::vector<std::pair<std::string, Settings::Entry>> Settings::entries() const {
    std::lock_guard<std::mutex> lock(mtx_);
    return {files_.begin(), files_.end()};
}

