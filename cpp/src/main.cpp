// SPDX-License-Identifier: GPL-2.0-or-later
// SPDX-FileCopyrightText: 2026 Ivan Arsic
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "decoder.h"
#include "filepicker.h"
#include "metronome.h"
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
    bool open_dialog = false;    // hidden testing flag: --open-dialog
    bool show_tools = false;     // hidden testing flag: --show-tools
    int help_scroll = 0;         // hidden testing flag: --help-scroll <rows>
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
        } else if (args[i] == "--open-dialog") {
            open_dialog = true;
        } else if (args[i] == "--show-tools") {
            show_tools = true;
        } else if (args[i] == "--help-scroll" && i + 1 < args.size()) {
            help_scroll = std::atoi(args[++i].c_str());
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
        // Opening an empty window is what running the executable alone does: the
        // "Load" button fills it in.
    }

    // Per-file speed/pitch memory, and the directory the "Load" button starts a
    // search in. The store lives in ~/.config/zvuk/settings.json;
    // --settings-path redirects it, which is what the test harnesses use.
    Settings settings(settings_path.empty() ? Settings::default_path()
                                            : settings_path);
    settings.load();

    // What the player points at: the decoded file, then the player built from it.
    // Player holds a reference to the AudioData, so the two are always freed
    // together, and always in that order: player first.
    std::optional<AudioData> audio;
    std::unique_ptr<Player> player;

    // Reads a file and shows it, at startup and again for every file the "Load"
    // button picks.  Returns the player to show, or nullptr with `error` filled;
    // the UI keeps the old file in that case.
    auto open_file = [&](const std::string& file, std::string& error) -> Player* {
        AudioData decoded;
        try {
            decoded = load_audio(file);
        } catch (const std::exception& ex) {
            error = ex.what();
            return nullptr;
        }

        player.reset();
        audio = std::move(decoded);
        try {
            player = std::make_unique<Player>(*audio, no_audio);
        } catch (const std::exception& ex) {
            error = ex.what();
            player.reset();
            audio.reset();
            return nullptr;
        }

        std::fprintf(stderr, "loaded: %d Hz, %d channel%s, %.2f s\n",
                     audio->sample_rate, audio->channels,
                     audio->channels == 1 ? "" : "s", player->duration());

        // Remember what this file had stored, but only for the dimensions whose
        // toggle is on: with "save speed" off, speed always starts at 1.00x.
        const std::string key = Settings::key_for(file);
        player->attach_settings(&settings, key);
        Settings::Entry entry;
        settings.find(key, entry);
        if (settings.save_speed() && entry.has_speed)
            player->set_speed(entry.speed);
        if (settings.save_pitch() && entry.has_pitch)
            player->set_pitch(entry.pitch);

        error.clear();
        return player.get();
    };

    if (!path.empty()) {
        std::string error;
        Player* opened = open_file(path, error);
        if (!opened) {
            std::fprintf(stderr, "Error: %s\n", error.c_str());
            return 1;
        }
        settings.set_last_dir(directory_of(path));
    }

    // A metronome with no file, no sample and no link to the player: it opens its
    // own output device when it starts and releases it when it stops, so it outlives
    // every file the "Load" button brings in.  The UI hands the sound card from one
    // to the other; --no-audio keeps this one silent for the test harnesses.
    Metronome metronome(kMetroSampleRate, no_audio);

    try {
        std::unique_ptr<Ui> ui;
        if (player)
            ui = std::make_unique<Ui>(*player, settings, path);
        else
            ui = std::make_unique<Ui>(settings, "no file");
        ui->set_loader(open_file);
        ui->set_metronome(&metronome);
        if (open_dialog)
            ui->request_open_file();  // what the "Load" button does
        if (show_tools)
            ui->set_tools_visible(true);  // the band Tab opens, opened without a key press
        if (help_scroll > 0)
            ui->set_help_scroll(help_scroll);  // the shortcut table, scrolled down N rows
        return ui->run(autoexit, dump_path, dump_help, dump_settings);
    } catch (const std::exception& ex) {
        std::fprintf(stderr, "Error: %s\n", ex.what());
        return 1;
    }
}
