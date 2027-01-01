#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# SPDX-FileCopyrightText: 2026 Ivan Arsic
# Does the settings file the app writes really hold what the app reads back?
#
# tests/src/storecheck.cpp writes one fixture with the C++ writer and prints, in a
# canonical diffable form, what the C++ reader sees in that file.  The summary must
# match the values documented in cpp/src/settings.h and in cpp/README.md, and a
# file that is not there must read as empty rather than as defaults.  An unset
# last_dir - the folder the "Load" picker starts in - and a window that was never
# kept are left out of the file, and a store written before those settings existed
# must still read.  The seven numbers - the percent steps, the seconds an arrow
# moves the playhead, and the metronome's tempo, its practice cap and its meter -
# are written every time, a file without them reads them as their defaults, and a
# hand-edited number outside its range reads back clamped.
#
#   sh tests/storecheck.sh          needs tests/bin/t_store (tests/run.sh builds it)
set -e

TESTS=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
BIN=$TESTS/bin
TMP=$TESTS/tmp
mkdir -p "$TMP"

STORE=$BIN/t_store
if [ ! -x "$STORE" ]; then
    echo "storecheck: $STORE missing - run tests/run.sh first" >&2
    exit 2
fi

STATUS=0

compare() { # compare <label> <file a> <file b>
    if cmp -s "$2" "$3"; then
        printf '  %-36s OK\n' "$1"
    else
        printf '  %-36s FAIL\n' "$1"
        diff "$2" "$3" | sed 's/^/      /'
        STATUS=1
    fi
}

report() { # report <label> <problem, empty when all is well>
    if [ -n "$2" ]; then
        printf '  %-36s FAIL (%s)\n' "$1" "$2"
        STATUS=1
    else
        printf '  %-36s OK\n' "$1"
    fi
}

cpp_file=$TMP/store_cpp.json
empty_file=$TMP/store_empty.json
missing=$TMP/definitely-not-here.json
rm -f "$cpp_file" "$empty_file" "$missing"

"$STORE" write "$cpp_file"
"$STORE" read "$cpp_file" > "$TMP/cpp_reads_cpp.txt"

cat > "$TMP/want.txt" <<'EOF'
save_speed 1
save_pitch 0
last_dir /tmp/zvuk tests/dir "q"\b
remember_window 1
window 240 180 1440 810 1
speed_step_pct 5
practice_step_pct 2
practice_max_pct 125
skip_step_sec 7
metro_bpm 96
metro_cap_bpm 140
metro_beats 3
count 3
entry plain.wav - -1.500000
entry song.mp3 0.970000 -1.500000
entry test.wav 1.120000 2.000000
EOF

echo "--- settings store: writer <-> reader"
compare "C++ wrote, C++ reads it back" "$TMP/cpp_reads_cpp.txt" "$TMP/want.txt"

# An empty store must read back empty: an omitted last_dir is not a default, and
# a window that was never kept is not a 0x0 box in the file either.
"$STORE" write_empty "$empty_file"
empty_problem=""
if grep -q '"last_dir"' "$empty_file"; then
    empty_problem="empty store still wrote last_dir"
fi
if grep -q '"window"' "$empty_file"; then
    empty_problem="${empty_problem:+$empty_problem; }empty store still wrote a window box"
fi
report "no last_dir or window when unset" "$empty_problem"
"$STORE" read "$empty_file" > "$TMP/cpp_reads_empty.txt"
cat > "$TMP/want_empty.txt" <<'EOF'
save_speed 0
save_pitch 1
last_dir -
remember_window 0
window -
speed_step_pct 3
practice_step_pct 1
practice_max_pct 100
skip_step_sec 1
metro_bpm 100
metro_cap_bpm 250
metro_beats 4
count 0
EOF
compare "defaults wrote, C++ reads them back" "$TMP/cpp_reads_empty.txt" "$TMP/want_empty.txt"

# A store written before the window setting and the panel numbers existed: no
# remember_window key, no window block, no step sizes.  It must still read, the
# window setting must read as off, and every number its own default.
cat > "$TMP/old_store.json" <<'EOF'
{
  "version": 1,
  "save_speed": true,
  "save_pitch": false,
  "last_dir": "/tmp/zvuk tests/dir \"q\"\\b",
  "files": {
    "test.wav": { "speed": 1.12, "pitch": 2 }
  }
}
EOF
"$STORE" read "$TMP/old_store.json" > "$TMP/cpp_reads_old.txt"
cat > "$TMP/want_old.txt" <<'EOF'
save_speed 1
save_pitch 0
last_dir /tmp/zvuk tests/dir "q"\b
remember_window 0
window -
speed_step_pct 3
practice_step_pct 1
practice_max_pct 100
skip_step_sec 1
metro_bpm 100
metro_cap_bpm 250
metro_beats 4
count 1
entry test.wav 1.120000 2.000000
EOF
compare "an older store file still reads" "$TMP/cpp_reads_old.txt" "$TMP/want_old.txt"

# A file somebody edited by hand, every number outside the range it belongs to.
# Each one reads back clamped - including the metronome's three numbers, whose
# bounds are the metronome's own in src/metronome.h rather than numbers the store
# invented.
cat > "$TMP/edged_store.json" <<'EOF'
{
  "version": 1,
  "save_speed": true,
  "save_pitch": true,
  "speed_step_pct": 99,
  "practice_step_pct": 0,
  "practice_max_pct": 5000,
  "skip_step_sec": 3600,
  "metro_bpm": 4000,
  "metro_cap_bpm": 4000,
  "metro_beats": 0
}
EOF
"$STORE" read "$TMP/edged_store.json" > "$TMP/cpp_reads_edged.txt"
cat > "$TMP/want_edged.txt" <<'EOF'
save_speed 1
save_pitch 1
last_dir -
remember_window 0
window -
speed_step_pct 10
practice_step_pct 1
practice_max_pct 150
skip_step_sec 60
metro_bpm 250
metro_cap_bpm 250
metro_beats 1
count 0
EOF
compare "hand-edited numbers clamp" "$TMP/cpp_reads_edged.txt" "$TMP/want_edged.txt"

# A file that is not there must read as empty, not as defaults.
if "$STORE" read "$missing" >/dev/null 2>&1; then
    problem="C++ accepted a missing file"
else
    problem=""
fi
report "missing file empty" "$problem"

rm -f "$cpp_file" "$empty_file" "$missing"
exit "$STATUS"
