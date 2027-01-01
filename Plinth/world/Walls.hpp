// Copyright (c) 2026 Tobias Bohnen
//
// This software is released under the MIT License.
// https://opensource.org/licenses/MIT

#pragma once

#include "Common.hpp"

#include <array>
#include <optional>
#include <utility>
#include <variant>

////////////////////////////////////////////////////////////

enum class wall_state : u8 {
    Closed  = 0,
    Opening = 1,
    Open    = 2,
    Closing = 3
};

// the face that a hit lands on, which is what decals stick to
struct wall_face {
    vec_i Normal {};   // toward the viewer, like (1, 0) or (1, -1); (0, 0) for a round face
    f64   Along {0.0}; // world units along the face, measured on the wall; round a round face
    f64   Wrap {0.0};  // where a round face comes round to its start, 0: it does not
};

struct wall_hit {
    f64 Distance {0.0}; // ray parameter t at the intersection
    f64 SegmentT {0.0}; // 0..1 across the hit surface, for texture X coordinate

    i32       Texture {0};
    wall_face Face {};
};

struct cell_intersect {
    point_i Cell;
    point_d RayOrigin;
    vec_d   RayDir;
    bool    Side {false};
    f64     Distance {0};
};

////////////////////////////////////////////////////////////

// what a cell shows and does on its floor and ceiling, whatever the cell is
struct cell_surface {
    i32 FloorTexture {INVALID_INDEX};
    i32 CeilingTexture {INVALID_INDEX};
    f64 FloorReflectivity {0.0};
    f64 FloorZ {0.0};
    f64 CeilingZ {1.0};
    u8  Motes {0};
    u8  Level {0};

    f64   FloorEmissive {0.0};  // 0: lit by the lights of the level, 1: glows by itself
    f64   FloorGlowRange {0.0}; // cells: how far an emissive floor lights its surroundings; 0: not at all
    color FloorGlowColor {colors::White};
    bool  FloorSelfGlow {false};
};

////////////////////////////////////////////////////////////

// Every cell type answers closest_point(): the point of its solid geometry nearest to `pos`, for the cell at `cellPos`.
// Nothing for cells without any (floors, open doors).

struct floor_cell {
    cell_surface Surface {};

    auto intersect(cell_intersect const& ci) const -> std::optional<wall_hit>;
    auto closest_point(point_i cellPos, point_d pos) const -> std::optional<point_d>;
};

struct normal_wall {
    i32 Texture {0};

    auto intersect(cell_intersect const& ci) const -> std::optional<wall_hit>;
    auto closest_point(point_i cellPos, point_d pos) const -> std::optional<point_d>;
};

struct door_wall {
    enum class orientation : u8 {
        BlocksNorthSouth, // door slab runs east-west, at y = cellY + 0.5
        BlocksEastWest    // door slab runs north-south, at x = cellX + 0.5
    };

    wall_state State {wall_state::Closed};
    f64        Timer {0.0}; // 0 = closed, 1 = fully open

    orientation Orientation {orientation::BlocksNorthSouth};

    i32          Texture {0};
    i32          FrameTexture {0};
    cell_surface Surface {};

    auto intersect(cell_intersect const& ci) const -> std::optional<wall_hit>;
    auto closest_point(point_i cellPos, point_d pos) const -> std::optional<point_d>;
    void update(f64 dt);
    void toggle();

    static constexpr f64 OpenSpeed {1.5};
};

struct push_wall {
    wall_state State {wall_state::Closed};
    f64        Timer {0.0}; // 0 = closed, 1 = fully open

    point_i PushDirection {0, 0};

    i32          Texture {0};
    cell_surface Surface {};

    auto intersect(cell_intersect const& ci) const -> std::optional<wall_hit>;
    auto closest_point(point_i cellPos, point_d pos) const -> std::optional<point_d>;
    void update(f64 dt);
    void toggle();

    static constexpr f64 OpenSpeed {1.5};
};

struct pillar {
    f64 Radius {0.25}; // a round column in the middle of its cell

    i32          Texture {0};
    cell_surface Surface {};

    auto intersect(cell_intersect const& ci) const -> std::optional<wall_hit>;
    auto closest_point(point_i cellPos, point_d pos) const -> std::optional<point_d>;
};

struct diagonal_wall {
    enum class orientation : u8 {
        NorthWestToSouthEast,
        SouthWestToNorthEast
    };

    orientation Orientation {orientation::NorthWestToSouthEast};

    i32          Texture {0};
    cell_surface Surface {};

    auto intersect(cell_intersect const& ci) const -> std::optional<wall_hit>;
    auto closest_point(point_i cellPos, point_d pos) const -> std::optional<point_d>;
};

// which texels of a wall texture are holes: by row, a set bit per column
using hole_mask = std::array<u64, WALL_SIZE.Height>;

// the stretch of a ray that lies inside a slab
struct slab_span {
    f64   In {0.0};
    f64   Out {0.0};
    vec_i Normal {}; // of the side the ray enters through
};

// a slab through the middle of its cell that can be looked through where its texture is magenta; the holes go through its whole thickness
struct cutout_wall {
    using orientation = door_wall::orientation;

    orientation Orientation {orientation::BlocksNorthSouth};
    f64         Thickness {0.125}; // cells

    i32          Texture {0};
    cell_surface Surface {};

    hole_mask const* Holes {nullptr}; // those of Texture, for what flies through them; without them the slab is solid

    auto span(cell_intersect const& ci) const -> std::optional<slab_span>;
    auto intersect(cell_intersect const& ci) const -> std::optional<wall_hit>;
    auto closest_point(point_i cellPos, point_d pos) const -> std::optional<point_d>;
    auto touches_sphere(point_i cellPos, point_d pos, f64 z, f64 radius) const -> bool;

private:
    auto bounds(point_i cellPos) const -> std::pair<point_d, point_d>;
};

using cell = std::variant<floor_cell, normal_wall, door_wall, push_wall, pillar, diagonal_wall, cutout_wall>;

using map_grid = grid<cell>;

////////////////////////////////////////////////////////////
