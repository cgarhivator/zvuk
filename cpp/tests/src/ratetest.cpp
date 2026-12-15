// SPDX-License-Identifier: GPL-2.0-or-later
// SPDX-FileCopyrightText: 2026 Ivan Arsic
// Sustained logical-rate check across several speeds, with long measurement
// windows so that buffer quantisation cannot skew the result.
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
    return (p.current_logical_time() - t0) / seconds;
}

int main(int argc, char** argv) {
    AudioData audio = load_audio(argv[1]);
    Player p(audio, /*no_audio=*/true);
    p.toggle_play();

    for (int steps : {-17, 0, 7, 20, 50}) {
        p.reset_speed_pitch();
        for (int i = 0; i < std::abs(steps); ++i)
            p.bump_speed(steps > 0 ? kSpeedStep : -kSpeedStep);
        double want = p.speed();
        rate_over(p, 0.5);                       // let the transient drain
        double got = rate_over(p, 3.0);
        std::printf("speed %5.2f  sustained rate %.3f  err %+.1f%%\n",
                    want, got, 100.0 * (got / want - 1.0));
    }
    return 0;
}
