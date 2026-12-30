// Copyright (c) 2026 Tobias Bohnen
//
// This software is released under the MIT License.
// https://opensource.org/licenses/MIT

#pragma once

#include "Common.hpp"

#include "DrawBuffer.hpp"
#include "RenderContext.hpp"

// Motes, particles and beams.
class effect_renderer {
public:
    explicit effect_renderer(task_manager& taskManager);

    void draw_motes(render_context const& context, draw_buffer& buffer) const;
    void draw_particles(render_context const& context, draw_buffer& buffer) const;
    void draw_beams(render_context const& context, draw_buffer& buffer) const;

private:
    task_manager& _taskManager;
};
