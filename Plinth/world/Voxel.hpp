// Copyright (c) 2026 Tobias Bohnen
//
// This software is released under the MIT License.
// https://opensource.org/licenses/MIT

#pragma once

#include "Common.hpp"

#include <array>
#include <optional>
#include <vector>

////////////////////////////////////////////////////////////

struct voxel {
    vec3_i Position {};
    color  Color {};
};

struct voxel_ray_hit {
    bool   Hit {false};
    f64    T {0.0};
    color  Color {0, 0, 0};
    i32    FaceAxis {0};
    i32    FaceSign {1};
    vec3_i Cell {};
};

////////////////////////////////////////////////////////////

class voxel_transform {
public:
    mat3_d   Rotation {};
    point_d  Position {};
    point3_d Pivot {};
    f64      BaseZ {0.0};
    f64      Scale {1.0};

    auto to_world(point3_d local) const -> point3_d;

    auto to_local(point3_d world) const -> point3_d;

    auto dir_to_local(vec3_d worldDir) const -> vec3_d;
};

////////////////////////////////////////////////////////////

class voxel_grid {
public:
    explicit voxel_grid(std::vector<voxel> const& voxels);

    vec3_i Size {};

    auto face_ao(voxel_ray_hit const& hit, point3_d const& localHitPos) const -> f64;

    auto raycast(point3_d const& origin, vec3_d const& dir, f64 maxT, f64 dissolved = 0.0) const -> voxel_ray_hit;

    auto corners() const -> std::array<point3_d, 8>;
    auto pivot() const -> point3_d;
    auto diagonal() const -> f64;

    auto occupied(i32 x, i32 y, i32 z) const -> bool;
    auto contact_at(f64 x, f64 y) const -> f64;
    auto contact_margin() const -> i32 { return _margin; }

private:
    auto corner_ao(std::array<i32, 3> const& layer, i32 faceAxis, i32 cu, i32 cv) const -> i32;

    void build_contact();
    auto color_at(i32 x, i32 y, i32 z) const -> color;
    auto flat_index(i32 x, i32 y, i32 z) const -> isize;

    std::vector<color> _cells;
    std::vector<f32>   _contact;
    i32                _margin {0};
};

auto LoadVoxels(string const& path) -> std::optional<voxel_grid>;

auto VoxelNoise(vec3_i cell) -> f64;
auto IsDissolved(vec3_i cell, f64 amount) -> bool;

////////////////////////////////////////////////////////////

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
    seconds   Duration {}; // how long this key takes
    part_pose Pose {};
};

struct frame_key {
    seconds Duration {}; // how long this key takes
    usize   Frame {0};   // index in voxel_part::Frames
};

// what happens to one part during a clip
struct part_track {
    usize                  Part {0};  // index in voxel_object::Parts
    std::vector<pose_key>  Poses {};  // the part moves from pose to pose
    std::vector<frame_key> Frames {}; // the part shows the grids of the keys one after the other; the last one stays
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

auto MakeFlipbook(string const& name, usize part, usize frames, f64 fps) -> voxel_clip;

// how a voxel looks some time after the sweep has reached it
struct voxel_key {
    seconds Duration {}; // how long this key takes
    color_d Color {};
    f64     Mix {1.0};   // 0: the own color of the voxel, 1: Color
    f64     Glow {0.0};  // 0..1: how much of the color ignores the light
};

// a front that moves over the object and takes the voxels it reaches through Keys, one after the other
struct voxel_effect_sweep {
    std::vector<voxel_key> Keys {};           // the last one stays
    seconds                Spread {1.0};      // time the front needs to reach every voxel
    f64                    Bias {0.0};        // 0: random order, 1: from the bottom up or away from Origin, -1: the other way round
    seconds                Flicker {0.0};     // how far a voxel jumps back and forth in Keys
    f64                    FlickerRate {2.0}; // times per second
    bool                   Crumble {false};   // after Spread the voxels vanish, and the object is gone at the end

    std::optional<vec3_d> Origin {};          // in the object's space (see voxel_object::to_object); the front starts there
};

struct voxel_shade {
    color Color {};
    f64   Glow {0.0};
};

struct voxel_effect_tint {
    color_d Color {COLOR_WHITE}; // the surface turns into this color times its own brightness
    f64     Amount {1.0};        // 0..1: how far the surface goes toward the color
    f64     Glow {0.0};          // 0..1: how much of the tinted color ignores the light, 1: full bright
    f64     BlinkRate {0.0};     // blinks per second; 0: steady
    f64     BlinkDepth {1.0};    // 0..1: how much of the tint the dark half of a blink takes away
    seconds Duration {};         // the tint dies away over it; 0: it does not end
};

struct voxel_effect_shake {
    f64     Amount {0.0}; // world units, how far the object is moved at most
    f64     Rate {25.0};  // shakes per second
    seconds Duration {};  // the shaking dies away over it; 0: it does not end
};

// tint, blinking, shaking, dissolving and sweeping of a voxel object over its life; its time runs with the object (see object_base::age)
struct voxel_effect {
    f64 Time {0.0}; // seconds the effect has run

    std::optional<voxel_effect_tint>  Tint {};
    std::optional<voxel_effect_shake> Shake {};
    std::optional<voxel_effect_sweep> Sweep {};

    auto finished() const -> bool;
    auto dissolved() const -> f64;
    auto tint_strength() const -> f64;
    auto shake_offset() const -> vec3_d;
    auto shade_voxel(color base, f64 noise, f64 along) const -> voxel_shade;
    auto removes_object() const -> bool;
};
