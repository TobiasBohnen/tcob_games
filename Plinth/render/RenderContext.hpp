// Copyright (c) 2026 Tobias Bohnen
//
// This software is released under the MIT License.
// https://opensource.org/licenses/MIT

#pragma once

#include "Common.hpp"

#include <optional>

#include "Camera.hpp"
#include "Level.hpp"
#include "Lighting.hpp"
#include "Quality.hpp"
#include "ViewTransform.hpp"

struct render_context {
    level&                  Level;
    size_i                  MapSize;
    player const&           Player;
    camera                  Camera;
    i32                     CenterY {};
    view_transform const&   View;
    quality_settings const& Quality;
    light_viewer            Viewer;

    auto accumulate_light(point_d const& surfacePos, f64 surfaceZ, point_i cell, std::optional<vec3_d> const& normal = std::nullopt) const -> color_d
    {
        return Level.lighting().surface_in_cell(Level.map(), Viewer, cell).at(surfacePos, surfaceZ, normal);
    }
};
