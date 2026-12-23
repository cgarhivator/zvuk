// SPDX-License-Identifier: GPL-2.0-or-later
// SPDX-FileCopyrightText: 2026 Ivan Arsic
#include "waveform.h"

#include <algorithm>
#include <cmath>
#include <limits>

int compute_columns(const std::vector<float>& samples, long first, long last,
                    int width, std::vector<ColumnExtent>& out) {
    out.assign(static_cast<size_t>(width), ColumnExtent{0.0f, 0.0f});

    long visible = last - first;
    long bucket = std::max(1L, visible / width);

    for (int x = 0; x < width; ++x) {
        long b_start = static_cast<long>(x) * bucket;
        if (b_start >= visible)
            return x;  // no data left for this column: stop drawing here
        long b_end = std::min(visible, b_start + bucket);

        float mn = std::numeric_limits<float>::max();
        float mx = std::numeric_limits<float>::lowest();
        for (long i = first + b_start; i < first + b_end; ++i) {
            float v = samples[static_cast<size_t>(i)];
            if (v < mn) mn = v;
            if (v > mx) mx = v;
        }
        out[static_cast<size_t>(x)] = ColumnExtent{mn, mx};
    }
    return width;
}
