// Copyright (c) 2026 Tobias Bohnen
//
// This software is released under the MIT License.
// https://opensource.org/licenses/MIT

#pragma once

#include "Common.hpp"

#include <utility>
#include <vector>

#include "DrawBuffer.hpp"
#include "LevelObject.hpp"
#include "RenderContext.hpp"
#include "TextureCache.hpp"

// Sprites and voxel objects.
class object_renderer {
public:
    object_renderer(texture_cache& cache, task_manager& taskManager);

    void draw_contact_shadows(render_context const& context, draw_buffer& buffer);
    void draw_sprites(render_context const& context, draw_buffer& buffer);
    void draw_voxel_objects(render_context const& context, draw_buffer& buffer, std::vector<screen_target>& targets);

private:
    std::vector<std::pair<f64, object_base*>> _voxelOrder;

    texture_cache& _cache;
    task_manager&  _taskManager;
};
