// SPDX-License-Identifier: GPL-2.0-or-later
// SPDX-FileCopyrightText: 2026 Ivan Arsic
// Reset ('r'), loop points, and replay-after-end semantics.
//
// Keys go through the real SDL event path (like zeroui does): push the events,
// then let Ui::run() pump them. The Player's own threads keep playing while run()
// is busy, so run(seconds) doubles as the wait. Play/pause state is always set
// explicitly, because seek(), 'i', 'o' and 'r' all record the *current* position
// and therefore depend on whether playback is running.
#include "decoder.h"
#include "player.h"
#include "settings.h"
#include "ui.h"

#include <SDL.h>
#include <cmath>
#include <cstdio>
#include <vector>

static int failures = 0;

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

// Push keys (if any) and let the UI handle them for `seconds`.
static void stage(Ui& ui, const std::vector<SDL_Keycode>& keys, double seconds) {
    for (SDL_Keycode k : keys)
        push_key(k);
    ui.run(seconds, "", false);
}

static void expect(bool ok, const char* what, double got, double want) {
    if (!ok)
        ++failures;
    std::printf("%-46s got=%6.2f want=%6.2f %s\n", what, got, want,
                ok ? "OK" : "FAIL");
}

static bool loop_unset(Player& p) {
    return !p.loop_start().has_value() && !p.loop_end().has_value();
}

int main(int argc, char** argv) {
    AudioData audio = load_audio(argv[1]);

    SDL_Init(SDL_INIT_VIDEO);
    Player player(audio, /*no_audio=*/true);
    // The panel needs a settings store; it is pointed at a throwaway file and
    // never attached to the player, so this harness cannot touch ~/.config.
    Settings settings("/tmp/zvuk-resettest-settings.json");
    Ui ui(player, settings, "reset harness");
    std::printf("duration %.2f\n", player.duration());

    // Drive play/pause through the SPACE key, but only when the state differs.
    auto set_playing = [&](bool want) {
        if (player.is_playing() != want)
            stage(ui, {SDLK_SPACE}, 0.1);
    };
    auto mark = [&](SDL_Keycode key) { stage(ui, {key}, 0.1); };

    // A) no loop points: 'r' goes to 0.
    player.clear_loop();
    player.seek(3.0);
    set_playing(true);
    stage(ui, {}, 0.3);
    set_playing(false);
    std::printf("  paused at %.2f\n", player.current_logical_time());
    stage(ui, {SDLK_r}, 0.2);  // reset
    double reset_at = player.current_logical_time();
    set_playing(true);
    stage(ui, {}, 0.3);
    double t = player.current_logical_time();
    expect(std::fabs(reset_at - 0.0) < 0.15, "no loop points: r -> 0", reset_at, 0.0);
    expect(loop_unset(player), "  loop stays unset", loop_unset(player) ? 1.0 : 0.0, 1.0);
    expect(player.is_playing() && t < 0.6, "  then plays on from 0", t, 0.45);

    // B) loop-in and loop-out set: 'r' goes to the loop-in point.
    set_playing(false);
    player.clear_loop();
    player.seek(1.0);
    set_playing(true);
    stage(ui, {}, 0.2);
    mark(SDLK_i);  // loop-in
    player.seek(2.0);
    stage(ui, {}, 0.3);
    mark(SDLK_o);  // loop-out
    double in = player.loop_start().value_or(-1.0);
    double out = player.loop_end().value_or(-1.0);
    set_playing(false);
    stage(ui, {SDLK_r}, 0.2);  // reset to loop-in
    double back = player.current_logical_time();
    set_playing(true);
    stage(ui, {}, 0.4);
    t = player.current_logical_time();
    expect(std::fabs(back - in) < 0.2, "loop set: r jumps to loop-in", back, in);
    expect(t >= in - 0.1 && t <= out + 0.1, "  and plays on inside the loop", t,
           in + 0.4);
    std::printf("  loop=[%.2f,%.2f] reset_at=%.2f resume=%.2f\n", in, out, back, t);

    // C) loop cleared with 'k': 'r' goes back to 0.
    set_playing(false);
    stage(ui, {SDLK_k}, 0.1);  // clear loop
    stage(ui, {SDLK_r}, 0.2);
    set_playing(true);
    stage(ui, {}, 0.3);
    t = player.current_logical_time();
    expect(loop_unset(player), "loop cleared with k: r -> 0",
           loop_unset(player) ? 1.0 : 0.0, 1.0);
    expect(t < 0.6, "  back near the start", t, 0.45);

    // D) only a loop-out point (no loop-in): 'r' goes to 0.
    set_playing(false);
    player.clear_loop();
    player.seek(3.0);
    set_playing(true);
    stage(ui, {}, 0.3);
    mark(SDLK_o);  // loop-out only
    set_playing(false);
    stage(ui, {SDLK_r}, 0.2);
    set_playing(true);
    stage(ui, {}, 0.3);
    t = player.current_logical_time();
    expect(t < 0.6, "loop-out only: r -> 0", t, 0.45);
    std::printf("  loop-out=%.2f loop-in=%s resume=%.2f\n",
                player.loop_end().value_or(-1),
                player.loop_start().has_value() ? "set" : "unset", t);

    // E) both points: playing past the loop-out wraps back to the loop-in point
    //    instead of stopping.
    set_playing(false);
    player.clear_loop();
    player.seek(1.0);
    set_playing(true);
    stage(ui, {}, 0.2);
    mark(SDLK_i);  // loop-in
    player.seek(5.5);
    stage(ui, {}, 0.2);
    mark(SDLK_o);  // loop-out
    in = player.loop_start().value_or(-1.0);
    out = player.loop_end().value_or(-1.0);
    std::printf("  loop=[%.2f,%.2f]\n", in, out);
    set_playing(true);
    stage(ui, {}, 1.6);  // plays to the loop-out and wraps
    double lo = player.current_logical_time(), hi = lo;
    for (int i = 0; i < 25; ++i) {
        stage(ui, {}, 0.05);
        double lt = player.current_logical_time();
        lo = std::min(lo, lt);
        hi = std::max(hi, lt);
    }
    expect(lo >= in - 0.2 && hi <= out + 0.25, "loop replays inside its bounds",
           hi, out);
    expect(player.is_playing(), "  and never stops at the end",
           player.is_playing() ? 1.0 : 0.0, 1.0);
    std::printf("  observed [%.2f, %.2f] loop=[%.2f,%.2f]\n", lo, hi, in, out);

    // F) loop-in only: playing to the end of the file stops, and SPACE replays
    //    from the loop-in point rather than from 0.
    set_playing(false);
    player.clear_loop();
    player.seek(4.0);
    set_playing(true);
    stage(ui, {}, 0.2);
    mark(SDLK_i);  // loop-in, no loop-out
    in = player.loop_start().value_or(-1.0);
    std::printf("  loop-in=%.2f loop-out=%s\n", in,
                player.loop_end().has_value() ? "set" : "unset");
    stage(ui, {}, 2.5);  // plays into the end of the file
    std::printf("  at the end: t=%.2f playing=%d\n", player.current_logical_time(),
                player.is_playing() ? 1 : 0);
    expect(!player.is_playing(), "loop-in only: playing to the end stops",
           player.is_playing() ? 1.0 : 0.0, 0.0);
    set_playing(true);  // SPACE replay
    stage(ui, {}, 0.4);
    t = player.current_logical_time();
    expect(player.is_playing() && t >= in - 0.1 && t <= in + 0.7,
           "  SPACE replays from the loop-in point", t, in + 0.4);

    // G) no loop at all: playing to the end stops, then SPACE replays from 0.
    set_playing(false);
    player.clear_loop();
    player.seek(player.duration() - 0.3);
    set_playing(true);
    stage(ui, {}, 1.0);
    std::printf("  at the end again: t=%.2f playing=%d\n",
                player.current_logical_time(), player.is_playing() ? 1 : 0);
    expect(!player.is_playing(), "no loop: playing to the end stops",
           player.is_playing() ? 1.0 : 0.0, 0.0);
    set_playing(true);  // SPACE replay
    stage(ui, {}, 0.3);
    t = player.current_logical_time();
    expect(t < 0.6 && player.is_playing(), "no loop: SPACE replays from 0", t, 0.45);

    // H) with both points set, replaying after the end also lands on loop-in.
    set_playing(false);
    player.clear_loop();
    player.seek(2.0);
    set_playing(true);
    stage(ui, {}, 0.1);
    mark(SDLK_i);   // loop-in
    player.seek(2.6);
    stage(ui, {}, 0.1);
    mark(SDLK_o);   // loop-out (a short loop)
    in = player.loop_start().value_or(-1.0);
    out = player.loop_end().value_or(-1.0);
    std::printf("  loop=[%.2f,%.2f]\n", in, out);
    stage(ui, {}, 1.2);  // keeps wrapping inside the loop
    expect(player.is_playing(), "short loop keeps playing",
           player.is_playing() ? 1.0 : 0.0, 1.0);
    stage(ui, {SDLK_k}, 0.1);  // drop the loop while playing
    player.seek(player.duration() - 0.2);
    stage(ui, {}, 1.5);  // run into the end
    std::printf("  loop cleared, at the end: t=%.2f playing=%d\n",
                player.current_logical_time(), player.is_playing() ? 1 : 0);
    expect(!player.is_playing(), "cleared loop: playing to the end stops",
           player.is_playing() ? 1.0 : 0.0, 0.0);
    set_playing(true);
    stage(ui, {}, 0.3);
    t = player.current_logical_time();
    expect(t < 0.6 && player.is_playing(), "  SPACE replays from 0 after that", t,
           0.45);

    std::printf("%s\n", failures ? "FAILURES" : "all good");
    return failures ? 1 : 0;
}
