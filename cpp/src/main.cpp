// SPDX-License-Identifier: GPL-2.0-or-later
// SPDX-FileCopyrightText: 2026 Ivan Arsic
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <string>
#include <vector>

#include "decoder.h"
#include "player.h"
#include "settings.h"
#include "ui.h"

namespace {

std::string default_audio_path() {
    // Files to open when the command line gives none.
    const char* candidates[] = {
        "sample.mp3",
        "audio.mp3",
        "test.mp3",
        "sample.wav",
        "audio.wav",
        "test.wav",
    };
    for (const char* c : candidates) {
        std::ifstream f(c);
        if (f.good())
            return c;
    }
    return {};
}

}  // namespace

int main(int argc, char** argv) {
    std::string path;
    std::string dump_path;   // hidden testing flag: --dump-frame <path.bmp>
    bool dump_help = false;  // hidden testing flag: --dump-help <path.bmp>
    bool dump_settings = false;  // hidden testing flag: --dump-settings <path.bmp>
    std::string settings_path;   // hidden testing flag: --settings-path <path>
    bool no_audio = false;
    double autoexit = 0.0;  // hidden testing flag: --autoexit <seconds>

    std::vector<std::string> args(argv + 1, argv + argc);
    for (size_t i = 0; i < args.size(); ++i) {
        if (args[i] == "--no-audio") {
            no_audio = true;
        } else if (args[i] == "--autoexit" && i + 1 < args.size()) {
            autoexit = std::atof(args[++i].c_str());
        } else if (args[i] == "--dump-frame" && i + 1 < args.size()) {
            dump_path = args[++i];
        } else if (args[i] == "--dump-help" && i + 1 < args.size()) {
            dump_path = args[++i];
            dump_help = true;
        } else if (args[i] == "--dump-settings" && i + 1 < args.size()) {
            dump_path = args[++i];
            dump_settings = true;
        } else if (args[i] == "--settings-path" && i + 1 < args.size()) {
            settings_path = args[++i];
        } else if (path.empty()) {
            path = args[i];
        }
    }

    if (path.empty())
        path = default_audio_path();
    if (path.empty()) {
        std::fprintf(stderr,
                     "Usage: %s <audio file> [--no-audio] [--autoexit <s>]\n",
                     argv[0]);
        std::fprintf(stderr,
                     "No audio file given and no default found "
                     "(sample.mp3 / audio.mp3 / test.mp3 / *.wav).\n");
        return 1;
    }

    AudioData audio;
    try {
        audio = load_audio(path);
    } catch (const std::exception& ex) {
        std::fprintf(stderr, "Error: %s\n", ex.what());
        return 1;
    }

    try {
        Player player(audio, no_audio);

        std::fprintf(stderr, "loaded: %d Hz, %d channel%s, %.2f s\n", audio.sample_rate,
                     audio.channels, audio.channels == 1 ? "" : "s", player.duration());

        // Per-file speed/pitch memory. The store lives in
        // ~/.config/zvuk/settings.json; --settings-path redirects it, which is
        // what the test harnesses use.
        Settings settings(settings_path.empty() ? Settings::default_path()
                                                : settings_path);
        settings.load();
        const std::string key = Settings::key_for(path);
        player.attach_settings(&settings, key);

        // Apply what is stored for this file, but only for the dimensions whose
        // toggle is on: with "save speed" off, speed always starts at 1.00x.
        Settings::Entry entry;
        settings.find(key, entry);
        if (settings.save_speed() && entry.has_speed)
            player.set_speed(entry.speed);
        if (settings.save_pitch() && entry.has_pitch)
            player.set_pitch(entry.pitch);

        Ui ui(player, settings, path);
        return ui.run(autoexit, dump_path, dump_help, dump_settings);
    } catch (const std::exception& ex) {
        std::fprintf(stderr, "Error: %s\n", ex.what());
        return 1;
    }
}
