// Copyright (c) 2026 Tobias Bohnen
//
// This software is released under the MIT License.
// https://opensource.org/licenses/MIT

#include "Particles.hpp"

#include <algorithm>
#include <cmath>

#include "Common.hpp"
#include "Map.hpp"
#include "Walls.hpp"

// a random direction within the cone around `axis`, spread evenly over the cone
static auto RandomInCone(rng& gen, point3_d const& axis, f64 spread) -> point3_d
{
    point3_d const n {axis.normalized()};
    if (spread <= EPSILON) { return n; }

    point3_d const helper {std::abs(n.Z) < 0.9 ? point3_d {.X = 0.0, .Y = 0.0, .Z = 1.0} : point3_d {.X = 1.0, .Y = 0.0, .Z = 0.0}};
    point3_d const u {n.cross(helper).normalized()};
    point3_d const v {n.cross(u)};

    f64 const cosT {gen(std::cos(spread), 1.0)};
    f64 const sinT {std::sqrt(std::max(1.0 - (cosT * cosT), 0.0))};
    f64 const phi {gen(0.0, TAU)};
    return (n * cosT) + (u * (sinT * std::cos(phi))) + (v * (sinT * std::sin(phi)));
}

auto particles::style(u8 idx) const -> particle_style const&
{
    return _styles[idx < _styles.size() ? idx : 0];
}

void particles::set_style(u8 idx, particle_style const& newStyle)
{
    if (idx >= _styles.size()) { _styles.resize(static_cast<usize>(idx) + 1); }
    _styles[idx] = newStyle;
}

void particles::emit(u8 styleIdx, point3_d const& pos, point3_d const& dir, u32 count)
{
    static rng gen;

    auto const& s {style(styleIdx)};
    for (u32 i {0}; i < count && _list.size() < MAX_PARTICLES; ++i) {
        f64 const speed {s.Speed * (1.0 - (s.SpeedJitter * gen(0.0, 1.0)))};
        f64 const life {std::max(s.Life * (1.0 - (s.LifeJitter * gen(0.0, 1.0))), EPSILON)};
        _list.push_back({.Position = pos, .Velocity = RandomInCone(gen, dir, s.Spread) * speed, .Age = 0.0, .Life = life, .Style = styleIdx});
    }
}

void particles::update(f64 dt, ::map const& levelMap)
{
    for (auto& p : _list) {
        auto const& s {style(p.Style)};

        p.Age += dt;
        if (p.Age >= p.Life) { continue; }

        p.Velocity = (p.Velocity + (s.Gravity * dt)) * std::exp(-s.Drag * dt);
        p.Position = p.Position + (p.Velocity * dt);

        // gone when it touches a wall, the floor or the ceiling
        point_d const xy {p.Position.xy()};
        point_i const cell {WorldToCell(xy)};
        if (!map_grid::Size.contains(cell) || levelMap.is_normal_wall(cell)) {
            p.Age = p.Life;
            continue;
        }

        auto const slopes {levelMap.slopes_at(cell)};
        if (p.Position.Z < HeightAt(slopes.Floor, cell, xy) || p.Position.Z > HeightAt(slopes.Ceiling, cell, xy)) { p.Age = p.Life; }
    }

    std::erase_if(_list, [](particle const& p) { return p.Age >= p.Life; });
}
