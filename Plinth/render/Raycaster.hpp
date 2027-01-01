// Copyright (c) 2026 Tobias Bohnen
//
// This software is released under the MIT License.
// https://opensource.org/licenses/MIT

#pragma once

#include "Common.hpp"

#include <vector>

#include "DrawBuffer.hpp"
#include "RenderContext.hpp"
#include "Walls.hpp"

// Walls, floors and ceilings.
class raycaster {
public:
    raycaster(texture_cache& cache, task_manager& taskManager);

    void draw(render_context const& context, draw_buffer& buffer);

private:
    struct column_hit;
    struct cutout_hit;

    struct lit_texel {
        isize     Column {};
        isize     Row {};
        u8 const* Texture {nullptr};
        isize     Offset {};
        point_d   WorldPos {};
        color_d   Light {};
        f64       Shade {1.0};
        f64       Glow {0.0};
        color_d   GlowColor {.R = 1.0, .G = 1.0, .B = 1.0};
        color_d   Decal {};
        f64       DecalAlpha {0.0};
    };

    void draw_texel(render_context const& context, draw_buffer& buffer, lit_texel const& texel);

    void draw_columns(render_context const& context, draw_buffer& buffer, i32 columnStart, i32 columnEnd);
    void draw_floor_ceiling_column(render_context const& context, draw_buffer& buffer, column_hit& col);
    void draw_surface_riser(render_context const& context, draw_buffer& buffer, column_hit& col, bool isFloor, point_i prevCell, point_i cell, f64 t);
    void draw_flat_surface(render_context const& context, draw_buffer& buffer, column_hit& col, bool isFloor, point_i cell, cell_surface const& surface, f64 tIn, f64 tOut, u32 walls);

    void draw_wall_column(render_context const& context, draw_buffer& buffer, column_hit const& col);
    void draw_cutout_column(render_context const& context, draw_buffer& buffer, column_hit const& col, cutout_hit const& cutout, i32 top, i32 bottom);

    texture_cache& _cache;
    task_manager&  _taskManager;

    std::vector<f64> _inverseRowSlopes;

    procgen::value_noise _noise {{16, 16}, 0.05f};
};
