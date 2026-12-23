// SPDX-License-Identifier: GPL-2.0-or-later
// SPDX-FileCopyrightText: 2026 Ivan Arsic
#include "filepicker.h"

#ifndef _WIN32
#include <unistd.h>
#endif

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string>

#ifdef _WIN32
// windows.h first: commdlg.h is not self-contained, it uses the base types and
// macros windows.h pulls in.
#include <windows.h>
#include <commdlg.h>
#endif

namespace {

#ifndef _WIN32

// Set this to a program name or an absolute path to use another picker.
constexpr const char* kEnvOverride = "ZVUK_FILE_PICKER";

// Checked in this order.  GTK and KDE desktops ship one of them, and the two
// argument styles below cover both.
constexpr const char* kTools[] = {"zenity", "kdialog"};

bool is_executable(const std::string& path) {
    return !path.empty() && access(path.c_str(), X_OK) == 0;
}

// An absolute path is used as it stands; a bare name is looked up on $PATH.
std::string find_program(const std::string& name) {
    if (name.find('/') != std::string::npos)
        return is_executable(name) ? name : std::string();
    if (name.empty())
        return {};

    const char* env = std::getenv("PATH");
    std::string path = (env && *env) ? env : "/usr/local/bin:/usr/bin:/bin";
    size_t start = 0;
    while (start <= path.size()) {
        size_t end = path.find(':', start);
        const bool last = end == std::string::npos;
        if (!last || end > start) {
            std::string dir = path.substr(start, last ? std::string::npos : end - start);
            if (!dir.empty() && dir.back() != '/')
                dir += '/';
            if (is_executable(dir + name))
                return dir + name;
        }
        if (last)
            break;
        start = end + 1;
    }
    return {};
}

// The picker to run: the override when it resolves, otherwise the first tool
// found on $PATH.  "" when neither works.
std::string resolve_tool() {
    if (const char* over = std::getenv(kEnvOverride); over && *over)
        return find_program(over);
    for (const char* name : kTools) {
        std::string found = find_program(name);
        if (!found.empty())
            return found;
    }
    return {};
}

// One value as a /bin/sh word.  Everything that comes out of a settings file or
// a dialog is quoted, so no path or title can be read as shell syntax.
std::string shell_quote(const std::string& s) {
    std::string out = "'";
    for (char c : s) {
        if (c == '\'')
            out += "'\\''";   // close, escaped quote, reopen
        else
            out += c;
    }
    return out + "'";
}

// zenity --file-selection --title=... --filename=<dir>/
// kdialog  --title ... --getopenfilename <dir>
// kdialog is recognised by name; anything else gets the zenity style.
std::string command_for(const std::string& tool, const std::string& start_dir,
                        const std::string& title) {
    const std::string base = std::filesystem::path(tool).filename().string();
    std::string cmd = shell_quote(tool);
    if (base.find("kdialog") != std::string::npos) {
        cmd += " --title " + shell_quote(title);
        if (!start_dir.empty())
            cmd += " --getopenfilename " + shell_quote(start_dir);
        else
            cmd += " --getopenfilename";
    } else {
        cmd += " --file-selection --title=" + shell_quote(title);
        if (!start_dir.empty())
            cmd += " --filename=" + shell_quote(start_dir + "/");
    }
    return cmd + " 2>/dev/null";
}

// The dialog's answer is one path on its stdout.  A cancelled or failed dialog
// answers nothing and exits non-zero.
std::string run_command(const std::string& cmd) {
    FILE* pipe = popen(cmd.c_str(), "r");
    if (!pipe)
        return {};

    char buf[4096];
    std::string out;
    if (std::fgets(buf, sizeof buf, pipe))
        out = buf;
    const int status = pclose(pipe);

    while (!out.empty() && (out.back() == '\n' || out.back() == '\r'))
        out.pop_back();
    if (status != 0)
        return {};   // cancelled, or the tool could not run
    return out;
}

#else  // _WIN32

// Windows has its own open dialog, so nothing is looked up on $PATH and no
// command line is built.  What has to be handled instead is the encoding: the
// API is the wide-character one, while every path in this program is UTF-8.
std::wstring utf8_to_wide(const std::string& s) {
    if (s.empty())
        return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(),
                                      static_cast<int>(s.size()), nullptr, 0);
    if (n <= 0)
        return {};
    std::wstring out(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()),
                        out.data(), n);
    return out;
}

std::string wide_to_utf8(const wchar_t* w) {
    if (!w)
        return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr);
    if (n <= 0)
        return {};
    // n counts the terminating NUL, which is not part of the returned path.
    std::string out(static_cast<size_t>(n - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w, -1, out.data(), n, nullptr, nullptr);
    return out;
}

// Room for the answer.  Windows caps a full path far below this, so a chosen
// file can never be cut short by the buffer.
constexpr DWORD kMaxPathChars = 4096;

// The filter block: pairs of description and pattern, ended by an empty pair.
// Only the two formats src/decoder.cpp can read are offered, then everything.
const wchar_t* const kFilter =
    L"Audio files\0*.mp3;*.wav\0All files\0*.*\0";

#endif  // _WIN32

}  // namespace

std::string directory_of(const std::string& file_path) {
    if (file_path.empty())
        return {};

    // Made absolute and tidy ("a/../b" becomes "b"), because the result goes in
    // the settings file and is handed back to the picker as a starting folder.
    std::error_code ec;
    std::filesystem::path dir = std::filesystem::weakly_canonical(file_path, ec).parent_path();
    if (ec)
        dir = std::filesystem::path(file_path).parent_path();   // no cwd to anchor against
    if (dir.empty() || !std::filesystem::is_directory(dir, ec))
        return {};
    return dir.string();
}

std::string picker_tool() {
#ifdef _WIN32
    // The common dialog is part of Windows, so it is always there.  The name is
    // what the caller prints when it wants to say which picker it used.
    return "GetOpenFileNameW";
#else
    return resolve_tool();
#endif
}

std::string pick_audio_file(const std::string& start_dir, const std::string& title) {
#ifdef _WIN32
    // The dialog is wide-character, the rest of the program speaks UTF-8.
    const std::wstring dir = utf8_to_wide(start_dir);
    const std::wstring window_title = utf8_to_wide(title);

    wchar_t chosen[kMaxPathChars] = {0};
    OPENFILENAMEW dialog = {};
    dialog.lStructSize = sizeof dialog;
    dialog.lpstrFilter = kFilter;
    dialog.lpstrFile = chosen;
    dialog.nMaxFile = kMaxPathChars;
    dialog.lpstrInitialDir = dir.empty() ? nullptr : dir.c_str();
    dialog.lpstrTitle = window_title.empty() ? nullptr : window_title.c_str();
    dialog.Flags = OFN_EXPLORER | OFN_PATHMUSTEXIST | OFN_FILEMUSTEXIST |
                   OFN_HIDEREADONLY | OFN_ENABLESIZING;

    // A cancelled dialog returns false without a useful error code, which is the
    // same "no answer" the POSIX branch gives for a closed zenity window.
    if (!GetOpenFileNameW(&dialog))
        return {};
    return wide_to_utf8(chosen);
#else
    // A NUL would silently cut the command short: refuse instead.
    if (title.find('\0') != std::string::npos || start_dir.find('\0') != std::string::npos)
        return {};

    const std::string tool = resolve_tool();
    if (tool.empty()) {
        std::fprintf(stderr, "No file picker found: install zenity or kdialog, or set %s\n",
                     kEnvOverride);
        return {};
    }
    return run_command(command_for(tool, start_dir, title));
#endif
}
