// SPDX-License-Identifier: GPL-2.0-or-later
// SPDX-FileCopyrightText: 2026 Ivan Arsic
// Single translation unit that instantiates the header-only vendored libs.
#define MINIAUDIO_IMPLEMENTATION
#define MINIMP3_IMPLEMENTATION
#define DR_WAV_IMPLEMENTATION

#include "miniaudio.h"
#include "minimp3.h"
#include "minimp3_ex.h"
#include "dr_wav.h"
