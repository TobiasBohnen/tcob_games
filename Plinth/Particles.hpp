// Copyright (c) 2026 Tobias Bohnen
//
// This software is released under the MIT License.
// https://opensource.org/licenses/MIT

#pragma once

#include "Common.hpp"

#include <span>
#include <vector>

class map;

// how a kind of particle looks and moves; registered under an index, see particles::set_style
struct particle_style {
    f64      Life {0.5};        // seconds
    f64      LifeJitter {0.0};  // 0..1: how much shorter than Life a particle lives at most
    f64      Speed {0.0};       // units per second along the direction it is emitted in
    f64      SpeedJitter {0.0}; // 0..1: how much slower than Speed a particle is at most
    f64      Spread {0.0};      // radians: half the opening angle of the cone around the direction; pi: any direction
    point3_d Gravity {};        // units per second squared, a negative Z falls
    f64      Drag {0.0};        // how fast it slows down, per second
    f64      SizeStart {0.03};  // world units, at birth
    f64      SizeEnd {0.0};     // world units, when it dies
    color_d  ColorStart {COLOR_WHITE};
    color_d  ColorEnd {COLOR_WHITE};
    f64      AlphaStart {1.0};
    f64      AlphaEnd {0.0};
    bool     Additive {true}; // glow instead of alpha blend
};

struct particle {
    point3_d Position {};
    point3_d Velocity {};
    f64      Age {0.0};
    f64      Life {1.0};
    u8       Style {0};
};

class particles {
public:
    static constexpr usize MAX_PARTICLES {4096};

    auto style(u8 idx) const -> particle_style const&;
    void set_style(u8 idx, particle_style const& newStyle);

    void emit(u8 styleIdx, point3_d const& pos, point3_d const& dir, u32 count = 1);

    void update(f64 dt, ::map const& levelMap);

    auto all() const -> std::span<particle const> { return _list; }

private:
    static constexpr usize INITIAL_STYLES {16};

    std::vector<particle_style> _styles {INITIAL_STYLES};
    std::vector<particle>       _list;
};
