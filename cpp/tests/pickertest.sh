#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# SPDX-FileCopyrightText: 2026 Ivan Arsic
# Checks src/filepicker.cpp: which picker tool is found, the command line it
# builds for that tool, how the answer is read back, and the folder the dialog
# starts in.  Scripts in tests/tmp stand in for zenity and kdialog, so this runs
# headless with no desktop of its own.
#
#   sh tests/pickertest.sh
set -e

TESTS=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
CPP=$(dirname "$TESTS")
BIN=$TESTS/bin
TMP=$TESTS/tmp
mkdir -p "$BIN" "$TMP"

ARGS=$TMP/args.txt
STATUS=0

# Stand-in pickers: they record the arguments they were given, one per line, then
# say whatever $PICK_OUT holds (nothing by default) and exit as $PICK_STATUS.
make_fake() {   # make_fake <path>
    cat > "$1" <<'EOF'
#!/bin/sh
for a in "$@"; do
    printf '%s\n' "$a"
done >> "$PICK_ARGS"
[ -n "$PICK_OUT" ] && printf '%s\n' "$PICK_OUT"
exit "${PICK_STATUS:-0}"
EOF
    chmod +x "$1"
}

FAKE=$TMP/fakepicker.sh
make_fake "$FAKE"

if ! g++ -std=gnu++17 -I"$CPP/src" "$TESTS/src/pickertest.cpp" "$CPP/src/filepicker.cpp" \
        -o "$BIN/t_pick"; then
    echo "pickertest: could not build tests/bin/t_pick" >&2
    exit 2
fi

# An empty folder is used as PATH from now on: whatever a check finds, it found
# here, never in the real desktop of the machine running the tests.
NO_DESKTOP=$TMP/no-desktop
mkdir -p "$NO_DESKTOP"

ok() { echo "    $1: ok"; }
fail() {
    echo "    $1: FAIL ($2)"
    STATUS=1
}

expect() {   # expect <name> <want> <command...>
    name=$1
    want=$2
    shift 2
    got=$("$@" 2>/dev/null) || true
    if [ "$got" = "$want" ]; then
        ok "$name"
    else
        fail "$name" "got [$got] want [$want]"
    fi
}

ask() {   # ask <start_dir> <title> <answer> <exit status> -> the picked path
    rm -f "$ARGS"
    env PICK_ARGS="$ARGS" ZVUK_FILE_PICKER="$FAKE" PICK_OUT="$3" PICK_STATUS="$4" \
        "$BIN/t_pick" pick "$1" "$2" 2>/dev/null
}

# The command line a picker was given, one argument per line.
check_args() {   # check_args <name> <wanted lines on stdin>
    name=$1
    cat > "$TMP/want_args.txt"
    if diff -u "$TMP/want_args.txt" "$ARGS" > "$TMP/args.diff" 2>&1; then
        ok "$name"
    else
        fail "$name" "the command line differs"
        sed 's/^/        /' "$TMP/args.diff"
    fi
}

TITLE="Open a file to play"
DIR="/tmp/dir with 'quote'"

echo "--- which picker is used"
expect "an override is used as it stands" "$FAKE" \
    env PATH="$NO_DESKTOP" ZVUK_FILE_PICKER="$FAKE" "$BIN/t_pick" tool

expect "an override that is not there finds nothing" "" \
    env PATH="$NO_DESKTOP" ZVUK_FILE_PICKER="$TMP/no-such-tool" "$BIN/t_pick" tool

: > "$TMP/not-executable"
chmod 644 "$TMP/not-executable"
expect "an override that cannot run finds nothing" "" \
    env PATH="$NO_DESKTOP" ZVUK_FILE_PICKER="$TMP/not-executable" "$BIN/t_pick" tool

make_fake "$NO_DESKTOP/zenity"
expect "zenity is found on PATH" "$NO_DESKTOP/zenity" \
    env PATH="$NO_DESKTOP" "$BIN/t_pick" tool

rm -f "$NO_DESKTOP/zenity"
make_fake "$NO_DESKTOP/kdialog"
expect "kdialog is found on PATH" "$NO_DESKTOP/kdialog" \
    env PATH="$NO_DESKTOP" "$BIN/t_pick" tool

rm -f "$NO_DESKTOP/kdialog"
expect "no tool on PATH means no picker" "" env PATH="$NO_DESKTOP" "$BIN/t_pick" tool

echo "--- the command line it builds"
ask "$DIR" "$TITLE" "" 0 > /dev/null
check_args "zenity starts in the remembered folder, quoting it and any quote in it" <<EOF
--file-selection
--title=$TITLE
--filename=$DIR/
EOF

ask "" "$TITLE" "" 0 > /dev/null
check_args "with no remembered folder the tool decides where to start" <<EOF
--file-selection
--title=$TITLE
EOF

# A tool named kdialog gets kdialog's own argument style.
make_fake "$NO_DESKTOP/kdialog"
rm -f "$ARGS"
env PATH="$NO_DESKTOP" PICK_ARGS="$ARGS" PICK_OUT="" PICK_STATUS=0 \
    "$BIN/t_pick" pick "$DIR" "$TITLE" > /dev/null 2>&1
check_args "kdialog gets its own argument style" <<EOF
--title
$TITLE
--getopenfilename
$DIR
EOF
rm -f "$NO_DESKTOP/kdialog"

# ... and the same with no remembered folder.
make_fake "$NO_DESKTOP/kdialog"
rm -f "$ARGS"
env PATH="$NO_DESKTOP" PICK_ARGS="$ARGS" PICK_OUT="" PICK_STATUS=0 \
    "$BIN/t_pick" pick "" "$TITLE" > /dev/null 2>&1
check_args "kdialog with no remembered folder still asks for a file" <<EOF
--title
$TITLE
--getopenfilename
EOF
rm -f "$NO_DESKTOP/kdialog"

echo "--- how the answer is read back"
want="/tmp/song.mp3"
got=$(ask "" "$TITLE" "$want" 0)
if [ "$got" = "$want" ]; then
    ok "the chosen path comes back"
else
    fail "the chosen path comes back" "got [$got]"
fi

if [ -z "$(ask "" "$TITLE" "" 1)" ]; then
    ok "a dialog that exits non-zero is a cancel"
else
    fail "a dialog that exits non-zero is a cancel" "it kept an answer"
fi

if [ -z "$(ask "" "$TITLE" "" 0)" ]; then
    ok "a dialog that says nothing is a cancel"
else
    fail "a dialog that says nothing is a cancel" "it kept an answer"
fi

got=$(ask "" "$TITLE" "/tmp/song.mp3
a second line" 0)
if [ "$got" = "$want" ]; then
    ok "only the first line counts as the answer"
else
    fail "only the first line counts as the answer" "got [$got]"
fi

echo "--- the folder the dialog starts in"
expect "an absolute path gives its own folder" "$TESTS/data" \
    "$BIN/t_pick" dir "$TESTS/data/test.wav"

expect "a relative path gives an absolute folder" "$TESTS/data" \
    sh -c "cd '$TESTS' && '$BIN/t_pick' dir data/test.wav"

expect "a path that walks back and forth still gives its folder" "$TESTS/data" \
    "$BIN/t_pick" dir "$TESTS/data/../data/test.wav"

expect "a path with no folder has none" "" "$BIN/t_pick" dir ""

expect "a folder that is gone is not offered" "" \
    "$BIN/t_pick" dir "$TMP/gone-away/test.wav"

echo "--- $([ "$STATUS" = 0 ] && echo "picker checks clean" || echo "PICKER CHECK FAILED")"
exit "$STATUS"
