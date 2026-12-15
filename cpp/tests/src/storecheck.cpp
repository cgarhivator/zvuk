// SPDX-License-Identifier: GPL-2.0-or-later
// SPDX-FileCopyrightText: 2026 Ivan Arsic
// Store-format probe used by tests/storecheck.sh: it writes the fixture below
// with the C++ writer and prints, in a canonical diffable form, what the C++
// reader sees in a store file.  The two sides must agree.
//
//   storecheck write <path>       write the fixed fixture
//   storecheck write_empty <path> write the defaults: no entries, no last_dir
//   storecheck read  <path>       print any store in a canonical, diffable form
//
// Canonical form (values to 6 decimals, missing values as '-'):
//   save_speed 1
//   save_pitch 0
//   last_dir /tmp/zvuk tests/dir "q"\b
//   remember_window 1
//   window 240 180 1440 810 1
//   count 3
//   entry test.wav 1.120000 2.000000
//   entry plain.wav - -1.500000

#include <cstdio>
#include <string>

#include "settings.h"

static void dump(const Settings& s) {
    printf("save_speed %d\n", s.save_speed() ? 1 : 0);
    printf("save_pitch %d\n", s.save_pitch() ? 1 : 0);
    // A path with a space, a quote and a backslash: the escape round trip.
    std::string dir = s.last_dir();
    printf("last_dir %s\n", dir.empty() ? "-" : dir.c_str());
    printf("remember_window %d\n", s.remember_window() ? 1 : 0);
    // Nothing kept yet reads as '-', which is what a store written before this
    // setting existed must look like.
    const Settings::Window g = s.window();
    if (g.width == 0 && g.height == 0 && !g.has_position)
        printf("window -\n");
    else
        printf("window %d %d %d %d %d\n", g.x, g.y, g.width, g.height,
               g.has_position ? 1 : 0);
    auto all = s.entries();
    printf("count %zu\n", all.size());
    for (const auto& kv : all) {
        const Settings::Entry& e = kv.second;
        char speed[32] = "-", pitch[32] = "-";
        if (e.has_speed)
            snprintf(speed, sizeof speed, "%.6f", e.speed);
        if (e.has_pitch)
            snprintf(pitch, sizeof pitch, "%.6f", e.pitch);
        printf("entry %s %s %s\n", kv.first.c_str(), speed, pitch);
    }
}

int main(int argc, char** argv) {
    if (argc < 3) {
        fprintf(stderr, "usage: storecheck write|write_empty|read <path>\n");
        return 2;
    }
    std::string mode = argv[1], path = argv[2];

    if (mode == "write_empty") {
        // Defaults only: no stored file, no remembered directory.
        Settings s(path);
        return s.save() ? 0 : 1;
    }

    if (mode == "write") {
        Settings s(path);
        s.set_save_speed(true);
        s.set_save_pitch(false);
        s.set_last_dir("/tmp/zvuk tests/dir \"q\"\\b//");   // trailing slashes dropped
        s.set_remember_window(true);
        s.set_window(240, 180, 1440, 810, true);
        s.set_speed("test.wav", 1.12);
        s.set_pitch("test.wav", 2.0);
        s.set_speed("song.mp3", 0.97);
        s.set_pitch("song.mp3", -1.5);
        s.set_pitch("plain.wav", -1.5);   // pitch only, no speed
        return s.save() ? 0 : 1;
    }

    Settings s(path);
    if (!s.load()) {
        fprintf(stderr, "storecheck: %s not readable\n", path.c_str());
        return 1;
    }
    dump(s);
    return 0;
}
