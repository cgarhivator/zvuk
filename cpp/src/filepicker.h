// SPDX-License-Identifier: GPL-2.0-or-later
// SPDX-FileCopyrightText: 2026 Ivan Arsic
#pragma once

#include <string>

// The folder a file path lives in, absolute ("" when it cannot be worked out).
// This is what the picker is asked to start in.
std::string directory_of(const std::string& file_path);

// Asks the desktop for a file.  On Windows that is the common open dialog
// (GetOpenFileNameW, linked through comdlg32).  Everywhere else it is the
// desktop's own picker as a subprocess: zenity (GTK) first, then kdialog (KDE).
// Returns the chosen path, or "" when the user cancelled, the tool failed, or no
// picker tool is installed.
//
//   start_dir  folder the picker opens in; "" leaves the choice to the tool.
//   title      label of the dialog.
//
// A subprocess rather than a library on Linux, so nothing new is linked: the two
// tools are what GTK and KDE desktops already ship.  $ZVUK_FILE_PICKER overrides
// the lookup with a program name or an absolute path, which is also how the tests
// supply a fake picker.  Any file can be picked: the decoder probes the format
// whatever the extension says.
std::string pick_audio_file(const std::string& start_dir, const std::string& title);

// The picker that would be used, for messages and tests: "" when there is none.
std::string picker_tool();
