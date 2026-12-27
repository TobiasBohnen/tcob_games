// Copyright (c) 2026 Tobias Bohnen
//
// This software is released under the MIT License.
// https://opensource.org/licenses/MIT

#pragma once

#include "Common.hpp"

#include <optional>
#include <span>
#include <utility>
#include <vector>

#include "Camera.hpp"
#include "Level.hpp"
#include "LevelObject.hpp"
#include "Lighting.hpp"
#include "Quality.hpp"
#include "Walls.hpp"

class raycaster {
public:
    explicit raycaster(texture_cache& cache);

    auto draw(level& level, player const& player) -> std::span<u32>;

    void set_quality(quality_settings const& quality, f64 projPlaneDist);

    auto targets() const -> std::span<screen_target const> { return _targets; }

private:
    struct frame {
        level&        Level;
        size_i        MapSize;
        player const& Player;
        camera        Camera;
        i32           CenterY {};
        light_viewer  Viewer;
    };

    struct column_hit;

    struct lit_texel {
        isize     Column {};
        isize     Row {};
        u8 const* Texture {nullptr};
        isize     Offset {};        // byte offset of the texel in the texture
        point_d   WorldPos {};      // where it is: surfaces near the player are not dithered
        color_d   Light {};
        f64       Shade {1.0};      // darkens the light, e.g. near inside corners
        f64       Glow {0.0};       // 0: shown with its light, 1: shown in GlowColor
        color_d   GlowColor {.R = 1.0, .G = 1.0, .B = 1.0};
        color_d   Decal {};         // what the decals on it look like, over the texture and under the light
        f64       DecalAlpha {0.0}; // 0: no decal
    };

    auto accumulate_light(frame const& frame, point_d const& surfacePos, f64 surfaceZ, point_i cell, std::optional<vec3_d> const& normal = std::nullopt) const -> color_d;

    void draw_texel(frame const& frame, lit_texel const& texel);

    void draw_columns(frame const& frame, i32 columnStart, i32 columnEnd);
    void draw_floor_ceiling_column(frame const& frame, column_hit& col);
    void draw_surface_riser(frame const& frame, column_hit& col, bool isFloor, point_i prevCell, point_i cell, f64 t);
    void draw_flat_surface(frame const& frame, column_hit& col, bool isFloor, point_i cell, cell_surface const& surface, f64 tIn, f64 tOut, u32 walls);

    void draw_wall_column(frame const& frame, column_hit const& col);

    void draw_sprites(frame const& frame);
    void draw_voxel_objects(frame const& frame);
    void draw_motes(frame const& frame);
    void draw_particles(frame const& frame);
    void draw_beams(frame const& frame);

    auto is_hidden(isize column, usize pixel, f64 depth) const -> bool;

    void update_view(f64 pitch);
    void apply_pitch();
    auto to_output(screen_bounds const& bounds) const -> std::optional<screen_bounds>;

    std::vector<u32> _screen; // what is drawn: the view without pitch, in a buffer that is larger than the output while the player looks up or down
    std::vector<u32> _output; // the picture, when the player looks up or down

    std::vector<f64>                          _wallDepthBuffer;
    std::vector<f64>                          _objectDepthBuffer;
    std::vector<std::pair<f64, object_base*>> _voxelOrder;
    std::vector<screen_target>                _targets;

    texture_cache&   _cache;
    quality_settings _quality;
    size_i           _screenSize; // of the buffer that is drawn this frame
    size_i           _outputSize; // of the picture
    f64              _projPlaneDist {0};
    f64              _pitchCos {1.0};
    f64              _pitchSin {0.0};
    i32              _axisY {0}; // the row of the buffer that the view direction goes through

    task_manager& _taskManager;

    procgen::value_noise _noise {{16, 16}, 0.05f};
};
