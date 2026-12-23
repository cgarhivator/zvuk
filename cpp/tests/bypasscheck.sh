#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# SPDX-FileCopyrightText: 2026 Ivan Arsic
# Unity-bypass proof.
#
# Playing at 1.00x / 0 semitones skips the stretcher and copies the decoded samples
# straight to the output.  The part that can go wrong is the hand-over: when the
# speed or pitch changes back to unity while stretched audio is playing, the raw
# copy starts at the position the feeder had reached, so whatever the engine was
# still holding has to be flushed into the output queue first.
#
# The seam check in src/bypasstest.cpp is only worth anything if it fails when that
# flush is missing.  So the same harness runs three times against the current code
# (must pass) and against two copies derived automatically from the live sources
# (must fail):
#   * variant A: the flush is never called - the copy simply starts where the
#     feeder stopped, and the backlog vanishes,
#   * variant B: the engine is reset instead of flushed, which throws the same
#     backlog away.
# Both jump 4887 input samples ahead at every one of the four crossings; the real code
# loses nothing.
#
#   sh tests/bypasscheck.sh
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
WAV=$DATA/long22.wav

SRC=$CPP/src/player.cpp
CALL='if (drain_stretcher_to_queue(out, stretcher_speed_, seq, pos))'

# --- derive the two broken variants ------------------------------------------
#
# The flush is found by its shape and the script aborts if it is not there with the
# one line that follows it: silently deriving a copy that no longer contains the bug
# would make the proof pass for the wrong reason.
call_line=$(grep -n "$CALL" "$SRC" | cut -d: -f1)
call_count=$(grep -c "$CALL" "$SRC")
if [ "$call_count" != 1 ]; then
    echo "bypasscheck: the backlog flush is not where this script expects it" >&2
    echo "  matches for '$CALL': $call_count (want exactly 1)" >&2
    echo "update tests/bypasscheck.sh instead of letting the proof pass by accident" >&2
    exit 2
fi

sed "${call_line},$((call_line + 1))d" "$SRC" > "$TMP/player_noflush.cpp"
sed "${call_line},$((call_line + 1))c\\
                    stretcher_.reset();" "$SRC" > "$TMP/player_reset.cpp"

if [ "$(grep -c 'drain_stretcher_to_queue(out' "$TMP/player_noflush.cpp")" != 0 ] ||
   [ "$(grep -c 'drain_stretcher_to_queue(out' "$TMP/player_reset.cpp")" != 0 ]; then
    echo "bypasscheck: the derived copies still contain the flush call" >&2
    exit 2
fi
echo "derived: flush call at line $call_line removed (A) and replaced by reset() (B)"

g++ -O2 -std=gnu++20 -c "$TMP/player_noflush.cpp" $INC -o "$TMP/player_noflush.o"
g++ -O2 -std=gnu++20 -c "$TMP/player_reset.cpp" $INC -o "$TMP/player_reset.o"

OBJA="$O/decoder.cpp.o $O/waveform.cpp.o $O/stretcher.cpp.o $TMP/player_noflush.o $O/settings.cpp.o $O/vendor_impl.cpp.o"
OBJB="$O/decoder.cpp.o $O/waveform.cpp.o $O/stretcher.cpp.o $TMP/player_reset.o $O/settings.cpp.o $O/vendor_impl.cpp.o"

eval g++ -O2 -std=gnu++20 "'$TESTS'/src/bypasstest.cpp" $CORE $INC $LIBS -o "$BIN/bc_now"
eval g++ -O2 -std=gnu++20 "'$TESTS'/src/bypasstest.cpp" $OBJA $INC $LIBS -o "$BIN/bc_noflush"
eval g++ -O2 -std=gnu++20 "'$TESTS'/src/bypasstest.cpp" $OBJB $INC $LIBS -o "$BIN/bc_reset"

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
run bypasstest bc_now 3 clean
run bypasstest_noflush bc_noflush 3 fail
run bypasstest_reset bc_reset 3 fail

echo "--- $([ "$STATUS" = 0 ] && echo "proof holds: the flush is what keeps the seam whole" || echo "PROOF BROKEN")"
exit "$STATUS"
