// SPDX-License-Identifier: GPL-2.0-or-later
// SPDX-FileCopyrightText: 2026 Ivan Arsic
#include "ui.h"
#include "appicon.h"
#include "appinfo.h"
#include "filepicker.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>

namespace {

SDL_Color rgb(int r, int g, int b, int a = 255) {
    return SDL_Color{static_cast<Uint8>(r), static_cast<Uint8>(g),
                     static_cast<Uint8>(b), static_cast<Uint8>(a)};
}

// How quiet a row drawn for something this run does not use looks: the percent of the
// panel's own face mixed into each of the row's live colours.  The one case it is drawn
// for is the tools panel's "BPM practice cap" row with practice mode off - a click that runs at
// one tempo never reaches a ceiling, so the row is kept in place and drawn quiet rather
// than hidden - and it dims that row's label, number, steppers and bar together.  0
// leaves the row as lit as the rows beside it, 100 buries it in the panel.
constexpr int kRowDimPercent = 77;
// ...mixed into this: the colour every panel in the window is filled with.
constexpr SDL_Color kPanelFace{24, 26, 32, 255};

// A live colour as a quiet row draws it.  The colour itself is kept, only its distance
// from the panel shrinks, so a dimmed row is recognisably the row beside it.
SDL_Color dimmed(SDL_Color live) {
    return rgb(live.r + (kPanelFace.r - live.r) * kRowDimPercent / 100,
               live.g + (kPanelFace.g - live.g) * kRowDimPercent / 100,
               live.b + (kPanelFace.b - live.b) * kRowDimPercent / 100);
}

// The font list is tried in order.  On Windows the system fonts are named
// directly (C:\Windows\Fonts, which every Windows since Vista has); Consolas is
// what the layout is designed for and Courier New is the fallback that is always
// there.  On Linux Consolas is only present where it was installed, so the free
// monospace fonts follow.  Override with WAVEFORM_FONT / WAVEFORM_FONT_BOLD.
TTF_Font* open_font(const char* env_var, const char* const* candidates) {
    const char* env = std::getenv(env_var);
    if (env && *env) {
        TTF_Font* f = TTF_OpenFont(env, 18);
        if (f)
            return f;
    }
    for (const char* const* p = candidates; *p; ++p) {
        TTF_Font* f = TTF_OpenFont(*p, 18);
        if (f)
            return f;
    }
    return nullptr;
}

const char* const kRegularFonts[] = {
    // Consolas first where it is actually installed, then fall back to the
    // monospace font Windows always ships, then to the free ones.
    "C:/Windows/Fonts/consola.ttf",   // Consolas
    "C:/Windows/Fonts/consol.ttf",    // Consolas under some emulators
    "C:/Windows/Fonts/cour.ttf",      // Courier New
    "/usr/share/fonts/truetype/msttcorefonts/Consolas.ttf",
    "/usr/share/fonts/truetype/consolas/Consolas.ttf",
    "/usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf",
    "/usr/share/fonts/truetype/liberation/LiberationMono-Regular.ttf",
    "/usr/share/fonts/truetype/freefont/FreeMono.ttf",
    "/usr/share/fonts/truetype/noto/NotoSansMono-Regular.ttf",
    "/usr/share/fonts/truetype/droid/DroidSansMono.ttf",
    nullptr,
};

const char* const kBoldFonts[] = {
    "C:/Windows/Fonts/consolab.ttf",  // Consolas Bold
    "C:/Windows/Fonts/consolb.ttf",
    "C:/Windows/Fonts/courbd.ttf",    // Courier New Bold
    "/usr/share/fonts/truetype/msttcorefonts/Consolas-Bold.ttf",
    "/usr/share/fonts/truetype/msttcorefonts/consolab.ttf",
    "/usr/share/fonts/truetype/consolas/Consolas-Bold.ttf",
    "/usr/share/fonts/truetype/dejavu/DejaVuSansMono-Bold.ttf",
    "/usr/share/fonts/truetype/liberation/LiberationMono-Bold.ttf",
    "/usr/share/fonts/truetype/freefont/FreeMonoBold.ttf",
    "/usr/share/fonts/truetype/noto/NotoSansMono-Bold.ttf",
    "/usr/share/fonts/truetype/droid/DroidSansMono.ttf",
    nullptr,
};

// "+X.Y st" when the pitch has a fractional part, "+X st" otherwise.
std::string pitch_text(double pitch) {
    char buf[64];
    if (pitch != 0 && pitch != std::nearbyint(pitch))
        std::snprintf(buf, sizeof(buf), "%+.1f st", pitch);
    else
        std::snprintf(buf, sizeof(buf), "%+.0f st", pitch);
    return buf;
}

// A place in the song, named the way the waveform names a place: 1:04 for sixty-four
// seconds, 0:07 for seven.
std::string clock_text(double seconds) {
    const int whole = static_cast<int>(std::lround(seconds));
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%d:%02d", whole / 60, whole % 60);
    return buf;
}

// Opening size: 75% of the primary display's width and 50% of its height.  A
// display that cannot be measured leaves the 1280x720 fallback from ui.h; the
// same floor PageDown stops at applies here.
constexpr double kWidthFraction = 0.75;
constexpr double kHeightFraction = 0.50;
constexpr int kFallbackWidth = 1280, kFallbackHeight = 720;
constexpr int kMinWidth = 600, kMinHeight = 560;

// Modal overlays: the air the window keeps around a box, and the gaps the help
// table and the settings panel put between their text.  A box is as wide as its
// text plus these gaps, which is what keeps labels and hints at their natural
// size instead of squeezed into whatever is left over.
constexpr int kModalMarginX = 24, kModalMarginY = 20;
constexpr int kHelpPadLeft = 24, kHelpPadRight = 20;
constexpr int kHelpHead = 55;              // the title band, above the first row
constexpr int kHelpTail = 20;              // air below the last row
constexpr int kHelpKeyGap = 20;            // a key to its description
constexpr int kHelpKeyGapFloor = 8;        // the gap gives way before text does
constexpr int kHelpMinDesc = 120;          // a description column never gets narrower
constexpr int kHelpScrollW = 12;           // the scrollbar, drawn when rows are left out
constexpr int kHelpScrollMinThumb = 24;    // a thumb shorter than this is too thin to grab
constexpr int kSettingsPadLeft = 30, kSettingsPadRight = 20;
constexpr int kSettingsLabelGap = 25;      // a label to its ON/OFF value
constexpr int kSettingsValueGap = 25;      // a value to the hint beside it

// The display a window opens on.  The dummy video driver the offline tests use
// reports a stand-in display rather than a real one, so a window sized from it
// would match no screen that exists.
bool primary_display(SDL_Rect& out) {
    const char* driver = SDL_GetCurrentVideoDriver();
    if (driver && std::strcmp(driver, "dummy") == 0)
        return false;
    if (SDL_GetDisplayBounds(0, &out) != 0 || out.w <= 0 || out.h <= 0)
        return false;
    return true;
}

// Is any part of this window still on a connected display?  A remembered
// position goes stale when a monitor is unplugged or the resolution changes,
// and a window entirely off-screen cannot be dragged back.  Unlike the size,
// every display SDL reports counts here: the question is only whether the
// window is reachable at all.
bool position_visible(int x, int y, int width, int height) {
    const int displays = SDL_GetNumVideoDisplays();
    for (int i = 0; i < displays; ++i) {
        SDL_Rect b{};
        if (SDL_GetDisplayBounds(i, &b) != 0)
            continue;
        if (x < b.x + b.w && x + width > b.x && y < b.y + b.h && y + height > b.y)
            return true;
    }
    return false;
}

}  // namespace

Ui::Ui(Player& player, Settings& settings, const std::string& title)
    : player_(&player), settings_(&settings) {
    init(title);
}

// The same window with nothing loaded: draw() shows an empty waveform area and
// the "Load" button is what fills it in.
Ui::Ui(Settings& settings, const std::string& title)
    : player_(nullptr), settings_(&settings) {
    init(title);
}

void Ui::init(const std::string& title) {
    title_ = title;

    if (SDL_Init(SDL_INIT_VIDEO) != 0)
        throw std::runtime_error(std::string("SDL_Init failed: ") + SDL_GetError());
    if (TTF_Init() != 0)
        throw std::runtime_error(std::string("TTF_Init failed: ") + SDL_GetError());

    font_ = open_font("WAVEFORM_FONT", kRegularFonts);
    font_bold_ = open_font("WAVEFORM_FONT_BOLD", kBoldFonts);
    if (!font_)
        font_ = font_bold_;  // last resort: same font for both
    if (!font_)
        throw std::runtime_error("Could not open a monospace TrueType font");
    if (!font_bold_)
        font_bold_ = font_;

    default_window_size();
    window_ = SDL_CreateWindow(window_title().c_str(),
                               SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
                               width_, height_, SDL_WINDOW_RESIZABLE);
    if (!window_)
        throw std::runtime_error(std::string("SDL_CreateWindow failed: ") +
                                 SDL_GetError());
    set_window_icon();

    // "Remember window" puts back the size and place the last session had,
    // before anything looks at the window's size.
    restore_window_geometry();

    renderer_ = SDL_CreateRenderer(window_, -1, SDL_RENDERER_ACCELERATED);
    if (!renderer_)
        renderer_ = SDL_CreateRenderer(window_, -1, SDL_RENDERER_SOFTWARE);
    if (!renderer_)
        throw std::runtime_error(std::string("SDL_CreateRenderer failed: ") +
                                 SDL_GetError());

    // Draw in window-sized coordinates: a window manager or HiDPI scaling may
    // hand us a different drawable size, and SDL scales logical -> output.
    int w = width_, h = height_;
    SDL_GetWindowSize(window_, &w, &h);
    if (w > 100 && h > 100) {
        width_ = w;
        height_ = h;
    }
    SDL_RenderSetLogicalSize(renderer_, width_, height_);

    view_start_ = 0.0;
    view_duration_ = file_duration();
}

void Ui::set_player(Player* player) {
    player_ = player;
    // A new file has its own length, waveform cache, and view.
    view_start_ = 0.0;
    view_duration_ = file_duration();
    columns_count_ = 0;
    wf_cache_valid_ = false;
    wf_cache_width_ = 0;
    wf_cache_start_ = 0.0;
    wf_cache_duration_ = 0.0;
    // Practice mode is a state of the window rather than of the file: opening
    // another one picks it up again, with a ladder starting at the speed the new
    // file plays at.  A half-typed number belongs to the file it was typed over.
    if (player_)
        player_->set_practice(practice_on_, settings_->practice_step_pct(),
                              settings_->practice_max_pct());
    cancel_edit();
    // A measured tempo belongs to the file it was measured from, so another file gets
    // the hint line back rather than a number that came out of the one before it.
    song_bpm_ = TempoGuess{};
    song_bpm_was_ = 0;
    SDL_SetWindowTitle(window_, window_title().c_str());
}

std::string Ui::window_title() const {
    return std::string(kAppName) + " - " + title_;
}

// The size a display of this shape gets: 75% of its width and 50% of its height,
// and never smaller than the panel needs.  Both halves come straight from the
// display: three quarters of a screen wide and half of it high is a shape the
// screen decides, not a fixed 16:9.  Split out of Ui::default_window_size() so
// the arithmetic can be checked without a display in front of it.
SDL_Rect window_size_for(int screen_w, int screen_h) {
    // SDL_Rect is {x, y, w, h}: fill it in place rather than brace-init three
    // values into it.
    SDL_Rect size{};
    size.w = std::max(kMinWidth, static_cast<int>(screen_w * kWidthFraction));
    size.h = std::max(kMinHeight, static_cast<int>(screen_h * kHeightFraction));
    return size;
}

// Is a size kept in the settings file usable on the screen it is being restored
// on?  Over the size of the whole screen it was kept on a bigger monitor, and a
// window that does not fit is neither usable nor draggable back in.  A size under
// the floor was left by an older build: it is worth restoring, raised to the floor
// by restore_window_geometry() rather than thrown away with the size the display
// would have given instead.  A screen_w of zero means the display could not be
// measured, which leaves only the overshoot test.
bool remembered_size_usable(int width, int height, int screen_w, int screen_h) {
    if (width <= 0 || height <= 0)
        return false;
    if (screen_w <= 0 || screen_h <= 0)
        return true;
    return width <= screen_w && height <= screen_h;
}

// A modal box keeps the size its text needs when the window can show all of it
// and shrinks to the window when it cannot, so an overlay is never drawn past
// the edge of the screen.
SDL_Rect modal_box_for(int window_w, int window_h, int natural_w, int natural_h) {
    SDL_Rect box{};
    box.w = std::min(natural_w, std::max(1, window_w - kModalMarginX));
    box.h = std::min(natural_h, std::max(1, window_h - kModalMarginY));
    box.x = (window_w - box.w) / 2;
    box.y = (window_h - box.h) / 2;
    return box;
}

// The shortcut table as one scrolling column: the box it sits in, the room its key
// and description columns have, and how many of its lines a window of this height
// shows at once.  `rows` are the table's lines - the rows of each section and the
// heading above a section - with what each line's two texts measure in pixels of
// text; `line_height` is the height of a line of text.  Every width here is a width
// in pixels, never a scale factor: text is clipped at a column edge when there is
// truly no room for it, never squeezed.  Height gives way the way width does, but
// only by leaving lines out: the air the sections keep is the same in every window,
// and a line left out is what the scrollbar scrolls through, so the box is never
// drawn past the edge of the window.  Split out of Ui::draw_help_overlay() so "the
// table fits the window" can be checked without a display in front of it.
HelpLayout help_layout_for(int window_w, int window_h, const std::vector<HelpRow>& rows,
                           int line_height) {
    HelpLayout out;
    const int n = static_cast<int>(rows.size());

    // What the table wants is the widest key and the widest description its rows
    // hold: a single column has to carry both.  A section heading belongs to neither
    // column - it is centered across the whole box - so it is not what the column is
    // measured against.
    int max_key = 0, max_desc = 0;
    for (const HelpRow& r : rows) {
        if (r.head)
            continue;
        max_key = std::max(max_key, r.key_w);
        max_desc = std::max(max_desc, r.desc_w);
    }

    // The pitch a line steps by, and what the whole table wants in height: the title
    // band, every line after the first with its own air above it, the last line, and
    // the air under it.  A line's `air` is the extra a section heading above it or a
    // subsection break beside it asks for, and it asks for the same at every window
    // size: a window shorter than the table leaves lines out rather than moving them
    // closer together.
    out.row_pitch = line_height + kHelpRowAir;
    auto advance = [&](const HelpRow& r) { return out.row_pitch + r.air; };
    int natural_h = kHelpHead + line_height + kHelpTail;
    for (int i = 1; i < n; ++i)
        natural_h += advance(rows[i]);
    out.natural_height = natural_h;

    // The height the box gets is that or the window's, whichever is smaller:
    // modal_box_for already refuses a box past the window, so a table taller than the
    // window arrives here at the window's height and is scrolled instead.
    const int box_h = std::min(natural_h, std::max(1, window_h - kModalMarginY));
    const int interior = box_h - kHelpHead - kHelpTail;

    // The lines a window of this height shows at once.  The air is not spread evenly
    // through the table - a heading costs more than the line above it - so a window
    // of k lines is not the same height wherever it sits, and every one of those
    // windows is drawn as the table scrolls through it.  What counts is the tightest:
    // the box never has to leave out more than that, and the table scrolled to its
    // end still shows its last line.  The lines left out are what the scrollbar
    // scrolls through, and a scrollbar is drawn over the box's right padding, so the
    // box measures it into its width wherever the table scrolls: a description then
    // ends at the trough instead of running past the edge of the box.
    int visible = 0;
    for (int k = n; k >= 1 && visible == 0; --k) {
        bool fits = true;
        for (int s = 0; s + k <= n && fits; ++s) {
            int h = line_height;
            for (int i = s + 1; i < s + k; ++i)
                h += advance(rows[i]);
            fits = h <= interior;
        }
        visible = fits ? k : 0;
    }
    out.rows_visible = visible;
    const int bar_room = visible < n ? kHelpScrollW + 8 : 0;

    SDL_Rect box = modal_box_for(window_w, window_h,
                                 kHelpPadLeft + max_key + kHelpKeyGap + max_desc + kHelpPadRight +
                                     bar_room,
                                 natural_h);

    // Width: the column is the window minus a margin when the window is narrower
    // than the table wants.  The air between a key and its description tightens
    // while the longest description is still short of its full width - the gap is
    // measured from the widest key, so only that row's air is what gets tight -
    // and once the gap is at its floor the descriptions lose their tails instead,
    // each keeping its own share of the room.
    int key_gap = kHelpKeyGap;
    const int content_w = std::max(0, box.w - kHelpPadLeft - kHelpPadRight - bar_room);
    while (key_gap > kHelpKeyGapFloor && content_w < max_key + key_gap + max_desc)
        key_gap -= 2;
    out.key_gap = key_gap;
    out.key_width = std::min(max_key, content_w);
    out.desc_width = std::min(max_desc, std::max(kHelpMinDesc, content_w - (max_key + key_gap)));
    out.pad_left = kHelpPadLeft;

    out.box = box;
    return out;
}

// How far the table can be scrolled down: the rows the window leaves out.  Zero
// when the window shows every row, which is also when no scrollbar is drawn.
int help_scroll_max_for(int window_w, int window_h, const std::vector<HelpRow>& rows,
                        int line_height) {
    const int visible = help_layout_for(window_w, window_h, rows, line_height).rows_visible;
    return std::max(0, static_cast<int>(rows.size()) - visible);
}

// Where the settings panel's three columns sit: a label, its ON/OFF value, and
// the hint that explains the row.  The panel is as wide as the widest of each,
// so a hint is drawn at the width its own text measures rather than squeezed
// into whatever is left over; the box only shrinks when the window cannot show
// all of it, and then `hint_room` says how much of a hint is visible.
SettingsColumns settings_columns_for(int window_w, int window_h, int natural_h,
                                     int label_w, int value_w, int hint_w,
                                     int controls_w) {
    SettingsColumns out;
    out.label_x = kSettingsPadLeft;
    out.value_x = out.label_x + label_w + kSettingsLabelGap;
    // Only a number row has [-] [+] controls, and only then does that column ask
    // for a gap of its own: with none, the panel is the three columns it used to be.
    const int controls_gap = controls_w > 0 ? kSettingsValueGap : 0;
    out.controls_x = out.value_x + value_w + controls_gap;
    out.hint_x = out.controls_x + controls_w + kSettingsValueGap;
    out.box = modal_box_for(window_w, window_h, out.hint_x + hint_w + kSettingsPadRight,
                            natural_h);
    out.hint_room = std::max(0, out.box.w - out.hint_x - kSettingsPadRight);
    return out;
}

// The opening size: the display's 75% x 50%, or the fallback when the display
// cannot be measured.
void Ui::default_window_size() {
    width_ = kFallbackWidth;
    height_ = kFallbackHeight;

    SDL_Rect bounds{};
    if (!primary_display(bounds))
        return;

    SDL_Rect size = window_size_for(bounds.w, bounds.h);
    width_ = size.w;
    height_ = size.h;
}

// Puts back the remembered geometry.  Both halves are optional: no usable stored
// size keeps the display-sized default, and a position that no longer lands on a
// display keeps the centered placement SDL gave the window.
void Ui::restore_window_geometry() {
    if (!settings_ || !settings_->remember_window())
        return;

    const Settings::Window g = settings_->window();
    SDL_Rect screen{};
    const bool measured = primary_display(screen);
    if (remembered_size_usable(g.width, g.height, measured ? screen.w : 0,
                               measured ? screen.h : 0)) {
        // Raised to the floor on the way in: a store from before the floor keeps its
        // width and its place, and only the height that would have lost the beat
        // panels changes.
        width_ = std::max(kMinWidth, g.width);
        height_ = std::max(kMinHeight, g.height);
        SDL_SetWindowSize(window_, width_, height_);
    }
    if (g.has_position && position_visible(g.x, g.y, width_, height_))
        SDL_SetWindowPosition(window_, g.x, g.y);
}

// Writes the window down for the next run, when the setting asks for it.  Moving
// or resizing fires a stream of events, so a burst writes once; run() forces the
// last state before the window closes.
void Ui::save_window_geometry(bool force) {
    if (!settings_->remember_window() || !window_)
        return;

    const auto now = std::chrono::steady_clock::now();
    if (!force && geometry_saved_.time_since_epoch().count() != 0 &&
        now - geometry_saved_ < std::chrono::milliseconds(250))
        return;

    int x = 0, y = 0;
    SDL_GetWindowPosition(window_, &x, &y);
    int w = width_, h = height_;
    SDL_GetWindowSize(window_, &w, &h);
    settings_->set_window(x, y, w, h, true);
    geometry_saved_ = now;
}

// The "Remember window" row and the 'W' key: turning it on stores the window as
// it is right now, turning it off drops what was kept.
void Ui::toggle_remember_window() {
    settings_->set_remember_window(!settings_->remember_window());
    if (settings_->remember_window())
        save_window_geometry(true);
    else
        settings_->set_window(0, 0, 0, 0, false);
}

// The "Practice" button and the `p` key.  The ladder lives in the Player: this
// records that the user asked for it, which is what the button and the
// "PRACTICE:" line show, and hands the request to the player when there is one.
// The metronome practises from the same switch, with the same number: the Player
// adds that many percent per repetition, the click adds that many BPM per bar.
// With no file loaded there is nothing to ramp, but the button still reads ON,
// and set_player() passes the state on when a file does arrive.
void Ui::toggle_practice() {
    practice_on_ = !practice_on_;
    if (player_)
        player_->set_practice(practice_on_, settings_->practice_step_pct(),
                              settings_->practice_max_pct());
    if (metronome_)
        metronome_->set_practice(practice_on_, settings_->practice_step_pct(),
                                 settings_->metro_cap_bpm());
}

// Editing the ramp while a run is going: the repetition playing now keeps its
// speed, and the new step or ceiling takes over from the next wrap.  The click
// does the same thing from the bar after the one it is on.
void Ui::apply_practice_ramp() {
    if (player_)
        player_->set_practice_ramp(settings_->practice_step_pct(),
                                   settings_->practice_max_pct());
    // The click's own ceiling is not this ramp: the tools panel's "BPM practice cap" row is
    // what sets it, and that row applies it the moment it changes.
    if (metronome_)
        metronome_->set_practice_ramp(settings_->practice_step_pct());
}

// Which ladder is being climbed: the one reported is the run that is actually going,
// the click when the metronome is running and the file otherwise.  With neither
// running it is 0, so the "PRACTICE: now +N%" line only reads a rung during a run.
int Ui::practice_rep() const {
    if (metronome_ && metronome_->running())
        return metronome_->practice_rep();
    return player_ ? player_->practice_rep() : 0;
}

// The '+'/'-' step, from the "Speed step %" row.  The Player clamps what it is
// given to its own 1-10% bounds, so even a settings file edited by hand moves the
// speed by a usable amount.
double Ui::speed_step() const {
    return settings_->speed_step_pct() / 100.0;
}

// The numeric settings rows: the range each one accepts is the range the settings
// store clamps to, so the panel and the file cannot disagree.
int Ui::row_min(Row row) const {
    switch (row) {
        case kRowSpeedStep:
            return Settings::kMinSpeedStepPct;
        case kRowPracticeStep:
            return Settings::kMinPracticeStepPct;
        case kRowPracticeMax:
            return Settings::kMinPracticeMaxPct;
        case kRowSkipStep:
            return Settings::kMinSkipStepSec;
        case kRowMetroBpm:
            return kMinMetroBpm;
        case kRowMetroCap:
            return kMinMetroBpm;
        case kRowMetroBeats:
            return kMinMetroBeats;
        default:
            return 0;  // the tools panel's buttons: numbers only by courtesy
    }
}

int Ui::row_max(Row row) const {
    switch (row) {
        case kRowSpeedStep:
            return Settings::kMaxSpeedStepPct;
        case kRowPracticeStep:
            return Settings::kMaxPracticeStepPct;
        case kRowPracticeMax:
            return Settings::kMaxPracticeMaxPct;
        case kRowSkipStep:
            return Settings::kMaxSkipStepSec;
        case kRowMetroBpm:
            return kMaxMetroBpm;
        case kRowMetroCap:
            return kMaxMetroBpm;
        case kRowMetroBeats:
            return kMaxMetroBeats;
        default:
            return 1;
    }
}

int Ui::row_value(Row row) const {
    switch (row) {
        case kRowSpeedStep:
            return settings_->speed_step_pct();
        case kRowPracticeStep:
            return settings_->practice_step_pct();
        case kRowPracticeMax:
            return settings_->practice_max_pct();
        case kRowSkipStep:
            return settings_->skip_step_sec();
        case kRowMetroBpm:
            // While the click is running the number shown is the tempo it is
            // actually at, which is not the one the settings hold when practice mode
            // is walking it up a bar at a time.
            if (metronome_ && metronome_->running())
                return metronome_->bpm();
            return settings_->metro_bpm();
        case kRowMetroCap:
            // The ceiling the ladder holds at, which is not the tempo it is at now.
            return settings_->metro_cap_bpm();
        case kRowMetroBeats:
            return settings_->metro_beats();
        default:
            return 0;
    }
}

// Recording a row's new number.  The metronome's are the two rows a running
// metronome is built from, so while it is sounding a new one is not merely
// remembered: it is the click's tempo from the next beat on.
void Ui::set_row_value(Row row, int value) {
    switch (row) {
        case kRowSpeedStep:
            settings_->set_speed_step_pct(value);
            break;
        case kRowPracticeStep:
            settings_->set_practice_step_pct(value);
            apply_practice_ramp();
            break;
        case kRowPracticeMax:
            settings_->set_practice_max_pct(value);
            apply_practice_ramp();
            break;
        case kRowSkipStep:
            settings_->set_skip_step_sec(value);
            break;
        case kRowMetroBpm:
            settings_->set_metro_bpm(value);
            if (metronome_ && metronome_->running())
                metronome_->set_bpm(settings_->metro_bpm());
            break;
        case kRowMetroCap:
            settings_->set_metro_cap_bpm(value);
            // The ceiling of a ladder already climbing changes without the ladder
            // being rebuilt: the next bar is measured against the new one.
            if (metronome_)
                metronome_->set_practice_cap(settings_->metro_cap_bpm());
            break;
        case kRowMetroBeats:
            settings_->set_metro_beats(value);
            if (metronome_ && metronome_->running())
                metronome_->set_beats(settings_->metro_beats());
            break;
        default:
            break;
    }
}

// Clicking a number puts the row into edit mode: what it held is replaced by
// whatever is typed, and typing nothing leaves it as it was.
void Ui::begin_edit(Row row) {
    if (edit_row_ == row)
        return;  // already typing in this row: what has been typed stays typed
    commit_edit();  // a click on another row keeps the number typed in the first
    edit_row_ = row;
    edit_text_.clear();
}

void Ui::commit_edit() {
    if (edit_row_ < 0)
        return;
    const Row row = static_cast<Row>(edit_row_);
    if (!edit_text_.empty())
        set_row_value(row, std::atoi(edit_text_.c_str()));
    edit_row_ = -1;
    edit_text_.clear();
}

void Ui::cancel_edit() {
    edit_row_ = -1;
    edit_text_.clear();
}

// The [-] [+] boxes: one press is one unit of the setting, kept inside its range
// by the setter itself.
void Ui::step_number(Row row, int delta) {
    set_row_value(row, row_value(row) + delta);
}

// 'half' and 'double': the tempo moved by a whole octave, which is the distance between the
// two readings a striking that marks at both grains leaves.  The row's own bounds hold it,
// the same ones [-] and [+] stop at, and the number's setter does the rest: a click that is
// already running moves to the new tempo from the beat after the one playing now.
void Ui::scale_bpm(double factor) {
    set_row_value(kRowMetroBpm, static_cast<int>(row_value(kRowMetroBpm) * factor + 0.5));
}

// How far one press of the tempo keys goes: the same three rungs the waveform's keys
// have, read as BPM rather than as percent and semitones.
int Ui::metronome_key_step(bool ctrl, bool shift) const {
    if (ctrl && shift)
        return kMetroKeyStepCtrlShift;
    return ctrl ? kMetroKeyStepCtrl : kMetroKeyStep;
}

// The click's tempo, moved the way the [-]/[+] steppers move it.  While the click is
// running this is what a practice ladder climbs from, so a press in the middle of a run
// moves the ladder rather than fighting it: the run keeps climbing from where it was
// just put.
void Ui::bump_metronome_tempo(int delta) {
    set_row_value(kRowMetroBpm, row_value(kRowMetroBpm) + delta);
}

int Ui::lit_beat() const {
    // The bars under the beats number follow the click rather than a clock of their own,
    // which is what keeps the light in step with the sound.  -1 is the click being stopped
    // or the metronome not being there at all: no bar lit.
    return metronome_ ? metronome_->last_beat() : -1;
}

// The app icon, from src/appicon.cpp: what a titlebar, a taskbar entry and an
// Alt+Tab switcher show.  The pixels are compiled in, so this works the same from
// a build directory and from inside a read-only AppImage, and it needs no image
// decoder.  A desktop environment that ignores the icon changes nothing else.
void Ui::set_window_icon() {
    SDL_Surface* icon = SDL_CreateRGBSurfaceWithFormatFrom(
        const_cast<void*>(static_cast<const void*>(kAppIconRGBA)),
        kAppIconWidth, kAppIconHeight, 32, kAppIconWidth * 4,
        SDL_PIXELFORMAT_RGBA32);
    if (!icon)
        return;

    SDL_SetWindowIcon(window_, icon);
    // The surface borrows the array, so freeing it leaves the pixels owned by
    // appicon.cpp; SDL keeps its own copy of the icon for the window.
    SDL_FreeSurface(icon);
}

Ui::~Ui() {
    // The click belongs to this window: it stops here rather than outliving the
    // panel that runs it, whatever ended the window - the 'X', a quit key or a
    // closed loop.  The file keeps no card across a closed window either.
    stop_metronome(/*resume_output=*/false);
    for (auto& kv : cache_regular_)
        SDL_DestroyTexture(kv.second);
    for (auto& kv : cache_bold_)
        SDL_DestroyTexture(kv.second);
    if (font_ && font_ != font_bold_)
        TTF_CloseFont(font_);
    if (font_bold_)
        TTF_CloseFont(font_bold_);
    if (renderer_)
        SDL_DestroyRenderer(renderer_);
    if (window_)
        SDL_DestroyWindow(window_);
    TTF_Quit();
    SDL_Quit();
}

SDL_Texture* Ui::text(TTF_Font* font, const std::string& s, SDL_Color color) {
    std::map<std::string, SDL_Texture*>& cache =
        (font == font_bold_) ? cache_bold_ : cache_regular_;
    std::string key = s;
    char tail[4] = {static_cast<char>(color.r), static_cast<char>(color.g),
                    static_cast<char>(color.b), static_cast<char>(color.a)};
    key.append(tail, 4);

    auto it = cache.find(key);
    if (it != cache.end())
        return it->second;

    SDL_Surface* surf = TTF_RenderUTF8_Blended(font, s.c_str(), color);
    if (!surf)
        return nullptr;
    SDL_Texture* tex = SDL_CreateTextureFromSurface(renderer_, surf);
    SDL_FreeSurface(surf);
    cache[key] = tex;
    return tex;
}

double Ui::x_to_time(int x) const {
    double ratio = std::max(0.0, std::min(1.0, static_cast<double>(x) / width_));
    return view_start_ + ratio * view_duration_;
}

int Ui::time_to_x(double t) const {
    if (view_duration_ <= 0.0)
        return 0;
    return static_cast<int>(((t - view_start_) / view_duration_) * width_);
}

void Ui::zoom(double zoom_factor, int mouse_x) {
    if (!player_)
        return;  // nothing to zoom into until a file is loaded
    double focus_time = x_to_time(mouse_x);
    double new_duration = std::max(
        0.2, std::min(file_duration(), view_duration_ * zoom_factor));
    double ratio = static_cast<double>(mouse_x) / width_;
    double new_start = focus_time - ratio * new_duration;
    view_start_ = std::max(0.0, std::min(file_duration() - new_duration, new_start));
    view_duration_ = new_duration;
}

void Ui::pan(int mouse_x) {
    if (!player_)
        return;
    double dx_pixels = mouse_x - pan_start_x_;
    double dt_sec = (dx_pixels / width_) * view_duration_;
    double new_start = pan_start_view_start_ - dt_sec;
    view_start_ = std::max(
        0.0, std::min(file_duration() - view_duration_, new_start));
}

// The left/right arrows: move the playhead by the whole seconds the "Skip step
// (sec)" row holds, in the same seconds the waveform and a click-seek are
// measured in.  Up and down are not skips: they take the '+' and '-' rungs of
// speed and pitch.
// The seek stops at the ends of the file rather than wrapping around.  When the
// jump lands outside the stretch of waveform on screen, the view is dragged just
// far enough to bring the playhead back into sight with a little room to spare,
// so walking through a long file in one direction scrolls it instead of leaving
// the playhead off the window.
void Ui::skip_playhead(int direction) {
    if (!player_)
        return;
    const double duration = player_->duration();
    if (duration <= 0.0 || view_duration_ <= 0.0)
        return;

    const int step = settings_ ? settings_->skip_step_sec()
                               : Settings::kDefaultSkipStepSec;
    double target = player_->current_logical_time() + direction * step;
    target = std::max(0.0, std::min(duration, target));
    player_->seek(target);

    const double margin = view_duration_ * 0.1;
    if (target < view_start_)
        view_start_ = target - margin;
    else if (target > view_start_ + view_duration_)
        view_start_ = target - view_duration_ + margin;
    view_start_ = std::max(0.0, std::min(duration - view_duration_, view_start_));
}

void Ui::scale_window(double scale_factor) {
    int new_w = std::max(kMinWidth, static_cast<int>(width_ * scale_factor));
    int new_h = std::max(kMinHeight, static_cast<int>(height_ * scale_factor));
    SDL_SetWindowSize(window_, new_w, new_h);
    width_ = new_w;
    height_ = new_h;
    SDL_RenderSetLogicalSize(renderer_, width_, height_);
}

void Ui::handle_key(const SDL_Event& e) {
    Uint16 mods = SDL_GetModState();
    bool ctrl = (mods & KMOD_CTRL) != 0;
    bool shift = (mods & KMOD_SHIFT) != 0;
    SDL_Keycode sym = e.key.keysym.sym;

    // A number being typed in the settings panel owns the keyboard until Enter
    // commits it or Escape gives it up: the digits of a value are digits, not the
    // shortcuts they would otherwise be.  Any other key finishes the number first
    // and then acts as usual, so a half-typed value never swallows the space bar.
    if (edit_row_ >= 0) {
        if (sym == SDLK_ESCAPE) {
            cancel_edit();
            return;
        }
        const int digit = (sym >= SDLK_0 && sym <= SDLK_9) ? sym - SDLK_0
                            : (sym >= SDLK_KP_1 && sym <= SDLK_KP_9) ? sym - SDLK_KP_1 + 1
                            : (sym == SDLK_KP_0) ? 0
                            : -1;
        if (digit >= 0) {
            if (edit_text_.size() < 3)
                edit_text_.push_back(static_cast<char>('0' + digit));
            return;
        }
        if (sym == SDLK_BACKSPACE) {
            if (!edit_text_.empty())
                edit_text_.pop_back();
            return;
        }
        commit_edit();
        if (sym == SDLK_RETURN || sym == SDLK_KP_ENTER || sym == SDLK_TAB)
            return;
    }

    switch (sym) {
        case SDLK_TAB:
            // Tab swaps what the band above the bottom panel shows: the waveform, or
            // the tools that take its place.  It is a base-layer switch, so it works
            // with the help or the settings overlay open above it as well: the overlay
            // stays where it is and only what is underneath it changes.  A number
            // being typed is what Tab does here instead, which is why the typing path
            // above answers Tab before this case is ever reached.
            // The two bands take turns at the sound card, so whichever one is audible
            // gives it up when the other is shown: a song is paused on the way into the
            // tools and the click is stopped on the way out.  Nothing is ever sounding
            // under something else, and a paused song keeps its place, so Space picks
            // it back up after a Tab.
            if (show_tools_)
                stop_metronome();  // the click does not follow the panel out of sight
            else if (player_ && player_->is_playing())
                player_->pause();
            show_tools_ = !show_tools_;
            // The bands recorded for the mouse belong to whatever drew them last, and
            // only the base just swapped: an open overlay keeps its own.
            if (!show_settings_) {
                hit_rows_.clear();
                hit_steps_.clear();
                hit_sliders_.clear();
            }
            break;
        case SDLK_PAGEUP:
            scale_window(1.10);
            break;
        case SDLK_PAGEDOWN:
            scale_window(0.90);
            break;
        case SDLK_LEFT:
            skip_playhead(-1);
            break;
        case SDLK_RIGHT:
            skip_playhead(1);
            break;
        case SDLK_F1:
            show_help_ = !show_help_;
            if (show_help_) {
                show_settings_ = false;  // one modal at a time
                help_scroll_ = 0;        // a fresh table starts at the top
            }
            break;
        case SDLK_s:
            show_settings_ = !show_settings_;
            if (show_settings_)
                show_help_ = false;  // one modal at a time
            else
                cancel_edit();
            hit_rows_.clear();
            hit_steps_.clear();
            break;
        case SDLK_SPACE:
            // Space means the same thing as the button in the band it is pressed in:
            // START in the tools band, play/pause over the waveform.  So with the tools
            // open it runs and stops the click - it does not touch a file even with one
            // loaded, and the click keeps its place on screen rather than being put
            // away with the panel.  A click left running while the band is closed still
            // stops here, which is the only way to stop it from the keyboard off that
            // band - Tab stops it too, on its way out.
            if (show_tools_ || metronome_running())
                toggle_metronome();
            else if (player_)
                player_->toggle_play();
            break;
        case SDLK_i:
            if (player_)
                player_->mark_loop_start();
            break;
        case SDLK_o:
            // o alone marks the loop end.  Ctrl+O used to be the load shortcut;
            // Ctrl is swallowed here so that `o` does not fire while it is held.
            if (ctrl)
                break;
            if (player_)
                player_->mark_loop_end();
            break;
        case SDLK_k:
        case SDLK_BACKSPACE:
            // The two names for the same thing: drop both loop points.
            if (player_)
                player_->clear_loop();
            break;
        case SDLK_l:
            // The same path the "Load" button in the bottom panel takes.
            request_open_file();
            break;
        case SDLK_p:
            // Practice mode.  The same switch as the button in the bottom panel.
            toggle_practice();
            break;
        case SDLK_b:
            // 'Get song BPM', the button to the right of START.  It means what the button
            // means and only while that band is what is showing, exactly as Space means
            // START there: it reads a tempo out of the loaded file and sets the number,
            // and it never starts the click.
            if (show_tools_)
                measure_song_bpm();
            break;
        case SDLK_r:
            if (player_)
                player_->reset_position();
            break;
        case SDLK_0:
        case SDLK_KP_0:
            // Plain is the speed reset; Ctrl adds the pitch, so a file's tempo can be
            // put back without losing a tuning that took some doing to find.
            if (player_) {
                if (ctrl)
                    player_->reset_speed_pitch();
                else
                    player_->reset_speed();
            }
            break;
        case SDLK_EQUALS:
        case SDLK_PLUS:
        case SDLK_KP_PLUS:
        case SDLK_UP:
            // Up is '+' with the arrows: the same three rungs, plain for speed,
            // Ctrl for pitch, Ctrl+Shift for fine pitch.  Left and right stay the
            // playhead skip, so nothing here moves the playhead.
            // In the tools band the same keys belong to the click rather than to the
            // file, which is what they are the steppers of there.
            if (show_tools_ && metronome_) {
                bump_metronome_tempo(metronome_key_step(ctrl, shift));
                break;
            }
            if (!player_)
                break;
            if (ctrl && shift)
                player_->bump_pitch(kCentsStep);
            else if (ctrl)
                player_->bump_pitch(kPitchStep);
            else
                player_->bump_speed(speed_step());
            break;
        case SDLK_MINUS:
        case SDLK_KP_MINUS:
        case SDLK_DOWN:
            if (show_tools_ && metronome_) {
                bump_metronome_tempo(-metronome_key_step(ctrl, shift));
                break;
            }
            if (!player_)
                break;
            if (ctrl && shift)
                player_->bump_pitch(-kCentsStep);
            else if (ctrl)
                player_->bump_pitch(-kPitchStep);
            else
                player_->bump_speed(-speed_step());
            break;
        default:
            break;
    }
}

void Ui::draw() {
    const int wf_height = waveform_height();
    const int mid = wf_height / 2;

    SDL_SetRenderDrawBlendMode(renderer_, SDL_BLENDMODE_NONE);
    SDL_SetRenderDrawColor(renderer_, 18, 18, 22, 255);
    SDL_RenderClear(renderer_);

    // 1-3. The waveform, its loops and the playhead; or the tools that take the
    // waveform's place; or an empty-state note where there is nothing to show.
    // The panel's frame and the two lines at its foot belong to the frame they
    // were drawn in, so a frame that shows something else reports none of them.
    tools_box_ = {};
    tools_bpm_line_ = {};
    tools_footer_line_ = {};
    tools_footer_cut_ = false;
    if (show_tools_) {
        draw_tools_panel();
    } else if (player_) {
        draw_waveform();
    } else {
        // The two keys that open everything else are said here, under the way in: F1
        // for the shortcut list, Tab for the tools that take the waveform's place.  This
        // is the one screen with the room to spell them out and the one moment they are
        // needed, so they no longer crowd the panel along the bottom.
        SDL_Texture* title = text(font_bold_, "No file loaded", rgb(120, 180, 255));
        SDL_Texture* hint = text(font_, "Load one with L or the button below",
                                 rgb(150, 150, 160));
        SDL_Texture* help_hint = text(font_, "Press F1 for help", rgb(150, 150, 160));
        SDL_Texture* tools_hint = text(font_, "Press TAB for tools", rgb(150, 150, 160));
        for (const std::pair<SDL_Texture*, int> item :
             {std::make_pair(title, mid - 44), std::make_pair(hint, mid - 10),
              std::make_pair(help_hint, mid + 24), std::make_pair(tools_hint, mid + 58)}) {
            if (!item.first)
                continue;
            int w, h;
            SDL_QueryTexture(item.first, nullptr, nullptr, &w, &h);
            SDL_Rect dst{(width_ - w) / 2, item.second, w, h};
            SDL_RenderCopy(renderer_, item.first, nullptr, &dst);
        }
    }

    // 4. A short note about the last open, just above the panel.
    if (!status_message_.empty()) {
        if (std::chrono::steady_clock::now() >= status_until_)
            status_message_.clear();
        else {
            SDL_Texture* tex = text(font_bold_, status_message_, rgb(255, 170, 120));
            if (tex) {
                int w, h;
                SDL_QueryTexture(tex, nullptr, nullptr, &w, &h);
                SDL_Rect dst{20, wf_height - h - 14, w, h};
                SDL_RenderCopy(renderer_, tex, nullptr, &dst);
            }
        }
    }

    // 5. Draw bottom panel.
    SDL_SetRenderDrawColor(renderer_, 10, 10, 14, 255);
    SDL_Rect panel{0, wf_height, width_, kBottomPanelHeight};
    SDL_RenderFillRect(renderer_, &panel);
    SDL_SetRenderDrawColor(renderer_, 40, 40, 50, 255);
    SDL_Rect divider{0, wf_height, width_, 2};
    SDL_RenderFillRect(renderer_, &divider);

    char line[256];
    std::string stats[5];
    if (player_) {
        const char* status = player_->is_playing() ? "PLAYING" : "PAUSED";
        double t = player_->current_logical_time();
        double speed = player_->speed();
        double pitch = player_->pitch();
        std::optional<double> loop_start = player_->loop_start();
        std::optional<double> loop_end = player_->loop_end();

        std::snprintf(line, sizeof(line), "TIME:  %6.2fs / %6.2fs [%s]", t,
                      player_->duration(), status);
        stats[0] = line;
        stats[1] = [&] {
            std::snprintf(line, sizeof(line), "SPEED: %4.2fx", speed);
            return std::string(line);
        }();
        stats[2] = "PITCH: " + pitch_text(pitch);
        stats[3] = [&] {
            std::string loop_txt;
            if (loop_start && loop_end) {
                double lo = std::min(*loop_start, *loop_end);
                double hi = std::max(*loop_start, *loop_end);
                std::snprintf(line, sizeof(line), "%.2fs - %.2fs", lo, hi);
                loop_txt = line;
            } else if (loop_start) {
                std::snprintf(line, sizeof(line), "In: %.2fs (Out unset)", *loop_start);
                loop_txt = line;
            } else if (loop_end) {
                std::snprintf(line, sizeof(line), "Out: %.2fs (In unset)", *loop_end);
                loop_txt = line;
            } else {
                loop_txt = "Off";
            }
            return "LOOP:  " + loop_txt;
        }();
        // Which pass of the loop is playing.  A repetition has not finished yet on
        // the first pass, and there is none without a player, so both read as a
        // dash rather than a count.
        const int rep = practice_rep();
        stats[4] = rep > 0 ? "PRACTICE: rep " + std::to_string(rep) : "PRACTICE: -";
    } else {
        stats[0] = "TIME:  -";
        stats[1] = "SPEED: -";
        stats[2] = "PITCH: -";
        stats[3] = "LOOP:  -";
        stats[4] = "PRACTICE: -";
    }

    SDL_Color text_color = rgb(220, 220, 220);
    int y_offset = wf_height + 12;
    for (const std::string& s : stats) {
        SDL_Texture* tex = text(font_, s, text_color);
        if (!tex)
            continue;
        int w, h;
        SDL_QueryTexture(tex, nullptr, nullptr, &w, &h);
        SDL_Rect dst{20, y_offset, w, h};
        SDL_RenderCopy(renderer_, tex, nullptr, &dst);
        y_offset += 22;
    }

    // The panel's right side: the app name and its author at the top, the three
    // buttons - Settings, Practice, Load - along the bottom against the same right
    // margin.  Each is measured so they can be laid out from the right edge, and
    // every box is kept for click hit-testing in run().
    {
        bool picking = request_ && request_->open.load(std::memory_order_acquire);
        const SDL_Color lit = rgb(120, 180, 255);
        const SDL_Color dark = kPanelFace;
        // The practice label is the same word either way, so the box never
        // changes size: on is the same blue, filled, with dark text on it.
        SDL_Texture* labels[3] = {
            text(font_bold_, "Settings", lit),
            text(font_bold_, "Practice", practice_on_ ? dark : lit),
            // Dimmed while the file dialog is up, which is the only time it is busy.
            text(font_bold_, picking ? "Loading..." : "Load",
                 picking ? rgb(90, 120, 165) : lit),
        };
        const bool filled[3] = {false, practice_on_, false};

        int hh = 0;
        int width_of[3] = {0, 0, 0};
        for (int i = 0; i < 3; ++i) {
            int h = 0;
            if (labels[i])
                SDL_QueryTexture(labels[i], nullptr, nullptr, &width_of[i], &h);
            hh = std::max(hh, h);
        }
        if (hh == 0)
            hh = 21;

        const int margin = 20;  // the panel's inset, the same one the stats sit at

        // The band the boxes sit on, kept clear of the panel's lower edge so their
        // bottom lands on the line the column of stats ends on.
        const int y_text = height_ - hh - 22;

        // The app name and version, with the author under it: the top right of the
        // panel, on the two lines the stats start on, so the panel reads as two
        // columns - the song's numbers on the left, this build and its author on the
        // right.  Both stay regular-weight, so they read under the buttons rather than
        // competing with them.
        SDL_Texture* version_tex = text(font_, std::string(kAppName) + " v" + kAppVersion,
                                        rgb(150, 160, 175));
        SDL_Texture* author_tex = text(font_, kAppAuthor, rgb(118, 128, 145));
        int vw = 0, vh = 0;
        if (version_tex)
            SDL_QueryTexture(version_tex, nullptr, nullptr, &vw, &vh);
        int aw = 0, ah = 0;
        if (author_tex)
            SDL_QueryTexture(author_tex, nullptr, nullptr, &aw, &ah);
        if (vh == 0)
            vh = hh;
        if (ah == 0)
            ah = vh;
        if (author_tex) {
            SDL_Rect dst{width_ - aw - margin, wf_height + 34, aw, ah};
            SDL_RenderCopy(renderer_, author_tex, nullptr, &dst);
        }
        if (version_tex) {
            SDL_Rect dst{width_ - vw - margin, wf_height + 12, vw, vh};
            SDL_RenderCopy(renderer_, version_tex, nullptr, &dst);
        }

        // The same padding for all three buttons, the gap only between them: the
        // rightmost box lands flush on the margin the name above it is lined up to.
        const int pad_x = 10, pad_y = 5, gap = 24;
        SDL_Rect* out[3] = {&settings_button_, &practice_button_, &load_button_};
        int x_right = width_ - margin;
        for (int i = 0; i < 3; ++i) {
            const int room = i ? gap : 0;
            SDL_Rect box{x_right - room - width_of[i] - 2 * pad_x, y_text - pad_y,
                         width_of[i] + 2 * pad_x, hh + 2 * pad_y};
            if (filled[i]) {
                SDL_SetRenderDrawColor(renderer_, 120, 180, 255, 255);
                SDL_RenderFillRect(renderer_, &box);
            }
            if (labels[i]) {
                SDL_Rect dst{box.x + pad_x, y_text, width_of[i], hh};
                SDL_RenderCopy(renderer_, labels[i], nullptr, &dst);
            }
            SDL_SetRenderDrawColor(renderer_, 70, 130, 240, 255);
            SDL_Rect border[4] = {
                {box.x, box.y, box.w, 1},
                {box.x, box.y + box.h - 1, box.w, 1},
                {box.x, box.y, 1, box.h},
                {box.x + box.w - 1, box.y, 1, box.h},
            };
            for (const SDL_Rect& r : border)
                SDL_RenderFillRect(renderer_, &r);
            *out[i] = box;
            x_right = box.x - gap;
        }
    }

    // 6. Draw the modal overlays.
    if (show_help_)
        draw_help_overlay();
    if (show_settings_)
        draw_settings_overlay();

    // 7. The 'X' that quits, in the top-right corner of the waveform.  It comes
    // last so it stays visible and clickable over an open overlay, which is
    // where the window would otherwise have no way out but its titlebar.
    {
        const int edge = 10;   // its inset from the window's top-right corner
        const int pad = 10;    // air between the glyph and the box around it
        SDL_Texture* glyph = text(font_bold_, "X", rgb(120, 180, 255));
        int gw = 0, gh = 0;
        if (glyph)
            SDL_QueryTexture(glyph, nullptr, nullptr, &gw, &gh);
        if (gh == 0)
            gh = 21;  // the line height the panel's own fallback uses
        const int box_w = gh + 2 * pad, box_h = box_w;  // a square, glyph centred
        SDL_Rect box{width_ - box_w - edge, edge, box_w, box_h};
        SDL_SetRenderDrawColor(renderer_, kPanelFace.r, kPanelFace.g, kPanelFace.b, 255);
        SDL_RenderFillRect(renderer_, &box);
        SDL_SetRenderDrawColor(renderer_, 70, 130, 240, 255);
        SDL_Rect borders[4] = {
            {box.x, box.y, box.w, 1},
            {box.x, box.y + box.h - 1, box.w, 1},
            {box.x, box.y, 1, box.h},
            {box.x + box.w - 1, box.y, 1, box.h},
        };
        for (const SDL_Rect& r : borders)
            SDL_RenderFillRect(renderer_, &r);
        if (glyph) {
            SDL_Rect dst{box.x + (box.w - gw) / 2, box.y + (box.h - gh) / 2, gw, gh};
            SDL_RenderCopy(renderer_, glyph, nullptr, &dst);
        }
        close_button_ = box;
    }
}

// Waveform, loops and playhead, for the file currently attached.  The view is
// one column per window pixel, cached while the view stays the same.
void Ui::draw_waveform() {
    const int wf_height = waveform_height();
    const int mid = wf_height / 2;

    // 1. Draw waveform (per-pixel min/max of the visible frame range).  The view
    // is one value per frame, whatever the file's channel count.
    long n_frames = player_->total_frames();
    double duration = player_->duration();
    long start_idx = static_cast<long>((view_start_ / duration) * n_frames);
    long end_idx = static_cast<long>(((view_start_ + view_duration_) / duration) * n_frames);
    start_idx = std::max(0L, std::min(n_frames - 1, start_idx));
    end_idx = std::max(start_idx + 1, std::min(n_frames, end_idx));

    int columns = columns_count_;
    bool view_changed = !wf_cache_valid_ || wf_cache_width_ != width_ ||
                        wf_cache_start_ != view_start_ ||
                        wf_cache_duration_ != view_duration_;
    if (view_changed) {
        columns = compute_columns(player_->waveform_ref(), start_idx, end_idx,
                                  width_, columns_);
        columns_count_ = columns;
        wf_cache_start_ = view_start_;
        wf_cache_duration_ = view_duration_;
        wf_cache_width_ = width_;
        wf_cache_valid_ = true;
    }
    SDL_SetRenderDrawColor(renderer_, 90, 180, 255, 255);
    for (int x = 0; x < columns; ++x) {
        const ColumnExtent& col = columns_[static_cast<size_t>(x)];
        int y1 = mid - static_cast<int>(col.max * (mid - 20));
        int y2 = mid - static_cast<int>(col.min * (mid - 20));
        SDL_RenderDrawLine(renderer_, x, y1, x, y2);
    }

    // 2. Draw loops.
    std::optional<double> loop_start = player_->loop_start();
    std::optional<double> loop_end = player_->loop_end();

    if (loop_start && loop_end) {
        double lo = std::min(*loop_start, *loop_end);
        double hi = std::max(*loop_start, *loop_end);
        int x1 = time_to_x(lo), x2 = time_to_x(hi);
        SDL_SetRenderDrawBlendMode(renderer_, SDL_BLENDMODE_BLEND);
        SDL_SetRenderDrawColor(renderer_, 255, 210, 60, 40);
        SDL_Rect shade{x1, 0, std::max(1, x2 - x1), wf_height};
        SDL_RenderFillRect(renderer_, &shade);
        SDL_SetRenderDrawBlendMode(renderer_, SDL_BLENDMODE_NONE);
    }

    SDL_SetRenderDrawColor(renderer_, 255, 210, 60, 255);
    for (const std::optional<double>& lp : {loop_start, loop_end}) {
        if (!lp)
            continue;
        int xl = time_to_x(*lp);
        if (0 <= xl && xl <= width_) {
            SDL_RenderDrawLine(renderer_, xl - 1, 0, xl - 1, wf_height);
            SDL_RenderDrawLine(renderer_, xl, 0, xl, wf_height);
        }
    }

    // 3. Draw playhead.
    double t = player_->current_logical_time();
    int x = time_to_x(t);
    if (0 <= x && x <= width_) {
        SDL_SetRenderDrawColor(renderer_, 255, 90, 90, 255);
        SDL_RenderDrawLine(renderer_, x - 1, 0, x - 1, wf_height);
        SDL_RenderDrawLine(renderer_, x, 0, x, wf_height);
    }
}

// The tools panel: what the band shows in place of the waveform.  Its top area is the
// metronome - the tempo it runs at, the tempo a practice ladder stops climbing at, and
// the number of beats in a bar, each with a bar under it that a click or a drag moves,
// and the buttons that tap a tempo or start it.  It is built from the same
// parts as the settings overlay (a bordered box, one row per value, the clickable bands
// recorded for the mouse) but it is not an overlay: nothing behind it is dimmed, and it
// has no file to talk about, so it draws the same with none loaded.
void Ui::draw_tools_panel() {
    const int wf_height = waveform_height();

    hit_rows_.clear();
    hit_steps_.clear();
    hit_sliders_.clear();
    hit_boxes_.clear();
    tool_panels_.clear();

    auto measure = [&](SDL_Texture* tex, int& w, int& h) {
        w = h = 0;
        if (tex)
            SDL_QueryTexture(tex, nullptr, nullptr, &w, &h);
    };
    // A number being typed in shows the digits so far with a caret under them, exactly
    // as the settings rows do.
    auto number_text = [&](Row r, int value) {
        if (edit_row_ == r)
            return edit_text_ + "_";
        return std::to_string(value);
    };
    auto number_color = [&](Row r) {
        return edit_row_ == r ? rgb(255, 255, 255) : rgb(215, 225, 240);
    };

    const bool running = metronome_ && metronome_->running();
    const bool has_metro = metronome_ != nullptr;

    // What the line under the buttons says.  Practice mode is walking the tempo range a
    // bar at a time, so that line says what each bar does instead of what the keys do.
    // It stays short on purpose: a panel a third of the window wide clips a long line
    // rather than shrinking the text.  The rows themselves no longer say the bounds they
    // cover - the bars and the steppers say that by going quiet at an end of a range.
    const bool practising = practice_on_;
    const int step_bpm = std::max(1, settings_->practice_step_pct());
    // Practice says what a bar does to the tempo. Which key starts it is left to the row
    // of buttons above: Space is the START key there.
    const std::string step_line =
        "Each bar adds " + std::to_string(step_bpm) + " BPM, up to the cap";
    // Every one of these has a shorter telling of itself, drawn where the panel is not as
    // wide as the full sentence is long (see the footer's drawing below).  What the short
    // one leaves out is a key name the row of buttons above it shows anyway: Space is the
    // START button's key, and `Tab` is what the panel's own title row says it is for.
    const std::string footer_line = running
                                        ? (practising ? "Practice bar " + std::to_string(metronome_->practice_rep()) +
                                                           " at " + std::to_string(metronome_->bpm()) +
                                                           " BPM, Space stops"
                                                      : "Space or STOP stops it, Tab goes back to the waveform")
                                        : (practising
                                               ? step_line
                                               : "Type, drag a bar, or press +/-, then START or Space");
    const std::string footer_short = running
                                         ? (practising ? "Practice bar " + std::to_string(metronome_->practice_rep()) +
                                                            " at " + std::to_string(metronome_->bpm()) + " BPM"
                                                       : "Space or STOP stops it")
                                         : (practising ? step_line
                                                       : "Type, drag a bar, or press +/-, then START");

    struct Number {
        Row row;
        const char* label;
        int value;
        bool dim;  // drawn quiet, because nothing this run uses it; kRowDimPercent says how quiet
    };
    // The ceiling is a practice number: with practice mode off the click runs at one
    // tempo and never reaches a ceiling, so the row is drawn quiet rather than hidden --
    // hidden would make START's row jump about whenever practice is switched.
    const Number numbers[3] = {
        {kRowMetroBpm, "BPM", row_value(kRowMetroBpm), false},
        {kRowMetroCap, "BPM practice cap", row_value(kRowMetroCap), !practice_on_},
        {kRowMetroBeats, "Beats in a bar", row_value(kRowMetroBeats), false},
    };

    SDL_Texture* title = text(font_bold_, "--- TOOLS ---", rgb(255, 255, 255));
    int title_w = 0, title_h = 0;
    measure(title, title_w, title_h);

    SDL_Texture* group = text(font_bold_, "Metronome", rgb(90, 180, 255));
    int group_w = 0, group_h = 0;
    measure(group, group_w, group_h);

    // The three buttons that drive the click: 'Tap tempo', START (STOP while it is
    // running) and 'Get song BPM'.  With no metronome to run - no sound card, as in a
    // test - the two that need one are dimmed rather than looking inert.
    SDL_Texture* tap = text(font_bold_, "Tap tempo",
                            has_metro ? rgb(120, 180, 255) : rgb(70, 90, 130));
    int tap_w = 0, tap_h = 0;
    measure(tap, tap_w, tap_h);
    SDL_Texture* run = text(font_bold_, running ? "STOP" : "START",
                            has_metro ? (running ? rgb(255, 120, 120) : rgb(120, 220, 140))
                                       : rgb(70, 90, 130));
    int run_w = 0, run_h = 0;
    measure(run, run_w, run_h);
    // 'Get song BPM' to the right of START.  It reads a tempo out of the loaded file and
    // sets the number the click runs at, so what it needs is a file rather than a sound
    // card, and it is dimmed while there is no file to read.
    const bool has_file = file_duration() > 0.0;
    SDL_Texture* detect = text(font_bold_, "Get song BPM",
                               has_file ? rgb(120, 180, 255) : rgb(70, 90, 130));
    int detect_w = 0, detect_h = 0;
    measure(detect, detect_w, detect_h);

    SDL_Texture* footer = text(font_, footer_line.c_str(), rgb(120, 180, 255));
    int footer_w = 0, footer_h = 0;
    measure(footer, footer_w, footer_h);

    // The reading said back after the fact: the tempo it measured, the tempo it took the
    // place of, and - where the striking genuinely has two grains - the half or double it
    // did not keep because it was not the tempo already running.  A file that had nothing
    // to say says so, which is the same answer the button gave by leaving the number alone.
    std::string bpm_line;
    if (file_duration() <= 0.0)
        bpm_line = "Get song BPM reads the loaded song";
    else if (song_bpm_.frames <= 0)
        bpm_line = "Get song BPM, or B";
    else if (song_bpm_.bpm <= 0.0)
        bpm_line = "no beat found";
    else {
        char bpm[16];
        std::snprintf(bpm, sizeof(bpm), "%.1f", song_bpm_.bpm);
        bpm_line = std::string("Song suggests ") + bpm + " BPM";
        if (!song_bpm_.alternate.empty())
            bpm_line += " (or " + song_bpm_.alternate + ")";
        bpm_line += song_bpm_span_;
        bpm_line += ", was " + std::to_string(song_bpm_was_);
    }
    SDL_Texture* bpm_text = text(font_, bpm_line.c_str(), rgb(150, 150, 150));
    int bpm_w = 0, bpm_h = 0;
    measure(bpm_text, bpm_w, bpm_h);

    // The panel's rhythm, and the width each column needs.  The bars take whatever the
    // panel has left over, so the panel is as tall as its own texts ask for.
    const int pad_x = 14;
    int title_y = 18;
    int group_gap = 16;
    int block_gap = 22;  // one number's bar to the next number's label
    int bar_gap = 12;    // a number to the bar under it
    const int bar_h = 16;
    const int button_pad_x = 12, button_pad_y = 8;
    int run_gap = 34;
    int footer_gap = 16;
    const int read_gap = 4;  // the tempo read back, to the band above it and the footer below
    const int step_gap = 18;
    // 'half' and 'double': the two words that move the click between the octaves a
    // striking that marks at two grains leaves open.  They are measured with the rest so
    // the room the tempo's row needs is known before anything is drawn.
    int half_w = 0, double_w = 0, line_h = 0;
    measure(text(font_bold_, "half", rgb(120, 180, 255)), half_w, line_h);
    measure(text(font_bold_, "double", rgb(120, 180, 255)), double_w, line_h);
    const int half_box_w = half_w + 2 * button_pad_x;
    const int double_box_w = double_w + 2 * button_pad_x;
    const int wide_flank_gap = 22;   // room an octave box keeps to the number beside it
    const int tight_flank_gap = 12;  // ... in a panel too narrow to give it that much

    // Closing one of the panel's gaps, a little at a time, for a window too short to hold
    // every row at its easy spacing.  Only what `need` asks for is given up, and never past
    // the floor: the panel gets tighter where it has to, and keeps the rest of its rhythm.
    auto close_gap = [](int& gap, int floor, int times, int& need) {
        if (need <= 0 || gap <= floor)
            return;
        const int per = std::min(gap - floor, (need + times - 1) / times);
        gap -= per;
        need -= per * times;
    };

    // A number is measured at its widest, not at the value it happens to be holding: the
    // panel keeps the same place on screen whatever the tempo currently reads, which is what
    // makes a bar and its steppers stay where the mouse that is on them expects them.
    // The widest label of them all is what a row's number has to clear, but the tempo's row
    // is drawn with its own, much shorter, label - and that is the one its octave boxes may
    // reach back past.
    int label_w = 0, value_w = 0, bpm_label_w = 0;
    for (const Number& n : numbers) {
        int w, h;
        measure(text(font_bold_, n.label, rgb(90, 180, 255)), w, h);
        label_w = std::max(label_w, w);
        if (n.row == kRowMetroBpm)
            bpm_label_w = w;
        const std::string widest = number_text(n.row, row_max(n.row));
        measure(text(font_bold_, widest.c_str(), number_color(n.row)), w, h);
        value_w = std::max(value_w, w);
        line_h = std::max(line_h, h);
    }
    if (line_h <= 0)
        line_h = 21;
    int step_w = 0, step_h = 0;
    for (const char* glyph : {"[-]", "[+]"}) {
        int w, h;
        measure(text(font_bold_, glyph, rgb(120, 180, 255)), w, h);
        step_w = std::max(step_w, w);
        step_h = std::max(step_h, h);
    }
    const int controls_w = 2 * step_w + step_gap;

    const int run_band_h = std::max(std::max(run_h, detect_h), tap_h) + 2 * button_pad_y;
    const int beat_panels_h = 4 * line_h;  // the beat panels stand four text rows tall
    // The two lines nailed to the foot of the panel - the tempo read back and the footer
    // under it - together with the room each of them keeps to the block above it.
    const int foot_lines_h = bpm_h > 0 ? read_gap + bpm_h + read_gap + footer_h : footer_h;
    // The height the panel's rows ask for, counted the way they are drawn below: the title
    // and the group name, three numbers - each one's line, its bar and the space from that
    // bar to the next label - the row of beat panels, the run band under them, the line that
    // reads the tempo back and the footer.  The run band keeps its gap from the beat panels
    // rather than a gap of its own after them, so this is what the drawing really spends: a
    // box shorter than it closes the gaps above instead of pushing a row past the border.
    const int natural_h = title_y + title_h + group_gap + group_h + block_gap +
                          3 * (line_h + bar_gap + bar_h + block_gap) + beat_panels_h +
                          run_gap + run_band_h + foot_lines_h + footer_gap;

    // A third of the window, and never less than the room the panel's numbers need: the
    // tempo's row standing side by side - its label, 'half', the number, 'double' and the
    // two steppers - and the centred number column with the widest label clearing it on one
    // side and an octave box plus the steppers clearing it on the other.  The first of those
    // is the wider at every window size, which is why the panel is the same width here as it
    // has always been: moving a number to the middle of the panel does not resize it.
    const int column_w = 2 * std::max(label_w + 12 + value_w / 2,
                                      value_w / 2 + tight_flank_gap + double_box_w + 6 + controls_w) +
                         2 * pad_x;
    const int row_w = std::max(label_w + 12 + half_box_w + tight_flank_gap + value_w +
                                   tight_flank_gap + double_box_w + 6 + controls_w + 2 * pad_x,
                               column_w);
    int box_w = width_ / 3;
    if (box_w < row_w)
        box_w = row_w;  // ...never so narrow that a row's own texts overlap
    if (box_w > width_ - 20)
        box_w = std::max(160, width_ - 20);  // ...never wider than the window allows
    const int box_h = std::min(natural_h, std::max(140, wf_height - 12));

    // A window shorter than the rows ask for gives way in stages, from the loosest spacing
    // down: the gaps between the blocks, then the gap the run band keeps, then the gaps under
    // the bars, then the panel's margins.  The panel keeps its rows in the same order at
    // tighter spacing rather than pushing any of them past the border.
    int need = std::max(0, natural_h - box_h);
    close_gap(block_gap, 8, 4, need);    // the group name and each number's bar to what follows
    close_gap(run_gap, 14, 1, need);     // the block above the run band to the band
    close_gap(bar_gap, 6, 3, need);      // each number to the bar under it
    close_gap(group_gap, 8, 1, need);    // the group name to the first row
    close_gap(title_y, 8, 1, need);      // the title to the panel's top edge
    close_gap(footer_gap, 8, 1, need);   // the footer line to the panel's edge
    const int remaining = std::max(0, need);

    // The beat panels are the last thing in the panel that can give way, and they only give
    // way as far as one number's own height: they are the rows that carry the beat numbers, so
    // every gap above them gives up its air before they are touched.  With the minimum window
    // height, those gaps have already given up enough that this never bites.
    const int panels_h = std::max(line_h, beat_panels_h - remaining);
    const int box_x = (width_ - box_w) / 2;
    const int box_y = std::max(6, (wf_height - box_h) / 2);

    SDL_SetRenderDrawBlendMode(renderer_, SDL_BLENDMODE_NONE);
    SDL_SetRenderDrawColor(renderer_, kPanelFace.r, kPanelFace.g, kPanelFace.b, 255);
    SDL_Rect box{box_x, box_y, box_w, box_h};
    tools_box_ = box;  // the frame every part recorded below has to stay inside
    SDL_RenderFillRect(renderer_, &box);
    SDL_SetRenderDrawColor(renderer_, 70, 130, 240, 255);
    SDL_Rect borders[4] = {
        {box_x, box_y, box_w, 2},
        {box_x, box_y + box_h - 2, box_w, 2},
        {box_x, box_y, 2, box_h},
        {box_x + box_w - 2, box_y, 2, box_h},
    };
    for (const SDL_Rect& r : borders)
        SDL_RenderFillRect(renderer_, &r);

    if (title && title_h > 0) {
        const int room = std::min(title_w, box_w - 2 * pad_x);
        if (room > 0) {
            SDL_Rect src{0, 0, room, title_h};
            SDL_Rect dst{box_x + (box_w - room) / 2, box_y + title_y, room, title_h};
            SDL_RenderCopy(renderer_, title, &src, &dst);  // clipped, never scaled
        }
    }

    const int content_x = box_x + pad_x;
    const int content_w = box_w - 2 * pad_x;
    const int controls_x = content_x + content_w - controls_w;
    // One column for every number in the panel, in its middle: every number lines up with
    // the ones above and below it, and the column still keeps the widest label's air on its
    // left and room for an octave box and the steppers on its right.
    const int value_x =
        std::min(std::max(content_x + (content_w - value_w) / 2, content_x + label_w + 12),
                 controls_x - tight_flank_gap - double_box_w - value_w);
    // What the gaps between the octave boxes and the number can be: as much room as the panel
    // leaves on the tighter side - the right, where the steppers stand - measured outward
    // from the column, which is what keeps the number centred between its boxes.
    const int flank_room =
        std::min(value_x - (content_x + bpm_label_w) - half_box_w,
                 controls_x - 6 - (value_x + value_w) - double_box_w);
    const int flank_gap = std::max(tight_flank_gap, std::min(wide_flank_gap, flank_room));

    int y = box_y + title_y + title_h + group_gap;
    if (group && group_h > 0) {
        SDL_Rect dst{content_x, y, group_w, group_h};
        SDL_RenderCopy(renderer_, group, nullptr, &dst);
    }
    y += group_h + block_gap;

    for (const Number& n : numbers) {
        const bool is_bpm = n.row == kRowMetroBpm;
        const int min = row_min(n.row), max = row_max(n.row);
        // A quiet row is still a row: it can be typed in and dragged even while nothing
        // this run does with it, so that switching practice on finds it holding the number
        // the user put there rather than the one they last saw the click at.
        const SDL_Color label_live = rgb(90, 180, 255), number_live = number_color(n.row);
        SDL_Texture* label = text(font_bold_, n.label, n.dim ? dimmed(label_live) : label_live);
        SDL_Texture* value = text(font_bold_, number_text(n.row, n.value).c_str(),
                                  n.dim ? dimmed(number_live) : number_live);

        int w = 0, h = line_h;
        if (label) {
            measure(label, w, h);
            SDL_Rect dst{content_x, y, w, h};
            SDL_RenderCopy(renderer_, label, nullptr, &dst);
        }
        // 'half' and 'double', either side of the tempo's number.  A striking that marks
        // at two grains leaves two readings a whole octave apart, and these boxes are how
        // that is settled by hand.  They hang on either side of the column rather than
        // standing in front of the number: the tempo's digits stay where the ceiling's and
        // the bar's do, and the boxes are what move to make room for them.  They follow the
        // number's own bounds: 'half' dims at the floor, 'double' at the top, the way [-]
        // and [+] do.  Both are drawn or neither is, so the number stays centred between
        // its boxes.
        const int value_at = value_x;
        int boxes_w = 0;
        auto flanks_fit = [&](int gap) {
            return value_x - gap - half_box_w >= content_x + bpm_label_w &&
                   value_x + value_w + gap + double_box_w <= controls_x - 6;
        };
        if (is_bpm && half_w > 0 && double_w > 0 && flanks_fit(flank_gap))
            boxes_w = half_box_w + flank_gap + value_w + flank_gap + double_box_w;
        if (value) {
            measure(value, w, h);
            // The column is as wide as the widest number the row can hold, and what each
            // number is drawn on is the middle of it: '4' lines up with '250' down the
            // centre of the digits rather than down their left edges.
            const int digits_at = value_at + (value_w - w) / 2;
            SDL_Rect dst{digits_at, y, std::max(1, w), h};
            SDL_RenderCopy(renderer_, value, nullptr, &dst);
        }
        if (boxes_w > 0) {
            const SDL_Rect half_cell{value_x - flank_gap - half_box_w, y - 4, half_box_w,
                                     line_h + 8};
            const SDL_Rect double_cell{value_at + value_w + flank_gap, y - 4, double_box_w,
                                       line_h + 8};
            const auto octave_box = [this, &measure](const SDL_Rect& cell, const char* word,
                                                     bool live) {
                const SDL_Color fill = live ? rgb(34, 42, 60) : rgb(28, 30, 36);
                const SDL_Color edge = live ? rgb(90, 130, 200) : rgb(60, 66, 80);
                const SDL_Color ink = live ? rgb(120, 180, 255) : rgb(60, 80, 110);
                SDL_SetRenderDrawColor(renderer_, fill.r, fill.g, fill.b, 255);
                SDL_RenderFillRect(renderer_, &cell);
                SDL_SetRenderDrawColor(renderer_, edge.r, edge.g, edge.b, 255);
                SDL_RenderDrawRect(renderer_, &cell);
                SDL_Texture* glyph = text(font_bold_, word, ink);
                if (glyph) {
                    int gw = 0, gh = 0;
                    measure(glyph, gw, gh);
                    SDL_Rect dst{cell.x + (cell.w - gw) / 2, cell.y + 4, std::max(1, gw), gh};
                    SDL_RenderCopy(renderer_, glyph, nullptr, &dst);
                }
            };
            const bool half_live = n.value > min;
            const bool double_live = n.value < max;
            octave_box(half_cell, "half", half_live);
            octave_box(double_cell, "double", double_live);
            // A box that would have to run past the end of the range is drawn quiet and
            // answers nothing, the way a dimmed [+] is not a step.  It is the octave
            // below a tempo at the floor that is not a tempo at all.
            if (half_live)
                hit_boxes_.push_back({half_cell, kRowMetroHalf});
            if (double_live)
                hit_boxes_.push_back({double_cell, kRowMetroDouble});
        }
        // [-] and [+], the same boxes and the same dimming at the end of a range as the
        // settings rows use.  The clickable band stops short of them: pressing a stepper
        // is not also a click on the number, and a click on the number types it in.
        const SDL_Color step_live = rgb(120, 180, 255), step_dead = rgb(60, 80, 110);
        const SDL_Color live = n.dim ? dimmed(step_live) : step_live,
                       dead = n.dim ? dimmed(step_dead) : step_dead;
        struct Glyph {
            const char* glyph;
            SDL_Color color;
            bool minus;
        };
        const Glyph glyphs[2] = {
            {"[-]", n.value > min ? live : dead, true},
            {"[+]", n.value < max ? live : dead, false},
        };
        int sx = controls_x;
        for (const Glyph& g : glyphs) {
            SDL_Rect cell{sx, y - 4, step_w, line_h + 8};
            SDL_SetRenderDrawColor(renderer_, 50, 65, 95, 255);
            SDL_RenderDrawRect(renderer_, &cell);
            SDL_Texture* glyph = text(font_bold_, g.glyph, g.color);
            if (glyph) {
                int gw = 0, gh = 0;
                measure(glyph, gw, gh);
                SDL_Rect dst{sx + (step_w - gw) / 2, y, std::max(1, gw), gh};
                SDL_RenderCopy(renderer_, glyph, nullptr, &dst);
            }
            hit_steps_.push_back({cell, n.row, g.minus ? -1 : 1});
            sx += step_w + step_gap;
        }
        // Click the number, then type into it.  A row without flanks makes the whole
        // stretch from label to steppers clickable, which is wide enough to be easy to
        // hit; the tempo's row hands that stretch to its two octave boxes, so there the
        // clickable place is the number itself and the boxes beside it are their own.
        const int band_x = content_x - 6;
        const SDL_Rect band =
            boxes_w > 0 ? SDL_Rect{value_at - 8, y - 5, value_w + 16, line_h + 10}
                        : SDL_Rect{band_x, y - 5, std::max(1, controls_x - 6 - band_x),
                                   line_h + 10};
        hit_rows_.push_back({band, n.row});
        y += line_h;

        // The bar: the filled part reaches the value's own place on it, so the bar says
        // what the number says.  It has the whole row to itself now the tap button moved
        // down beside START.
        const int track_w = content_w;
        SDL_Rect track{content_x, y + bar_gap, track_w, bar_h};
        SDL_SetRenderDrawColor(renderer_, 38, 42, 52, 255);
        SDL_RenderFillRect(renderer_, &track);
        const int fill_w = static_cast<int>((n.value - min) / double(std::max(1, max - min)) *
                                                (track_w - 1) +
                                            0.5);
        const SDL_Rect fill{track.x, track.y, std::max(0, fill_w), track.h};
        if (fill.w > 0) {
            const SDL_Color bar_live = rgb(70, 130, 240);
            const SDL_Color reach = n.dim ? dimmed(bar_live) : bar_live;
            SDL_SetRenderDrawColor(renderer_, reach.r, reach.g, reach.b, 255);
            SDL_RenderFillRect(renderer_, &fill);
        }
        const SDL_Color knob_ink = n.dim ? dimmed(number_live) : number_live;
        SDL_SetRenderDrawColor(renderer_, knob_ink.r, knob_ink.g, knob_ink.b, 255);
        const int knob_x = track.x + std::min(track.w - 3, std::max(0, fill_w - 1));
        SDL_Rect knob{knob_x, track.y - 2, 3, track.h + 4};
        SDL_RenderFillRect(renderer_, &knob);
        SDL_SetRenderDrawColor(renderer_, 90, 100, 120, 255);
        SDL_RenderDrawRect(renderer_, &track);
        hit_sliders_.push_back({track, fill, n.row, min, max});

        y += bar_h + bar_gap + block_gap;
    }

    // One panel per beat, in beat order across the panel's width, each carrying the number
    // of the beat it stands for.  A panel lights for the beat whose click just sounded, so
    // the light walks along the row at the tempo the click runs at and the bar the click is
    // counting becomes visible.  The first panel is green because its click sounds different
    // from the rest; the others are the grey of the bars they sit under.  While the click is
    // stopped none is lit.
    const int beats = std::max(1, row_value(kRowMetroBeats));
    const int panel_gap = 6;
    const int panel_room = std::max(0, content_w - (beats - 1) * panel_gap);
    const int panel_base = panel_room / beats;
    const int panel_extra = panel_room - panel_base * beats;
    const int sounding = lit_beat();
    if (panel_base >= 14) {
        const auto beat_panel = [&](int x, int w, int row_y, int cell_h, int b,
                                    const std::string& number) {
            const bool lit = b == sounding;
            SDL_Color fill = rgb(38, 42, 52), edge = rgb(90, 100, 120);
            if (lit) {
                fill = b == 0 ? rgb(60, 200, 120) : rgb(150, 158, 172);
                edge = b == 0 ? rgb(140, 255, 185) : rgb(215, 225, 240);
            } else if (b == 0) {
                fill = rgb(24, 44, 32);
                edge = rgb(70, 150, 105);
            }
            SDL_Rect cell{x, row_y, w, cell_h};
            SDL_SetRenderDrawColor(renderer_, fill.r, fill.g, fill.b, 255);
            SDL_RenderFillRect(renderer_, &cell);
            SDL_SetRenderDrawColor(renderer_, edge.r, edge.g, edge.b, 255);
            SDL_RenderDrawRect(renderer_, &cell);
            // The beat's number, inside the panel when the panel is wide and tall enough.
            SDL_Texture* digit = text(font_bold_, number.c_str(),
                                      lit ? rgb(255, 255, 255) : rgb(150, 150, 150));
            if (!digit)
                return;
            int dw = 0, dh = 0;
            measure(digit, dw, dh);
            if (dw + 6 > cell.w || dh + 8 > cell.h)
                return;
            SDL_Rect dst{cell.x + (cell.w - dw) / 2, cell.y + (cell.h - dh) / 2, dw, dh};
            SDL_RenderCopy(renderer_, digit, nullptr, &dst);
        };

        int px = content_x;
        for (int b = 0; b < beats; ++b) {
            const int w = panel_base + (b < panel_extra ? 1 : 0);
            beat_panel(px, w, y, panels_h, b, std::to_string(b + 1));
            tool_panels_.push_back({SDL_Rect{px, y, w, panels_h}, b});
            px += w + panel_gap;
        }
        y += panels_h + block_gap;
    }

    // 'Tap tempo', START / STOP and 'Get song BPM' on one row under the beat panels: 'Tap
    // tempo' to the left of START because its taps feed the number the click runs at, START
    // keeping the width and the place it had, the measuring button to its right, and the
    // three centred as a unit when the panel is wide enough for them at their own widths.
    // No button dims with another's business: START dims with no sound card to run the click
    // on, 'Tap tempo' with no metronome to feed, the measuring button with no file to read a
    // tempo out of.  Where the row is too narrow for all three, START and the tap button keep
    // their own widths and the measuring button takes whatever is left, its words clipped.
    int buttons_bottom = y - block_gap + run_gap;
    if (run_w > 0) {
        const int band_gap = 12;
        const int btn_w = std::min(run_w + 2 * button_pad_x, content_w);
        const int tap_band_w = tap_w > 0 ? std::min(tap_w + 2 * button_pad_x, content_w) : 0;
        const int own_w = btn_w + band_gap + detect_w + 2 * button_pad_x +
                          (tap_band_w > 0 ? band_gap + tap_band_w : 0);
        const int button_row_w = std::min(own_w, content_w);
        const int detect_band_w =
            std::max(1, button_row_w - btn_w - band_gap -
                            (tap_band_w > 0 ? band_gap + tap_band_w : 0));
        const int band_x = box_x + (box_w - button_row_w) / 2;
        const int band_y = y - block_gap + run_gap;
        SDL_Rect tap_band{band_x, band_y, tap_band_w, run_band_h};
        SDL_Rect btn{band_x + (tap_band_w > 0 ? tap_band_w + band_gap : 0), band_y, btn_w,
                     run_band_h};
        SDL_Rect detect_btn{btn.x + btn_w + band_gap, band_y, detect_band_w, run_band_h};

        const SDL_Color tap_fill = has_metro ? rgb(34, 42, 60) : rgb(28, 30, 36);
        const SDL_Color tap_edge = has_metro ? rgb(90, 130, 200) : rgb(60, 66, 80);
        if (tap_band_w > 0) {
            SDL_SetRenderDrawColor(renderer_, tap_fill.r, tap_fill.g, tap_fill.b, 255);
            SDL_RenderFillRect(renderer_, &tap_band);
            SDL_SetRenderDrawColor(renderer_, tap_edge.r, tap_edge.g, tap_edge.b, 255);
            SDL_Rect tap_border[4] = {
                {tap_band.x, tap_band.y, tap_band.w, 1},
                {tap_band.x, tap_band.y + tap_band.h - 1, tap_band.w, 1},
                {tap_band.x, tap_band.y, 1, tap_band.h},
                {tap_band.x + tap_band.w - 1, tap_band.y, 1, tap_band.h},
            };
            for (const SDL_Rect& r : tap_border)
                SDL_RenderFillRect(renderer_, &r);
            if (tap) {
                const int room = std::min(tap_w, tap_band.w - 2);
                SDL_Rect src{0, 0, std::max(1, room), tap_h};
                SDL_Rect dst{tap_band.x + (tap_band.w - room) / 2, tap_band.y + button_pad_y,
                             std::max(1, room), tap_h};
                SDL_RenderCopy(renderer_, tap, &src, &dst);  // clipped, never scaled
            }
            hit_rows_.push_back({tap_band, kRowMetroTap});
        }
        const SDL_Color btn_fill = running ? rgb(90, 40, 40) : rgb(34, 60, 46);
        const SDL_Color btn_edge = running ? rgb(200, 90, 90) : rgb(90, 200, 150);
        if (!has_metro) {
            const SDL_Color dull = rgb(40, 42, 48);
            SDL_SetRenderDrawColor(renderer_, dull.r, dull.g, dull.b, 255);
        }
        else
            SDL_SetRenderDrawColor(renderer_, btn_fill.r, btn_fill.g, btn_fill.b, 255);
        SDL_RenderFillRect(renderer_, &btn);
        if (has_metro)
            SDL_SetRenderDrawColor(renderer_, btn_edge.r, btn_edge.g, btn_edge.b, 255);
        else {
            const SDL_Color dull = rgb(70, 74, 84);
            SDL_SetRenderDrawColor(renderer_, dull.r, dull.g, dull.b, 255);
        }
        SDL_Rect border[4] = {
            {btn.x, btn.y, btn.w, 1},
            {btn.x, btn.y + btn.h - 1, btn.w, 1},
            {btn.x, btn.y, 1, btn.h},
            {btn.x + btn.w - 1, btn.y, 1, btn.h},
        };
        for (const SDL_Rect& r : border)
            SDL_RenderFillRect(renderer_, &r);
        if (run) {
            const int room = std::min(run_w, btn.w - 2);
            SDL_Rect src{0, 0, std::max(1, room), run_h};
            SDL_Rect dst{btn.x + (btn_w - room) / 2, btn.y + button_pad_y, std::max(1, room),
                         run_h};
            SDL_RenderCopy(renderer_, run, &src, &dst);
        }
        hit_rows_.push_back({btn, kRowMetroRun});
        SDL_SetRenderDrawColor(renderer_, has_file ? 34 : 28, has_file ? 42 : 30,
                               has_file ? 60 : 36, 255);
        SDL_RenderFillRect(renderer_, &detect_btn);
        const SDL_Color detect_edge = has_file ? rgb(90, 130, 200) : rgb(60, 66, 80);
        SDL_SetRenderDrawColor(renderer_, detect_edge.r, detect_edge.g, detect_edge.b, 255);
        SDL_Rect detect_border[4] = {
            {detect_btn.x, detect_btn.y, detect_btn.w, 1},
            {detect_btn.x, detect_btn.y + detect_btn.h - 1, detect_btn.w, 1},
            {detect_btn.x, detect_btn.y, 1, detect_btn.h},
            {detect_btn.x + detect_btn.w - 1, detect_btn.y, 1, detect_btn.h},
        };
        for (const SDL_Rect& r : detect_border)
            SDL_RenderFillRect(renderer_, &r);
        if (detect) {
            const int room = std::min(detect_w, detect_btn.w - 2);
            SDL_Rect src{0, 0, std::max(1, room), detect_h};
            SDL_Rect dst{detect_btn.x + (detect_btn.w - room) / 2, detect_btn.y + button_pad_y,
                         std::max(1, room), detect_h};
            SDL_RenderCopy(renderer_, detect, &src, &dst);  // clipped, never scaled
        }
        hit_rows_.push_back({detect_btn, kRowMetroDetect});
        buttons_bottom = btn.y + run_band_h;
    }

    if (footer && footer_h > 0) {
        // A sentence wider than the panel is told the short way rather than cut off in the
        // middle of a word at the border: the panel is only ever as narrow as the tempo's
        // row needs, and that is not always as wide as a whole sentence is long.
        if (footer_w > box_w - 2 * pad_x && footer_short != footer_line) {
            footer = text(font_, footer_short.c_str(), rgb(120, 180, 255));
            measure(footer, footer_w, footer_h);
        }
        const int room = std::min(footer_w, box_w - 2 * pad_x);
        if (room > 0) {
            SDL_Rect src{0, 0, room, footer_h};
            SDL_Rect dst{box_x + (box_w - room) / 2, box_y + box_h - footer_h - footer_gap,
                         room, footer_h};
            SDL_RenderCopy(renderer_, footer, &src, &dst);  // clipped, never scaled
            tools_footer_line_ = dst;
            tools_footer_cut_ = room < footer_w;  // a word the panel could not show whole
        }
    }
    // The reading line above the footer line.  Where the panel is squeezed shorter than
    // both lines need, it is the reading that goes un-drawn rather than the buttons being
    // covered by it.
    if (bpm_text && bpm_h > 0) {
        const int room = std::min(bpm_w, box_w - 2 * pad_x);
        const int line_y = box_y + box_h - footer_h - footer_gap - read_gap - bpm_h;
        if (room > 0 && line_y >= buttons_bottom + read_gap) {
            SDL_Rect src{0, 0, room, bpm_h};
            SDL_Rect dst{box_x + (box_w - room) / 2, line_y, room, bpm_h};
            SDL_RenderCopy(renderer_, bpm_text, &src, &dst);  // clipped, never scaled
            tools_bpm_line_ = dst;  // drawn, so the panel still had room for what it says
        }
    }
}

// 'Get song BPM': read a tempo out of the loaded file and set the click's number to it.
// The loop marked over the waveform is the part the user means to practise, so where both
// its ends are marked it is the part that gets read; otherwise the reading starts where the
// file does.  Within that span the song is read a piece at a time: a quiet intro, a break or
// a verse that does not keep time is measured too and then passed over, so the answer is
// whichever piece reads most certainly rather than whichever piece comes first, and a song
// that only starts beating a minute in still gets an answer.  Setting the number is the whole
// of the answer: the click is not started here, and a song with nothing to say anywhere
// leaves the tempo exactly where it was.
void Ui::measure_song_bpm() {
    song_bpm_was_ = settings_->metro_bpm();
    song_bpm_span_.clear();
    if (!player_ || player_->duration() <= 0.0) {
        song_bpm_ = TempoGuess{};  // the button is dimmed for a reason: nothing to read
        return;
    }
    double from = 0.0;
    if (player_->loop_start() && player_->loop_end() &&
        *player_->loop_end() > *player_->loop_start())
        from = *player_->loop_start();  // a loop marked backwards is no span at all
    // The file's own one-channel view is what gets read: a stereo file is averaged down to
    // one channel for the waveform anyway, and the detector wants one channel.
    const TempoSpanGuess found =
        estimate_bpm_across_song(player_->waveform_ref(), player_->sample_rate(), from,
                                 settings_->metro_bpm());
    song_bpm_ = found.guess;
    if (song_bpm_.bpm <= 0.0)
        return;  // nothing measured anywhere in the song, so nothing about it is said
    // Where the reading came from is only worth naming when it is not the first piece of
    // what was asked for: a song read from its own beginning, or from the beginning of the
    // marked loop, needs no place to explain itself.
    if (found.start_seconds > from + 1.0)
        song_bpm_span_ = " at " + clock_text(found.start_seconds);
    // The tempo row's own setter: it clamps to the range the row covers, saves the number,
    // and moves a click that is already running from the beat after the one playing now.
    set_row_value(kRowMetroBpm, static_cast<int>(std::lround(song_bpm_.bpm)));
    // The ceiling follows the tempo, because a reading is an answer to "what tempo is
    // this": the ladder that practice mode then climbs is clamped to the song's own
    // tempo and stays there until the user raises the ceiling themselves.  It is written
    // whatever practice mode is doing, the same way the row stays clickable, draggable and
    // typeable while it is drawn quiet: switching practice on afterwards should find the
    // ceiling holding the tempo that was just measured, not an older one.
    set_row_value(kRowMetroCap, settings_->metro_bpm());
}

// Starting and stopping the click.  What has to be arranged is the sound card, not
// the click: a file gives up its output and keeps its place, so the metronome is the
// only thing sounding while it runs, and it is left paused rather than resumed when
// the click stops.  With no file there is nothing to hand over, which is exactly why
// the metronome has an output of its own and runs with nothing loaded.
void Ui::start_metronome() {
    if (!metronome_ || metronome_->running())
        return;
    metronome_->set_bpm(settings_->metro_bpm());
    metronome_->set_beats(settings_->metro_beats());
    // Practice mode is a state of the window rather than of the file, so the click
    // practises on the same switch and with the same number: the tempo START runs at
    // is where the ladder begins, and every bar that finishes adds the practice step
    // to it, in BPM rather than in percent.
    metronome_->set_practice(practice_on_, settings_->practice_step_pct(),
                             settings_->metro_cap_bpm());
    if (player_) {
        player_->pause();
        player_->pause_output();
    }
    metronome_->start();
}

// Stopping is what several unrelated moments leave behind - the panel put away, a
// file opened, the window closed - so it answers for the case where nothing was
// running, and giving the card back to a file that never lent it out is harmless.
void Ui::stop_metronome(bool resume_output) {
    if (metronome_ && metronome_->running())
        metronome_->stop();
    if (player_ && resume_output)
        player_->resume_output();
}

void Ui::toggle_metronome() {
    if (metronome_running())
        stop_metronome();
    else
        start_metronome();
}

// 'Tap tempo': the tempo a hand is keeping is the gap between its taps, so each tap
// is measured against the one before it.  A tap that comes after a long pause starts
// the row of taps again - it is somebody beginning a new tempo, not a very slow one -
// and a gap much longer than the rest of them is a hesitation rather than a beat, so
// it is left out of the average.  One tap holds no gap, so nothing moves until there
// are two.
void Ui::register_tap() {
    const auto now = std::chrono::steady_clock::now();
    const double kForgetAfter = 2.5;  // seconds of silence that end the tapped row
    const size_t kKeepTaps = 6;       // enough to average, few enough to stay lively

    if (!taps_.empty() && std::chrono::duration<double>(now - taps_.back()).count() > kForgetAfter)
        taps_.clear();
    taps_.push_back(now);
    if (taps_.size() > kKeepTaps)
        taps_.erase(taps_.begin(), taps_.begin() + (taps_.size() - kKeepTaps));
    if (taps_.size() < 2)
        return;

    std::vector<double> gaps;
    for (size_t i = 1; i < taps_.size(); ++i)
        gaps.push_back(std::chrono::duration<double>(taps_[i] - taps_[i - 1]).count());
    auto mean_of = [](const std::vector<double>& v) {
        double total = 0.0;
        for (double g : v)
            total += g;
        return total / double(v.size());
    };
    // The middle of the row, rather than its average, is what one odd tap cannot
    // move: measure against it and a hesitation - a hand losing a beat, a tap too
    // soon after the last one - drops out instead of dragging the tempo with it.
    std::vector<double> sorted = gaps;
    std::sort(sorted.begin(), sorted.end());
    const double middle = sorted[sorted.size() / 2];
    std::vector<double> kept;
    for (double g : gaps)
        if (g >= middle * 0.5 && g <= middle * 2.0)
            kept.push_back(g);
    if (kept.empty())
        kept = gaps;

    const double seconds = mean_of(kept);
    if (seconds <= 0.0)
        return;
    // The clamp belongs to the number, not to here: a hand tapping faster than 250
    // BPM, or slower than 30, gets the nearest end of the range.
    set_row_value(kRowMetroBpm, static_cast<int>(60.0 / seconds + 0.5));
}

// A slider being held: the track's own x and width are remembered, because a motion
// event carries only a position and has to be turned back into a number on the range
// the track was drawn with.
void Ui::begin_drag(const HitSlider& slider) {
    drag_row_ = slider.row;
    drag_min_ = slider.min;
    drag_max_ = slider.max;
    drag_track_x_ = slider.track.x;
    drag_track_w_ = slider.track.w;
}

void Ui::drag_to(int x) {
    if (drag_row_ < 0 || drag_track_w_ <= 1)
        return;
    const int span = std::max(1, drag_max_ - drag_min_);
    const double frac = double(x - drag_track_x_) / double(drag_track_w_ - 1);
    set_row_value(static_cast<Row>(drag_row_), drag_min_ + static_cast<int>(frac * span + 0.5));
}

// Ask the desktop for a file.  The dialog blocks, so it runs on a worker thread
// and the window keeps redrawing and answering keys meanwhile.  The answer comes
// back through the shared request, not through Ui: the window can be closed while
// the dialog is still up, and the worker must then have nothing stale to write to.
void Ui::request_open_file() {
    if (request_ && request_->open.load(std::memory_order_acquire))
        return;  // a dialog is already open

    if (picker_tool().empty()) {
        set_status("No file picker found: install zenity or kdialog", 8.0);
        std::fprintf(stderr, "No file picker found: install zenity or kdialog, "
                             "or set ZVUK_FILE_PICKER\n");
        return;
    }

    auto request = std::make_shared<FileRequest>(settings_->last_dir(),
                                                 window_title());
    request_ = request;
    std::thread([request] {
        std::string path = pick_audio_file(request->start_dir_, request->title_);
        request->path = std::move(path);  // empty means the user cancelled
        request->open.store(false, std::memory_order_release);
    }).detach();
}

// Once per frame: has a dialog answered?  Then open what it chose.
void Ui::finish_open_file() {
    if (!request_ || request_->open.load(std::memory_order_acquire))
        return;
    std::string path = std::move(request_->path);
    request_.reset();
    if (path.empty())
        return;  // cancelled: keep the current file
    std::string error;
    if (!open_file(path, error))
        std::fprintf(stderr, "Could not open %s: %s\n", path.c_str(),
                     error.empty() ? "no loader installed" : error.c_str());
}

// Read `path` through the loader main.cpp installed and attach what it builds:
// the end result of the "Load" button, the L key, and the tests.  An empty `path`
// asks the desktop instead, which is asynchronous and lands through
// finish_open_file().
bool Ui::open_file(const std::string& path, std::string& error) {
    if (path.empty()) {
        request_open_file();
        return true;  // nothing has gone wrong, nothing has happened yet
    }
    // The file is about to take the sound card, so the click is put away before the
    // loader opens a device of its own: the two are never sounding at the same time,
    // and never holding an output at the same time either.
    stop_metronome(/*resume_output=*/false);
    if (!loader_) {
        error = "no loader installed";
        return false;
    }
    Player* player = loader_(path, error);
    if (!player) {
        set_status("Could not open: " + (error.empty() ? path : error), 6.0);
        if (error.empty())
            error = path;
        return false;
    }
    title_ = path;  // the window names the file it is showing
    set_player(player);
    settings_->set_last_dir(directory_of(path));
    status_message_.clear();
    return true;
}

void Ui::set_status(const std::string& message, double seconds) {
    status_message_ = message;
    status_until_ = std::chrono::steady_clock::now() +
                    std::chrono::milliseconds(static_cast<long long>(seconds * 1000.0));
}

std::string Ui::status_message() const {
    if (status_message_.empty() || std::chrono::steady_clock::now() >= status_until_)
        return std::string();
    return status_message_;
}

void Ui::draw_help_overlay() {
    // One texture per line, in both fonts, measured as it is rendered: the widest key
    // and the widest description are what the column has to carry, and the tallest
    // line of text is the pitch the lines step by.  A section heading is the title's
    // style on a line of its own - white, in the bold font, centered across the box -
    // so it gets the title's color here and no description of its own.
    std::vector<HelpRow> table = help_table(settings_);
    const int n = static_cast<int>(table.size());
    std::vector<SDL_Texture*> key_tex(n, nullptr), desc_tex(n, nullptr);
    int line_h = 20;
    for (int i = 0; i < n; ++i) {
        key_tex[i] = text(font_bold_, table[i].key,
                          table[i].head ? rgb(255, 255, 255) : rgb(90, 180, 255));
        if (!table[i].head)
            desc_tex[i] = text(font_, table[i].desc, rgb(210, 210, 210));
        if (!key_tex[i] && !desc_tex[i])
            continue;
        int w = 0, h = 0;
        if (key_tex[i]) {
            SDL_QueryTexture(key_tex[i], nullptr, nullptr, &w, &h);
            table[i].key_w = w;
            line_h = std::max(line_h, h);
        }
        if (desc_tex[i]) {
            SDL_QueryTexture(desc_tex[i], nullptr, nullptr, &w, &h);
            table[i].desc_w = w;
            line_h = std::max(line_h, h);
        }
    }
    if (line_h <= 0)
        return;

    // The box, the room in it, and the rows it shows at once.  The scroll is kept
    // inside the table every time the overlay is drawn, so a resized window that
    // shows fewer rows than before cannot leave the table scrolled past its bottom.
    const HelpLayout lay = help_layout_for(width_, height_, table, line_h);
    help_scroll_max_ = std::max(0, n - lay.rows_visible);
    help_scroll_ = std::min(std::max(0, help_scroll_), help_scroll_max_);
    help_visible_ = lay.rows_visible;
    help_trough_ = {};
    help_bar_ = {};
    const int box_x = lay.box.x, box_y = lay.box.y, box_w = lay.box.w, box_h = lay.box.h;

    // Dim the waveform behind it, then the box.
    SDL_SetRenderDrawBlendMode(renderer_, SDL_BLENDMODE_BLEND);
    SDL_SetRenderDrawColor(renderer_, 0, 0, 0, 180);
    SDL_Rect full{0, 0, width_, height_};
    SDL_RenderFillRect(renderer_, &full);
    SDL_SetRenderDrawBlendMode(renderer_, SDL_BLENDMODE_NONE);

    SDL_SetRenderDrawColor(renderer_, kPanelFace.r, kPanelFace.g, kPanelFace.b, 255);
    SDL_Rect box{box_x, box_y, box_w, box_h};
    SDL_RenderFillRect(renderer_, &box);

    // 2 px outline.
    SDL_SetRenderDrawColor(renderer_, 70, 130, 240, 255);
    SDL_Rect borders[4] = {
        {box_x, box_y, box_w, 2},
        {box_x, box_y + box_h - 2, box_w, 2},
        {box_x, box_y, 2, box_h},
        {box_x + box_w - 2, box_y, 2, box_h},
    };
    for (const SDL_Rect& r : borders)
        SDL_RenderFillRect(renderer_, &r);

    // Title centered at the top of the box, clipped to it rather than scaled down.
    if (SDL_Texture* title_tex = text(font_bold_, "--- CONTROLS & SHORTCUTS ---",
                                      rgb(255, 255, 255))) {
        int w, h;
        SDL_QueryTexture(title_tex, nullptr, nullptr, &w, &h);
        const int room = std::min(w, std::max(1, box_w - 2 * kHelpPadRight));
        SDL_Rect src{0, 0, room, h};
        SDL_Rect dst{box_x + (box_w - room) / 2, box_y + 16, room, h};
        SDL_RenderCopy(renderer_, title_tex, &src, &dst);  // clipped, never scaled
    }

    // The scrollbar, only when the window leaves a row out.  The trough is the
    // height the rows have; the thumb is the share of the table the window shows,
    // and it travels the room that share does not need.
    if (help_scroll_max_ > 0) {
        const int trough_x = box_x + box_w - kHelpPadRight - kHelpScrollW;
        const int trough_h = std::max(1, box_h - kHelpHead - kHelpTail);
        help_trough_ = {trough_x, box_y + kHelpHead, kHelpScrollW, trough_h};
        SDL_SetRenderDrawColor(renderer_, 28, 30, 36, 255);
        SDL_RenderFillRect(renderer_, &help_trough_);
        SDL_SetRenderDrawColor(renderer_, 60, 66, 80, 255);
        SDL_RenderDrawRect(renderer_, &help_trough_);

        const int thumb_h = std::max(kHelpScrollMinThumb, trough_h * lay.rows_visible / n);
        const int travel = std::max(0, trough_h - thumb_h);
        const int thumb_y = help_trough_.y + travel * help_scroll_ / help_scroll_max_;
        help_bar_ = {trough_x, thumb_y, kHelpScrollW, thumb_h};
        SDL_SetRenderDrawColor(renderer_, 90, 180, 255, 255);
        SDL_RenderFillRect(renderer_, &help_bar_);
        SDL_SetRenderDrawColor(renderer_, 150, 215, 255, 255);
        SDL_RenderDrawRect(renderer_, &help_bar_);
    }

    // The lines the window shows, starting at the one the table is scrolled to, and no
    // more than the window is measured to show: the tightest stretch of the table is
    // what sets that number, and a stretch with less air in it simply leaves a little
    // more air under it.  A line's top is where it is drawn, so `y` steps by the pitch
    // help_layout_for() measured - the row pitch plus the air the line asked for, above
    // a section heading or at a break between subsections - except for the first line
    // drawn, which has the title band above it instead.  That is the whole of the step:
    // the line's own height is inside the pitch, and counting it again would put the
    // lines twice as far apart as the layout thinks, leaving the bottom of the table out
    // of a box the scrollbar claims has scrolled to it.  A section heading is centered
    // across the box and clipped to it, like the title; a description is cut at its
    // column edge, never squeezed to fit it.
    const int key_x = box_x + lay.pad_left;
    const int desc_x = key_x + lay.key_width + lay.key_gap;
    const int last_line = std::min(n, help_scroll_ + lay.rows_visible);
    int y = box_y + kHelpHead;
    for (int i = help_scroll_; i < last_line; ++i) {
        const HelpRow& row = table[i];
        if (i > help_scroll_)
            y += lay.row_pitch + row.air;
        if (y + line_h > box_y + box_h - kHelpTail)
            break;  // a line is never drawn past the bottom of the box
        if (key_tex[i]) {
            int w, h;
            SDL_QueryTexture(key_tex[i], nullptr, nullptr, &w, &h);
            const int room = std::min(w, std::max(1, row.head ? box_w - 2 * kHelpPadLeft
                                                              : lay.key_width));
            SDL_Rect src{0, 0, room, h};
            SDL_Rect dst{row.head ? box_x + (box_w - room) / 2 : key_x, y, room, h};
            SDL_RenderCopy(renderer_, key_tex[i], &src, &dst);  // clipped, never scaled
        }
        if (desc_tex[i] && lay.desc_width > 0) {
            int w, h;
            SDL_QueryTexture(desc_tex[i], nullptr, nullptr, &w, &h);
            const int room = std::min(w, lay.desc_width);
            SDL_Rect src{0, 0, room, h};
            SDL_Rect dst{desc_x, y, room, h};
            SDL_RenderCopy(renderer_, desc_tex[i], &src, &dst);  // clipped, never scaled
        }
    }
}

// The shortcut table itself: its lines in the order the overlay draws them, the rows
// of each section under a heading for that section.  The lines that quote a setting
// carry the numbers the settings panel holds, so the help menu says what the keys
// actually do right now.
std::vector<HelpRow> help_table(const Settings* settings) {
    const int step_pct =
        settings ? settings->speed_step_pct() : Settings::kDefaultSpeedStepPct;
    const int prac_step = settings ? settings->practice_step_pct()
                                   : Settings::kDefaultPracticeStepPct;
    const int prac_max = settings ? settings->practice_max_pct()
                                  : Settings::kDefaultPracticeMaxPct;
    const int skip_sec = settings ? settings->skip_step_sec() : Settings::kDefaultSkipStepSec;
    const std::string step_word = "Speed +/- " + std::to_string(step_pct) + "% steps (0.25-4.00x); "
                                  "in the tools, tempo " + std::to_string(kMetroKeyStep) + " BPM";
    const std::string skip_word = "Skip back / forward " + std::to_string(skip_sec) + " s";
    const std::string pitch_word = "Pitch up / down (1 semitone); " +
                                   std::to_string(kMetroKeyStepCtrl) + " BPM in the tools";
    const std::string fine_word = "Fine pitch (10 cents); " +
                                  std::to_string(kMetroKeyStepCtrlShift) + " BPM in the tools";
    const std::string prac_word = "Practice: +" + std::to_string(prac_step) + "% per rep (cap " +
                                  std::to_string(prac_max) + "%), click +" +
                                  std::to_string(prac_step) + " BPM a bar up to the cap";

    // A heading takes a line of its own: its text is the whole line, centered in the
    // box in the title's style, and the air above it is what separates one section
    // from the next.  A break between the subsections inside one section asks for
    // less.  Both are the same in every window.
    auto heading = [](const char* title) {
        HelpRow row;
        row.key = title;
        row.head = true;
        row.air = kHelpSectionAir;
        return row;
    };
    auto subgroup = [](HelpRow row) {
        row.air = kHelpGroupAir;
        return row;
    };

    return {
        // The window itself first, and its section is the one the sketch leaves
        // untitled: these are the keys that work whatever is loaded.
        {"F1", "Toggle this help menu"},
        {"Tab", "Show / hide the tools (the metronome)"},
        {"S / Esc", "Open / close the settings panel"},
        {"L", "Load a different file (or the Load button)"},

        heading("--- PLAYBACK ---"),
        {"R", "Reset position (to loop-in if set)"},
        {"Left / Right arrow", skip_word},
        {"SPACE", "Play / Pause; in the tools band it starts / stops the metronome"},
        {"I / O", "Mark the loop in / out points"},
        {"K / Backspace", "Clear the loop points"},

        heading("--- SPEED AND PITCH ---"),
        {"+ / -", step_word},
        {"Ctrl + (+/-)", pitch_word},
        {"Ctrl + Shift + (+/-)", fine_word},
        // The same three rungs on the up and down arrows, which are '+', '-'
        // rather than skips, so they follow the keys they stand for.
        subgroup({"Up / Down arrow", step_word}),
        {"Ctrl + Up / Down", pitch_word},
        {"Ctrl + Shift + Up / Down", fine_word},
        subgroup({"0 / Num 0", "Reset speed to 1.00x; Ctrl resets the pitch too"}),

        heading("--- OTHER ---"),
        {"P", prac_word},
        {"B", "Get song BPM: read the loaded waveform's tempo into the metronome"},
        subgroup({"PageUp / PageDown", "Resize window scale +/- 5%"}),
        {"Mouse Wheel", "Zoom in / Zoom out"},
        {"Middle Drag", "Pan timeline"},
    };
}

// Move the thumb to the pointer, which moves the table with it: the thumb covers
// the trough by the share of the table the window shows, so where it sits along the
// trough is how far down the table is scrolled.
void Ui::drag_help_bar(int y) {
    const int travel = help_trough_.h - help_bar_.h;
    if (travel <= 0 || help_scroll_max_ <= 0)
        return;
    const int pos = std::max(0, std::min(travel, y - help_drag_grab_ - help_trough_.y));
    help_scroll_ = pos * help_scroll_max_ / travel;
}

// Settings modal: the three toggles (save speed, save pitch, remember window), the
// three percent fields - typed in or stepped with the boxes beside them - and the
// reset-all button.  Rows are clickable; their rects are recorded in hit_rows_,
// the stepper boxes in hit_steps_, for the event loop.
void Ui::draw_settings_overlay() {
    hit_rows_.clear();
    hit_steps_.clear();

    struct RowSpec {
        std::string label, value, hint;
        bool clickable;
        bool numeric;  // typed in, and has the [-] [+] steppers beside it
        Row row;
        SDL_Color value_color;
    };
    auto toggle_color = [](bool on) {
        return on ? rgb(120, 220, 140) : rgb(150, 150, 150);
    };
    // A number being typed in shows the digits so far with a caret under them.
    auto number_text = [&](Row r, int value) {
        if (edit_row_ == r)
            return edit_text_ + "_";
        return std::to_string(value);
    };
    auto number_color = [&](Row r) {
        return edit_row_ == r ? rgb(255, 255, 255) : rgb(215, 225, 240);
    };
    const RowSpec rows[] = {
        {"Save speed", settings_->save_speed() ? "ON" : "OFF",
         "auto-save speed", true, false, kRowSpeed,
         toggle_color(settings_->save_speed())},
        {"Save pitch", settings_->save_pitch() ? "ON" : "OFF",
         "auto-save pitch", true, false, kRowPitch,
         toggle_color(settings_->save_pitch())},
        {"Remember window", settings_->remember_window() ? "ON" : "OFF",
         "keeps size/pos", true, false, kRowRemember,
         toggle_color(settings_->remember_window())},
        {"Speed step %", number_text(kRowSpeedStep, settings_->speed_step_pct()),
         "percent per press", true, true, kRowSpeedStep, number_color(kRowSpeedStep)},
        {"Practice step", number_text(kRowPracticeStep, settings_->practice_step_pct()),
         "% song, BPM click", true, true, kRowPracticeStep, number_color(kRowPracticeStep)},
        {"Practice max %", number_text(kRowPracticeMax, settings_->practice_max_pct()),
         "cap for practice", true, true, kRowPracticeMax, number_color(kRowPracticeMax)},
        {"Skip step (sec)", number_text(kRowSkipStep, settings_->skip_step_sec()),
         "Left / Right keys", true, true, kRowSkipStep, number_color(kRowSkipStep)},
    };
    const int row_count = static_cast<int>(sizeof(rows) / sizeof(rows[0]));

    // Measure the panel in the fonts it will be drawn in.  The box is as wide as
    // its widest label, its ON/OFF column and the hint beside them, so a hint is
    // drawn at the width its own text measures instead of being squeezed into
    // whatever the panel had left over.
    int label_w = 0, value_w = 0, hint_w = 0, line_h = 0;
    auto measure = [&](SDL_Texture* tex, int& w, int& h) {
        w = h = 0;
        if (tex)
            SDL_QueryTexture(tex, nullptr, nullptr, &w, &h);
    };

    SDL_Texture* title = text(font_bold_, "--- SETTINGS ---", rgb(255, 255, 255));
    int title_w = 0, title_h = 0;
    measure(title, title_w, title_h);

    SDL_Texture* note = text(font_, "Speed and pitch are remembered per file name.",
                             rgb(150, 150, 150));
    int note_w = 0, note_h = 0;
    measure(note, note_w, note_h);

    SDL_Texture* reset = text(font_bold_, "Reset all saved speeds and pitches",
                              rgb(255, 120, 120));
    int reset_w = 0, reset_h = 0;
    measure(reset, reset_w, reset_h);

    SDL_Texture* footer = text(font_, "S, Esc or click outside this box to close",
                               rgb(120, 180, 255));
    int footer_w = 0, footer_h = 0;
    measure(footer, footer_w, footer_h);

    // The panel's vertical rhythm: the title band, seven rows, the note under
    // them, the reset button, and the line that says how to close the panel.
    const int title_y = 16;                  // air above the title
    const int head_gap = 14;                 // title to the first row
    const int row_air = 11;                  // one row to the next
    const int note_gap = 12;                 // last row to the note
    const int button_gap = 22;               // note to the reset button
    const int button_air = 6;                // air above the button inside its band
    const int button_pad_x = 12, button_pad_y = 6;
    const int footer_gap = 14;               // footer to the bottom edge
    const int head = title_y + title_h + head_gap;
    for (const RowSpec& r : rows) {
        int w, h;
        measure(text(font_bold_, r.label.c_str(), rgb(90, 180, 255)), w, h);
        label_w = std::max(label_w, w);
        line_h = std::max(line_h, h);
        measure(text(font_bold_, r.value.c_str(), r.value_color), w, h);
        value_w = std::max(value_w, w);
        measure(text(font_, r.hint.c_str(), rgb(150, 150, 150)), w, h);
        hint_w = std::max(hint_w, w);
    }
    if (line_h <= 0)
        line_h = 21;
    const int row_pitch = line_h + row_air;

    // The two steppers beside a number are boxes of their own, so they need a
    // column too: [-] then [+], with a gap wide enough to aim at.
    const char* const kStepMinus = "[-]", * const kStepPlus = "[+]";
    const int step_gap = 18;
    int step_w = 0, step_h = 0, other_w = 0, other_h = 0;
    measure(text(font_bold_, kStepMinus, rgb(120, 180, 255)), step_w, step_h);
    measure(text(font_bold_, kStepPlus, rgb(120, 180, 255)), other_w, other_h);
    step_w = std::max(step_w, other_w);
    step_h = std::max(step_h, other_h);
    const int controls_w = 2 * step_w + step_gap;

    const int natural_h = head + row_count * row_pitch + note_gap + note_h + button_gap +
                          button_air + (reset_h + 2 * button_pad_y) + footer_gap + footer_h +
                          footer_gap;
    const SettingsColumns cols =
        settings_columns_for(width_, height_, natural_h, label_w, value_w, hint_w, controls_w);
    const int box_x = cols.box.x, box_y = cols.box.y;
    const int box_w = cols.box.w, box_h = cols.box.h;

    SDL_SetRenderDrawBlendMode(renderer_, SDL_BLENDMODE_BLEND);
    SDL_SetRenderDrawColor(renderer_, 0, 0, 0, 180);
    SDL_Rect full{0, 0, width_, height_};
    SDL_RenderFillRect(renderer_, &full);
    SDL_SetRenderDrawBlendMode(renderer_, SDL_BLENDMODE_NONE);

    SDL_SetRenderDrawColor(renderer_, kPanelFace.r, kPanelFace.g, kPanelFace.b, 255);
    SDL_Rect box{box_x, box_y, box_w, box_h};
    SDL_RenderFillRect(renderer_, &box);

    SDL_SetRenderDrawColor(renderer_, 70, 130, 240, 255);
    SDL_Rect borders[4] = {
        {box_x, box_y, box_w, 2},
        {box_x, box_y + box_h - 2, box_w, 2},
        {box_x, box_y, 2, box_h},
        {box_x + box_w - 2, box_y, 2, box_h},
    };
    for (const SDL_Rect& r : borders)
        SDL_RenderFillRect(renderer_, &r);

    if (title) {
        const int room = std::min(title_w, box_w - 2 * kSettingsPadRight);
        if (room > 0) {
            SDL_Rect src{0, 0, room, title_h};
            SDL_Rect dst{box_x + (box_w - room) / 2, box_y + title_y, room, title_h};
            SDL_RenderCopy(renderer_, title, &src, &dst);  // clipped, never scaled
        }
    }

    int y = box_y + head;
    for (const RowSpec& r : rows) {
        SDL_Texture* label = text(font_bold_, r.label.c_str(), rgb(90, 180, 255));
        SDL_Texture* value = text(font_bold_, r.value.c_str(), r.value_color);
        SDL_Texture* hint = text(font_, r.hint.c_str(), rgb(150, 150, 150));
        int w, h;
        if (label) {
            measure(label, w, h);
            SDL_Rect dst{box_x + cols.label_x, y, w, h};
            SDL_RenderCopy(renderer_, label, nullptr, &dst);
        }
        else {
            h = line_h;
        }
        if (value) {
            measure(value, w, h);
            SDL_Rect dst{box_x + cols.value_x, y, w, h};
            SDL_RenderCopy(renderer_, value, nullptr, &dst);
        }
        if (hint && cols.hint_room > 0) {
            measure(hint, w, h);
            const int room = std::min(w, cols.hint_room);
            SDL_Rect src{0, 0, room, h};
            SDL_Rect dst{box_x + cols.hint_x, y, room, h};
            SDL_RenderCopy(renderer_, hint, &src, &dst);  // clipped, never scaled
        }
        if (r.numeric) {
            // [-] and [+], each in a box of its own.  A stepper at the end of its
            // range is dimmed instead of inert-looking: it says why it does nothing.
            const int value = row_value(r.row);
            const SDL_Color live = rgb(120, 180, 255), dim = rgb(60, 80, 110);
            struct Glyph {
                const char* glyph;
                SDL_Color color;
                bool minus;
            };
            const Glyph glyphs[2] = {
                {kStepMinus, value > row_min(r.row) ? live : dim, true},
                {kStepPlus, value < row_max(r.row) ? live : dim, false},
            };
            int sx = box_x + cols.controls_x;
            for (const Glyph& g : glyphs) {
                SDL_Rect cell{sx, y - 4, step_w, line_h + 8};
                SDL_SetRenderDrawColor(renderer_, 50, 65, 95, 255);
                SDL_RenderDrawRect(renderer_, &cell);
                SDL_Texture* glyph_tex = text(font_bold_, g.glyph, g.color);
                if (glyph_tex) {
                    int tw, th;
                    measure(glyph_tex, tw, th);
                    SDL_Rect dst{sx + (step_w - tw) / 2, y, std::max(1, tw), th};
                    SDL_RenderCopy(renderer_, glyph_tex, nullptr, &dst);
                }
                hit_steps_.push_back({cell, r.row, g.minus ? -1 : 1});
                sx += step_w + step_gap;
            }
        }
        if (r.clickable) {
            // The clickable band covers the row from its label to the end of the
            // hint column, so clicking anywhere along the line toggles it.  A
            // number's band stops short of its steppers, so pressing [-] or [+] is
            // not also a click on the number itself.
            const int row_x = box_x + cols.label_x - 10;
            const int row_right = r.numeric ? box_x + cols.controls_x - 6
                                            : box_x + cols.hint_x + cols.hint_room;
            hit_rows_.push_back({{row_x, y - 5, std::max(1, row_right - row_x), h + 10},
                                 r.row});
        }
        y += row_pitch;
    }

    if (note) {
        const int room = std::min(note_w, box_w - 2 * kSettingsPadRight);
        SDL_Rect src{0, 0, room, note_h};
        SDL_Rect dst{box_x + (box_w - room) / 2, y + note_gap, room, note_h};
        SDL_RenderCopy(renderer_, note, &src, &dst);  // clipped, never scaled
    }
    y += note_gap + note_h + button_gap;

    // "Reset all" button.
    if (reset && y + button_air + (reset_h + 2 * button_pad_y) + footer_gap + footer_h +
                     footer_gap <= box_y + box_h) {
        const int natural_w = reset_w + 2 * button_pad_x;
        const int btn_w = std::min(natural_w, box_w - 2);
        SDL_Rect btn{box_x + (box_w - btn_w) / 2, y + button_air, btn_w,
                     reset_h + 2 * button_pad_y};
        SDL_SetRenderDrawColor(renderer_, 90, 40, 40, 255);
        SDL_RenderFillRect(renderer_, &btn);
        SDL_SetRenderDrawColor(renderer_, 200, 90, 90, 255);
        SDL_Rect border[4] = {
            {btn.x, btn.y, btn.w, 1},
            {btn.x, btn.y + btn.h - 1, btn.w, 1},
            {btn.x, btn.y, 1, btn.h},
            {btn.x + btn.w - 1, btn.y, 1, btn.h},
        };
        for (const SDL_Rect& r : border)
            SDL_RenderFillRect(renderer_, &r);
        const int room = std::min(reset_w, btn_w - 2);
        SDL_Rect src{0, 0, room, reset_h};
        SDL_Rect dst{btn.x + (btn_w - room) / 2, btn.y + button_pad_y, room, reset_h};
        SDL_RenderCopy(renderer_, reset, &src, &dst);  // clipped, never scaled
        hit_rows_.push_back({btn, kRowReset});
    }

    if (footer) {
        const int room = std::min(footer_w, box_w - 2 * kSettingsPadRight);
        SDL_Rect src{0, 0, room, footer_h};
        SDL_Rect dst{box_x + (box_w - room) / 2, box_y + box_h - footer_h - footer_gap, room,
                     footer_h};
        SDL_RenderCopy(renderer_, footer, &src, &dst);  // clipped, never scaled
    }
}

// Left click: the quit 'X', the Settings, Practice and Load buttons and the
// settings overlay rows are handled here; with the overlay open, a click anywhere
// else closes it, after committing whatever number was being typed in.  A click on
// a number's row starts typing in it; a click on its [-] or [+] steps it.  A click
// on the waveform seeks, exactly as before.
void Ui::handle_left_click(int x, int y) {
    // The 'X' first, in both states: it is drawn over an open overlay, and a click
    // meant for it must not be read as "clicked outside the panel".  Quitting
    // dismisses whatever overlay was open on the way.
    if (point_in(close_button_, x, y)) {
        commit_edit();
        show_settings_ = false;
        show_help_ = false;
        quitting_ = true;
        return;
    }

    // The help overlay owns the click while it is open: the scrollbar's thumb is
    // grabbed, its trough pages a screenful, and anywhere else in the window
    // dismisses the overlay.  A press on the thumb keeps the button up to track it.
    if (show_help_) {
        if (help_bar_.w > 0 && point_in(help_bar_, x, y)) {
            help_drag_ = true;
            help_drag_grab_ = y - help_bar_.y;  // where in the thumb the press landed
            return;
        }
        if (help_trough_.w > 0 && point_in(help_trough_, x, y)) {
            const int page = std::max(1, help_visible_);
            help_scroll_ += (y < help_bar_.y) ? -page : page;
            help_scroll_ = std::min(std::max(0, help_scroll_), help_scroll_max_);
            return;
        }
        show_help_ = false;
        return;
    }

    if (show_settings_) {
        if (point_in(settings_button_, x, y)) {
            commit_edit();
            show_settings_ = false;
            return;
        }
        // The steppers are tested first: their boxes sit inside a row band, and a
        // press on one is meant to change the number, not start typing in it.
        for (const HitStep& step : hit_steps_) {
            if (!point_in(step.rect, x, y))
                continue;
            commit_edit();
            step_number(step.row, step.delta);
            return;
        }
        for (const HitRow& hit : hit_rows_) {
            if (!point_in(hit.rect, x, y))
                continue;
            switch (hit.row) {
                case kRowSpeed: {
                    commit_edit();
                    bool on = !settings_->save_speed();
                    settings_->set_save_speed(on);
                    if (on && player_)
                        settings_->set_speed(player_->settings_key(), player_->manual_speed());
                    break;
                }
                case kRowPitch: {
                    commit_edit();
                    bool on = !settings_->save_pitch();
                    settings_->set_save_pitch(on);
                    if (on && player_)
                        settings_->set_pitch(player_->settings_key(), player_->pitch());
                    break;
                }
                case kRowRemember:
                    commit_edit();
                    toggle_remember_window();
                    break;
                case kRowSpeedStep:
                case kRowPracticeStep:
                case kRowPracticeMax:
                case kRowSkipStep:
                    begin_edit(hit.row);  // click the number, then type it in
                    return;               // the edit just started must not be committed
                case kRowReset:
                    commit_edit();
                    settings_->reset_all();
                    break;
            }
            return;
        }
        commit_edit();
        show_settings_ = false;  // clicked outside the box
        return;
    }

    if (point_in(settings_button_, x, y)) {
        show_settings_ = true;
        hit_rows_.clear();
        hit_steps_.clear();
        hit_sliders_.clear();
        return;
    }
    // The tools panel, while it is what the band is showing.  Its parts are read in
    // the order they nest: a stepper box sits beside a number, a number's band and
    // the buttons stop short of the slider tracks under them.  A click on a track is
    // the value jumping to where it was clicked, and the track is then held: the
    // value follows the mouse until the button is released.
    if (show_tools_) {
        // 'half' and 'double' sit inside the tempo's band, so they are read before it: the
        // octave a reading leaves open is what these two settle.
        for (const HitBox& box : hit_boxes_) {
            if (!is_tools_row(box.row) || !point_in(box.rect, x, y))
                continue;
            commit_edit();
            scale_bpm(box.row == kRowMetroHalf ? 0.5 : 2.0);
            return;
        }
        for (const HitStep& step : hit_steps_) {
            if (!is_tools_row(step.row) || !point_in(step.rect, x, y))
                continue;
            commit_edit();
            step_number(step.row, step.delta);
            return;
        }
        for (const HitSlider& slider : hit_sliders_) {
            if (!point_in(slider.track, x, y))
                continue;
            commit_edit();
            begin_drag(slider);
            drag_to(x);
            return;
        }
        for (const HitRow& hit : hit_rows_) {
            if (!is_tools_row(hit.row) || !point_in(hit.rect, x, y))
                continue;
            switch (hit.row) {
                case kRowMetroBpm:
                case kRowMetroCap:
                case kRowMetroBeats:
                    begin_edit(hit.row);  // click the number, then type it in
                    return;               // the edit just started must not be committed
                case kRowMetroTap:
                    commit_edit();
                    register_tap();
                    return;
                case kRowMetroRun:
                    commit_edit();
                    toggle_metronome();
                    return;
                case kRowMetroDetect:
                    commit_edit();
                    measure_song_bpm();
                    return;
                default:
                    return;  // a settings row should not be reachable down here
            }
        }
    }
    // Before the waveform seek: the practice button sits in the panel too, but a
    // click under it should not seek.
    if (point_in(practice_button_, x, y)) {
        toggle_practice();
        return;
    }
    // Before the waveform seek: the "Load" button sits in the panel, but a stray
    // click under it should not land on the file either.
    if (point_in(load_button_, x, y)) {
        request_open_file();
        return;
    }
    if (player_ && y < waveform_height())
        player_->seek(x_to_time(x));
}

void Ui::capture_frame(const std::string& path) {
    // Render into an offscreen target texture, so captures work even with
    // SDL_VIDEODRIVER=dummy (no display attached).
    SDL_Texture* target = SDL_CreateTexture(renderer_, SDL_PIXELFORMAT_ARGB8888,
                                            SDL_TEXTUREACCESS_TARGET, width_, height_);
    if (!target) {
        std::fprintf(stderr, "Could not create capture target: %s\n", SDL_GetError());
        return;
    }
    SDL_SetRenderTarget(renderer_, target);
    draw();
    SDL_Surface* surf = SDL_CreateRGBSurfaceWithFormat(0, width_, height_, 32,
                                                        SDL_PIXELFORMAT_ARGB8888);
    int rc = -1;
    if (surf) {
        rc = SDL_RenderReadPixels(renderer_, nullptr, SDL_PIXELFORMAT_ARGB8888,
                                  surf->pixels, surf->pitch);
    } else {
        std::fprintf(stderr, "Could not allocate capture surface: %s\n", SDL_GetError());
    }
    SDL_SetRenderTarget(renderer_, nullptr);
    SDL_DestroyTexture(target);
    if (!surf)
        return;
    if (rc != 0)
        std::fprintf(stderr, "Could not read back frame: %s\n", SDL_GetError());
    else if (SDL_SaveBMP(surf, path.c_str()) != 0)
        std::fprintf(stderr, "Could not write %s: %s\n", path.c_str(), SDL_GetError());
    SDL_FreeSurface(surf);
}

int Ui::run(double exit_after_seconds, const std::string& dump_path, bool show_help,
            bool show_settings) {
    bool running = true;
    const Uint64 start_ms = SDL_GetTicks();
    // The dump flags open an overlay; they never close one that is already open.
    if (show_help)
        show_help_ = true;
    if (show_settings)
        show_settings_ = true;

    while (running) {
        SDL_Event e;
        while (SDL_PollEvent(&e)) {
            switch (e.type) {
                case SDL_QUIT:
                    running = false;
                    break;

                case SDL_WINDOWEVENT:
                    if (e.window.event == SDL_WINDOWEVENT_SIZE_CHANGED) {
                        int w = e.window.data1;
                        int h = e.window.data2;
                        if (w > 100 && h > 100 && (w != width_ || h != height_)) {
                            width_ = w;
                            height_ = h;
                            SDL_RenderSetLogicalSize(renderer_, width_, height_);
                        }
                        save_window_geometry();
                    } else if (e.window.event == SDL_WINDOWEVENT_MOVED) {
                        save_window_geometry();
                    }
                    break;

                case SDL_MOUSEBUTTONDOWN:
                    if (e.button.button == SDL_BUTTON_LEFT) {
                        handle_left_click(e.button.x, e.button.y);
                    } else if (e.button.button == SDL_BUTTON_MIDDLE) {
                        if (!show_settings_) {
                            panning_ = true;
                            pan_start_x_ = e.button.x;
                            pan_start_view_start_ = view_start_;
                        }
                    }
                    break;

                case SDL_MOUSEBUTTONUP:
                    if (e.button.button == SDL_BUTTON_MIDDLE)
                        panning_ = false;
                    else if (e.button.button == SDL_BUTTON_LEFT) {
                        drag_row_ = -1;  // a slider is only moved while it is held
                        help_drag_ = false;
                    }
                    break;

                case SDL_MOUSEWHEEL: {
                    if (show_help_) {
                        // The wheel scrolls the shortcut table: up shows the rows
                        // above, down the rows below, and never past the last row.  A
                        // window that shows every row has nothing to scroll.
                        if (e.wheel.y > 0)
                            help_scroll_ -= 1;
                        else if (e.wheel.y < 0)
                            help_scroll_ += 1;
                        help_scroll_ = std::min(std::max(0, help_scroll_), help_scroll_max_);
                        break;
                    }
                    if (show_settings_)
                        break;  // the modal owns the mouse while it is open
                    int mx, my;
                    SDL_GetMouseState(&mx, &my);
                    if (e.wheel.y > 0)
                        zoom(0.85, mx);  // wheel up -> zoom in
                    else if (e.wheel.y < 0)
                        zoom(1.15, mx);  // wheel down -> zoom out
                    break;
                }

                case SDL_MOUSEMOTION:
                    if (panning_)
                        pan(e.motion.x);
                    else if (drag_row_ >= 0)
                        drag_to(e.motion.x);
                    else if (help_drag_)
                        drag_help_bar(e.motion.y);
                    break;

                case SDL_KEYDOWN:
                    if (e.key.keysym.sym == SDLK_ESCAPE) {
                        // Escape gives up a number being typed in first, keeping the
                        // panel open; then it closes the panel.  It no longer quits:
                        // that is the 'X' in the top-right corner, or the window's
                        // own close button (SDL_QUIT).
                        if (edit_row_ >= 0)
                            cancel_edit();
                        else if (show_settings_)
                            show_settings_ = false;  // close the modal
                        else if (show_help_)
                            show_help_ = false;      // close the shortcut table
                    } else {
                        handle_key(e);
                    }
                    break;

                default:
                    break;
            }
        }

        finish_open_file();  // a file dialog may have answered since the last frame

        Uint64 frame_start = SDL_GetTicks();
        draw();
        SDL_RenderPresent(renderer_);

        // Quitting: the window's own close button ends the loop at once; the 'X' at
        // the end of the frame it was clicked in.
        if (quitting_) {
            running = false;
            break;
        }

        bool time_up = exit_after_seconds > 0.0 &&
                       (SDL_GetTicks() - start_ms) / 1000.0 >= exit_after_seconds;
        if (time_up || (!dump_path.empty() && exit_after_seconds <= 0.0)) {
            if (!dump_path.empty())
                capture_frame(dump_path);
            running = false;
        }

        // ~60 fps pacing: sleep only the remainder of the 16.67 ms frame budget.
        Uint64 used = SDL_GetTicks() - frame_start;
        if (used < 16)
            SDL_Delay(static_cast<Uint32>(16 - used));
    }

    // The window is about to close: keep the size and place it ended with.
    save_window_geometry(true);

    return 0;
}
