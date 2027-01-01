// SPDX-License-Identifier: GPL-2.0-or-later
// SPDX-FileCopyrightText: 2026 Ivan Arsic
// Checks the '0' / numpad-0 reset: speed goes back to exactly 1.00x, pitch back to
// 0 semitones, from anywhere on the ladder, and the +/- ladders continue from
// 1.00x afterwards.  '0' alone is the speed and leaves the pitch where it was;
// Ctrl+'0' is the one that clears both.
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

    // Case 4: '0' is the speed alone - the pitch keeps whatever it was set to,
    // including a fine (10 cent) offset, and its ladder carries on from there.
    {
        Player p(audio, true);
        for (int i = 0; i < 40; ++i) p.bump_speed(kSpeedStep);   // 2.20x
        for (int i = 0; i < 3; ++i) p.bump_pitch(kPitchStep);    // +3 st
        p.bump_pitch(kCentsStep);                                // +3.10 st
        p.reset_speed();
        check("speed reset speed", p.speed(), 1.00);
        check("speed reset keeps pitch", p.pitch(), 3.10);
        p.bump_pitch(-kPitchStep);
        check("  its ladder goes on", p.pitch(), 2.10);
        p.reset_pitch();
        check("pitch reset keeps speed", p.speed(), 1.00);
        check("pitch reset pitch", p.pitch(), 0.00);
    }

    // Case 5: the pitch is reset from its clamp without moving the speed, and
    // both together are the same as the two apart.
    {
        Player p(audio, true);
        for (int i = 0; i < 120; ++i) p.bump_speed(kSpeedStep);  // clamps to 4.00
        for (int i = 0; i < 30; ++i) p.bump_pitch(-kPitchStep);  // clamped at -24
        p.reset_pitch();
        check("pitch reset from clamp", p.pitch(), 0.00);
        check("  with the speed still clamped high", p.speed(), 4.00);
        p.reset_speed_pitch();
        check("both after that", p.speed(), 1.00);
        check("  and the pitch", p.pitch(), 0.00);
    }

    std::printf("%s\n", failures ? "FAILED" : "all OK");
    return failures ? 1 : 0;
}
