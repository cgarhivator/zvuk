// SPDX-License-Identifier: GPL-2.0-or-later
// SPDX-FileCopyrightText: 2026 Ivan Arsic
// Randomised stress: hammer speed/pitch/seek/loop changes from a "UI" thread
// while the feeder thread is actively stretching, to confirm the Rubber Band
// reconfigure segfault is gone.
#include "decoder.h"
#include "player.h"

#include <chrono>
#include <cstdio>
#include <random>
#include <thread>

int main(int argc, char** argv) {
    AudioData audio = load_audio(argv[1]);
    Player player(audio, /*no_audio=*/true);
    player.toggle_play();   // start playback so the feeder thread is busy

    std::mt19937 rng(12345);
    std::uniform_int_distribution<int> action(0, 9);
    std::uniform_real_distribution<double> jitter(-0.2, 0.2);

    for (int i = 0; i < 4000; ++i) {
        switch (action(rng)) {
            case 0: case 1: player.bump_speed(0.03); break;
            case 2: case 3: player.bump_speed(-0.03); break;
            case 4: case 5: player.bump_pitch(1.0); break;
            case 6: player.bump_pitch(-1.0); break;
            case 7: player.bump_pitch(24.0); break;    // slam to the clamp
            case 8: player.seek((0.1 + jitter(rng)) * player.duration()); break;
            case 9: player.bump_pitch(-24.0); break;   // slam the other clamp
        }
        if (i % 250 == 0)
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }

    // Leave the stretcher at an extreme setting and let it run a moment.
    player.bump_speed(3.0);
    player.bump_pitch(24.0);
    std::this_thread::sleep_for(std::chrono::milliseconds(600));

    std::printf("final speed=%.3f pitch=%+.2f t=%.2f\n",
                player.speed(), player.pitch(), player.current_logical_time());
    std::printf("all good\n");
    return 0;
}
