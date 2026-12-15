// SPDX-License-Identifier: GPL-2.0-or-later
// SPDX-FileCopyrightText: 2026 Ivan Arsic
// Drives Player directly (silent pump, no audio device) to measure how fast
// speed changes and seeks become audible.
#include "decoder.h"
#include "player.h"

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

int main(int argc, char** argv) {
    AudioData audio = load_audio(argv[1]);
    std::printf("loaded %.2f s @ %d Hz\n", audio.samples.size() / (double)audio.sample_rate,
                audio.sample_rate);

    Player p(audio, /*no_audio=*/true);
    p.toggle_play();

    double base = rate_over(p, 1.0);
    std::printf("baseline logical rate      : %.3f (expect ~1.00)\n", base);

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
    std::printf("sustained rate at 1.407     : %.3f\n", rate_over(p, 1.0));

    // --- pitch change -----------------------------------------------------
    p.bump_pitch(3.0);
    std::printf("pitch after Ctrl++ x3       : %.2f st\n", p.pitch());
    std::printf("rate still                  : %.3f\n", rate_over(p, 0.5));

    // --- slow speed -------------------------------------------------------
    p.reset_speed_pitch();                                 // '0' key
    std::printf("rate back at 1.0            : %.3f\n", rate_over(p, 0.5));
    for (int i = 0; i < 17; ++i) p.bump_speed(-kSpeedStep);  // 0.49
    std::printf("target speed                : %.3f\n", p.speed());
    std::printf("rate at 0.5                 : %.3f\n", rate_over(p, 1.0));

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
    double t0 = p.current_logical_time();
    std::this_thread::sleep_for(std::chrono::milliseconds(1000));
    double advanced = p.current_logical_time() - t0;
    std::printf("rate at %.2f speed          : %.3f (should match)\n", p.speed(), advanced);
    return 0;
}
