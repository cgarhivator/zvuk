// SPDX-License-Identifier: GPL-2.0-or-later
// SPDX-FileCopyrightText: 2026 Ivan Arsic
// Drives Player directly (silent pump, no audio device) to measure how fast
// speed changes and seeks become audible.
//
// No number here is a CPU or underrun measure: the silent pump reads
// current_logical_time(), the position the listener hears, so these are
// response measurements.  What keeping up with a real device costs, and whether
// it underruns, is tests/src/realtime.cpp.
#include "decoder.h"
#include "player.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <thread>

using clk = std::chrono::steady_clock;

static double rate_over(Player& p, double seconds) {
    double t0 = p.current_logical_time();
    auto start = clk::now();
    while (clk::now() - start < std::chrono::milliseconds((int)(seconds * 1000)))
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    double t1 = p.current_logical_time();
    return (t1 - t0) / seconds;
}

// The rate once the stream is settled at the speed that is set: start from a
// known position, give the feeder and the engine time to reach a steady state,
// then measure.  A window that would run off the end of the file is shortened,
// since past the end there is nothing left to play.
static double sustained(Player& p, double seconds) {
    p.seek(0.0);
    std::this_thread::sleep_for(std::chrono::milliseconds(600));
    const double room = 0.8 * p.duration() / std::max(1.0, p.speed());
    return rate_over(p, std::min(seconds, room));
}

int main(int argc, char** argv) {
    AudioData audio = load_audio(argv[1]);
    std::printf("loaded %.2f s @ %d Hz\n", audio.samples.size() / (double)audio.sample_rate,
                audio.sample_rate);

    Player p(audio, /*no_audio=*/true);
    p.toggle_play();

    std::printf("baseline logical rate      : %.3f at %4.2fx (expect ~1.00)\n", sustained(p, 1.0),
                p.speed());

    // --- speed change latency -------------------------------------------
    for (int i = 0; i < 7; ++i) p.bump_speed(kSpeedStep);   // fixed steps -> 1.21
    double target = p.speed();
    std::printf("target speed after 7 x +   : %.3f (expect 1.210)\n", target);

    double prev = p.current_logical_time();
    auto t_bump = clk::now();
    double detect = -1.0, settled = -1.0;
    auto deadline = t_bump + std::chrono::milliseconds(3000);
    while (clk::now() < deadline && settled < 0.0) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
        double now = p.current_logical_time();
        double dt = std::chrono::duration<double>(clk::now() - t_bump).count();
        double inst = (now - prev) / 0.01;
        prev = now;
        if (detect < 0.0 && inst > 1.0 + 0.5 * (target - 1.0))
            detect = dt;
        if (inst > target * 0.97)
            settled = dt;
    }
    std::printf("speed change audible within : %.3f s (half-way), %.3f s (settled)\n",
                detect, settled);
    std::printf("rate once settled          : %.3f at %4.2fx (should match)\n", sustained(p, 1.0),
                p.speed());

    // --- pitch change -----------------------------------------------------
    p.bump_pitch(3.0);
    std::printf("pitch after Ctrl++ x3       : %.2f st\n", p.pitch());
    std::printf("rate still                  : %.3f at %4.2fx\n", sustained(p, 0.5), p.speed());

    // --- slow speed -------------------------------------------------------
    p.reset_speed_pitch();                                 // '0' key
    std::printf("rate back at 1.0            : %.3f at %4.2fx\n", sustained(p, 0.5), p.speed());
    for (int i = 0; i < 17; ++i) p.bump_speed(-kSpeedStep);  // 0.49
    std::printf("target speed                : %.3f\n", p.speed());
    std::printf("rate at the slow end        : %.3f at %4.2fx (should match)\n", sustained(p, 1.0),
                p.speed());

    // --- seek -------------------------------------------------------------
    p.seek(1.0);
    std::printf("logical time right after seek: %.3f\n", p.current_logical_time());
    double after = rate_over(p, 0.4);
    std::printf("time 0.4 s later            : %.3f\n", p.current_logical_time());
    (void)after;

    // --- looping ----------------------------------------------------------
    p.seek(1.0);
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    p.mark_loop_start();
    std::this_thread::sleep_for(std::chrono::milliseconds(400));
    p.mark_loop_end();
    std::printf("loop: %.3f -> %.3f\n", *p.loop_start(), *p.loop_end());
    double lo = *p.loop_start(), hi = *p.loop_end();
    double min_seen = 1e9, max_seen = -1.0;
    for (int i = 0; i < 300; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
        double t = p.current_logical_time();
        min_seen = std::min(min_seen, t);
        max_seen = std::max(max_seen, t);
    }
    std::printf("loop keeps time in [%.3f, %.3f] observed [%.3f, %.3f]\n", lo, hi,
                min_seen, max_seen);
    p.clear_loop();

    // --- high speed throughput check -------------------------------------
    while (p.speed() < 3.9) p.bump_speed(kSpeedStep);
    std::printf("rate at the fast end       : %.3f at %4.2fx (should match)\n", sustained(p, 1.0),
                p.speed());
    return 0;
}
