#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# SPDX-FileCopyrightText: 2026 Ivan Arsic
# Headless test suite for the C++ Zvuk player.
#
#   sh tests/run.sh           build cpp/ and run every pass/fail harness
#   sh tests/run.sh --all     also the timing harnesses: speed-change latency,
#                             sustained rate, and the real-time bars (device-paced
#                             CPU and underruns)
#   sh tests/run.sh --asan    also stress, seekrace, the settings store and the
#                             tempo detector, built with AddressSanitizer
#
# Every harness links the objects cmake produced in cpp/build, so it always
# tests the current sources.  See tests/README.md for what each one checks.
set -e

TESTS=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
CPP=$(dirname "$TESTS")
cd "$TESTS"
BIN=$TESTS/bin
TMP=$TESTS/tmp
DATA=$TESTS/data
mkdir -p "$BIN" "$TMP"

export SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy
JOBS=$(nproc 2>/dev/null || echo 4)

ALL=0
ASAN=0
for a in "$@"; do
    case "$a" in
        --all) ALL=1 ;;
        --asan) ASAN=1 ;;
        *) echo "usage: $0 [--all] [--asan]" >&2; exit 2 ;;
    esac
done

# --- build the application objects the harnesses link against -----------------
# Configure through cpp/build.sh so the dependency prefix is resolved the same
# way everywhere (cpp/deps.sh: environment, cpp/deps.txt, existing cache).
[ -f "$CPP/build/CMakeCache.txt" ] || sh "$CPP/build.sh"
cmake --build "$CPP/build" -j"$JOBS" >/dev/null

# Compile/link flags for the objects built by hand, matching how cmake was
# configured (tests/flags.sh).
. "$TESTS/flags.sh"

DIR=$(ls -d "$CPP/build/CMakeFiles/"*".dir" | head -1)
O=$DIR/src
CORE="$O/decoder.cpp.o $O/waveform.cpp.o $O/stretcher.cpp.o $O/player.cpp.o $O/metronome.cpp.o $O/tempo.cpp.o $O/settings.cpp.o $O/filepicker.cpp.o $O/appicon.cpp.o $O/vendor_impl.cpp.o"
UIO="$O/ui.cpp.o"
SDL="-lSDL2 -lSDL2_ttf"

link() { # link <harness source> <objects> <extra libs> <binary name>
    eval g++ -O2 -std=gnu++20 "'$TESTS'/src/$1.cpp" $2 $INC $LIBS $3 -o "'$BIN'/$4"
}

STATUS=0
run() { # run <label> <binary> <data file> <runs>
    label=$1
    b=$2
    f=$3
    n=${4:-3}
    ok=0
    i=1
    while [ "$i" -le "$n" ]; do
        if timeout 300 "$BIN/$b" "$DATA/$f" > "$TMP/$label.$i.log" 2>&1; then
            ok=$((ok + 1))
        fi
        i=$((i + 1))
    done
    if [ "$ok" = "$n" ]; then
        printf '%-16s %d/%d clean\n' "$label" "$ok" "$n"
    else
        printf '%-16s %d/%d FAIL  (tests/tmp/%s.*.log)\n' "$label" "$ok" "$n" "$label"
        STATUS=1
    fi
}

# Prints the whole log.  A harness without a verdict (latency, rate) only reports;
# a harness with pass/fail bars in it (realtime) exits non-zero, which is what
# makes it a verdict here.
report() { # report <label> <binary> <data file>
    label=$1
    b=$2
    f=$3
    if timeout 300 "$BIN/$b" "$DATA/$f" > "$TMP/$label.log" 2>&1; then
        echo "--- $label"
        sed 's/^/    /' "$TMP/$label.log"
    else
        printf '%-16s report FAILED (tests/tmp/%s.log)\n' "$label" "$label"
        STATUS=1
    fi
}

link speedladder "$CORE" "" t_speed
link practicetest "$CORE" "" t_practice
link zerotest "$CORE" "" t_zero
link seekrace "$CORE" "" t_seek
link stress "$CORE" "" t_stress
link resettest "$CORE $UIO" "$SDL" t_reset
link titletest "$CORE $UIO" "$SDL" t_title
link zeroui "$CORE $UIO" "$SDL" t_ui
link settingstest "$CORE $UIO" "$SDL" t_settings
link opentest "$CORE $UIO" "$SDL" t_open
link helpcheck "$CORE $UIO" "$SDL" t_help
link storecheck "$O/settings.cpp.o" "" t_store
link decodertest "$CORE" "" t_decode
link bypasstest "$CORE" "" t_bypass
link stereotest "$CORE" "" t_stereo
link metronometest "$O/metronome.cpp.o $O/vendor_impl.cpp.o" "" t_metro
link bpmtest "$O/tempo.cpp.o $O/decoder.cpp.o $O/metronome.cpp.o $O/vendor_impl.cpp.o" "" t_bpm
link outputtest "$CORE" "" t_output
link toolstest "$CORE $UIO" "$SDL" t_tools

echo "--- harnesses ($(ls -1 data | tr '\n' ' '))"
run speedladder t_speed test.wav 3
run practicetest t_practice test.wav 3
run zerotest t_zero test.wav 3
run resettest t_reset test.wav 3
run seekrace t_seek test.wav 3
run stress t_stress test.wav 3
run titletest t_title test.wav 1
run zeroui t_ui test.wav 1
run settingstest t_settings test.wav 1
run opentest t_open test.wav 3
run helpcheck t_help test.wav 1

# The card handover is checked in both directions: a player that really holds an
# output (never started, so the card it holds has nothing to play), and one running
# on the silent stand-in consumer because no output answered.  Its bars are timing
# ones - a consumer that deadlocked against a closed device hangs here and the
# timeout is what reports it - so it runs three times like the other Player
# harnesses.
run outputtest t_output test.wav 3

# The tools panel is checked through the window itself: pushed keys and clicks on the
# dummy video driver, a Metronome built with no_audio and a Player built with no_audio,
# so the click and the handover of the card are bars of state rather than sound.  Its
# log is printed: the bars in it are what the panel offers.
report toolstest t_tools test.wav

# The unity-bypass harness walks whole files and pins four seams, so it needs the
# 60 s fixture rather than the 12 s one the others use.
run bypasstest t_bypass long22.wav 3

# The decode check walks every fixture in data/, so it runs once on the folder,
# with tmp/ for the renamed copies it makes to check how files are recognised.
echo "--- decode"
if timeout 300 "$BIN/t_decode" "$DATA" "$TMP" > "$TMP/decode.log" 2>&1; then
    sed 's/^/    /' "$TMP/decode.log"
else
    sed 's/^/    /' "$TMP/decode.log"
    echo "    decode FAIL (tests/tmp/decode.log)"
    STATUS=1
fi

# The metronome is a clock and a click rather than a file reader, so it is checked
# by pumping render() into buffers: no sound card (no_audio), no fixture, no args.
echo "--- metronome"
if timeout 300 "$BIN/t_metro" > "$TMP/metro.log" 2>&1; then
    sed 's/^/    /' "$TMP/metro.log"
else
    sed 's/^/    /' "$TMP/metro.log"
    echo "    metronome FAIL (tests/tmp/metro.log)"
    STATUS=1
fi

# The tempo detector is measured against synthesised drums whose tempo is known because
# the harness built them at it, plus the click the START button drives, so it needs no
# fixture of its own beyond the ones in data/ it walks at the end for a sane reading.
echo "--- tempo"
if timeout 300 "$BIN/t_bpm" "$DATA/test.wav" > "$TMP/bpm.log" 2>&1; then
    grep '^  ' "$TMP/bpm.log" | sed 's/^/    /'
else
    grep '^  ' "$TMP/bpm.log" | sed 's/^/    /'
    echo "    tempo FAIL (tests/tmp/bpm.log)"
    STATUS=1
fi

# The settings store format is a file contract: check the writer/reader pair.
if ! sh "$TESTS/storecheck.sh"; then
    STATUS=1
fi

# The file picker is a helper that runs zenity or kdialog: check which one it
# picks, the command line it builds, and how an answer or a cancel comes back.
# Stand-in picker scripts in tmp/ keep it headless.
if ! sh "$TESTS/pickertest.sh"; then
    STATUS=1
fi

# The two ways the program starts, end to end through cpp/build/zvuk: with a file
# named on the command line, and without one (an empty window, then the same file
# through the dialog behind the "Load" button).
if ! sh "$TESTS/appcheck.sh"; then
    STATUS=1
fi

# Stereo walks every stereo fixture and writes its own multi-channel files, so it
# runs once on the data directory, with tmp/ for the generated ones.
echo "--- stereo"
if timeout 300 "$BIN/t_stereo" "$DATA" "$TMP" > "$TMP/stereo.log" 2>&1; then
    sed 's/^/    /' "$TMP/stereo.log"
else
    sed 's/^/    /' "$TMP/stereo.log"
    echo "    stereo FAIL (tests/tmp/stereo.log)"
    STATUS=1
fi

if [ "$ALL" = 1 ]; then
    link latencytest "$CORE" "" t_latency
    link ratetest "$CORE" "" t_rate
    link realtime "$CORE" "" t_real
    link headroom "$CORE" "" t_headroom
    report latencytest t_latency long22.wav
    report ratetest t_rate long22.wav
    # The real-time bars run on both sample rates and both channel counts the
    # fixtures cover: 60 s of 22.05 kHz mono, and the 4 s 44.1 kHz stereo file
    # repeated to the length a 4.00x run needs.  Each run is paced in real time,
    # so this is where the suite spends most of its wall clock.
    report realtime t_real long22.wav
    report realtime t_real stereo_lr.wav
    # The overshoot trim harness writes its own fixtures, so it gets a directory to
    # put them in rather than a file to read.  Every run in it is paced, so it is
    # the second biggest spender of wall clock here after the real-time bars.
    echo "--- headroom"
    mkdir -p "$TMP/headroom"
    if timeout 900 "$BIN/t_headroom" "$TMP/headroom" > "$TMP/headroom.log" 2>&1; then
        sed 's/^/    /' "$TMP/headroom.log"
    else
        sed 's/^/    /' "$TMP/headroom.log"
        echo "    headroom FAIL (tests/tmp/headroom.log)"
        STATUS=1
    fi
fi

if [ "$ASAN" = 1 ]; then
    B2=$TESTS/build-asan
    if [ ! -f "$B2/CMakeCache.txt" ]; then
        cmake -S "$CPP" -B "$B2" -DCMAKE_BUILD_TYPE=Debug \
            -DCMAKE_CXX_FLAGS="-O1 -g -fsanitize=address -fno-omit-frame-pointer" \
            -DCMAKE_EXE_LINKER_FLAGS="-fsanitize=address" \
            ${PREFIX:+-DWF_DEPS_PREFIX="$PREFIX"} >/dev/null
    fi
    cmake --build "$B2" -j"$JOBS" >/dev/null
    D2=$(ls -d "$B2/CMakeFiles/"*".dir" | head -1)/src
    C2="$D2/decoder.cpp.o $D2/waveform.cpp.o $D2/stretcher.cpp.o $D2/player.cpp.o $D2/metronome.cpp.o $D2/tempo.cpp.o $D2/settings.cpp.o $D2/filepicker.cpp.o $D2/appicon.cpp.o $D2/vendor_impl.cpp.o"
    eval g++ -O1 -g -fsanitize=address -std=gnu++20 "'$TESTS'/src/stress.cpp" $C2 $INC $LIBS -fsanitize=address -o "$BIN/t_stress_asan"
    eval g++ -O1 -g -fsanitize=address -std=gnu++20 "'$TESTS'/src/seekrace.cpp" $C2 $INC $LIBS -fsanitize=address -o "$BIN/t_seek_asan"
    eval g++ -O1 -g -fsanitize=address -std=gnu++20 "'$TESTS'/src/settingstest.cpp" $C2 "$D2/ui.cpp.o" $INC $LIBS $SDL -fsanitize=address -o "$BIN/t_settings_asan"
    eval g++ -O1 -g -fsanitize=address -std=gnu++20 "'$TESTS'/src/opentest.cpp" $C2 "$D2/ui.cpp.o" $INC $LIBS $SDL -fsanitize=address -o "$BIN/t_open_asan"
    eval g++ -O1 -g -fsanitize=address -std=gnu++20 "'$TESTS'/src/bypasstest.cpp" $C2 $INC $LIBS -fsanitize=address -o "$BIN/t_bypass_asan"
    eval g++ -O1 -g -fsanitize=address -std=gnu++20 "'$TESTS'/src/practicetest.cpp" $C2 $INC $LIBS -fsanitize=address -o "$BIN/t_practice_asan"
    eval g++ -O1 -g -fsanitize=address -std=gnu++20 "'$TESTS'/src/bpmtest.cpp" $C2 $INC $LIBS -fsanitize=address -o "$BIN/t_bpm_asan"
    eval g++ -O1 -g -fsanitize=address -std=gnu++20 "'$TESTS'/src/metronometest.cpp" $C2 $INC $LIBS -fsanitize=address -o "$BIN/t_metro_asan"
    eval g++ -O1 -g -fsanitize=address -std=gnu++20 "'$TESTS'/src/outputtest.cpp" $C2 $INC $LIBS -fsanitize=address -o "$BIN/t_output_asan"
    echo "--- AddressSanitizer (every Player call instrumented)"
    run stress_asan t_stress_asan test.wav 3
    run seekrace_asan t_seek_asan test.wav 3
    run settingstest_asan t_settings_asan test.wav 1
    run opentest_asan t_open_asan test.wav 1
    run bypasstest_asan t_bypass_asan long22.wav 1
    run practicetest_asan t_practice_asan test.wav 3
    run bpmtest_asan t_bpm_asan test.wav 1
    run outputtest_asan t_output_asan test.wav 3
    # The metronome writes into the buffers miniaudio hands it, which is exactly the
    # pointer arithmetic ASAN is for.  It needs no fixture.
    echo "--- metronome (AddressSanitizer)"
    if timeout 300 "$BIN/t_metro_asan" > "$TMP/metro_asan.log" 2>&1; then
        sed 's/^/    /' "$TMP/metro_asan.log"
    else
        sed 's/^/    /' "$TMP/metro_asan.log"
        echo "    metronome_asan FAIL (tests/tmp/metro_asan.log)"
        STATUS=1
    fi
fi

echo "--- $([ "$STATUS" = 0 ] && echo "all harnesses clean" || echo "SOME HARNESS FAILED")"
exit "$STATUS"
