// Copyright (c) 2026 Tobias Bohnen
//
// This software is released under the MIT License.
// https://opensource.org/licenses/MIT

#pragma once

#include "Common.hpp"

#include <array>
#include <optional>
#include <utility>

class view_transform {
public:
    void set_output(size_i outputSize, f64 projPlaneDist);
    void update(f64 pitch, f64 roll);

    auto is_tilted() const -> bool { return _pitchSin != 0.0 || _rollSin != 0.0; }
    auto drawing_size() const -> size_i { return _drawingSize; }
    auto draw_plane_dist() const -> f64 { return _drawPlaneDist; }
    auto proj_plane_dist() const -> f64 { return _projPlaneDist; }
    auto drawing_scale() const -> f64 { return _scale; }
    auto axis_y() const -> i32 { return _axisY; }

    void apply(task_manager& taskManager, u32 const* drawing, u32* picture) const;
    auto visible_rows(isize column) const -> std::pair<i32, i32>;
    auto to_output(screen_bounds const& bounds) const -> std::optional<screen_bounds>;

private:
    auto view_source(f64 right, f64 up) const -> point_d;

    size_i _drawingSize;
    size_i _outputSize;
    f64    _projPlaneDist {0};
    f64    _drawPlaneDist {0};
    f64    _pitchCos {1.0};
    f64    _pitchSin {0.0};
    f64    _scale {1.0};
    f64    _rollCos {1.0};
    f64    _rollSin {0.0};
    i32    _axisY {0};

    std::array<point_d, 4> _viewCorners {};
};
