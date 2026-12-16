// SPDX-License-Identifier: GPL-2.0-or-later
// SPDX-FileCopyrightText: 2026 Ivan Arsic
// Headless test for the per-file speed/pitch memory: the JSON store itself, the
// three percentage settings, the Player auto-save hooks, the save_speed /
// save_pitch gating, the remembered window geometry, and clicking the settings
// panel through the real SDL event path.
//
// Every Settings object here is pointed at a throwaway file under /tmp so the
// test never touches ~/.config/zvuk.
#include "decoder.h"
#include "player.h"
#include "settings.h"
#include "ui.h"

#include <SDL.h>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>
#include <unistd.h>
#include <vector>

static int failures = 0;

static void check(const char* what, bool ok) {
    if (!ok) ++failures;
    std::printf("  %-30s %s\n", what, ok ? "OK" : "FAIL");
}

static void check_num(const char* what, double got, double want) {
    bool ok = std::fabs(got - want) < 1e-9;
    if (!ok) ++failures;
    std::printf("  %-30s got %7.3f want %7.3f %s\n", what, got, want,
                ok ? "OK" : "FAIL");
}

static std::string tmp(const char* name) {
    std::string p = "/tmp/zvuk-settingstest-" + std::to_string(getpid()) + name;
    std::remove(p.c_str());
    std::remove((p + ".tmp").c_str());
    return p;
}

static void push_key(SDL_Keycode k) {
    SDL_Event d{};
    d.type = SDL_KEYDOWN;
    d.key.keysym.sym = k;
    SDL_PushEvent(&d);
    SDL_Event u{};
    u.type = SDL_KEYUP;
    u.key.keysym.sym = k;
    SDL_PushEvent(&u);
}

static void push_click(int x, int y) {
    SDL_Event d{};
    d.type = SDL_MOUSEBUTTONDOWN;
    d.button.button = SDL_BUTTON_LEFT;
    d.button.x = x;
    d.button.y = y;
    SDL_PushEvent(&d);
    SDL_Event u{};
    u.type = SDL_MOUSEBUTTONUP;
    u.button.button = SDL_BUTTON_LEFT;
    u.button.x = x;
    u.button.y = y;
    SDL_PushEvent(&u);
}

static SDL_Rect center_of(const SDL_Rect& r) {
    return {r.x + r.w / 2, r.y + r.h / 2, 1, 1};
}

// ---------------------------------------------------------------- the store
static void test_store() {
    std::printf("Settings store\n");

    check("key drops directories",
          Settings::key_for("tests/data/test.wav") == "test.wav" &&
          Settings::key_for("/a/b/dir/c.mp3") == "c.mp3" &&
          Settings::key_for("plain.ogg") == "plain.ogg");

    const std::string path = tmp("-store.json");
    {
        Settings s(path);
        check("defaults: pitch saved, speed not",
              !s.save_speed() && s.save_pitch());
        check("empty store loads", !s.load() && s.file_count() == 0);

        s.set_speed("test.wav", 1.09);
        s.set_pitch("test.wav", -2.0);
        s.set_speed("other.mp3", 0.5);
        s.set_save_speed(true);

        Settings::Entry e;
        check("speed recorded", s.find("test.wav", e) && e.has_speed &&
                              std::fabs(e.speed - 1.09) < 1e-9);
        check("pitch recorded", e.has_pitch && std::fabs(e.pitch + 2.0) < 1e-9);
        check("two files tracked", s.file_count() == 2);

        // Same basename in another directory is the same entry.
        check("basename is the key",
              s.find(Settings::key_for("/somewhere/else/test.wav"), e) &&
              std::fabs(e.speed - 1.09) < 1e-9);
    }

    {
        Settings s(path);
        check("reloads from disk", s.load());
        Settings::Entry e;
        check("speed survives a restart",
              s.find("test.wav", e) && std::fabs(e.speed - 1.09) < 1e-9 &&
              std::fabs(e.pitch + 2.0) < 1e-9);
        check("toggles survive a restart", s.save_speed() && s.save_pitch());

        s.clear_speed("test.wav");
        check("clear_speed keeps the pitch",
              s.find("test.wav", e) && !e.has_speed && e.has_pitch);
        s.clear_pitch("test.wav");
        check("cleared entry disappears", !s.find("test.wav", e));

        s.reset_all();
        check("reset_all empties the files", s.file_count() == 0);
        check("reset_all keeps the toggles", s.save_speed() && s.save_pitch());
    }

    {
        Settings s(path);
        check("reset_all is written to disk", s.load() && s.file_count() == 0);
    }

    {
        // A damaged settings file must not take the app down.
        std::ofstream bad(path);
        bad << "{ not json at all";
        Settings s(path);
        check("damaged file loads as empty", !s.load() && s.file_count() == 0);
        s.set_speed("test.wav", 2.0);
        check("damaged file is repaired", s.load() && s.file_count() == 1);
    }
}

// ------------------------------------------------- the percentage settings
static void test_percents() {
    std::printf("Percentage settings\n");

    const std::string path = tmp("-percent.json");
    {
        Settings s(path);
        check("defaults are 3 / 1 / 100",
              s.speed_step_pct() == 3 && s.practice_step_pct() == 1 &&
              s.practice_max_pct() == 100);
        check("an empty store keeps the defaults", !s.load() &&
               s.speed_step_pct() == 3 && s.practice_max_pct() == 100);

        s.set_speed_step_pct(7);
        s.set_practice_step_pct(4);
        s.set_practice_max_pct(140);
        check("setters hold their values",
              s.speed_step_pct() == 7 && s.practice_step_pct() == 4 &&
              s.practice_max_pct() == 140);

        // Out of range is clamped, both ways: the UI can hand over whatever was
        // typed and read the answer back.
        s.set_speed_step_pct(0);
        s.set_practice_step_pct(0);
        s.set_practice_max_pct(0);
        check("the low ends of the ranges",
              s.speed_step_pct() == 1 && s.practice_step_pct() == 1 &&
              s.practice_max_pct() == 50);
        s.set_speed_step_pct(999);
        s.set_practice_step_pct(999);
        s.set_practice_max_pct(999);
        check("the high ends of the ranges",
              s.speed_step_pct() == 10 && s.practice_step_pct() == 5 &&
              s.practice_max_pct() == 150);
    }

    {
        Settings s(path);
        check("the three settings reload from disk",
              s.load() && s.speed_step_pct() == 10 &&
              s.practice_step_pct() == 5 && s.practice_max_pct() == 150);
    }

    {
        // Written by hand: decimals round, out-of-range numbers clamp, and a
        // value that is not a number at all leaves the default in place.
        std::ofstream f(path);
        f << "{\"speed_step_pct\": 3.7, \"practice_step_pct\": 99,\n"
             " \"practice_max_pct\": \"one hundred and ten\"}\n";
        f.close();
        Settings s(path);
        check("a hand-written file loads", s.load());
        check("3.7 rounds to 4", s.speed_step_pct() == 4);
        check("99 clamps to 5", s.practice_step_pct() == 5);
        check("a word falls back to 100", s.practice_max_pct() == 100);

        s.save();
        Settings repaired(path);
        check("a repaired file is written back",
              repaired.load() && repaired.speed_step_pct() == 4 &&
              repaired.practice_step_pct() == 5 &&
              repaired.practice_max_pct() == 100);
    }

    {
        // A settings file from a build that had none of these keys.
        std::ofstream f(path);
        f << "{\"version\": 1, \"save_speed\": true, \"files\": {}}\n";
        f.close();
        Settings s(path);
        check("missing keys keep the defaults",
              s.load() && s.speed_step_pct() == 3 && s.practice_step_pct() == 1 &&
              s.practice_max_pct() == 100);
    }

    {
        // Practice mode itself is not stored: a ladder needs in/out points, and
        // a finished run has neither.
        std::ofstream f(path);
        f << "{\"practice_mode\": true, \"practice_rep\": 9}\n";
        f.close();
        Settings s(path);
        check("practice mode is not read back", s.load() &&
               s.practice_step_pct() == 1 && s.practice_max_pct() == 100);
        s.save();
        std::ifstream back(path);
        std::string text((std::istreambuf_iterator<char>(back)),
                         std::istreambuf_iterator<char>());
        check("practice mode is not written back",
              text.find("practice_mode") == std::string::npos &&
              text.find("practice_rep") == std::string::npos);
    }
}

// ------------------------------------------------------- the player's hooks
static void test_player(const AudioData& audio) {
    std::printf("Player auto-save\n");

    const std::string path = tmp("-player.json");
    Settings settings(path);
    Player player(audio, /*no_audio=*/true);
    player.attach_settings(&settings, Settings::key_for("test.wav"));

    player.bump_speed(+0.03);
    player.bump_speed(+0.03);
    player.bump_speed(+0.03);
    player.bump_pitch(+2.0);
    check_num("speed after three steps", player.speed(), 1.09);
    check_num("pitch after one step", player.pitch(), 2.0);

    Settings::Entry e;
    check("pitch stored, speed not, while the speed toggle is off",
          settings.find("test.wav", e) && !e.has_speed && e.has_pitch &&
              std::fabs(e.pitch - 2.0) < 1e-9);

    settings.set_save_speed(true);
    player.bump_speed(+0.03);
    check_num("speed after turning saving on", player.speed(), 1.12);
    check("the first change after enabling saving is recorded",
          settings.find("test.wav", e) && e.has_speed &&
              std::fabs(e.speed - 1.12) < 1e-9);

    // Sitting on the clamp is not a change: nothing new is written.
    for (int i = 0; i < 200; ++i)
        player.bump_speed(+0.03);
    check_num("speed clamped", player.speed(), 4.0);
    check("clamping does not re-save",
          settings.find("test.wav", e) && std::fabs(e.speed - 4.0) < 1e-9);
    player.bump_speed(-0.03);
    check("leaving the clamp saves again",
          settings.find("test.wav", e) && std::fabs(e.speed - 3.97) < 1e-9);

    player.reset_speed_pitch();
    check_num("reset speed", player.speed(), 1.0);
    check_num("reset pitch", player.pitch(), 0.0);
    check("reset forgets the stored values",
          !settings.find("test.wav", e) && settings.file_count() == 0);

    // set_speed/set_pitch apply a stored value without writing it back: what
    // main.cpp does at startup, with the toggle off.
    settings.set_speed("test.wav", 1.25);
    settings.set_save_speed(false);
    player.set_speed(2.0);
    check_num("applied speed", player.speed(), 2.0);
    Settings fresh(path);
    fresh.load();
    check("applying a speed does not write it back",
          !fresh.save_speed() && fresh.find("test.wav", e) &&
          std::fabs(e.speed - 1.25) < 1e-9);

    settings.set_pitch("test.wav", -1.5);
    settings.set_save_pitch(false);
    player.set_pitch(3.0);
    check_num("applied pitch", player.pitch(), 3.0);
    Settings fresher(path);
    fresher.load();
    check("applying a pitch does not write it back",
          !fresher.save_pitch() && fresher.find("test.wav", e) &&
          std::fabs(e.pitch + 1.5) < 1e-9 && std::fabs(e.speed - 1.25) < 1e-9);
}

// ------------------------------------------------------------- the UI panel
static void test_ui(const AudioData& audio, const std::string& title) {
    std::printf("Settings panel\n");

    const std::string path = tmp("-ui.json");
    Settings settings(path);
    Player player(audio, /*no_audio=*/true);
    player.attach_settings(&settings, Settings::key_for(title));

    player.bump_speed(+0.03);
    player.bump_speed(+0.03);  // 1.06x, not stored yet
    player.bump_pitch(+3.0);   // stored: save_pitch is on by default

    Ui ui(player, settings, title);

    // 1. 'S' opens the panel; the rows and the button are laid out.
    push_key(SDLK_s);
    ui.run(0.3, tmp("-panel.bmp"), false);
    check("'S' opens the panel", ui.settings_open());
    check("only one modal at a time", !ui.help_open());
    check("bottom-panel button laid out", ui.settings_button().w > 0);
    std::vector<SDL_Rect> rows = ui.settings_rows();
    check("four clickable rows laid out", rows.size() == 4);
    if (rows.size() != 4)
        return;
    const SDL_Rect speed_row = rows[0], pitch_row = rows[1],
                   remember_row = rows[2], reset_row = rows[3];

    // 2. Clicking "Save speed" turns it on and records the current speed.
    {
        SDL_Rect c = center_of(speed_row);
        push_click(c.x, c.y);
        ui.run(0.3);
        check("clicking the row toggles saving", settings.save_speed());
        check("the panel stays open", ui.settings_open());
        Settings::Entry e;
        check("the current speed is recorded on enable",
              settings.find(Settings::key_for(title), e) && e.has_speed &&
                  std::fabs(e.speed - player.speed()) < 1e-9);
    }

    // 3. Clicking "Save pitch" turns it off; the stored number stays.
    {
        SDL_Rect c = center_of(pitch_row);
        push_click(c.x, c.y);
        ui.run(0.3);
        check("pitch saving switched off", !settings.save_pitch());
        Settings::Entry e;
        check("stored pitch is left alone",
              settings.find(Settings::key_for(title), e) && e.has_pitch &&
                  std::fabs(e.pitch - 3.0) < 1e-9);
    }

    // 4. While the panel is open a click anywhere else only closes it: the
    //    waveform is not seeked.
    {
        push_click(900, 100);
        ui.run(0.3);
        check("click outside closes the panel", !ui.settings_open());
        check_num("no seek through the modal",
                  player.current_logical_time(), 0.0);

        push_click(900, 100);  // same click, panel closed: this one seeks
        ui.run(0.3);
        check("waveform click still seeks",
              player.current_logical_time() > 3.0);
    }

    // 5. The bottom-panel button opens it again; Esc closes it instead of
    //    quitting, and the app keeps running.
    {
        SDL_Rect c = center_of(ui.settings_button());
        push_click(c.x, c.y);
        ui.run(0.2);
        check("the button opens the panel", ui.settings_open());

        auto t0 = std::chrono::steady_clock::now();
        push_key(SDLK_ESCAPE);
        ui.run(1.0);
        auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                      std::chrono::steady_clock::now() - t0).count();
        check("Esc closes the panel", !ui.settings_open());
        check("Esc did not quit the app", ms > 700);

        // The help key moved to F1: plain 'h' must leave the window alone.
        push_key(SDLK_h);
        ui.run(0.2);
        check("'h' no longer opens the help overlay",
              !ui.help_open() && !ui.settings_open());

        // F1 takes over the modal slot.
        push_key(SDLK_s);
        ui.run(0.2);
        push_key(SDLK_F1);
        ui.run(0.2, tmp("-help.bmp"));
        check("'F1' replaces the settings modal",
              ui.help_open() && !ui.settings_open());

        // Esc only defers to the settings panel: with the help overlay open it
        // still quits, exactly as before.
        t0 = std::chrono::steady_clock::now();
        push_key(SDLK_ESCAPE);
        ui.run(1.0);
        ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                 std::chrono::steady_clock::now() - t0).count();
        check("Esc quits while the help overlay is open", ms < 600);
    }

    // 6. "Reset all" wipes every stored value and keeps the toggles.
    {
        push_key(SDLK_s);
        ui.run(0.2);
        std::vector<SDL_Rect> rows = ui.settings_rows();
        check("the panel reopens after a quit", rows.size() == 4);
        if (rows.size() != 4)
            return;
        SDL_Rect c = center_of(rows[3]);
        push_click(c.x, c.y);
        ui.run(0.3);
        check("reset_all clears the stored files", settings.file_count() == 0);
        check("reset_all keeps the toggles",
              settings.save_speed() && !settings.save_pitch());

        Settings fresh(path);
        check("reset_all is on disk", fresh.load() && fresh.file_count() == 0);
        fresh.load();
        check("reset_all keeps the window setting",
              fresh.remember_window() == settings.remember_window() &&
                  fresh.window().width == settings.window().width);
    }

    // 7. The window size: 75% of the display's width, 50% of its height, and the
    //    "Remember window" row that keeps whatever the user made of it.
    {
        SDL_Rect wide = window_size_for(2560, 1440);
        check("three quarters wide, half high", wide.w == 1920 && wide.h == 720);
        SDL_Rect small = window_size_for(1366, 768);
        check("a laptop screen gets 1024 wide and the floor high",
              small.w == 1024 && small.h == 400);
        SDL_Rect short_ = window_size_for(1920, 600);
        check("a short display keeps the floor height",
              short_.h == 400 && short_.w == 1440);
        SDL_Rect tiny = window_size_for(600, 300);
        check("a tiny display keeps the usable floor",
              tiny.w >= 600 && tiny.h >= 400);

        // Which stored sizes a screen can actually open at.
        check("a size under the floor is left alone",
              !remembered_size_usable(400, 300, 1920, 1080));
        check("a size kept on a bigger monitor is left alone",
              !remembered_size_usable(2000, 1200, 1366, 768));
        check("a size that just fits is used",
              remembered_size_usable(1366, 768, 1366, 768));
        check("an unmeasurable screen leaves only the floor",
              remembered_size_usable(2000, 1200, 0, 0));

        check("remembering starts off",
              !settings.remember_window() && settings.window().width == 0);

        SDL_Rect c = center_of(remember_row);
        push_click(c.x, c.y);
        ui.run(0.3);
        check("clicking the row turns remembering on", settings.remember_window());

        SDL_Rect live = ui.window_geometry();
        Settings::Window g = settings.window();
        check("the live window is what got stored",
              live.w > 0 && g.width == live.w && g.height == live.h);
        check("the stored window is on disk", [&] {
            Settings fresh(path);
            fresh.load();
            return fresh.remember_window() && fresh.window().width == live.w;
        }());

        push_key(SDLK_w);  // 'w' is the shortcut for the row
        ui.run(0.3);
        check("'w' turns remembering off", !settings.remember_window());
        check("turning it off drops the stored window",
              settings.window().width == 0);

        push_key(SDLK_w);
        ui.run(0.3);
        check("'w' turns remembering on", settings.remember_window());

        // A stored size opens the next window.
        settings.set_window(120, 90, 900, 500, true);
        std::unique_ptr<Ui> second = std::make_unique<Ui>(player, settings, title);
        SDL_Rect opened = second->window_geometry();
        check("the stored size opens the next window",
              opened.w == 900 && opened.h == 500);
        second.reset();  // gone before the first window, so SDL is shut down once
    }
}

int main(int argc, char** argv) {
    AudioData audio = load_audio(argv[1]);
    test_store();
    test_percents();
    test_player(audio);
    test_ui(audio, argv[1]);
    std::printf("%s\n", failures ? "FAILURES" : "all settings checks passed");
    return failures ? 1 : 0;
}
