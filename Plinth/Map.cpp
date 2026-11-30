// Copyright (c) 2026 Tobias Bohnen
//
// This software is released under the MIT License.
// https://opensource.org/licenses/MIT

#include "Map.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <optional>
#include <type_traits>
#include <utility>
#include <variant>

#include "CellWalk.hpp"
#include "Common.hpp"
#include "Walls.hpp"

template <typename T>
static auto BlocksLight(T const& c) -> bool
{
    if constexpr (std::is_same_v<T, floor_cell>) {
        return false;
    } else if constexpr (requires { c.State; }) {
        return c.State != wall_state::Open; // doors/push walls: open = passable
    } else {
        return true;                        // normal_wall, obstacle, diagonal_wall: always solid
    }
}

// Light only stops where something solid is. Walls and closed doors fill their whole cell, obstacles and diagonal walls only the part they occupy,
// so a thin pillar does not shade the whole cell behind it.
static auto SegmentHitsRect(rect_d const& r, point_d a, point_d b) -> bool
{
    point_d const d {b.X - a.X, b.Y - a.Y};
    f64           tMin {0.0};
    f64           tMax {1.0};

    auto const slab {[&](f64 origin, f64 dir, f64 lo, f64 hi) -> bool {
        if (std::abs(dir) < EPSILON) { return origin >= lo && origin <= hi; }

        f64 t0 {(lo - origin) / dir};
        f64 t1 {(hi - origin) / dir};
        if (t0 > t1) { std::swap(t0, t1); }
        tMin = std::max(tMin, t0);
        tMax = std::min(tMax, t1);
        return tMin <= tMax;
    }};

    return slab(a.X, d.X, r.left(), r.right()) && slab(a.Y, d.Y, r.top(), r.bottom());
}

static auto SegmentHitsEllipse(rect_d const& r, point_d a, point_d b) -> bool
{
    point_d const center {r.center()};
    auto const [ra, rb] {r.local_center()};
    if (ra <= 0.0 || rb <= 0.0) { return false; }

    // in the space where the ellipse is the unit circle
    point_d const ua {(a.X - center.X) / ra, (a.Y - center.Y) / rb};
    point_d const ub {(b.X - center.X) / ra, (b.Y - center.Y) / rb};
    point_d const d {ub.X - ua.X, ub.Y - ua.Y};
    f64 const     dd {(d.X * d.X) + (d.Y * d.Y)};

    f64 const     t {dd < EPSILON * EPSILON ? 0.0 : std::clamp(-((ua.X * d.X) + (ua.Y * d.Y)) / dd, 0.0, 1.0)};
    point_d const nearest {ua.X + (t * d.X), ua.Y + (t * d.Y)};
    return (nearest.X * nearest.X) + (nearest.Y * nearest.Y) <= 1.0;
}

static auto SegmentHitsSegment(point_d a, point_d b, point_d p, point_d q) -> bool
{
    auto const cross {[](point_d u, point_d v) { return (u.X * v.Y) - (u.Y * v.X); }};

    point_d const r {b.X - a.X, b.Y - a.Y};
    point_d const s {q.X - p.X, q.Y - p.Y};
    point_d const ap {p.X - a.X, p.Y - a.Y};
    f64 const     denom {cross(r, s)};
    if (std::abs(denom) < EPSILON) { return false; }

    f64 const t {cross(ap, s) / denom};
    f64 const u {cross(ap, r) / denom};
    return t >= 0.0 && t <= 1.0 && u >= 0.0 && u <= 1.0;
}

static auto SegmentHitsSolid(cell const& c, point_i pos, point_d a, point_d b) -> bool
{
    if (auto const* obs {std::get_if<obstacle>(&c)}) {
        return std::ranges::any_of(obs->Shapes, [&](obstacle_shape const& shape) {
            rect_d r {shape.LocalBounds};
            r.move_by(pos);
            return shape.IsRound ? SegmentHitsEllipse(r, a, b) : SegmentHitsRect(r, a, b);
        });
    }

    if (auto const* diag {std::get_if<diagonal_wall>(&c)}) {
        f64 const  cX {static_cast<f64>(pos.X)};
        f64 const  cY {static_cast<f64>(pos.Y)};
        bool const nwSe {diag->Orientation == diagonal_wall::orientation::NorthWestToSouthEast};
        return SegmentHitsSegment(a, b, {cX, nwSe ? cY : cY + 1.0}, {cX + 1.0, nwSe ? cY + 1.0 : cY});
    }

    return true;
}

map::map()
{
    _cellSlopes.resize(static_cast<usize>(MAP_WIDTH) * MAP_HEIGHT);
}

void map::update(f64 dt)
{
    prepare_slopes();

    // fade vision
    for (auto& s : _seen) {
        if (s == tile_visibility::Visible) { s = tile_visibility::Explored; }
    }

    for (auto& cell : _cells) {
        std::visit([&](auto&& w) {
            if constexpr (requires { w.update(dt); }) {
                bool const blocked {BlocksLight(w)};
                w.update(dt);
                if (BlocksLight(w) != blocked) { _lightChanged = true; }
            }
        },
                   cell);
    }
}

auto map::light_changed() -> bool
{
    return std::exchange(_lightChanged, false);
}

auto map::toggle_wall(point_i pos) -> bool
{
    return std::visit(
        [this](auto&& w) {
            if constexpr (requires { w.toggle(); }) {
                w.toggle();
                _lightChanged = true;
                return true;
            } else {
                return false;
            }
        },
        _cells[pos]);
}

auto map::get_visibility(point_i pos) const -> tile_visibility
{
    if (!map_grid::Size.contains(pos)) { return tile_visibility::Hidden; }
    return _seen[pos];
}

void map::mark_visible(point_i pos)
{
    if (!map_grid::Size.contains(pos)) { return; }
    std::atomic_ref<tile_visibility> {_seen[pos]}.store(tile_visibility::Visible, std::memory_order_relaxed);
}

void map::reveal_map()
{
    _seen.fill(tile_visibility::Explored);
}

auto map::get_cell(point_i pos) const -> cell const&
{
    return _cells[pos];
}

void map::set_cell(point_i pos, cell const& c)
{
    _cells[pos]  = c;
    _slopesDirty = true;
}

auto map::surface_at(point_i pos) const -> cell_surface
{
    if (!map_grid::Size.contains(pos)) { return {}; }

    return std::visit([](auto const& c) -> cell_surface {
        if constexpr (requires { c.Surface; }) {
            return c.Surface;
        } else {
            return {};
        }
    },
                      get_cell(pos));
}

auto map::slopes_at(point_i pos) const -> slopes
{
    if (!map_grid::Size.contains(pos)) { return {}; }
    return _cellSlopes[PixelIndex(MAP_WIDTH, pos.X, pos.Y)];
}

void map::prepare_slopes()
{
    if (!_slopesDirty) { return; }
    _slopesDirty = false;

    // height of a vertex as seen from cells of one level: the largest absolute value wins, walls and other levels don't count
    auto const vertex_height {[&](i32 vx, i32 vy, bool isFloor, u8 cellLevel) -> f64 {
        f64  extremeZ {0.0};
        bool found {false};
        for (i32 cy : {vy - 1, vy}) {
            for (i32 cx : {vx - 1, vx}) {
                point_i const c {cx, cy};
                if (!map_grid::Size.contains(c) || std::holds_alternative<normal_wall>(get_cell(c))) { continue; }

                auto const surface {surface_at(c)};
                if (surface.Level != cellLevel) { continue; }

                f64 const z {isFloor ? surface.FloorZ : surface.CeilingZ};
                if (!found || std::abs(z) > std::abs(extremeZ) || (std::abs(z) == std::abs(extremeZ) && z > extremeZ)) {
                    extremeZ = z;
                    found    = true;
                }
            }
        }
        return extremeZ;
    }};

    for (i32 y {0}; y < MAP_HEIGHT; ++y) {
        for (i32 x {0}; x < MAP_WIDTH; ++x) {
            point_i const c {x, y};
            if (std::holds_alternative<normal_wall>(get_cell(c))) { continue; } // no floor, no ceiling

            u8 const lvl {surface_at(c).Level};
            _cellSlopes[PixelIndex(MAP_WIDTH, x, y)] = {.Ceiling = {.TL = vertex_height(x, y, false, lvl), .TR = vertex_height(x + 1, y, false, lvl), .BL = vertex_height(x, y + 1, false, lvl), .BR = vertex_height(x + 1, y + 1, false, lvl)},
                                                        .Floor   = {.TL = vertex_height(x, y, true, lvl), .TR = vertex_height(x + 1, y, true, lvl), .BL = vertex_height(x, y + 1, true, lvl), .BR = vertex_height(x + 1, y + 1, true, lvl)}};
        }
    }
}

auto map::is_blocking_light(point_i pos) const -> bool
{
    if (!map_grid::Size.contains(pos)) { return true; }

    return std::visit([](auto&& c) -> bool { return BlocksLight(c); }, get_cell(pos));
}

auto map::has_line_of_sight(point_d from, point_d to) const -> bool
{
    point_d const diff {to - from};
    f64 const     dist {diff.length()};
    if (dist < EPSILON) { return true; }

    auto const toCell {WorldToCell(to)};

    cell_walk walk {from, diff / dist};
    for (;;) {
        if (walk.exit() >= dist) { return true; }

        walk.advance();
        auto const cell {walk.cell()};
        if (cell == toCell) { return true; }
        if (!map_grid::Size.contains(cell)) { return true; }
        if (is_blocking_light(cell) && SegmentHitsSolid(get_cell(cell), cell, from, to)) { return false; }
    }
}

auto map::has_line_of_sight_from_surface(point_d surface, point_d light) const -> bool
{
    // an obstacle or a diagonal wall hides the light from its own far side, which the walk from here would never test: it skips the cell it starts in
    auto const cell {WorldToCell(surface)};
    if (map_grid::Size.contains(cell)) {
        auto const& c {get_cell(cell)};
        if ((std::holds_alternative<obstacle>(c) || std::holds_alternative<diagonal_wall>(c)) && SegmentHitsSolid(c, cell, surface, light)) { return false; }
    }

    return has_line_of_sight(surface, light);
}

auto map::closest_point_on_wall(point_i cellPos, point_d pos) const -> std::optional<point_d>
{
    return std::visit([&](auto const& w) { return w.closest_point(cellPos, pos); }, get_cell(cellPos));
}
