// Copyright (c) 2026 Tobias Bohnen
//
// This software is released under the MIT License.
// https://opensource.org/licenses/MIT

#pragma once

#include "Common.hpp"

#include <span>
#include <vector>

#include "Bloom.hpp"
#include "DrawBuffer.hpp"
#include "EffectRenderer.hpp"
#include "Level.hpp"
#include "ObjectRenderer.hpp"
#include "Quality.hpp"
#include "Raycaster.hpp"
#include "ViewTransform.hpp"

class scene_renderer {
public:
    explicit scene_renderer(texture_cache& cache);

    auto draw(level& level, player const& player) -> std::span<u32>;

    void set_quality(quality_settings const& quality, f64 projPlaneDist);

    auto targets() const -> std::span<screen_target const> { return _targets; }

private:
    task_manager& _taskManager;

    raycaster       _raycaster;
    object_renderer _objectRenderer;
    effect_renderer _effectRenderer;
    view_transform  _view;
    bloom           _bloom;

    draw_buffer                _buffer;
    std::vector<u32>           _output;
    std::vector<screen_target> _targets;

    quality_settings _quality;
    size_i           _outputSize;
};
