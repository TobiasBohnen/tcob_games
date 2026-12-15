// Copyright (c) 2026 Tobias Bohnen
//
// This software is released under the MIT License.
// https://opensource.org/licenses/MIT

#include "Player.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>

#include "Common.hpp"
#include "Level.hpp"
#include "LevelObject.hpp"
#include "Lighting.hpp"
#include "TextureCache.hpp"
#include "Walls.hpp"

void player::move(level const& lvl, f64 forwardAmount, f64 strafeAmount, f64 rotateAmount)
{
    // a position is reachable if the step up is climbable and nothing blocks it
    auto const can_go {[&](point_d const& pos) { return lvl.can_move_to(Position, pos, Radius, Height, EyeZ, false, 0); }};

    // full move first, then slide along either axis
    auto const try_move {[&](point_d const& newPos) {
        if (can_go(newPos)) {
            Position = newPos;
        } else if (can_go({Position.X, newPos.Y})) {
            Position.Y = newPos.Y;
        } else if (can_go({newPos.X, Position.Y})) {
            Position.X = newPos.X;
        } else {
            return;
        }
        _doBob = true;
    }};

    // Move Forward/Backward
    if (forwardAmount != 0) { try_move(Position + (Direction * forwardAmount)); }

    // Strafe Left/Right (perpendicular to Direction)
    if (strafeAmount != 0) {
        auto const strafe {-Direction.as_perpendicular()};
        try_move(Position + (strafe * strafeAmount));
    }

    // Rotate (both direction and plane vectors must rotate together)
    if (rotateAmount != 0) {
        f64 const oldDirX {Direction.X};
        Direction.X = (Direction.X * std::cos(rotateAmount)) - (Direction.Y * std::sin(rotateAmount));
        Direction.Y = (oldDirX * std::sin(rotateAmount)) + (Direction.Y * std::cos(rotateAmount));

        f64 const oldPlaneX {Plane.X};
        Plane.X = (Plane.X * std::cos(rotateAmount)) - (Plane.Y * std::sin(rotateAmount));
        Plane.Y = (oldPlaneX * std::sin(rotateAmount)) + (Plane.Y * std::cos(rotateAmount));
    }
}

void player::update(milliseconds deltaTime, level const& lvl)
{
    constexpr static f64 EYE_HEIGHT {0.5}; // eye height above the floor under the player
    EyeZ = lvl.floor_z_at(Position) + EYE_HEIGHT;

    _fireCooldown -= deltaTime;

    constexpr f64 bobSpeed {8.0};

    auto const dt {deltaTime.count() / 1000};

    if (_doBob) {
        _bobPhase += dt * bobSpeed;
        _bobAmount = std::abs(std::sin(_bobPhase)) * Settings.BobHeight;
        _doBob     = false;
        return;
    }
    if (_bobAmount != 0.0) {
        _bobPhase  = 0.0;
        _bobAmount = std::max(_bobAmount - (dt * Settings.BobHeight * 4.0), 0.0);
    }
}

auto player::bob_amount() const -> f64
{
    return _bobAmount;
}

void player::fire(level& level, bool alt)
{
    if (_fireCooldown > 0s) { return; }
    _fireCooldown = 200ms;

    if (!alt) {
        constexpr f64 BALL_SIZE {0.05};

        sprite_object const sprite {.Size    = {BALL_SIZE, BALL_SIZE},
                                    .Texture = ballTexture,
                                    .Glow    = 1.0};

        // the light sits in the middle of the ball: an offset from the projectile
        light_source const light {.Position  = {.Z = BALL_SIZE * 0.5},
                                  .Range     = 2.5,
                                  .Color     = colors::Blue,
                                  .Intensity = 1.5};

        f64 const forwardOffset {0.4};
        f64 const rightOffset {0.2};

        f64 const fwdX {Direction.X};
        f64 const fwdY {Direction.Y};
        f64 const rightX {-fwdY};
        f64 const rightY {fwdX};
        f64 const spawnX {Position.X + (forwardOffset * fwdX) + (rightOffset * rightX)};
        f64 const spawnY {Position.Y + (forwardOffset * fwdY) + (rightOffset * rightY)};

        object_desc const desc {.Position = {.X = spawnX, .Y = spawnY, .Z = EyeZ - 0.15},
                                .Visual   = sprite,
                                .LifeTime = 5s};

        // the light of the ball flickers and shifts between blue and cyan
        light_effect const effect {.Colors      = {{10, 10, 255}, {10, 255, 255}},
                                   .ColorRate   = 3.0,
                                   .Flicker     = 0.4,
                                   .FlickerRate = 10.0};

        auto& ball {level.spawn_object<projectile>(desc, BALL_SIZE * BALL_SIZE, Direction * 10, uid {})};
        ball.Light       = light;
        ball.Effect      = effect;
        ball.OnEnterCell = [](auto& lvl, point_i cell) {
            auto const s {lvl.map().surface_at(cell)};
            lvl.map().set_heights(cell, s.FloorZ + 0.02, s.CeilingZ - 0.02);
        };
    } else {
        constexpr f64 FORWARD_OFFSET {0.4};
        constexpr f64 RIGHT_OFFSET {0.2};

        auto const    dir {Direction};
        point_d const right {-dir.Y, dir.X};
        auto const    start {Position + (dir * FORWARD_OFFSET) + (right * RIGHT_OFFSET)};

        // a crackling beam that runs through blue, white and violet
        light_effect const effect {.Colors      = {colors::Blue, colors::White, colors::Violet},
                                   .ColorRate   = 8.0,
                                   .Flicker     = 0.6,
                                   .FlickerRate = 18.0};

        auto& ray {level.spawn_object<beam>({.Name     = "beam",
                                             .Position = point3_d::Lift(start, EyeZ - 0.15)},
                                            light_beam {.Radius = 0.02, .Color = colors::Blue, .LightRange = 0.5},
                                            uid {},
                                            beam_motion {.Direction  = point3_d::Lift(dir, 0.0),
                                                         .Length     = 10.5,
                                                         .Speed      = 20.0,
                                                         .ForkChance = 3.0,
                                                         .Forks      = 1})};
        ray.Effect      = effect;
        ray.OnEnterCell = [](auto& lvl, point_i cell) {
            auto const s {lvl.map().surface_at(cell)};
            lvl.map().set_heights(cell, s.FloorZ - 0.02, s.CeilingZ + 0.02);
        };
        ray.OnCollision = [](auto& lvl, auto const& ev) {
            floor_cell fc;
            fc.Surface.CeilingTexture = SKY_TEXTURE;
            fc.Surface.FloorTexture   = 2;
            if (map_grid::Size.contains(ev.By.Cell)) {
                lvl.map().set_cell(ev.By.Cell, fc);
            }
        };
    }
}
