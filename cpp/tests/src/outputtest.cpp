// SPDX-License-Identifier: GPL-2.0-or-later
// SPDX-FileCopyrightText: 2026 Ivan Arsic
// The sound card handover that keeps a metronome click and a song apart
// (Player::pause_output / resume_output, src/player.h).  A metronome has its own
// clock and its own output, so what the handover has to guarantee is the song's
// side of it: giving up the card stops the file from sounding without moving the
// position the listener was at, and nothing about a metronome run can start the
// file or leave it running underneath the click.  Taking the card back makes the
// file able to sound again from that same position, but it never makes it sound by
// itself -- starting a run stays the listener's decision.  A player with no output
// to hand over has nothing to give up, so there the handover only silences the file
// and leaves the silent stand-in consumer (Player's internal pump) in place to pace
// whatever run the listener starts afterwards.
//
// Nothing here plays out loud, which is what keeps this suite off the machine's
// sound card the way the rest of it stays off it (--no-audio, SDL_AUDIODRIVER=dummy):
// the one player that is given an output device is one that is never started, so
// its callback has nothing to play; every sample that is checked is read out of
// consume() by the harness itself into a buffer it throws away; and the metronome is
// pumped through render() with no device of its own.
//
//   t_output <file>
#include "decoder.h"
#include "metronome.h"
#include "player.h"

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <string>
#include <thread>
#include <vector>

namespace {

int failures = 0;

void fail(const std::string& what) {
    std::printf("  FAIL %s\n", what.c_str());
    ++failures;
}

void ok(const std::string& what) { std::printf("  OK  %s\n", what.c_str()); }

void note(const std::string& what) { std::printf("  --  %s\n", what.c_str()); }

const unsigned int kFrames = 512;  // what one output callback asks for

using Block = std::vector<float>;

Block block_for(const Player& p) {
    return Block(kFrames * static_cast<size_t>(p.channels()), 0.0f);
}

// Ask 'p' for 'calls' blocks and put the answers end to end, the way a sound card
// reads consume().  Where an output is answering as well, the output queue is what
// both of them read from at once, so a check that audio is in it has to look after
// the feeder has had its turn (sleep first) rather than straight after a drain of
// our own.  A check for silence needs no such care: the gate answers with exact
// zeros whoever is asking.
Block read_back(Player& p, unsigned int calls) {
    const size_t channels = static_cast<size_t>(p.channels());
    Block out(static_cast<size_t>(calls) * kFrames * channels, 0.0f);
    for (unsigned int i = 0; i < calls; ++i)
        p.consume(out.data() + static_cast<size_t>(i) * kFrames * channels, kFrames);
    return out;
}

// Is there a sample in the block that could be audio?  A stopped player and a
// handed-over one both answer with exact zeros, so this says which state a block
// came from only together with is_playing() and output_paused().
bool audible(const Block& b) {
    for (float v : b)
        if (v != 0.0f)
            return true;
    return false;
}

void sleep_ms(int ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); }

// How many samples in 'b' are loud enough for a sound card to move, and how loud
// the loudest one is.  Enough to tell a run of clicks from silence here; the click's
// shape itself is measured in tests/src/metronometest.cpp.
unsigned long loud_samples(const Block& b, float threshold) {
    unsigned long n = 0;
    for (float v : b)
        if (std::fabs(v) > threshold)
            ++n;
    return n;
}

float loudest(const Block& b) {
    float peak = 0.0f;
    for (float v : b)
        if (std::fabs(v) > peak)
            peak = std::fabs(v);
    return peak;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        std::printf("usage: %s <audio file>\n", argv[0]);
        return 2;
    }
    AudioData audio = load_audio(argv[1]);

    // 1. A player holding an output device, with a consumer live inside consume()
    //    the way a sound card's callback is: handing the card over and taking it
    //    back repeatedly, while another thread is reading the player at the same
    //    time the device is closed and opened again.  Closing a device joins its
    //    callback thread, and that thread's callback is consume(), which takes the
    //    player's lock, so this is the arrangement that would deadlock if the gate
    //    were guarded by that lock.  A harness that hangs here fails here.
    //
    //    The player is never started, so the card has nothing to play: the whole
    //    section is about which side holds the card and about a position that must
    //    not move, and it makes no sound.
    {
        Player p(audio, /*no_audio=*/false, /*internal_pump=*/false);
        if (!p.output_device_open()) {
            note("no output device on this machine: the card round trip is not exercised");
        } else {
            p.seek(audio.samples.size() ? p.duration() / 3.0 : 0.0);
            const double held = p.current_logical_time();

            std::atomic<bool> done{false};
            std::atomic<unsigned long> reads{0};
            std::thread consumer([&p, &done, &reads] {
                Block block = block_for(p);
                while (!done.load(std::memory_order_relaxed)) {
                    p.consume(block.data(), kFrames);
                    reads.fetch_add(1, std::memory_order_relaxed);
                    sleep_ms(1);
                }
            });
            sleep_ms(100);

            bool flipped = true;
            for (int i = 0; i < 20; ++i) {
                p.pause_output();
                if (!p.output_paused() || p.output_device_open()) {
                    flipped = false;
                    break;
                }
                sleep_ms(5);
                p.resume_output();
                if (p.output_paused() || !p.output_device_open()) {
                    flipped = false;
                    break;
                }
                sleep_ms(5);
            }
            if (!flipped)
                fail("the card did not go and come back while another thread was consuming");

            p.pause_output();
            if (audible(read_back(p, 8)))
                fail("a handed-over player handed back file audio");
            if (p.current_logical_time() != held)
                fail("the position moved to " + std::to_string(p.current_logical_time()) +
                     " s while handed over");
            p.resume_output();

            done.store(true);
            consumer.join();
            if (reads.load() == 0)
                fail("nothing ever read consume() while the card was handed back and forth");
            if (p.current_logical_time() != held)
                fail("consuming while handed over moved the position");
            if (p.is_playing())
                fail("handing the card back and forth started a file nobody asked to play");
            if (audible(read_back(p, 4)))
                fail("a player nobody started handed back file audio");
            if (!p.output_device_open() || p.output_paused())
                fail("the player did not end holding its own output again");
            ok("the card goes and comes back under a live consumer, position held");
        }
    }

    // 2. The player the application runs a file on when no card answers: the silent
    //    stand-in consumer paces it, which is what a machine with no output runs on.
    //    The sequence is the one the UI does: start the file, hand the card over for
    //    a click, take it back, and let the listener start the file again.
    {
        Player p(audio, /*no_audio=*/true, /*internal_pump=*/true);
        if (p.output_device_open())
            fail("a player asked to have no output opened one anyway");

        p.toggle_play();
        sleep_ms(200);
        if (p.current_logical_time() <= 0.0)
            fail("the stand-in consumer did not pace the run");
        if (!audible(read_back(p, 4)))
            fail("a running player handed back no audio before the handover");

        // START in the tools panel: stop sounding, then give the card up.  The
        // position is written down *after* the handover is in effect, because that is
        // the first moment it is known to be held: consume() answers the gate before it
        // takes any lock, so a consumer that was already inside a block has no way to
        // add to it once the gate is shut, and 'held' is not a race with one.
        p.pause();
        p.pause_output();
        const double held = p.current_logical_time();
        if (held <= 0.0)
            fail("a run that had been playing for 200 ms was held at " + std::to_string(held) + " s");
        if (p.is_playing())
            fail("handing the card over left the file playing");
        if (!p.output_paused())
            fail("handing the card over did not report it");
        sleep_ms(400);  // several consumer periods, with the consumer still running
        if (p.current_logical_time() != held)
            fail("the consumer moved the position to " +
                 std::to_string(p.current_logical_time()) + " s while handed over");
        if (audible(read_back(p, 8)))
            fail("a handed-over player handed back file audio while the click ran");
        p.pause_output();  // asked again while already handed over
        if (p.current_logical_time() != held)
            fail("a second handover let the consumer move the position");

        // Space: the click stops and the card comes back.  There was no card to take
        // back, so all this may do is open the gate again -- and it may not decide to
        // start the file on the listener's behalf.
        p.resume_output();
        if (p.output_device_open())
            fail("taking the card back opened a device on a player asked to have none");
        if (p.output_paused())
            fail("taking the card back left a player nobody stopped from sounding");
        if (p.is_playing())
            fail("taking the card back started a file nobody asked to play");
        if (p.current_logical_time() != held)
            fail("taking the card back moved the position off " + std::to_string(held) + " s");
        if (audible(read_back(p, 4)))
            fail("taking the card back started playing");
        p.resume_output();  // nothing left to take back
        if (p.current_logical_time() != held)
            fail("retrying the take-back moved the position or started a second consumer");

        // The listener starts the file again: the stand-in consumer has to still be
        // there to pace it, and samples have to reach consume() again.
        // current_logical_time() counts frames that were actually filled into an
        // output block, so a position that advances *is* audio coming out of the
        // player: a take-back that silently lost its consumer, or left the gate shut,
        // would leave this frozen at 'held'.
        p.toggle_play();
        sleep_ms(200);
        if (p.current_logical_time() <= held)
            fail("the run did not carry on after the handover, held at " +
                 std::to_string(held) + " s");
        if (p.current_logical_time() > held + 2.0)
            fail("the run jumped ahead instead of carrying on from " +
                 std::to_string(held) + " s");
        p.pause();
        ok("with no card to hand over: silent under the click, held, and running again after");
    }

    // 3. Both calls with nothing running and no output at all: harmless, repeatable,
    //    and a player that was never asked for a device never gets one.
    {
        Player p(audio, /*no_audio=*/true, /*internal_pump=*/false);
        const double at = p.current_logical_time();
        if (p.output_device_open() || p.output_paused() || p.is_playing())
            fail("a player with nothing running reported itself handed over or playing");
        for (int i = 0; i < 5; ++i) {
            p.pause_output();
            if (!p.output_paused())
                fail("handing the card over on an idle player did not report it");
            if (p.is_playing())
                fail("handing the card over started a file");
            if (audible(read_back(p, 2)))
                fail("an idle handed-over player handed back file audio");
            p.resume_output();
            if (p.output_paused())
                fail("taking the card back left an idle player silent");
            if (p.is_playing())
                fail("taking the card back started a file");
            if (audible(read_back(p, 2)))
                fail("an idle player handed back file audio");
            if (p.current_logical_time() != at)
                fail("handing an idle player back and forth moved the position");
        }
        if (p.output_device_open())
            fail("a player asked to have no output opened one");
        ok("both calls are harmless with nothing running, and repeated");
    }

    // 4. A click running beside a handed-over song.  The metronome is pumped through
    //    render() with no device of its own, so this measures the two paths being
    //    independent objects rather than one player doing both: the click sounds
    //    while the song answers with exact zeros, and stopping the click leaves the
    //    song exactly where it was, still stopped.
    {
        Player p(audio, /*no_audio=*/true, /*internal_pump=*/true);
        Metronome metro(audio.sample_rate, /*no_audio=*/true);
        if (metro.running())
            fail("a metronome nobody started reported itself running");

        p.toggle_play();
        sleep_ms(150);
        p.pause();
        p.pause_output();
        const double held = p.current_logical_time();

        metro.set_bpm(240);
        metro.set_beats(3);
        if (!metro.start())
            fail("the metronome would not start beside a handed-over player");
        if (metro.bpm() != 240 || metro.beats() != 3)
            fail("the metronome ignored the tempo or meter it was given");

        const int seconds = 3;
        const unsigned long frames = static_cast<unsigned long>(audio.sample_rate) * seconds;
        Block out(kFrames * static_cast<size_t>(kMetroChannels), 0.0f);
        unsigned long pumped = 0;
        unsigned long heard = 0;
        float click_peak = 0.0f;
        while (pumped < frames) {
            metro.render(out.data(), kFrames);
            heard += loud_samples(out, 0.05f);
            if (loudest(out) > click_peak)
                click_peak = loudest(out);
            pumped += kFrames;
        }
        // 240 BPM is four beats a second, so 3 s is 12 of them, each one a click of
        // about 1235 samples in each channel (tests/src/metronometest.cpp).
        if (metro.clicks() < 11 || metro.clicks() > 13 || heard < 12000 || click_peak < 0.4f)
            fail("the metronome produced " + std::to_string(metro.clicks()) + " clicks, " +
                 std::to_string(heard) + " loud samples and a peak of " +
                 std::to_string(click_peak) + " in 3 s instead of 12 beats of click");
        if (p.is_playing())
            fail("starting the metronome started the file");
        if (p.current_logical_time() != held)
            fail("the metronome moved the song to " + std::to_string(p.current_logical_time()) +
                 " s while it ran");
        if (audible(read_back(p, 8)))
            fail("the song handed back file audio while the click ran");

        metro.stop();
        if (metro.running())
            fail("the metronome stayed running after stop()");
        if (p.is_playing())
            fail("stopping the metronome started the file");
        if (p.current_logical_time() != held)
            fail("stopping the metronome moved the song");
        p.resume_output();
        if (p.is_playing())
            fail("taking the card back after the click started the file");
        p.toggle_play();
        sleep_ms(150);
        if (p.current_logical_time() <= held)
            fail("the song did not carry on after the click");
        p.pause();
        ok("a click and a song stay apart: the click runs, the song holds and then runs on");
    }

    std::printf("output handover test: %s\n",
                failures ? "FAILED" : "all checks passed");
    return failures ? 1 : 0;
}
