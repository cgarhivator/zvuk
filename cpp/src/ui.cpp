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

// Consolas is not typically available on Linux; fall back to installed
// monospace fonts. Override with WAVEFORM_FONT / WAVEFORM_FONT_BOLD.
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
    // free monospace fonts.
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

// Opening size: 75% of the primary display's width and 50% of its height.  A
// display that cannot be measured leaves the 1280x720 fallback from ui.h; the
// same floor PageDown stops at applies here.
constexpr double kWidthFraction = 0.75;
constexpr double kHeightFraction = 0.50;
constexpr int kFallbackWidth = 1280, kFallbackHeight = 720;
constexpr int kMinWidth = 600, kMinHeight = 400;

// Modal overlays: the air the window keeps around a box, and the gaps the help
// table and the settings panel put between their text.  A box is as wide as its
// text plus these gaps, which is what keeps labels and hints at their natural
// size instead of squeezed into whatever is left over.
constexpr int kModalMarginX = 24, kModalMarginY = 20;
constexpr int kHelpPadLeft = 24, kHelpPadRight = 20;
constexpr int kHelpHead = 55;              // the title band, above the first row
constexpr int kHelpTail = 20;              // air below the last row
constexpr int kHelpRowAir = 7;             // air between two rows
constexpr int kHelpKeyGap = 20, kHelpColGap = 20;
constexpr int kHelpKeyGapFloor = 8;        // gaps give way before text does
constexpr int kHelpColGapFloor = 10;
constexpr int kHelpMinDesc = 120;          // a description column never gets narrower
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
// the "Open" button is what fills it in.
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
// on?  Under the floor it is left over from something else; over the size of the
// whole screen it was kept on a bigger monitor, and a window that does not fit is
// neither usable nor draggable back in.  A screen_w of zero means the display
// could not be measured, which leaves only the floor.
bool remembered_size_usable(int width, int height, int screen_w, int screen_h) {
    if (width < kMinWidth || height < kMinHeight)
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

// How the shortcut table is spread over a window of this size: one column when
// all the rows fit in it, two columns when they do not, and how much room each
// column has for its description.  `natural` holds what the key and description
// columns measure in each half of the table, line_height is the height of a line
// of text.  Split out of Ui::draw_help_overlay() so "the table fits the window"
// can be checked without a display in front of it.
HelpLayout help_layout_for(int window_w, int window_h, int rows,
                           const HelpColumns& natural, int line_height) {
    const int avail_w = std::max(1, window_w - kModalMarginX);
    const int avail_h = std::max(1, window_h - kModalMarginY);
    const int row_pitch = line_height + kHelpRowAir;

    HelpLayout out{};
    out.rows_in_column = rows;
    out.columns = 1;
    out.pad_left = kHelpPadLeft;
    out.key_gap = kHelpKeyGap;
    out.col_gap = 0;
    out.row_pitch = row_pitch;
    out.key_width[0] = std::max(natural.key_width[0], natural.key_width[1]);
    out.key_width[1] = 0;
    out.desc_width[0] = std::max(natural.desc_width[0], natural.desc_width[1]);
    out.desc_width[1] = 0;
    out.box.h = kHelpHead + (rows - 1) * row_pitch + line_height + kHelpTail;

    // Two columns trade height for width: half the rows stacked, both halves
    // side by side.  It wins when the single column cannot keep its width.
    int fixed = kHelpPadLeft + kHelpPadRight + out.col_gap;
    for (int c = 0; c < out.columns; ++c)
        fixed += out.key_width[c] + out.key_gap;
    const int one_w = fixed + out.desc_width[0];
    if (out.box.h > avail_h || one_w > avail_w) {
        out.columns = 2;
        out.rows_in_column = (rows + 1) / 2;   // the longer half carries the rest
        out.col_gap = kHelpColGap;
        out.key_width[0] = natural.key_width[0];
        out.key_width[1] = natural.key_width[1];
        out.desc_width[0] = natural.desc_width[0];
        out.desc_width[1] = natural.desc_width[1];
        out.box.h = kHelpHead + (out.rows_in_column - 1) * row_pitch + line_height + kHelpTail;
        fixed = kHelpPadLeft + kHelpPadRight + out.col_gap;
        for (int c = 0; c < out.columns; ++c)
            fixed += out.key_width[c] + out.key_gap;
    }

    // Width: the columns keep the gaps they want first.  Only when the window is
    // still too narrow for the whole table do the gaps give way, and only after
    // that does a description lose pixels at its tail.
    int natural_w = fixed;
    for (int c = 0; c < out.columns; ++c)
        natural_w += out.desc_width[c];
    while (out.key_gap > kHelpKeyGapFloor && natural_w > avail_w) {
        out.key_gap -= 2;
        fixed -= 2 * out.columns;
        natural_w -= 2 * out.columns;
    }
    while (out.columns == 2 && out.col_gap > kHelpColGapFloor && natural_w > avail_w) {
        out.col_gap -= 2;
        fixed -= 2;
        natural_w -= 2;
    }

    // Each description gets the room it asked for, or its share of what the
    // window has left once the gaps have given way.
    const int room = std::max(0, avail_w - fixed);
    int need = out.desc_width[0];
    if (out.columns == 2)
        need += out.desc_width[1];
    if (natural_w > avail_w) {
        out.desc_width[0] = std::max(kHelpMinDesc,
                                     static_cast<int>(1.0 * room * out.desc_width[0] / need));
        if (out.columns == 2)
            out.desc_width[1] = std::max(kHelpMinDesc, room - out.desc_width[0]);
    }

    out.box.w = fixed + out.desc_width[0];
    if (out.columns == 2)
        out.box.w += out.desc_width[1];

    // The floors above can still add up wider than a minimum-size window: the box
    // never grows past the window, so the descriptions take what is left and lose
    // the rest at their tails.
    if (out.box.w > avail_w) {
        const int each = room / out.columns;
        out.desc_width[0] = each;
        if (out.columns == 2)
            out.desc_width[1] = room - each;
        out.box.w = fixed + room;
    }

    out.box.x = (window_w - out.box.w) / 2;
    out.box.y = (window_h - out.box.h) / 2;
    return out;
}

// Where the settings panel's three columns sit: a label, its ON/OFF value, and
// the hint that explains the row.  The panel is as wide as the widest of each,
// so a hint is drawn at the width its own text measures rather than squeezed
// into whatever is left over; the box only shrinks when the window cannot show
// all of it, and then `hint_room` says how much of a hint is visible.
SettingsColumns settings_columns_for(int window_w, int window_h, int natural_h,
                                     int label_w, int value_w, int hint_w) {
    SettingsColumns out;
    out.label_x = kSettingsPadLeft;
    out.value_x = out.label_x + label_w + kSettingsLabelGap;
    out.hint_x = out.value_x + value_w + kSettingsValueGap;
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
        width_ = g.width;
        height_ = g.height;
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

void Ui::scale_window(double scale_factor) {
    int new_w = std::max(600, static_cast<int>(width_ * scale_factor));
    int new_h = std::max(400, static_cast<int>(height_ * scale_factor));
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

    switch (sym) {
        case SDLK_PAGEUP:
            scale_window(1.10);
            break;
        case SDLK_PAGEDOWN:
            scale_window(0.90);
            break;
        case SDLK_F1:
            show_help_ = !show_help_;
            if (show_help_)
                show_settings_ = false;  // one modal at a time
            break;
        case SDLK_s:
            show_settings_ = !show_settings_;
            if (show_settings_)
                show_help_ = false;  // one modal at a time
            hit_rows_.clear();
            break;
        case SDLK_w:
            // The "Remember window" row, without opening the panel for it.
            toggle_remember_window();
            break;
        case SDLK_SPACE:
            if (player_)
                player_->toggle_play();
            break;
        case SDLK_i:
            if (player_)
                player_->mark_loop_start();
            break;
        case SDLK_o:
            // Ctrl+O asks the desktop for another file; plain o marks the loop end.
            if (ctrl)
                request_open_file();
            else if (player_)
                player_->mark_loop_end();
            break;
        case SDLK_p:
            if (player_)
                player_->clear_loop();
            break;
        case SDLK_r:
            if (player_)
                player_->reset_position();
            break;
        case SDLK_0:
        case SDLK_KP_0:
            if (player_)
                player_->reset_speed_pitch();
            break;
        case SDLK_EQUALS:
        case SDLK_PLUS:
        case SDLK_KP_PLUS:
            if (!player_)
                break;
            if (ctrl && shift)
                player_->bump_pitch(kCentsStep);
            else if (ctrl)
                player_->bump_pitch(kPitchStep);
            else
                player_->bump_speed(kSpeedStep);
            break;
        case SDLK_MINUS:
        case SDLK_KP_MINUS:
            if (!player_)
                break;
            if (ctrl && shift)
                player_->bump_pitch(-kCentsStep);
            else if (ctrl)
                player_->bump_pitch(-kPitchStep);
            else
                player_->bump_speed(-kSpeedStep);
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

    // 1-3. The waveform, its loops and the playhead, or an empty-state note.
    if (player_) {
        draw_waveform();
    } else {
        SDL_Texture* title = text(font_bold_, "No file loaded", rgb(120, 180, 255));
        SDL_Texture* hint = text(font_, "Open one with Ctrl+O or the button below",
                                 rgb(150, 150, 160));
        for (const std::pair<SDL_Texture*, int> item :
             {std::make_pair(title, mid - 44), std::make_pair(hint, mid - 10)}) {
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
    std::string stats[4];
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
    } else {
        stats[0] = "TIME:  -";
        stats[1] = "SPEED: -";
        stats[2] = "PITCH: -";
        stats[3] = "LOOP:  -";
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

    // Bottom right of the panel, right to left: the help hint, the "Settings"
    // button, then the "Open" button.  All three are measured so the buttons sit
    // to the left of the hint; both boxes are kept for click hit-testing in run().
    {
        bool picking = request_ && request_->open.load(std::memory_order_acquire);
        SDL_Texture* help_tex = text(font_bold_, "Press F1 for help", rgb(120, 180, 255));
        SDL_Texture* btn_tex = text(font_bold_, "Settings", rgb(120, 180, 255));
        // Dimmed while the file dialog is up, which is the only time it is busy.
        SDL_Texture* open_tex =
            text(font_bold_, picking ? "Opening..." : "Open",
                 picking ? rgb(90, 120, 165) : rgb(120, 180, 255));
        int hw = 0, hh = 0, bw = 0, ow = 0;
        if (help_tex)
            SDL_QueryTexture(help_tex, nullptr, nullptr, &hw, &hh);
        if (btn_tex)
            SDL_QueryTexture(btn_tex, nullptr, nullptr, &bw, nullptr);
        if (open_tex)
            SDL_QueryTexture(open_tex, nullptr, nullptr, &ow, nullptr);
        if (hh == 0)
            hh = 24;

        const int margin = 20;
        const int x_help = width_ - hw - margin;
        const int y_text = height_ - hh - 12;
        if (help_tex) {
            SDL_Rect dst{x_help, y_text, hw, hh};
            SDL_RenderCopy(renderer_, help_tex, nullptr, &dst);
        }

        // The same box size and gap for both buttons.
        const int pad_x = 10, pad_y = 5, gap = 24;
        SDL_Texture* boxes[2] = {btn_tex, open_tex};
        SDL_Rect* out[2] = {&settings_button_, &open_button_};
        int width_of[2] = {bw, ow};
        int x_right = x_help;
        for (int i = 0; i < 2; ++i) {
            SDL_Rect box{x_right - width_of[i] - 2 * pad_x - gap, y_text - pad_y,
                         width_of[i] + 2 * pad_x, hh + 2 * pad_y};
            if (boxes[i]) {
                SDL_Rect dst{box.x + pad_x, y_text, width_of[i], hh};
                SDL_RenderCopy(renderer_, boxes[i], nullptr, &dst);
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
// the end result of the "Open" button, Ctrl+O, and the tests.  An empty `path`
// asks the desktop instead, which is asynchronous and lands through
// finish_open_file().
bool Ui::open_file(const std::string& path, std::string& error) {
    if (path.empty()) {
        request_open_file();
        return true;  // nothing has gone wrong, nothing has happened yet
    }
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
    struct Shortcut { const char* key; const char* desc; };
    const Shortcut shortcuts[] = {
        {"SPACE", "Play / Pause"},
        {"Ctrl + O", "Open another file (or the Open button)"},
        {"PageUp / PageDown", "Resize window scale +/- 5%"},
        {"Left Click", "Seek to position"},
        {"R", "Reset position (to loop-in if set)"},
        {"0 / Num 0", "Reset speed to 1.00x and pitch to 0"},
        {"Mouse Wheel", "Zoom in / Zoom out"},
        {"Middle Drag", "Pan timeline"},
        {"+ / -", "Speed +/- 3% steps (0.25-4.00x)"},
        {"Ctrl + (+/-)", "Pitch up / down (1 semitone)"},
        {"Ctrl + Shift + (+/-)", "Fine pitch (10 cents)"},
        {"I / O", "Set Loop-In / Loop-Out points"},
        {"P", "Clear loop points"},
        {"F1", "Toggle this help menu"},
        {"S", "Open / close the settings panel"},
        {"W", "Remember window position and size, on / off"},
        {"ESC", "Quit application"},
    };
    const int rows = static_cast<int>(sizeof(shortcuts) / sizeof(shortcuts[0]));

    // Measure the table in the fonts it will be drawn in, so the box is as wide
    // as the widest key plus the widest description instead of a size picked by
    // hand that clipped them.
    const int split = (rows + 1) / 2;
    HelpColumns natural;
    int line_h = 0;
    for (int i = 0; i < rows; ++i) {
        const int c = i < split ? 0 : 1;
        SDL_Texture* k = text(font_bold_, shortcuts[i].key, rgb(90, 180, 255));
        SDL_Texture* d = text(font_, shortcuts[i].desc, rgb(210, 210, 210));
        int w = 0, h = 0;
        if (k) {
            SDL_QueryTexture(k, nullptr, nullptr, &w, &h);
            natural.key_width[c] = std::max(natural.key_width[c], w);
            line_h = std::max(line_h, h);
        }
        if (d) {
            SDL_QueryTexture(d, nullptr, nullptr, &w, &h);
            natural.desc_width[c] = std::max(natural.desc_width[c], w);
            line_h = std::max(line_h, h);
        }
    }
    if (line_h <= 0)
        return;

    const HelpLayout lay = help_layout_for(width_, height_, rows, natural, line_h);
    const int box_x = lay.box.x, box_y = lay.box.y;
    const int box_w = lay.box.w, box_h = lay.box.h;

    SDL_SetRenderDrawBlendMode(renderer_, SDL_BLENDMODE_BLEND);
    SDL_SetRenderDrawColor(renderer_, 0, 0, 0, 180);
    SDL_Rect full{0, 0, width_, height_};
    SDL_RenderFillRect(renderer_, &full);
    SDL_SetRenderDrawBlendMode(renderer_, SDL_BLENDMODE_NONE);

    SDL_SetRenderDrawColor(renderer_, 24, 26, 32, 255);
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

    {
        SDL_Texture* tex = text(font_bold_, "--- CONTROLS & SHORTCUTS ---",
                                rgb(255, 255, 255));
        if (tex) {
            int w, h;
            SDL_QueryTexture(tex, nullptr, nullptr, &w, &h);
            const int room = std::min(w, box_w - 2 * kHelpPadRight);
            SDL_Rect src{0, 0, room, h};
            SDL_Rect dst{box_x + (box_w - room) / 2, box_y + 16, room, h};
            SDL_RenderCopy(renderer_, tex, &src, &dst);  // clipped, never scaled
        }
    }

    for (int c = 0; c < lay.columns; ++c) {
        // One column carries the whole table; two columns split it at `split`,
        // the longer half first.
        const int first = (lay.columns == 2 && c == 1) ? split : 0;
        const int last = lay.columns == 1 ? rows : (c == 0 ? split : rows);
        int key_x = box_x + lay.pad_left;
        if (c == 1)
            key_x += lay.key_width[0] + lay.key_gap + lay.col_gap;
        const int desc_x = key_x + lay.key_width[c] + lay.key_gap;
        int y = box_y + kHelpHead;
        for (int i = first; i < last; ++i, y += lay.row_pitch) {
            // A window shorter than the table shows what it can and stops; text
            // is never stretched to make it fit.
            if (y + line_h > box_y + box_h - 4)
                break;
            SDL_Texture* k_tex = text(font_bold_, shortcuts[i].key, rgb(90, 180, 255));
            SDL_Texture* d_tex = text(font_, shortcuts[i].desc, rgb(210, 210, 210));
            if (k_tex) {
                int w, h;
                SDL_QueryTexture(k_tex, nullptr, nullptr, &w, &h);
                SDL_Rect dst{key_x, y, w, h};
                SDL_RenderCopy(renderer_, k_tex, nullptr, &dst);
            }
            if (d_tex && lay.desc_width[c] > 0) {
                int w, h;
                SDL_QueryTexture(d_tex, nullptr, nullptr, &w, &h);
                const int room = std::min(w, lay.desc_width[c]);
                SDL_Rect src{0, 0, room, h};
                SDL_Rect dst{desc_x, y, room, h};
                SDL_RenderCopy(renderer_, d_tex, &src, &dst);  // clipped, never scaled
            }
        }
    }
}

// Settings modal: the three toggles (save speed, save pitch, remember window)
// and the reset-all button.  Rows are clickable; their rects are recorded in
// hit_rows_ for the event loop.
void Ui::draw_settings_overlay() {
    hit_rows_.clear();

    struct RowSpec {
        const char* label, * value, * hint;
        bool clickable;
        Row row;
        SDL_Color value_color;
    };
    auto toggle_color = [](bool on) {
        return on ? rgb(120, 220, 140) : rgb(150, 150, 150);
    };
    const RowSpec rows[] = {
        {"Save speed", settings_->save_speed() ? "ON" : "OFF",
         "auto-saves every speed change", true, kRowSpeed,
         toggle_color(settings_->save_speed())},
        {"Save pitch", settings_->save_pitch() ? "ON" : "OFF",
         "auto-saves every pitch change", true, kRowPitch,
         toggle_color(settings_->save_pitch())},
        {"Remember window", settings_->remember_window() ? "ON" : "OFF",
         "keeps position and size", true, kRowRemember,
         toggle_color(settings_->remember_window())},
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

    SDL_Texture* footer = text(font_, "S or click outside this box to close",
                               rgb(120, 180, 255));
    int footer_w = 0, footer_h = 0;
    measure(footer, footer_w, footer_h);

    // The panel's vertical rhythm: the title band, three rows, the note under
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
        measure(text(font_bold_, r.label, rgb(90, 180, 255)), w, h);
        label_w = std::max(label_w, w);
        line_h = std::max(line_h, h);
        measure(text(font_bold_, r.value, r.value_color), w, h);
        value_w = std::max(value_w, w);
        measure(text(font_, r.hint, rgb(150, 150, 150)), w, h);
        hint_w = std::max(hint_w, w);
    }
    if (line_h <= 0)
        line_h = 21;
    const int row_pitch = line_h + row_air;

    const int natural_h = head + row_count * row_pitch + note_gap + note_h + button_gap +
                          button_air + (reset_h + 2 * button_pad_y) + footer_gap + footer_h +
                          footer_gap;
    const SettingsColumns cols =
        settings_columns_for(width_, height_, natural_h, label_w, value_w, hint_w);
    const int box_x = cols.box.x, box_y = cols.box.y;
    const int box_w = cols.box.w, box_h = cols.box.h;

    SDL_SetRenderDrawBlendMode(renderer_, SDL_BLENDMODE_BLEND);
    SDL_SetRenderDrawColor(renderer_, 0, 0, 0, 180);
    SDL_Rect full{0, 0, width_, height_};
    SDL_RenderFillRect(renderer_, &full);
    SDL_SetRenderDrawBlendMode(renderer_, SDL_BLENDMODE_NONE);

    SDL_SetRenderDrawColor(renderer_, 24, 26, 32, 255);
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
        SDL_Texture* label = text(font_bold_, r.label, rgb(90, 180, 255));
        SDL_Texture* value = text(font_bold_, r.value, r.value_color);
        SDL_Texture* hint = text(font_, r.hint, rgb(150, 150, 150));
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
        if (r.clickable) {
            // The clickable band covers the row from its label to the end of the
            // hint column, so clicking anywhere along the line toggles it.
            const int row_x = box_x + cols.label_x - 10;
            const int row_right = box_x + cols.hint_x + cols.hint_room;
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

// Left click: the Settings button and the settings overlay rows are handled
// here; with the overlay open, a click anywhere else only closes it. A click
// on the waveform seeks, exactly as before.
void Ui::handle_left_click(int x, int y) {
    if (show_settings_) {
        if (point_in(settings_button_, x, y)) {
            show_settings_ = false;
            return;
        }
        for (const HitRow& hit : hit_rows_) {
            if (!point_in(hit.rect, x, y))
                continue;
            switch (hit.row) {
                case kRowSpeed: {
                    bool on = !settings_->save_speed();
                    settings_->set_save_speed(on);
                    if (on && player_)
                        settings_->set_speed(player_->settings_key(), player_->speed());
                    break;
                }
                case kRowPitch: {
                    bool on = !settings_->save_pitch();
                    settings_->set_save_pitch(on);
                    if (on && player_)
                        settings_->set_pitch(player_->settings_key(), player_->pitch());
                    break;
                }
                case kRowRemember:
                    toggle_remember_window();
                    break;
                case kRowReset:
                    settings_->reset_all();
                    break;
            }
            return;
        }
        show_settings_ = false;  // clicked outside the box
        return;
    }

    if (point_in(settings_button_, x, y)) {
        show_settings_ = true;
        hit_rows_.clear();
        return;
    }
    // Before the waveform seek: the "Open" button sits in the panel, but a stray
    // click under it should not land on the file either.
    if (point_in(open_button_, x, y)) {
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
                    break;

                case SDL_MOUSEWHEEL: {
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
                    break;

                case SDL_KEYDOWN:
                    if (e.key.keysym.sym == SDLK_ESCAPE) {
                        if (show_settings_)
                            show_settings_ = false;  // close the modal first
                        else
                            running = false;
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
