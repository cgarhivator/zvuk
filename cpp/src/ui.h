// SPDX-License-Identifier: GPL-2.0-or-later
// SPDX-FileCopyrightText: 2026 Ivan Arsic
#pragma once

#include <map>
#include <string>
#include <vector>

#include <SDL.h>
#include <SDL_ttf.h>

#include "player.h"
#include "settings.h"
#include "waveform.h"

inline constexpr int kBottomPanelHeight = 110;

class Ui {
public:
    // The settings store drives the "Settings" panel: the two auto-save
    // toggles, the values stored for the current file, and reset-all.
    Ui(Player& player, Settings& settings, const std::string& title);
    ~Ui();

    Ui(const Ui&) = delete;
    Ui& operator=(const Ui&) = delete;

    // exit_after_seconds > 0 closes the window automatically (testing aid).
    // dump_path saves the final frame as a bitmap (testing aid, no display
    // needed: run with SDL_VIDEODRIVER=dummy). show_help / show_settings open
    // that overlay before the loop starts; they never close one already open.
    int run(double exit_after_seconds = 0.0, const std::string& dump_path = {},
            bool show_help = false, bool show_settings = false);

    // Read-only view of what draw() laid out, for the headless UI tests: the
    // modal state, the bottom-panel Settings button, and the settings rows in
    // draw order (save speed, save pitch, reset all).
    bool settings_open() const { return show_settings_; }
    bool help_open() const { return show_help_; }
    SDL_Rect settings_button() const { return settings_button_; }
    std::vector<SDL_Rect> settings_rows() const {
        std::vector<SDL_Rect> out;
        for (const HitRow& hit : hit_rows_)
            out.push_back(hit.rect);
        return out;
    }

private:
    void capture_frame(const std::string& path);
    int waveform_height() const {
        return std::max(100, height_ - kBottomPanelHeight);
    }
    double x_to_time(int x) const;
    int time_to_x(double t) const;
    void zoom(double zoom_factor, int mouse_x);
    void pan(int mouse_x);
    void scale_window(double scale_factor);

    SDL_Texture* text(TTF_Font* font, const std::string& s, SDL_Color color);

    void draw();
    void handle_key(const SDL_Event& e);
    void handle_left_click(int x, int y);
    void draw_help_overlay();
    void draw_settings_overlay();

    static bool point_in(const SDL_Rect& r, int x, int y) {
        return r.w > 0 && x >= r.x && x < r.x + r.w && y >= r.y && y < r.y + r.h;
    }

    Player* player_;
    Settings* settings_;
    SDL_Window* window_ = nullptr;
    SDL_Renderer* renderer_ = nullptr;
    TTF_Font* font_ = nullptr;
    TTF_Font* font_bold_ = nullptr;

    int width_ = 1280;
    int height_ = 720;
    double scale_ = 1.0;

    double view_start_ = 0.0;
    double view_duration_ = 1.0;
    bool panning_ = false;
    int pan_start_x_ = 0;
    double pan_start_view_start_ = 0.0;

    bool show_help_ = false;
    bool show_settings_ = false;

    // Clickable areas, recorded by draw() and hit-tested by the event loop:
    // the "Settings" button in the bottom panel and the rows of the settings
    // overlay.
    enum Row { kRowSpeed, kRowPitch, kRowReset };
    struct HitRow {
        SDL_Rect rect;
        Row row;
    };
    SDL_Rect settings_button_{};
    std::vector<HitRow> hit_rows_;

    std::vector<ColumnExtent> columns_;
    int columns_count_ = 0;
    bool wf_cache_valid_ = false;
    int wf_cache_width_ = 0;
    double wf_cache_start_ = 0.0;
    double wf_cache_duration_ = 0.0;

    std::map<std::string, SDL_Texture*> cache_regular_;
    std::map<std::string, SDL_Texture*> cache_bold_;
};
