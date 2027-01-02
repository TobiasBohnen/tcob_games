// Copyright (c) 2026 Tobias Bohnen
//
// This software is released under the MIT License.
// https://opensource.org/licenses/MIT

#include "SceneRenderer.hpp"

#include <algorithm>
#include <span>
#include <vector>

#include "CellWalk.hpp"
#include "Common.hpp"
#include "DrawBuffer.hpp"
#include "Level.hpp"
#include "Lighting.hpp"
#include "Player.hpp"
#include "Quality.hpp"
#include "RenderContext.hpp"
#include "Shading.hpp"
#include "ViewTransform.hpp"

scene_renderer::scene_renderer(texture_cache& cache)
    : _taskManager {locate_service<task_manager>()}
    , _raycaster {cache, _taskManager}
    , _objectRenderer {cache, _taskManager}
    , _effectRenderer {_taskManager}
{
}

auto scene_renderer::draw(level& level, player const& player) -> std::span<u32>
{
    _view.update(player.Pitch, player.roll_angle());
    _buffer.fit(_view.drawing_size());
    std::fill_n(_buffer.ObjectDepth.begin(), _buffer.Size.area(), INFINITE_DIST);

    i32 const screenCenterY {_view.axis_y() + static_cast<i32>(player.bob_amount() * _view.drawing_scale())};

    render_context context {.Level   = level,
                            .MapSize = level.map().size(),
                            .Player  = player,
                            .Camera  = {player, _buffer.Size.Width, _outputSize.Width * _view.drawing_scale(), _view.draw_plane_dist(), screenCenterY},
                            .View    = _view,
                            .Quality = _quality,
                            .Viewer  = MakeViewer(player.Position, player.EyeZ, player.light_direction(), player.Settings.LightRange, player.Settings.LightIntensity)};

    _raycaster.draw(context, _buffer);
    if (_quality.ObjectShadows) { _objectRenderer.draw_contact_shadows(context, _buffer); }
    _objectRenderer.draw_sprites(context, _buffer);
    _objectRenderer.draw_voxel_objects(context, _buffer, _targets);
    _effectRenderer.draw_motes(context, _buffer);
    _effectRenderer.draw_particles(context, _buffer);
    _effectRenderer.draw_beams(context, _buffer);

    std::span<u32> result {_buffer.Pixels.data(), static_cast<usize>(_outputSize.area())};
    if (_view.is_tilted()) {
        _view.apply(_taskManager, _buffer.Pixels.data(), _output.data());
        std::erase_if(_targets, [&](screen_target& target) {
            auto const bounds {_view.to_output(target.Bounds)};
            if (bounds) { target.Bounds = *bounds; }
            return !bounds;
        });
        result = _output;
    }

    u32 const weight {static_cast<u32>(std::clamp(_quality.SoftPixels, 0.0, 1.0) * 256.0)};
    if (weight != 0) {
        // from the drawing into the buffer that does not hold it
        u32 const*  src {result.data()};
        u32*        dst {src == _buffer.Pixels.data() ? _output.data() : _buffer.Pixels.data()};
        isize const width {_outputSize.Width};
        isize const lastRow {_outputSize.Height - 1};

        _taskManager.run_parallel([&](par_task const& ctx) {
            for (isize y {ctx.Start}; y < ctx.End; ++y) {
                SoftenRow(dst + (y * width), src + (std::max<isize>(y - 1, 0) * width), src + (y * width), src + (std::min(y + 1, lastRow) * width), width, weight);
            }
        },
                                  _outputSize.Height);

        result = {dst, result.size()};
    }

    _bloom.apply(_taskManager, result.data(), _outputSize, _quality.Bloom);
    return result;
}

void scene_renderer::set_quality(quality_settings const& quality, f64 projPlaneDist)
{
    _quality = quality;

    _outputSize = _quality.Resolution;
    _view.set_output(_outputSize, projPlaneDist);

    _buffer.reset(_outputSize);
    _output.assign(static_cast<usize>(_outputSize.area()), 0);
}
