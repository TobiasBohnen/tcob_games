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

    void fire(level& level, bool alt);

    static constexpr f64 Radius {0.25};
    static constexpr f64 Height {0.6};

private:
    auto look_direction() const -> point3_d;                 // unit vector, where the player is looking
    auto shot_origin() const -> point3_d;                    // where what the player fires starts: beside the weapon, not at the eye
    auto shot_direction(level const& lvl) const -> point3_d; // unit vector from there to the point that the player is looking at

    bool _doBob {false};
    f64  _bobPhase {0.0};
    f64  _bobAmount {0.0};

    milliseconds _fireCooldown {};
};
