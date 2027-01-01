// SPDX-License-Identifier: GPL-2.0-or-later
// SPDX-FileCopyrightText: 2026 Ivan Arsic
// Headless UI test for the '0' / numpad-0 speed reset and the Ctrl+0 reset of both:
// drive the real SDL event path, check the resulting speed/pitch, and dump a frame
// whose bottom panel shows the reset values.
#include "decoder.h"
#include "player.h"
#include "settings.h"
#include "ui.h"

#include <SDL.h>
#include <cstdio>
#include <string>
#include <vector>

static int failures = 0;

static void check(const char* what, double got, double want) {
    bool ok = std::fabs(got - want) < 1e-9;
    if (!ok) ++failures;
    std::printf("  %-24s got %7.3f want %7.3f %s\n", what, got, want,
                ok ? "OK" : "FAIL");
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

static void stage(Ui& ui, SDL_Keymod mod, const std::vector<SDL_Keycode>& keys,
                  double seconds, const std::string& dump) {
    SDL_SetModState(mod);
    for (SDL_Keycode k : keys)
        push_key(k);
    ui.run(seconds, dump, false);
    SDL_SetModState(KMOD_NONE);
}

int main(int argc, char** argv) {
    AudioData audio = load_audio(argv[1]);

    SDL_Init(SDL_INIT_VIDEO);
    Player player(audio, /*no_audio=*/true);
    // Panel store: a throwaway path, never attached to the player, so the real
    // ~/.config/zvuk is left alone.
    Settings settings("/tmp/zvuk-zeroui-settings.json");
    Ui ui(player, settings, argv[1]);
    push_key(SDLK_SPACE);   // start playback so the panel is live

    // 1.24x via eight numpad '+' presses, +3 semitones via Ctrl+'+'.
    stage(ui, KMOD_NONE, {SDLK_KP_PLUS, SDLK_KP_PLUS, SDLK_KP_PLUS, SDLK_KP_PLUS,
                          SDLK_KP_PLUS, SDLK_KP_PLUS, SDLK_KP_PLUS, SDLK_KP_PLUS},
          0.4, {});
    stage(ui, KMOD_LCTRL, {SDLK_EQUALS, SDLK_EQUALS, SDLK_EQUALS}, 0.3, {});
    check("numpad speed", player.speed(), 1.24);
    check("numpad pitch", player.pitch(), 3.00);

    // Plain numpad 0 brings the speed back to 1.00x and leaves the pitch alone.
    stage(ui, KMOD_NONE, {SDLK_KP_0}, 0.4, {});
    check("num-0 speed", player.speed(), 1.00);
    check("num-0 keeps the pitch", player.pitch(), 3.00);

    // The ladder continues from 1.00x after the reset.
    stage(ui, KMOD_NONE, {SDLK_KP_MINUS, SDLK_KP_MINUS}, 0.3, {});
    check("ladder after reset", player.speed(), 0.94);

    // A fine-pitch (10 cent) offset survives the main-row 0 too.
    stage(ui, static_cast<SDL_Keymod>(KMOD_LCTRL | KMOD_LSHIFT),
          {SDLK_KP_PLUS, SDLK_KP_PLUS}, 0.3, {});
    check("fine pitch", player.pitch(), 3.20);
    stage(ui, KMOD_NONE, {SDLK_0}, 0.3, {});
    check("main-row 0 speed", player.speed(), 1.00);
    check("main-row 0 keeps the pitch", player.pitch(), 3.20);

    // Ctrl+0 is the one that clears both, and that is the panel it dumps.
    stage(ui, KMOD_LCTRL, {SDLK_0}, 0.3, "zero_panel.bmp");
    check("ctrl+0 speed", player.speed(), 1.00);
    check("ctrl+0 pitch", player.pitch(), 0.00);

    // Unmapped digits must not touch anything.
    stage(ui, KMOD_NONE, {SDLK_1, SDLK_2, SDLK_9}, 0.3, {});
    check("unmapped digits", player.speed(), 1.00);
    check("unmapped pitch", player.pitch(), 0.00);

    std::printf("%s\n", failures ? "FAILED" : "all OK");
    SDL_Quit();
    return failures ? 1 : 0;
}
