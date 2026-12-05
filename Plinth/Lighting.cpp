// Copyright (c) 2026 Tobias Bohnen
//
// This software is released under the MIT License.
// https://opensource.org/licenses/MIT

#include "Lighting.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <concepts>
#include <numbers>
#include <optional>
#include <span>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#include "CellWalk.hpp"
#include "Common.hpp"
#include "Level.hpp"
#include "LevelObject.hpp"
#include "Map.hpp"
#include "Walls.hpp"

auto cell_light::sees(point_d pos) const -> bool
{
    if (Seen == 0xFFFF) { return true; }

    i32 const x {std::clamp(static_cast<i32>((pos.X - std::floor(pos.X)) * 4.0), 0, 3)};
    i32 const y {std::clamp(static_cast<i32>((pos.Y - std::floor(pos.Y)) * 4.0), 0, 3)};
    return ((Seen >> ((y * 4) + x)) & 1) != 0;
}

lighting::lighting()
    : _taskManager {locate_service<task_manager>()}
{
}

// A beam with a LightRange lights its surroundings with points of light along its length, each standing for the part of the beam around it.
// They are lights like any other, so their falloff is worked out per pixel. The closer they are, the more they look like one shaft of light,
// so their spacing follows the range.
static void AddBeamLights(light_beam const& beam, std::vector<light_source>& lights)
{
    constexpr static f64 SPACING_PER_RANGE {0.35};
    constexpr static f64 MIN_SPACING {0.1};
    constexpr static i32 MAX_SAMPLES {48};
    constexpr static f64 MIN_PART {0.05};

    point3_d const seg {beam.End - beam.Start};
    f64 const      length {seg.length()};
    f64 const      spacing {std::max(beam.LightRange * SPACING_PER_RANGE, MIN_SPACING)};
    i32 const      samples {std::clamp(static_cast<i32>(std::ceil(length / spacing)), 1, MAX_SAMPLES)};
    f64 const      part {std::max(length / samples, MIN_PART)}; // a beam that has no length yet still gives some light

    for (i32 i {0}; i < samples; ++i) {
        lights.push_back({.Position = beam.Start + (seg * ((i + 0.5) / samples)), .Range = beam.LightRange, .Color = beam.Color, .Intensity = beam.Intensity * part});
    }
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

void lighting::update(level const& lvl, usize losSamples, usize maxLights, point_d viewer)
{
    if (_dirty) {
        rebuild_blocking(lvl);
        rebuild_glow(lvl); // the emissive floors only change with the level
    }

    // The cells are listed in two parts. Lights that stay where they are (torches, pickups) are rebuilt only when one of them changes,
    // a door moves or the sample count changes. Lights that move by themselves (projectiles) are listed after them and rebuilt
    // whenever one of them changed.
    std::vector<light_source> staticLights;
    std::vector<light_source> movingLights;
    for (auto const& go : lvl.objects()) {
        if (auto const light {world_light(go)}) {
            bool const moving {std::visit([](auto const& o) { return std::derived_from<std::remove_cvref_t<decltype(o)>, movable>; }, go)};
            (moving ? movingLights : staticLights).push_back(*light);
        }

        if (auto const beam {world_beam(go)}; beam && beam->LightRange > 0.0 && beam->Intensity > 0.0) { AddBeamLights(*beam, movingLights); }
    }

    // over the limit the static lights, which the level is made of, stay and the moving ones are cut down to what is left
    KeepNearest(movingLights, maxLights > staticLights.size() ? maxLights - staticLights.size() : 0, viewer);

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
        _params[i] = MakeLightParams(lt.Position.xy(), lt.Position.Z, lt.Range, lt.Intensity, lt.Color, lt.Layers);
    }

    if (staticStale) { rebuild_cells(lvl, false); }
    rebuild_cells(lvl, true);
}

void lighting::rebuild_cells(level const& lvl, bool moving)
{
    constexpr static f64 CELL_DIAGONAL_HALF {std::numbers::sqrt2 / 2}; // max distance from a cell's center to its farthest corner
    constexpr static f64 MIN_CELL_LIGHT {1.0 / 512.0};                 // a light weaker than this, at the nearest point of a cell, is not worth listing for it

    usize const cellCount {static_cast<usize>(MAP_WIDTH) * MAP_HEIGHT};
    _cellLights.resize(cellCount);
    _staticSizes.resize(cellCount, 0);

    // a static rebuild starts from nothing, a moving one drops what the previous frame listed after the static entries
    for (usize i {0}; i < cellCount; ++i) { _cellLights[i].resize(moving ? _staticSizes[i] : 0); }

    usize const first {moving ? _staticLights.size() : 0};
    usize const last {moving ? _lights.size() : _staticLights.size()};

    if (first < last) {
        // which parts of a cell see a light: all of it when its center does, which costs one walk. Otherwise the corners are tried,
        // and only if one of them sees the light, the parts are told apart, so the cell is lit up to the shadow edge and not beyond
        auto const seen_parts {[&](point_i cell, point_d const& lightPos) -> std::optional<u16> {
            std::array<point_d, 5> const samples {{
                {cell.X + 0.5, cell.Y + 0.5},
                {cell.X + 0.1, cell.Y + 0.1},
                {cell.X + 0.9, cell.Y + 0.9},
                {cell.X + 0.9, cell.Y + 0.1},
                {cell.X + 0.1, cell.Y + 0.9},
            }};

            auto const used {std::span {samples}.first(_losSamples)};
            auto const sees {[&](point_d const& from) { return lvl.map().has_line_of_sight(from, lightPos); }};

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
        }};

        struct light_sweep { // the cells a light reaches; by default none
            i32 CxMin {0};
            i32 CxMax {-1};
            i32 CyMin {0};
            i32 CyMax {-1};
        };

        std::vector<light_sweep> sweeps(last - first);
        for (usize li {first}; li < last; ++li) {
            auto const&   lt {_lights[li]};
            point_d const lightXY {lt.Position.xy()};
            if (!map_grid::Size.contains(WorldToCell(lightXY))) { continue; }

            f64 const sweepRadius {lt.Range + CELL_DIAGONAL_HALF};

            auto& sweep {sweeps[li - first]};
            sweep.CxMin = std::clamp(static_cast<i32>(std::floor(lightXY.X - sweepRadius)), 0, MAP_WIDTH - 1);
            sweep.CxMax = std::clamp(static_cast<i32>(std::floor(lightXY.X + sweepRadius)), 0, MAP_WIDTH - 1);
            sweep.CyMin = std::clamp(static_cast<i32>(std::floor(lightXY.Y - sweepRadius)), 0, MAP_HEIGHT - 1);
            sweep.CyMax = std::clamp(static_cast<i32>(std::floor(lightXY.Y + sweepRadius)), 0, MAP_HEIGHT - 1);
        }

        _taskManager.run_parallel([&](par_task const& ctx) {
            for (i32 cy {static_cast<i32>(ctx.Start)}; cy < static_cast<i32>(ctx.End); ++cy) {
                for (usize li {first}; li < last; ++li) {
                    auto const& sweep {sweeps[li - first]};
                    if (cy < sweep.CyMin || cy > sweep.CyMax) { continue; }

                    auto const&   lt {_lights[li]};
                    point_d const lightXY {lt.Position.xy()};

                    for (i32 cx {sweep.CxMin}; cx <= sweep.CxMax; ++cx) {
                        point_d const cellCenter {cx + 0.5, cy + 0.5};
                        point_d const toLightXY {lightXY - cellCenter};
                        auto const&   params {_params[li]};

                        auto const slp {lvl.map().slopes_at(point_i {cx, cy})};
                        f64 const  lowZ {std::min({slp.Floor.TL, slp.Floor.TR, slp.Floor.BL, slp.Floor.BR})};
                        f64 const  highZ {std::max({slp.Ceiling.TL, slp.Ceiling.TR, slp.Ceiling.BL, slp.Ceiling.BR})};
                        f64 const  dz {std::max({lowZ - lt.Position.Z, lt.Position.Z - highZ, 0.0})};

                        // the point of the cell nearest to the light decides: if even there the light is too weak to show, the cell does not list it
                        f64 const nearX {std::max(std::abs(toLightXY.X) - 0.5, 0.0)};
                        f64 const nearY {std::max(std::abs(toLightXY.Y) - 0.5, 0.0)};
                        f64 const nearSq {(nearX * nearX) + (nearY * nearY) + (dz * dz)};
                        if (nearSq >= params.RangeSq) { continue; }

                        f64 const ratio {nearSq * params.InvRangeSq};
                        f64 const envelope {1.0 - (ratio * ratio)};
                        f64 const strength {envelope * envelope / std::max(nearSq, 0.01) * std::max({params.R, params.G, params.B})};
                        if (strength < MIN_CELL_LIGHT) { continue; }

                        if (auto const parts {seen_parts(point_i {cx, cy}, lightXY)}) {
                            _cellLights[PixelIndex(MAP_WIDTH, cx, cy)].push_back({.Light = static_cast<u32>(li), .Seen = *parts});
                        }
                    }
                }
            }
        },
                                  MAP_HEIGHT);
    }

    if (!moving) {
        for (usize i {0}; i < cellCount; ++i) { _staticSizes[i] = _cellLights[i].size(); }
    }
}

auto lighting::lights() const -> std::span<light_params const> { return _params; }

auto lighting::lights_at(point_i map) const -> std::span<cell_light const>
{
    if (!map_grid::Size.contains(map) || _cellLights.empty()) { return {}; }
    return _cellLights[PixelIndex(MAP_WIDTH, map.X, map.Y)];
}

// where a surface inside a blocking cell (a door) is seen from: just outside the cell, on the way to the viewer
static auto ViewerSide(point_d pos, point_d viewer) -> point_d
{
    point_d const diff {viewer - pos};
    f64 const     dist {diff.length()};
    if (dist < EPSILON) { return pos; }

    point_d const dir {diff / dist};
    f64 const     t {cell_walk {pos, dir}.exit() + SURFACE_LIGHT_BIAS};
    return t < dist ? pos + (dir * t) : pos;
}

auto lighting::surface_in_cell(map const& map, light_viewer const& viewer, point_i cell, u32 lightMask) const -> lit_surface
{
    return {*this, map, viewer, span_in_cell(cell, lightMask)};
}

auto lighting::surface_at(map const& map, light_viewer const& viewer, point_d pos, u32 lightMask) const -> lit_surface
{
    return {*this, map, viewer, span_at(map, viewer, pos, lightMask)};
}

auto lighting::span_in_cell(point_i cell, u32 lightMask) const -> light_span
{
    return {.Mask = lightMask, .InBlocker = blocks_light(cell), .Entries = lights_at(cell)};
}

auto lighting::span_at(map const& map, light_viewer const& viewer, point_d pos, u32 lightMask) const -> light_span
{
    auto span {span_in_cell(WorldToCell(pos), lightMask)};
    span.Resolved = true;

    point_d const visibleFrom {span.InBlocker ? ViewerSide(pos, viewer.Position) : pos};
    if ((lightMask & LIGHT_LAYER_WORLD) != 0) { span.Glow = glow_at(visibleFrom); }

    for (auto const& entry : span.Entries) {
        if (reaches(span, map, pos, visibleFrom, entry)) { span.Reaching.push_back(entry.Light); }
    }

    return span;
}

auto lighting::reaches(light_span const& span, map const& map, point_d pos, point_d visibleFrom, cell_light const& entry) const -> bool
{
    auto const& lt {_params[entry.Light]};
    if ((lt.Layers & span.Mask) == 0) { return false; }

    // too far in the plane: no height brings it into range
    if ((lt.Position - pos).length_squared() >= lt.RangeSq) { return false; }

    // a cell at a shadow edge is lit only where its part sees the light
    if (!entry.sees(pos)) { return false; }

    // a surface in a blocking cell (a door, a pillar) has two sides: what lights it is what its viewer's side sees
    return !span.InBlocker || (map.has_line_of_sight(visibleFrom, lt.Position) && map.has_line_of_sight_from_surface(pos, lt.Position));
}

auto lighting::accumulate(light_span const& span, map const& map, light_viewer const& viewer, point_d pos, f64 z, std::optional<point3_d> const& normal) const -> color_d
{
    // Calculates light attenuation using inverse-square distance law combined with
    // a smooth quartic falloff envelope: (1 - (dist^4 / range^4))^2 / dist^2. Only for distSq < rangeSq, so the envelope stays in 0..1.
    static auto compute_falloff {[](f64 distSq, f64 invRangeSq) -> f64 {
        f64 const ratio {distSq * invRangeSq};
        f64 const base {1.0 - (ratio * ratio)};
        return (base * base) / (distSq > 0.01 ? distSq : 0.01);
    }};

    // adds what a light gives a surface to `total`
    static auto add_light_contribution {[](light_params const& light, point_d const& surPos, f64 surZ, std::optional<point3_d> const& surNormal, color_d& total) {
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

    static auto tone_map {[](f64 x) -> f64 { return x / (1.0 + x); }};

    constexpr static f64 VIEWER_LIGHT_YIELD {0.85}; // how much of the viewer's own light the other lights push out where they are strong

    color_d total {};
    color_d viewerLight {};

    if ((span.Mask & LIGHT_LAYER_WORLD) != 0) { add_light_contribution(viewer.Light, pos, z, std::nullopt, viewerLight); }

    if (span.Resolved) {
        total += span.Glow;
        for (u32 index : span.Reaching) { add_light_contribution(_params[index], pos, z, normal, total); }
    } else {
        // a surface inside a blocking cell (a door) has two sides: what lights it is what the viewer's side sees
        point_d const visibleFrom {span.InBlocker ? ViewerSide(pos, viewer.Position) : pos};

        if ((span.Mask & LIGHT_LAYER_WORLD) != 0) { total += glow_at(visibleFrom); } // emissive floors

        for (auto const& entry : span.Entries) {
            if (reaches(span, map, pos, visibleFrom, entry)) { add_light_contribution(_params[entry.Light], pos, z, normal, total); }
        }
    }

    // the viewer's light is white and would wash out the colors of the other lights: it gives way where they are strong
    f64 const others {std::min(std::max({total.R, total.G, total.B}), 1.0)};
    total += viewerLight * (1.0 - (VIEWER_LIGHT_YIELD * others));

    return {.R = tone_map(total.R), .G = tone_map(total.G), .B = tone_map(total.B)};
}

static constexpr f64 GLOW_INTENSITY {0.6}; // how strongly an emissive floor lights its surroundings, at the floor itself

auto lighting::glow_at(point_d pos) const -> color_d
{
    if (_glow.empty()) { return {}; }

    f64 const u {pos.X - 0.5};
    f64 const v {pos.Y - 0.5};
    i32 const x0 {static_cast<i32>(std::floor(u))};
    i32 const y0 {static_cast<i32>(std::floor(v))};
    f64 const fx {u - x0};
    f64 const fy {v - y0};

    // blends the four nearest cells, but only the open ones: a wall must neither take glow nor pass it on to the other side.
    // The cell diagonal to the one `pos` is in only counts if both cells next to it are open as well, otherwise its glow would
    // come through the corner where the walls meet
    auto const open {[&](i32 x, i32 y) { return map_grid::Size.contains(point_i {x, y}) && _blocked[PixelIndex(MAP_WIDTH, x, y)] == 0; }};
    i32 const  ownX {fx < 0.5 ? x0 : x0 + 1};
    i32 const  ownY {fy < 0.5 ? y0 : y0 + 1};

    color_d    sum {};
    f64        weights {0.0};
    auto const add {[&](i32 x, i32 y, f64 weight) {
        if (!open(x, y)) { return; }
        if (x != ownX && y != ownY && !(open(x, ownY) && open(ownX, y))) { return; }

        sum += _glow[PixelIndex(MAP_WIDTH, x, y)] * weight;
        weights += weight;
    }};
    add(x0, y0, (1.0 - fx) * (1.0 - fy));
    add(x0 + 1, y0, fx * (1.0 - fy));
    add(x0, y0 + 1, (1.0 - fx) * fy);
    add(x0 + 1, y0 + 1, fx * fy);

    return weights > EPSILON ? sum * (1.0 / weights) : color_d {};
}

auto lighting::blocks_light(point_i cell) const -> bool
{
    return map_grid::Size.contains(cell) && !_blocked.empty() && _blocked[PixelIndex(MAP_WIDTH, cell.X, cell.Y)] != 0;
}

void lighting::invalidate() { _dirty = true; }

void lighting::rebuild_blocking(level const& lvl)
{
    auto const& map {lvl.map()};

    _blocked.assign(static_cast<usize>(MAP_WIDTH) * MAP_HEIGHT, 0);
    for (i32 cy {0}; cy < MAP_HEIGHT; ++cy) {
        for (i32 cx {0}; cx < MAP_WIDTH; ++cx) { _blocked[PixelIndex(MAP_WIDTH, cx, cy)] = map.is_blocking_light(point_i {cx, cy}) ? 1 : 0; }
    }
}

// The glow: every open cell whose floor has a FloorEmissive and a FloorGlowRange spreads its FloorGlowColor over the open cells around it,
// with a smooth falloff and only where they can see it.
void lighting::rebuild_glow(level const& lvl)
{
    auto const& map {lvl.map()};

    _glow.assign(static_cast<usize>(MAP_WIDTH) * MAP_HEIGHT, color_d {});
    bool any {false};

    auto const spread {[&](point_i source, color_d const& emitted, f64 range) {
        any = true;
        f64 const rangeSq {range * range};
        i32 const reach {static_cast<i32>(std::ceil(range))};

        for (i32 dy {-reach}; dy <= reach; ++dy) {
            for (i32 dx {-reach}; dx <= reach; ++dx) {
                point_i const cell {source.X + dx, source.Y + dy};
                if (!map_grid::Size.contains(cell)) { continue; }

                auto const index {PixelIndex(MAP_WIDTH, cell.X, cell.Y)};
                if (_blocked[index] != 0) { continue; }

                f64 const distSq {static_cast<f64>((dx * dx) + (dy * dy))};
                if (distSq >= rangeSq) { continue; }
                if (distSq > 0.0 && !map.has_line_of_sight({source.X + 0.5, source.Y + 0.5}, {cell.X + 0.5, cell.Y + 0.5})) { continue; }

                f64 const falloff {1.0 - (distSq / rangeSq)};
                _glow[index] += emitted * (falloff * falloff);
            }
        }
    }};

    for (i32 cy {0}; cy < MAP_HEIGHT; ++cy) {
        for (i32 cx {0}; cx < MAP_WIDTH; ++cx) {
            point_i const cell {cx, cy};
            if (_blocked[PixelIndex(MAP_WIDTH, cx, cy)] != 0) { continue; }

            auto const floor {map.surface_at(cell)};
            if (floor.FloorEmissive > 0.0 && floor.FloorGlowRange > 0.0) {
                spread(cell, ToColorD(floor.FloorGlowColor) * (floor.FloorEmissive * GLOW_INTENSITY), floor.FloorGlowRange);
            }
        }
    }

    if (!any) { _glow.clear(); } // glow_at has nothing to do then
}
