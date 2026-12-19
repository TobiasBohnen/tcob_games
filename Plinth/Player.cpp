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
#include "Map.hpp"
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

void player::look(f64 amount) { Pitch = std::clamp(Pitch + amount, -Settings.MaxPitch, Settings.MaxPitch); }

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

// the direction from `from` to the point that the crosshair is on, so that what is fired from `from` lands in the middle of it
static auto AimAt(level const& lvl, player const& player, point3_d from) -> point3_d
{
    constexpr f64 MAX_DISTANCE {30.0};
    constexpr f64 MIN_DISTANCE {1.0}; // a target closer than this would be behind where the shot starts
    constexpr f64 STEP {0.1};
    constexpr f64 RADIUS {0.02};

    point3_d const eye {point3_d::Lift(player.Position, player.EyeZ)};
    point3_d const look {player.look_direction()};

    f64 distance {MAX_DISTANCE};
    for (f64 d {0.0}; d < MAX_DISTANCE; d += STEP) {
        if (lvl.find_blocker((eye + (look * d)).xy(), (eye + (look * (d + STEP))).xy(), RADIUS, 0.0, eye.Z + (look.Z * (d + STEP)), true, uid {})) {
            distance = d;
            break;
        }
    }

    return ((eye + (look * std::max(distance, MIN_DISTANCE))) - from).normalized();
}

auto player::look_direction() const -> point3_d { return point3_d::Lift(Direction * std::cos(Pitch), std::sin(Pitch)); }

void player::fire(level& level, bool alt)
{
    constexpr static f64 FLASH_TIME {0.125};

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
                                  .Color     = ToColorD(colors::Blue),
                                  .Intensity = 1.5};

        f64 const forwardOffset {0.4};
        f64 const rightOffset {0.2};

        point3_d const look {look_direction()};
        point_d const  right {-Direction.Y, Direction.X};
        point_d const  spawn {Position + (look.xy() * forwardOffset) + (right * rightOffset)};

        point3_d const origin {point3_d::Lift(spawn, EyeZ - 0.15 + (look.Z * forwardOffset))};

        object_desc const desc {.Position = origin,
                                .Visual   = sprite,
                                .LifeTime = 5s};

        // the light of the ball flickers and shifts between blue and cyan
        light_effect const effect {.Colors      = {{.R = 0.04, .G = 0.04, .B = 1.0}, {.R = 0.04, .G = 1.0, .B = 1.0}},
                                   .ColorRate   = 3.0,
                                   .Flicker     = 0.4,
                                   .FlickerRate = 10.0};

        auto& ball {level.spawn_object<projectile>(desc, BALL_SIZE * BALL_SIZE, AimAt(level, *this, origin) * 10, uid {})};
        ball.Light       = light;
        ball.Effect      = effect;
        ball.Stream      = particle_stream {.Style = 0, .Rate = 60.0, .Offset = {.Z = BALL_SIZE * 0.5}};
        ball.OnCollision = [](auto& lvl, auto const& ev) {
            // away from the thing it hit
            auto const out {ev.At - point3_d::Lift(point_d {ev.By.Cell.X + 0.5, ev.By.Cell.Y + 0.5}, ev.At.Z)};
            lvl.particles().emit(1, ev.At, out, 40);
            lvl.particles().emit(2, ev.At, out, 8);

            if (ev.By.Kind == block_kind::Object && ev.By.Object) {
                if (auto* target {lvl.find_object(*ev.By.Object)}) {
                    if (auto* voxel {base_of(*target).voxel()}) {
                        voxel->Effect = voxel_effect {.Tint        = {.R = 1.0, .G = 0.15, .B = 0.15},
                                                      .TintAmount  = 1.0,
                                                      .TintGlow    = 0.6,
                                                      .BlinkRate   = 12.0,
                                                      .ShakeAmount = 0.04,
                                                      .LifeTime    = 2.3,
                                                      .Dissolve    = true};
                    }
                }
            }

            object_desc const flashDesc {.Position = ev.At, .LifeTime = std::chrono::duration_cast<milliseconds>(std::chrono::duration<f64>(FLASH_TIME))};
            auto&             flash {lvl.template spawn_object<projectile>(flashDesc, 0.0, point3_d {}, uid {})};
            flash.Light  = light_source {.Range = 1.5, .Color = {.R = 0.8, .G = 1.0, .B = 1.0}, .Intensity = 5.5};
            flash.Effect = light_effect {.LifeTime = FLASH_TIME};

            if (auto* obj {lvl.find_object(ev.Id)}) { base_of(*obj).kill(); }
        };
        ball.OnEnterCell = [](auto& lvl, point_i cell) {
            auto const s {lvl.map().surface_at(cell)};
            //  lvl.map().set_heights(cell, s.FloorZ + 0.02, s.CeilingZ - 0.02);
        };
    } else {
        constexpr f64 FORWARD_OFFSET {0.4};
        constexpr f64 RIGHT_OFFSET {0.2};

        point3_d const look {look_direction()};
        point_d const  right {-Direction.Y, Direction.X};
        point_d const  start {Position + (look.xy() * FORWARD_OFFSET) + (right * RIGHT_OFFSET)};
        point3_d const origin {point3_d::Lift(start, EyeZ - 0.15 + (look.Z * FORWARD_OFFSET))};

        // a crackling beam that runs through blue, white and violet
        light_effect const effect {.Colors      = {ToColorD(colors::Blue), ToColorD(colors::White), ToColorD(colors::Violet)},
                                   .ColorRate   = 8.0,
                                   .Flicker     = 0.6,
                                   .FlickerRate = 18.0};

        auto& ray {level.spawn_object<beam>({.Name     = "beam",
                                             .Position = origin},
                                            light_beam {.Radius = 0.02, .Color = ToColorD(colors::Blue), .LightRange = 0.5},
                                            uid {},
                                            beam_motion {.Direction  = AimAt(level, *this, origin),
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
                //    lvl.map().set_cell(ev.By.Cell, fc);
            }

            if (ev.By.Kind == block_kind::Object && ev.By.Object) {
                if (auto* target {lvl.find_object(*ev.By.Object)}) {
                    if (auto* voxel {base_of(*target).voxel()}) {
                        voxel->Effect = voxel_effect {.Tint        = {.R = 1.0, .G = 0.85, .B = 0.15},
                                                      .TintAmount  = 1.0,
                                                      .TintGlow    = 0.6,
                                                      .BlinkRate   = 12.0,
                                                      .ShakeAmount = 0.04,
                                                      .LifeTime    = 0.3};
                    }
                }
            }

            object_desc const flashDesc {.Position = ev.At, .LifeTime = std::chrono::duration_cast<milliseconds>(std::chrono::duration<f64>(FLASH_TIME))};
            auto&             flash {lvl.template spawn_object<projectile>(flashDesc, 0.0, point3_d {}, uid {})};
            flash.Light  = light_source {.Range = 1.5, .Color = {.R = 1.0, .G = 0.2, .B = 1.0}, .Intensity = 5.5};
            flash.Effect = light_effect {.LifeTime = FLASH_TIME};
        };
    }
}
