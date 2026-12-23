// SPDX-License-Identifier: GPL-2.0-or-later
// SPDX-FileCopyrightText: 2026 Ivan Arsic
// Harness for src/filepicker.cpp: which picker tool is found, the command it is
// given, how its answer is read back, and the folder the dialog starts in.
//
// The desktop tools are stood in for by scripts the shell harness writes in its
// temp folder, so this runs headless on any machine.
//
//   t_pick tool                    the picker that would be used (empty: none)
//   t_pick pick <start_dir> <title> ask for a file, print the answer (empty: cancel)
//   t_pick dir <path>              the folder a file path lives in
#include <cstdio>
#include <string>

#include "filepicker.h"

int main(int argc, char** argv) {
    const std::string cmd = argc > 1 ? argv[1] : "";
    std::string out;

    if (cmd == "tool") {
        out = picker_tool();
    } else if (cmd == "pick") {
        if (argc < 4) {
            std::fprintf(stderr, "t_pick: pick needs a start directory and a title\n");
            return 2;
        }
        out = pick_audio_file(argv[2], argv[3]);
    } else if (cmd == "dir") {
        if (argc < 3) {
            std::fprintf(stderr, "t_pick: dir needs a path\n");
            return 2;
        }
        out = directory_of(argv[2]);
    } else {
        std::fprintf(stderr, "usage: t_pick tool|pick <start_dir> <title>|dir <path>\n");
        return 2;
    }

    std::printf("%s\n", out.c_str());
    return 0;
}
