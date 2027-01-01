// SPDX-License-Identifier: GPL-2.0-or-later
// SPDX-FileCopyrightText: 2026 Ivan Arsic
#pragma once

#include <atomic>
#include <chrono>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include <SDL.h>
#include <SDL_ttf.h>

#include "metronome.h"
#include "player.h"
#include "settings.h"
#include "tempo.h"
#include "waveform.h"

// The strip at the bottom of the window: five lines of readouts on the left, the
// buttons and the help hint on the right.  Five lines of 21px text at a 22px
// pitch, starting 12px below the divider, need 121px; the buttons sit 12px above
// the bottom edge and are 31px tall, so the panel has to be a little taller than
// either column on its own.
inline constexpr int kBottomPanelHeight = 132;

// The window size a display of this shape gets: 75% of its width and 50% of its
// height, never below the 600x560 floor that keeps the beat panels' numbers in
// the window, and never past the display itself.  Split out of
// Ui::default_window_size() so the arithmetic is testable without a display.
SDL_Rect window_size_for(int screen_w, int screen_h);

// Whether a stored window size is one this screen can use: at or below the screen
// it is being restored on (a screen_w of zero says the display could not be
// measured), and a size under the 600x560 floor still counts - restore_window_geometry
// raises it to the floor instead of replacing it with the display's own size.
bool remembered_size_usable(int width, int height, int screen_w, int screen_h);

// A modal box: the natural size when the window can show all of it, otherwise
// the window minus a margin, always centered in it.
SDL_Rect modal_box_for(int window_w, int window_h, int natural_w, int natural_h);

// The air the shortcut table breathes with: every line keeps kHelpRowAir above the
// next, and the two places it is drawn thicker - above a section heading, and at the
// break between the subsections that sit inside one section - ask for more.  All
// three are the same at every window size: a window too short for the table cuts
// lines and scrolls them rather than tightening the gaps.
//
// kHelpSectionAir is the one to hand-tune: 55 px here matches the layout the menu
// was drawn to, so the whole table wants 965 px, needs a window about 985 px tall to
// show all 24 lines at once, and shows 15 of them at 1280x720.  11 px is the tight
// alternative - the table then fits in 833 px and shows 19 lines at 1280x720 - at the
// cost of heading gaps barely wider than the gaps between lines.
inline constexpr int kHelpRowAir = 7, kHelpSectionAir = 55, kHelpGroupAir = 20;

// One row of the shortcut table: the two texts, and what each of them measures in
// pixels of text.  The window fills the widths in with its fonts; a test can hand
// in widths of its own and check the layout without a display.  A `head` row is the
// heading of a section: it takes a line of its own, is centered in the box in the
// title's style, and takes no part in the key and description columns.  `air` is the
// extra air a row asks for above it, on top of the gap every row keeps.
struct HelpRow {
    std::string key, desc;
    int key_w = 0;
    int desc_w = 0;
    bool head = false;
    int air = 0;
};

// The shortcut table the help overlay draws, in the order it draws it: the lines in
// their sections, with a heading line above each section.  The box height, the lines
// that are visible at once and the scrollbar all work from this count, so nothing is
// allowed to assume it.
std::vector<HelpRow> help_table(const Settings* settings);

// The shortcut table laid out as one scrolling column for a window of this size:
// the box it sits in, the room its key and description columns have, and how many
// of its lines the window shows at once.  Every width here is a width in pixels of
// text, never a scale factor: text is clipped at a column edge when there is truly
// no room for it, never squeezed.
struct HelpLayout {
    SDL_Rect box;                // the modal box the table is drawn in
    int rows_visible = 0;        // lines shown at once, fewer than the table when it scrolls
    int pad_left = 0;            // box edge to the first key
    int key_gap = 0;             // a key to its description
    int row_pitch = 0;           // a line of text plus the air above the next
    int natural_height = 0;      // the height the whole table wants, at this font
    int key_width = 0;           // room the column has for its keys
    int desc_width = 0;          // room the column has for its descriptions
};
// The rows here are the table's lines, section headings included: they count as
// lines, take the air above them, and are cut and scrolled like any other line.
HelpLayout help_layout_for(int window_w, int window_h, const std::vector<HelpRow>& rows,
                           int line_height);

// How far that column can be scrolled down: the rows a window of this size leaves
// out, zero when it shows every one of them.
int help_scroll_max_for(int window_w, int window_h, const std::vector<HelpRow>& rows,
                        int line_height);

// Where the settings panel's columns sit, and how wide its box has to be for a
// hint to be drawn at the width its own text measures.  The offsets are from the
// box's left edge; `hint_room` is what the box leaves for a hint, which is less
// than the hint wants only when the window itself is too small for the panel.
// `controls_x` is where a row's [-] [+] boxes start: it sits between the value
// and the hint, and with `controls_w` of zero the panel is the three columns it
// used to be.
struct SettingsColumns {
    SDL_Rect box;
    int label_x = 0;
    int value_x = 0;
    int controls_x = 0;
    int hint_x = 0;
    int hint_room = 0;
};
SettingsColumns settings_columns_for(int window_w, int window_h, int natural_h,
                                     int label_w, int value_w, int hint_w,
                                     int controls_w = 0);

class Ui {
public:
    // The settings store drives the "Settings" panel: the three toggles (save
    // speed, save pitch, remember window) and reset-all.
    Ui(Player& player, Settings& settings, const std::string& title);
    // The same window with nothing loaded: it shows an empty waveform until a
    // file is loaded through the "Load" button or the L key.  `title` is only
    // the window title suffix here.
    Ui(Settings& settings, const std::string& title);
    ~Ui();

    Ui(const Ui&) = delete;
    Ui& operator=(const Ui&) = delete;

    // Swaps in a player built for a newly opened file (nullptr detaches the
    // current one); the waveform view and its cache are rebuilt for it.  The
    // caller owns the Player, and must keep it alive while it is attached.
    void set_player(Player* player);
    bool has_file() const { return player_ != nullptr; }

    // How to open a file when the user asks for one: `load` is called with the
    // path the file picker returned and returns the player for it (nullptr plus
    // `error` text on failure).  open_file() attaches the result, so main.cpp
    // owns the AudioData/Player lifetime and the UI owns the view.  Without a
    // loader the "Load" button and the L key do nothing.
    void set_loader(
        std::function<Player*(const std::string& path, std::string& error)> load) {
        loader_ = std::move(load);
    }

    // What the "Load" button and the L key end up doing: replace the current
    // file with `path`, or ask the desktop for one when `path` is empty.  Returns false
    // with `error` filled when the file could not be read.  The dialog is
    // asynchronous: with an empty path this only starts it and returns true, and
    // the chosen file lands on a later frame.
    bool open_file(const std::string& path, std::string& error);

    // Ask the desktop for a file without blocking the window: the dialog runs on
    // a worker thread and the answer lands through open_file() on a later frame.
    // This is what the "Load" button and the L key do.
    void request_open_file();

    // exit_after_seconds > 0 closes the window automatically (testing aid).
    // dump_path saves the final frame as a bitmap (testing aid, no display
    // needed: run with SDL_VIDEODRIVER=dummy). show_help / show_settings open
    // that overlay before the loop starts; they never close one already open.
    int run(double exit_after_seconds = 0.0, const std::string& dump_path = {},
            bool show_help = false, bool show_settings = false);

    // Read-only view of what draw() laid out, for the headless UI tests: the
    // modal state, the bottom-panel buttons, and the settings rows in draw order
    // (save speed, save pitch, remember window, the four numbers, reset all).
    // The rows of the settings overlay, in the order draw_settings_overlay() lays
    // them out: three switches, then the four numbers, then the reset button.
    enum Row {
        kRowSpeed,
        kRowPitch,
        kRowRemember,
        kRowSpeedStep,
        kRowPracticeStep,
        kRowPracticeMax,
        kRowSkipStep,
        kRowReset,
        // The tools panel's own rows, which the settings rows above them have
        // nothing to do with: the three numbers the metronome runs at (the tempo,
        // the tempo practice may climb up to, the beats in a bar), the tap tempo
        // button, the button that starts or stops it, and the button that measures a
        // tempo out of the loaded file.
        kRowMetroBpm,
        kRowMetroCap,
        kRowMetroBeats,
        kRowMetroTap,
        kRowMetroRun,
        kRowMetroDetect,
        // The boxes that flank the tempo's number and move it by a whole octave, which
        // is what a striking that marks at two grains leaves open.  They are buttons
        // rather than numbers: no bounds of their own, nothing to type into.
        kRowMetroHalf,
        kRowMetroDouble,
    };
    bool settings_open() const { return show_settings_; }
    bool help_open() const { return show_help_; }
    // Where the shortcut table is scrolled, and how many of its rows this window
    // shows at once, both recorded by draw_help_overlay(): the tests use them to
    // check the wheel and the scrollbar move the table without losing the last row.
    int help_scroll() const { return help_scroll_; }
    int help_rows_visible() const { return help_visible_; }
    // How far the table can be scrolled in this window: the rows it does not show.
    int help_scroll_max() const { return help_scroll_max_; }
    // The scrollbar as it was drawn in the last frame, which is what the mouse
    // handlers grab: an empty rect when the window shows every row.
    SDL_Rect help_trough() const { return help_trough_; }
    SDL_Rect help_bar() const { return help_bar_; }
    // Starts the table scrolled to a row rather than at the top: what the hidden
    // --help-scroll flag exists for, so a frame dump can show the thumb away from
    // the top of its trough.  draw_help_overlay() keeps it inside the table.
    void set_help_scroll(int rows) { help_scroll_ = rows; }
    // Which base the band above the bottom panel shows: false is the waveform, true
    // is the tools panel that takes its place (Tab).  The help and settings overlays
    // are not part of this: they sit on top of whichever base is showing.
    bool tools_open() const { return show_tools_; }
    // Opens the band without a Tab press: what the hidden --show-tools flag exists for,
    // so a frame dump can show the band in the packaged executable itself.
    void set_tools_visible(bool on) { show_tools_ = on; }
    // The metronome the tools panel runs.  It belongs to the window rather than to
    // the file, so the caller owns it and hands it in, exactly as the Player is
    // handed in: without one the panel still draws its numbers, but starting it
    // does nothing.  Whether it is sounding now is its own state, not the file's.
    void set_metronome(Metronome* metronome) { metronome_ = metronome; }
    bool metronome_running() const { return metronome_ && metronome_->running(); }
    int metro_bpm() const { return settings_->metro_bpm(); }
    int metro_cap_bpm() const { return settings_->metro_cap_bpm(); }
    int metro_beats() const { return settings_->metro_beats(); }
    // The last reading 'Get song BPM' made, for the line under the buttons and for
    // a harness: the tempo it measured, and the octave of it it did not keep.
    const TempoGuess& song_bpm() const { return song_bpm_; }
    // Where in the song that reading was measured from, as the footer words it (" at
    // 1:00"), or empty when it came from the start of what was asked to be read.
    const std::string& song_bpm_span() const { return song_bpm_span_; }
    // Which beat of the bar is lit: the beat the click is sounding right now, or -1
    // when it is not sounding one.  The bars under the beats number are indicators,
    // and this is what they follow.
    int lit_beat() const;
    // Asked to quit, and where the button that asks for it sits: the 'X' in the
    // waveform's top-right corner, recorded by draw() and hit by the mouse.
    bool quitting() const { return quitting_; }
    SDL_Rect close_button() const { return close_button_; }
    SDL_Rect settings_button() const { return settings_button_; }
    SDL_Rect load_button() const { return load_button_; }
    SDL_Rect practice_button() const { return practice_button_; }
    // Whether the bottom-panel button is lit, and which number the window shows
    // next to PRACTICE: (0 when practice mode is off).
    bool practice_mode() const { return practice_on_; }
    int practice_rep() const;
    // Transient message shown in the waveform area (a failed open, a missing
    // file picker), or empty when nothing is being reported.
    std::string status_message() const;
    // The window as it ended up: width and height in the coordinates draw()
    // uses.  The tests use it to check the opening size.
    SDL_Rect window_geometry() const { return SDL_Rect{0, 0, width_, height_}; }
    // The [-] [+] boxes of the numeric settings rows, in draw order: each one
    // belongs to `row` and moves it by `delta`.
    struct Stepper {
        SDL_Rect rect;
        Row row;
        int delta;
    };
    std::vector<Stepper> steppers() const {
        std::vector<Stepper> out;
        for (const HitStep& hit : hit_steps_)
            if (!is_tools_row(hit.row))
                out.push_back({hit.rect, hit.row, hit.delta});
        return out;
    }
    std::vector<SDL_Rect> settings_rows() const {
        std::vector<SDL_Rect> out;
        for (const HitRow& hit : hit_rows_)
            if (!is_tools_row(hit.row))
                out.push_back(hit.rect);
        return out;
    }
    // The tools panel's own clickable parts, in draw order: the band of each number
    // and each button, the [-] [+] boxes beside the numbers, and the track of each
    // slider with the range its two ends stand for.  What the settings accessors
    // above report are the settings rows only, whatever base the band is showing.
    std::vector<SDL_Rect> tool_rows() const {
        std::vector<SDL_Rect> out;
        for (const HitRow& hit : hit_rows_)
            if (is_tools_row(hit.row))
                out.push_back(hit.rect);
        return out;
    }
    // The same bands with the row each one belongs to, which is how a test picks a
    // row's band out of the panel instead of counting which position it came at.
    struct ToolBand {
        SDL_Rect rect;
        Row row;
    };
    std::vector<ToolBand> tool_bands() const {
        std::vector<ToolBand> out;
        for (const HitRow& hit : hit_rows_)
            if (is_tools_row(hit.row))
                out.push_back({hit.rect, hit.row});
        return out;
    }
    std::vector<Stepper> tool_steppers() const {
        std::vector<Stepper> out;
        for (const HitStep& hit : hit_steps_)
            if (is_tools_row(hit.row))
                out.push_back({hit.rect, hit.row, hit.delta});
        return out;
    }
    // The sliders the tools panel laid out: the track it drew, how far that track came
    // out filled, which row the slider belongs to, and the range it stands for.  The
    // fill is recorded as well as the track because the bar and the number beside it
    // are read from the one stored value, which is what makes them agree.
    struct Slider {
        SDL_Rect track;
        SDL_Rect fill;
        Row row;
        int min;
        int max;
    };
    std::vector<Slider> tool_sliders() const {
        std::vector<Slider> out;
        for (const HitSlider& hit : hit_sliders_)
            out.push_back({hit.track, hit.fill, hit.row, hit.min, hit.max});
        return out;
    }

    // The 'half' and 'double' boxes drawn beside the tempo's number, in the order they
    // sit left to right.  They are reported apart from tool_rows() because they are not
    // numbers: no range of their own, nothing to type into.
    struct OctaveBox {
        SDL_Rect rect;
        Row row;
    };
    std::vector<OctaveBox> tool_boxes() const {
        std::vector<OctaveBox> out;
        for (const HitBox& hit : hit_boxes_)
            out.push_back({hit.rect, hit.row});
        return out;
    }

    // The beat panels the tools panel draws under the sliders: one panel per beat, in beat
    // order, each carrying the number of the beat it stands for (0-based, the numbering
    // Metronome::last_beat() reports).  The panel whose click just sounded is the bright one,
    // which is what makes the light travel along the row while the click runs; none of them
    // is lit while it is stopped.
    struct BeatPanel {
        SDL_Rect rect;
        int beat;
    };
    const std::vector<BeatPanel>& tool_panels() const { return tool_panels_; }

    // The panel's own frame, as draw_tools_panel() laid it out: the bordered box every
    // one of the parts above is drawn inside.  Empty while the band is not showing the
    // tools, which is why the parts and the box are read in the same frame.
    SDL_Rect tools_box() const { return tools_box_; }

    // The line at the foot of the panel that reads the tempo back, as draw_tools_panel()
    // laid it out.  Empty when the panel was too short to draw it: the buttons keep their
    // place and the reading is what goes, so an empty rect here says the panel ran out of
    // room rather than that nothing was measured.
    SDL_Rect tools_reading_line() const { return tools_bpm_line_; }

    // The line under it, telling the player what to do next.  `tools_footer_cut()` says
    // whether what is drawn is all of the line the panel decided to say: a sentence wider
    // than the panel is told the short way (see draw_tools_panel), so a cut here is the
    // panel losing words it had no shorter telling of, which is what the panel-fit test
    // holds it to never being.
    SDL_Rect tools_footer_line() const { return tools_footer_line_; }
    bool tools_footer_cut() const { return tools_footer_cut_; }

private:
    void init(const std::string& title);
    // The tools panel's rows are the tail of the Row enum, so a recorded hit
    // belongs to the settings panel when it is not one of them.
    // Half and double count as tools rows for the hit-test, though they are not in
    // tool_rows(): that is the panel's rows that hold numbers.
    static bool is_tools_row(Row row) { return row >= kRowMetroBpm; }
    // A slider's track, and the range its left end and right end stand for: what a
    // click or a drag along it is measured against.
    struct HitSlider {
        SDL_Rect track;
        SDL_Rect fill;  // the same bar up to where the value it stands for reaches
        Row row;
        int min;
        int max;
    };
    std::string window_title() const;
    void set_window_icon();  // the committed artwork: titlebar and taskbar
    void capture_frame(const std::string& path);
    int waveform_height() const {
        return std::max(100, height_ - kBottomPanelHeight);
    }
    double x_to_time(int x) const;
    int time_to_x(double t) const;
    void zoom(double zoom_factor, int mouse_x);
    void pan(int mouse_x);
    void scale_window(double scale_factor);
    // Opening size and position: 75% of the primary display, unless the
    // settings have a remembered window to put back.
    void default_window_size();
    void restore_window_geometry();
    void save_window_geometry(bool force = false);
    void toggle_remember_window();
    double file_duration() const { return player_ ? player_->duration() : 0.0; }

    SDL_Texture* text(TTF_Font* font, const std::string& s, SDL_Color color);

    void draw();
    void draw_waveform();
    void draw_tools_panel();
    void handle_key(const SDL_Event& e);
    void handle_left_click(int x, int y);
    void draw_help_overlay();
    // A thumb being dragged: it follows the pointer down the trough, and the table
    // follows the thumb.
    void drag_help_bar(int y);
    void draw_settings_overlay();
    void finish_open_file();
    void set_status(const std::string& message, double seconds);

    // Running the metronome is the tools panel's whole job, and the two calls that
    // do it are the two halves of the handover the sound card takes part in: start
    // holds the file where it is and takes the card, stop gives the card back without
    // starting the file.  Both are also what the panel leaves behind when it is put
    // away, so stopping is safe to call when nothing is running.
    void start_metronome();
    // 'resume_output' hands the sound card back to a loaded file: true when the click
    // is simply being stopped, false when the file is on its way out anyway.
    void stop_metronome(bool resume_output = true);
    void toggle_metronome();
    // 'Get song BPM' / the button beside START: measure the pulse of the loaded file,
    // or of its loop where one is marked, and set the tempo to what it measures.
    // Setting the tempo is all it does - the click is not started by it - and a
    // reading that finds nothing leaves the tempo where it was.
    void measure_song_bpm();
    // 'Tap tempo': the beat of a tap is the gap before it, so the tempo is the
    // average of the recent gaps, oldest and longest ones thrown out first.
    void register_tap();
    void begin_drag(const HitSlider& slider);
    void drag_to(int x);

    static bool point_in(const SDL_Rect& r, int x, int y) {
        return r.w > 0 && x >= r.x && x < r.x + r.w && y >= r.y && y < r.y + r.h;
    }

    Player* player_;
    Settings* settings_;
    // The metronome the tools panel runs, owned by whoever handed it in (main.cpp, or
    // a test with one built to stay silent).  null means the panel has nothing to run.
    Metronome* metronome_ = nullptr;
    // The last answer 'Get song BPM' produced, kept to say back under the buttons.
    // Not found is what that line draws as 'no beat found', and the tempo the answer took
    // the place of is the one it names as 'was'.
    TempoGuess song_bpm_;
    int song_bpm_was_ = 0;
    std::string song_bpm_span_;  // " at 1:00", or empty when the reading came from the start
    std::string title_;  // window-title suffix when no file is loaded
    SDL_Window* window_ = nullptr;
    SDL_Renderer* renderer_ = nullptr;
    TTF_Font* font_ = nullptr;
    TTF_Font* font_bold_ = nullptr;

    int width_ = 1280;   // fallback: init() opens 75% of the display instead
    int height_ = 720;
    double scale_ = 1.0;
    // Last time the window geometry was written down, so dragging a window does
    // not rewrite the settings file on every event.
    std::chrono::steady_clock::time_point geometry_saved_{};

    double view_start_ = 0.0;
    double view_duration_ = 1.0;
    bool panning_ = false;
    int pan_start_x_ = 0;
    double pan_start_view_start_ = 0.0;

    bool show_help_ = false;
    bool show_settings_ = false;
    // The shortcut table scrolled down by this many rows, and what the table looked
    // like when it was last drawn: how far it can scroll, how many rows fit, and the
    // trough and thumb the scrollbar is drawn with.  The event loop hit-tests those
    // two rects instead of measuring the table a second time.
    int help_scroll_ = 0;
    int help_scroll_max_ = 0;
    int help_visible_ = 0;
    SDL_Rect help_trough_{};
    SDL_Rect help_bar_{};
    bool help_drag_ = false;
    int help_drag_grab_ = 0;
    // What the band above the bottom panel shows: the waveform, or the tools panel
    // that takes its place (Tab).  Help and settings are overlays on top of this.
    bool show_tools_ = false;
    // Asked to quit by the close button in the top-right corner, which run() acts
    // on at the end of the frame it was clicked in.
    bool quitting_ = false;

    // Clickable areas, recorded by draw() and hit-tested by the event loop: the rows
    // and [-] [+] boxes of whichever panel drew them last, and the sliders of the
    // tools panel.
    struct HitRow {
        SDL_Rect rect;
        Row row;
    };
    struct HitStep {
        SDL_Rect rect;
        Row row;
        int delta;
    };
    SDL_Rect settings_button_{};
    SDL_Rect load_button_{};
    SDL_Rect practice_button_{};
    SDL_Rect close_button_{};  // the 'X' in the waveform's top-right corner
    std::vector<HitRow> hit_rows_;
    std::vector<HitStep> hit_steps_;
    std::vector<HitSlider> hit_sliders_;
    // The 'half' and 'double' boxes drawn beside the tempo's number, recorded the same
    // way the [-] [+] boxes are and read before it: they sit inside the number's band.
    struct HitBox {
        SDL_Rect rect;
        Row row;
    };
    std::vector<HitBox> hit_boxes_;
    std::vector<BeatPanel> tool_panels_;
    SDL_Rect tools_box_{};  // the frame those parts are drawn inside, empty with no panel
    SDL_Rect tools_bpm_line_{};  // the tempo read back at the foot of that frame
    SDL_Rect tools_footer_line_{};  // and the line under it, saying what to do next
    bool tools_footer_cut_ = false;  // ...whole of which the panel had room to show
    // A slider being dragged: which row its track belongs to, and the track's own x
    // and width, so a motion event can be turned back into a number.  drag_row_ is
    // -1 between presses.
    int drag_row_ = -1;
    int drag_min_ = 0, drag_max_ = 0, drag_track_x_ = 0, drag_track_w_ = 0;
    // 'Tap tempo': when the recent taps landed, oldest first (see register_tap()).
    std::vector<std::chrono::steady_clock::time_point> taps_;

    // Practice mode lives in the Player; the button only asks for it and shows
    // whether it was asked for, so it reads correctly before a file is loaded.
    bool practice_on_ = false;
    void toggle_practice();
    void apply_practice_ramp();

    // A number being typed in the settings panel: which row, and what has been
    // typed so far.  `edit_row_` is -1 while nothing is being typed.
    int edit_row_ = -1;
    std::string edit_text_;
    void begin_edit(Row row);
    void commit_edit();
    void cancel_edit();
    void step_number(Row row, int delta);
    void scale_bpm(double factor);  // 'half' and 'double', kept inside the row's bounds
    // The '+'/'-' and Up/Down keys while the tools band is showing: the tempo the click
    // runs at, moved by the rung the modifiers ask for (1, 5 or 10 BPM).
    void bump_metronome_tempo(int delta);
    int metronome_key_step(bool ctrl, bool shift) const;
    // The bounds a typed number is clamped to, the value the row holds now, and
    // the settings call that records a new one.
    int row_min(Row row) const;
    int row_max(Row row) const;
    int row_value(Row row) const;
    void set_row_value(Row row, int value);
    // The percent one press of '+' , '-' or the up/down arrows moves the speed,
    // from the settings.
    double speed_step() const;
    // The left/right arrows: move the playhead by the "Skip step (sec)" setting,
    // and pan the view along when the skip would take the playhead off screen.
    // `direction` is -1 for left, +1 for right.  Up and down are not skips: they
    // are the '+' and '-' shortcuts for speed and pitch.
    void skip_playhead(int direction);

    // A short message in the waveform area: what went wrong with the last open,
    // or that no file picker exists.  It fades after `status_until_`.
    std::string status_message_;
    std::chrono::steady_clock::time_point status_until_{};

    // What "Load" runs on a worker thread, so the window keeps redrawing while
    // the system dialog is up.  The dialog answers through shared state rather
    // than through Ui, because closing the window while it is open would leave
    // the worker writing to a dead object.
    struct FileRequest {
        FileRequest(std::string start_dir, std::string title)
            : start_dir_(std::move(start_dir)), title_(std::move(title)) {}
        std::string start_dir_;
        std::string title_;
        std::atomic<bool> open{true};
        std::string path;  // set before `open` turns false
    };
    std::shared_ptr<FileRequest> request_;
    std::function<Player*(const std::string& path, std::string& error)> loader_;

    std::vector<ColumnExtent> columns_;
    int columns_count_ = 0;
    bool wf_cache_valid_ = false;
    int wf_cache_width_ = 0;
    double wf_cache_start_ = 0.0;
    double wf_cache_duration_ = 0.0;

    std::map<std::string, SDL_Texture*> cache_regular_;
    std::map<std::string, SDL_Texture*> cache_bold_;
};
