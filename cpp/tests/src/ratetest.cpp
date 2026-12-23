// SPDX-License-Identifier: GPL-2.0-or-later
// SPDX-FileCopyrightText: 2026 Ivan Arsic
// Sustained logical-rate check across several speeds, with long measurement
// windows so that buffer quantisation cannot skew the result.  Each speed is
// measured over several consecutive windows: the first one still carries the
// transient from the speed change, so the settled windows are the ones that say
// what the sustained rate is.
#include "decoder.h"
#include "player.h"

#include <chrono>
#include <cmath>
#include <cstdio>
#include <thread>
#include <vector>

using clk = std::chrono::steady_clock;

static double rate_over(Player& p, double seconds) {
    double t0 = p.current_logical_time();
    auto start = clk::now();
    while (clk::now() - start < std::chrono::milliseconds((int)(seconds * 1000)))
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    return (p.current_logical_time() - t0) / seconds;
}

int main(int argc, char** argv) {
    AudioData audio = load_audio(argv[1]);
    Player p(audio, /*no_audio=*/true);
    p.toggle_play();

    constexpr int kWindows = 4;
    for (int steps : {-17, 0, 7, 20, 50}) {
        p.reset_speed_pitch();
        for (int i = 0; i < std::abs(steps); ++i)
            p.bump_speed(steps > 0 ? kSpeedStep : -kSpeedStep);
        double want = p.speed();
        std::vector<double> got;
        for (int w = 0; w < kWindows; ++w)
            got.push_back(rate_over(p, 2.0));
        std::printf("speed %5.2f  windows", want);
        for (double g : got)
            std::printf(" %.3f", g);
        std::printf("  settled %.3f  err %+.1f%%\n", got.back(), 100.0 * (got.back() / want - 1.0));
    }
    return 0;
}
