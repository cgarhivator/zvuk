// SPDX-License-Identifier: GPL-2.0-or-later
// SPDX-FileCopyrightText: 2026 Ivan Arsic
#pragma once

#include <algorithm>
#include <cctype>
#include <string>

// The product name, in one place. Change this line and everything follows:
//
//   * the window title, "Zvuk - <file>" (see Ui::Ui)
//   * the executable name: cpp/CMakeLists.txt reads kAppName out of this file
//     and lower-cases it, so the binary becomes `zvuk`
//   * the config folder: ~/.config/zvuk/settings.json (see Settings::default_path)
//
inline constexpr const char* kAppName = "Zvuk";

// The version, in the same spirit: one line, and the things that need it read it.
//
//   * the label the window draws above its "Press F1 for help" hint, which is how
//     a screenshot says which build it came from (see Ui::draw)
//   * cpp/appimage.sh, which names builds after `git describe` and compares that
//     name with this line, so the two cannot quietly drift apart
//
// Bump it together with the git tag, which is what the release is named after.
inline constexpr const char* kAppVersion = "0.7";

// The copyright holder's name, printed under the version label so a screenshot
// carries the same attribution the SPDX headers and LICENSE carry.
inline constexpr const char* kAppAuthor = "Ivan Arsic";

// kAppName in lower case: the name used where a lowercase form is wanted, i.e.
// the executable and the config directory. CMake lower-cases kAppName the same
// way when it picks the target name.
inline std::string app_slug() {
    std::string s = kAppName;
    std::transform(s.begin(), s.end(), s.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}
