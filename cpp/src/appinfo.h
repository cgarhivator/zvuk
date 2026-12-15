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

// kAppName in lower case: the name used where a lowercase form is wanted, i.e.
// the executable and the config directory. CMake lower-cases kAppName the same
// way when it picks the target name.
inline std::string app_slug() {
    std::string s = kAppName;
    std::transform(s.begin(), s.end(), s.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}
