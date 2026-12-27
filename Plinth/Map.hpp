// Copyright (c) 2026 Tobias Bohnen
//
// This software is released under the MIT License.
// https://opensource.org/licenses/MIT

#pragma once

#include <algorithm>
#include <optional>
#include <utility>
#include <vector>

#include "Common.hpp"
#include "Walls.hpp"

struct slope {
    f64 TL {0};
    f64 TR {0};
    f64 BL {0};
    f64 BR {0};
};

struct slopes {
    slope Ceiling;
    slope Floor;
};

constexpr auto HeightAt(slope const& slope, point_i cell, point_d const& pos) -> f64
{
    f64 const dx {std::clamp(pos.X - cell.X, 0.0, 1.0)};
    f64 const dy {std::clamp(pos.Y - cell.Y, 0.0, 1.0)};
    return (slope.TL * (1.0 - dx) * (1.0 - dy)) + (slope.TR * dx * (1.0 - dy)) + (slope.BL * (1.0 - dx) * dy) + (slope.BR * dx * dy);
}

inline constexpr f64 MIN_RISER_HEIGHT {1e-4};

inline constexpr u32 WALL_N {1u << 0};
inline constexpr u32 WALL_S {1u << 1};
inline constexpr u32 WALL_W {1u << 2};
inline constexpr u32 WALL_E {1u << 3};
inline constexpr u32 WALL_NW {1u << 4};
inline constexpr u32 WALL_NE {1u << 5};
inline constexpr u32 WALL_SW {1u << 6};
inline constexpr u32 WALL_SE {1u << 7};

enum class tile_visibility : u8 {
    Hidden,  // Never seen
    Visible, // Seen in the current frame / FOV
    Explored // Seen before, but currently out of view (memory)
};

enum class block_kind : u8 {
    Wall,    // wall, door, pillar or the edge of the map
    Surface, // floor, ceiling or riser in the way
    Object   // another solid object
};

// what a move ran into and where: the cell of the wall, floor or ceiling in the way (outside the map at its edge)
struct terrain_hit {
    block_kind Kind {block_kind::Wall};
    point_i    Cell {};
};

class map {
public:
    map();

    void update(f64 dt);

    auto light_changed() -> bool;

    auto get_cell(point_i pos) const -> cell const&;
    auto is_normal_wall(point_i pos) const -> bool;
    auto wall_sides(point_i pos) const -> u8;
    auto riser_sides(point_i pos, bool isFloor) const -> u8;
    void set_cell(point_i pos, cell const& c);
    auto toggle_wall(point_i pos) -> bool;

    auto surface_at(point_i pos) const -> cell_surface;
    auto set_heights(point_i pos, f64 floorZ, f64 ceilingZ) -> bool;
    auto slopes_at(point_i pos) const -> slopes;

    auto is_blocking_light(point_i pos) const -> bool;
    auto has_line_of_sight(point_d from, point_d to) const -> bool;
    auto has_line_of_sight(point3_d from, point3_d to) const -> bool;
    auto mid_height_at(point_d pos) const -> f64;
    auto has_line_of_sight_from_surface(point_d surface, point_d light) const -> bool;

    auto terrain_blocker(point_d from, point_d to, f64 radius, f64 height, f64 z, bool flying) const -> std::optional<terrain_hit>;

    auto get_visibility(point_i pos) const -> tile_visibility;
    void mark_visible(point_i pos);
    void reveal_map();

    auto size() const -> size_i;
    void set_size(size_i size);

private:
    auto vertex_height(i32 vx, i32 vy, bool isFloor, u8 cellLevel) const -> f64;
    void update_slopes(point_i pos);
    void refresh_slopes(point_i pos);
    auto line_of_sight(point_d from, point_d to, std::optional<std::pair<f64, f64>> heights) const -> bool;

    map_grid              _cells;
    grid<tile_visibility> _seen;

    std::vector<slopes> _cellSlopes;
    bool                _lightChanged {false};
};
