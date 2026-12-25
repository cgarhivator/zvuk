#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# SPDX-FileCopyrightText: 2026 Ivan Arsic
# Checks the program the way a desktop launches it: running cpp/build/zvuk with no
# file argument opens an empty window instead of refusing to start, the "Load"
# button's dialog fills that window in, the dialog starts in the folder of the file
# that was open before, and a file named on the command line still opens as it
# always did.  A stand-in picker in tests/tmp answers the dialog, --settings-path
# keeps the real ~/.config out of it, and --dump-frame compares what the window
# shows between the two ways of opening the same file - its header also carries the
# window's size, which is how the "Remember window" checks read it back.
# --show-tools opens the tools band without a key press, which is how the band gets
# drawn by this executable rather than by a harness that builds the Ui itself.
#
#   sh tests/appcheck.sh      needs cpp/build/zvuk (tests/run.sh builds it)
set -e

TESTS=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
CPP=$(dirname "$TESTS")
TMP=$TESTS/tmp
DATA=$TESTS/data
APP=$CPP/build/zvuk
mkdir -p "$TMP"

[ -x "$APP" ] || {
    echo "appcheck: $APP is not built; run sh cpp/build.sh or sh tests/run.sh" >&2
    exit 2
}

# A scratch home, so nothing here can reach the settings file of the machine
# running the tests, and a scratch folder outside data/ to pick a file from.
rm -rf "$TMP/app"
HOME=$TMP/app/home
STORE=$TMP/app/store.json
OTHER=$TMP/app/elsewhere
ARGS=$TMP/app/args.txt
mkdir -p "$HOME" "$OTHER"
cp "$DATA/test.wav" "$OTHER/echo.wav"
export HOME

export SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy

# Stand-in picker: records the arguments it was given, then says $PICK_OUT (nothing
# by default) and exits as $PICK_STATUS.
FAKE=$TMP/app/fakepicker.sh
cat > "$FAKE" <<'EOF'
#!/bin/sh
for a in "$@"; do
    printf '%s\n' "$a"
done >> "$PICK_ARGS"
[ -n "$PICK_OUT" ] && printf '%s\n' "$PICK_OUT"
exit "${PICK_STATUS:-0}"
EOF
chmod +x "$FAKE"

# An empty folder used as PATH: whatever a check does not find here, it would have
# found in a real desktop, which this check must not depend on.
NO_DESKTOP=$TMP/app/no-desktop
mkdir -p "$NO_DESKTOP"

STATUS=0
ok() { echo "    $1: ok"; }
fail() {
    echo "    $1: FAIL ($2)"
    STATUS=1
}

RC=0
app() {   # app <log name> <app arguments...>  - the log lands in tmp/<name>.log
    name=$1
    shift
    if "$APP" "$@" > "$TMP/$name.log" 2>&1; then
        RC=0
    else
        RC=$?
    fi
    return 0
}

ask() {   # ask <log name> <answer> <exit status> <app arguments...> - with the picker
    name=$1
    answer=$2
    status=$3
    shift 3
    rm -f "$ARGS"
    env PICK_ARGS="$ARGS" ZVUK_FILE_PICKER="$FAKE" PICK_OUT="$answer" PICK_STATUS="$status" \
        "$APP" "$@" > "$TMP/$name.log" 2>&1 && RC=0 || RC=$?
    return 0
}

says() {   # says <name> <log> <text>
    name=$1
    log=$2
    text=$3
    if grep -Fqe "$text" "$TMP/$log.log"; then
        ok "$name"
    else
        fail "$name" "[$text] is not in tests/tmp/$log.log"
    fi
}

count_of() {   # count_of <log> <text>  - how many lines mention it (-c, not -q: -q prints nothing)
    grep -Fce "$2" < "$TMP/$1.log" || true
}

same() {   # same <name> <want> <got>  - byte-for-byte identical files
    name=$1
    if cmp -s "$2" "$3"; then
        ok "$name"
    else
        fail "$name" "$2 and $3 differ"
    fi
}

differs() {   # differs <name> <a> <b>
    name=$1
    if cmp -s "$2" "$3"; then
        fail "$name" "$2 and $3 are the same picture"
    else
        ok "$name"
    fi
}

in_store() {   # in_store <name> <text>
    name=$1
    if grep -Fqe "$2" "$STORE"; then
        ok "$name"
    else
        fail "$name" "[$2] is not in the settings file"
    fi
}

in_file() {   # in_file <name> <path> <text>  - the same, in a named settings file
    name=$1
    file=$2
    if grep -Fqe "$3" "$file"; then
        ok "$name"
    else
        fail "$name" "[$3] is not in $file"
    fi
}

not_in_file() {   # not_in_file <name> <path> <text>
    name=$1
    file=$2
    if grep -Fqe "$3" "$file"; then
        fail "$name" "[$3] is in $file"
    else
        ok "$name"
    fi
}

picker_said() {   # picker_said <name> <argument the dialog was given>
    name=$1
    arg=$2
    if [ -f "$ARGS" ] && grep -Fxqe "$arg" "$ARGS"; then
        ok "$name"
    else
        fail "$name" "the dialog was not given [$arg]"
    fi
}

echo "--- running the executable with no file argument"
rm -f "$STORE" "$TMP/app/empty.bmp"
app noarg --no-audio --settings-path "$STORE" --autoexit 0.5 \
    --dump-frame "$TMP/app/empty.bmp"
[ "$RC" = 0 ] && ok "it starts a window and exits cleanly (no argument is not an error)" \
              || fail "it starts a window and exits cleanly (no argument is not an error)" "exit $RC"
says "the console message is still there" noarg "Usage:"
says "  including the line about no default file" noarg "No audio file given"
[ ! -f "$STORE" ] && ok "an empty session stores nothing" \
                  || fail "an empty session stores nothing" "it wrote the settings file"

echo "--- running it with a file argument, as before"
app arg "$DATA/test.wav" --no-audio --settings-path "$STORE" --autoexit 0.5 \
    --dump-frame "$TMP/app/arg.bmp"
[ "$RC" = 0 ] && ok "the file on the command line opens" || fail "the file on the command line opens" "exit $RC"
says "  and is reported on the console" arg "loaded: 44100 Hz, 1 channel, 6.00 s"
in_store "the folder it lives in is remembered" "\"last_dir\": \"$DATA\""
differs "the empty window is not the window that shows a file" \
    "$TMP/app/empty.bmp" "$TMP/app/arg.bmp"

echo "--- the Load button's dialog"
# No file argument at all: the dialog alone has to fill the window, starting in the
# folder the remembered last_dir points at.
ask dialog "$OTHER/echo.wav" 0 --no-audio --settings-path "$STORE" --autoexit 0.5 \
    --open-dialog --dump-frame "$TMP/app/dialog.bmp"
[ "$RC" = 0 ] && ok "the file the dialog picked opens" || fail "the file the dialog picked opens" "exit $RC"
says "  and is reported on the console" dialog "loaded: 44100 Hz, 1 channel, 6.00 s"
picker_said "the dialog starts in the remembered folder" "--filename=$DATA/"
in_store "the folder of the file it picked is remembered next" "\"last_dir\": \"$OTHER\""
same "the dialog shows the file exactly as the command line does" \
    "$TMP/app/arg.bmp" "$TMP/app/dialog.bmp"

# A cancelled dialog leaves the window and the store as they were.
ask cancel "" 1 "$DATA/test.wav" --no-audio --settings-path "$STORE" --autoexit 0.5 \
    --open-dialog --dump-frame "$TMP/app/cancel.bmp"
[ "$RC" = 0 ] && ok "a cancelled dialog is not an error" || fail "a cancelled dialog is not an error" "exit $RC"
[ "$(count_of cancel loaded:)" = 1 ] && ok "  and it does not open a second file" \
    || fail "  and it does not open a second file" "$(count_of cancel loaded:) loads happened"
same "  the window is the one the file was already showing" \
    "$TMP/app/arg.bmp" "$TMP/app/cancel.bmp"
in_store "  the remembered folder is the one the open file gave it" "\"last_dir\": \"$DATA\""

echo "--- the tools band, drawn by the executable itself"
# --show-tools is Tab pressed before the first frame: the band is what the window shows,
# with a file under it and with none.  What the band is *for* - the tempo it reads out of
# a song - is what t_toolstest checks, where the button can actually be pressed; what this
# check has to say is that the shipped executable draws the band at all, both ways.
app tools_band "$DATA/test.wav" --no-audio --settings-path "$STORE" --show-tools \
    --autoexit 0.4 --dump-frame "$TMP/app/tools.bmp"
app tools_empty --no-audio --settings-path "$STORE" --show-tools \
    --autoexit 0.4 --dump-frame "$TMP/app/tools-empty.bmp"
[ -f "$TMP/app/tools.bmp" ] && [ -f "$TMP/app/tools-empty.bmp" ] &&
    ok "the band opens over a file and over an empty window" ||
    fail "the band opens over a file and over an empty window" "no frame dump"
differs "  the band is not the waveform it replaces" \
    "$TMP/app/tools.bmp" "$TMP/app/arg.bmp"
differs "  a band with no file in it is not a band with one" \
    "$TMP/app/tools.bmp" "$TMP/app/tools-empty.bmp"
app tools_again "$DATA/test.wav" --no-audio --settings-path "$STORE" --show-tools \
    --autoexit 0.4 --dump-frame "$TMP/app/tools2.bmp"
same "  the same session draws the same band twice" \
    "$TMP/app/tools.bmp" "$TMP/app/tools2.bmp"

echo "--- the window size, and remembering where it was"
G="$TMP/app/geometry"
mkdir -p "$G"
G_STORE="$G/store.json"

remember_store() {   # remember_store <path> <on|off> <x> <y> <w> <h> <has_position>
    cat > "$1" <<EOF
{
  "version": 1,
  "save_speed": false,
  "save_pitch": false,
  "remember_window": $2,
  "window": {"x": $3, "y": $4, "width": $5, "height": $6, "has_position": $7},
  "files": {}
}
EOF
}

bmp_size() {   # bmp_size <path>  -> "<w>x<h>", out of the BMP header the dump left
    od -An -tu4 -j18 -N8 "$1" | sed 's/^ *//;s/  */x/;s/ *$//'
}

# 900x600 at 60,40 sits inside the stand-in 1024x768 display the dummy driver
# reports and above the 600x560 floor, so both halves of the remembered geometry
# are used exactly as they were left.
remember_store "$G_STORE" true 60 40 900 600 true
app remember "$DATA/test.wav" --no-audio --settings-path "$G_STORE" --autoexit 0.4 \
    --dump-frame "$G/remember.bmp"
[ "$(bmp_size "$G/remember.bmp")" = 900x600 ] &&
    ok "a remembered size is the size the window opens at" ||
    fail "a remembered size is the size the window opens at" "$(bmp_size "$G/remember.bmp")"
in_file "  the position it was remembered at is kept" "$G_STORE" "\"x\": 60"

# 506 px of height is what a build before the 560 px floor left behind.  The width
# and the place are the user's own, so they come back; the height comes back at the
# floor instead of being swapped for the size the display would have given.
remember_store "$G/floor.json" true 60 40 900 506 true
app floored "$DATA/test.wav" --no-audio --settings-path "$G/floor.json" --autoexit 0.4 \
    --dump-frame "$G/floor.bmp"
[ "$(bmp_size "$G/floor.bmp")" = 900x560 ] &&
    ok "a size stored under the floor opens at the floor" ||
    fail "a size stored under the floor opens at the floor" "$(bmp_size "$G/floor.bmp")"
in_file "  and its place is kept with it" "$G/floor.json" "\"x\": 60"

remember_store "$G_STORE" false 60 40 900 600 true
app forget "$DATA/test.wav" --no-audio --settings-path "$G_STORE" --autoexit 0.4 \
    --dump-frame "$G/forget.bmp"
# The dummy driver is deliberately not measured (ui.cpp), so the size here is the
# fallback an unmeasurable display gets - not 75% of anything.
[ "$(bmp_size "$G/forget.bmp")" = 1280x720 ] &&
    ok "with the setting off, a stored size is not used" ||
    fail "with the setting off, a stored size is not used" "$(bmp_size "$G/forget.bmp")"
in_file "  and nothing about the window is written back" "$G_STORE" "\"width\": 900"

cat > "$G/fresh.json" <<'EOF'
{
  "version": 1,
  "save_speed": false,
  "save_pitch": false,
  "remember_window": true,
  "files": {}
}
EOF
app first "$DATA/test.wav" --no-audio --settings-path "$G/fresh.json" --autoexit 0.4 \
    --dump-frame "$G/first.bmp"
in_file "a session that remembers writes the window down" "$G/fresh.json" '"remember_window": true'
in_file "  with its size" "$G/fresh.json" '"width": 1280'
in_file "  and its position" "$G/fresh.json" '"has_position": true'

# 4000 is off every display the dummy driver knows about: the size is still worth
# restoring, the place is not.
remember_store "$G/offscreen.json" true 4000 40 900 600 true
app offscreen "$DATA/test.wav" --no-audio --settings-path "$G/offscreen.json" --autoexit 0.4 \
    --dump-frame "$G/offscreen.bmp"
[ "$(bmp_size "$G/offscreen.bmp")" = 900x600 ] &&
    ok "a remembered size still applies when the place does not" ||
    fail "a remembered size still applies when the place does not" "$(bmp_size "$G/offscreen.bmp")"
not_in_file "  a place off the display is not put back" "$G/offscreen.json" '"x": 4000'

echo "--- with no file picker installed"
# The assignment applies to this run only: the app looks for zenity and kdialog in
# an empty folder, and does not find either.  ZVUK_FILE_PICKER is set to nothing so
# a value left over in the environment cannot stand in for an installed tool.
PATH="$NO_DESKTOP" ZVUK_FILE_PICKER= "$APP" --no-audio --settings-path "$STORE" \
    --autoexit 0.5 --open-dialog > "$TMP/nopicker.log" 2>&1 && RC=0 || RC=$?
[ "$RC" = 0 ] && ok "still a window, still a clean exit" || fail "still a window, still a clean exit" "exit $RC"
says "the missing picker is said on the console" nopicker "No file picker found"

echo "--- $([ "$STATUS" = 0 ] && echo "app checks clean" || echo "APP CHECK FAILED")"
exit "$STATUS"
