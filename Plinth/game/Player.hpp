// Copyright (c) 2026 Tobias Bohnen
//
// This software is released under the MIT License.
// https://opensource.org/licenses/MIT

#pragma once

#include <vector>

#include "Common.hpp"

enum class crosshair_type : u8 {
    Cross,
    Dot,
    CrossDot,
    Diagonal,
    Circle,
    Diamond,
    Chevron,
    Corners
};

struct player_settings {
    f64 MoveSpeed {4.0};

    f64 BobHeight {0};

    f64 LightRange {6.0};
    f64 LightIntensity {2.0};

    crosshair_type Crosshair {crosshair_type::Cross};
    bool           Cheater {false};
};

// which hand holds the weapon; with both, what is fired comes out of the middle
enum class weapon_hand : u8 {
    Right,
    Left,
    Both
};

// a point of a special movement; values in between are eased
struct move_key {
    seconds Duration {};   // how long this key takes
    f64     Roll {0.0};    // radians, positive to the right
    f64     Forward {0.0}; // cells from the start
    f64     Strafe {0.0};  // cells to the right from the start
    f64     Height {0.0};  // cells above the floor
};

// starts with all values at 0; the last key ends the movement
using player_move = std::vector<move_key>;

class player {
public:
    player_settings Settings {};

    point_d Position {};
    f64     EyeZ {0.0};
    vec_d   Direction {};
    vec_d   Plane {};
    f64     Pitch {0.0}; // radians, positive looks up

    void move(level const& lvl, f64 forwardAmount, f64 strafeAmount, f64 rotateAmount);
    void tilt(f64 amount);
    void set_move(player_move move);

    void update(seconds deltaTime, level const& lvl);

    auto bob_amount() const -> f64;
    auto roll_angle() const -> f64;
    auto light_direction() const -> vec3_d;
    void cycle_hand(bool next);
    auto hands() const -> weapon_hand;

    void fire(level& level, bool alt);

    static constexpr f64 Radius {0.25};
    static constexpr f64 Height {0.6};

private:
    auto look_direction() const -> vec3_d;
    auto hand_origin(f64 side) const -> point3_d;
    auto shot_origin() const -> point3_d;
    auto shot_direction(level const& lvl) const -> vec3_d;

    weapon_hand _hands {weapon_hand::Right};
    bool        _doBob {false};
    f64         _bobPhase {0.0};
    f64         _bobAmount {0.0};

    milliseconds _fireCooldown {};

    player_move _move {};
    seconds     _moveTime {};

    vec3_d _lightDirection {};
    f64    _swayPhase {0.0};
    f64    _swayAmount {0.0};
};
