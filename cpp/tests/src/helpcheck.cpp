// SPDX-License-Identifier: GPL-2.0-or-later
// SPDX-FileCopyrightText: 2026 Ivan Arsic
//
// Help table geometry: the shortcut table and its section headings, the one column it
// is drawn in, the box it sits in, and the scrollbar a window needs to reach the lines
// below the last one it can show.  The lines are measured with the fonts this machine
// actually has, the way Ui::draw_help_overlay() measures them, so the layout is checked
// against real text rather than numbers invented in the test.  Run without a display.
//
// Built and run by tests/run.sh.

#include "ui.h"

#include <SDL2/SDL.h>
#include <SDL2/SDL_ttf.h>

#include <algorithm>
#include <cstdio>
#include <string>
#include <vector>

namespace {

// The faces src/ui.cpp opens, in its own order: Consolas where it is installed, the
// monospace face Windows always ships, then the free ones.  Text is clipped at a
// column edge and never scaled, so what has to hold here is what the column does
// with whatever face the machine hands it, not one face's pixel counts.
const char* const kRegularFonts[] = {
    "C:/Windows/Fonts/consola.ttf",
    "C:/Windows/Fonts/consol.ttf",
    "C:/Windows/Fonts/cour.ttf",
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
    "C:/Windows/Fonts/consolab.ttf",
    "C:/Windows/Fonts/consolb.ttf",
    "C:/Windows/Fonts/courbd.ttf",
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

TTF_Font* open_font(int bold) {
    const char* const* candidates = bold ? kBoldFonts : kRegularFonts;
    for (const char* const* p = candidates; *p; ++p) {
        TTF_Font* f = TTF_OpenFont(*p, 18);
        if (f)
            return f;
    }
    return nullptr;
}

struct Size {
    int w = 0;
    int h = 0;
};

// One text of the table, measured the way the overlay measures it: Ui::text()
// renders with TTF_RenderUTF8_Blended, and the surface's own size is the size the
// layout has to carry.
Size measure_text(TTF_Font* font, const std::string& s, SDL_Color color) {
    SDL_Surface* surf = TTF_RenderUTF8_Blended(font, s.c_str(), color);
    if (!surf)
        return {};
    Size sz{surf->w, surf->h};
    SDL_FreeSurface(surf);
    return sz;
}

// The table laid out in a window of one size, together with the line measurements that
// layout was built from.
struct View {
    int window_w = 0, window_h = 0;
    HelpLayout lay;
    int scroll_max = 0;
    int max_key = 0, max_desc = 0, line_h = 0, total = 0;
    int heads = 0;    // section headings, which belong to neither column
    int max_head = 0;  // the widest heading, which is centered across the whole box
    int clipped = 0;  // rows whose description has no room for its tail

    // Where the overlay draws a row's description, and where it draws the bar: the
    // same arithmetic draw_help_overlay() uses, from the numbers HelpLayout reports.
    int desc_x() const { return lay.box.x + lay.pad_left + lay.key_width + lay.key_gap; }
    int desc_right() const { return desc_x() + lay.desc_width; }
    int head_right() const { return lay.box.x + (lay.box.w - max_head) / 2 + max_head; }
    int trough_x() const { return lay.box.x + lay.box.w - 20 - 12; }
    bool scrolled() const { return scroll_max > 0; }
};

View layout_in(TTF_Font* bold, TTF_Font* regular, const std::vector<HelpRow>& table, int w,
               int h) {
    std::vector<HelpRow> rows = table;
    View v;
    v.window_w = w;
    v.window_h = h;
    v.line_h = 20;  // the floor draw_help_overlay() holds the measured height to
    for (HelpRow& r : rows) {
        if (r.head) {
            // A heading is centered across the box, so the one thing its measurement
            // has to survive is the box itself: it is clipped to the box, not to a
            // column, and it asks for no description at all.
            const Size k = measure_text(bold, r.key, {255, 255, 255});
            v.line_h = std::max(v.line_h, k.h);
            v.max_head = std::max(v.max_head, k.w);
            ++v.heads;
            continue;
        }
        const Size k = measure_text(bold, r.key, {90, 180, 255});
        const Size d = measure_text(regular, r.desc, {210, 210, 210});
        r.key_w = k.w;
        r.desc_w = d.w;
        v.max_key = std::max(v.max_key, k.w);
        v.max_desc = std::max(v.max_desc, d.w);
        v.line_h = std::max({v.line_h, k.h, d.h});
    }
    v.total = static_cast<int>(rows.size());
    v.lay = help_layout_for(w, h, rows, v.line_h);
    v.scroll_max = help_scroll_max_for(w, h, rows, v.line_h);
    for (const HelpRow& r : rows)
        if (!r.head && r.desc_w > v.lay.desc_width)
            ++v.clipped;
    return v;
}

int fails = 0;

void check(const char* what, bool ok) {
    std::printf("%s %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok)
        ++fails;
}

void report(const View& v) {
    std::printf("    %4dx%-4d box x%d y%d w%d h%d  pitch %2d  visible %2d  scroll max %d\n",
                v.window_w, v.window_h, v.lay.box.x, v.lay.box.y, v.lay.box.w, v.lay.box.h,
                v.lay.row_pitch, v.lay.rows_visible, v.scroll_max);
    std::printf("           key gap %d  key room %d  desc room %d  tails clipped %d  wants %d px\n",
                v.lay.key_gap, v.lay.key_width, v.lay.desc_width, v.clipped, v.lay.natural_height);
}

// Everything below holds for the whole set at once, which is the point: the same rules
// decide a 1920-wide window and a 600-wide one.  `keep` may look at the numbers the set
// itself established, which is how "every window keeps the height the table asked for"
// can be asked of all of them.
template <typename Keep>
void check_all(const char* what, const std::vector<View>& views, Keep keep) {
    bool ok = true;
    for (const View& v : views)
        ok = ok && keep(v);
    check(what, ok);
}

}  // namespace

int main() {
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_EVENTS) != 0) {
        std::fprintf(stderr, "SDL_Init failed: %s\n", SDL_GetError());
        return 1;
    }
    TTF_Init();
    TTF_Font* regular = open_font(0);
    TTF_Font* bold = open_font(1);
    if (!regular || !bold) {
        std::printf("FAIL no monospace font to measure the table with\n");
        return 1;
    }

    const std::vector<HelpRow> table = help_table(nullptr);
    const int n = static_cast<int>(table.size());

    std::printf("Shortcut table (%d lines, measured in %s)\n", n,
                TTF_FontFaceFamilyName(regular));
    check("the help table lists its rows", n == 24);

    bool complete = true, has_help_key = false;
    int heads = 0;
    for (const HelpRow& r : table) {
        if (r.head) {
            if (r.key.empty() || !r.desc.empty() || r.air < kHelpSectionAir)
                complete = false;
            ++heads;
            continue;
        }
        if (r.key.empty() || r.desc.empty())
            complete = false;
        if (r.key == "F1")
            has_help_key = true;
    }
    check("every row names a key and what it does", complete);
    check("the table hands the help menu to F1", has_help_key);
    check("the rows are grouped under three sections", heads == 3);

    // The window sizes the player can actually open, and one taller than the tallest
    // shortcut list needs.
    const View big = layout_in(bold, regular, table, 1920, 1080);
    const View wide = layout_in(bold, regular, table, 1440, 720);
    const View base = layout_in(bold, regular, table, 1280, 720);
    const View narrow_720 = layout_in(bold, regular, table, 700, 720);
    const View short_1440 = layout_in(bold, regular, table, 1440, 560);
    const View short_700 = layout_in(bold, regular, table, 700, 560);
    const View short_600 = layout_in(bold, regular, table, 600, 560);
    // Same width as `wide`, tall enough to show the whole table: the pair is what shows
    // what a scrollbar costs when a window of that width starts scrolling.
    const View tall_1440 = layout_in(bold, regular, table, 1440, 1000);
    const std::vector<View> all = {big, wide, base, narrow_720, short_1440, short_700,
                                   short_600, tall_1440};
    const std::vector<View> short_windows = {short_1440, short_700, short_600};
    for (const View& v : all)
        report(v);

    // A window as tall as the table itself shows all of it, at the size the text and
    // its sections ask for: nothing is stretched to fill the window, nothing is cut,
    // and the scrollbar column is not taken from the text because nothing is scrolled.
    std::printf("A window as tall as the table\n");
    const int natural_h = big.lay.natural_height;
    check("the table's height is its lines with their air, not the window's", natural_h > 0);
    check("a 1920x1080 window shows every line at once",
          big.lay.rows_visible == n && big.scroll_max == 0);
    check("a window with room for all of it clips nothing", big.clipped == 0);
    check("a window with room for all of it takes exactly the width the text needs",
          big.lay.key_width == big.max_key && big.lay.desc_width == big.max_desc &&
              big.lay.box.w == 24 + big.max_key + 20 + big.max_desc + 20);
    check("a window as tall as the table keeps that height", big.lay.box.h == natural_h);
    check("a window taller than the table does not stretch the table",
          big.lay.box.h < big.window_h - 20);
    check_all("a box is never drawn past the edge of its window", all, [](const View& v) {
        return v.lay.box.w <= v.window_w - 24 && v.lay.box.h <= v.window_h - 20;
    });
    check_all("a box is centered in its window", all, [](const View& v) {
        return v.lay.box.x == (v.window_w - v.lay.box.w) / 2 &&
               v.lay.box.y == (v.window_h - v.lay.box.h) / 2;
    });

    // A window shorter than the table cuts lines rather than moving them closer
    // together: the air between the sections is fixed - the same here as in the tallest
    // window - and the lines left out are exactly the lines the bar scrolls through, so
    // the last line is always reachable.  That air is what the mock-up shows, and it is
    // not squeezed to make a shorter window hold more lines, so the table is taller than
    // the window the player opens: 720 px is the height it falls back to when it has no
    // display to size itself against, and 560 px is what a 1920x1080 display gives it.
    std::printf("A window shorter than the table\n");
    check("the table asks for more height than a 720 px window has", natural_h > 720 - 20);
    check("a window the player opens by default shows the table in parts",
          base.lay.rows_visible < base.total && short_1440.lay.rows_visible < short_1440.total);
    check_all("every shorter window cuts the table and asks for scrolling", all,
              [&](const View& v) {
                  return v.lay.rows_visible == v.total - v.scroll_max &&
                         (v.scrolled() == (v.lay.box.h < natural_h));
              });
    check_all("a shorter window stops at the window's own margin", all, [&](const View& v) {
        return v.lay.box.h == std::min(natural_h, v.window_h - 20);
    });
    check_all("a shorter window scrolls, and scrolls by the lines it cut", short_windows,
              [](const View& v) { return v.lay.rows_visible < v.total && v.scroll_max > 0; });
    check_all("a short window leaves out exactly what it can scroll", short_windows,
              [](const View& v) { return v.lay.rows_visible + v.scroll_max == v.total; });
    check_all("the bar is asked for exactly when lines are cut", all, [](const View& v) {
        return v.scrolled() == (v.lay.rows_visible < v.total);
    });
    check("the lines a short window shows do not depend on its width",
          short_1440.lay.rows_visible == short_700.lay.rows_visible &&
              short_700.lay.rows_visible == short_600.lay.rows_visible);
    check_all("the pitch between two lines is the same in every window", all, [&](const View& v) {
        return v.lay.row_pitch == v.line_h + kHelpRowAir;
    });
    check_all("a window does not make the sections breathe with less air than another", all,
              [&](const View& v) { return v.lay.natural_height == natural_h; });

    // The scrollbar is drawn over the box, so the text has to stop short of it.  The
    // room it takes comes out of the descriptions only, and only where it is drawn: a
    // window that shows the whole table pays nothing for a bar it never draws.
    std::printf("Keys, descriptions and the bar\n");
    check_all("keys keep the width the widest one measures", all, [](const View& v) {
        return v.lay.key_width == v.max_key;
    });
    check_all("descriptions stop short of the bar", all, [](const View& v) {
        const int limit = v.scrolled() ? v.trough_x() : v.lay.box.x + v.lay.box.w - 20;
        return v.desc_right() <= limit;
    });
    check("a window that shows the whole table pays no room for a bar it never draws",
          !big.scrolled() && big.lay.box.w == 24 + big.max_key + 20 + big.max_desc + 20);
    check("a scrolled window pays for its bar with box width, keeping its descriptions",
          tall_1440.lay.box.h == tall_1440.lay.natural_height && !tall_1440.scrolled() &&
              wide.scrolled() && short_1440.scrolled() &&
              short_1440.lay.box.w == tall_1440.lay.box.w + 20 &&
              short_1440.lay.desc_width == tall_1440.lay.desc_width &&
              tall_1440.lay.desc_width == tall_1440.max_desc);
    check("a window narrower than the table clamps the box to its own margin",
          narrow_720.lay.box.w == 700 - 24 && short_700.lay.box.w == 700 - 24 &&
              short_600.lay.box.w == 600 - 24);
    check("a key keeps at least 8 px from its description, and no more than it asked for",
          short_600.lay.key_gap >= 8 && short_600.lay.key_gap <= 20 &&
              big.lay.key_gap == 20);
    check("a narrow window runs out of description room before it runs out of keys",
          short_600.lay.desc_width < short_600.max_desc && short_600.clipped > 0 &&
              short_600.lay.key_width == short_600.max_key);

    // A section heading belongs to neither column: it is centered across the box and
    // clipped to the box rather than to a column.  So the narrowest window the player can
    // shrink to still has to hold the widest heading, and a heading has to stop short of
    // the trough wherever a bar is drawn over the box's right padding.
    std::printf("Section headings\n");
    check_all("a heading fits the box it is centered in", all, [](const View& v) {
        return v.max_head > 0 && v.max_head <= v.lay.box.w - 2 * 24;
    });
    check_all("a heading stops short of the scrollbar trough", all, [](const View& v) {
        return v.head_right() <=
               (v.scrolled() ? v.trough_x() : v.lay.box.x + v.lay.box.w - 20);
    });

    // Shrinking the window shrinks the box, and the smallest window a player can open
    // gets every pixel of width the margin leaves it.
    std::printf("Shrinking the window\n");
    check("a narrower window narrows the box",
          base.lay.box.w > narrow_720.lay.box.w && narrow_720.lay.box.w > short_600.lay.box.w);
    check("a shorter window shortens the box", narrow_720.lay.box.h > short_700.lay.box.h);
    check("the smallest window gets the whole width its margin allows",
          short_600.lay.box.w == 600 - 24 && short_600.lay.box.h == 560 - 20);

    // The settings panel: label, value, the [-] [+] column beside a number, and the
    // hint, each as wide as its own text.  The panel only shrinks when the window
    // cannot show it all.
    std::printf("Settings panel\n");
    {
        // Widths and a height for a panel of this shape: the label column, a short
        // value, the [-] [+] column beside a number, and the hint beside it.  The
        // panel's own measurements come from its fonts; what is under test here is
        // how the columns are placed and how the box reacts to the window.
        const int natural_h = 418;
        SettingsColumns wide_box =
            settings_columns_for(1440, 720, natural_h, 165, 33, 187, 84);
        check("wide window shows the whole hint",
              wide_box.hint_room >= 187 &&
                  wide_box.box.w == 30 + 165 + 25 + 33 + 25 + 84 + 25 + 187 + 20);
        check("wide window keeps the panel natural height", wide_box.box.h == natural_h);
        // The stepper column sits where the drawing code expects it: after the
        // number, before the hint, with a gap on both sides.
        check("steppers go between the number and the hint",
              wide_box.value_x == 30 + 165 + 25 &&
                  wide_box.controls_x == wide_box.value_x + 33 + 25 &&
                  wide_box.hint_x == wide_box.controls_x + 84 + 25);

        // The shortest window the app opens is 560 px tall, which is taller than this
        // panel: the shortest window still trims the panel's width to its own margin,
        // but leaves the rows where they were drawn.
        SettingsColumns small = settings_columns_for(600, 560, natural_h, 165, 33, 187, 84);
        check("small window clamps the panel", small.box.w == 600 - 24);
        check("small window still leaves room for a hint", small.hint_room >= 120);
        check("small window centers the panel",
              small.box.x == (600 - small.box.w) / 2 && small.box.y == (560 - small.box.h) / 2);
        check("the shortest window shortens the panel no further than its margin",
              small.box.h == natural_h && small.hint_x == wide_box.hint_x &&
                  small.value_x == wide_box.value_x);
        check("a panel taller than the window is clamped to it",
              settings_columns_for(600, 560, 600, 165, 33, 187, 84).box.h == 560 - 20);

        // Rows without a number ask for no stepper column at all: the panel is the
        // three columns it used to be.
        SettingsColumns plain = settings_columns_for(1440, 720, natural_h, 165, 33, 187, 0);
        check("no steppers, no stepper column",
              plain.controls_x == plain.value_x + 33 && plain.hint_x == plain.controls_x + 25 &&
                  plain.box.w == 30 + 165 + 25 + 33 + 25 + 187 + 20);
    }

    std::printf("%s\n", fails ? "helpcheck FAIL" : "helpcheck ok");
    TTF_Quit();
    SDL_Quit();
    return fails ? 1 : 0;
}
