// Copyright (c) 2026 Tobias Bohnen
//
// This software is released under the MIT License.
// https://opensource.org/licenses/MIT

#pragma once

#include "Common.hpp"

#include <cmath>
#include <deque>
#include <span>
#include <unordered_map>
#include <vector>

#include "Walls.hpp"

// how a kind of decal looks; registered under an index, see decals::set_style
struct decal_style {
    f64          Radius {0.0};    // world units
    f64          Roughness {0.0}; // 0: a clean disc, 1: ragged and full of holes
    color_d      Color {};
    f64          Alpha {0.0};
    milliseconds Life {0.0};
    milliseconds FadeTime {0.0};
};

enum class decal_plane : u8 {
    Wall,
    Floor,
    Ceiling
};

struct decal {
    point3_d     Position {};
    point_i      Cell {};
    wall_face    Face {}; // walls: what the hit that put it there said about the face
    decal_plane  Plane {decal_plane::Wall};
    u8           Style {0};
    u32          Seed {0};
    milliseconds Born {0.0};

    f64 U {0.0}; // the center on the surface: along the wall or on the floor or ceiling, set when it is added
    f64 V {0.0}; // up on a wall, or on the floor or ceiling
    f64 Radius {0.0};

    // the distance from the center along the surface, round a pillar the short way
    auto offset_u(f64 u) const -> f64
    {
        f64 const d {u - U};
        return Face.Wrap > 0.0 ? d - (Face.Wrap * std::round(d / Face.Wrap)) : d;
    }

    // whether a point can be covered, with a texel to spare
    auto reaches_u(f64 u) const -> bool { return std::abs(offset_u(u)) <= Radius + (1.0 / WALL_SIZE.Width); }
    auto reaches_v(f64 v) const -> bool { return std::abs(v - V) <= Radius + (1.0 / WALL_SIZE.Width); }
};

// what the decals leave on one pixel
struct decal_overlay {
    color_d Color {};
    f64     Alpha {0.0};
};

// Marks on walls, floors and ceilings, drawn into the texels of the surface so that they are lit with it
class decals {
public:
    static constexpr usize MAX_DECALS {64};

    auto style(u8 idx) const -> decal_style const&;
    void set_style(u8 idx, decal_style const& newStyle);

    void add(decal d, milliseconds now);
    auto at(point_i cell) const -> std::span<decal const>;

    auto on_face(point_i cell, vec_i normal, f64 along) const -> std::vector<decal const*>; // those that a column of an upright face can show
    auto on_plane(point_i cell, decal_plane plane) const -> std::vector<decal const*>;
    auto overlay_at(std::span<decal const* const> marks, f64 u, f64 v, milliseconds now) const -> decal_overlay;

private:
    static constexpr usize INITIAL_STYLES {16};

    void apply(decal const& d, f64 u, f64 v, milliseconds now, decal_overlay& overlay) const;
    auto coverage(decal const& d, f64 u, f64 v, milliseconds now) const -> f64;
    auto expired(decal const& d, milliseconds now) const -> bool;
    auto cells_of(decal const& d) const -> std::vector<point_i>;
    void remove(decal const& d);

    std::vector<decal_style>                    _styles {INITIAL_STYLES};
    std::unordered_map<u64, std::vector<decal>> _cells; // by cell, a decal is in every cell that it reaches into
    std::deque<decal>                           _order; // oldest first
    u32                                         _nextSeed {0};
};
