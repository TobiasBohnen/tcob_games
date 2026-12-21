// Copyright (c) 2026 Tobias Bohnen
//
// This software is released under the MIT License.
// https://opensource.org/licenses/MIT

#pragma once

#include "Common.hpp"

#include <concepts>
#include <functional>
#include <optional>
#include <variant>
#include <vector>

#include "Lighting.hpp"
#include "Voxel.hpp"

////////////////////////////////////////////////////////////

class sprite_object {
public:
    size_d   Size {size_d::One};
    i32      Texture {-1};
    degree_d Facing {0};

    f64 Glow {0.0}; // 0..1: how much the sprite shows the color of its own object's light, whatever else lights it

    auto facing_index(point_d objPos, point_d cameraPos) const -> i32;
    auto screen_size(f64 scale) const -> size_i;
};

////////////////////////////////////////////////////////////

// one voxel grid of a voxel object, placed and oriented inside the object
struct voxel_part {
    voxel_grid const* Grid {nullptr};         // what is drawn now

    std::vector<voxel_grid const*> Frames {}; // the grids that a clip switches Grid between, all of the size of Grid

    vec3_d                  Offset {};        // bottom centre of the grid in the object's space, before the object's scale and rotation
    std::optional<point3_d> Pivot {};         // the joint the part turns around, in voxel coordinates of its grid; empty: the centre
    radian_d                Yaw {0.0};
    radian_d                Pitch {0.0};
    radian_d                Roll {0.0};
    f64                     Scale {1.0}; // on top of the object's scale
};

// where a part is: the fields of voxel_part that move it
struct part_pose {
    vec3_d   Offset {};
    radian_d Yaw {0.0};
    radian_d Pitch {0.0};
    radian_d Roll {0.0};
    f64      Scale {1.0};
};

struct pose_key {
    f64       Time {0.0}; // seconds from the start of the clip
    part_pose Pose {};
};

struct frame_key {
    f64   Time {0.0};
    usize Frame {0}; // index in voxel_part::Frames
};

// what happens to one part during a clip
struct part_track {
    usize                  Part {0};  // index in voxel_object::Parts
    std::vector<pose_key>  Poses {};  // the part moves from pose to pose; sorted by time
    std::vector<frame_key> Frames {}; // the part shows the grid of a key from the time of the key on, until the next key; sorted by time
};

struct voxel_clip {
    string                  Name {};
    f64                     Length {1.0}; // seconds
    bool                    Loop {true};  // a loop goes from its last key straight to its first: make them the same
    std::vector<part_track> Tracks {};
};

struct voxel_playback {
    usize Clip {0}; // index in voxel_object::Clips
    f64   Time {0.0};
    f64   Speed {1.0};
};

// a clip that shows the frames of one part one after the other, `fps` frames per second
auto MakeFlipbook(string const& name, usize part, usize frames, f64 fps) -> voxel_clip;

// tint, blinking, shaking and dissolving of a voxel object over its life; its time runs with the object (see object_base::age)
struct voxel_effect {
    color_d Tint {COLOR_WHITE};        // the surface turns into this color times its own brightness
    f64     TintAmount {0.0};          // 0..1: how far the surface goes toward the tinted color
    f64     TintGlow {0.0};            // 0..1: how much of the tinted color ignores the light, 1: full bright
    f64     BlinkRate {0.0};           // blinks per second; 0: steady
    f64     BlinkDepth {1.0};          // 0..1: how much of the tint the dark half of a blink takes away
    f64     ShakeAmount {0.0};         // world units, how far the object is moved at most
    f64     ShakeRate {25.0};          // shakes per second
    f64     LifeTime {0.0};            // seconds the effect lasts, tint and shaking die away over it; 0: it does not end
    bool    Dissolve {false};          // the object falls apart voxel by voxel over LifeTime, and is gone at the end
    f64     Time {0.0};                // seconds the effect has run

    auto fade() const -> f64;          // 1 at the start, 0 at the end of LifeTime
    auto finished() const -> bool;     // LifeTime is over
    auto dissolved() const -> f64;     // 0..1, how much of the object is gone
    auto tint_strength() const -> f64; // TintAmount, faded and blinked
    auto shake_offset() const -> vec3_d;
};

class voxel_object {
public:
    f64 Scale {1.0};   // the whole object: scale, pivot and orientation apply to every part

    vec3_d   Pivot {}; // the point in the object's space that Yaw, Pitch and Roll turn the whole object around
    radian_d Yaw {0.0};
    radian_d Pitch {0.0};
    radian_d Roll {0.0};

    std::vector<voxel_part>     Parts;
    std::optional<voxel_effect> Effect {};

    std::vector<voxel_clip>       Clips {};
    std::optional<voxel_playback> Playing {};

    void play(string const& name, f64 speed = 1.0); // starts the clip, unless it already plays; 1 is the normal speed
    void stop();                                    // the parts stay as they are
    void animate(f64 dt);                           // seconds; moves the parts and switches their grids

    // worldPos: x/y of the object and the absolute height of its bottom
    auto make_transform(point3_d worldPos, voxel_part const& part) const -> voxel_transform;
    auto world_diagonal(voxel_part const& part) const -> f64;
    auto height() const -> f64; // top of the highest part, ignoring rotation
    auto segment_hits(point3_d worldPos, point_d from, point_d to, f64 z, f64 radius) const -> bool;
    auto filled_at(point3_d worldPos, point_d pos, f64 z) const -> bool;
};

using object_visual = std::variant<std::monostate, sprite_object, voxel_object>;

////////////////////////////////////////////////////////////

struct object_desc {
    string        Name {};
    point3_d      Position {}; // Z: height above the floor, or absolute height for kinds that fly
    color         MapMarker {};
    object_visual Visual {};

    std::optional<milliseconds> LifeTime {};
};

////////////////////////////////////////////////////////////

class object_base {
public:
    auto id() const -> uid;
    auto name() const -> string const&;

    auto position() const -> point3_d; // x/y and Position.Z (relative or absolute, see the kind)
    void set_position(point3_d p);
    void set_xy(point_d p);

    auto floor_z() const -> f64;  // reported by the renderer each frame: the floor height the object stands on, 0 for flying kinds
    void set_floor_z(f64 floorZ);
    auto world_z() const -> f64;  // actual absolute height of the object's base
    auto world_position() const -> point3_d;
    auto center_z() const -> f64; // actual absolute height of the middle of the visual

    auto map_marker() const -> color;

    auto is_seen() const -> bool;
    void set_seen(bool b);

    auto dead() const -> bool;
    void kill();

    auto life_time() const -> std::optional<milliseconds>; // what is left, empty if it does not expire

    auto sprite() const -> sprite_object const*;
    auto sprite() -> sprite_object*;
    auto voxel() const -> voxel_object const*;
    auto voxel() -> voxel_object*;

protected:
    object_base(uid id, object_desc const& desc);

    void age(milliseconds dt); // counts the life time down and kills the object when it runs out; runs the effect of a voxel visual

private:
    uid           _id;
    string        _name;
    point3_d      _position;
    f64           _floorZ {0.0};
    object_visual _visual;
    color         _mapMarker;
    bool          _dead {false};
    bool          _seen {false};

    std::optional<milliseconds> _lifeTime;
};

////////////////////////////////////////////////////////////

// a visible shaft of light between two points, like a laser. As the visual of an object, Start and End are offsets from the object's
// world position (see world_beam), in the lighting they are placed in the world.
struct light_beam {
    point3_d Start {};
    point3_d End {};
    f64      Radius {0.03};    // world units, where the glow has faded out
    color_d  Color {COLOR_WHITE};
    f64      Intensity {1.0};
    f64      LightRange {0.0}; // cells: how far its light reaches, see AddBeamLights; 0: it lights nothing around it

    friend auto operator==(light_beam const&, light_beam const&) -> bool = default;
};

// flickering, color changes and fading of a light or beam over its life, applied by world_light and world_beam
struct light_effect {
    std::vector<color_d> Colors {};          // cycled through, blending from one to the next; empty: the own color stays
    f64                  ColorRate {2.0};    // colors per second
    f64                  Flicker {0.0};      // 0..1: how much of the intensity the flickering takes away at most
    f64                  FlickerRate {12.0}; // flickers per second
    f64                  LifeTime {0.0};     // seconds the light takes to die away, from the start of the effect; 0: it does not
    f64                  Time {0.0};         // seconds the effect has run

    auto color_of(color_d own) const -> color_d;
    auto intensity_of(f64 own) const -> f64;
};

////////////////////////////////////////////////////////////
// collides with walls and other objects
class solid {
public:
    f64 Radius {0.0}; // 0: not solid
    f64 Height {0.0}; // the ceiling must be at least this far above the floor for a walker to pass; 0: no check
};

// moves by itself
class movable {
public:
    vec3_d   Direction {};    // units per second; Z only moves flying objects
    bool     Blocked {false}; // set when it ran into something, so the collision is reported once
};

// carries a light; the light's Position is an offset from the owner's world position (see world_light)
class emitter {
public:
    std::optional<light_source> Light;
};

struct collision_event;

// What an object that moves through the map does on its way.
// OnEnterCell: called with each cell it enters, e.g. to change its heights (see map::set_heights); the cell it starts in is not reported.
//              It runs while the objects update: to spawn objects from it, go through level::defer.
// OnCollision: called once when it runs into something, after the update loop; it may spawn or kill objects.
using cell_callback      = std::function<void(level&, point_i)>;
using collision_callback = std::function<void(level&, collision_event const&)>;

class collider {
public:
    cell_callback      OnEnterCell;
    collision_callback OnCollision;

    void enter(level& lvl, point_i cell);                         // call with every cell the object is in; the callback gets the ones it has not been in before
    void collide(level& lvl, collision_event const& event) const; // call when the object runs into something; OnCollision runs once the update loop is done

private:
    std::optional<point_i> _lastCell;
};

// a steady flow of particles from an object, e.g. a trail (see particles)
struct particle_stream {
    u8       Style {0};
    f64      Rate {30.0};  // particles per second
    vec3_d   Offset {};    // from the object's world position
    vec3_d   Direction {}; // the direction they are emitted in; zero: against the movement of the object
};

class particle_source {
public:
    std::optional<particle_stream> Stream;

    // call with the velocity of the object on every update: the particles are spread along the path it covered since the last one
    void emit_stream(level& lvl, object_base const& self, vec3_d const& velocity, f64 dt);

private:
    f64 _carry {0.0};
};

////////////////////////////////////////////////////////////
// kinds

class enemy final : public object_base, public solid, public movable, public collider {
public:
    enemy(uid id, object_desc const& desc, f64 radius, bool flying, i32 health, vec3_d direction = {});

    i32 Health {1};

    auto flying() const -> bool { return _flying; }

    void update(level& lvl, milliseconds delta);

private:
    bool _flying;
};

class projectile final : public object_base, public solid, public movable, public emitter, public particle_source, public collider {
public:
    projectile(uid id, object_desc const& desc, f64 radius, vec3_d direction, uid owner);

    uid                         Owner {};
    std::optional<light_effect> Effect; // changes the light

    static constexpr auto flying() -> bool { return true; }

    void update(level& lvl, milliseconds delta);
};

class pickup final : public object_base, public solid, public emitter {
public:
    pickup(uid id, object_desc const& desc, f64 radius, i32 item);

    i32 Item {0};

    static constexpr auto flying() -> bool { return false; }

    void update(level&, milliseconds delta) { age(delta); }
};

// a plain thing in the world: prop, decoration, torch
class object final : public object_base, public solid, public emitter {
public:
    object(uid id, object_desc const& desc, f64 radius);

    static constexpr auto flying() -> bool { return false; }

    void update(level&, milliseconds delta) { age(delta); }
};

// how a beam travels: a segment of fixed Length flies from the object along Direction until it runs into something, then it is gone
struct beam_motion {
    vec3_d   Direction;        // unit vector
    f64      Length {1.5};     // length of the travelling segment
    f64      Speed {20.0};     // units per second
    f64      ForkChance {0.0}; // forks per second while the head is flying
    f64      ForkSpread {0.7}; // largest angle of a fork against the direction, radians
    i32      Forks {0};        // generations of forks left; a child gets one less
};

// a light shaft: static, or a segment that flies (see beam_motion). The cells its head flies through and what it runs into are reported to OnEnterCell and OnCollision, forks included.
class beam final : public object_base, public collider {
public:
    beam(uid id, object_desc const& desc, light_beam const& look, uid owner, std::optional<beam_motion> motion = std::nullopt);

    uid                         Owner {};
    light_beam                  Look;   // Start and End: offsets from the object's world position
    std::optional<beam_motion>  Motion; // empty: a static beam
    std::optional<light_effect> Effect; // changes the color and intensity of the beam and its light

    f64  Head {0.0};                    // how far the head has flown
    f64  Tail {0.0};                    // how far the tail has flown
    bool Blocked {false};               // the head ran into something, the tail catches up

    static constexpr auto flying() -> bool { return true; }

    void update(level& lvl, milliseconds delta);
};

////////////////////////////////////////////////////////////

using level_object = std::variant<enemy, pickup, object, projectile, beam>;

auto base_of(level_object& o) -> object_base&;
auto base_of(level_object const& o) -> object_base const&;

auto is_flying(level_object const& o) -> bool;

// the object's light placed in the world: Position is the owner's world position plus the light's offset; empty for kinds without a light
auto world_light(level_object const& o) -> std::optional<light_source>;

// the object's beam placed in the world: Start and End are offsets from the owner's world position; empty for objects without a beam
auto world_beam(level_object const& o) -> std::optional<light_beam>;

// adds the lights of an object, beams included, to those that stay where they are or to those that move by themselves
void collect_lights(level_object const& o, std::vector<light_source>& fixed, std::vector<light_source>& moving);

// whether the move from -> to of a circle with `radius` runs into the object; voxel objects are tested against their voxels at height z
auto overlaps(level_object const& o, point_d from, point_d to, f64 radius, std::optional<f64> z) -> bool;
