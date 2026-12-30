// Copyright (c) 2026 Tobias Bohnen
//
// This software is released under the MIT License.
// https://opensource.org/licenses/MIT

#pragma once

#include "Common.hpp"

#include <vector>

// The pixels and depths that a frame is drawn into.
struct draw_buffer {
    size_i           Size;
    std::vector<u32> Pixels;
    std::vector<f64> WallDepth;   // by column
    std::vector<f64> ObjectDepth; // by pixel

    void reset(size_i size)
    {
        Size = size;
        Pixels.assign(static_cast<usize>(size.area()), 0);
        WallDepth.assign(static_cast<usize>(size.Width), 0.0);
        ObjectDepth.assign(static_cast<usize>(size.area()), 0.0);
    }

    void fit(size_i size)
    {
        Size = size;

        usize const area {static_cast<usize>(size.area())};
        if (Pixels.size() < area) {
            Pixels.resize(area);
            ObjectDepth.resize(area);
        }
        if (WallDepth.size() < static_cast<usize>(size.Width)) { WallDepth.resize(static_cast<usize>(size.Width)); }
    }

    auto is_hidden(isize column, usize pixel, f64 depth) const -> bool { return depth >= WallDepth[column] || depth >= ObjectDepth[pixel]; }
};
