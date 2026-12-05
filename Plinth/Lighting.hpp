// Copyright (c) 2026 Tobias Bohnen
//
// This software is released under the MIT License.
// https://opensource.org/licenses/MIT

#pragma once

#include <algorithm>
#include <concepts>
#include <optional>
#include <span>
#include <utility>
#include <vector>

#include "Common.hpp"

class map;

inline constexpr f64 SURFACE_LIGHT_BIAS {0.001}; // lights a surface from the open side so the cell lookup never lands inside the wall

////////////////////////////////////////////////////////////

struct light_source {
    point3_d Position {};
    f64      Range {8.0};
    color    Color {colors::White};
    f64      Intensity {1.0};
    u32      Layers {LIGHT_LAYER_WORLD};

    friend auto operator==(light_source const&, light_source const&) -> bool = default;
};

////////////////////////////////////////////////////////////

// what the shading of a pixel needs of a light, worked out once per frame
struct light_params {
    point_d Position {};
    f64     Z {0.0};
    f64     RangeSq {0.0};
    f64     InvRangeSq {0.0};
    f64     R {0.0}; // color * intensity, in 0..1
    f64     G {0.0};
    f64     B {0.0};
    u32     Layers {LIGHT_LAYER_WORLD};
};

inline auto MakeLightParams(point_d pos, f64 z, f64 range, f64 intensity, color c, u32 layers = LIGHT_LAYER_WORLD) -> light_params
{
    f64 const scale {intensity / 255.0};
    f64 const rangeSq {range * range};
    return {.Position = pos, .Z = z, .RangeSq = rangeSq, .InvRangeSq = 1.0 / rangeSq, .R = c.R * scale, .G = c.G * scale, .B = c.B * scale, .Layers = layers};
}

////////////////////////////////////////////////////////////

// a light that reaches a cell
struct cell_light {
    u32 Light {0};                        // index into lights()
    u16 Seen {0xFFFF};                    // the 4x4 parts of the cell, row by row, that see the light: all, unless something is in the way of some of them

    auto sees(point_d pos) const -> bool; // whether the part of the cell that `pos` is in sees the light
};

////////////////////////////////////////////////////////////

// a visible shaft of light between two points, like a laser. As the visual of an object, Start and End are offsets from the object's
// world position (see world_beam), in the lighting they are placed in the world.
struct light_beam {
    point3_d Start {};
    point3_d End {};
    f64      Radius {0.03};    // world units, where the glow has faded out
    color    Color {colors::White};
    f64      Intensity {1.0};
    f64      LightRange {0.0}; // cells: how far its light reaches, see AddBeamLights; 0: it lights nothing around it

    friend auto operator==(light_beam const&, light_beam const&) -> bool = default;
};

////////////////////////////////////////////////////////////

// who looks: where doors are seen from, and the light the viewer carries
struct light_viewer {
    point_d      Position {};
    light_params Light {};
};

inline auto MakeViewer(point_d pos, f64 eyeZ, f64 range, f64 intensity) -> light_viewer
{
    return {.Position = pos, .Light = MakeLightParams(pos, eyeZ, range, intensity, color {255, 255, 255})};
}

inline constexpr f64 SEEN_MIN_LIGHT {0.02}; // a surface lit dimmer than this (brightest channel) does not count as seen

// how brightly a surface is lit, 0..1: the light is tone mapped and rarely gets past 0.5, so that counts as fully lit
inline auto LightLevel(color_d light) -> f64 { return std::min(std::max({light.R, light.G, light.B}) * 2.0, 1.0); }

// whether a surface lit with this tint is bright enough to be made out on screen
inline auto IsVisiblyLit(color_d tint, f64 minLight = SEEN_MIN_LIGHT) -> bool { return std::max({tint.R, tint.G, tint.B}) >= minLight; }

// how much of a shade that walls cast on a surface (contact shadows, corners; 0..1) is left where the surface is lit like this: under a bright light it is weaker
inline auto OcclusionShade(f64 shade, color_d light) -> f64
{
    constexpr f64 LIGHT_RELIEF {0.6}; // how much of the shade a fully lit surface loses
    return shade * (1.0 - (LIGHT_RELIEF * LightLevel(light)));
}

// the lights of a stretch of surface, looked up once for all its pixels
struct light_span {
    u32  Mask {LIGHT_LAYERS_ALL};
    bool InBlocker {false};              // the cell blocks light: a surface in it has two sides, and what lights it is what the viewer's side sees

    std::span<cell_light const> Entries; // the lights listed for the cell, tested for every pixel

    // a span of one point only (a wall column): which lights reach it and the glow are the same for every pixel
    bool             Resolved {false};
    std::vector<u32> Reaching {}; // indices into lighting::lights()
    color_d          Glow {};
};

// The light along a run of pixels changes slowly from one pixel to the next: it is worked out for every `step`th one and blended in between.
// Rows are asked for in ascending order, `sample(row)` gives the exact light of a row.
class light_ramp {
public:
    light_ramp(i32 first, i32 last, i32 step)
        : _prevRow {first}
        , _nextRow {first}
        , _last {last}
        , _step {step}
    {
    }

    template <std::invocable<i32> Func>
    auto at(i32 row, Func const& sample) -> color_d
    {
        if (!_started) {
            _prev    = sample(_prevRow);
            _next    = _prev;
            _started = true;
        }

        while (row > _nextRow) {
            _prevRow = _nextRow;
            _prev    = _next;
            _nextRow = std::min(_prevRow + _step, _last);
            _next    = sample(_nextRow);
        }

        if (_nextRow == _prevRow) { return _prev; }
        return _prev.lerp(_next, static_cast<f64>(row - _prevRow) / static_cast<f64>(_nextRow - _prevRow));
    }

private:
    i32     _prevRow;
    i32     _nextRow;
    i32     _last;
    i32     _step;
    color_d _prev {};
    color_d _next {};
    bool    _started {false};
};

////////////////////////////////////////////////////////////

class lit_surface;

class lighting {
public:
    lighting();

    // maxLights: how many lights are listed at most; when there are more, the moving lights farthest from the viewer are left out
    void update(level const& lvl, usize losSamples, usize maxLights, point_d viewer);
    void invalidate();

    // a stretch of surface whose light is looked up point by point: in one cell (floors, ceilings; the lights are tested per pixel),
    // or a single point (a wall column; the lights are tested once)
    auto surface_in_cell(map const& map, light_viewer const& viewer, point_i cell, u32 lightMask) const -> lit_surface;
    auto surface_at(map const& map, light_viewer const& viewer, point_d pos, u32 lightMask) const -> lit_surface;

private:
    friend class lit_surface;

    auto lights() const -> std::span<light_params const>;
    auto lights_at(point_i map) const -> std::span<cell_light const>;

    // the lights of the pixels of a stretch of surface in one cell (floors, ceilings), tested per pixel
    auto span_in_cell(point_i cell, u32 lightMask) const -> light_span;
    // the lights of a single point (a wall column), tested once
    auto span_at(map const& map, light_viewer const& viewer, point_d pos, u32 lightMask) const -> light_span;
    // the light that reaches a surface point of a span: every light, the viewer's own and the glow of emissive floors
    // with a normal, the lights of the level only reach a surface that is turned toward them
    auto accumulate(light_span const& span, map const& map, light_viewer const& viewer, point_d pos, f64 z, std::optional<point3_d> const& normal) const -> color_d;

    auto glow_at(point_d pos) const -> color_d;    // the light that emissive floors spread, see rebuild_glow
    auto blocks_light(point_i cell) const -> bool; // a flat lookup of what map::is_blocking_light said at the last rebuild

    void rebuild_blocking(level const& lvl);
    // which cells the static lights (moving == false) or the moving lights reach; the moving ones are listed after the static ones
    void rebuild_cells(level const& lvl, bool moving);
    void rebuild_glow(level const& lvl);
    // whether a light listed for a cell reaches the surface point `pos`; `visibleFrom` is where a surface in a blocking cell is seen from
    auto reaches(light_span const& span, map const& map, point_d pos, point_d visibleFrom, cell_light const& entry) const -> bool;

    std::vector<u8>                      _blocked;      // per cell: whether it blocks light, as of the last rebuild
    std::vector<color_d>                 _glow;         // per cell: the light of the emissive floors around
    std::vector<light_source>            _lights;       // _staticLights, then _movingLights: what the cell lists and params index
    std::vector<light_source>            _staticLights; // the lights as of the last rebuild, to tell whether they changed
    std::vector<light_source>            _movingLights;
    std::vector<light_params>            _params;       // per light, same order
    std::vector<std::vector<cell_light>> _cellLights;
    std::vector<usize>                   _staticSizes;  // per cell: how many of its entries are static ones, the moving ones follow
    usize                                _losSamples {0};
    bool                                 _dirty {true};

    task_manager& _taskManager;
};
////////////////////////////////////////////////////////////

// a stretch of surface that is lit: the lights that reach it, and what else the lookup of its light takes
class lit_surface {
public:
    lit_surface(lighting const& owner, map const& map, light_viewer const& viewer, light_span span)
        : _lighting {owner}
        , _map {map}
        , _viewer {viewer}
        , _span {std::move(span)}
    {
    }

    // the light that reaches a point of the surface, at height z; normal: the world direction the surface faces (unit length), if it matters
    auto at(point_d pos, f64 z, std::optional<point3_d> const& normal = std::nullopt) const -> color_d { return _lighting.accumulate(_span, _map, _viewer, pos, z, normal); }

private:
    lighting const&     _lighting;
    map const&          _map;
    light_viewer const& _viewer;
    light_span          _span;
};
