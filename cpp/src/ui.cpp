// SPDX-License-Identifier: GPL-2.0-or-later
// SPDX-FileCopyrightText: 2026 Ivan Arsic
#include "ui.h"
#include "appinfo.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <optional>
#include <stdexcept>
#include <string>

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

}  // namespace

Ui::Ui(Player& player, Settings& settings, const std::string& title)
    : player_(&player), settings_(&settings) {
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

    window_ = SDL_CreateWindow((std::string(kAppName) + " - " + title).c_str(),
                               SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
                               width_, height_, SDL_WINDOW_RESIZABLE);
    if (!window_)
        throw std::runtime_error(std::string("SDL_CreateWindow failed: ") +
                                 SDL_GetError());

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
    view_duration_ = player_->duration();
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
    double focus_time = x_to_time(mouse_x);
    double new_duration = std::max(
        0.2, std::min(player_->duration(), view_duration_ * zoom_factor));
    double ratio = static_cast<double>(mouse_x) / width_;
    double new_start = focus_time - ratio * new_duration;
    view_start_ = std::max(0.0, std::min(player_->duration() - new_duration, new_start));
    view_duration_ = new_duration;
}

void Ui::pan(int mouse_x) {
    double dx_pixels = mouse_x - pan_start_x_;
    double dt_sec = (dx_pixels / width_) * view_duration_;
    double new_start = pan_start_view_start_ - dt_sec;
    view_start_ = std::max(
        0.0, std::min(player_->duration() - view_duration_, new_start));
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
        case SDLK_SPACE:
            player_->toggle_play();
            break;
        case SDLK_i:
            player_->mark_loop_start();
            break;
        case SDLK_o:
            player_->mark_loop_end();
            break;
        case SDLK_p:
            player_->clear_loop();
            break;
        case SDLK_r:
            player_->reset_position();
            break;
        case SDLK_0:
        case SDLK_KP_0:
            player_->reset_speed_pitch();
            break;
        case SDLK_EQUALS:
        case SDLK_PLUS:
        case SDLK_KP_PLUS:
            if (ctrl && shift)
                player_->bump_pitch(kCentsStep);
            else if (ctrl)
                player_->bump_pitch(kPitchStep);
            else
                player_->bump_speed(kSpeedStep);
            break;
        case SDLK_MINUS:
        case SDLK_KP_MINUS:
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

    // 4. Draw bottom panel.
    SDL_SetRenderDrawColor(renderer_, 10, 10, 14, 255);
    SDL_Rect panel{0, wf_height, width_, kBottomPanelHeight};
    SDL_RenderFillRect(renderer_, &panel);
    SDL_SetRenderDrawColor(renderer_, 40, 40, 50, 255);
    SDL_Rect divider{0, wf_height, width_, 2};
    SDL_RenderFillRect(renderer_, &divider);

    const char* status = player_->is_playing() ? "PLAYING" : "PAUSED";
    double speed = player_->speed();
    double pitch = player_->pitch();

    char line[256];
    std::snprintf(line, sizeof(line), "TIME:  %6.2fs / %6.2fs [%s]", t, duration, status);
    std::string stats[4] = {
        line,
        ([&] { std::snprintf(line, sizeof(line), "SPEED: %4.2fx", speed); return std::string(line); })(),
        "PITCH: " + pitch_text(pitch),
        [&] {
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
        }(),
    };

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

    // Bottom right of the panel: the "Settings" button, then the help hint.
    // Both are measured so the button sits to the left of the hint; the button
    // rect is kept for click hit-testing in run().
    {
        SDL_Texture* help_tex = text(font_bold_, "Press F1 for help", rgb(120, 180, 255));
        SDL_Texture* btn_tex = text(font_bold_, "Settings", rgb(120, 180, 255));
        int hw = 0, hh = 0, bw = 0, bh = 0;
        if (help_tex)
            SDL_QueryTexture(help_tex, nullptr, nullptr, &hw, &hh);
        if (btn_tex)
            SDL_QueryTexture(btn_tex, nullptr, nullptr, &bw, &bh);
        if (hh == 0)
            hh = 24;

        const int margin = 20;
        const int x_help = width_ - hw - margin;
        const int y_text = height_ - hh - 12;
        if (help_tex) {
            SDL_Rect dst{x_help, y_text, hw, hh};
            SDL_RenderCopy(renderer_, help_tex, nullptr, &dst);
        }

        const int pad_x = 10, pad_y = 5;
        SDL_Rect box{x_help - bw - 2 * pad_x - 24, y_text - pad_y,
                     bw + 2 * pad_x, hh + 2 * pad_y};
        if (btn_tex) {
            SDL_Rect dst{box.x + pad_x, y_text, bw, hh};
            SDL_RenderCopy(renderer_, btn_tex, nullptr, &dst);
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
        settings_button_ = box;
    }

    // 5. Draw the modal overlays.
    if (show_help_)
        draw_help_overlay();
    if (show_settings_)
        draw_settings_overlay();
}

void Ui::draw_help_overlay() {
    SDL_SetRenderDrawBlendMode(renderer_, SDL_BLENDMODE_BLEND);
    SDL_SetRenderDrawColor(renderer_, 0, 0, 0, 180);
    SDL_Rect full{0, 0, width_, height_};
    SDL_RenderFillRect(renderer_, &full);
    SDL_SetRenderDrawBlendMode(renderer_, SDL_BLENDMODE_NONE);

    const int box_w = 620, box_h = 500;
    const int box_x = (width_ - box_w) / 2;
    const int box_y = (height_ - box_h) / 2;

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
            SDL_Rect dst{box_x + (box_w - w) / 2, box_y + 16, w, h};
            SDL_RenderCopy(renderer_, tex, nullptr, &dst);
        }
    }

    struct Shortcut { const char* key; const char* desc; };
    const Shortcut shortcuts[] = {
        {"SPACE", "Play / Pause"},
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
        {"ESC", "Quit application"},
    };

    int y = box_y + 55;
    const int key_column_x = box_x + 30;
    const int desc_column_x = box_x + 270;

    for (const Shortcut& sc : shortcuts) {
        SDL_Texture* k_tex = text(font_bold_, sc.key, rgb(90, 180, 255));
        SDL_Texture* d_tex = text(font_, sc.desc, rgb(210, 210, 210));
        if (k_tex) {
            int w, h;
            SDL_QueryTexture(k_tex, nullptr, nullptr, &w, &h);
            SDL_Rect dst{key_column_x, y, w, h};
            SDL_RenderCopy(renderer_, k_tex, nullptr, &dst);
        }
        if (d_tex) {
            int w, h;
            SDL_QueryTexture(d_tex, nullptr, nullptr, &w, &h);
            SDL_Rect dst{desc_column_x, y, w, h};
            SDL_RenderCopy(renderer_, d_tex, nullptr, &dst);
        }
        y += 28;
    }
}

// Settings modal: two auto-save toggles, what this file has stored, what
// starting the file will actually use, and a reset-all button. Rows are
// clickable; their rects are recorded in hit_rows_ for the event loop.
void Ui::draw_settings_overlay() {
    hit_rows_.clear();

    SDL_SetRenderDrawBlendMode(renderer_, SDL_BLENDMODE_BLEND);
    SDL_SetRenderDrawColor(renderer_, 0, 0, 0, 180);
    SDL_Rect full{0, 0, width_, height_};
    SDL_RenderFillRect(renderer_, &full);
    SDL_SetRenderDrawBlendMode(renderer_, SDL_BLENDMODE_NONE);

    const int box_w = 620, box_h = 420;
    const int box_x = (width_ - box_w) / 2;
    const int box_y = (height_ - box_h) / 2;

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

    {
        SDL_Texture* tex = text(font_bold_, "--- SETTINGS ---", rgb(255, 255, 255));
        if (tex) {
            int w, h;
            SDL_QueryTexture(tex, nullptr, nullptr, &w, &h);
            SDL_Rect dst{box_x + (box_w - w) / 2, box_y + 16, w, h};
            SDL_RenderCopy(renderer_, tex, nullptr, &dst);
        }
    }

    Settings::Entry entry;
    settings_->find(player_->settings_key(), entry);
    char buf[96];

    struct RowSpec {
        std::string label, value, hint;
        bool clickable;
        Row row;
        SDL_Color value_color;
    };

    auto toggle_color = [](bool on) {
        return on ? rgb(120, 220, 140) : rgb(150, 150, 150);
    };

    std::string saved = "none", applied;
    if (entry.has_speed || entry.has_pitch) {
        std::snprintf(buf, sizeof(buf), "%.2fx / %s",
                      entry.has_speed ? entry.speed : 1.0,
                      pitch_text(entry.has_pitch ? entry.pitch : 0.0).c_str());
        saved = buf;
    }
    std::snprintf(buf, sizeof(buf), "%.2fx / %s",
                  (settings_->save_speed() && entry.has_speed) ? entry.speed
                                                               : 1.0,
                  (settings_->save_pitch() && entry.has_pitch)
                      ? pitch_text(entry.pitch).c_str()
                      : "+0 st");
    applied = buf;

    const std::vector<RowSpec> rows = {
        {"Save speed", settings_->save_speed() ? "ON" : "OFF",
         "auto-saves every speed change", true, kRowSpeed,
         toggle_color(settings_->save_speed())},
        {"Save pitch", settings_->save_pitch() ? "ON" : "OFF",
         "auto-saves every pitch change", true, kRowPitch,
         toggle_color(settings_->save_pitch())},
        {"File", player_->settings_key(), "", false, kRowSpeed,
         rgb(210, 210, 210)},
        {"Stored values", saved, "", false, kRowSpeed, rgb(210, 210, 210)},
        {"Used on open", applied, "", false, kRowSpeed, rgb(210, 210, 210)},
        {"Saved files", std::to_string(settings_->file_count()), "", false,
         kRowSpeed, rgb(210, 210, 210)},
    };

    const int label_x = box_x + 30;
    const int value_x = box_x + 235;
    const int hint_x = box_x + 420;
    int y = box_y + 58;
    for (const RowSpec& r : rows) {
        SDL_Texture* label = text(font_bold_, r.label, rgb(90, 180, 255));
        SDL_Texture* value = text(font_bold_, r.value, r.value_color);
        SDL_Texture* hint = r.hint.empty() ? nullptr
                                           : text(font_, r.hint, rgb(150, 150, 150));
        int h = 24;
        if (label) {
            int w, hh;
            SDL_QueryTexture(label, nullptr, nullptr, &w, &hh);
            SDL_Rect dst{label_x, y, w, hh};
            SDL_RenderCopy(renderer_, label, nullptr, &dst);
            h = hh;
        }
        if (value) {
            int w, hh;
            SDL_QueryTexture(value, nullptr, nullptr, &w, &hh);
            SDL_Rect dst{value_x, y, w, hh};
            SDL_RenderCopy(renderer_, value, nullptr, &dst);
        }
        if (hint) {
            int w, hh;
            SDL_QueryTexture(hint, nullptr, nullptr, &w, &hh);
            SDL_Rect dst{hint_x, y, std::min(w, box_x + box_w - hint_x - 12), hh};
            SDL_RenderCopy(renderer_, hint, nullptr, &dst);
        }
        if (r.clickable)
            hit_rows_.push_back({{label_x - 10, y - 5, box_w - 40, h + 10}, r.row});
        y += 32;
    }

    {
        SDL_Texture* tex = text(font_, "Stored values apply on open, only while "
                                       "the toggle is ON.",
                                rgb(150, 150, 150));
        if (tex) {
            int w, h;
            SDL_QueryTexture(tex, nullptr, nullptr, &w, &h);
            SDL_Rect dst{box_x + (box_w - w) / 2, y + 2, std::min(w, box_w - 24), h};
            SDL_RenderCopy(renderer_, tex, nullptr, &dst);
        }
    }
    y += 34;

    // "Reset all" button.
    {
        SDL_Texture* tex = text(font_bold_, "Reset all saved speeds and pitches",
                                rgb(255, 120, 120));
        if (tex) {
            int w, h;
            SDL_QueryTexture(tex, nullptr, nullptr, &w, &h);
            const int pad_x = 12, pad_y = 6;
            SDL_Rect btn{box_x + (box_w - w - 2 * pad_x) / 2, y + 6,
                         w + 2 * pad_x, h + 2 * pad_y};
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
            SDL_Rect dst{btn.x + pad_x, btn.y + pad_y, w, h};
            SDL_RenderCopy(renderer_, tex, nullptr, &dst);
            hit_rows_.push_back({btn, kRowReset});
        }
    }

    {
        SDL_Texture* tex = text(font_, "S or click outside this box to close",
                                rgb(120, 180, 255));
        if (tex) {
            int w, h;
            SDL_QueryTexture(tex, nullptr, nullptr, &w, &h);
            SDL_Rect dst{box_x + (box_w - w) / 2, box_y + box_h - h - 14, w, h};
            SDL_RenderCopy(renderer_, tex, nullptr, &dst);
        }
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
                    if (on)
                        settings_->set_speed(player_->settings_key(), player_->speed());
                    break;
                }
                case kRowPitch: {
                    bool on = !settings_->save_pitch();
                    settings_->set_save_pitch(on);
                    if (on)
                        settings_->set_pitch(player_->settings_key(), player_->pitch());
                    break;
                }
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
    if (y < waveform_height())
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

    return 0;
}
