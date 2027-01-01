// SPDX-License-Identifier: GPL-2.0-or-later
// SPDX-FileCopyrightText: 2026 Ivan Arsic
// Headless test for the per-file speed/pitch memory: the JSON store itself, the
// numeric settings (the two percentage steps, the practice ceiling, the arrow skip
// step), the Player auto-save hooks, the save_speed / save_pitch gating, the
// remembered window geometry, and clicking the settings panel through the real SDL
// event path.
//
// Every Settings object here is pointed at a throwaway file under /tmp so the
// test never touches ~/.config/zvuk.
#include "decoder.h"
#include "player.h"
#include "settings.h"
#include "ui.h"

#include <SDL.h>
#include <sys/stat.h>

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>
#include <thread>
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

// For a number that only has to land close: a loop point is marked at the position
// the player holds, and the position is measured in samples of a running clock.
static void check_near(const char* what, double got, double want, double tol) {
    bool ok = std::fabs(got - want) <= tol;
    if (!ok) ++failures;
    std::printf("  %-30s got %7.3f want %7.3f +/- %.3f %s\n", what, got, want, tol,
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

// Rolls the mouse wheel over the window: a positive amount is the wheel rolled up.
static void push_wheel(int amount) {
    SDL_Event e{};
    e.type = SDL_MOUSEWHEEL;
    e.wheel.y = amount;
    SDL_PushEvent(&e);
}

static SDL_Rect center_of(const SDL_Rect& r) {
    return {r.x + r.w / 2, r.y + r.h / 2, 1, 1};
}

// Types into the window the way a keyboard does, one key press per character.  The
// settings panel reads a number being typed from the key presses, not from text
// events.
static void type_digits(const std::string& digits) {
    for (char ch : digits) {
        SDL_Event d{};
        d.type = SDL_KEYDOWN;
        d.key.keysym.sym = ch;
        SDL_PushEvent(&d);
        SDL_Event u{};
        u.type = SDL_KEYUP;
        u.key.keysym.sym = ch;
        SDL_PushEvent(&u);
    }
}

// Finds the [-] or [+] box belonging to a number row, as draw() laid it out.
static const Ui::Stepper* stepper_for(const std::vector<Ui::Stepper>& steps,
                                      Ui::Row row, int delta) {
    for (const Ui::Stepper& s : steps)
        if (s.row == row && s.delta == delta)
            return &s;
    return nullptr;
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

// ---------------------------------------------------- the numeric settings
static void test_numeric_settings() {
    std::printf("Numeric settings\n");

    const std::string path = tmp("-percent.json");
    {
        Settings s(path);
        check("defaults are 3 / 1 / 100 / 1 s / 100 bpm / 250 bpm cap / 4 beats",
              s.speed_step_pct() == 3 && s.practice_step_pct() == 1 &&
              s.practice_max_pct() == 100 && s.skip_step_sec() == 1 &&
              s.metro_bpm() == 100 && s.metro_cap_bpm() == 250 &&
              s.metro_beats() == 4);
        check("an empty store keeps the defaults", !s.load() &&
               s.speed_step_pct() == 3 && s.practice_max_pct() == 100 &&
               s.skip_step_sec() == 1 && s.metro_bpm() == 100 &&
               s.metro_cap_bpm() == 250 && s.metro_beats() == 4);

        s.set_speed_step_pct(7);
        s.set_practice_step_pct(4);
        s.set_practice_max_pct(140);
        s.set_skip_step_sec(15);
        s.set_metro_bpm(96);
        s.set_metro_cap_bpm(140);
        s.set_metro_beats(3);
        check("setters hold their values",
              s.speed_step_pct() == 7 && s.practice_step_pct() == 4 &&
              s.practice_max_pct() == 140 && s.skip_step_sec() == 15 &&
              s.metro_bpm() == 96 && s.metro_cap_bpm() == 140 &&
              s.metro_beats() == 3);

        // Out of range is clamped, both ways: the UI can hand over whatever was
        // typed and read the answer back.
        s.set_speed_step_pct(0);
        s.set_practice_step_pct(0);
        s.set_practice_max_pct(0);
        s.set_skip_step_sec(0);
        s.set_metro_bpm(0);
        s.set_metro_cap_bpm(0);
        s.set_metro_beats(0);
        check("the low ends of the ranges",
              s.speed_step_pct() == 1 && s.practice_step_pct() == 1 &&
              s.practice_max_pct() == 50 && s.skip_step_sec() == 1 &&
              s.metro_bpm() == 30 && s.metro_cap_bpm() == 30 &&
              s.metro_beats() == 1);
        s.set_speed_step_pct(999);
        s.set_practice_step_pct(999);
        s.set_practice_max_pct(999);
        s.set_skip_step_sec(999);
        s.set_metro_bpm(999);
        s.set_metro_cap_bpm(999);
        s.set_metro_beats(999);
        check("the high ends of the ranges",
              s.speed_step_pct() == 10 && s.practice_step_pct() == 5 &&
              s.practice_max_pct() == 150 && s.skip_step_sec() == 60 &&
              s.metro_bpm() == 250 && s.metro_cap_bpm() == 250 &&
              s.metro_beats() == 13);

        // And it is stored apart from the tempo it caps: 160 is what the next
        // process reads back, not the 250 it happens to also be the default of.
        s.set_metro_cap_bpm(160);
        check("the cap holds a value of its own", s.metro_cap_bpm() == 160);
    }

    {
        Settings s(path);
        check("the seven settings reload from disk",
              s.load() && s.speed_step_pct() == 10 &&
              s.practice_step_pct() == 5 && s.practice_max_pct() == 150 &&
              s.skip_step_sec() == 60 && s.metro_bpm() == 250 &&
              s.metro_cap_bpm() == 160 && s.metro_beats() == 13);
    }

    {
        // Written by hand: decimals round, out-of-range numbers clamp, and a
        // value that is not a number at all leaves the default in place.
        std::ofstream f(path);
        f << "{\"speed_step_pct\": 3.7, \"practice_step_pct\": 99,\n"
             " \"practice_max_pct\": \"one hundred and ten\",\n"
             " \"skip_step_sec\": 12.4, \"metro_bpm\": 101.6,\n"
             " \"metro_cap_bpm\": 138.4, \"metro_beats\": 40}\n";
        f.close();
        Settings s(path);
        check("a hand-written file loads", s.load());
        check("3.7 rounds to 4", s.speed_step_pct() == 4);
        check("99 clamps to 5", s.practice_step_pct() == 5);
        check("a word falls back to 100", s.practice_max_pct() == 100);
        check("12.4 rounds to 12 s", s.skip_step_sec() == 12);
        check("101.6 rounds to 102 bpm", s.metro_bpm() == 102);
        check("138.4 rounds to 138 bpm", s.metro_cap_bpm() == 138);
        check("40 beats clamps to 13", s.metro_beats() == 13);

        s.save();
        Settings repaired(path);
        check("a repaired file is written back",
              repaired.load() && repaired.speed_step_pct() == 4 &&
              repaired.practice_step_pct() == 5 &&
              repaired.practice_max_pct() == 100 &&
              repaired.skip_step_sec() == 12 &&
              repaired.metro_bpm() == 102 && repaired.metro_cap_bpm() == 138 &&
              repaired.metro_beats() == 13);
    }

    {
        // A settings file from a build that had none of these keys.
        std::ofstream f(path);
        f << "{\"version\": 1, \"save_speed\": true, \"files\": {}}\n";
        f.close();
        Settings s(path);
        check("missing keys keep the defaults",
              s.load() && s.speed_step_pct() == 3 && s.practice_step_pct() == 1 &&
              s.practice_max_pct() == 100 && s.skip_step_sec() == 1 &&
              s.metro_bpm() == 100 && s.metro_cap_bpm() == 250 &&
              s.metro_beats() == 4);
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

// Pump playback until 'reps' repetitions have been counted, and return the speed
// each one played at.  In the real program the sound card is the one that eats the
// queue; these tests do it by hand because their Player has no pump thread.
static std::vector<double> run_reps(Player& player, int reps) {
    std::vector<double> speeds;
    speeds.push_back(player.speed());
    int rep = player.practice_rep();
    int starved = 0;
    auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(90);

    while (player.practice_rep() < reps) {
        std::vector<float> buf(1024);
        unsigned int got = player.consume(buf.data(), 1024);
        if (got == 0) {
            if (!player.is_playing() || std::chrono::steady_clock::now() > deadline ||
                ++starved > 30000) {
                ++failures;
                std::printf("  %-30s STARVED after %d reps\n", "pumping repetitions", rep);
                return speeds;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
            continue;
        }
        starved = 0;
        if (player.practice_rep() != rep) {
            rep = player.practice_rep();
            speeds.push_back(player.speed());
        }
    }
    return speeds;
}

// Clicks a settings row in the open panel, by which row it is.  The rects move
// when the panel relayouts, so they are read again here rather than kept.
static bool click_row(Ui& ui, Ui::Row row) {
    const std::vector<SDL_Rect> rows = ui.settings_rows();
    if (rows.size() <= static_cast<size_t>(row)) {
        ++failures;
        std::printf("  %-30s NO ROW\n", "settings row laid out");
        return false;
    }
    SDL_Rect c = center_of(rows[static_cast<size_t>(row)]);
    push_click(c.x, c.y);
    ui.run(0.15);
    return true;
}

// Clicks the [-] or [+] box belonging to a number row.  The boxes sit right
// beside the number, so they are looked up in the panel as it is now.
static bool click_stepper(Ui& ui, Ui::Row row, int delta) {
    const std::vector<Ui::Stepper> steps = ui.steppers();
    const Ui::Stepper* step = stepper_for(steps, row, delta);
    if (!step) {
        ++failures;
        std::printf("  %-30s NO BOX\n", "stepper box laid out");
        return false;
    }
    SDL_Rect c = center_of(step->rect);
    push_click(c.x, c.y);
    ui.run(0.15);
    return true;
}

// Clicks a number row in the open settings panel, types into it, and presses Enter.
static void type_row(Ui& ui, Ui::Row row, const std::string& digits) {
    const std::vector<SDL_Rect> rows = ui.settings_rows();
    if (rows.size() <= static_cast<size_t>(row)) {
        ++failures;
        std::printf("  %-30s NO ROW\n", "typing into a settings row");
        return;
    }
    SDL_Rect c = center_of(rows[static_cast<size_t>(row)]);
    push_click(c.x, c.y);
    ui.run(0.1);
    type_digits(digits);
    ui.run(0.1);
    push_key(SDLK_RETURN);
    ui.run(0.1);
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
    check("eight clickable rows laid out", rows.size() == 8);
    if (rows.size() != 8)
        return;
    // Three switches, then the four numbers, then the reset button, stacked in
    // one column.
    bool stacked = true;
    for (int i = 1; i < Ui::kRowReset; ++i)
        stacked = stacked && rows[i].y > rows[i - 1].y &&
                  rows[i].x == rows[i - 1].x && rows[i].h == rows[i - 1].h;
    check("the rows are laid out in a column", stacked);

    // 2. Clicking "Save speed" turns it on and records the current speed.
    {
        click_row(ui, Ui::kRowSpeed);
        check("clicking the row toggles saving", settings.save_speed());
        check("the panel stays open", ui.settings_open());
        Settings::Entry e;
        check("the current speed is recorded on enable",
              settings.find(Settings::key_for(title), e) && e.has_speed &&
                  std::fabs(e.speed - player.speed()) < 1e-9);
    }

    // 3. Clicking "Save pitch" turns it off; the stored number stays.
    {
        click_row(ui, Ui::kRowPitch);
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

    // 5. The four numbers: click the row to type in it, Enter to commit, the
    //    [-] [+] boxes to step, and every value clamped to its range.
    {
        push_key(SDLK_s);
        ui.run(0.2);
        check("the panel is open for the numbers", ui.settings_open());
        check("eight stepper boxes laid out", ui.steppers().size() == 8);

        // Typing lands in the row clicked and nothing is recorded until Enter:
        // the settings file only ever sees a whole number the player can use.
        click_row(ui, Ui::kRowSpeedStep);
        type_digits("99");
        ui.run(0.2);
        check("a number being typed is not committed yet",
              settings.speed_step_pct() == 3);
        push_key(SDLK_RETURN);
        ui.run(0.2);
        check("Enter commits the number clamped", settings.speed_step_pct() == 10);

        // A box at the top of its range holds the number, and the click stays
        // inside the panel: it neither closes it nor starts a typed number.
        bool boxed = click_stepper(ui, Ui::kRowSpeedStep, +1);
        check("the plus box holds at the top",
              boxed && settings.speed_step_pct() == 10 && ui.settings_open());

        bool stepped = true;
        for (int i = 0; i < 3; ++i)
            stepped = click_stepper(ui, Ui::kRowSpeedStep, -1) && stepped;
        check("the minus box steps down", stepped && settings.speed_step_pct() == 7);

        // Escape gives up the half-typed number and keeps the panel.
        click_row(ui, Ui::kRowPracticeMax);
        type_digits("12");
        push_key(SDLK_ESCAPE);
        ui.run(0.2);
        check("Escape abandons the number", settings.practice_max_pct() == 100);
        check("Escape keeps the panel open", ui.settings_open());

        // Clicking another row finishes the number being typed first.
        click_row(ui, Ui::kRowPracticeStep);
        type_digits("4");
        click_row(ui, Ui::kRowPracticeMax);
        check("another row commits the number first", settings.practice_step_pct() == 4);
        check("the panel stays open", ui.settings_open());
        check("the new row is being typed in", settings.practice_max_pct() == 100);
        type_digits("60");
        push_key(SDLK_RETURN);
        ui.run(0.2);
        check("the second number commits too", settings.practice_max_pct() == 60);

        // The boxes belong to their own row, and they step by one.
        check("the practice max box steps down",
              click_stepper(ui, Ui::kRowPracticeMax, -1) &&
                  settings.practice_max_pct() == 59);
        check("the practice step box steps up",
              click_stepper(ui, Ui::kRowPracticeStep, +1) &&
                  settings.practice_step_pct() == 5);

        // The skip step row takes the same editing, and its ceiling is the one the
        // settings store keeps: a typed-in 500 seconds is the 60 the arrows allow.
        type_row(ui, Ui::kRowSkipStep, "500");
        check("the skip row clamps to its ceiling", settings.skip_step_sec() == 60);
        check("the skip step box steps down",
              click_stepper(ui, Ui::kRowSkipStep, -1) && settings.skip_step_sec() == 59);

        Settings fresh(path);
        check("the numbers are on disk",
              fresh.load() && fresh.speed_step_pct() == 7 &&
                  fresh.practice_step_pct() == 5 && fresh.practice_max_pct() == 59 &&
                  fresh.skip_step_sec() == 59);

        push_key(SDLK_s);
        ui.run(0.2);
        check("the panel closed again", !ui.settings_open());
    }

    // 6. The bottom-panel button opens it again; Esc closes the panel and the help
    //    overlay instead of quitting, and the 'X' in the corner is what quits.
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

        // Escape gives up the overlay too, and never quits: with nothing left to give
        // up it leaves the window alone.  The 'X' in the corner is the way out.
        push_key(SDLK_ESCAPE);
        ui.run(0.2);
        check("Esc closes the help overlay", !ui.help_open());
        t0 = std::chrono::steady_clock::now();
        push_key(SDLK_ESCAPE);
        ui.run(1.0);
        ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                 std::chrono::steady_clock::now() - t0).count();
        check("Esc with nothing open does not quit", ms > 700);
        push_key(SDLK_F1);
        ui.run(0.2);
        check("F1 opens the help overlay again", ui.help_open());
        push_key(SDLK_F1);
        ui.run(0.2);
        check("F1 closes the help overlay", !ui.help_open());

        // The 'X' in the top-right corner is the way out: it lies inside the
        // window, and clicking it ends the run.  It dismisses an open panel on the
        // way, so a click meant for it is never read as "clicked outside".
        SDL_Rect live = ui.window_geometry();
        SDL_Rect xb = ui.close_button();
        check("the X button is laid out in the top-right corner",
              xb.w > 0 && xb.h > 0 && xb.x > live.w / 2 && xb.y < live.h / 2 &&
              xb.x + xb.w <= live.w && xb.y + xb.h <= live.h);

        // The 'X' sits inside the waveform, where a click seeks.  Its hit rect is
        // its own: a click in the same band a hand's breadth to the left of it
        // seeks across the file as it always did, and asks for nothing.
        push_click(120, 20);
        ui.run(0.3);
        const double from_left = player.current_logical_time();
        push_click(xb.x - 30, 20);
        ui.run(0.3);
        check("a click beside the X still seeks",
              player.current_logical_time() > from_left + 3.0);
        check("and is not taken for the X", !ui.quitting());

        push_key(SDLK_s);
        ui.run(0.2);
        check("the panel is open for the X to close", ui.settings_open());
        SDL_Rect xc = center_of(xb);
        push_click(xc.x, xc.y);
        t0 = std::chrono::steady_clock::now();
        ui.run(3.0);
        ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                 std::chrono::steady_clock::now() - t0).count();
        check("the X button quits", ms < 1500 && ui.quitting());
        check("the X closed the panel on the way out", !ui.settings_open());
    }

    // 7. "Reset all" wipes every stored value and keeps the toggles.
    {
        push_key(SDLK_s);
        ui.run(0.2);
        check("the panel reopens", ui.settings_open());
        click_row(ui, Ui::kRowReset);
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
              small.w == 1024 && small.h == 560);
        SDL_Rect short_ = window_size_for(1920, 600);
        check("a short display keeps the floor height",
              short_.h == 560 && short_.w == 1440);
        SDL_Rect tiny = window_size_for(600, 300);
        check("a tiny display keeps the usable floor",
              tiny.w >= 600 && tiny.h >= 560);

        // Which stored sizes a screen can actually open at.  A size under the floor is
        // still the window the user left: it comes back raised to the floor instead of
        // being swapped for the size the display would have given.  A size with no
        // usable number in it, or one bigger than this screen, is the one that is gone.
        check("a size stored before the 560 px floor still opens",
              remembered_size_usable(900, 500, 1920, 1080));
        check("a size under the floor is used, not skipped",
              remembered_size_usable(400, 300, 1920, 1080));
        check("a size with no height in it is left alone",
              !remembered_size_usable(900, 0, 1920, 1080));
        check("a size kept on a bigger monitor is left alone",
              !remembered_size_usable(2000, 1200, 1366, 768));
        check("a size that just fits is used",
              remembered_size_usable(1366, 768, 1366, 768));
        check("an unmeasurable screen leaves only the overshoot test",
              remembered_size_usable(2000, 1200, 0, 0) && !remembered_size_usable(0, 300, 0, 0));

        check("remembering starts off",
              !settings.remember_window() && settings.window().width == 0);

        click_row(ui, Ui::kRowRemember);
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

        click_row(ui, Ui::kRowRemember);  // the row is the only way to switch it: no key
        check("clicking the row again turns remembering off", !settings.remember_window());
        check("turning it off drops the stored window",
              settings.window().width == 0);

        click_row(ui, Ui::kRowRemember);
        check("a third click turns remembering back on", settings.remember_window());

        // A stored size opens the next window.  A stored height below the 560 px floor
        // opens at the floor: the width the user left it at is kept, only the height that
        // would have lost the beat panels is raised.
        settings.set_window(120, 90, 900, 600, true);
        std::unique_ptr<Ui> second = std::make_unique<Ui>(player, settings, title);
        SDL_Rect opened = second->window_geometry();
        check("the stored size opens the next window",
              opened.w == 900 && opened.h == 600);
        second.reset();  // gone before the first window, so SDL is shut down once

        settings.set_window(120, 90, 900, 500, true);
        second = std::make_unique<Ui>(player, settings, title);
        opened = second->window_geometry();
        check("a stored size below the floor opens at the floor",
              opened.w == 900 && opened.h == 560);
        second.reset();
    }

    // 8. The shortcut table in a window too short for it: the wheel steps it one row
    //    at a time, its bar is dragged, the trough it rides in pages a screenful, and
    //    a click away from the bar closes the overlay.  A window tall enough for the
    //    whole table draws no bar at all.
    {
        const std::string hpath = tmp("-helpscroll.json");
        Settings hs(hpath);
        hs.load();
        hs.set_remember_window(true);
        hs.set_window(120, 90, 700, 560, true);  // the shortest window the app opens
        Ui help_ui(player, hs, title);
        SDL_Rect live = help_ui.window_geometry();
        check("the shortest allowed window opens", live.w == 700 && live.h == 560);

        push_key(SDLK_F1);
        help_ui.run(0.2);
        const int rows = static_cast<int>(help_table(&hs).size());
        const int shown = help_ui.help_rows_visible();
        const int max = help_ui.help_scroll_max();
        check("F1 opens the shortcut table in the short window", help_ui.help_open());
        check("a short window shows part of the table", shown > 0 && shown < rows);
        check("what a short window leaves out is what it can scroll", shown + max == rows);
        check("the table starts at its first row", help_ui.help_scroll() == 0);

        SDL_Rect trough = help_ui.help_trough();
        SDL_Rect thumb = help_ui.help_bar();
        check("the bar is drawn in a short window", trough.w > 0 && thumb.w > 0);
        const int share = std::max(24, trough.h * shown / rows);
        check("the thumb covers the share of the table the window shows",
              thumb.h >= share - 1 && thumb.h <= share + 1 && thumb.y == trough.y);

        for (int i = 0; i < 3; ++i)
            push_wheel(-1);  // rolled down
        help_ui.run(0.2);
        check("the wheel moves the table row by row", help_ui.help_scroll() == 3);
        check("the thumb travels with the table", help_ui.help_bar().y > trough.y);
        push_wheel(1);
        help_ui.run(0.2);
        check("the wheel rolls back", help_ui.help_scroll() == 2);

        for (int i = 0; i < max + 4; ++i)
            push_wheel(-1);
        help_ui.run(0.2);
        check("the wheel stops at the last row",
              help_ui.help_scroll() == max && help_ui.help_rows_visible() + max == rows);
        for (int i = 0; i < max + 4; ++i)
            push_wheel(1);
        help_ui.run(0.2);
        check("and at the first row", help_ui.help_scroll() == 0);

        // Grab the thumb and move the pointer: the thumb follows it, and the rows
        // follow the thumb.  The press is kept down while the pointer moves.
        SDL_Rect grab = center_of(help_ui.help_bar());
        SDL_Event d{};
        d.type = SDL_MOUSEBUTTONDOWN;
        d.button.button = SDL_BUTTON_LEFT;
        d.button.x = grab.x;
        d.button.y = grab.y;
        SDL_PushEvent(&d);
        SDL_Event m{};
        m.type = SDL_MOUSEMOTION;
        m.button.x = trough.x;
        m.button.y = trough.y + trough.h - 1;  // dragged to the bottom of the trough
        SDL_PushEvent(&m);
        help_ui.run(0.2);
        check("dragging the thumb to the bottom of the trough shows the last row",
              help_ui.help_scroll() == max);
        m.button.y = trough.y - 60;  // and dragged out past its top
        SDL_PushEvent(&m);
        help_ui.run(0.2);
        check("dragging past either end of the trough stops at the table's ends",
              help_ui.help_scroll() == 0);
        SDL_Event u{};
        u.type = SDL_MOUSEBUTTONUP;
        u.button.button = SDL_BUTTON_LEFT;
        u.button.x = grab.x;
        u.button.y = trough.y;
        SDL_PushEvent(&u);
        help_ui.run(0.2);
        check("letting go leaves the table where it was dragged", help_ui.help_scroll() == 0);

        // A click on the trough, away from the thumb, pages by a screenful - what the
        // window shows - rather than jumping to the end, which a window this short
        // cannot show in one go.  So it moves by that screenful, and stops at the last
        // row when the next screenful would run past it.  The same holds upward: a
        // window that can show more rows than there are to scroll (this one shows 13 of
        // 24, so it only has 11 to scroll) reaches the first row on the first page up.
        push_click(trough.x + 2, trough.y + trough.h - 2);
        help_ui.run(0.2);
        check("clicking the trough past the thumb pages down by what the window shows",
              help_ui.help_scroll() == std::min(shown, max));
        push_click(trough.x + 2, trough.y + trough.h - 2);
        help_ui.run(0.2);
        check("a page that would run past the end stops at the last row",
              help_ui.help_scroll() == max);
        push_click(trough.x + 2, trough.y + 2);
        help_ui.run(0.2);
        check("clicking the trough above the thumb pages back up",
              help_ui.help_scroll() == std::max(0, max - shown));
        push_click(trough.x + 2, trough.y + 2);
        help_ui.run(0.2);
        check("a page that would run past the start stops at the first row",
              help_ui.help_scroll() == 0);

        // The shortcut table never sits between the user and the file: a click
        // anywhere else in the window closes it.
        push_click(live.w / 2, live.h / 2);
        help_ui.run(0.2);
        check("a click away from the bar closes the shortcut table", !help_ui.help_open());
    }

    // A window tall enough for the whole table asks for no bar, so the wheel is left
    // to the waveform zooming it always did.  "Tall enough" is the height the table's
    // air asks for - see helpcheck, which measures it - and this window is opened fresh
    // rather than reusing the one these checks started with: that window was asked to
    // quit by the 'X' test further up, and a window on its way out draws no overlay to
    // measure.
    {
        const std::string tpath = tmp("-tall.json");
        Settings ts(tpath);
        ts.load();
        ts.set_remember_window(true);
        ts.set_window(120, 90, 1280, 1000, true);  // taller than the table's air wants
        Ui tall(player, ts, title);
        SDL_Rect live = tall.window_geometry();
        check("a window tall enough for the whole table opens",
              live.w == 1280 && live.h == 1000);

        push_key(SDLK_F1);
        tall.run(0.2);
        const int rows = static_cast<int>(help_table(&ts).size());
        check("the shortcut table opens in the tall window", tall.help_open());
        check("a window with room for the whole table shows every row",
              tall.help_rows_visible() == rows);
        check("a window with room for the whole table draws no bar",
              tall.help_scroll_max() == 0 && tall.help_trough().w == 0 &&
              tall.help_bar().w == 0);

        push_wheel(-1);
        tall.run(0.2);
        check("the wheel has nothing to scroll there", tall.help_scroll() == 0);

        push_key(SDLK_F1);
        tall.run(0.2);
        check("F1 closes the shortcut table", !tall.help_open());
    }
}

// ------------------------------------------------- practice mode in the window
// The button, the p key, and what the ladder does to a real loop while the window
// is open.  The ladder only climbs when the player really wraps a segment, so this
// pumps consume() by hand, exactly as the sound card would.
static void test_practice_ui(const AudioData& audio, const std::string& title) {
    std::printf("Practice mode in the window\n");

    const std::string path = tmp("-practice.json");
    Settings settings(path);
    settings.set_speed_step_pct(5);
    settings.set_practice_step_pct(2);
    settings.set_practice_max_pct(150);
    settings.set_save_speed(false);  // nothing is recorded until section 6 says so

    Player player(audio, /*no_audio=*/true, /*internal_pump=*/false);
    player.attach_settings(&settings, Settings::key_for(title));
    Ui ui(player, settings, title);

    // 1. The button sits between "Load" and "Settings", and both switch the same
    //    mode.
    ui.run(0.2);
    const SDL_Rect load = ui.load_button(), prac = ui.practice_button(),
                   modal = ui.settings_button();
    check("the practice button is laid out", prac.w > 0 && prac.h > 0);
    check("it sits between the other two",
          load.x < prac.x && prac.x < modal.x);
    check("practice starts off", !ui.practice_mode() && !player.practice_mode());

    SDL_Rect c = center_of(prac);
    push_click(c.x, c.y);
    ui.run(0.2);
    check("clicking the button switches it on", ui.practice_mode() && player.practice_mode());

    push_key(SDLK_p);
    ui.run(0.2);
    check("p switches it off", !ui.practice_mode() && !player.practice_mode());

    push_key(SDLK_p);
    ui.run(0.2);
    check("p switches it back on", ui.practice_mode() && player.practice_mode());

    // 2. A segment, a chosen speed, and the space bar: the run plays at the speed
    //    it was switched on at, then one rung per repetition.  The chosen speed is
    //    reached with the same presses the '-' key makes.
    player.seek(0.0);
    player.mark_loop_start();
    player.seek(0.25);
    player.mark_loop_end();
    player.seek(0.0);
    for (int i = 0; i < 10; ++i) {  // ten presses of the 5% step the settings hold
        push_key(SDLK_MINUS);
        ui.run(0.1);
    }
    check_num("rep 1 plays the chosen speed", player.speed(), 0.50);
    check("the window shows the run", ui.practice_rep() == 1);

    push_key(SDLK_SPACE);
    ui.run(0.2);
    check("the space bar started playback", player.is_playing());

    const std::vector<double> speeds = run_reps(player, 6);
    const double want[6] = {0.50, 0.52, 0.54, 0.56, 0.58, 0.60};
    for (int i = 0; i < 6; ++i) {
        char name[64];
        std::snprintf(name, sizeof name, "rep %d plays %d%%", i + 1, 50 + 2 * i);
        check_num(name, speeds[static_cast<size_t>(i)], want[i]);
    }
    check("the window counted six repetitions", ui.practice_rep() == 6);
    check_num("the chosen speed is untouched", player.manual_speed(), 0.50);

    // 3. A '+' press lifts the speed that is playing now — the ramped one, not the
    //    speed the run started at — and the run is anchored there from rep 1.
    push_key(SDLK_EQUALS);
    ui.run(0.2);
    check_num("the plus press lifts the speed now playing", player.speed(), 0.65);
    check("and starts the run again", ui.practice_rep() == 1);
    check_num("the chosen speed moves with it", player.manual_speed(), 0.65);
    push_key(SDLK_MINUS);
    ui.run(0.2);
    check_num("so does a minus press", player.speed(), 0.60);
    check("still at rep 1", ui.practice_rep() == 1);

    // 4. Ordinary playing does not touch the run: a click on the waveform seeks
    //    and the repetition stays.  Marking new points rewinds it to rep 1.
    const std::vector<double> climbed = run_reps(player, 3);
    check("the window counted three repetitions", ui.practice_rep() == 3);
    check_num("and the speed climbed with them", climbed[2], 0.64);

    push_click(300, 100);
    ui.run(0.2);
    check("a click on the waveform seeks", player.current_logical_time() > 1.0);
    check("the run keeps its repetition", ui.practice_rep() == 3);
    check_num("and its speed", player.speed(), 0.64);

    player.seek(2.0);  // stand where a click would have left the player
    push_key(SDLK_i);
    ui.run(0.2);
    check("a new in point rewinds the run", ui.practice_rep() == 1);
    check_num("back to the chosen speed", player.speed(), 0.60);

    player.seek(2.25);
    push_key(SDLK_o);
    ui.run(0.2);
    check("so does a new out point", ui.practice_rep() == 1);

    // 5. The ramp is what the settings rows say: a typed-in "speed step %" is how
    //    far the next press walks, and typing new ramp numbers mid-run keeps the
    //    run going.  The repetition playing now holds its speed, the new step
    //    takes over from the next wrap, and the new ceiling is where the climb
    //    stops.
    push_key(SDLK_s);
    ui.run(0.2);
    check("the panel opens over a practice run", ui.settings_open());
    type_row(ui, Ui::kRowSpeedStep, "10");
    push_key(SDLK_s);
    ui.run(0.2);
    check("the speed step row edits", settings.speed_step_pct() == 10);
    push_key(SDLK_EQUALS);
    ui.run(0.2);
    check_num("a press walks the step the settings chose", player.speed(), 0.70);
    push_key(SDLK_MINUS);
    ui.run(0.2);
    check_num("so does a press the other way", player.speed(), 0.60);

    push_key(SDLK_s);
    ui.run(0.2);
    type_row(ui, Ui::kRowPracticeStep, "5");
    check("the practice step row edits", settings.practice_step_pct() == 5);
    type_row(ui, Ui::kRowPracticeMax, "70");
    check("so does the ceiling row", settings.practice_max_pct() == 70);
    check("the run keeps its repetition while editing", ui.practice_rep() == 1);
    push_key(SDLK_s);
    ui.run(0.2);
    check("the panel closes again", !ui.settings_open());

    const std::vector<double> climb = run_reps(player, 5);
    const double ramp[5] = {0.60, 0.65, 0.70, 0.70, 0.70};
    for (int i = 0; i < 5; ++i) {
        char name[64];
        std::snprintf(name, sizeof name, "rep %d plays %d%%", i + 1,
                      static_cast<int>(ramp[i] * 100.0 + 0.5));
        check_num(name, climb[static_cast<size_t>(i)], ramp[i]);
    }
    check("the new ceiling stops the climb", std::fabs(player.speed() - 0.70) < 1e-6);

    // 6. Practice speeds are never recorded, even with "Save speed" on: the file
    //    keeps the speed the user chose, not the one the run reached.  Applying a
    //    speed is not a hand press either, so it is not written.
    push_key(SDLK_s);
    ui.run(0.2);
    type_row(ui, Ui::kRowPracticeMax, "150");
    push_key(SDLK_s);
    ui.run(0.2);
    settings.set_save_speed(true);
    player.set_speed(0.80);
    Settings::Entry e;
    check("applying a speed is not recorded",
          !settings.find(Settings::key_for(title), e));
    push_key(SDLK_EQUALS);  // 0.80 + the 10% step just typed in
    ui.run(0.2);
    check_num("a hand press is recorded", player.manual_speed(), 0.90);
    check("and the file holds it",
          settings.find(Settings::key_for(title), e) && e.has_speed &&
              std::fabs(e.speed - 0.90) < 1e-9);
    const std::vector<double> stored = run_reps(player, 3);
    check_num("the run climbs from it", stored[2], 1.00);
    settings.find(Settings::key_for(title), e);
    check("and the file still holds the chosen speed",
          e.has_speed && std::fabs(e.speed - 0.90) < 1e-9);
    Settings fresh(path);
    check("on disk as well",
          fresh.load() && fresh.find(Settings::key_for(title), e) &&
              std::fabs(e.speed - 0.90) < 1e-9);

    // 7. Switching practice off hands back the chosen speed; switching it on
    //    again starts at rep 1 from there.
    push_key(SDLK_p);
    ui.run(0.2);
    check_num("switching off hands back the chosen speed", player.speed(), 0.90);
    check("the window has no repetition to show", ui.practice_rep() == 0);
    push_key(SDLK_p);
    ui.run(0.2);
    check_num("switching on starts from the chosen speed", player.speed(), 0.90);
    check("at rep 1", ui.practice_rep() == 1);

    // 8. A chosen speed already at or above the ceiling: the repetitions still
    //    count and the speed holds; the ceiling never pulls it down.
    push_key(SDLK_s);
    ui.run(0.2);
    type_row(ui, Ui::kRowPracticeMax, "50");
    push_key(SDLK_s);
    ui.run(0.2);
    const std::vector<double> held = run_reps(player, 3);
    for (int i = 0; i < 3; ++i) {
        char name[64];
        std::snprintf(name, sizeof name, "rep %d holds the chosen speed", i + 1);
        check_num(name, held[static_cast<size_t>(i)], 0.90);
    }
    check("the repetitions still count", ui.practice_rep() == 3);

    // 9. With no file to ramp, the button still reads ON, and a player that
    //    arrives later inherits it (set_player is what main.cpp does on Open).
    check("the switch works with no file", ui.practice_mode());
    ui.set_player(nullptr);
    ui.run(0.2);
    check("and the window keeps the mode while nothing is loaded", ui.practice_mode());
    ui.set_player(&player);
    ui.run(0.2);
    check("a player attached later joins the run", player.practice_mode());
    check_num("at the speed it already had", player.speed(), 0.90);

    push_key(SDLK_p);
    ui.run(0.2);
    check("p switches the run off again",
          !ui.practice_mode() && !player.practice_mode());
    player.toggle_play();
}

// 7. The keys the bottom panel names: L loads a file, I and O mark the loop, K and
//    Backspace clear it, p runs practice mode.  The keys the renamed buttons used to
//    answer to (Ctrl+O, F5) are free now.
//
// A key press is answered on the frame that dequeues it, so every step here pumps
// after it: a seek has to land in the player before the key that reads the position
// runs, and a modifier has to still be down when the key is read.
static void test_key_moves(const AudioData& audio, const std::string& title) {
    std::printf("\nLoad, loop and practice keys\n");

    const std::string path = tmp("-keys.json");
    Settings settings(path);
    Player player(audio, /*no_audio=*/true, /*internal_pump=*/false);
    player.attach_settings(&settings, Settings::key_for(title));
    Ui ui(player, settings, title);

    auto press = [&](int key) {
        push_key(static_cast<SDL_Keycode>(key));
        ui.run(0.2);
    };

    ui.run(0.2);
    check("the window has a file", ui.has_file());
    check("and has nothing to say at rest", ui.status_message().empty());

    // Ctrl+O and F5 were the Open and Practice keys.  They are unassigned now, and
    // Ctrl+O in particular must not fall through to plain 'o' (loop out): with the
    // modifier held it is the whole shortcut, and the loop stays clear.  handle_key
    // reads the modifier off the keyboard state, so it is held across the run.
    SDL_SetModState(KMOD_LCTRL);
    press(SDLK_o);
    SDL_SetModState(KMOD_NONE);
    check("Ctrl+O loads nothing", ui.status_message().empty());
    check("  and does not mark a loop out point", !player.loop_end().has_value());
    check("  and does not mark a loop in point", !player.loop_start().has_value());

    press(SDLK_F5);
    check("F5 does not switch practice on", !ui.practice_mode() && !player.practice_mode());

    // I and O still mark the loop points, at the position held when they are
    // pressed; K clears both, and Backspace is the same key for the same thing.
    player.seek(1.0);
    ui.run(0.2);
    press(SDLK_i);
    check("I marks the loop in point", player.loop_start().has_value());
    check_near("  at the position held", player.loop_start().value_or(-1.0), 1.0, 0.1);

    player.seek(2.5);
    ui.run(0.2);
    press(SDLK_o);
    check("O marks the loop out point", player.loop_end().has_value());
    check_near("  at the position held", player.loop_end().value_or(-1.0), 2.5, 0.1);
    check("  and the two points make a segment",
          player.loop_start().value_or(-1.0) < player.loop_end().value_or(-2.0));

    press(SDLK_k);
    check("K clears both points",
          !player.loop_start().has_value() && !player.loop_end().has_value());

    player.seek(1.0);
    ui.run(0.2);
    press(SDLK_i);
    player.seek(2.0);
    ui.run(0.2);
    press(SDLK_o);
    check("the segment can be marked again",
          player.loop_start().has_value() && player.loop_end().has_value());
    press(SDLK_BACKSPACE);
    check("Backspace clears it the same way",
          !player.loop_start().has_value() && !player.loop_end().has_value());

    // Backspace is only a clear key while a number is not being typed: with the
    // cursor in a settings row it edits the digits instead.
    player.seek(1.0);
    ui.run(0.2);
    press(SDLK_i);
    player.seek(2.0);
    ui.run(0.2);
    press(SDLK_o);
    push_key(SDLK_s);
    ui.run(0.2);
    click_row(ui, Ui::kRowSpeedStep);
    type_digits("12");
    ui.run(0.2);
    press(SDLK_BACKSPACE);
    check("Backspace while typing edits the number",
          ui.settings_open() && player.loop_start().has_value() &&
          player.loop_end().has_value());
    press(SDLK_RETURN);
    check("Enter commits what is left of it", settings.speed_step_pct() == 1);
    press(SDLK_s);
    check("and the panel closes on s", !ui.settings_open());

    // The arrows: each press moves the playhead by the whole seconds the "Skip
    // step (sec)" row holds, and the ends of the file stop it instead of wrapping.
    // The distance is the setting's, so changing the number changes the key.
    {
        player.seek(3.0);
        ui.run(0.2);
        press(SDLK_RIGHT);
        check_near("the right arrow skips forward",
                   player.current_logical_time(), 4.0, 0.05);
        press(SDLK_LEFT);
        press(SDLK_LEFT);
        check_near("the left arrow skips back",
                   player.current_logical_time(), 2.0, 0.05);

        settings.set_skip_step_sec(2);
        press(SDLK_RIGHT);
        check_near("a two-second step skips two seconds",
                   player.current_logical_time(), 4.0, 0.05);

        // Typed in the panel, the row is the same number the arrows answer to.
        push_key(SDLK_s);
        ui.run(0.2);
        type_row(ui, Ui::kRowSkipStep, "5");
        press(SDLK_s);
        check("the skip step row edits", settings.skip_step_sec() == 5);
        press(SDLK_RIGHT);
        check_near("the arrows follow the new step",
                   player.current_logical_time(), 6.0, 0.05);
        check("  and the end of the file stops the skip",
              player.current_logical_time() <= player.duration());
        press(SDLK_LEFT);
        press(SDLK_LEFT);
        press(SDLK_LEFT);
        check_near("  the start stops it the same way",
                   player.current_logical_time(), 0.0, 0.05);

        // The arrows are not modal keys: they work with the panel closed, and a
        // number half-typed in a row is committed by the arrow and then skipped.
        push_key(SDLK_s);
        ui.run(0.2);
        click_row(ui, Ui::kRowSkipStep);
        type_digits("12");
        press(SDLK_RIGHT);
        check("an arrow commits a half-typed number",
              settings.skip_step_sec() == 12);
        check("  and still skips", player.current_logical_time() > 1.0);
        press(SDLK_s);
    }

    // Up and Down are the '+'/'-' rungs on the arrow keys: the same three steps under
    // the same modifiers, and the speed step is the number the panel row holds.  Every
    // press starts from a fresh reset, so each arrow is read against the value the key
    // it mirrors gives at that step.
    {
        settings.set_speed_step_pct(5);   // the one step both key names use
        const double step = settings.speed_step_pct() / 100.0;
        auto press_holding = [&](SDL_Keymod mod, int key) {
            player.reset_speed_pitch();
            SDL_SetModState(mod);
            press(key);
            SDL_SetModState(KMOD_NONE);
        };

        press_holding(KMOD_NONE, SDLK_EQUALS);
        const double speed_up = player.speed();
        check_num("+ steps speed", speed_up, 1.0 + step);
        press_holding(KMOD_NONE, SDLK_UP);
        check_num("  Up steps the same", player.speed(), speed_up);

        press_holding(KMOD_NONE, SDLK_MINUS);
        const double speed_down = player.speed();
        check_num("- steps speed", speed_down, 1.0 - step);
        press_holding(KMOD_NONE, SDLK_DOWN);
        check_num("  Down steps the same", player.speed(), speed_down);

        press_holding(KMOD_LCTRL, SDLK_EQUALS);
        const double pitch_up = player.pitch();
        check_num("Ctrl + steps pitch", pitch_up, kPitchStep);
        press_holding(KMOD_LCTRL, SDLK_UP);
        check_num("  Ctrl+Up steps the same", player.pitch(), pitch_up);

        press_holding(KMOD_LCTRL, SDLK_MINUS);
        const double pitch_down = player.pitch();
        check_num("Ctrl - steps pitch", pitch_down, -kPitchStep);
        press_holding(KMOD_LCTRL, SDLK_DOWN);
        check_num("  Ctrl+Down steps the same", player.pitch(), pitch_down);

        const SDL_Keymod fine = static_cast<SDL_Keymod>(KMOD_LCTRL | KMOD_LSHIFT);
        press_holding(fine, SDLK_EQUALS);
        const double fine_up = player.pitch();
        check_num("Ctrl+Shift + steps fine pitch", fine_up, kCentsStep);
        press_holding(fine, SDLK_UP);
        check_num("  Ctrl+Shift+Up the same", player.pitch(), fine_up);

        press_holding(fine, SDLK_MINUS);
        const double fine_down = player.pitch();
        check_num("Ctrl+Shift - steps fine pitch", fine_down, -kCentsStep);
        press_holding(fine, SDLK_DOWN);
        check_num("  Ctrl+Shift+Down the same", player.pitch(), fine_down);

        // The arrows that are not skips: the playhead stays where it is, while a number
        // half-typed in a row is committed by them as it is by any key but Escape.
        player.seek(1.0);
        ui.run(0.2);
        press(SDLK_UP);
        press(SDLK_DOWN);
        check_near("Up and Down do not skip", player.current_logical_time(), 1.0, 0.05);

        push_key(SDLK_s);
        ui.run(0.2);
        click_row(ui, Ui::kRowSkipStep);
        type_digits("3");
        press(SDLK_UP);
        check("Up commits a half-typed number", settings.skip_step_sec() == 3);
        check("  and does not skip",
              std::fabs(player.current_logical_time() - 1.0) < 0.05);
        press(SDLK_s);
    }

    press(SDLK_p);
    check("p switches practice on", ui.practice_mode() && player.practice_mode());
    press(SDLK_p);
    check("and off again", !ui.practice_mode() && !player.practice_mode());

    // L is the load key.  It asks the desktop for a file, so here it gets a stand-in
    // dialog that closes without choosing anything -- exactly what a cancelled picker
    // answers (one value on stdout, non-zero exit).  The window keeps the file, the
    // loop and the speed it had; the dialog's own arguments are what proves the key
    // reached the Load path.
    const std::string args_log = tmp("-picker-args.txt");
    const std::string picker = tmp("-picker.sh");
    {
        std::ofstream f(picker);
        f << "#!/bin/sh\necho \"$*\" > " << args_log << "\nexit 1\n";
        f.close();
        chmod(picker.c_str(), 0755);
        setenv("ZVUK_FILE_PICKER", picker.c_str(), 1);
    }
    press(SDLK_l);
    std::string asked;
    for (int i = 0; i < 30 && asked.empty(); ++i) {
        std::ifstream f(args_log);
        asked.assign((std::istreambuf_iterator<char>(f)),
                     std::istreambuf_iterator<char>());
        if (asked.empty())
            ui.run(0.1);
    }
    unsetenv("ZVUK_FILE_PICKER");
    check("L asks for a file", asked.find("--file-selection") != std::string::npos);
    check("  and keeps the one it had", ui.has_file());
    check("  keeps the loop points too",
          player.loop_start().has_value() && player.loop_end().has_value());

    player.toggle_play();
}

// 8. Tab: the key that swaps the band above the bottom panel between the waveform
//    and the tools that take its place.
//
// The settings panel and the help overlay are not part of that swap.  They sit on
// top of whichever band is showing, so Tab reaches underneath them, they stay
// exactly where they were, and the two jobs Escape has left — giving up a number
// being typed and closing the settings panel — work whatever is underneath.  Tab is
// still the key that commits a half-typed number, and while one is being typed it is
// only that: the number lands and the band does not move.
//
// No file and no Player here on purpose: the band swaps with nothing loaded, which
// is the state the metronome has to work in.
static void test_tab_base() {
    std::printf("\nThe tools band\n");

    const std::string path = tmp("-tools.json");
    Settings settings(path);
    Ui ui(settings, "no file");

    auto press = [&](int key) {
        push_key(static_cast<SDL_Keycode>(key));
        ui.run(0.2);
    };
    auto click_row = [&](Ui::Row row) {
        const std::vector<SDL_Rect> rows = ui.settings_rows();
        const SDL_Rect c = center_of(rows[static_cast<size_t>(row)]);
        push_click(c.x, c.y);
        ui.run(0.1);
    };

    ui.run(0.2);
    check("the band above the panel is the waveform", !ui.tools_open());
    press(SDLK_TAB);
    check("Tab shows the tools in its place", ui.tools_open());
    press(SDLK_TAB);
    check("Tab brings the waveform back", !ui.tools_open());

    // Under the settings panel: the panel stays, the band underneath changes, and the
    // panel is still clickable while the tools are what it covers.
    press(SDLK_s);
    check("the settings panel opens over the waveform", ui.settings_open());
    press(SDLK_TAB);
    check("Tab reaches under the settings panel", ui.tools_open());
    check("  and the panel is still open above it", ui.settings_open());
    const int skip_before = settings.skip_step_sec();
    click_row(Ui::kRowSkipStep);
    type_digits("9");
    press(SDLK_TAB);
    check("Tab commits a half-typed number", settings.skip_step_sec() == 9);
    check("  and is only that while typing", ui.tools_open());
    press(SDLK_ESCAPE);
    check("Escape closes the panel over the tools", !ui.settings_open());
    check("  and leaves the tools where they are", ui.tools_open());
    press(SDLK_TAB);
    check("Tab takes the tools back to the waveform", !ui.tools_open());

    // Under the help overlay.
    press(SDLK_F1);
    check("the help overlay opens", ui.help_open());
    press(SDLK_TAB);
    check("Tab reaches under the help overlay", ui.tools_open());
    check("  and the overlay is still there", ui.help_open());
    press(SDLK_ESCAPE);
    check("Escape does not quit with the overlay open", !ui.quitting());
    check("  and gives up the overlay instead", !ui.help_open());
    press(SDLK_TAB);
    check("Tab takes the tools back to the waveform", !ui.tools_open());
    press(SDLK_F1);
    check("F1 opens the overlay again", ui.help_open());

    check("the number Tab committed is on disk", [&] {
        Settings fresh(path);
        return fresh.load() && fresh.skip_step_sec() == 9 && skip_before != 9;
    }());
}

int main(int argc, char** argv) {
    AudioData audio = load_audio(argv[1]);
    test_store();
    test_numeric_settings();
    test_player(audio);
    test_ui(audio, argv[1]);
    test_practice_ui(audio, argv[1]);
    test_key_moves(audio, argv[1]);
    test_tab_base();
    std::printf("%s\n", failures ? "FAILURES" : "all settings checks passed");
    return failures ? 1 : 0;
}
