// SPDX-License-Identifier: GPL-2.0-or-later
// SPDX-FileCopyrightText: 2026 Ivan Arsic
// Practice mode: how the speed ladder climbs across the repetitions of a looped
// segment, where its cap is, and which actions start it over.
//
// The ladder only moves when the player really wraps a segment, so every case here
// drives one by hand: no audio device, no internal pump, and consume() called in a
// tight loop.  A repetition is counted from the player's own rep number, and each
// one is measured in output samples as well - the rung only counts as reached if the
// stretcher actually ran at it, because a segment of fixed input length comes out
// shorter the faster it is stretched.
#include "decoder.h"
#include "player.h"
#include "settings.h"

#include <chrono>
#include <cmath>
#include <cstdio>
#include <string>
#include <thread>
#include <unistd.h>
#include <vector>

static int failures = 0;

static void expect(const char* what, double got, double want) {
    bool ok = std::fabs(got - want) <= 1e-6;
    if (!ok)
        ++failures;
    std::printf("  %-52s got=%7.4f want=%7.4f %s\n", what, got, want, ok ? "OK" : "FAIL");
}

static void expect_true(const char* what, bool ok) {
    if (!ok)
        ++failures;
    std::printf("  %-52s %s\n", what, ok ? "true OK" : "false FAIL");
}

// Output samples are counted to a coarser tolerance: what matters is that the
// repetitions really got shorter, i.e. the new rung reached the stretcher.
static void expect_shorter(const char* what, long got, long want_min) {
    bool ok = got >= want_min;
    if (!ok)
        ++failures;
    std::printf("  %-52s got=%7ld want>=%7ld %s\n", what, got, want_min, ok ? "OK" : "FAIL");
}

static std::string tmp(const char* name) {
    std::string p = "/tmp/zvuk-practicetest-" + std::to_string(getpid()) + name;
    std::remove(p.c_str());
    std::remove((p + ".tmp").c_str());
    return p;
}

// A segment short enough that several repetitions fit in the test's time budget.
// seek() reports its target as the player's position straight away, which is what
// mark_loop_start()/mark_loop_end() record.
static void make_segment(Player& p, double lo, double hi) {
    p.seek(lo);
    p.mark_loop_start();
    p.seek(hi);
    p.mark_loop_end();
    p.seek(lo);  // start the run at the in point, so rep 1 is a full pass
}

// Park the speed on an exact multiple of 5% with the same '+'/'-' presses the UI
// makes, so the base of every ladder below is a number the UI can actually reach.
static void set_speed(Player& p, double want) {
    int guard = 0;
    while (std::fabs(p.speed() - want) > 1e-6 && guard++ < 200)
        p.bump_speed(want > p.speed() ? 0.05 : -0.05);
}

struct Run {
    std::vector<double> speed;     // speed[k] is the speed rep k+1 played at
    std::vector<long> out_samples;  // output samples each repetition took
};

// Pump playback until 'reps' repetitions have been counted, recording the speed of
// every rep.  One consume() call delivers at most kPump samples, far less than a
// whole segment, so a call can wrap at most one repetition and no rung is missed.
static constexpr unsigned int kPump = 1024;

static bool run_reps(Player& p, int reps, Run& run) {
    run.speed.clear();
    run.out_samples.clear();

    int rep = p.practice_rep();
    run.speed.push_back(p.speed());
    run.out_samples.push_back(0);

    long samples = 0;
    int starved = 0;
    auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(60);
    while (p.practice_rep() < reps) {
        std::vector<float> buf(kPump);
        unsigned int got = p.consume(buf.data(), kPump);
        if (got == 0) {
            if (!p.is_playing() || std::chrono::steady_clock::now() > deadline ||
                ++starved > 20000) {
                std::printf("   (starved after %d reps)\n", rep);
                ++failures;
                return false;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
            continue;
        }
        starved = 0;
        samples += static_cast<long>(got);

        int now = p.practice_rep();
        if (now != rep) {
            if (now != rep + 1) {
                std::printf("   (%d reps counted in one step)\n", now - rep);
                ++failures;
                return false;
            }
            run.out_samples.back() = samples;
            samples = 0;
            run.speed.push_back(p.speed());
            run.out_samples.push_back(0);
            rep = now;
        }
    }
    run.out_samples.back() = samples;  // the last rep is only partly pumped
    return true;
}

// The ladder itself: one rung per repetition, each rung the practice step higher.
static void test_ladder(Player& p) {
    std::printf("ladder: practice step 1%%, cap 100%%\n");
    make_segment(p, 0.0, 0.25);
    set_speed(p, 0.50);
    p.set_practice(true, 1, 100);
    expect_true("practice mode is on", p.practice_mode());
    expect("rep 1 at the start", p.practice_rep(), 1.0);
    expect("rep 1 plays the chosen speed", p.speed(), 0.50);

    Run run;
    if (!run_reps(p, 6, run))
        return;
    for (int i = 0; i < 6; ++i) {
        char name[64];
        std::snprintf(name, sizeof name, "rep %d plays %d%%", i + 1, 50 + i);
        expect(name, run.speed[static_cast<size_t>(i)], 0.50 + 0.01 * i);
    }
    // The chosen speed is untouched by the ramp, and so is the one the settings file
    // would be given.
    expect("the chosen speed stays 50%", p.manual_speed(), 0.50);
    expect("the run ends on rep 6", p.practice_rep(), 6.0);

    // Reps 2..6 are the same 0.25 s of input stretched ever faster: each one has to
    // come out shorter than the one before it, which only happens if the rung reached
    // the stretcher.  Rep 1 is left out because the engine's startup delay lands in it.
    long shrink = 0;
    bool monotonic = true;
    for (size_t i = 2; i < run.out_samples.size(); ++i) {
        if (run.out_samples[i] >= run.out_samples[i - 1])
            monotonic = false;
        shrink += run.out_samples[i - 1] - run.out_samples[i];
    }
    expect_true("every repetition came out shorter", monotonic);
    // 50% -> 55% of the same segment is a fifth less output; half of that is plenty
    // of margin over the chunk boundaries the counting is quantised to.
    expect_shorter("reps 2..6 gave up samples", shrink, 1000);
}

// The cap, and a base already above it.
static void test_cap(Player& p) {
    std::printf("cap: practice step 10%%, cap 65%%\n");
    make_segment(p, 0.0, 0.25);
    set_speed(p, 0.50);
    p.set_practice(true, 10, 65);

    Run run;
    if (!run_reps(p, 5, run))
        return;
    const double want[5] = {0.50, 0.60, 0.65, 0.65, 0.65};
    for (int i = 0; i < 5; ++i) {
        char name[64];
        std::snprintf(name, sizeof name, "rep %d holds at the cap", i + 1);
        expect(name, run.speed[static_cast<size_t>(i)], want[i]);
    }

    // A chosen speed already above the cap is left alone: the cap limits what
    // practice mode adds, it does not undo what the user set by hand.
    std::printf("cap below the chosen speed\n");
    make_segment(p, 0.0, 0.25);
    p.set_practice(false, 10, 100);
    set_speed(p, 0.90);
    p.set_practice(true, 10, 60);
    Run held;
    if (!run_reps(p, 3, held))
        return;
    for (int i = 0; i < 3; ++i) {
        char name[64];
        std::snprintf(name, sizeof name, "rep %d stays at the chosen 90%%", i + 1);
        expect(name, held.speed[static_cast<size_t>(i)], 0.90);
    }
}

// Which actions start the ladder over, and which ones leave it climbing.
static void test_resets(Player& p) {
    std::printf("resets\n");
    make_segment(p, 0.0, 0.25);
    p.set_practice(false, 5, 100);
    set_speed(p, 0.50);
    p.set_practice(true, 5, 100);

    Run run;
    if (!run_reps(p, 3, run))
        return;
    expect("rep 3 has climbed to 60%", p.speed(), 0.60);

    // A waveform click or 'r' is not a new run: the ladder keeps its rung.
    p.seek(0.10);
    expect("a seek keeps the rung", p.speed(), 0.60);
    expect("a seek keeps the rep count", p.practice_rep(), 3.0);
    p.reset_position();
    expect("'r' keeps the rung", p.speed(), 0.60);
    expect("'r' keeps the rep count", p.practice_rep(), 3.0);

    // '+' is the user choosing a speed again: the run restarts anchored there.
    p.bump_speed(0.05);
    expect("a hand press restarts the run", p.practice_rep(), 1.0);
    expect("a hand press anchors at 65%", p.speed(), 0.65);
    expect("the new base is 65%", p.manual_speed(), 0.65);

    // A new out point is the same chosen speed counting another segment.
    Run next;
    if (!run_reps(p, 2, next))
        return;
    expect("rep 2 of the new run", p.practice_rep(), 2.0);
    expect("rep 2 climbs to 70%", p.speed(), 0.70);
    p.seek(0.20);
    p.mark_loop_end();  // a shorter segment
    expect("a new out point rewinds the rep count", p.practice_rep(), 1.0);
    expect("a new out point rewinds to the chosen speed", p.speed(), 0.65);

    // Switching practice mode off hands back the speed the user chose; switching it
    // on again starts a fresh run from wherever the player now is.
    p.set_practice(false, 5, 100);
    expect_true("practice mode is off", !p.practice_mode());
    expect("off plays the chosen speed again", p.speed(), 0.65);
    expect("off reports no run", p.practice_rep(), 0.0);
    p.set_practice(true, 5, 100);
    expect("back on starts at rep 1", p.practice_rep(), 1.0);
    expect("back on anchors at the current speed", p.speed(), 0.65);

    Run again;
    if (!run_reps(p, 2, again))
        return;
    expect("the fresh run climbs from there", p.speed(), 0.70);

    // Clearing the loop stops the ladder: with no repetitions there is nothing to ramp.
    p.clear_loop();
    p.set_practice(false, 5, 100);
}

// Practice mode never writes a speed to the settings file, even with "save speed" on.
static void test_settings(Player& p, Settings& settings, const std::string& path,
                          const std::string& key) {
    std::printf("settings file stays at the chosen speed\n");
    settings.set_save_speed(true);
    p.attach_settings(&settings, key);

    make_segment(p, 0.0, 0.25);
    set_speed(p, 0.50);
    p.set_practice(true, 10, 100);

    Run run;
    if (!run_reps(p, 4, run))
        return;
    expect("the run climbed to 80%", p.speed(), 0.80);
    expect("the ladder never became the chosen speed", p.manual_speed(), 0.50);

    Settings::Entry e;
    bool found = settings.find(key, e);
    expect_true("the file holds a speed", found);
    expect("the file holds the chosen speed", found ? e.speed : 0.0, 0.50);

    // A fresh read of the same file: the ladder is not what got written to it.
    // Settings loads only when asked to, so this one has to say so.
    Settings reloaded(path);
    reloaded.load();
    reloaded.set_save_speed(true);
    p.attach_settings(&reloaded, key);
    expect_true("a fresh load still holds it", reloaded.find(key, e));
    expect("and still the chosen one", e.speed, 0.50);

    p.set_practice(false, 10, 100);
    p.clear_loop();
    // Hand the player back to the store that outlives it before this local one goes.
    p.attach_settings(&settings, key);
}

int main(int argc, char** argv) {
    AudioData audio = load_audio(argv[1]);
    // The store comes before the player: attach_settings() hands the player a pointer
    // to it, and only the player's destructor joins its threads, so the store has to
    // outlive the player.
    const std::string path = tmp("-store.json");
    Settings settings(path);
    Player p(audio, /*no_audio=*/true, /*internal_pump=*/false);
    p.toggle_play();
    std::printf("Practice mode  %d Hz  %ld frames\n", p.sample_rate(), p.total_frames());

    test_ladder(p);
    test_cap(p);
    test_resets(p);
    test_settings(p, settings, path, Settings::key_for(argv[1]));

    std::printf("%s\n", failures ? "PRACTICE TESTS FAILED" : "practice tests ok");
    std::remove(path.c_str());
    std::remove((path + ".tmp").c_str());
    return failures ? 1 : 0;
}
