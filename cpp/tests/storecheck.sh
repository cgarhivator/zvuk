#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# SPDX-FileCopyrightText: 2026 Ivan Arsic
# Does the settings file the app writes really hold what the app reads back?
#
# tests/src/storecheck.cpp writes one fixture with the C++ writer and prints, in a
# canonical diffable form, what the C++ reader sees in that file.  The summary must
# match the values documented in cpp/src/settings.h and in cpp/README.md, and a
# file that is not there must read as empty rather than as defaults.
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
missing=$TMP/definitely-not-here.json
rm -f "$cpp_file" "$missing"

"$STORE" write "$cpp_file"
"$STORE" read "$cpp_file" > "$TMP/cpp_reads_cpp.txt"

cat > "$TMP/want.txt" <<'EOF'
save_speed 1
save_pitch 0
count 3
entry plain.wav - -1.500000
entry song.mp3 0.970000 -1.500000
entry test.wav 1.120000 2.000000
EOF

echo "--- settings store: writer <-> reader"
compare "C++ wrote, C++ reads it back" "$TMP/cpp_reads_cpp.txt" "$TMP/want.txt"

# A file that is not there must read as empty, not as defaults.
if "$STORE" read "$missing" >/dev/null 2>&1; then
    problem="C++ accepted a missing file"
else
    problem=""
fi
report "missing file empty" "$problem"

rm -f "$cpp_file" "$missing"
exit "$STATUS"
