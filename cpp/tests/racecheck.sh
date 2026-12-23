#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# SPDX-FileCopyrightText: 2026 Ivan Arsic
# Seek / resume-after-end proof.
#
# The same scenarios run twice: against the current code (must pass) and
# against a pre-fix copy derived automatically from the live sources (must
# fail).  That proves the fix, not just the test.
#
# Derived copies drop exactly the two seek fixes:
#   * the final_fed reset that seek()/loop_back_locked() perform (the feeder's
#     own reset is kept - without it the queue would never refill),
#   * the "position moved while this block was in the engine" guard.
# Dropping the feeder's reset as well gives a second C++ variant, which is the
# one the reset/EOF-replay scenarios catch.
#
#   sh tests/racecheck.sh
set -e

TESTS=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
CPP=$(dirname "$TESTS")
cd "$TESTS"
BIN=$TESTS/bin
TMP=$TESTS/tmp
DATA=$TESTS/data
mkdir -p "$BIN" "$TMP"

export SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy

[ -f "$CPP/build/CMakeCache.txt" ] || sh "$CPP/build.sh"
cmake --build "$CPP/build" -j"$(nproc 2>/dev/null || echo 4)" >/dev/null
. "$TESTS/flags.sh"

DIR=$(ls -d "$CPP/build/CMakeFiles/"*".dir" | head -1)
O=$DIR/src
CORE="$O/decoder.cpp.o $O/waveform.cpp.o $O/stretcher.cpp.o $O/player.cpp.o $O/settings.cpp.o $O/vendor_impl.cpp.o"
UIO="$O/ui.cpp.o"
WAV=$DATA/test.wav

SRC=$CPP/src/player.cpp

# --- derive the pre-fix C++ player -------------------------------------------
#
# The fixes are found by their shape, and the script aborts if they are not
# there: silently deriving a copy that no longer contains the bug would make the
# proof pass for the wrong reason.  The seek()/loop_back_locked() resets sit at
# four spaces of indentation, the feeder's own reset at twelve.
# The guard appears wherever the feeder has just produced samples it is about to
# publish: draining the stretcher, copying raw samples, and stretching a block.
guard_count=$(grep -c 'if (seek_seq_ != seq) {' "$SRC")
seek_resets=$(grep -c '^    final_fed_ = false;' "$SRC")
all_resets=$(grep -c 'final_fed_ = false;' "$SRC")
if [ "$guard_count" != 3 ] || [ "$seek_resets" != 2 ] || [ "$all_resets" != 3 ]; then
    echo "racecheck: the seek fixes are not where this script expects them" >&2
    echo "  guard lines: $guard_count (want 3), seek resets: $seek_resets (want 2)," \
         "all resets: $all_resets (want 3)" >&2
    echo "update tests/racecheck.sh instead of letting the proof pass by accident" >&2
    exit 2
fi

sed 's/if (seek_seq_ != seq) {/if (false) {/g;
     /^    final_fed_ = false;/d' "$SRC" > "$TMP/player_old.cpp"
sed '/final_fed_ = false;/d' "$TMP/player_old.cpp" > "$TMP/player_old2.cpp"

if [ "$(grep -c 'if (seek_seq_ != seq) {' "$TMP/player_old.cpp")" != 0 ] ||
   [ "$(grep -c 'final_fed_ = false;' "$TMP/player_old.cpp")" != 1 ] ||
   [ "$(grep -c 'final_fed_ = false;' "$TMP/player_old2.cpp")" != 0 ]; then
    echo "racecheck: the pre-fix copies are not what they should be" >&2
    exit 2
fi
echo "derived: all $guard_count guards disabled, resets dropped at the seek sites ($seek_resets of $all_resets)"

g++ -O2 -std=gnu++20 -c "$TMP/player_old.cpp" $INC -o "$TMP/player_old.o"
g++ -O2 -std=gnu++20 -c "$TMP/player_old2.cpp" $INC -o "$TMP/player_old2.o"

OBJOLD="$O/decoder.cpp.o $O/waveform.cpp.o $O/stretcher.cpp.o $TMP/player_old.o $O/settings.cpp.o $O/vendor_impl.cpp.o"
OBJOLD2="$O/decoder.cpp.o $O/waveform.cpp.o $O/stretcher.cpp.o $TMP/player_old2.o $O/settings.cpp.o $O/vendor_impl.cpp.o"

eval g++ -O2 -std=gnu++20 "'$TESTS'/src/seekrace.cpp" $CORE $INC $LIBS -o "$BIN/rc_seek"
eval g++ -O2 -std=gnu++20 "'$TESTS'/src/resettest.cpp" "$CORE $UIO" $INC $LIBS $SDL -o "$BIN/rc_reset"
eval g++ -O2 -std=gnu++20 "'$TESTS'/src/seekrace.cpp" $OBJOLD $INC $LIBS -o "$BIN/rc_seek_old"
eval g++ -O2 -std=gnu++20 "'$TESTS'/src/resettest.cpp" "$OBJOLD2 $UIO" $INC $LIBS $SDL -o "$BIN/rc_reset_old"

STATUS=0
run() { # run <label> <binary> <runs> <want: clean|fail>
    label=$1
    b=$2
    r=${3:-3}
    want=${4:-clean}
    pass=0
    fails=0
    i=1
    while [ "$i" -le "$r" ]; do
        if timeout 300 "$BIN/$b" "$WAV" > "$TMP/$label.$i.log" 2>&1; then
            pass=$((pass + 1))
        else
            fails=$((fails + 1))
        fi
        i=$((i + 1))
    done
    if [ "$want" = fail ]; then ok=$fails; else ok=$pass; fi
    if [ "$ok" = "$r" ]; then verdict=as-expected; else verdict=UNEXPECTED; STATUS=1; fi
    printf '%-22s %s/%-3s %-12s (want %s)\n' "$label" "$ok" "$r" "$verdict" "$want"
}

echo "--- C++"
run seekrace rc_seek 3 clean
run resettest rc_reset 3 clean
run seekrace_old rc_seek_old 3 fail
run resettest_old rc_reset_old 3 fail

echo "--- $([ "$STATUS" = 0 ] && echo "proof holds: the fix is what makes these pass" || echo "PROOF BROKEN")"
exit "$STATUS"
