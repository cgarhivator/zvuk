// SPDX-License-Identifier: GPL-2.0-or-later
// SPDX-FileCopyrightText: 2026 Ivan Arsic
// Rapid-seek race check.
//
//  A) Seek repeatedly while the feeder is mid-block and confirm playback keeps
//     running at the new position. A stale "input finished" flag used to make
//     consume() think the file had ended while the output queue was still being
//     refilled, which stopped playback right after the seek.
//  B) Loop wrap keeps time inside the loop and never stops.
#include "decoder.h"
#include "player.h"

#include <chrono>
#include <cmath>
#include <cstdio>
#include <random>
#include <thread>

static int failures = 0;

static void expect(bool ok, const char* what, double got, double want) {
    if (!ok)
        ++failures;
    std::printf("%-46s got=%6.2f want=%6.2f %s\n", what, got, want,
                ok ? "OK" : "FAIL");
}

static void nap(double seconds) {
    std::this_thread::sleep_for(
        std::chrono::milliseconds(static_cast<int>(seconds * 1000)));
}

int main(int argc, char** argv) {
    AudioData audio = load_audio(argv[1]);
    Player player(audio, /*no_audio=*/true);
    const double dur = player.duration();

    std::mt19937 rng(20261214);
    std::uniform_real_distribution<double> pick(0.0, dur - 0.3);

    // A) seek -> keep playing at the new position.
    double worst_time = 0.0, worst_play = 1.0;
    int bad = 0;
    for (int i = 0; i < 400; ++i) {
        if (!player.is_playing())
            player.toggle_play();
        double target = (i % 5 == 4) ? 0.0 : pick(rng);
        player.seek(target);
        nap(0.06);
        double t = player.current_logical_time();
        bool time_ok = t >= target - 0.05 && t <= target + 0.30;
        bool playing = player.is_playing();
        if (!time_ok || !playing) {
            ++bad;
            std::printf("  iter %3d target=%.2f t=%.2f playing=%d\n", i, target,
                        t, playing ? 1 : 0);
        }
        worst_time = std::max(worst_time, t - target);
        worst_play = std::min(worst_play, playing ? 1.0 : 0.0);
    }
    expect(bad == 0, "seek while feeding: keeps playing on target", worst_time,
           0.13);
    expect(worst_play == 1.0, "seek while feeding: never stopped", worst_play,
           1.0);

    // B) loop wrap.
    player.seek(1.0);
    player.mark_loop_start();
    player.seek(2.0);
    player.mark_loop_end();
    player.toggle_play();  // resume (seek above left it playing/paused as-is)
    if (!player.is_playing())
        player.toggle_play();
    double lo = 1e9, hi = -1e9;
    for (int i = 0; i < 60; ++i) {
        nap(0.05);
        double t = player.current_logical_time();
        lo = std::min(lo, t);
        hi = std::max(hi, t);
    }
    expect(lo >= 1.0 - 0.05 && hi <= 2.0 + 0.05, "loop stays inside [1,2]", hi,
           2.0);
    expect(player.is_playing(), "loop never stops", player.is_playing() ? 1.0 : 0.0,
           1.0);

    // C) resume straight after the end of the file: this is a seek issued while
    //    the feeder has already fed everything, i.e. exactly the window where a
    //    stale "finished" flag matters.
    player.clear_loop();
    int eof_bad = 0;
    for (int i = 0; i < 60; ++i) {
        player.seek(dur - 0.05);
        if (!player.is_playing())
            player.toggle_play();
        nap(0.30);  // runs into the end and stops
        player.toggle_play();  // replay from the end -> seeks back to 0
        nap(0.06);
        bool playing = player.is_playing();
        double t = player.current_logical_time();
        if (!playing || t > 0.35) {
            ++eof_bad;
            std::printf("  resume %2d t=%.2f playing=%d\n", i, t, playing ? 1 : 0);
        }
    }
    expect(eof_bad == 0, "resume after EOF keeps playing from 0", eof_bad, 0.0);

    std::printf("%s\n", failures ? "FAILURES" : "all good");
    return failures ? 1 : 0;
}
