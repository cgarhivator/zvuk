// SPDX-License-Identifier: GPL-2.0-or-later
// SPDX-FileCopyrightText: 2026 Ivan Arsic
#pragma once

#include <vector>

struct ColumnExtent {
    float min;
    float max;
};

// Per-pixel min/max of samples[first, last) split into `width` equal buckets.
// Returns the number of valid columns; columns beyond the end of the data are
// left unfilled (the caller draws only that many).
int compute_columns(const std::vector<float>& samples, long first, long last,
                    int width, std::vector<ColumnExtent>& out);
