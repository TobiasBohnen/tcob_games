// Copyright (c) 2026 Tobias Bohnen
//
// This software is released under the MIT License.
// https://opensource.org/licenses/MIT

#include "Decals.hpp"

#include <algorithm>
#include <cmath>
#include <span>
#include <utility>
#include <vector>

#include "Common.hpp"
#include "Shading.hpp"

constexpr static f64 TEXELS_PER_UNIT {static_cast<f64>(WALL_SIZE.Width)};

static auto CellKey(point_i cell) -> u64 { return (static_cast<u64>(static_cast<u32>(cell.X)) << 32) | static_cast<u32>(cell.Y); }

auto decals::style(u8 idx) const -> decal_style const&
{
    return _styles[idx < _styles.size() ? idx : 0];
}

void decals::set_style(u8 idx, decal_style const& newStyle)
{
    if (idx >= _styles.size()) { _styles.resize(static_cast<usize>(idx) + 1); }
    _styles[idx] = newStyle;
}

auto decals::expired(decal const& d, milliseconds now) const -> bool
{
    auto const life {style(d.Style).Life};
    return life > milliseconds::zero() && now - d.Born >= life;
}

auto decals::cells_of(decal const& d) const -> std::vector<point_i>
{
    auto const range {[&](f64 center) { return std::pair {static_cast<i32>(std::floor(center - d.Radius)), static_cast<i32>(std::floor(center + d.Radius))}; }};

    std::vector<point_i> result;
    if (d.Plane == decal_plane::Wall) {
        auto const& normal {d.Face.Normal};
        if ((normal.X == 0) == (normal.Y == 0)) { return {d.Cell}; } // a pillar or a diagonal wall stays in its cell

        auto const [from, to] {range(normal.X != 0 ? d.Position.Y : d.Position.X)};
        for (i32 i {from}; i <= to; ++i) { result.push_back(normal.X != 0 ? point_i {d.Cell.X, i} : point_i {i, d.Cell.Y}); }
        return result;
    }

    auto const [fromX, toX] {range(d.U)};
    auto const [fromY, toY] {range(d.V)};
    for (i32 y {fromY}; y <= toY; ++y) {
        for (i32 x {fromX}; x <= toX; ++x) { result.push_back({x, y}); }
    }
    return result;
}

void decals::remove(decal const& d)
{
    for (auto const cell : cells_of(d)) {
        auto const it {_cells.find(CellKey(cell))};
        if (it == _cells.end()) { continue; }

        std::erase_if(it->second, [&](decal const& other) { return other.Seed == d.Seed; });
        if (it->second.empty()) { _cells.erase(it); }
    }
}

void decals::add(decal d, milliseconds now)
{
    d.Seed   = _nextSeed++;
    d.Born   = now;
    d.U      = d.Plane == decal_plane::Wall ? d.Face.Along : d.Position.X;
    d.V      = d.Plane == decal_plane::Wall ? d.Position.Z : d.Position.Y;
    d.Radius = style(d.Style).Radius;

    while (!_order.empty() && (_order.size() >= MAX_DECALS || expired(_order.front(), now))) {
        remove(_order.front());
        _order.pop_front();
    }

    _order.push_back(d);
    for (auto const cell : cells_of(d)) { _cells[CellKey(cell)].push_back(d); }
}

auto decals::at(point_i cell) const -> std::span<decal const>
{
    if (_cells.empty()) { return {}; }

    auto const it {_cells.find(CellKey(cell))};
    return it == _cells.end() ? std::span<decal const> {} : it->second;
}

auto decals::on_face(point_i cell, vec_i normal, f64 along) const -> std::vector<decal const*>
{
    std::vector<decal const*> result;
    for (auto const& placed : at(cell)) {
        if (placed.Plane == decal_plane::Wall && placed.Face.Normal == normal && placed.reaches_u(along)) { result.push_back(&placed); }
    }
    return result;
}

auto decals::on_plane(point_i cell, decal_plane plane) const -> std::vector<decal const*>
{
    std::vector<decal const*> result;
    for (auto const& placed : at(cell)) {
        if (placed.Plane == plane) { result.push_back(&placed); }
    }
    return result;
}

auto decals::overlay_at(std::span<decal const* const> marks, f64 u, f64 v, milliseconds now) const -> decal_overlay
{
    decal_overlay result;
    for (auto const* mark : marks) { apply(*mark, u, v, now, result); }
    return result;
}

// per texel, so a decal is as coarse as the textures
auto decals::coverage(decal const& d, f64 u, f64 v, milliseconds now) const -> f64
{
    if (!d.reaches_u(u) || !d.reaches_v(v)) { return 0.0; } // nearly every pixel of a cell with a decal

    i32 const tx {static_cast<i32>(std::floor((d.U + d.offset_u(u)) * TEXELS_PER_UNIT)) - static_cast<i32>(std::floor(d.U * TEXELS_PER_UNIT))};
    i32 const ty {static_cast<i32>(std::floor(v * TEXELS_PER_UNIT)) - static_cast<i32>(std::floor(d.V * TEXELS_PER_UNIT))};

    f64 const reach {TEXELS_PER_UNIT * d.Radius};
    f64 const distSq {static_cast<f64>((tx * tx) + (ty * ty))};
    if (distSq >= reach * reach) { return 0.0; }

    auto const& s {style(d.Style)};

    f64 const solid {1.0 - (std::sqrt(distSq) / reach)};
    if (solid <= s.Roughness * HashUnit(tx, ty, d.Seed, 51)) { return 0.0; }

    f64 fade {1.0};
    if (s.Life > milliseconds::zero()) { fade = std::clamp((s.Life - (now - d.Born)).count() / 1000 / std::max(s.FadeTime.count() / 1000.0, EPSILON), 0.0, 1.0); }

    return s.Alpha * std::min(solid * 3.0, 1.0) * fade;
}

void decals::apply(decal const& d, f64 u, f64 v, milliseconds now, decal_overlay& overlay) const
{
    f64 const alpha {coverage(d, u, v, now)};
    if (alpha <= 0.0) { return; }

    f64 const total {overlay.Alpha + alpha - (overlay.Alpha * alpha)};
    overlay.Color = ((overlay.Color * (overlay.Alpha * (1.0 - alpha))) + (style(d.Style).Color * alpha)) * (1.0 / total);
    overlay.Alpha = total;
}
