// SPDX-License-Identifier: GPL-2.0-or-later
// SPDX-FileCopyrightText: 2026 Ivan Arsic
// Confirms the window caption comes from the single kAppName definition.
#include "appinfo.h"
#include "decoder.h"
#include "player.h"
#include "settings.h"
#include "ui.h"

#include <SDL.h>

#include <cstdio>
#include <string>

int main(int argc, char** argv) {
    AudioData audio = load_audio(argv[1]);
    Player player(audio, /*no_audio=*/true);
    // Store for the panel: throwaway path, never attached to the player.
    Settings settings("/tmp/zvuk-titletest-settings.json");
    Ui ui(player, settings, argv[1]);

    // The only window in this process; SDL assigns ids starting at 1.
    SDL_Window* w = SDL_GetWindowFromID(1);
    const char* got = w ? SDL_GetWindowTitle(w) : "";
    std::string want = std::string(kAppName) + " - " + argv[1];

    std::printf("kAppName  : %s\n", kAppName);
    std::printf("caption   : %s\n", got);
    std::printf("expected  : %s\n", want.c_str());
    bool ok = want == got;
    std::printf("%s\n", ok ? "all OK" : "FAILED");
    return ok ? 0 : 1;
}
