// SPDX-License-Identifier: GPL-2.0-or-later
// SPDX-FileCopyrightText: 2026 Ivan Arsic
// Checks the fixed speed ladder: '+' walks 1.00, 1.03, 1.06 ... 4.00 and '-'
// walks 1.00, 0.97, 0.94 ... 0.25 (3 percentage points of 1.00x per press),
// with no floating point drift, correct clamping, and pitch controls untouched.
#include "decoder.h"
#include "player.h"

#include <cmath>
#include <cstdio>
#include <vector>

static int failures = 0;

static void check(const char* what, double got, double want) {
    bool ok = std::fabs(got - want) < 1e-9;
    if (!ok)
        ++failures;
    std::printf("  %-22s got %6.2f want %6.2f %s\n", what, got, want,
                ok ? "OK" : "FAIL");
}

// Land exactly on a grid value by pressing +/- until we reach it.
static void drive_to(Player& p, double target) {
    for (int guard = 0; guard < 400; ++guard) {
        if (std::fabs(p.speed() - target) < 1e-9)
            return;
        p.bump_speed(p.speed() < target ? kSpeedStep : -kSpeedStep);
    }
    std::printf("  could not reach %.2f\n", target);
    ++failures;
}

int main(int argc, char** argv) {
    AudioData audio = load_audio(argv[1]);
    Player player(audio, /*no_audio=*/true);

    std::printf("up from 1.00x:\n");
    std::vector<double> up;
    for (int i = 0; i <= 101; ++i) {
        up.push_back(player.speed());
        player.bump_speed(kSpeedStep);
    }
    for (int i = 0; i < 10; ++i) {
        char tag[32];
        std::snprintf(tag, sizeof(tag), "press %d", i);
        check(tag, up[i], 1.0 + 0.03 * i);
    }
    check("press 100", up[100], 4.0);
    check("clamp at 4.00", player.speed(), 4.0);
    player.bump_speed(kSpeedStep);
    check("extra press", player.speed(), 4.0);

    std::printf("down from 4.00x:\n");
    std::vector<double> down;
    for (int i = 0; i < 130; ++i) {
        down.push_back(player.speed());
        player.bump_speed(-kSpeedStep);
    }
    for (int i = 0; i < 6; ++i) {
        char tag[32];
        std::snprintf(tag, sizeof(tag), "press %d", i);
        check(tag, down[i], 4.0 - 0.03 * i);
    }
    check("back through 1.00", down[100], 1.0);
    check("clamp at 0.25", player.speed(), kSpeedMin);

    std::printf("down from 1.00x:\n");
    drive_to(player, 1.0);
    std::vector<double> d2;
    for (int i = 0; i < 30; ++i) {
        d2.push_back(player.speed());
        player.bump_speed(-kSpeedStep);
    }
    for (int i = 0; i < 6; ++i) {
        char tag[32];
        std::snprintf(tag, sizeof(tag), "press %d", i);
        check(tag, d2[i], 1.0 - 0.03 * i);
    }
    check("press 25", d2[25], 0.25);
    check("stays at 0.25", d2[29], kSpeedMin);

    std::printf("every press moves exactly 0.03, wherever we are:\n");
    for (double target : {0.31, 1.54, 2.83}) {
        drive_to(player, target);
        double before = player.speed();
        player.bump_speed(kSpeedStep);
        double after = player.speed();
        std::printf("  %6.2f -> %6.2f (delta %.4f)\n", before, after, after - before);
        check("delta", after - before, 0.03);
    }

    std::printf("pitch controls unchanged:\n");
    for (int i = 0; i < 3; ++i)
        player.bump_pitch(kPitchStep);
    check("3 x Ctrl+plus", player.pitch(), 3.0);
    for (int i = 0; i < 2; ++i)
        player.bump_pitch(-kPitchStep);
    check("2 x Ctrl+minus", player.pitch(), 1.0);
    player.bump_pitch(kCentsStep);
    check("1 x Ctrl+Shift", player.pitch(), 1.1);
    for (int i = 0; i < 30; ++i)
        player.bump_pitch(kPitchStep);
    check("clamp at +24 st", player.pitch(), kPitchMax);

    std::printf("%s\n", failures ? "FAILURES" : "all good");
    return failures ? 1 : 0;
}
