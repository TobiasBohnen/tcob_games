// Copyright (c) 2026 Tobias Bohnen
//
// This software is released under the MIT License.
// https://opensource.org/licenses/MIT

#pragma once

#include "Common.hpp"

struct player_settings {
    f64 MoveSpeed {4.0};
    f64 MaxPitch {0.35}; // radians, how far up and down the player can look

    f64 BobHeight {0};

    f64 LightRange {6.0};
    f64 LightIntensity {2.0};
};

// which hand holds the weapon; with both, what is fired comes out of the middle
enum class weapon_hand : u8 {
    Right,
    Left,
    Both
};

class player {
public:
    player_settings Settings {};

    point_d Position {};
    f64     EyeZ {0.0};
    point_d Direction {};
    point_d Plane {};
    f64     Pitch {0.0}; // radians, positive looks up

    bool Cheater {false};

    void move(level const& lvl, f64 forwardAmount, f64 strafeAmount, f64 rotateAmount);
    void tilt(f64 amount); // up for positive amounts, in radians

    void update(milliseconds deltaTime, level const& lvl);

    auto bob_amount() const -> f64;
    void switch_hand(); // right, left, both, right again
    auto hands() const -> weapon_hand;

    void fire(level& level, bool alt);

    static constexpr f64 Radius {0.25};
    static constexpr f64 Height {0.6};

private:
    auto look_direction() const -> point3_d;                 // unit vector, where the player is looking
    auto hand_origin(f64 side) const -> point3_d;            // where a shot from the hand on this side starts: 1 for the right, -1 for the left, 0 for the middle
    auto shot_origin() const -> point3_d;                    // where what the player fires starts: the hand that holds the weapon
    auto shot_direction(level const& lvl) const -> point3_d; // unit vector from there to the point that the player is looking at

    weapon_hand _hands {weapon_hand::Right};
    bool        _doBob {false};
    f64         _bobPhase {0.0};
    f64         _bobAmount {0.0};

    milliseconds _fireCooldown {};
};
