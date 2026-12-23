// SPDX-License-Identifier: GPL-2.0-or-later
// SPDX-FileCopyrightText: 2026 Ivan Arsic
// Checks the '0' / numpad-0 reset: speed goes back to exactly 1.00x and pitch
// back to 0 semitones, from anywhere on the ladder, and the +/- ladders continue
// from 1.00x afterwards.
#include "decoder.h"
#include "player.h"

#include <cmath>
#include <cstdio>

static int failures = 0;

static void check(const char* what, double got, double want) {
    bool ok = std::fabs(got - want) < 1e-9;
    if (!ok)
        ++failures;
    std::printf("  %-30s got %7.2f want %7.2f %s\n", what, got, want,
                ok ? "OK" : "FAIL");
}

int main(int argc, char** argv) {
    AudioData audio = load_audio(argv[1]);

    // Case 1: fast speed, high pitch.
    {
        Player p(audio, true);
        for (int i = 0; i < 40; ++i) p.bump_speed(kSpeedStep);   // 2.20x
        for (int i = 0; i < 7; ++i) p.bump_pitch(kPitchStep);    // +7 st
        p.bump_pitch(kCentsStep);                                // +7.10 st
        check("before reset speed", p.speed(), 2.20);
        check("before reset pitch", p.pitch(), 7.10);
        p.reset_speed_pitch();
        check("after reset speed", p.speed(), 1.00);
        check("after reset pitch", p.pitch(), 0.00);
        p.bump_speed(kSpeedStep);
        p.bump_pitch(kPitchStep);
        check("ladder resumes at", p.speed(), 1.03);
        check("pitch ladder resumes", p.pitch(), 1.00);
    }

    // Case 2: slow speed, negative pitch, clamped at the bottom.
    {
        Player p(audio, true);
        for (int i = 0; i < 60; ++i) p.bump_speed(-kSpeedStep);  // clamps to 0.25
        for (int i = 0; i < 30; ++i) p.bump_pitch(-kPitchStep);  // clamps to -24
        check("clamped speed", p.speed(), 0.25);
        check("clamped pitch", p.pitch(), -24.00);
        p.reset_speed_pitch();
        check("reset from clamp", p.speed(), 1.00);
        check("reset pitch from clamp", p.pitch(), 0.00);
    }

    // Case 3: reset is idempotent and leaves a balanced ladder intact.
    {
        Player p(audio, true);
        for (int i = 0; i < 9; ++i) p.bump_speed(kSpeedStep);
        for (int i = 0; i < 9; ++i) p.bump_speed(-kSpeedStep);
        check("balanced ladder", p.speed(), 1.00);
        p.reset_speed_pitch();
        p.reset_speed_pitch();
        check("double reset speed", p.speed(), 1.00);
        check("double reset pitch", p.pitch(), 0.00);
    }

    std::printf("%s\n", failures ? "FAILED" : "all OK");
    return failures ? 1 : 0;
}
