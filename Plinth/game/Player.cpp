// Copyright (c) 2026 Tobias Bohnen
//
// This software is released under the MIT License.
// https://opensource.org/licenses/MIT

#include "Player.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <utility>

#include "Common.hpp"
#include "Level.hpp"
#include "LevelObject.hpp"
#include "Lighting.hpp"
#include "Map.hpp"
#include "TextureCache.hpp"
#include "Voxel.hpp"
#include "Walls.hpp"

// what a shot is stopped by: the ball and the beam are this thick, and so is the line of sight that they are aimed along
constexpr f64 SHOT_RADIUS {0.02};

// slow at the start and at the end
static auto Ease(f64 t) -> f64 { return t * t * (3.0 - (2.0 * t)); }

static auto SampleMove(player_move const& keys, seconds time) -> move_key
{
    move_key prev {};
    for (auto const& next : keys) {
        if (time < next.Duration) {
            f64 const t {Ease(time / next.Duration)};
            return {.Roll    = helper::lerp(prev.Roll, next.Roll, t),
                    .Forward = helper::lerp(prev.Forward, next.Forward, t),
                    .Strafe  = helper::lerp(prev.Strafe, next.Strafe, t),
                    .Height  = helper::lerp(prev.Height, next.Height, t)};
        }

        time -= next.Duration;
        prev = next;
    }

    return prev;
}

static auto MoveLength(player_move const& keys) -> seconds
{
    seconds retValue {};
    for (auto const& key : keys) { retValue += key.Duration; }
    return retValue;
}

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
        Direction = Rotate(Direction, rotateAmount);
        Plane     = Rotate(Plane, rotateAmount);
    }
}

void player::tilt(f64 amount)
{
    static constexpr f64 MAX_PITCH {0.6};
    Pitch = std::clamp(Pitch + amount, -MAX_PITCH, MAX_PITCH);
}

void player::set_move(player_move move)
{
    if (_move.empty()) { _move = std::move(move); }
}

void player::update(seconds deltaTime, level const& lvl)
{
    static constexpr f64 EYE_HEIGHT {0.5}; // eye height above the floor under the player
    EyeZ = lvl.floor_z_at(Position) + EYE_HEIGHT;

    _fireCooldown -= deltaTime;

    constexpr f64 bobSpeed {8.0};

    f64 const dt {deltaTime.count()};

    static constexpr f64 LIGHT_FOLLOW_RATE {5.0}; // lower: the light trails further behind
    _lightDirection = _lightDirection + ((look_direction() - _lightDirection) * (1.0 - std::exp(-LIGHT_FOLLOW_RATE * dt)));

    if (!_move.empty()) {
        auto const before {SampleMove(_move, _moveTime)};
        _moveTime += deltaTime;
        auto const after {SampleMove(_move, _moveTime)};

        move(lvl, after.Forward - before.Forward, before.Strafe - after.Strafe, 0.0);
        _doBob = false;

        // a jump stays below the ceiling
        constexpr f64 HEAD_GAP {0.05};
        auto const    cell {WorldToCell(Position)};
        f64 const     ceiling {HeightAt(lvl.map().slopes_at(cell).Ceiling, cell, Position)};
        EyeZ = std::min(EyeZ + after.Height, ceiling - HEAD_GAP);

        if (_moveTime >= MoveLength(_move)) {
            _move.clear();
            _moveTime = {};
        }
    }

    static constexpr f64 SWAY_EASE_RATE {8.0}; // how fast the swinging of the light starts and stops
    _swayAmount += ((_doBob ? 1.0 : 0.0) - _swayAmount) * (1.0 - std::exp(-SWAY_EASE_RATE * dt));
    if (_doBob) { _swayPhase += dt * bobSpeed; }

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

auto player::roll_angle() const -> f64
{
    return _move.empty() ? 0.0 : SampleMove(_move, _moveTime).Roll;
}

void player::cycle_hand(bool next)
{
    switch (_hands) {
    case weapon_hand::Right: _hands = next ? weapon_hand::Left : weapon_hand::Both; break;
    case weapon_hand::Left:  _hands = next ? weapon_hand::Both : weapon_hand::Right; break;
    case weapon_hand::Both:  _hands = next ? weapon_hand::Right : weapon_hand::Left; break;
    }
}

auto player::hands() const -> weapon_hand { return _hands; }

auto player::light_direction() const -> vec3_d
{
    // radians the light swings while walking
    static constexpr f64 SWAY_SIDE {0.10};
    static constexpr f64 SWAY_UP {0.08};

    f64 const    swing {std::sin(_swayPhase)};
    vec3_d const right {.X = -Direction.Y, .Y = Direction.X, .Z = 0.0};
    vec3_d const up {.X = 0.0, .Y = 0.0, .Z = 1.0};
    auto const   offset {(right * (swing * SWAY_SIDE)) + (up * ((std::abs(swing) - 0.5) * SWAY_UP))}; // down between the steps
    return (_lightDirection.normalized() + (offset * _swayAmount)).normalized();
}

auto player::look_direction() const -> vec3_d { return vec3_d::Lift(Direction * std::cos(Pitch), std::sin(Pitch)); }

auto player::hand_origin(f64 side) const -> point3_d
{
    constexpr f64 FORWARD_OFFSET {0.2};
    constexpr f64 SIDE_OFFSET {0.1};
    constexpr f64 DROP {0.075};

    vec3_d const look {look_direction()};
    vec_d const  right {-Direction.Y, Direction.X};
    return point3_d::Lift(Position + (look.xy() * FORWARD_OFFSET) + (right * (side * SIDE_OFFSET)), EyeZ - DROP + (look.Z * FORWARD_OFFSET));
}

auto player::shot_origin() const -> point3_d
{
    f64 const side {_hands == weapon_hand::Right ? 1.0 : (_hands == weapon_hand::Left ? -1.0 : 0.0)};
    return hand_origin(side);
}

auto player::shot_direction(level const& lvl) const -> vec3_d
{
    constexpr f64 MAX_DISTANCE {30.0};
    constexpr f64 MIN_DISTANCE {0.5}; // a point closer than this would be behind where the shot starts
    constexpr f64 STEP {0.1};

    point3_d const eye {point3_d::Lift(Position, EyeZ)};
    vec3_d const   look {look_direction()};

    auto const blocked {[&](f64 start, f64 end) -> bool {
        auto const a {eye + (look * start)};
        auto const b {eye + (look * end)};
        return lvl.find_blocker(a.xy(), b.xy(), SHOT_RADIUS, 0.0, b.Z, true, uid {}).has_value();
    }};

    // the first thing on the line of sight, found in steps and then narrowed down
    f64 distance {MAX_DISTANCE};
    for (f64 d {0.0}; d < MAX_DISTANCE; d += STEP) {
        if (!blocked(d, d + STEP)) { continue; }

        distance = Bisect(d, d + STEP, 8, blocked).second;
        break;
    }

    return ((eye + (look * std::max(distance, MIN_DISTANCE))) - shot_origin()).normalized();
}

void player::fire(level& level, bool alt)
{
    static constexpr f64 FLASH_TIME {0.125};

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

        // the center of the ball is on the path of the shot
        object_desc const desc {.Position = shot_origin() - vec3_d {.Z = BALL_SIZE * 0.5},
                                .Visual   = sprite,
                                .LifeTime = 5s};

        // the light of the ball flickers and shifts between blue and cyan
        light_effect const effect {.Colors      = {{.R = 0.04, .G = 0.04, .B = 1.0}, {.R = 0.04, .G = 1.0, .B = 1.0}},
                                   .ColorRate   = 3.0,
                                   .Flicker     = 0.4,
                                   .FlickerRate = 10.0};

        auto& ball {level.spawn_object<projectile>(desc, SHOT_RADIUS, shot_direction(level) * 10, uid {})};
        ball.Light       = light;
        ball.Effect      = effect;
        ball.Stream      = particle_stream {.Style = 0, .Rate = 60.0, .Offset = {.Z = BALL_SIZE * 0.5}};
        ball.OnCollision = [](auto& lvl, auto const& ev) {
            // away from the thing it hit
            auto const out {ev.At - point3_d::Lift(point_d {ev.By.Cell.X + 0.5, ev.By.Cell.Y + 0.5}, ev.At.Z)};
            lvl.particles().emit(1, ev.At, out, 40);
            lvl.particles().emit(2, ev.At, out, 8);
            lvl.stamp_decal(0, ev);

            if (ev.By.Kind == block_kind::Object && ev.By.Object) {
                if (auto* target {lvl.find_object(*ev.By.Object)}) {
                    if (auto* voxel {base_of(*target).voxel()}) {
                        // catches fire from the bottom up, chars and crumbles
                        color_d const yellow {.R = 1.0, .G = 0.9, .B = 0.4};
                        color_d const orange {.R = 1.0, .G = 0.45, .B = 0.05};
                        color_d const red {.R = 0.55, .G = 0.08, .B = 0.02};
                        color_d const black {.R = 0.0, .G = 0.0, .B = 0.0};

                        voxel->Effect = voxel_effect {.Sweep = voxel_effect_sweep {.Keys        = {{.Color = yellow, .Glow = 1.0},
                                                                                                   {.Duration = seconds {0.4}, .Color = orange, .Glow = 1.0},
                                                                                                   {.Duration = seconds {0.6}, .Color = red, .Glow = 0.7},
                                                                                                   {.Duration = seconds {1.0}, .Color = black, .Mix = 0.88},
                                                                                                   {.Color = black, .Mix = 0.0}},
                                                                                   .Spread      = seconds {1.8},
                                                                                   .Bias        = 0.6,
                                                                                   .Flicker     = seconds {0.2},
                                                                                   .FlickerRate = 2.2,
                                                                                   .Crumble     = false,
                                                                                   .Origin      = voxel->to_object(base_of(*target).world_position(), ev.At)}};
                    }
                }
            }

            object_desc const flashDesc {.Position = ev.At, .LifeTime = std::chrono::duration_cast<milliseconds>(std::chrono::duration<f64>(FLASH_TIME))};
            auto&             flash {lvl.template spawn_object<projectile>(flashDesc, 0.0, vec3_d {}, uid {})};
            flash.Light  = light_source {.Range = 1.5, .Color = {.R = 0.8, .G = 1.0, .B = 1.0}, .Intensity = 5.5};
            flash.Effect = light_effect {.LifeTime = FLASH_TIME};

            if (auto* obj {lvl.find_object(ev.Id)}) { base_of(*obj).kill(); }
        };
        ball.OnEnterCell = [](auto& /* lvl */, point_i /* cell */) {
            //  auto const s {lvl.map().surface_at(cell)};
            //   lvl.map().set_heights(cell, s.FloorZ + 0.02, s.CeilingZ - 0.02);
        };
    } else {
        // a crackling beam that runs through blue, white and violet
        light_effect const effect {.Colors      = {ToColorD(colors::Blue), ToColorD(colors::White), ToColorD(colors::Violet)},
                                   .ColorRate   = 8.0,
                                   .Flicker     = 0.6,
                                   .FlickerRate = 18.0};

        auto& ray {level.spawn_object<beam>({.Name     = "beam",
                                             .Position = shot_origin()},
                                            light_beam {.Radius = 0.02, .Color = ToColorD(colors::Blue), .LightRange = 0.5},
                                            uid {},
                                            beam_motion {.Direction  = shot_direction(level),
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
            if (lvl.map().size().contains(ev.By.Cell)) {
                //    lvl.map().set_cell(ev.By.Cell, fc);
            }

            if (ev.By.Kind == block_kind::Object && ev.By.Object) {
                if (auto* target {lvl.find_object(*ev.By.Object)}) {
                    if (auto* voxel {base_of(*target).voxel()}) {
                        voxel->Effect = voxel_effect {.Tint  = voxel_effect_tint {.Color = {.R = 1.0, .G = 0.85, .B = 0.15}, .Glow = 0.6, .BlinkRate = 12.0, .Duration = seconds {0.3}},
                                                      .Shake = voxel_effect_shake {.Amount = 0.04, .Duration = seconds {0.3}}};
                    }
                }
            }

            object_desc const flashDesc {.Position = ev.At, .LifeTime = std::chrono::duration_cast<milliseconds>(std::chrono::duration<f64>(FLASH_TIME))};
            auto&             flash {lvl.template spawn_object<projectile>(flashDesc, 0.0, vec3_d {}, uid {})};
            flash.Light  = light_source {.Range = 1.5, .Color = {.R = 1.0, .G = 0.2, .B = 1.0}, .Intensity = 5.5};
            flash.Effect = light_effect {.LifeTime = FLASH_TIME};
        };
    }
}
