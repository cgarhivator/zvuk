// SPDX-License-Identifier: GPL-2.0-or-later
// SPDX-FileCopyrightText: 2026 Ivan Arsic
//
// Help table and settings panel geometry: the shortcut table, the settings panel
// and the box they are drawn in.  Every row that is measured at the size its own
// text needs, and the table takes a second column only when the window cannot
// hold a single one.  Run without a display.
//
// Built and run by tests/run.sh.

#include "ui.h"

#include <SDL2/SDL.h>

#include <cstdio>
#include <string>

// What the text in the overlays measures at 18 px: widths taken from the same
// font the player draws with, so the layout is checked against real text rather
// than numbers invented in the test.
static HelpColumns natural_columns() {
    HelpColumns n;
    n.key_width[0] = 198;    // "Left / Right arrow"
    n.desc_width[0] = 462;   // "Load a different file (or the Load button)"
    n.key_width[1] = 264;    // "Ctrl + Shift + Up / Down"
    n.desc_width[1] = 473;   // "Remember window position and size, on / off"
    return n;
}

static int fails = 0;

static void check(const char* what, bool ok) {
    printf("%s %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok)
        ++fails;
}

// The number of rows each column carries.
static int rows_in(HelpLayout lay) { return lay.rows_in_column; }

// How many rows a column of this layout actually draws: the first line sits
// kHelpHead px below the top of the box, the last one has to end 4 px above its
// bottom edge.
static int rows_visible(const HelpLayout& lay) {
    int n = 0;
    for (int y = 55; y + 21 <= lay.box.h - 4; y += lay.row_pitch)
        ++n;
    return n;
}

int main() {
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_EVENTS) != 0) {
        std::fprintf(stderr, "SDL_Init failed: %s\n", SDL_GetError());
        return 1;
    }

    const int rows = 23;          // the shortcuts the help overlay lists
    const int line_h = 21;        // one line of the 18 px font
    const int natural_two_w = 24 + 198 + 20 + 462 + 20 + 264 + 20 + 473 + 20;  // two columns

    // The air between the rows is between 7 px, which is what a window with room to
    // spare uses, and 4 px, which is as tight as the layout is allowed to pack them.
    const int air_room = 7, air_floor = 4;

    struct Case { int w, h; int min_desc; const char* what; };
    const Case cases[] = {
        {1920, 1080, 120, "a 1920x1080 window"},
        {1440, 720,  120, "the default window on a 1920x1440 screen"},
        {1440, 540,  120, "the default window on a 1920x1080 screen"},
        {1280, 720,  120, "the fallback window"},
        {1024, 768,  120, "a 1024x768 window"},
        {800, 600,   120, "a window dragged near its minimum"},
        // The 600x400 minimum cannot show 23 shortcuts at their natural width in
        // two columns; what it has left is what the descriptions get, and the
        // rest of a line clips.
        {600, 400,   20,  "the 600x400 minimum window"},
    };

    for (const Case& c : cases) {
        const int avail_w = c.w - 24, avail_h = c.h - 20;
        HelpLayout lay = help_layout_for(c.w, c.h, rows, natural_columns(), line_h);

        std::printf("--- %dx%d (%s)\n", c.w, c.h, c.what);
        std::printf("    box %dx%d at %d,%d  columns=%d rows=%d key_gap=%d col_gap=%d "
                    "desc=%d,%d\n",
                    lay.box.w, lay.box.h, lay.box.x, lay.box.y, lay.columns,
                    rows_in(lay), lay.key_gap, lay.col_gap, lay.desc_width[0],
                    lay.desc_width[1]);

        // The box always sits inside the window it is drawn in.
        check("box inside the window",
              lay.box.x >= 12 && lay.box.y >= 10 &&
              lay.box.x + lay.box.w <= c.w - 12 && lay.box.y + lay.box.h <= c.h - 10);

        // A column of text always keeps room enough to read.
        check("descriptions keep room", lay.desc_width[0] >= c.min_desc &&
                                        (lay.columns == 1 || lay.desc_width[1] >= c.min_desc));
        check("box never wider than the window", lay.box.w <= avail_w);

        // The rows that fit in the box are the ones that can be read, and the ones
        // that are drawn sit as far apart as the layout asked for.
        check("rows shown in the box", rows_visible(lay) * lay.columns >= 10);
        check("the rows keep their air", lay.row_pitch >= line_h + air_floor &&
                                         lay.row_pitch <= line_h + air_room);

        // One column is used only when it genuinely fits, so the table never
        // clips at its natural size.
        if (lay.columns == 1) {
            check("single column fits the window",
                  lay.box.w <= avail_w && lay.box.h <= avail_h);
            // The overlay draws every row into the one column it has; a layout
            // that says otherwise would leave half the table invisible.
            check("one column holds every row", lay.rows_in_column == rows);
        }
        else {
            check("two columns need the room they take",
                  lay.rows_in_column * 2 >= rows);
            // When the window is narrower than the natural table the gaps give
            // way first, 2 px at a time: the key gap all the way to its 8 px
            // floor, then the gap between columns towards its 10 px floor, and
            // only when both floors still overshoot do the descriptions lose
            // pixels at their tails.  So a narrow window never shows a gap at
            // the width it would like, but a gap is only ever clamped, not
            // taken below its floor.
            if (lay.box.w < natural_two_w) {
                check("narrow window shrinks the key gap", lay.key_gap <= 8);
                check("narrow window shrinks the column gap",
                      lay.col_gap < 20 && lay.col_gap >= 10);
            }
        }
    }

    // The default window on a real 1920x1440 screen: one column of all 23 rows, at
    // the full natural width.  Twenty-three rows with 7 px between them are 12 px
    // taller than this window, and the air is what loses those 12 px: it tightens to
    // 6 px, which keeps every row in one column at the width its text measured.
    {
        HelpLayout lay = help_layout_for(1440, 720, rows, natural_columns(), line_h);
        check("default window uses one column", lay.columns == 1);
        check("default window keeps natural width",
              lay.desc_width[0] == 473 && lay.key_width[0] == 264 &&
              lay.key_gap == 20);
        check("default window tightens the air between the rows",
              lay.row_pitch == line_h + 6);
        check("default window shows every row",
              rows_in(lay) == rows && 55 + (rows - 1) * lay.row_pitch + line_h <=
                                             lay.box.h);
    }

    // A window short enough that 23 rows overshoot even at the tightest air takes
    // the second column.
    {
        const int avail_w_two = 1440 - 24;
        HelpLayout lay = help_layout_for(1440, 540, rows, natural_columns(), line_h);
        check("short window uses two columns", lay.columns == 2);
        check("short window splits the rows", rows_in(lay) == 12);
        check("short window has room to spare between rows", lay.row_pitch == line_h + 7);
        // The natural two-column table is 85 px wider than this window.  The gaps
        // give way first, and all the way: the key gap to its 8 px floor and the
        // gap between the columns to its 10 px floor, which is 34 px.  The last
        // 51 px come off the descriptions, in the proportion their own text
        // measured, so a 462 px hint reads 436 and a 473 px one reads 448.
        check("short window trims the gaps before the text",
              lay.box.w == avail_w_two && lay.key_gap == 8 && lay.col_gap == 10 &&
              lay.desc_width[0] == 436 && lay.desc_width[1] == 448);
        // The width the gaps and the tails gave up is the width the two halves
        // share between them: the longer half the wider column.
        check("short window hands the width to the longer half",
              lay.desc_width[0] + lay.desc_width[1] == avail_w_two - 24 - 20 -
                                                     198 - 264 - 2 * lay.key_gap -
                                                     lay.col_gap &&
              lay.desc_width[1] > lay.desc_width[0]);
    }

    // The smallest window cannot show all 23 shortcuts at their natural width: the
    // gaps shrink to their floors and the descriptions then share what is left, so
    // the box is exactly as wide as the window allows and a long tail clips.  It is
    // too short for two columns of 12 rows at 7 px of air too, so the rows pack to
    // their floor, which is what keeps all of them inside the box.
    {
        HelpLayout lay = help_layout_for(600, 400, rows, natural_columns(), line_h);
        check("minimum window keeps both columns", lay.columns == 2);
        check("minimum window shrinks the key gap", lay.key_gap >= 8 && lay.key_gap < 20);
        check("minimum window keeps a gap between columns", lay.col_gap >= 10);
        check("minimum window spends the window on text",
              lay.box.w == 600 - 24 && lay.desc_width[0] + lay.desc_width[1] <= 200);
        check("minimum window fits its box", lay.box.w <= 600 - 24 &&
                                             lay.box.h <= 400 - 20);
        check("minimum window packs the rows to their floor",
              lay.row_pitch == line_h + air_floor);
        check("minimum window shows every row", rows_visible(lay) * lay.columns >= rows);
    }

    // The settings panel: label, value, the [-] [+] column beside a number, and the
    // hint, each as wide as its own text.  The panel only shrinks when the window
    // cannot show it all.
    {
        const int natural_h = 418;   // seven rows, the note, the reset button, the footer
        SettingsColumns wide =
            settings_columns_for(1440, 720, natural_h, 165, 33, 187, 84);
        check("wide window shows the whole hint",
              wide.hint_room >= 187 &&
                  wide.box.w == 30 + 165 + 25 + 33 + 25 + 84 + 25 + 187 + 20);
        check("wide window keeps the panel natural height", wide.box.h == natural_h);
        // The stepper column sits where the drawing code expects it: after the
        // number, before the hint, with a gap on both sides.
        check("steppers go between the number and the hint",
              wide.value_x == 30 + 165 + 25 && wide.controls_x == wide.value_x + 33 + 25 &&
                  wide.hint_x == wide.controls_x + 84 + 25);

        SettingsColumns small = settings_columns_for(600, 400, natural_h, 165, 33, 187, 84);
        check("small window clamps the panel", small.box.w == 600 - 24);
        check("small window still leaves room for a hint", small.hint_room >= 120);
        check("small window centers the panel",
              small.box.x == (600 - small.box.w) / 2 &&
              small.box.y == (400 - small.box.h) / 2);

        // Rows without a number ask for no stepper column at all: the panel is the
        // three columns it used to be.
        SettingsColumns plain = settings_columns_for(1440, 720, natural_h, 165, 33, 187, 0);
        check("no steppers, no stepper column",
              plain.controls_x == plain.value_x + 33 &&
                  plain.hint_x == plain.controls_x + 25 &&
                  plain.box.w == 30 + 165 + 25 + 33 + 25 + 187 + 20);
    }

    std::printf("%s\n", fails ? "helpcheck FAIL" : "helpcheck ok");
    SDL_Quit();
    return fails ? 1 : 0;
}
