// Copyright (c) 2026 Tobias Bohnen
//
// This software is released under the MIT License.
// https://opensource.org/licenses/MIT

#include "ViewTransform.hpp"

#include <algorithm>
#include <cmath>
#include <optional>
#include <utility>

#include "CellWalk.hpp"
#include "Common.hpp"

void view_transform::set_output(size_i outputSize, f64 projPlaneDist)
{
    _outputSize    = outputSize;
    _drawingSize   = outputSize;
    _projPlaneDist = projPlaneDist;
    _drawPlaneDist = projPlaneDist;
}

void view_transform::update(f64 pitch, f64 roll)
{
    _pitchCos = std::cos(pitch);
    _pitchSin = pitch == 0.0 ? 0.0 : std::sin(pitch);
    _rollCos  = std::cos(roll);
    _rollSin  = roll == 0.0 ? 0.0 : std::sin(roll);

    f64 halfWidth {_outputSize.Width / 2.0};
    f64 halfHeight {_outputSize.Height / 2.0};
    if (_rollSin != 0.0) {
        // a turned picture reaches as far as its corners in every direction
        halfWidth = halfHeight = std::hypot(halfWidth, halfHeight);
    }

    // pitched, the drawing is scaled down so that its widest row is no wider than the level picture
    _scale         = _pitchCos - (std::abs(_pitchSin) * (_outputSize.Height / 2.0) / _projPlaneDist);
    _drawPlaneDist = _projPlaneDist * _scale;

    f64 const f {_drawPlaneDist};
    f64 const edge {halfHeight / _projPlaneDist};

    auto const height {[&](f64 y) { return ((y * _pitchCos) + _pitchSin) / (_pitchCos - (y * _pitchSin)); }};
    auto const stretch {[&](f64 y) { return 1.0 / (_pitchCos - (y * _pitchSin)); }};

    f64 const above {f * std::max(height(edge), height(-edge))};
    f64 const below {f * -std::min(height(edge), height(-edge))};
    f64 const reach {halfWidth * _scale * std::max(stretch(edge), stretch(-edge))};

    constexpr f64 ROUNDING {1e-6}; // keeps exact sizes from growing by a row
    _axisY = static_cast<i32>(std::ceil(above - ROUNDING));

    _drawingSize.Width  = 2 * static_cast<i32>(std::ceil(reach - ROUNDING));
    _drawingSize.Height = _axisY + std::max(static_cast<i32>(std::ceil(below - ROUNDING)), 0);

    f64 const w {_outputSize.Width / 2.0};
    f64 const h {_outputSize.Height / 2.0};
    _viewCorners = {view_source(-w, h), view_source(w, h), view_source(w, -h), view_source(-w, -h)};
}

// the point of the drawing that is shown at the given offset from the center of the picture
auto view_transform::view_source(f64 right, f64 up) const -> point_d
{
    f64 const y {((up * _rollCos) - (right * _rollSin)) / _projPlaneDist};
    f64 const stretch {1.0 / std::max(_pitchCos - (y * _pitchSin), EPSILON)};
    return {(_drawingSize.Width / 2.0) + (((right * _rollCos) + (up * _rollSin)) * _scale * stretch),
            static_cast<f64>(_axisY) - (_drawPlaneDist * (((y * _pitchCos) + _pitchSin) * stretch))};
}

// the rows [first, second) of a column of the drawing that end up in the picture
auto view_transform::visible_rows(isize column) const -> std::pair<i32, i32>
{
    // one column of margin on both sides
    f64 const left {static_cast<f64>(column) - 1.0};
    f64 const right {static_cast<f64>(column) + 2.0};

    f64 top {INFINITE_DIST};
    f64 bottom {-INFINITE_DIST};
    for (usize i {0}; i < _viewCorners.size(); ++i) {
        auto const a {_viewCorners[i]};
        auto const b {_viewCorners[(i + 1) % _viewCorners.size()]};
        if (std::max(a.X, b.X) < left || std::min(a.X, b.X) > right) { continue; }

        // the part of the edge that runs through the column
        f64 from {0.0};
        f64 to {1.0};
        if (a.X != b.X) {
            f64 const atLeft {(left - a.X) / (b.X - a.X)};
            f64 const atRight {(right - a.X) / (b.X - a.X)};
            from = std::clamp(std::min(atLeft, atRight), 0.0, 1.0);
            to   = std::clamp(std::max(atLeft, atRight), 0.0, 1.0);
        }

        f64 const y0 {helper::lerp(a.Y, b.Y, from)};
        f64 const y1 {helper::lerp(a.Y, b.Y, to)};
        top    = std::min({top, y0, y1});
        bottom = std::max({bottom, y0, y1});
    }

    if (top > bottom) { return {0, 0}; }

    return {std::clamp(static_cast<i32>(std::floor(top)) - 1, 0, _drawingSize.Height),
            std::clamp(static_cast<i32>(std::ceil(bottom)) + 1, 0, _drawingSize.Height)};
}

void view_transform::apply(task_manager& taskManager, u32 const* drawing, u32* picture) const
{
    constexpr i32 SPAN {16};       // the source is exact every this many pixels and stepped in between
    constexpr f64 FIXED {65536.0}; // 16.16

    f64 const halfOutW {_outputSize.Width / 2.0};
    f64 const halfOutH {_outputSize.Height / 2.0};
    i32 const lastRow {_drawingSize.Height - 1};
    i32 const lastCol {_drawingSize.Width - 1};
    i32 const span {_rollSin == 0.0 ? _outputSize.Width : SPAN}; // without roll, a row of the picture is a row of the drawing

    taskManager.run_parallel([&](par_task const& ctx) {
        for (isize v {ctx.Start}; v < ctx.End; ++v) {
            f64 const up {halfOutH - (static_cast<f64>(v) + 0.5)};
            u32*      dst {picture + PixelIndex(_outputSize.Width, 0, v)};

            auto start {view_source(0.5 - halfOutW, up)};
            for (i32 first {0}; first < _outputSize.Width; first += span) {
                i32 const  count {std::min(span, _outputSize.Width - first)};
                auto const end {view_source(first + count + 0.5 - halfOutW, up)};

                i32       col {static_cast<i32>(start.X * FIXED)};
                i32       row {static_cast<i32>(start.Y * FIXED)};
                i32 const colStep {static_cast<i32>((end.X - start.X) * FIXED / count)};
                i32 const rowStep {static_cast<i32>((end.Y - start.Y) * FIXED / count)};

                for (i32 u {first}; u < first + count; ++u) {
                    dst[u] = drawing[PixelIndex(_drawingSize.Width, std::clamp(col >> 16, 0, lastCol), std::clamp(row >> 16, 0, lastRow))];
                    col += colStep;
                    row += rowStep;
                }

                start = end;
            }
        }
    },
                             _outputSize.Height);
}

// where a rectangle of the drawing lands on the picture
auto view_transform::to_output(screen_bounds const& bounds) const -> std::optional<screen_bounds>
{
    f64 const f {_projPlaneDist};

    f64 left {INFINITE_DIST};
    f64 right {-INFINITE_DIST};
    f64 top {INFINITE_DIST};
    f64 bottom {-INFINITE_DIST};
    for (auto const& [px, py] : {std::pair {bounds.Left, bounds.Top}, std::pair {bounds.Right, bounds.Top}, std::pair {bounds.Left, bounds.Bottom}, std::pair {bounds.Right, bounds.Bottom}}) {
        f64 const side {(px - (_drawingSize.Width / 2.0)) / _drawPlaneDist};
        f64 const rise {(_axisY - py) / _drawPlaneDist};
        f64 const depth {std::max(_pitchCos + (rise * _pitchSin), EPSILON)};

        f64 const level {f * side / depth};
        f64 const lift {f * ((rise * _pitchCos) - _pitchSin) / depth};
        f64 const x {(_outputSize.Width / 2.0) + (level * _rollCos) - (lift * _rollSin)};
        f64 const y {(_outputSize.Height / 2.0) - (level * _rollSin) - (lift * _rollCos)};
        left   = std::min(left, x);
        right  = std::max(right, x);
        top    = std::min(top, y);
        bottom = std::max(bottom, y);
    }

    screen_bounds result {bounds};
    result.Left   = std::clamp(static_cast<i32>(std::floor(left)), 0, _outputSize.Width);
    result.Right  = std::clamp(static_cast<i32>(std::ceil(right)), 0, _outputSize.Width);
    result.Top    = std::clamp(static_cast<i32>(std::floor(top)), 0, _outputSize.Height);
    result.Bottom = std::clamp(static_cast<i32>(std::ceil(bottom)), 0, _outputSize.Height);

    if (result.Right <= result.Left || result.Bottom <= result.Top) { return std::nullopt; } // only in the part of the drawing that the picture does not show

    return result;
}
