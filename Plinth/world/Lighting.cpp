// Copyright (c) 2026 Tobias Bohnen
//
// This software is released under the MIT License.
// https://opensource.org/licenses/MIT

#include "Lighting.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <numbers>
#include <optional>
#include <span>
#include <utility>
#include <vector>

#include "CellWalk.hpp"
#include "Common.hpp"
#include "Map.hpp"
#include "Walls.hpp"

auto cell_light::sees(point_d pos) const -> bool
{
    if (Seen == 0xFFFF) { return true; }

    i32 const x {std::clamp(static_cast<i32>((pos.X - std::floor(pos.X)) * 4.0), 0, 3)};
    i32 const y {std::clamp(static_cast<i32>((pos.Y - std::floor(pos.Y)) * 4.0), 0, 3)};
    return ((Seen >> ((y * 4) + x)) & 1) != 0;
}

////////////////////////////////////////////////////////////

lighting::lighting()
    : _taskManager {locate_service<task_manager>()}
{
}

// keeps the `limit` lights nearest to the viewer, in their order
static void KeepNearest(std::vector<light_source>& lights, usize limit, point_d viewer)
{
    if (lights.size() <= limit) { return; }

    // (distance, index): the index breaks ties, so the same lights give the same list
    std::vector<std::pair<f64, usize>> nearest;
    nearest.reserve(lights.size());
    for (usize i {0}; i < lights.size(); ++i) { nearest.emplace_back((lights[i].Position.xy() - viewer).length_squared(), i); }
    std::ranges::nth_element(nearest, nearest.begin() + static_cast<isize>(limit));

    std::vector<usize> order;
    order.reserve(limit);
    for (usize i {0}; i < limit; ++i) { order.push_back(nearest[i].second); }
    std::ranges::sort(order); // in their order, so a list that did not change is not rebuilt

    std::vector<light_source> kept;
    kept.reserve(limit);
    for (usize i : order) { kept.push_back(lights[i]); }
    lights = std::move(kept);
}

void lighting::update(map const& map, std::vector<light_source> staticLights, std::vector<light_source> movingLights, usize losSamples, usize maxLights, point_d viewer, color_d skyLight)
{
    _skyLight = skyLight;

    if (_dirty) {
        rebuild_blocking(map);
        rebuild_glow(map);
        rebuild_sky_exposure(map);
    }

    // over the limit the static lights, which the level is made of, stay and the moving ones are cut down to what is left
    KeepNearest(movingLights, maxLights > staticLights.size() ? maxLights - staticLights.size() : 0, viewer);

    // The cells are listed in two parts. Lights that stay where they are (torches, pickups) are rebuilt only when one of them changes,
    // a door moves or the sample count changes. Lights that move by themselves (projectiles) are listed after them and rebuilt
    // whenever one of them changed.
    bool const staticStale {_dirty || losSamples != _losSamples || staticLights != _staticLights};
    bool const movingStale {staticStale || movingLights != _movingLights}; // a static rebuild drops what the moving lights had listed
    _dirty = false;
    if (!movingStale) { return; }

    if (staticStale) {
        _staticLights = std::move(staticLights);
        _losSamples   = losSamples;
    }
    _movingLights = std::move(movingLights);

    _lights = _staticLights;
    _lights.insert(_lights.end(), _movingLights.begin(), _movingLights.end());

    _params.resize(_lights.size());
    for (usize i {0}; i < _lights.size(); ++i) {
        auto const& lt {_lights[i]};
        _params[i] = MakeLightParams(lt.Position.xy(), lt.Position.Z, lt.Range, lt.Intensity, lt.Color);
    }

    if (staticStale) { rebuild_cells(map, false); }
    rebuild_cells(map, true);
}

void lighting::invalidate() { _dirty = true; }

////////////////////////////////////////////////////////////

// the parts of a cell that see a light, as a mask: all of it when its center does, which costs one walk. Otherwise the corners are tried,
// and only if one of them sees the light, the parts are told apart, so the cell is lit up to the shadow edge and not beyond
static auto SightMask(map const& map, usize losSamples, point_i cell, point3_d const& lightPos) -> std::optional<u16>
{
    std::array<point_d, 5> const samples {{
        {cell.X + 0.5, cell.Y + 0.5},
        {cell.X + 0.1, cell.Y + 0.1},
        {cell.X + 0.9, cell.Y + 0.9},
        {cell.X + 0.9, cell.Y + 0.1},
        {cell.X + 0.1, cell.Y + 0.9},
    }};

    auto const used {std::span {samples}.first(losSamples)};
    auto const sees {[&](point_d const& from) { return map.has_line_of_sight({.X = from.X, .Y = from.Y, .Z = map.mid_height_at(from)}, lightPos); }};

    if (used.empty()) { return std::nullopt; }
    if (sees(used.front())) { return u16 {0xFFFF}; }
    if (!std::ranges::any_of(used.subspan(1), sees)) { return std::nullopt; }

    u16 mask {0};
    for (i32 y {0}; y < 4; ++y) {
        for (i32 x {0}; x < 4; ++x) {
            if (sees({cell.X + ((x + 0.5) / 4.0), cell.Y + ((y + 0.5) / 4.0)})) { mask |= static_cast<u16>(1 << ((y * 4) + x)); }
        }
    }
    return mask != 0 ? std::optional<u16> {mask} : std::nullopt;
}

// whether a light is strong enough to be worth listing for a cell: the point of the cell nearest to the light decides
static auto IsBrightInCell(map const& map, light_source const& lt, light_params const& params, point_i cell) -> bool
{
    static constexpr f64 MIN_CELL_LIGHT {1.0 / 512.0}; // a light weaker than this, at the nearest point of a cell, is not worth listing for it

    auto const toLight {params.Position - point_d {cell.X + 0.5, cell.Y + 0.5}};

    auto const slp {map.slopes_at(cell)};
    f64 const  lowZ {std::min(std::min(slp.Floor.TL, slp.Floor.TR), std::min(slp.Floor.BL, slp.Floor.BR))};
    f64 const  highZ {std::max(std::max(slp.Ceiling.TL, slp.Ceiling.TR), std::max(slp.Ceiling.BL, slp.Ceiling.BR))};
    f64 const  dz {std::max(std::max(lowZ - lt.Position.Z, lt.Position.Z - highZ), 0.0)};

    f64 const nearX {std::max(std::abs(toLight.X) - 0.5, 0.0)};
    f64 const nearY {std::max(std::abs(toLight.Y) - 0.5, 0.0)};
    f64 const nearSq {(nearX * nearX) + (nearY * nearY) + (dz * dz)};
    if (nearSq >= params.RangeSq) { return false; }

    f64 const ratio {nearSq * params.InvRangeSq};
    f64 const envelope {1.0 - (ratio * ratio)};
    f64 const strength {envelope * envelope / std::max(nearSq, 0.01) * std::max(params.R, std::max(params.G, params.B))};
    return strength >= MIN_CELL_LIGHT;
}

void lighting::rebuild_cells(map const& map, bool moving)
{
    usize const cellCount {static_cast<usize>(map.size().area())};
    _cellLights.resize(cellCount);
    _staticSizes.resize(cellCount, 0);

    // a static rebuild starts from nothing, a moving one drops what the previous frame listed after the static entries
    for (usize i {0}; i < cellCount; ++i) { _cellLights[i].resize(moving ? _staticSizes[i] : 0); }

    usize const first {moving ? _staticLights.size() : 0};
    usize const last {moving ? _lights.size() : _staticLights.size()};
    if (first < last) { add_lights_to_cells(map, first, last); }

    if (!moving) {
        for (usize i {0}; i < cellCount; ++i) { _staticSizes[i] = _cellLights[i].size(); }
    }
}

// lists the lights `first` to `last` in the cells they reach
void lighting::add_lights_to_cells(map const& map, usize first, usize last)
{
    static constexpr usize MAX_CELL_LIGHTS {64}; // a lit surface keeps one bit for each

    auto const mapSize {map.size()};

    static constexpr f64 CELL_DIAGONAL_HALF {std::numbers::sqrt2 / 2}; // max distance from a cell's center to its farthest corner

    struct light_sweep {                                               // the cells a light can reach; by default none
        i32 CxMin {0};
        i32 CxMax {-1};
        i32 CyMin {0};
        i32 CyMax {-1};
    };

    std::vector<light_sweep> sweeps(last - first);

    for (usize li {first}; li < last; ++li) {
        auto const xy {_lights[li].Position.xy()};
        if (!mapSize.contains(WorldToCell(xy))) { continue; }

        f64 const radius {_lights[li].Range + CELL_DIAGONAL_HALF};
        sweeps[li - first] = {.CxMin = std::clamp(static_cast<i32>(std::floor(xy.X - radius)), 0, mapSize.Width - 1),
                              .CxMax = std::clamp(static_cast<i32>(std::floor(xy.X + radius)), 0, mapSize.Width - 1),
                              .CyMin = std::clamp(static_cast<i32>(std::floor(xy.Y - radius)), 0, mapSize.Height - 1),
                              .CyMax = std::clamp(static_cast<i32>(std::floor(xy.Y + radius)), 0, mapSize.Height - 1)};
    }

    // by rows, so each task owns the cells it writes
    _taskManager.run_parallel([&](par_task const& ctx) {
        for (i32 cy {static_cast<i32>(ctx.Start)}; cy < static_cast<i32>(ctx.End); ++cy) {
            for (usize li {first}; li < last; ++li) {
                auto const& sweep {sweeps[li - first]};
                if (cy < sweep.CyMin || cy > sweep.CyMax) { continue; }

                for (i32 cx {sweep.CxMin}; cx <= sweep.CxMax; ++cx) {
                    point_i const cell {cx, cy};
                    auto&         listed {_cellLights[PixelIndex(mapSize.Width, cx, cy)]};
                    if (listed.size() >= MAX_CELL_LIGHTS || !IsBrightInCell(map, _lights[li], _params[li], cell)) { continue; }

                    if (auto const mask {SightMask(map, _losSamples, cell, _lights[li].Position)}) {
                        listed.push_back({.Light = static_cast<u32>(li), .Seen = *mask});
                    }
                }
            }
        }
    },
                              mapSize.Height);
}

auto lighting::lights_at(size_i mapSize, point_i cell) const -> std::span<cell_light const>
{
    if (!mapSize.contains(cell) || _cellLights.empty()) { return {}; }
    return _cellLights[PixelIndex(mapSize.Width, cell.X, cell.Y)];
}

auto lighting::blocks_light(size_i mapSize, point_i cell) const -> bool
{
    return mapSize.contains(cell) && !_blocked.empty() && _blocked[PixelIndex(mapSize.Width, cell.X, cell.Y)] != 0;
}

auto lighting::surface_in_cell(map const& map, light_viewer const& viewer, point_i cell) const -> lit_surface
{
    return {*this, map, viewer, cell};
}

auto lighting::surface_at(map const& map, light_viewer const& viewer, point_d pos) const -> lit_surface
{
    return {*this, map, viewer, pos};
}

static constexpr f64 GLOW_INTENSITY {0.6}; // how strongly an emissive floor lights its surroundings, at the floor itself

auto lighting::glow_at(size_i mapSize, point_d pos) const -> color_d
{
    bool const hasGlow {!_glow.empty()};
    bool const hasSky {!_skyExposure.empty()};
    if (!hasGlow && !hasSky) { return {}; }

    f64 const u {pos.X - 0.5};
    f64 const v {pos.Y - 0.5};
    i32 const x0 {static_cast<i32>(std::floor(u))};
    i32 const y0 {static_cast<i32>(std::floor(v))};
    f64 const fx {u - x0};
    f64 const fy {v - y0};

    // blends the four nearest cells, but only the open ones: a wall must neither take glow nor pass it on to the other side.
    // The cell diagonal to the one `pos` is in only counts if both cells next to it are open as well, otherwise its glow would
    // come through the corner where the walls meet
    auto const open {[&](i32 x, i32 y) { return mapSize.contains({x, y}) && _blocked[PixelIndex(mapSize.Width, x, y)] == 0; }};
    i32 const  ownX {fx < 0.5 ? x0 : x0 + 1};
    i32 const  ownY {fy < 0.5 ? y0 : y0 + 1};

    color_d    sum {};
    f64        skySum {0.0};
    f64        weights {0.0};
    auto const add {[&](i32 x, i32 y, f64 weight) {
        if (!open(x, y)) { return; }
        if (x != ownX && y != ownY && !(open(x, ownY) && open(ownX, y))) { return; }

        usize const index {PixelIndex(mapSize.Width, x, y)};
        if (hasGlow) { sum += _glow[index] * weight; }
        if (hasSky) { skySum += _skyExposure[index] * weight; }
        weights += weight;
    }};
    add(x0, y0, (1.0 - fx) * (1.0 - fy));
    add(x0 + 1, y0, fx * (1.0 - fy));
    add(x0, y0 + 1, (1.0 - fx) * fy);
    add(x0 + 1, y0 + 1, fx * fy);

    return weights > EPSILON ? (sum + (_skyLight * skySum)) * (1.0 / weights) : color_d {};
}

void lighting::rebuild_blocking(map const& map)
{
    auto const mapSize {map.size()};
    _blocked.assign(mapSize.area(), 0);
    for (i32 cy {0}; cy < mapSize.Height; ++cy) {
        for (i32 cx {0}; cx < mapSize.Width; ++cx) { _blocked[PixelIndex(mapSize.Width, cx, cy)] = map.is_blocking_light({cx, cy}) ? 1 : 0; }
    }
}

// calls give(cell, share) for every cell around `source` that `accepts`, is in range and can be seen; the share falls off smoothly
static void SpreadLight(map const& map, point_i source, f64 range, auto&& accepts, auto&& give)
{
    f64 const rangeSq {range * range};
    i32 const reach {static_cast<i32>(std::ceil(range))};

    for (i32 dy {-reach}; dy <= reach; ++dy) {
        for (i32 dx {-reach}; dx <= reach; ++dx) {
            point_i const cell {source.X + dx, source.Y + dy};
            if (!accepts(cell)) { continue; }

            f64 const distSq {static_cast<f64>((dx * dx) + (dy * dy))};
            if (distSq >= rangeSq) { continue; }
            if (distSq > 0.0 && !map.has_line_of_sight(point_d {source.X + 0.5, source.Y + 0.5}, point_d {cell.X + 0.5, cell.Y + 0.5})) { continue; }

            f64 const falloff {1.0 - (distSq / rangeSq)};
            give(cell, falloff * falloff);
        }
    }
}

// The glow: every open cell whose floor has a FloorEmissive and a FloorGlowRange spreads its FloorGlowColor over the open cells around it,
// with a smooth falloff and only where they can see it.
void lighting::rebuild_glow(map const& map)
{
    auto const mapSize {map.size()};
    _glow.assign(static_cast<usize>(mapSize.area()), color_d {});
    bool any {false};

    auto const open {[&](point_i cell) { return mapSize.contains(cell) && _blocked[PixelIndex(mapSize.Width, cell.X, cell.Y)] == 0; }};

    for (i32 cy {0}; cy < mapSize.Height; ++cy) {
        for (i32 cx {0}; cx < mapSize.Width; ++cx) {
            point_i const cell {cx, cy};
            if (_blocked[PixelIndex(mapSize.Width, cx, cy)] != 0) { continue; }

            auto const floor {map.surface_at(cell)};
            if (floor.FloorEmissive > 0.0 && floor.FloorGlowRange > 0.0) {
                any = true;
                color_d const emitted {ToColorD(floor.FloorGlowColor) * (floor.FloorEmissive * GLOW_INTENSITY)};
                SpreadLight(map, cell, floor.FloorGlowRange, open, [&](point_i to, f64 share) { _glow[PixelIndex(mapSize.Width, to.X, to.Y)] += emitted * share; });
            }
        }
    }

    if (!any) { _glow.clear(); } // glow_at has nothing to do then
}

////////////////////////////////////////////////////////////

static constexpr f64 SKY_LIGHT_RANGE {4.0}; // how far the light of the open sky reaches in under a roof, in cells

// The sky exposure: open cells whose ceiling is the sky are fully exposed. They spread it over the open cells around them that they can see,
// with a smooth falloff. Only the edge of the sky does, the cells further in have nothing to give that the edge does not. The sky light of
// the current time is applied by `glow_at`, so the exposure only changes with the level.
void lighting::rebuild_sky_exposure(map const& map)
{
    auto const  mapSize {map.size()};
    usize const cellCount {static_cast<usize>(mapSize.area())};

    std::vector<u8> underSky(cellCount, 0);
    bool            any {false};
    for (i32 cy {0}; cy < mapSize.Height; ++cy) {
        for (i32 cx {0}; cx < mapSize.Width; ++cx) {
            usize const index {PixelIndex(mapSize.Width, cx, cy)};
            if (_blocked[index] == 0 && map.surface_at({cx, cy}).CeilingTexture == SKY_TEXTURE) {
                underSky[index] = 1;
                any             = true;
            }
        }
    }

    if (!any) { // glow_at has nothing to do then
        _skyExposure.clear();
        return;
    }

    _skyExposure.assign(cellCount, 0.0);
    for (usize i {0}; i < cellCount; ++i) {
        if (underSky[i] != 0) { _skyExposure[i] = 1.0; }
    }

    auto const covered {[&](point_i cell) {
        if (!mapSize.contains(cell)) { return false; }

        usize const index {PixelIndex(mapSize.Width, cell.X, cell.Y)};
        return _blocked[index] == 0 && underSky[index] == 0;
    }};

    auto const expose {[&](point_i cell, f64 given) {
        f64& exposure {_skyExposure[PixelIndex(mapSize.Width, cell.X, cell.Y)]};
        exposure += given - (exposure * given); // several edge cells add up without ever passing 1
    }};

    for (i32 cy {0}; cy < mapSize.Height; ++cy) {
        for (i32 cx {0}; cx < mapSize.Width; ++cx) {
            if (underSky[PixelIndex(mapSize.Width, cx, cy)] == 0) { continue; }

            bool edge {false};
            for (i32 dy {-1}; dy <= 1; ++dy) {
                for (i32 dx {-1}; dx <= 1; ++dx) { edge = edge || covered({cx + dx, cy + dy}); }
            }
            if (!edge) { continue; }

            SpreadLight(map, {cx, cy}, SKY_LIGHT_RANGE, covered, expose);
        }
    }
}

////////////////////////////////////////////////////////////

lit_surface::lit_surface(lighting const& owner, map const& map, light_viewer const& viewer, point_i cell)
    : _mapSize {map.size()}
    , _lighting {owner}
    , _map {map}
    , _viewer {viewer}
    , _inBlocker {owner.blocks_light(_mapSize, cell)}
    , _entries {owner.lights_at(_mapSize, cell)}
{
}

lit_surface::lit_surface(lighting const& owner, map const& map, light_viewer const& viewer, point_d pos)
    : lit_surface {owner, map, viewer, WorldToCell(pos)}
{
    _resolved = true;

    auto const visibleFrom {seen_from(pos)};
    _glow = owner.glow_at(_mapSize, visibleFrom);

    for (usize i {0}; i < _entries.size(); ++i) {
        if (reaches(pos, visibleFrom, _entries[i])) { _reaching |= u64 {1} << i; }
    }
}

// just outside the cell, on the way to the viewer
static auto ViewerSide(point_d pos, point_d viewer) -> point_d
{
    auto const diff {viewer - pos};
    f64 const  dist {diff.length()};
    if (dist < EPSILON) { return pos; }

    auto const dir {diff / dist};
    f64 const  t {cell_walk {pos, dir}.exit() + SURFACE_LIGHT_BIAS};
    return t < dist ? pos + (dir * t) : pos;
}

auto lit_surface::seen_from(point_d pos) const -> point_d
{
    return _inBlocker ? ViewerSide(pos, _viewer.Position) : pos;
}

auto lit_surface::reaches(point_d pos, point_d visibleFrom, cell_light const& entry) const -> bool
{
    auto const& lt {_lighting._params[entry.Light]};
    // too far in the plane: no height brings it into range
    if ((lt.Position - pos).length_squared() >= lt.RangeSq) { return false; }

    // a cell at a shadow edge is lit only where its part sees the light
    if (!entry.sees(pos)) { return false; }

    return !_inBlocker || (_map.has_line_of_sight(visibleFrom, lt.Position) && _map.has_line_of_sight_from_surface(pos, lt.Position));
}

auto lit_surface::at(point_d pos, f64 z, std::optional<vec3_d> const& normal) const -> color_d
{
    // Light attenuation: inverse-square distance law with a smooth quartic falloff envelope, (1 - (dist^4 / range^4))^2 / dist^2.
    // Only for distSq < rangeSq, so the envelope stays in 0..1.
    static auto compute_falloff {[](f64 distSq, f64 invRangeSq) -> f64 {
        f64 const ratio {distSq * invRangeSq};
        f64 const base {1.0 - (ratio * ratio)};
        return (base * base) / (distSq > 0.01 ? distSq : 0.01);
    }};

    // adds what a light gives a surface to `total`
    static auto add_light_contribution {[](light_params const& light, point_d const& surPos, f64 surZ, std::optional<vec3_d> const& surNormal, color_d& total) {
        f64 const dz {light.Z - surZ};
        f64 const distSq {(light.Position - surPos).length_squared() + (dz * dz)};
        if (distSq >= light.RangeSq) { return; }

        // how directly the surface faces the light: nothing reaches it from behind
        f64 facing {1.0};
        if (surNormal) {
            f64 const toward {surNormal->dot(point3_d::Lift(light.Position, light.Z) - point3_d::Lift(surPos, surZ))};
            if (toward <= 0.0) { return; }
            facing = toward / std::sqrt(distSq);
        }

        f64 const strength {compute_falloff(distSq, light.InvRangeSq) * facing};
        total.R += light.R * strength;
        total.G += light.G * strength;
        total.B += light.B * strength;
    }};

    // how much of the viewer's light reaches a point: all inside the cone, only the spill outside of it
    static auto cone_strength {[](light_viewer const& source, point_d const& surPos, f64 surZ) -> f64 {
        static constexpr f64 WIDTH {0.850};
        static constexpr f64 HEIGHT {0.650};
        static constexpr f64 INNER {0.5}; // the part of the oval at full strength, as a squared share of its size
        static constexpr f64 SPILL {0.02};

        auto const toSurface {point3_d::Lift(surPos, surZ) - point3_d::Lift(source.Light.Position, source.Light.Z)};
        f64 const  ahead {source.Facing.dot(toSurface)};
        if (ahead <= 0.0) { return SPILL; }

        f64 const side {source.Right.dot(toSurface) / WIDTH};
        f64 const rise {source.Up.dot(toSurface) / HEIGHT};
        f64 const oval {((side * side) + (rise * rise)) / (ahead * ahead)}; // 1 on the outer edge
        f64 const t {std::clamp((1.0 - oval) / (1.0 - INNER), 0.0, 1.0)};
        return SPILL + ((1.0 - SPILL) * t * t * (3.0 - (2.0 * t)));
    }};

    static auto tone_map {[](f64 x) -> f64 { return x / (1.0 + x); }};

    static constexpr f64 VIEWER_LIGHT_YIELD {0.85}; // how much of the viewer's own light the other lights push out where they are strong

    color_d total {};
    color_d viewerLight {};

    add_light_contribution(_viewer.Light, pos, z, std::nullopt, viewerLight);

    if (_resolved) {
        total += _glow;
        for (u64 mask {_reaching}; mask != 0; mask &= mask - 1) { add_light_contribution(_lighting._params[_entries[std::countr_zero(mask)].Light], pos, z, normal, total); }
    } else {
        auto const visibleFrom {seen_from(pos)};

        total += _lighting.glow_at(_mapSize, visibleFrom); // emissive floors

        for (auto const& entry : _entries) {
            if (reaches(pos, visibleFrom, entry)) { add_light_contribution(_lighting._params[entry.Light], pos, z, normal, total); }
        }
    }

    // the viewer's light is white and would wash out the colors of the other lights: it gives way where they are strong
    f64 const others {std::min((0.2126 * total.R) + (0.7152 * total.G) + (0.0722 * total.B), 1.0)};
    total += viewerLight * (cone_strength(_viewer, pos, z) * (1.0 - (VIEWER_LIGHT_YIELD * others)));

    return {.R = tone_map(total.R), .G = tone_map(total.G), .B = tone_map(total.B)};
}
