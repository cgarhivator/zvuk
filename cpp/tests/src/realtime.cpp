// SPDX-License-Identifier: GPL-2.0-or-later
// SPDX-FileCopyrightText: 2026 Ivan Arsic
// Real-time harness: what a sound card would hear, and what it costs to feed one.
//
//   realtime <fixture.wav>
//
// The Player runs with no sound card and with its own stand-in consumer turned
// off, so this harness is the only thing draining the output queue.  It drains it
// the way src/player.cpp's miniaudio callback does - one 512-frame period at a
// time - and paces those periods on a steady clock the way pump_loop() paces
// them, which is the period length make_device_config() asks the device for.
// Two things follow from that:
//
//   * consume() returning fewer frames than asked for is exactly what a device
//     would hear as a hole in the audio, so the shortfall counts below are the
//     underrun measure;
//   * CPU time measured over such a run is the cost of keeping up with a device,
//     which is the real-time bar the README quotes.
//
// The bars at the end are the README's claims, so a regression here is a
// regression in what the README is allowed to say.
#include "decoder.h"
#include "player.h"
#include "stretcher.h"

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

#if defined(__linux__)
#include <sched.h>
#include <unistd.h>
#endif

using clk = std::chrono::steady_clock;

static double now_us() {
    return std::chrono::duration<double, std::micro>(clk::now().time_since_epoch()).count();
}

static double cpu_ms() {
    timespec ts{};
    clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &ts);
    return ts.tv_sec * 1000.0 + ts.tv_nsec / 1e6;
}

// The conditions a run was measured under.  Every cost figure printed below is a
// property of the machine and of how busy that machine already was, not a constant of
// the engine, so the harness reports them instead of leaving them implied: the README
// quotes a figure together with the conditions it was taken under.
struct Conditions {
    long cpus = 0;            // logical CPUs available to the process
    double load1 = 0.0;       // load average, 1 minute
    double load5 = 0.0;       // ... and 5 minutes
};

static void conditions_here(Conditions& out) {
#if defined(__linux__)
    out.cpus = sysconf(_SC_NPROCESSORS_ONLN);
    std::ifstream in("/proc/loadavg");
    double load15 = 0.0;
    if (!(in >> out.load1 >> out.load5 >> load15))
        out.load1 = out.load5 = 0.0;
#endif
}

// The Player's pump (pump_loop) and the device callback both take one 512-frame
// period; the harness has to use the same one or it measures a different contract.
static constexpr unsigned int kPeriod = 512;
// Wall clock each measured run lasts.  Long enough for the percentages to settle
// to well under a point, short enough for the whole harness to fit one report.
static constexpr double kRunSeconds = 6.0;
// A period whose every sample is below this carries nothing a listener would hear.
static constexpr float kAudible = 1e-4f;

// Bars the README relies on.
static constexpr double kMaxRateError = 0.01;    // sustained rate within 1% of the setting
static constexpr double kMaxCpuPerPlayedSecond = 250.0;  // ms, i.e. under 25% of one core
static constexpr double kMaxSeekGap = 0.15;      // s of silence after a seek at any speed
// A press is heard once the audio already stretched at the old tempo has played out: the
// output queue plus what the engine is holding internally, which is 0.23-0.33 s at 1x and
// above and around 0.65 s coming from 0.5x, where the engine's own lookahead is largest.
static constexpr double kMaxPressOnset = 1.0;    // s until a speed press reaches the device

static int g_failures = 0;

static void bar(bool ok, const char* what) {
    if (!ok) {
        ++g_failures;
        std::printf("  BAR FAILED: %s\n", what);
    }
}

struct Run {
    unsigned long long periods = 0;
    unsigned long long holes = 0;
    unsigned long long missing_frames = 0;
    double wall = 0.0;
    double cpu = 0.0;
    double source_seconds = 0.0;
};

// Paced consumer: fill one device period, sleep until the next one is due.
struct Pump {
    Player* p;
    int sr;
    int channels;
    std::vector<float> buf;

    Pump(Player& player, AudioData& a)
        : p(&player), sr(a.sample_rate), channels(a.channels), buf(kPeriod * a.channels, 0.0f) {}

    // Consume at device pace for 'seconds' of wall clock.  'press' runs before
    // every period, so a run can reproduce a listener working the keys while the
    // pace stays real time.
    Run run_for(double seconds, void (*press)(void*) = nullptr, void* press_arg = nullptr) {
        Run r;
        auto next = clk::now();
        long fed0 = p->fed_frames();
        double cpu0 = cpu_ms();
        auto start = clk::now();
        auto stop = start + std::chrono::milliseconds(static_cast<int>(seconds * 1000));
        while (clk::now() < stop) {
            if (press)
                press(press_arg);
            unsigned int filled = p->consume(buf.data(), kPeriod);
            r.periods += 1;
            if (filled < kPeriod) {
                r.holes += 1;
                r.missing_frames += kPeriod - filled;
            }
            next += std::chrono::microseconds(static_cast<long long>(kPeriod * 1000000LL / sr));
            std::this_thread::sleep_until(next);
        }
        r.wall = std::chrono::duration<double>(clk::now() - start).count();
        r.cpu = cpu_ms() - cpu0;
        r.source_seconds = (p->fed_frames() - fed0) / static_cast<double>(sr);
        return r;
    }
};

static void print_run(const Run& r, int sr, double cpu_bar) {
    std::printf("                   periods %5llu  holes %3llu  silence %5.1f ms  CPU %6.0f ms\n",
                r.periods, r.holes, r.missing_frames * 1000.0 / sr, r.cpu);
    std::printf("                   cost %6.2f ms CPU per played second (%.2f%% of one core)\n",
                r.cpu / r.wall, 100.0 * r.cpu / (r.wall * 1000.0));
    bar(r.holes == 0, "a real-time-paced run underran the device");
    bar(r.cpu / r.wall <= cpu_bar, "CPU per played second over the bar");
}

// The feeder advances its input position by exactly the logical time the listener
// hears (Player::fed_frames), so 'source seconds per wall second' is the sustained
// playback rate: it has to come out at the speed that was set.
static void print_sustained(const Run& r, int sr, double want_speed) {
    double rate = r.source_seconds / r.wall;
    std::printf("  %-20s speed %5.2f  sustained rate %.4f  err %+.2f%%\n", "", want_speed, rate,
                100.0 * (rate / want_speed - 1.0));
    std::printf("                   cost %6.2f ms CPU per source second\n", r.cpu / r.source_seconds);
    print_run(r, sr, kMaxCpuPerPlayedSecond);
    bar(std::fabs(rate / want_speed - 1.0) <= kMaxRateError, "sustained rate off the setting");
}

struct Presses {
    Player* p;
    unsigned long long i = 0;
};

// One press every 16 periods (~0.2 s at 22.05 kHz), alternating direction: what a
// listener doing repeated '+' and '-' presses produces, at real-time pace.
static void press_speed(void* v) {
    Presses* pr = static_cast<Presses*>(v);
    if ((pr->i++ % 16) == 0)
        pr->p->bump_speed((pr->i & 32) ? kSpeedStep : -kSpeedStep);
}
static void press_pitch(void* v) {
    Presses* pr = static_cast<Presses*>(v);
    if ((pr->i++ % 24) == 0)
        pr->p->bump_pitch((pr->i & 48) ? 1.0 : -1.0);
}

// The stretcher on its own, at the same 512-frame contract the feeder uses, with
// no queue and no copying around it.  This is the part of the cost the engine
// itself is responsible for.
static double engine_cpu_per_source_second(const AudioData& a, double speed) {
    const int sr = a.sample_rate, ch = a.channels;
    const long n = static_cast<long>(a.samples.size()) / ch;
    std::vector<std::vector<float>> planar(static_cast<size_t>(ch));
    std::vector<const float*> rows(static_cast<size_t>(ch));
    for (int c = 0; c < ch; ++c) {
        planar[c].resize(static_cast<size_t>(n));
        rows[c] = planar[c].data();
    }
    for (long f = 0; f < n; ++f)
        for (int c = 0; c < ch; ++c)
            planar[c][static_cast<size_t>(f)] = a.samples[static_cast<size_t>(f * ch + c)];

    // The feeder stages the interleaved decode into per-channel buffers and hands
    // Bungee 512-frame chunks; doing the same here keeps the two costs comparable.
    std::vector<std::vector<float>> stage(static_cast<size_t>(ch));
    std::vector<const float*> stage_rows(static_cast<size_t>(ch));
    std::vector<std::vector<float>> outp(static_cast<size_t>(ch));
    std::vector<float*> out_rows(static_cast<size_t>(ch));
    for (int c = 0; c < ch; ++c) {
        stage[c].resize(kPeriod);
        stage_rows[c] = stage[c].data();
        outp[c].resize(kPeriod);
        out_rows[c] = outp[c].data();
    }

    Stretcher st(sr, ch);
    st.set_time_ratio(1.0 / speed);
    st.set_pitch_scale(1.0);

    double cpu0 = cpu_ms();
    long frames_out = 0;
    for (long pos = 0; pos < n;) {
        long end = std::min(pos + static_cast<long>(kPeriod), n);
        unsigned int len = static_cast<unsigned int>(end - pos);
        for (int c = 0; c < ch; ++c)
            for (unsigned int f = 0; f < len; ++f)
                stage[c][f] = planar[c][static_cast<size_t>(pos) + f];
        st.process(stage_rows.data(), len, end >= n);
        int avail;
        while ((avail = st.available()) > 0) {
            unsigned int got = st.retrieve(out_rows.data(),
                                           std::min<unsigned int>(static_cast<unsigned int>(avail), kPeriod));
            if (got == 0)
                break;
            frames_out += got;
        }
        pos = end;
    }
    double cpu = cpu_ms() - cpu0;
    std::printf("  speed %5.2f : %6.2f ms CPU per source second, %6.2f ms per played second "
                "(%.3f%% of real time)\n",
                speed, cpu / (n / static_cast<double>(sr)), cpu / (frames_out / static_cast<double>(sr)),
                100.0 * cpu / (frames_out * 1000.0 / sr));
    bar(cpu / (frames_out * 1000.0 / sr) <= kMaxCpuPerPlayedSecond, "engine alone over the CPU bar");
    return cpu;
}

int main(int argc, char** argv) {
    if (argc < 2) {
        std::printf("usage: realtime <fixture.wav>\n");
        return 2;
    }
    AudioData audio = load_audio(argv[1]);
    const int sr = audio.sample_rate, ch = audio.channels;

    // A sustained run at 4.00x needs 4 source seconds per wall second, and some
    // fixtures are only a few seconds long: repeat the decoded file until there is
    // enough of it.  Repeating keeps real audio (with a real discontinuity at each
    // repeat) instead of substituting a synthetic tone.
    const double target_seconds = 40.0;
    double have = audio.samples.size() / static_cast<double>(ch) / sr;
    int repeats = 1;
    while (have * repeats < target_seconds)
        ++repeats;
    if (repeats > 1) {
        std::vector<float> all;
        all.reserve(audio.samples.size() * repeats);
        for (int i = 0; i < repeats; ++i)
            all.insert(all.end(), audio.samples.begin(), audio.samples.end());
        audio.samples.swap(all);
    }
    const double seconds = audio.samples.size() / static_cast<double>(ch) / sr;
    std::printf("fixture %s: %.1f s of %d Hz %s audio (%d repeat%s of the file), device period "
                "%u frames (%.1f ms)\n",
                argv[1], seconds, sr, ch == 1 ? "mono" : "stereo", repeats,
                repeats > 1 ? "s" : "", kPeriod, 1000.0 * kPeriod / sr);
    std::printf("bars: no underruns, sustained rate within %.0f%% of the setting, under %.0f ms "
                "CPU per played second, a seek audible within %.2f s\n",
                100.0 * kMaxRateError, kMaxCpuPerPlayedSecond, kMaxSeekGap);

    Player player(audio, /*no_audio=*/true, /*internal_pump=*/false);
    Pump pump(player, audio);
    player.toggle_play();
    Conditions start{};
    conditions_here(start);

    // --- sustained runs: CPU and holes --------------------------------------
    std::printf("\nsustained runs, each %.0f s of wall clock paced at %.1f periods/s:\n", kRunSeconds,
                sr / static_cast<double>(kPeriod));
    double unity_cost = 0.0;
    for (double speed : {1.00, 1.01, 2.00, 4.00}) {
        player.reset_speed_pitch();
        if (speed != 1.0)
            player.set_speed(speed);
        player.seek(0.0);
        pump.run_for(1.0);  // fill the queue and the engine, not measured
        Run r = pump.run_for(kRunSeconds);
        std::printf("  %-20s\n", speed == 1.00 ? "unity (raw copy)"
                                               : speed == 1.01 ? "engine, just off unity"
                                                              : "engine");
        print_sustained(r, sr, speed);
        if (speed == 1.00)
            unity_cost = r.cpu / r.wall;
    }

    // --- control presses while keeping real-time pace -----------------------
    // Both press runs start at 1.00x, so they cross the unity seam in both
    // directions: the point where the feeder hands the stream to and from the
    // engine.  The third stays inside the engine at the top of the range.
    std::printf("\nkey presses at real-time pace (%.0f s each; presses every ~0.2-0.3 s):\n",
                kRunSeconds);
    struct PressRun {
        const char* label;
        double speed;
        void (*fn)(void*);
    } press_runs[] = {
        {"speed presses across unity", 1.00, press_speed},
        {"pitch presses across unity", 1.00, press_pitch},
        {"speed presses at 3x", 3.00, press_speed},
    };
    for (auto& pr : press_runs) {
        player.reset_speed_pitch();
        if (pr.speed != 1.0)
            player.set_speed(pr.speed);
        player.seek(0.0);
        pump.run_for(1.0);
        Presses st{&player, 0};
        Run r = pump.run_for(kRunSeconds, pr.fn, &st);
        std::printf("  %-20s speed %5.2f\n", pr.label, player.speed());
        print_run(r, sr, kMaxCpuPerPlayedSecond);
    }

    // --- what a seek costs in audible terms ---------------------------------
    // seek() clears the output queue and the feeder restarts the stream at the new
    // position, so the listener loses at least the remainder of the period they are
    // hearing and nothing more: the first period after that is already the new
    // position, at every speed, because the feeder has the queue room it needs to
    // produce a period immediately.  One period is a longer silence at 22.05 kHz
    // than at 44.1 kHz.
    std::printf("\nseek at device pace (3 seeks each; periods with nothing queued, then\n"
                "periods of silence, then the time until the new position is audible):\n");
    for (double speed : {1.00, 2.00, 4.00}) {
        double worst_gap = 0.0;
        unsigned long long worst_empty = 0, worst_silent = 0;
        for (int trial = 0; trial < 3; ++trial) {
            player.reset_speed_pitch();
            if (speed != 1.0)
                player.set_speed(speed);
            player.seek(seconds * 0.2);
            pump.run_for(1.0);  // settle: queue full, engine warmed at this ratio
            double t0 = now_us();
            player.seek(seconds * (0.45 + 0.15 * trial));
            unsigned long long empty = 0, silent = 0;
            double gap = 0.0;
            auto next = clk::now();
            for (int i = 0; i < 64; ++i) {  // at most 64 periods
                unsigned int filled = player.consume(pump.buf.data(), kPeriod);
                if (filled == 0) {
                    ++empty;
                } else {
                    bool audible = false;
                    for (unsigned int f = 0; f < filled * static_cast<unsigned int>(ch); ++f)
                        if (std::fabs(pump.buf[f]) > kAudible) {
                            audible = true;
                            break;
                        }
                    if (audible) {
                        gap = (now_us() - t0) * 1e-6;
                        break;
                    }
                    ++silent;
                }
                next += std::chrono::microseconds(static_cast<long long>(kPeriod * 1000000LL / sr));
                std::this_thread::sleep_until(next);
            }
            if (gap == 0.0)
                gap = 64.0 * kPeriod / sr;
            worst_gap = std::max(worst_gap, gap);
            worst_empty = std::max(worst_empty, empty);
            worst_silent = std::max(worst_silent, silent);
        }
        std::printf("  speed %5.2f : %llu empty periods, %llu silent periods, audible after "
                    "%6.1f ms\n",
                    speed, worst_empty, worst_silent, worst_gap * 1000.0);
        bar(worst_gap <= kMaxSeekGap, "a seek stayed inaudible past the bar");
    }

    // --- what a tempo press costs in audible terms --------------------------
    // A press flushes nothing: set_speed() only states a new ratio to the engine, so
    // consume() goes on handing out audio the feeder already stretched at the old
    // tempo.  The listener waits for that tail to play out, which is why the wait for
    // a press is the buffer while the wait for a seek is one period.  A period that
    // comes back full carries whole chunks, and every chunk records the speed it was
    // produced at (Chunk::speed_used), so one period's advance of
    // current_logical_time() over its nominal length is the tempo the listener hears
    // in that period: the onset is the first period that no longer carries the old
    // tempo, and the held time the first one at the new.
    std::printf("\nspeed press at device pace (on the way is everything fed but not yet heard,\n"
                "in seconds of listening; onset is the first period carrying the new tempo, then\n"
                "the first period holding it; rate is measured after the change has taken hold):\n");
    const struct {
        double from, to;
    } presses[] = { { 1.00, 1.30 }, { 1.00, 4.00 }, { 1.00, 0.50 }, { 4.00, 1.00 },
                    { 0.50, 1.00 } };
    for (const auto& pr : presses) {
        double from = pr.from, to = pr.to;
        player.reset_speed_pitch();
        if (from != 1.0)
            player.set_speed(from);
        player.seek(0.0);
        pump.run_for(1.0);  // settle: the pipeline is full at the old tempo
        // fed_frames() is where the feeder has read to, current_logical_time() is what the
        // listener has heard: the difference, in seconds of listening at the old tempo, is
        // everything still on its way - the output queue and the engine's own buffering.
        double inflight_ms =
            1000.0 * (player.fed_frames() - player.current_logical_time() * sr) / (sr * from);

        auto t_press = now_us();
        player.set_speed(to);
        double onset = -1.0, held = -1.0, at_held = 0.0;
        long fed_held = 0;
        unsigned long long holes = 0, periods = 0;
        auto next = clk::now();
        const int total = static_cast<int>(3.0 * sr / kPeriod);
        for (int i = 0; i < total; ++i) {
            double lt0 = player.current_logical_time();
            unsigned int filled = player.consume(pump.buf.data(), kPeriod);
            ++periods;
            next += std::chrono::microseconds(static_cast<long long>(kPeriod * 1000000LL / sr));
            std::this_thread::sleep_until(next);
            double t = (now_us() - t_press) * 1e-6;
            if (filled < kPeriod) {  // a short period carries fewer frames, so its
                ++holes;            // tempo reading under-reads: skip it here
                continue;
            }
            double tempo = (player.current_logical_time() - lt0) * sr / static_cast<double>(kPeriod);
            double half = std::min(from, to) + 0.5 * std::fabs(to - from);
            if (onset < 0.0 && (to > from ? tempo >= half : tempo <= half))
                onset = t;
            if (onset >= 0.0 && held < 0.0 && std::fabs(tempo - to) <= 0.03 * to) {
                held = t;
                at_held = tempo;
                fed_held = player.fed_frames();
            }
        }
        // Rate over the stretch of the run that is entirely at the new setting: a rate
        // averaged across the onset would mix two tempos and mean nothing.
        double wall = (now_us() - t_press) * 1e-6 - held;
        double sustained = held >= 0.0 && wall > 0.1 ? (player.fed_frames() - fed_held) / (wall * sr)
                                                     : -1.0;
        std::printf("  %5.2f -> %5.2fx  on the way %6.1f ms  onset %5.3f s  holding %5.3f s  "
                    "tempo %5.2f  rate %6.4f (%+.2f%%)  holes %llu of %llu\n",
                    from, to, inflight_ms, onset, held, at_held, sustained,
                    100.0 * (sustained / to - 1.0), holes, periods);
        bar(onset >= 0.0 && onset <= kMaxPressOnset, "a speed press took too long to reach the device");
        bar(sustained >= 0.0 && std::fabs(sustained / to - 1.0) <= kMaxRateError,
            "rate after a speed press off the setting");
        bar(holes == 0, "a speed press underran the device");
    }

    // --- the engine on its own ----------------------------------------------
    std::printf("\nstretcher alone, same 512-frame contract, no queue or copying around it:\n");
    for (double speed : {1.01, 2.00, 4.00})
        engine_cpu_per_source_second(audio, speed);
    std::printf("  the whole-pipeline figures above are that plus the queue, the planar/interleaved\n"
                "  copies and the raw copy at 1.00x, which costs %.1f ms per played second here\n",
                unity_cost);

    std::printf("\n%s (%.1f s, %d Hz, %d channel(s)): %s\n", argv[1], seconds, sr, ch,
                g_failures ? "REAL-TIME BARS NOT MET" : "all real-time bars met");
    std::printf("CPU is process-wide (feeder thread plus this consumer), measured over runs paced\n"
                "at %.1f periods/s of %u frames.\n",
                sr / static_cast<double>(kPeriod), kPeriod);
    Conditions end{};
    conditions_here(end);
#if defined(__linux__)
    std::printf("measured on %ld logical CPUs: load average %.2f / %.2f when the runs started, %.2f "
                "/ %.2f when they ended, this consumer thread last on CPU %d.\n",
                end.cpus, start.load1, start.load5, end.load1, end.load5, sched_getcpu());
#endif
    return g_failures ? 1 : 0;
}
