// Copyright (c) 2026 Tobias Bohnen
//
// This software is released under the MIT License.
// https://opensource.org/licenses/MIT

#include "LevelObject.hpp"

#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdlib>
#include <iterator>
#include <optional>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#include "CellWalk.hpp"
#include "Common.hpp"
#include "Level.hpp"
#include "Lighting.hpp"
#include "Voxel.hpp"

////////////////////////////////////////////////////////////

auto sprite_object::facing_index(point_d objPos, point_d cameraPos) const -> i32
{
    auto const viewAngle {objPos.angle_to(cameraPos)};
    auto const relativeAngle {(Facing - viewAngle).as_normalized(angle_normalize::PositiveFullTurn)};

    constexpr f64 wedge {360.0 / NUM_FACINGS};
    return static_cast<i32>((relativeAngle.Value + (wedge / 2.0)) / wedge) % NUM_FACINGS;
}

auto sprite_object::screen_size(f64 scale) const -> size_i { return static_cast<size_i>(Size * std::abs(scale)); }

////////////////////////////////////////////////////////////

auto light_effect::color_of(color_d own) const -> color_d
{
    if (Colors.empty()) { return own; }

    f64 const   pos {std::fmod(Time * ColorRate, static_cast<f64>(Colors.size()))};
    usize const from {std::min(static_cast<usize>(pos), Colors.size() - 1)};
    usize const to {(from + 1) % Colors.size()};
    return Colors[from].lerp(Colors[to], pos - static_cast<f64>(from));
}

auto light_effect::intensity_of(f64 own) const -> f64
{
    f64 const fade {LifeTime > 0.0 ? std::max(1.0 - (Time / LifeTime), 0.0) : 1.0};
    if (Flicker <= 0.0) { return own * fade; }

    // two waves that do not line up, so the flickering does not look regular
    f64 const phase {Time * FlickerRate * TAU};
    f64 const wave {(0.6 * std::sin(phase)) + (0.4 * std::sin((phase * 1.73) + 1.7))}; // -1..1
    return own * fade * (1.0 - (Flicker * (0.5 + (0.5 * wave))));
}

////////////////////////////////////////////////////////////

auto voxel_effect::fade() const -> f64 { return LifeTime > 0.0 ? std::max(1.0 - (Time / LifeTime), 0.0) : 1.0; }

auto voxel_effect::finished() const -> bool { return LifeTime > 0.0 && Time >= LifeTime; }

auto voxel_effect::dissolved() const -> f64 { return Dissolve && LifeTime > 0.0 ? std::min(Time / LifeTime, 1.0) : 0.0; }

auto voxel_effect::tint_strength() const -> f64
{
    f64 const blink {BlinkRate > 0.0 && std::fmod(Time * BlinkRate, 1.0) >= 0.5 ? 1.0 - BlinkDepth : 1.0};
    return TintAmount * fade() * blink;
}

auto voxel_effect::shake_offset() const -> vec3_d
{
    if (ShakeAmount <= 0.0) { return {}; }

    // waves that do not line up, so the shaking does not look regular; mostly sideways
    f64 const amount {ShakeAmount * fade()};
    f64 const phase {Time * ShakeRate * TAU};
    return {.X = amount * ((0.6 * std::sin(phase)) + (0.4 * std::sin((phase * 1.73) + 1.7))),
            .Y = amount * ((0.6 * std::sin((phase * 1.31) + 0.9)) + (0.4 * std::sin((phase * 2.17) + 4.1))),
            .Z = amount * 0.33 * ((0.6 * std::sin((phase * 1.57) + 2.3)) + (0.4 * std::sin((phase * 2.53) + 0.4)))};
}

////////////////////////////////////////////////////////////

// A part turns around its own pivot (voxel_transform turns around Pivot), then the whole object turns around the
// object's Pivot: the part's own orientation is applied first, the object's second.
auto voxel_object::make_transform(point3_d worldPos, voxel_part const& part) const -> voxel_transform
{
    auto const objectRot {Mat3FromEuler(Yaw, Pitch, Roll)};
    auto const rot {Mat3Multiply(objectRot, Mat3FromEuler(part.Yaw, part.Pitch, part.Roll))};

    f64 const  partScale {Scale * part.Scale};
    auto const gridCenter {part.Grid->pivot()};
    auto const pivot {part.Pivot.value_or(gridCenter)};

    // where the part's joint sits in the object's space
    vec3_d const joint {.X = part.Offset.X + ((pivot.X - gridCenter.X) * part.Scale),
                        .Y = part.Offset.Y + ((pivot.Y - gridCenter.Y) * part.Scale),
                        .Z = part.Offset.Z + (pivot.Z * part.Scale)};

    auto const world {worldPos + (Effect ? Effect->shake_offset() : vec3_d {}) + ((Pivot + Mat3Rotate(objectRot, joint - Pivot)) * Scale)};

    return {.Rotation = rot,
            .Position = world.xy(),
            .Pivot    = pivot,
            .BaseZ    = world.Z - (pivot.Z * partScale),
            .Scale    = partScale};
}

auto MakeFlipbook(string const& name, usize part, usize frames, f64 fps) -> voxel_clip
{
    part_track track {.Part = part};
    for (usize i {0}; i < frames; ++i) { track.Frames.push_back({.Time = static_cast<f64>(i) / fps, .Frame = i}); }

    return {.Name = name, .Length = static_cast<f64>(frames) / fps, .Tracks = {track}};
}

static auto BlendPose(part_pose const& a, part_pose const& b, f64 w) -> part_pose
{
    auto const angle {[w](radian_d x, radian_d y) { return radian_d {std::lerp(x.Value, y.Value, w)}; }};

    return {.Offset = a.Offset + ((b.Offset - a.Offset) * w),
            .Yaw    = angle(a.Yaw, b.Yaw),
            .Pitch  = angle(a.Pitch, b.Pitch),
            .Roll   = angle(a.Roll, b.Roll),
            .Scale  = std::lerp(a.Scale, b.Scale, w)};
}

static void ApplyTrack(voxel_part& part, part_track const& track, f64 t)
{
    if (!track.Poses.empty()) {
        auto const next {std::ranges::find_if(track.Poses, [t](pose_key const& key) { return key.Time > t; })};

        part_pose pose;
        if (next == track.Poses.begin()) {
            pose = next->Pose;
        } else if (next == track.Poses.end()) {
            pose = std::prev(next)->Pose;
        } else {
            auto const prev {std::prev(next)};
            pose = BlendPose(prev->Pose, next->Pose, (t - prev->Time) / (next->Time - prev->Time));
        }

        part.Offset = pose.Offset;
        part.Yaw    = pose.Yaw;
        part.Pitch  = pose.Pitch;
        part.Roll   = pose.Roll;
        part.Scale  = pose.Scale;
    }

    for (auto key {track.Frames.rbegin()}; key != track.Frames.rend(); ++key) {
        if (key->Time > t) { continue; }

        if (key->Frame < part.Frames.size()) { part.Grid = part.Frames[key->Frame]; }
        break;
    }
}

void voxel_object::play(string const& name, f64 speed)
{
    auto const it {std::ranges::find(Clips, name, &voxel_clip::Name)};
    if (it == Clips.end()) { return; }

    usize const clip {static_cast<usize>(std::distance(Clips.begin(), it))};
    if (Playing && Playing->Clip == clip) {
        Playing->Speed = speed;
        return;
    }

    Playing = voxel_playback {.Clip = clip, .Speed = speed};
    animate(0.0);
}

void voxel_object::stop() { Playing.reset(); }

void voxel_object::animate(f64 dt)
{
    if (!Playing) { return; }

    voxel_clip const& clip {Clips[Playing->Clip]};

    bool over {false};
    Playing->Time += dt * Playing->Speed;
    if (clip.Loop && clip.Length > 0.0) {
        Playing->Time = std::fmod(Playing->Time, clip.Length);
    } else if (Playing->Time >= clip.Length) {
        Playing->Time = clip.Length;
        over          = true;
    }

    for (auto const& track : clip.Tracks) {
        if (track.Part < Parts.size()) { ApplyTrack(Parts[track.Part], track, Playing->Time); }
    }

    if (over) { Playing.reset(); } // the parts stay in the last pose
}

auto voxel_object::world_diagonal(voxel_part const& part) const -> f64 { return part.Grid->diagonal() * Scale * part.Scale; }

auto voxel_object::height() const -> f64
{
    f64 top {0.0};
    for (auto const& part : Parts) {
        if (part.Grid) { top = std::max(top, part.Offset.Z + (part.Grid->Size.Z * part.Scale)); }
    }
    return top * Scale;
}

auto voxel_object::segment_hits(point3_d worldPos, point_d from, point_d to, f64 z, f64 radius) const -> bool
{
    f64 const dissolved {Effect ? Effect->dissolved() : 0.0};

    auto const part_hits {[&](voxel_transform const& t, voxel_grid const& grid, f64 scale) -> bool {
        f64 const r {radius / scale};
        f64 const r2 {r * r};

        auto const a {t.to_local(point3_d::Lift(from, z))};
        auto const b {t.to_local(point3_d::Lift(to, z))};
        auto const d {b - a};

        i32 const steps {std::max(1, static_cast<i32>(std::ceil(std::sqrt(d.dot(d)) / 0.5)))};

        auto const axis_gap {[](f64 c, i32 v) {
            f64 const g {std::clamp(c, static_cast<f64>(v), v + 1.0) - c};
            return g * g;
        }};

        for (i32 i {0}; i <= steps; ++i) {
            auto const c {a + (d * (static_cast<f64>(i) / steps))};

            i32 const minX {static_cast<i32>(std::floor(c.X - r))}, maxX {static_cast<i32>(std::floor(c.X + r))};
            i32 const minY {static_cast<i32>(std::floor(c.Y - r))}, maxY {static_cast<i32>(std::floor(c.Y + r))};
            i32 const minZ {static_cast<i32>(std::floor(c.Z - r))}, maxZ {static_cast<i32>(std::floor(c.Z + r))};

            for (i32 vz {minZ}; vz <= maxZ; ++vz) {
                for (i32 vy {minY}; vy <= maxY; ++vy) {
                    for (i32 vx {minX}; vx <= maxX; ++vx) {
                        if (!grid.occupied(vx, vy, vz) || IsDissolved({.X = vx, .Y = vy, .Z = vz}, dissolved)) { continue; }

                        if (axis_gap(c.X, vx) + axis_gap(c.Y, vy) + axis_gap(c.Z, vz) < r2) { return true; }
                    }
                }
            }
        }
        return false;
    }};

    return std::ranges::any_of(Parts, [&](voxel_part const& part) {
        return part.Grid && part_hits(make_transform(worldPos, part), *part.Grid, Scale * part.Scale);
    });
}

auto voxel_object::filled_at(point3_d worldPos, point_d pos, f64 z) const -> bool
{
    f64 const dissolved {Effect ? Effect->dissolved() : 0.0};

    return std::ranges::any_of(Parts, [&](voxel_part const& part) {
        if (!part.Grid) { return false; }

        auto const   l {make_transform(worldPos, part).to_local({.X = pos.X, .Y = pos.Y, .Z = z})};
        vec3_i const cell {.X = static_cast<i32>(std::floor(l.X)), .Y = static_cast<i32>(std::floor(l.Y)), .Z = static_cast<i32>(std::floor(l.Z))};
        return part.Grid->occupied(cell.X, cell.Y, cell.Z) && !IsDissolved(cell, dissolved);
    });
}

////////////////////////////////////////////////////////////

object_base::object_base(uid id, object_desc const& desc)
    : _id {id}
    , _name {desc.Name}
    , _position {desc.Position}
    , _visual {desc.Visual}
    , _mapMarker {desc.MapMarker}
    , _lifeTime {desc.LifeTime}
{
}

auto object_base::id() const -> uid { return _id; }
auto object_base::name() const -> string const& { return _name; }

auto object_base::position() const -> point3_d { return _position; }
void object_base::set_position(point3_d p) { _position = p; }
void object_base::set_xy(point_d p) { _position = _position.with_xy(p); }

auto object_base::floor_z() const -> f64 { return _floorZ; }
void object_base::set_floor_z(f64 floorZ) { _floorZ = floorZ; }
auto object_base::world_z() const -> f64 { return _floorZ + _position.Z; }
auto object_base::world_position() const -> point3_d { return _position.with_z(world_z()); }

auto object_base::center_z() const -> f64
{
    if (auto const* s {sprite()}) { return world_z() + (s->Size.Height * 0.5); }
    if (auto const* v {voxel()}) { return world_z() + (v->height() * 0.5); }

    return world_z();
}

auto object_base::map_marker() const -> color { return _mapMarker; }

auto object_base::is_seen() const -> bool { return _seen; }
void object_base::set_seen(bool b) { _seen = b; }

auto object_base::dead() const -> bool { return _dead; }
void object_base::kill() { _dead = true; }

auto object_base::life_time() const -> std::optional<milliseconds> { return _lifeTime; }

void object_base::age(milliseconds dt)
{
    if (auto* v {voxel()}) {
        v->animate(dt.count() / 1000.0);

        if (v->Effect) {
            v->Effect->Time += dt.count() / 1000.0;
            if (v->Effect->finished()) {
                if (v->Effect->Dissolve) {
                    kill();
                } else {
                    v->Effect.reset();
                }
            }
        }
    }

    if (!_lifeTime) { return; }

    *_lifeTime -= dt;
    if (*_lifeTime <= milliseconds::zero()) { kill(); }
}

auto object_base::sprite() const -> sprite_object const* { return std::get_if<sprite_object>(&_visual); }
auto object_base::sprite() -> sprite_object* { return std::get_if<sprite_object>(&_visual); }
auto object_base::voxel() const -> voxel_object const* { return std::get_if<voxel_object>(&_visual); }
auto object_base::voxel() -> voxel_object* { return std::get_if<voxel_object>(&_visual); }

////////////////////////////////////////////////////////////

enemy::enemy(uid id, object_desc const& desc, f64 radius, bool flying, i32 health, vec3_d direction)
    : object_base {id, desc}
    , solid {.Radius = radius}
    , movable {.Direction = direction}
    , Health {health}
    , _flying {flying}
{
}

projectile::projectile(uid id, object_desc const& desc, f64 radius, vec3_d direction, uid owner)
    : object_base {id, desc}
    , solid {.Radius = radius}
    , movable {.Direction = direction}
    , Owner {owner}
{
}

pickup::pickup(uid id, object_desc const& desc, f64 radius, i32 item)
    : object_base {id, desc}
    , solid {.Radius = radius}
    , Item {item}
{
}

beam::beam(uid id, object_desc const& desc, light_beam const& look, uid owner, std::optional<beam_motion> motion)
    : object_base {id, desc}
    , Owner {owner}
    , Look {look}
    , Motion {motion}
{
}

object::object(uid id, object_desc const& desc, f64 radius)
    : object_base {id, desc}
    , solid {.Radius = radius}
{
}

void particle_source::emit_stream(level& lvl, object_base const& self, vec3_d const& velocity, f64 dt)
{
    if (!Stream) { return; }

    _carry += Stream->Rate * dt;
    u32 const count {static_cast<u32>(_carry)};
    if (count == 0) { return; }
    _carry -= count;

    vec3_d const   dir {Stream->Direction == vec3_d {} ? velocity * -1.0 : Stream->Direction};
    point3_d const end {self.world_position() + Stream->Offset};
    point3_d const start {end - (velocity * dt)};
    for (u32 i {1}; i <= count; ++i) {
        lvl.particles().emit(Stream->Style, start + ((end - start) * (static_cast<f64>(i) / count)), dir);
    }
}

void collider::enter(level& lvl, point_i cell)
{
    if (cell == _lastCell) { return; }

    // the wall at the edge of the map stops every object, so it is always inside
    assert(lvl.map().size().contains(cell));

    bool const started {_lastCell.has_value()};
    _lastCell = cell;
    if (started && OnEnterCell) { OnEnterCell(lvl, cell); }
}

void collider::collide(level& lvl, collision_event const& event) const
{
    if (OnCollision) {
        lvl.defer([callback = OnCollision, event](level& l) { callback(l, event); });
    }
}

////////////////////////////////////////////////////////////

// one step of an object that moves by itself; it returns the first thing it runs into, once
static auto MoveObject(level& lvl, object_base& base, solid const& body, movable& mover, bool flying, f64 dt) -> std::optional<collision_event>
{
    auto step {mover.Direction * dt};
    if (!flying) { step.Z = 0.0; } // a walker stays on the floor
    if (step == vec3_d {}) { return std::nullopt; }

    auto const oldPos {base.position().xy()};
    auto const newPos {oldPos + step.xy()};
    f64 const  oldZ {base.center_z()};

    auto const hit {lvl.find_blocker(oldPos, newPos, body.Radius, body.Height, oldZ + step.Z, flying, base.id())};
    if (!hit) {
        mover.Blocked = false;
        base.set_position(base.position() + step);
        base.set_floor_z(flying ? 0.0 : lvl.floor_z_at(newPos));
        return std::nullopt;
    }

    // once, when the object runs into something; it stays put until it moves again or the game removes it
    if (mover.Blocked) { return std::nullopt; }

    // where the move ends: the furthest point of it that is still free
    f64 reach {0.0};
    f64 limit {1.0};
    for (i32 i {0}; i < 8; ++i) {
        f64 const mid {(reach + limit) * 0.5};
        if (lvl.find_blocker(oldPos, oldPos + (step.xy() * mid), body.Radius, body.Height, oldZ + (step.Z * mid), flying, base.id())) {
            limit = mid;
        } else {
            reach = mid;
        }
    }

    mover.Blocked = true;
    return collision_event {.Id = base.id(), .By = *hit, .At = point3_d::Lift(oldPos + (step.xy() * reach), oldZ + (step.Z * reach)), .Heading = step};
}

static auto Seconds(milliseconds delta) -> f64 { return delta.count() / 1000; }

void enemy::update(level& lvl, milliseconds delta)
{
    age(delta);
    if (dead()) { return; }

    if (auto const event {MoveObject(lvl, *this, *this, *this, _flying, Seconds(delta))}) { collide(lvl, *event); }
    enter(lvl, WorldToCell(position().xy()));
}

void projectile::update(level& lvl, milliseconds delta)
{
    age(delta);
    if (dead()) { return; }

    f64 const dt {Seconds(delta)};
    if (Effect) { Effect->Time += dt; }
    if (auto const event {MoveObject(lvl, *this, *this, *this, true, dt)}) { collide(lvl, *event); }
    if (!Blocked) { emit_stream(lvl, *this, Direction, dt); }
    enter(lvl, WorldToCell(position().xy()));
}

void beam::update(level& lvl, milliseconds delta)
{
    constexpr i32 REFINE_STEPS {5};

    age(delta);
    if (dead()) { return; }

    f64 const dt {Seconds(delta)};
    if (Effect) { Effect->Time += dt; }

    if (!Motion) { return; } // static
    auto const& motion {*Motion};

    auto const   origin {world_position()};
    vec3_d const dir {motion.Direction};
    f64 const    step {motion.Speed * dt};

    // what the head runs into on its way from distance `from` to distance `to`
    auto const blocked_between {[&](f64 from, f64 to) {
        return lvl.find_blocker((origin + (dir * from)).xy(), (origin + (dir * to)).xy(), Look.Radius, 0.0, origin.Z + (dir.Z * to), true, id());
    }};

    // the head flies until it runs into something
    f64 const lastHead {Head};
    if (!Blocked) {
        f64 const next {Head + step};
        if (auto const hit {blocked_between(Head, next)}) {
            // close in on the obstacle
            f64 free {Head};
            f64 blocked {next};
            for (i32 i {0}; i < REFINE_STEPS; ++i) {
                f64 const mid {(free + blocked) * 0.5};
                if (blocked_between(free, mid)) {
                    blocked = mid;
                } else {
                    free = mid;
                }
            }

            collide(lvl, {.Id = id(), .By = *hit, .At = origin + (dir * free), .Heading = dir});
            Head    = free;
            Blocked = true;
        } else {
            Head = next;
        }
    }

    // the cells the head has flown through in this step
    auto const from {(origin + (dir * lastHead)).xy()};
    auto const to {(origin + (dir * Head)).xy()};
    enter(lvl, WorldToCell(from));
    if (auto const dist {(to - from).length()}; dist > 0.0) {
        cell_walk walk {from, (to - from) / dist};
        for (walk.advance(); walk.entry() < dist; walk.advance()) { enter(lvl, walk.cell()); }
    }

    // the tail trails the head by Length; once the head is stopped it catches up, and the beam is gone
    Tail       = Blocked ? std::min(Tail + step, Head) : std::max(0.0, Head - motion.Length);
    Look.Start = point3_d::Zero + (dir * Tail);
    Look.End   = point3_d::Zero + (dir * Head);

    if (Blocked) {
        if (Tail >= Head) { kill(); }
        return;
    }

    // fork off a child from the head
    static rng gen;
    if (motion.Forks <= 0 || gen(0.0, 1.0) >= motion.ForkChance * dt) { return; }

    f64 const angle {gen(-motion.ForkSpread, motion.ForkSpread)};

    object_desc childDesc {};
    childDesc.Name     = "beam fork";
    childDesc.Position = origin + (Look.End - point3_d::Zero);

    auto childLook {Look};
    childLook.Start = {};
    childLook.End   = {};

    auto childMotion {motion};
    childMotion.Direction = {.X = (dir.X * std::cos(angle)) - (dir.Y * std::sin(angle)), .Y = (dir.X * std::sin(angle)) + (dir.Y * std::cos(angle)), .Z = dir.Z};
    childMotion.Forks     = motion.Forks - 1;

    // spawned once the update loop is done
    lvl.defer([desc = std::move(childDesc), look = childLook, path = childMotion, owner = Owner, effect = Effect, onEnterCell = OnEnterCell, onCollision = OnCollision](level& l) {
        auto& child {l.spawn_object<beam>(desc, look, owner, path)};
        child.Effect      = effect;
        child.OnEnterCell = onEnterCell;
        child.OnCollision = onCollision;
    });
}

////////////////////////////////////////////////////////////

auto base_of(level_object& o) -> object_base&
{
    return std::visit([](auto& x) -> object_base& { return x; }, o);
}

auto base_of(level_object const& o) -> object_base const&
{
    return std::visit([](auto const& x) -> object_base const& { return x; }, o);
}

auto is_flying(level_object const& o) -> bool
{
    return std::visit([](auto const& x) { return x.flying(); }, o);
}

auto world_light(level_object const& o) -> std::optional<light_source>
{
    return std::visit([](auto const& x) -> std::optional<light_source> {
        if constexpr (std::derived_from<std::remove_cvref_t<decltype(x)>, emitter>) {
            if (!x.Light) { return std::nullopt; }

            auto light {*x.Light};
            light.Position = x.world_position() + (light.Position - point3_d::Zero);
            if constexpr (std::same_as<std::remove_cvref_t<decltype(x)>, projectile>) {
                if (x.Effect) {
                    light.Color     = x.Effect->color_of(light.Color);
                    light.Intensity = x.Effect->intensity_of(light.Intensity);
                }
            }
            return light;
        } else {
            return std::nullopt;
        }
    },
                      o);
}

auto world_beam(level_object const& o) -> std::optional<light_beam>
{
    auto const* const b {std::get_if<beam>(&o)};
    if (!b) { return std::nullopt; }

    auto const origin {b->world_position()};

    auto world {b->Look};
    world.Start = origin + (b->Look.Start - point3_d::Zero);
    world.End   = origin + (b->Look.End - point3_d::Zero);
    if (b->Effect) {
        world.Color     = b->Effect->color_of(world.Color);
        world.Intensity = b->Effect->intensity_of(world.Intensity);
    }
    return world;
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

    auto const seg {beam.End - beam.Start};
    f64 const  length {seg.length()};
    f64 const  spacing {std::max(beam.LightRange * SPACING_PER_RANGE, MIN_SPACING)};
    i32 const  samples {std::clamp(static_cast<i32>(std::ceil(length / spacing)), 1, MAX_SAMPLES)};
    f64 const  part {std::max(length / samples, MIN_PART)}; // a beam that has no length yet still gives some light

    for (i32 i {0}; i < samples; ++i) {
        lights.push_back({.Position = beam.Start + (seg * ((i + 0.5) / samples)), .Range = beam.LightRange, .Color = beam.Color, .Intensity = beam.Intensity * part});
    }
}

void collect_lights(level_object const& o, std::vector<light_source>& fixed, std::vector<light_source>& moving)
{
    if (auto const light {world_light(o)}) {
        bool const moves {std::visit([](auto const& x) { return std::derived_from<std::remove_cvref_t<decltype(x)>, movable>; }, o)};
        (moves ? moving : fixed).push_back(*light);
    }

    if (auto const beam {world_beam(o)}; beam && beam->LightRange > 0.0 && beam->Intensity > 0.0) { AddBeamLights(*beam, moving); }
}

static auto OverlapsSolid(object_base const& self, solid const& body, point_d from, point_d to, f64 radius, std::optional<f64> z) -> bool
{
    if (body.Radius <= 0) { return false; }

    auto const c {self.position().xy()};
    auto const s {to - from};
    f64 const  len2 {s.length_squared()};
    f64 const  t {len2 > 0.0 ? std::clamp((c - from).dot(s) / len2, 0.0, 1.0) : 0.0};
    f64 const  combined {radius + body.Radius};
    if ((c - (from + (s * t))).length_squared() >= combined * combined) { return false; }

    if (z) {
        if (auto const* v {self.voxel()}) { return v->segment_hits(self.world_position(), from, to, *z, radius); }
    }
    return true;
}

auto overlaps(level_object const& o, point_d from, point_d to, f64 radius, std::optional<f64> z) -> bool
{
    return std::visit([&](auto const& x) -> bool {
        if constexpr (std::derived_from<std::remove_cvref_t<decltype(x)>, solid>) {
            return OverlapsSolid(x, x, from, to, radius, z);
        } else {
            return false;
        }
    },
                      o);
}
