// Copyright (c) 2026 Tobias Bohnen
//
// This software is released under the MIT License.
// https://opensource.org/licenses/MIT

#include "Map.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cassert>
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
    if constexpr (std::is_same_v<T, floor_cell> || std::is_same_v<T, cutout_wall>) {
        return false;
    } else if constexpr (requires { c.State; }) {
        return c.State != wall_state::Open; // doors/push walls: open = passable
    } else {
        return true;                        // normal_wall, pillar, diagonal_wall: always solid
    }
}

// Light only stops where something solid is. Walls and closed doors fill their whole cell, pillars and diagonal walls only the part they occupy,
// so a thin pillar does not shade the whole cell behind it.
static auto SegmentHitsCircle(point_d center, f64 radius, point_d a, point_d b) -> bool
{
    auto const d {b - a};
    f64 const  dd {d.length_squared()};

    f64 const  t {dd < EPSILON * EPSILON ? 0.0 : std::clamp((center - a).dot(d) / dd, 0.0, 1.0)};
    auto const nearest {a + (d * t)};
    return (nearest - center).length_squared() <= radius * radius;
}

static auto SegmentHitsSegment(point_d a, point_d b, point_d p, point_d q) -> bool
{
    auto const r {b - a};
    auto const s {q - p};
    auto const ap {p - a};
    f64 const  denom {r.cross(s)};
    if (std::abs(denom) < EPSILON) { return false; }

    f64 const t {ap.cross(s) / denom};
    f64 const u {ap.cross(r) / denom};
    return t >= 0.0 && t <= 1.0 && u >= 0.0 && u <= 1.0;
}

static auto SegmentHitsSolid(cell const& c, point_i pos, point_d a, point_d b) -> bool
{
    if (auto const* p {std::get_if<pillar>(&c)}) { return SegmentHitsCircle({pos.X + 0.5, pos.Y + 0.5}, p->Radius, a, b); }

    if (auto const* diag {std::get_if<diagonal_wall>(&c)}) {
        f64 const  cX {static_cast<f64>(pos.X)};
        f64 const  cY {static_cast<f64>(pos.Y)};
        bool const nwSe {diag->Orientation == diagonal_wall::orientation::NorthWestToSouthEast};
        return SegmentHitsSegment(a, b, {cX, nwSe ? cY : cY + 1.0}, {cX + 1.0, nwSe ? cY + 1.0 : cY});
    }

    return true;
}

map::map() = default;

void map::update(f64 dt)
{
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
    if (!_cells.size().contains(pos)) { return false; }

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
    if (!_cells.size().contains(pos)) { return tile_visibility::Hidden; }
    return _seen[pos];
}

void map::mark_visible(point_i pos)
{
    if (!_cells.size().contains(pos)) { return; }
    std::atomic_ref<tile_visibility> {_seen[pos]}.store(tile_visibility::Visible, std::memory_order_relaxed);
}

void map::reveal_map()
{
    _seen.fill(tile_visibility::Explored);
}

void map::set_size(size_i size)
{
    _cells = map_grid {size};
    _seen  = grid<tile_visibility> {size};
    _cellSlopes.resize(static_cast<usize>(size.area()));
    for (i32 y {0}; y < size.Height; ++y) {
        for (i32 x {0}; x < size.Width; ++x) { update_slopes({x, y}); }
    }
}

auto map::size() const -> size_i
{
    return _cells.size();
}

auto map::get_cell(point_i pos) const -> cell const&
{
    assert(_cells.size().contains(pos));
    return _cells[pos];
}

auto map::is_normal_wall(point_i pos) const -> bool { return _cells.size().contains(pos) && std::holds_alternative<normal_wall>(get_cell(pos)); }

// the sides and corners of a cell where a normal wall stands
auto map::wall_sides(point_i pos) const -> u8
{
    std::array<std::pair<u32, vec_i>, 8> const sides {{{WALL_N, {0, -1}},
                                                       {WALL_S, {0, 1}},
                                                       {WALL_W, {-1, 0}},
                                                       {WALL_E, {1, 0}},
                                                       {WALL_NW, {-1, -1}},
                                                       {WALL_NE, {1, -1}},
                                                       {WALL_SW, {-1, 1}},
                                                       {WALL_SE, {1, 1}}}};

    u32 result {0};
    for (auto const& [bit, step] : sides) {
        if (is_normal_wall(pos + step)) { result |= bit; }
    }

    return static_cast<u8>(result);
}

// the sides of a cell where a neighbouring floor steps up or a neighbouring ceiling steps down, measured halfway along the edge
auto map::riser_sides(point_i pos, bool isFloor) const -> u8
{
    struct side {
        u32     Bit {};
        vec_i   Step;
        point_d Edge;
    };

    std::array<side, 4> const sides {{{.Bit = WALL_N, .Step = {0, -1}, .Edge = {pos.X + 0.5, static_cast<f64>(pos.Y)}},
                                      {.Bit = WALL_S, .Step = {0, 1}, .Edge = {pos.X + 0.5, pos.Y + 1.0}},
                                      {.Bit = WALL_W, .Step = {-1, 0}, .Edge = {static_cast<f64>(pos.X), pos.Y + 0.5}},
                                      {.Bit = WALL_E, .Step = {1, 0}, .Edge = {pos.X + 1.0, pos.Y + 0.5}}}};

    auto const here {slopes_at(pos)};

    u32 result {0};
    for (auto const& [bit, step, edge] : sides) {
        auto const neighbor {pos + step};
        if (!_cells.size().contains(neighbor) || is_normal_wall(neighbor)) { continue; }

        auto const there {slopes_at(neighbor)};
        f64 const  rise {isFloor ? HeightAt(there.Floor, neighbor, edge) - HeightAt(here.Floor, pos, edge)
                                 : HeightAt(here.Ceiling, pos, edge) - HeightAt(there.Ceiling, neighbor, edge)};
        if (rise > MIN_RISER_HEIGHT) { result |= bit; }
    }

    return static_cast<u8>(result);
}

void map::set_cell(point_i pos, cell const& c)
{
    assert(_cells.size().contains(pos));
    _cells[pos]   = c;
    _lightChanged = true;
    refresh_slopes(pos);
}

auto map::surface_at(point_i pos) const -> cell_surface
{
    if (!_cells.size().contains(pos)) { return {}; }

    return std::visit([](auto const& c) -> cell_surface {
        if constexpr (requires { c.Surface; }) {
            return c.Surface;
        } else {
            return {};
        }
    },
                      get_cell(pos));
}

auto map::set_heights(point_i pos, f64 floorZ, f64 ceilingZ) -> bool
{
    assert(_cells.size().contains(pos));

    return std::visit([&](auto& c) -> bool {
        if constexpr (requires { c.Surface; }) {
            if (c.Surface.FloorZ != floorZ || c.Surface.CeilingZ != ceilingZ) {
                c.Surface.FloorZ   = floorZ;
                c.Surface.CeilingZ = ceilingZ;
                _lightChanged      = true;
                refresh_slopes(pos);
            }
            return true;
        } else {
            return false;
        }
    },
                      _cells[pos]);
}

auto map::slopes_at(point_i pos) const -> slopes
{
    if (!_cells.size().contains(pos)) { return {}; }
    return _cellSlopes[PixelIndex(_cells.size().Width, pos.X, pos.Y)];
}

// height of a vertex as seen from cells of one level: the largest absolute value wins, walls and other levels don't count
auto map::vertex_height(i32 vx, i32 vy, bool isFloor, u8 cellLevel) const -> f64
{
    f64  extremeZ {0.0};
    bool found {false};
    for (i32 cy : {vy - 1, vy}) {
        for (i32 cx : {vx - 1, vx}) {
            point_i const c {cx, cy};
            if (is_normal_wall(c)) { continue; }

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
}

void map::update_slopes(point_i pos)
{
    if (is_normal_wall(pos)) { return; } // no floor, no ceiling

    i32 const x {pos.X};
    i32 const y {pos.Y};
    u8 const  lvl {surface_at(pos).Level};
    _cellSlopes[PixelIndex(_cells.size().Width, x, y)] = {.Ceiling = {.TL = vertex_height(x, y, false, lvl), .TR = vertex_height(x + 1, y, false, lvl), .BL = vertex_height(x, y + 1, false, lvl), .BR = vertex_height(x + 1, y + 1, false, lvl)},
                                                          .Floor   = {.TL = vertex_height(x, y, true, lvl), .TR = vertex_height(x + 1, y, true, lvl), .BL = vertex_height(x, y + 1, true, lvl), .BR = vertex_height(x + 1, y + 1, true, lvl)}};
}

// a cell changes the vertices at its corners, so only the cells around it can have new slopes
void map::refresh_slopes(point_i pos)
{
    auto const mapSize {_cells.size()};
    for (i32 y {pos.Y - 1}; y <= pos.Y + 1; ++y) {
        for (i32 x {pos.X - 1}; x <= pos.X + 1; ++x) {
            if (mapSize.contains({x, y})) { update_slopes({x, y}); }
        }
    }
}

auto map::is_blocking_light(point_i pos) const -> bool
{
    if (!_cells.size().contains(pos)) { return true; }

    return std::visit([](auto&& c) -> bool { return BlocksLight(c); }, get_cell(pos));
}

auto map::has_line_of_sight(point_d from, point_d to) const -> bool
{
    return line_of_sight(from, to, std::nullopt);
}

auto map::has_line_of_sight(point3_d from, point3_d to) const -> bool
{
    return line_of_sight({from.X, from.Y}, {to.X, to.Y}, std::pair {from.Z, to.Z});
}

auto map::mid_height_at(point_d pos) const -> f64
{
    auto const cell {WorldToCell(pos)};
    auto const s {slopes_at(cell)};
    return (HeightAt(s.Floor, cell, pos) + HeightAt(s.Ceiling, cell, pos)) * 0.5;
}

auto map::line_of_sight(point_d from, point_d to, std::optional<std::pair<f64, f64>> heights) const -> bool
{
    auto const diff {to - from};
    f64 const  dist {diff.length()};
    if (dist < EPSILON) { return true; }

    // the line must stay between the floor and the ceiling of `cell` where it enters, in the middle and where it leaves, up to distance `last`
    auto const between_surfaces {[&](point_i cell, f64 entry, f64 last, bool atLight) -> bool {
        static constexpr f64 MARGIN {0.02};

        if (!heights || !_cells.size().contains(cell)) { return true; }

        auto const s {slopes_at(cell)};
        // the light itself may sit a little in a slope: the point it is at is not tested
        for (f64 const along : {entry, (entry + last) * 0.5, atLight ? entry : last}) {
            f64 const  t {std::clamp(along / dist, 0.0, 1.0)};
            auto const p {from + (diff * t)};
            f64 const  z {helper::lerp(heights->first, heights->second, t)};
            if (z < HeightAt(s.Floor, cell, p) - MARGIN || z > HeightAt(s.Ceiling, cell, p) + MARGIN) { return false; }
        }
        return true;
    }};

    auto const toCell {WorldToCell(to)};

    // the cells of both ends have no wall to test, but their floors and ceilings count: a light above a sloped ceiling is not seen from below it
    cell_walk walk {from, diff / dist};
    for (;;) {
        bool const lastCell {walk.exit() >= dist};
        if (!between_surfaces(walk.cell(), walk.entry(), std::min(walk.exit(), dist), lastCell)) { return false; }
        if (lastCell) { return true; }

        walk.advance();
        auto const cell {walk.cell()};
        if (cell == toCell) { return between_surfaces(cell, walk.entry(), dist, true); }
        if (!_cells.size().contains(cell)) { return true; }
        if (is_blocking_light(cell) && SegmentHitsSolid(get_cell(cell), cell, from, to)) { return false; }
    }
}

auto map::has_line_of_sight_from_surface(point_d surface, point_d light) const -> bool
{
    // a pillar or a diagonal wall hides the light from its own far side, which the walk from here would never test: it skips the cell it starts in
    auto const cell {WorldToCell(surface)};
    if (_cells.size().contains(cell)) {
        auto const& c {get_cell(cell)};
        if ((std::holds_alternative<pillar>(c) || std::holds_alternative<diagonal_wall>(c)) && SegmentHitsSolid(c, cell, surface, light)) { return false; }
    }

    return has_line_of_sight(surface, light);
}

auto map::terrain_blocker(point_d from, point_d to, f64 radius, f64 height, f64 z, bool flying) const -> std::optional<terrain_hit>
{
    static constexpr f64 MAX_CLIMB {0.25};

    // the cell that failed the last test, for the result
    point_i failedCell {};

    // true if `pred` holds for every cell in the bounding box of the circle at `pos`; it gets the cell and the point of it nearest to `pos`
    auto const all_cells_in_box {[&](point_d pos, auto&& pred) -> bool {
        for (i32 ty {static_cast<i32>(std::floor(pos.Y - radius))}; ty <= static_cast<i32>(std::floor(pos.Y + radius)); ++ty) {
            for (i32 tx {static_cast<i32>(std::floor(pos.X - radius))}; tx <= static_cast<i32>(std::floor(pos.X + radius)); ++tx) {
                point_d const closest {std::clamp(pos.X, static_cast<f64>(tx), tx + 1.0), std::clamp(pos.Y, static_cast<f64>(ty), ty + 1.0)};
                if (!pred({tx, ty}, closest)) { return false; }
            }
        }
        return true;
    }};

    // the same for the cells that the circle actually overlaps
    auto const all_cells_under_circle {[&](point_d pos, auto&& pred) -> bool {
        return all_cells_in_box(pos, [&](point_i cell, point_d closest) { return (pos - closest).length_squared() >= radius * radius || pred(cell, closest); });
    }};

    // no wall geometry within `radius` of `pos`, and inside the map
    auto const no_wall_at {[&](point_d pos) -> bool {
        return all_cells_in_box(pos, [&](point_i cell, point_d /* closest */) {
            failedCell = cell;
            if (!_cells.size().contains(cell)) { return false; }

            // what flies fits through the holes of a see-through wall if it is small enough
            if (auto const* cutout {std::get_if<cutout_wall>(&get_cell(cell))}; cutout && flying && cutout->Holes) { return !cutout->touches_sphere(cell, pos, z, radius); }

            auto const wall {std::visit([&](auto const& w) { return w.closest_point(cell, pos); }, get_cell(cell))};
            return !wall || (pos - *wall).length_squared() >= radius * radius;
        });
    }};

    // the move is cut into steps of half a radius, so nothing can slip between two of them
    auto const delta {to - from};
    i32 const  steps {std::max(1, static_cast<i32>(std::ceil(delta.length() / std::max(radius * 0.5, 0.001))))};
    auto const point_at {[&](i32 step) -> point_d { return from + (delta * (static_cast<f64>(step) / steps)); }};
    auto const all_steps {[&](auto&& pred) -> bool {
        for (i32 step {1}; step <= steps; ++step) {
            if (!pred(step)) { return false; }
        }
        return true;
    }};

    // every floor under the circle at `circle` is within climbing range of the floor at `footing`
    auto const floor_climbable {[&](point_d circle, point_d footing) -> bool {
        auto const footingCell {WorldToCell(footing)};
        f64 const  footingHeight {HeightAt(slopes_at(footingCell).Floor, footingCell, footing)};

        return all_cells_under_circle(circle, [&](point_i cell, point_d closest) {
            failedCell = cell;
            return std::abs(HeightAt(slopes_at(cell).Floor, cell, closest) - footingHeight) <= MAX_CLIMB;
        });
    }};

    // every cell under the circle at `circle` is at least `height` high: a walker does not squeeze under a low ceiling
    auto const has_headroom {[&](point_d circle) -> bool {
        return all_cells_under_circle(circle, [&](point_i cell, point_d closest) {
            failedCell = cell;
            auto const s {slopes_at(cell)};
            return HeightAt(s.Ceiling, cell, closest) - HeightAt(s.Floor, cell, closest) >= height;
        });
    }};

    // a flying object is a sphere centered at `centerZ`. Its center and eight points on its rim are tested against the floor and ceiling
    // of the cell they are in: a slope under the rim touches the sphere before the center sees any rise.
    auto const fits_vertically {[&](point_d pos, f64 centerZ) -> bool {
        static constexpr f64 DIAG {0.7071067811865476};

        std::array<vec_d, 9> const samples {{{0.0, 0.0}, {1.0, 0.0}, {-1.0, 0.0}, {0.0, 1.0}, {0.0, -1.0}, {DIAG, DIAG}, {DIAG, -DIAG}, {-DIAG, DIAG}, {-DIAG, -DIAG}}};

        return std::ranges::all_of(samples, [&](vec_d offset) {
            auto const p {pos + (offset * radius)};
            auto const cell {WorldToCell(p)};
            auto const s {slopes_at(cell)};
            failedCell = cell;
            return HeightAt(s.Floor, cell, p) <= centerZ - radius && HeightAt(s.Ceiling, cell, p) >= centerZ + radius;
        });
    }};

    // walls first: a flyer next to a wall also fails the floor and ceiling test, which would hide what it really hit
    if (!all_steps([&](i32 step) { return no_wall_at(point_at(step)); })) { return terrain_hit {.Kind = block_kind::Wall, .Cell = failedCell}; }

    // walkers only make moves that can be undone, otherwise the player can walk into a spot the same rule won't let them leave;
    // flyers are stopped by risers, slopes and ceilings in their way
    bool const surface_clear {all_steps([&](i32 step) {
        auto const stepEnd {point_at(step)};
        auto const stepStart {point_at(step - 1)};
        return flying ? fits_vertically(stepEnd, z) : (has_headroom(stepEnd) && floor_climbable(stepEnd, stepStart) && floor_climbable(stepStart, stepEnd));
    })};
    if (!surface_clear) { return terrain_hit {.Kind = block_kind::Surface, .Cell = failedCell}; }

    return std::nullopt;
}
