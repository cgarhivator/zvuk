// SPDX-License-Identifier: GPL-2.0-or-later
// SPDX-FileCopyrightText: 2026 Ivan Arsic
// Headless test for the tools panel Tab puts where the waveform is: its layout,
// the two numbers it holds (typed, stepped, dragged), the 'half' and 'double'
// boxes beside the tempo, the row of bars that stands for the beats, the tap tempo
// button, the click that runs from it - Space being that button's key while the
// band is open -
// the tempo it reads out of a loaded song - 'Get song BPM' beside START, B being its
// key - and the practice ramp the click climbs a bar at a time, including the three
// things that make it usable at all: it runs with no file loaded, a file gives up
// playing on the way into the band, and a file and the click are never sounding together.
//
// Like every other harness here nothing makes a sound: the Metronome is built
// with no_audio, so it opens no output device, and the Player is built with
// no_audio too, so the handover of the card is checked as state rather than as
// noise.  (cpp/tests/outputtest.cpp is what checks the card itself.)
//
// Every Settings object is pointed at a throwaway file under /tmp so the test
// never touches ~/.config/zvuk.
#include "decoder.h"
#include "metronome.h"
#include "player.h"
#include "settings.h"
#include "ui.h"

#include <SDL.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <memory>
#include <set>
#include <string>
#include <thread>
#include <unistd.h>
#include <vector>

static int failures = 0;

static void check(const char* what, bool ok) {
    if (!ok) ++failures;
    std::printf("  %-42s %s\n", what, ok ? "OK" : "FAIL");
}

static void check_num(const char* what, double got, double want) {
    bool ok = std::fabs(got - want) < 1e-9;
    if (!ok) ++failures;
    std::printf("  %-42s got %7.3f want %7.3f %s\n", what, got, want,
                ok ? "OK" : "FAIL");
}

// For the tapped tempo: the taps are timed by the harness and the window, so the
// answer has to land close to the tempo the taps were keeping rather than exactly.
static void check_near(const char* what, double got, double want, double tol) {
    bool ok = std::fabs(got - want) <= tol;
    if (!ok) ++failures;
    std::printf("  %-42s got %7.3f want %7.3f +/- %.3f %s\n", what, got, want, tol,
                ok ? "OK" : "FAIL");
}

static std::string tmp(const char* name) {
    std::string p = "/tmp/zvuk-toolstest-" + std::to_string(getpid()) + name;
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

// A press or a release on its own: a bar is held rather than clicked, so the press
// that starts holding it is not also answered as a click on anything else.
static void push_button(int type, int x, int y) {
    SDL_Event e{};
    e.type = type;
    e.button.button = SDL_BUTTON_LEFT;
    e.button.x = x;
    e.button.y = y;
    SDL_PushEvent(&e);
}

static void push_motion(int x, int y) {
    SDL_Event e{};
    e.type = SDL_MOUSEMOTION;
    e.motion.x = x;
    e.motion.y = y;
    SDL_PushEvent(&e);
}

static SDL_Rect center_of(const SDL_Rect& r) {
    return {r.x + r.w / 2, r.y + r.h / 2, 1, 1};
}

static void sleep_ms(int ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); }

// ------------------------------------------------------------------- a song to read a tempo
// The same synthesised drum kit bpmtest.cpp measures the detector against, handed to the
// Player as decoded audio rather than as another file in the repository: bpmtest.cpp is
// where the detector's answers are checked, and what this harness has to check is what
// the button does with one of those answers.  The same seed per hit, so the same kit
// every run.
constexpr int kKitRate = 44100;

void strike(std::vector<float>& buf, double at, double freq, double decay, double amp, bool noise,
            unsigned seed) {
    if (at < 0.0) at = 0.0;
    const size_t start = static_cast<size_t>(at * kKitRate);
    if (start >= buf.size()) return;
    const size_t len = static_cast<size_t>(decay * 4.0 * kKitRate);
    double phase = 0.0;
    for (size_t i = 0; i < len && start + i < buf.size(); ++i) {
        const double t = static_cast<double>(i) / kKitRate;
        double v = 0.0;
        if (noise) {
            seed = seed * 1664525u + 1013904223u;
            v = static_cast<double>(seed >> 8) / 8388608.0 - 1.0;
        } else {
            phase += 2.0 * 3.14159265358979 * freq / kKitRate;
            v = std::sin(phase);
        }
        buf[start + i] += static_cast<float>(amp * std::exp(-t / decay) * v);
    }
}

// One bar of drums repeated for 'seconds', 'pattern' read in 'parts' equal slices with
// 1 kick, 2 snare, 4 hat, peak brought to what a decoded file would have been brought to.
std::vector<float> kit(double bpm, double seconds, int beats, int parts, const int* pattern) {
    std::vector<float> buf(static_cast<size_t>(seconds * kKitRate), 0.0f);
    const double bar = 60.0 * beats / bpm;
    unsigned seed = 1234567u;
    for (double base = 0.0; base < seconds; base += bar) {
        for (int p = 0; p < parts; ++p) {
            const double at = base + bar * p / parts;
            const int mask = pattern[p];
            if (mask & 1) strike(buf, at, 55.0, 0.09, 0.85, false, seed);
            if (mask & 2) strike(buf, at, 200.0, 0.06, 0.5, true, seed);
            if (mask & 4) strike(buf, at, 9000.0, 0.02, 0.14, true, seed);
            seed = seed * 1664525u + 1013904223u;
        }
    }
    double peak = 0.0;
    for (float v : buf)
        peak = std::max(peak, std::fabs(static_cast<double>(v)));
    if (peak > 0.0)
        for (float& v : buf)
            v = static_cast<float>(v * (0.891 / peak));  // -1 dBFS, as load_audio leaves it
    return buf;
}

// Finds the [-] or [+] box belonging to a tools row, as draw_tools_panel() laid it
// out.  Returned by value: the accessors hand back a fresh vector, and a pointer into
// it would be gone before the click using it ever happened.  A zero-width rect means
// the box was not there.
static Ui::Stepper stepper_for(const Ui& ui, Ui::Row row, int delta) {
    for (const Ui::Stepper& s : ui.tool_steppers())
        if (s.row == row && s.delta == delta)
            return s;
    return {};
}

// The same for a row's slider, which is what the drag checks click on.
static Ui::Slider slider_for(const Ui& ui, Ui::Row row) {
    for (const Ui::Slider& s : ui.tool_sliders())
        if (s.row == row)
            return s;
    return {};
}

// The clickable bands of the tools panel, in the order the panel draws them: the
// tempo's number, the 'Tap tempo' button, the meter's number, START.
static std::vector<SDL_Rect> tool_bands(const Ui& ui) { return ui.tool_rows(); }

// ---------------------------------------------------------------- the panel
// What Tab replaces, and what it has to offer in its place: the layout the mouse
// and the keyboard work against.
static void test_panel(Ui& ui) {
    std::printf("\nThe tools panel\n");

    ui.run(0.2);
    check("the band starts as the waveform", !ui.tools_open());

    push_key(SDLK_TAB);
    ui.run(0.2);
    check("Tab shows the tools", ui.tools_open());

    const std::vector<SDL_Rect> rows = ui.tool_rows();
    check("both numbers, the tap button, START and Get song BPM are clickable",
          rows.size() == 5);
    const std::vector<Ui::Slider> sliders = ui.tool_sliders();
    check("both numbers have a slider of their own", sliders.size() == 2);
    check("the tempo slider spans 30 to 250",
          sliders[0].row == Ui::kRowMetroBpm && sliders[0].min == kMinMetroBpm &&
          sliders[0].max == kMaxMetroBpm);
    check("the meter slider spans 1 to 13",
          sliders[1].row == Ui::kRowMetroBeats && sliders[1].min == kMinMetroBeats &&
          sliders[1].max == kMaxMetroBeats);
    check("the sliders are bars, not dots", sliders[0].track.w > 60 && sliders[0].track.h >= 8);

    const std::vector<Ui::Stepper> steps = ui.tool_steppers();
    check("each number has its own [-] and [+]", steps.size() == 4);
    const std::vector<Ui::OctaveBox> boxes = ui.tool_boxes();
    check("half and double stand beside the tempo's number", boxes.size() == 2);
    const std::vector<Ui::BeatPanel> panels = ui.tool_panels();
    check("there is one bar for every beat in a bar", panels.size() == size_t(ui.metro_beats()));
    check("no settings row is mixed into the tools", [&] {
        for (const Ui::Stepper& s : steps)
            if (s.row < Ui::kRowMetroBpm)
                return false;
        return true;
    }());
    check("the settings accessors report none of the tools",
          ui.settings_rows().empty() && ui.steppers().empty());

    // A number, a bar and a button band must not sit on top of one another: a press
    // means the one thing it was aimed at.
    check("the parts do not overlap", [&] {
        auto disjoint = [](SDL_Rect a, SDL_Rect b) {
            return a.x + a.w <= b.x || b.x + b.w <= a.x || a.y + a.h <= b.y ||
                   b.y + b.h <= a.y;
        };
        std::vector<SDL_Rect> all = rows;
        for (const Ui::Slider& s : sliders)
            all.push_back(s.track);
        for (const Ui::Stepper& s : steps)
            all.push_back(s.rect);
        for (const Ui::OctaveBox& b : boxes)
            all.push_back(b.rect);
        for (const Ui::BeatPanel& b : panels)
            all.push_back(b.rect);
        for (size_t i = 0; i < all.size(); ++i)
            for (size_t j = i + 1; j < all.size(); ++j)
                if (!disjoint(all[i], all[j]))
                    return false;
        return true;
    }());

    // The three buttons are one row rather than three: 'Tap tempo' to the left of START,
    // 'Get song BPM' to its right, each as high as START is.  The row is centred as a row,
    // so START keeps its own width instead of being shrunk to make room.
    check("Get song BPM shares START's row, to its right",
          rows[4].y == rows[3].y && rows[4].h == rows[3].h &&
          rows[4].x >= rows[3].x + rows[3].w && rows[4].w > 60);

    check("Tap tempo shares START's row, to its left",
          rows[2].y == rows[3].y && rows[2].h == rows[3].h &&
          rows[2].x + rows[2].w <= rows[3].x && rows[2].w > 60);

    // 'half' and 'double' are the two boxes beside the tempo's number, one an octave
    // below it and one an octave above.  They are their own click targets, which is why
    // the tempo's own band narrows to the number itself: a press on a box is that box
    // rather than a number being typed.
    if (boxes.size() == 2) {
        const SDL_Rect half = boxes[0].rect, dbl = boxes[1].rect, number = tool_bands(ui)[0];
        check("half is the left box, double the right one",
              boxes[0].row == Ui::kRowMetroHalf && boxes[1].row == Ui::kRowMetroDouble &&
              half.x < number.x && dbl.x > number.x + number.w);
        check("  they share the tempo's line rather than taking one of their own",
              half.y < number.y + number.h && number.y < half.y + half.h &&
              dbl.y < number.y + number.h && number.y < dbl.y + dbl.h);
        check("  the number keeps only its own width to be clicked on",
              number.w < half.w + dbl.w);
    }

    // The bars the beats number counts out: one per beat, in beat order, in a row of
    // their own between the sliders and START, filling the panel from edge to edge so
    // the bar the click is counting is the width of the panel.
    if (!panels.empty()) {
        const SDL_Rect meter = slider_for(ui, Ui::kRowMetroBeats).track;
        bool walked = true;
        for (size_t i = 0; i < panels.size(); ++i) {
            const SDL_Rect& r = panels[i].rect;
            if (panels[i].beat != int(i)) walked = false;
            if (r.y != panels[0].rect.y || r.h != panels[0].rect.h || r.w < 14) walked = false;
            if (i && r.x <= panels[i - 1].rect.x + panels[i - 1].rect.w) walked = false;
        }
        check("the bars are the beats in order, in one row of the same height", walked);
        check("  together they are as wide as the panel",
              panels[0].rect.x == meter.x &&
              panels.back().rect.x + panels.back().rect.w == meter.x + meter.w);
        check("  a bar is a panel rather than a thin line, taller than a slider by far",
              panels[0].rect.h >= 4 * slider_for(ui, Ui::kRowMetroBeats).track.h);
        check("  they sit under the bars of the two numbers and above START",
              panels[0].rect.y > meter.y + meter.h &&
              panels[0].rect.y + panels[0].rect.h < tool_bands(ui)[3].y);
    }

    // The bottom panel is part of the window, not of the band Tab swaps: Load,
    // Practice and Settings keep their place and keep answering the mouse.
    check("the bottom panel keeps its buttons",
          ui.load_button().w > 0 && ui.practice_button().w > 0 &&
          ui.settings_button().w > 0 && ui.close_button().w > 0);
    check("  and Settings still opens over the tools", [&] {
        const SDL_Rect c = center_of(ui.settings_button());
        push_click(c.x, c.y);
        ui.run(0.1);
        bool open = ui.settings_open();
        const bool rows_are_settings = !ui.settings_rows().empty();
        push_key(SDLK_ESCAPE);
        ui.run(0.1);
        return open && rows_are_settings && !ui.settings_open() && ui.tools_open();
    }());
}

// ---------------------------------------------------------------- the numbers
// Typed, stepped and dragged: three ways to the same stored number, and the
// metronome following it while it runs.
static void test_numbers(Settings& settings, Ui& ui, Metronome& metro) {
    std::printf("\nSetting the numbers\n");

    auto click = [&](const SDL_Rect& r) {
        const SDL_Rect c = center_of(r);
        push_click(c.x, c.y);
        ui.run(0.1);
    };
    auto stepper = [&](Ui::Row row, int delta) {
        const Ui::Stepper s = stepper_for(ui, row, delta);
        if (s.rect.w == 0) {
            check("the stepper was laid out", false);
            return;
        }
        click(s.rect);
    };
    auto type = [&](const std::string& digits) {
        for (char ch : digits) {
            push_key(static_cast<SDL_Keycode>(ch));
            ui.run(0.05);
        }
    };

    settings.set_metro_bpm(100);
    settings.set_metro_beats(4);
    ui.run(0.2);

    stepper(Ui::kRowMetroBpm, +1);
    check_num("[+] on the tempo", ui.metro_bpm(), 101);
    stepper(Ui::kRowMetroBpm, -1);
    stepper(Ui::kRowMetroBpm, -1);
    check_num("[-] moves it back", ui.metro_bpm(), 99);
    stepper(Ui::kRowMetroBeats, +1);
    check_num("[+] on the meter", ui.metro_beats(), 5);

    // The ends of the ranges are held.  Typed past them, and stepped past them from
    // the end itself, the number stops rather than running out of the range.
    click(tool_bands(ui)[0]);  // the tempo's number
    type("250");
    push_key(SDLK_RETURN);
    ui.run(0.1);
    check_num("a typed tempo of 250 is accepted", ui.metro_bpm(), kMaxMetroBpm);
    stepper(Ui::kRowMetroBpm, +1);
    check_num("  and [+] at the top stops there", ui.metro_bpm(), kMaxMetroBpm);
    click(tool_bands(ui)[0]);
    type("30");
    push_key(SDLK_RETURN);
    ui.run(0.1);
    check_num("a typed tempo of 30 is accepted", ui.metro_bpm(), kMinMetroBpm);
    stepper(Ui::kRowMetroBpm, -1);
    check_num("  and [-] at the bottom stops there", ui.metro_bpm(), kMinMetroBpm);
    for (int i = 0; i < 13; ++i)
        stepper(Ui::kRowMetroBeats, +1);
    check_num("the meter stops at 13", ui.metro_beats(), kMaxMetroBeats);
    for (int i = 0; i < 13; ++i)
        stepper(Ui::kRowMetroBeats, -1);
    check_num("and at 1", ui.metro_beats(), kMinMetroBeats);

    // Typing: click the number, type it, Enter commits it.
    click(tool_bands(ui)[0]);
    type("135");
    check("a number being typed is not the value yet", ui.metro_bpm() != 135);
    push_key(SDLK_RETURN);
    ui.run(0.1);
    check_num("Enter commits the typed tempo", ui.metro_bpm(), 135);

    // A number past the range lands on its end rather than being refused.
    click(tool_bands(ui)[0]);
    type("999");
    push_key(SDLK_RETURN);
    ui.run(0.1);
    check_num("a typed tempo past 250 is clamped", ui.metro_bpm(), kMaxMetroBpm);

    // Clicking another row's number commits what was typed in the first, so a
    // half-typed number is never quietly thrown away by moving on.
    click(tool_bands(ui)[0]);
    type("120");
    click(tool_bands(ui)[1]);  // the meter's number, without pressing Enter
    check_num("the tempo typed so far was committed", ui.metro_bpm(), 120);
    type("7");  // half-typed, no Enter
    push_key(SDLK_ESCAPE);
    ui.run(0.1);
    check("Escape cancels a half-typed number instead of quitting",
          !ui.quitting() && ui.metro_beats() == kMinMetroBeats && ui.metro_bpm() == 120);

    // Sliders: a click sets the number to where it was clicked, at either end.
    const Ui::Slider bpm = slider_for(ui, Ui::kRowMetroBpm);
    check("the tempo has a slider of its own to click", bpm.track.w > 0);
    push_click(bpm.track.x, bpm.track.y + bpm.track.h / 2);
    ui.run(0.1);
    check("a click at the left end sets the lowest tempo", ui.metro_bpm() == kMinMetroBpm);
    push_click(bpm.track.x + bpm.track.w - 1, bpm.track.y + bpm.track.h / 2);
    ui.run(0.1);
    check("a click at the right end sets the highest", ui.metro_bpm() == kMaxMetroBpm);
    push_click(center_of(bpm.track).x, center_of(bpm.track).y);
    ui.run(0.1);
    check_num("a click at the middle sets the middle", ui.metro_bpm(),
              (kMinMetroBpm + kMaxMetroBpm) / 2.0);

    // And held: the number follows the mouse until the button is released, then
    // stays where it was left.
    const int bar_y = bpm.track.y + bpm.track.h / 2;
    push_button(SDL_MOUSEBUTTONDOWN, bpm.track.x + bpm.track.w / 2, bar_y);
    ui.run(0.05);
    const int grabbed = ui.metro_bpm();
    check("pressing the bar takes its value", grabbed > kMinMetroBpm && grabbed < kMaxMetroBpm);
    push_motion(bpm.track.x, bar_y);
    ui.run(0.05);
    check_num("dragging left takes the tempo down", ui.metro_bpm(), kMinMetroBpm);
    push_motion(bpm.track.x + bpm.track.w - 1, bar_y);
    ui.run(0.05);
    check_num("dragging right takes it up", ui.metro_bpm(), kMaxMetroBpm);
    push_button(SDL_MOUSEBUTTONUP, bpm.track.x + bpm.track.w - 1, bar_y);
    ui.run(0.1);
    const int released = ui.metro_bpm();
    push_motion(bpm.track.x, bar_y);
    ui.run(0.1);
    check_num("the bar is only held while the button is held", ui.metro_bpm(), released);

    // The bar and the number beside it are read from the one stored value, which is
    // what makes them agree: at either end of the range, and in between.
    auto bar_agrees = [&](Ui& win, Ui::Row row, const char* what) {
        const std::vector<Ui::Slider> sliders = win.tool_sliders();
        size_t at = sliders.size();
        for (size_t i = 0; i < sliders.size(); ++i)
            if (sliders[i].row == row)
                at = i;
        if (at == sliders.size()) {
            check("the bar is recorded for its row", false);
            return;
        }
        const Ui::Slider& s = sliders[at];
        const int value = row == Ui::kRowMetroBpm ? win.metro_bpm() : win.metro_beats();
        const double want = (value - s.min) / double(std::max(1, s.max - s.min));
        check_near(what, s.fill.w / double(std::max(1, s.track.w - 1)), want, 0.02);
    };

    for (const int bpm : {kMinMetroBpm, 140, kMaxMetroBpm}) {
        click(tool_bands(ui)[0]);
        type(std::to_string(bpm));
        push_key(SDLK_RETURN);
        ui.run(0.1);
        bar_agrees(ui, Ui::kRowMetroBpm, "the tempo bar says what the tempo says");
    }
    click(tool_bands(ui)[1]);
    type("7");
    push_key(SDLK_RETURN);
    ui.run(0.1);
    bar_agrees(ui, Ui::kRowMetroBeats, "the meter bar says what the meter says");

    // The bars under the sliders are the meter drawn out, so a new meter is a new
    // number of bars, and a bar of one beat is as wide as the panel.
    check("seven beats, seven bars", ui.tool_panels().size() == 7);
    click(tool_bands(ui)[1]);
    type("1");
    push_key(SDLK_RETURN);
    ui.run(0.1);
    check("one beat, one bar filling the panel",
          ui.tool_panels().size() == 1 &&
          ui.tool_panels()[0].rect.w == slider_for(ui, Ui::kRowMetroBeats).track.w);
    click(tool_bands(ui)[1]);
    type("13");
    push_key(SDLK_RETURN);
    ui.run(0.1);
    check("thirteen beats, thirteen bars, none of them narrow",
          ui.tool_panels().size() == 13 && ui.tool_panels()[0].rect.w >= 14);
    click(tool_bands(ui)[1]);
    type("7");
    push_key(SDLK_RETURN);
    ui.run(0.1);

    // 'half' and 'double' beside the tempo's number are the octave below and the octave
    // above in one press, which is the answer to a tempo read an octave out.  Each one is
    // quiet at the end of the range it would have to run past, so it is not reported as a
    // thing to click at all.
    auto box = [&](Ui::Row which) {
        for (const Ui::OctaveBox& b : ui.tool_boxes())
            if (b.row == which) {
                click(b.rect);
                return true;
            }
        return false;
    };
    click(tool_bands(ui)[0]);
    type("120");
    push_key(SDLK_RETURN);
    ui.run(0.1);
    check("both boxes answer in the middle of the range", ui.tool_boxes().size() == 2);
    check("half takes the tempo an octave down", box(Ui::kRowMetroHalf));
    check_num("  120 to 60", ui.metro_bpm(), 60);
    box(Ui::kRowMetroDouble);
    box(Ui::kRowMetroDouble);
    check_num("double takes it back, and past where it started", ui.metro_bpm(), 240);
    click(tool_bands(ui)[0]);
    type("250");
    push_key(SDLK_RETURN);
    ui.run(0.1);
    check("double goes quiet at the top of the range", !box(Ui::kRowMetroDouble));
    check_num("  and the tempo stays put", ui.metro_bpm(), kMaxMetroBpm);
    check("half still answers there", box(Ui::kRowMetroHalf));
    check_num("  250 to 125", ui.metro_bpm(), 125);
    click(tool_bands(ui)[0]);
    type("30");
    push_key(SDLK_RETURN);
    ui.run(0.1);
    check("half goes quiet at the bottom", !box(Ui::kRowMetroHalf));
    check("double still answers there", box(Ui::kRowMetroDouble));
    check_num("  30 to 60", ui.metro_bpm(), 60);
    click(tool_bands(ui)[0]);
    type("101");
    push_key(SDLK_RETURN);
    ui.run(0.1);
    box(Ui::kRowMetroHalf);
    check_num("an odd tempo halves to the nearest whole beat", ui.metro_bpm(), 51);
    click(tool_bands(ui)[0]);
    type("120");
    push_key(SDLK_RETURN);
    ui.run(0.1);

    // A running metronome takes a new number on, it is not restarted by it.
    settings.set_metro_bpm(120);
    ui.run(0.2);
    click(tool_bands(ui)[3]);  // START
    check("START runs the click", metro.running());
    stepper(Ui::kRowMetroBpm, +1);
    check("a new tempo while it runs keeps it running", metro.running());
    check_num("  and the metronome takes it", metro.bpm(), 121);
    stepper(Ui::kRowMetroBeats, +1);  // the meter was typed to 7 above
    check_num("  the meter too", metro.beats(), 8);
    push_key(SDLK_SPACE);
    ui.run(0.1);
    check("Space stops it", !metro.running());
}

// ---------------------------------------------------------------- tap tempo
// The tempo a hand is keeping, measured from the taps themselves.
static void test_tap(Settings& settings, Ui& ui) {
    std::printf("\nTap tempo\n");

    const SDL_Rect band = center_of(tool_bands(ui)[2]);  // the 'Tap tempo' button
    std::vector<std::chrono::steady_clock::time_point> taps;

    auto tap = [&](int ms) {
        sleep_ms(ms);
        taps.push_back(std::chrono::steady_clock::now());
        push_click(band.x, band.y);
        ui.run(0.001);
    };
    auto gaps_from = [&](size_t first) {
        std::vector<double> out;
        for (size_t i = first + 1; i < taps.size(); ++i)
            out.push_back(std::chrono::duration<double>(taps[i] - taps[i - 1]).count());
        return out;
    };
    auto bpm_of = [&](const std::vector<double>& gaps) {
        double total = 0.0;
        for (double g : gaps)
            total += g;
        return gaps.empty() ? 0.0 : 60.0 / (total / double(gaps.size()));
    };
    const auto tapped_bpm = [&](size_t first) { return bpm_of(gaps_from(first)); };

    settings.set_metro_bpm(100);
    ui.run(0.2);

    // A gap this long is somebody starting a row of taps, not one very slow beat.
    tap(2700);
    check("one tap holds no gap, so nothing moves yet", ui.metro_bpm() == 100);
    tap(500);
    check_near("two taps apart give the tempo of that gap", ui.metro_bpm(), tapped_bpm(0), 6);

    // A burst at a new tempo replaces the old taps rather than averaging into them.
    tap(2700);
    const size_t burst = taps.size() - 1;
    for (int i = 0; i < 3; ++i)
        tap(300);
    check_near("a fresh burst of taps gives its own tempo", ui.metro_bpm(), tapped_bpm(burst), 12);

    // One hesitation inside a steady row is left out of the average instead of
    // dragging the tempo down.  The window is not told which gap is the hesitation.
    settings.set_metro_bpm(100);
    taps.clear();
    tap(2700);  // starting again: what came before is not part of this row
    tap(300);
    tap(300);
    tap(900);  // the hesitation
    tap(300);
    const std::vector<double> every = gaps_from(0);
    std::vector<double> even;
    for (double g : every)
        if (g < 0.5)  // the hesitation was asked for at nine tenths of a second
            even.push_back(g);
    check("the row was tapped as it was asked for", even.size() == 3 && every.size() == 4);
    check_near("a hesitation is not counted as a beat", ui.metro_bpm(), bpm_of(even), 12);
    check("  it is nearer the steady taps than to every gap",
          std::fabs(ui.metro_bpm() - bpm_of(every)) > 20.0);
}

// ---------------------------------------------------------------- the click
// Two shapes of the window: nothing loaded, where the metronome has to stand on its
// own output; and a file open, where the card is handed over.
static void test_no_file(Ui& ui, Metronome& metro) {
    std::printf("\nThe click with no file\n");

    const SDL_Rect start = center_of(tool_bands(ui)[3]);
    push_click(start.x, start.y);
    ui.run(0.2);
    check("START runs with no file loaded", metro.running());
    check("  and the window is none the worse for it", !ui.quitting() && ui.tools_open());

    // The harness metronome has no sound card to feed, so its frames are asked for
    // the way a card asks for them: block by block, while the window keeps drawing.
    const unsigned long before = metro.clicks();
    const unsigned int block = 512;  // the same block size outputtest.cpp uses
    std::vector<float> frames(size_t(block) * kMetroChannels, 0.0f);
    bool sounded = false;
    for (int i = 0; i < metro.sample_rate() / int(block); ++i) {
        metro.render(frames.data(), block);
        for (float f : frames)
            if (f != 0.0f)
                sounded = true;
        if (i % 20 == 0)
            ui.run(0.01);  // the panel is still being drawn while the click runs
    }
    check("  and its clock produces clicks", metro.running() && metro.clicks() > before);
    check("  and the clicks it counted are samples", sounded);

    push_key(SDLK_SPACE);
    ui.run(0.1);
    check("Space stops it there too", !metro.running());

    // The bars under the sliders belong to the click: none of them lit while it is
    // stopped, and while it runs the lit bar is the beat whose click is being sounded,
    // so the light walks along the row at the tempo and returns to the first bar at the
    // start of every bar.
    check("no bar is lit while the click is stopped", ui.lit_beat() < 0);
    push_click(start.x, start.y);
    ui.run(0.1);
    const int beats = ui.metro_beats();
    std::set<int> lit;
    bool along_the_row = true;
    for (int i = 0; i < 4 * (metro.sample_rate() / int(block)); ++i) {
        metro.render(frames.data(), block);
        const int beat = ui.lit_beat();
        if (beat >= 0) {
            if (beat >= beats) along_the_row = false;
            lit.insert(beat);
        }
        if (i % 20 == 0)
            ui.run(0.01);  // drawn while it runs, the way the window draws it
    }
    check("the lit bar is one of the bars while it runs", along_the_row);
    check("  every beat in the bar gets its own light", lit.size() == size_t(beats));
    push_key(SDLK_SPACE);
    ui.run(0.1);
    check("  and none is left lit when it is stopped", ui.lit_beat() < 0);

    // With the band open Space is the START button's key rather than play/pause, which
    // is the only way to start the click from the keyboard at all.
    // 'Get song BPM' with nothing loaded is dim for a reason: it has no waveform to read,
    // so it leaves the tempo where it is and it certainly does not start the click.
    const int tempo_before = ui.metro_bpm();
    push_click(center_of(tool_bands(ui)[4]).x, center_of(tool_bands(ui)[4]).y);
    ui.run(0.1);
    check("Get song BPM does nothing with no file", ui.metro_bpm() == tempo_before);
    push_key(SDLK_b);
    ui.run(0.1);
    check("  and neither does B", ui.metro_bpm() == tempo_before && !metro.running());

    push_key(SDLK_SPACE);
    ui.run(0.1);
    check("Space runs it too, with nothing loaded", metro.running());
    push_key(SDLK_SPACE);
    ui.run(0.1);
    check("  and Space again stops it", !metro.running());
    check("  a run started from the keyboard stops from the keyboard too", !metro.running());
}

// ---------------------------------------------------------------- the practice ramp
// `p` in the band is the switch the bottom panel's Practice button is, and the click
// practises with the same number: what it adds per bar is that many BPM rather than
// that many percent.  The ladder belongs to the run - the tempo that was set is what
// a bar begins from, what STOP goes back to, and what the settings still hold.
static void test_practice(Ui& ui, Settings& settings, Metronome& metro) {
    std::printf("\nPractising with the click\n");

    const int base = 120, step = 3;
    settings.set_metro_bpm(base);
    settings.set_metro_beats(4);
    settings.set_practice_step_pct(step);
    if (!ui.tools_open()) {
        push_key(SDLK_TAB);
        ui.run(0.2);
    }
    check("the band is open for this part", ui.tools_open());
    check("practice starts out off", !ui.practice_mode() && !metro.practice_mode());

    push_key(SDLK_p);
    ui.run(0.1);
    check("p puts the click in practice mode", ui.practice_mode() && metro.practice_mode());
    check_num("  with the settings' own number, as BPM a bar", metro.practice_step_bpm(), step);

    push_key(SDLK_SPACE);  // START
    ui.run(0.1);
    check("the run begins at the tempo it was set to",
          metro.running() && metro.bpm() == base && metro.base_bpm() == base);
    check("  on the first bar of the ladder", metro.practice_rep() == 1 && ui.practice_rep() == 1);

    // Bar by bar, each one asked for block by block the way a sound card asks for it.
    // A bar is pumped whole, plus the block its closing downbeat needs to land in, so
    // what is being read every time is the tempo of the bar playing now.
    const unsigned int block = 512;
    std::vector<float> frames(size_t(block) * kMetroChannels, 0.0f);
    auto pump_bar = [&](int bpm) {
        const double bar = double(metro.sample_rate()) * 60.0 / bpm * metro.beats();
        for (int i = 0; i < int(bar / block) + 2; ++i)
            metro.render(frames.data(), block);
    };

    int want = base;
    for (int rep = 1; rep <= 4; ++rep) {
        pump_bar(want);
        want = std::min(kMaxMetroBpm, base + step * rep);
        char what[64];
        std::snprintf(what, sizeof what, "bar %d runs at %d BPM", rep + 1, want);
        check(what, metro.bpm() == want);
        check("  and the panel reads the bar it is on", ui.practice_rep() == metro.practice_rep());
    }

    push_key(SDLK_SPACE);  // STOP
    ui.run(0.1);
    check("Space stops it on the rung it climbed to", !metro.running());
    check("  and puts the set tempo back", metro.bpm() == base && metro.base_bpm() == base);
    check("  the ramp is transient: the settings hold the tempo it started at",
          settings.metro_bpm() == base);
    check("  and the panel goes quiet about the bar", ui.practice_rep() == 0);

    push_key(SDLK_SPACE);  // START again: the ladder is a new one, from the same beginning
    ui.run(0.1);
    check("the next run starts the ladder over from the set tempo",
          metro.running() && metro.bpm() == base && metro.practice_rep() == 1);
    pump_bar(base);
    check("  and walks on from there", metro.bpm() == base + step);
    push_key(SDLK_SPACE);
    ui.run(0.1);

    // Practice off is the click holding the tempo it was given, ladder aside.
    push_key(SDLK_p);
    ui.run(0.1);
    check("p again takes practice out of it", !ui.practice_mode() && !metro.practice_mode());
    push_key(SDLK_SPACE);  // START
    ui.run(0.1);
    check_num("  with no bar count to report", metro.practice_rep(), 0);
    for (int rep = 1; rep <= 3; ++rep)
        pump_bar(base);
    check("  the click holds the tempo it was set to", metro.bpm() == base);
    push_key(SDLK_SPACE);
    ui.run(0.1);
    check("  and stops there", !metro.running() && metro.bpm() == base);

    // Started once more and left going: the harness closing the window is what has to
    // put the click away, which is the next check in main().
    push_key(SDLK_SPACE);  // START
    ui.run(0.1);
    check("the click is left running for the window to take care of", metro.running());
}

static void test_with_file(const std::string& data) {
    std::printf("\nThe click and a file\n");

    const std::string path = tmp("-file.json");
    Settings settings(path);
    std::shared_ptr<Player> player;
    AudioData loaded;

    auto loader = [&](const std::string& p, std::string& error) -> Player* {
        AudioData decoded;
        try {
            decoded = load_audio(p);
        } catch (const std::exception& ex) {
            error = ex.what();
            return nullptr;  // the file already showing is left alone
        }
        player.reset();  // first: the old player holds a reference to `loaded`
        loaded = std::move(decoded);
        player.reset(new Player(loaded, /*no_audio=*/true));
        error.clear();
        return player.get();
    };

    Metronome metro(kMetroSampleRate, /*no_audio=*/true);
    Ui ui(settings, "tools harness");  // the file arrives through the loader, as in main.cpp
    ui.set_metronome(&metro);
    ui.set_loader(loader);
    std::string error;
    check("a file is open for this part", ui.open_file(data, error) && ui.has_file());
    player->attach_settings(&settings, Settings::key_for(data));

    ui.run(0.2);
    push_key(SDLK_SPACE);  // the file playing
    ui.run(0.2);
    check("the file is playing before the click", player->is_playing());

    push_key(SDLK_TAB);
    ui.run(0.2);
    // A file gives up playing on the way into the tools rather than when the click
    // starts, so the click is never sounding under a song nobody asked to quiet: the
    // bands take turns at the card.  Giving up playing is not giving up the card, so
    // the file keeps its output until the click actually needs it.
    check("Tab pauses a playing file", !player->is_playing());
    check("  without taking the card from it yet", !player->output_paused());
    const double kept = player->current_logical_time();
    ui.run(0.2);
    check("  and holds its place while the band is open",
          std::fabs(player->current_logical_time() - kept) < 1e-9);
    auto click = [&](size_t i) {
        const SDL_Rect c = center_of(tool_bands(ui)[i]);
        push_click(c.x, c.y);
        ui.run(0.1);
    };

    click(3);  // START
    check("START runs the click with a file open", metro.running());
    check("the file is not playing while it runs", player && !player->is_playing());
    check("the file has given up the output", player && player->output_paused());
    const double held = player->current_logical_time();
    ui.run(0.3);  // the click sounding for a third of a second
    check("the file keeps its place while the click runs",
          std::fabs(player->current_logical_time() - held) < 1e-9);
    check("the tools panel is still open", ui.tools_open());

    push_key(SDLK_SPACE);
    ui.run(0.1);
    check("Space stops the click", !metro.running());
    check("  and takes the output back for the file", !player->output_paused());
    check("  without starting the file playing", !player->is_playing());
    check("  and keeps the panel open", ui.tools_open());

    // ...and Space on that band is still the button, not play/pause: the song stays
    // where the click left it and the click runs again in its place.
    push_key(SDLK_SPACE);
    ui.run(0.1);
    check("Space on the band runs the click rather than the file",
          metro.running() && !player->is_playing());
    check("  the card goes back to the metronome", player->output_paused());
    push_key(SDLK_SPACE);
    ui.run(0.1);
    check("  and stops again", !metro.running() && !player->is_playing());

    // The click does not follow the panel out of sight.
    click(3);
    check("and the click starts again", metro.running());
    check("  the file is still paused under it", !player->is_playing());
    push_key(SDLK_TAB);
    ui.run(0.2);
    check("Tab takes the waveform back", !ui.tools_open());
    check("  and stops the click on the way", !metro.running());
    check("  the file was left paused rather than resumed", !player->is_playing());
    push_key(SDLK_SPACE);  // Space is play/pause again over the waveform
    ui.run(0.2);
    check("the file plays again only once the waveform is back", player->is_playing());

    // A file being opened takes the sound card, so the click is put away first.
    push_key(SDLK_TAB);  // the band again, with the file now playing
    ui.run(0.2);
    click(3);
    check("the click is running before a file is opened", metro.running());
    check("  over a file that was playing when it started", player && !player->is_playing());
    check("opening another file answers", ui.open_file(data, error));
    check("  and stops the click", !metro.running());
    check("  the new file has the output", !player->output_paused());
}

// ---------------------------------------------------------------- reading a tempo from a song
// The button beside START, and B as its key: one drum kit synthesised at a known tempo is
// opened as though it had come off a disk, and the answer is what it does to the number the
// click runs at - nothing else.  The numbers these checks hold are the ones bpmtest.cpp
// measures the detector against: the kit at 128 BPM reads 127.9 whatever the click was
// running at, and the kit at 96 BPM reads 96.2 or 192.0 according to the tempo already set.
static void test_song_bpm(const std::string& data) {
    std::printf("\nReading a tempo out of the song\n");

    const std::string path = tmp("-bpm.json");
    const std::string kit_path = tmp("-kit.wav");  // never written: the loader makes the audio
    Settings settings(path);
    std::shared_ptr<Player> player;
    AudioData loaded;

    // What the loader builds for `kit_path`, so one harness can open either a real file or
    // a kit at a tempo the checks know.
    double synth_bpm = 128.0;
    double synth_seconds = 12.0;
    double synth_delay = 0.0;  // silence in front of the kit, to put it further into a song
    auto loader = [&](const std::string& p, std::string& error) -> Player* {
        AudioData decoded;
        if (p == kit_path) {
            static const int bar8[8] = {1 | 4, 4, 2 | 4, 4, 1 | 4, 4, 2 | 4, 4};
            decoded.samples = kit(synth_bpm, synth_seconds, 4, 8, bar8);
            decoded.samples.insert(decoded.samples.begin(),
                                   static_cast<size_t>(synth_delay * kKitRate), 0.0f);
            decoded.sample_rate = kKitRate;
            decoded.channels = 1;
        } else {
            try {
                decoded = load_audio(p);
            } catch (const std::exception& ex) {
                error = ex.what();
                return nullptr;  // the file already showing is left alone
            }
        }
        player.reset();  // first: the old player holds a reference to `loaded`
        loaded = std::move(decoded);
        player.reset(new Player(loaded, /*no_audio=*/true));
        error.clear();
        return player.get();
    };

    Metronome metro(kMetroSampleRate, /*no_audio=*/true);
    Ui ui(settings, "reading harness");
    ui.set_metronome(&metro);
    ui.set_loader(loader);

    auto open_kit = [&](double bpm, double seconds = 12.0, double delay = 0.0) {
        synth_bpm = bpm;
        synth_seconds = seconds;
        synth_delay = delay;
        std::string error;
        const bool opened = ui.open_file(kit_path, error);
        if (opened)
            player->attach_settings(&settings, Settings::key_for(kit_path));
        if (!ui.tools_open()) {
            push_key(SDLK_TAB);
            ui.run(0.2);
        }
        ui.run(0.2);
        return opened;
    };
    auto read_it = [&] {
        const SDL_Rect c = center_of(tool_bands(ui)[4]);
        push_click(c.x, c.y);
        ui.run(0.3);  // the reading itself is done in the click, but the panel redraws too
    };

    check("a kit is open for this part", open_kit(128.0));

    // The tempo it writes is the kit's own, and it is the only thing it writes: no click
    // starts, the file is left as it was, and the panel stays open.
    settings.set_metro_bpm(100);
    ui.run(0.2);
    read_it();
    check_num("Get song BPM sets the tempo the kit is keeping", settings.metro_bpm(), 128);
    check("  without starting the click", !metro.running());
    check("  and without touching the file", !player->is_playing());
    check("  the panel is still the band it was", ui.tools_open());
    check("  and the reading is the one said back",
          ui.song_bpm().bpm > 127.0 && ui.song_bpm().bpm < 129.0);

    // The half or double question, answered by the tempo that was already running: the kit
    // at 96 BPM strikes twice a beat, so 96 and 192 both explain the striking, and at 190
    // BPM already set the reading says 192.  B is the same button.
    check("the kit is replaced by one at 96 BPM", open_kit(96.0));
    settings.set_metro_bpm(190);
    ui.run(0.2);
    push_key(SDLK_b);
    ui.run(0.3);
    check_num("B reads it too, at the tempo the click was set to", settings.metro_bpm(), 192);
    settings.set_metro_bpm(100);
    ui.run(0.2);
    read_it();
    check_num("  and at a lower one it reads the other grain", settings.metro_bpm(), 96);

    // A song that only starts keeping time later on is read a piece at a time, so a kit
    // dropped 30 s into a silent song is still found - and the reading says which piece of
    // the song it came from.  A kit from the first second says no place at all.
    check("a 12s kit 30 s into a silent song opens", open_kit(128.0, 12.0, 30.0));
    settings.set_metro_bpm(100);
    ui.run(0.2);
    read_it();
    check_num("  a kit 30 s into a quiet song is found anyway", settings.metro_bpm(), 128);
    check("  the reading names the part it came from", ui.song_bpm_span() == " at 0:30");
    check("  and still starts nothing", !metro.running() && !player->is_playing());
    check("the same kit from the first second opens", open_kit(128.0, 12.0, 0.0));
    settings.set_metro_bpm(100);
    ui.run(0.2);
    read_it();
    check_num("  it is read from where it starts", settings.metro_bpm(), 128);
    check("  and a reading from the start names no place", ui.song_bpm_span().empty());

    // A song with no beat in it is no answer: the number stays exactly where it was.
    settings.set_metro_bpm(111);
    std::string error;
    check("a fixture with no beat in it opens", ui.open_file(data, error));
    if (!ui.tools_open()) {
        push_key(SDLK_TAB);
        ui.run(0.2);
    }
    ui.run(0.2);
    read_it();
    check("a song with no beat in it leaves the tempo alone", settings.metro_bpm() == 111);
    check("  the reading says so rather than guessing", ui.song_bpm().bpm <= 0.0);

    // What was read belongs to the file it was read out of: opening another one puts the
    // band's own hint line back, while the tempo the previous file set stays - it is a
    // number of the metronome, saved, not something the file still holds.
    check("the kit opens again over that fixture", open_kit(128.0));
    check("  the reading of the fixture is gone", ui.song_bpm().frames <= 0);
    check("  and the tempo it left behind is still the tempo", settings.metro_bpm() == 111);

    // The reading belongs to the row it sets: nothing was started, so nothing has to be
    // put away when the harness lets go of the window.
    check("nothing was started on the way", !metro.running());
}

int main(int argc, char** argv) {
    (void)argc;
    load_audio(argv[1]);  // the fixture has to decode, as it does in every other harness

    Metronome metro(kMetroSampleRate, /*no_audio=*/true);
    {
        const std::string path = tmp("-panel.json");
        Settings settings(path);
        // The shape the panel has to work in at all: a window with nothing loaded.
        Ui ui(settings, "no file");
        ui.set_metronome(&metro);

        test_panel(ui);
        test_numbers(settings, ui, metro);
        test_tap(settings, ui);
        test_no_file(ui, metro);
        test_practice(ui, settings, metro);
    }  // ~Ui runs here, with the click still sounding: the window owns that stop

    check("the window closing stops the click", !metro.running());
    test_with_file(argv[1]);
    test_song_bpm(argv[1]);

    std::printf("%s\n", failures ? "FAILURES" : "all tools checks passed");
    return failures ? 1 : 0;
}