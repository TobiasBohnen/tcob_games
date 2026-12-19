// Copyright (c) 2026 Tobias Bohnen
//
// This software is released under the MIT License.
// https://opensource.org/licenses/MIT

#include "Camera.hpp"

#include <cmath>
#include <cstdlib>

#include "Common.hpp"
#include "Player.hpp"

camera::camera(player const& pl, i32 screenWidth, i32 viewWidth, f64 projPlaneDist, i32 screenCenterY)
    : _position {pl.Position}
    , _direction {pl.Direction}
    , _plane {pl.Plane}
    , _eyeZ {pl.EyeZ}
    , _invDet {1.0 / pl.Plane.cross(pl.Direction)}
    , _halfScreen {screenWidth / 2.0}
    , _halfView {viewWidth / 2.0}
    , _projPlaneDist {projPlaneDist}
    , _centerY {screenCenterY}
{
}

auto camera::project(point_d const& world) const -> projected
{
    auto const rel {world - _position};

    projected p {.Lateral = _invDet * rel.cross(_direction), .Depth = _invDet * _plane.cross(rel)};
    if (p.Depth > 0.0) {
        p.Scale   = _projPlaneDist / p.Depth;
        p.ScreenX = _halfScreen + (_halfView * (p.Lateral / p.Depth));
    }
    return p;
}
auto camera::ray_dir(isize x) const -> point_d { return _direction + (_plane * ((static_cast<f64>(x) + 0.5 - _halfScreen) / _halfView)); }
auto camera::lateral_limit() const -> f64 { return _halfScreen / _halfView; }
auto camera::screen_y(f64 worldZ, projected const& p) const -> f64 { return row_at(worldZ, p.Depth); }
auto camera::row_at(f64 worldZ, f64 depth) const -> f64 { return _centerY - (((worldZ - _eyeZ) / depth) * _projPlaneDist); }
auto camera::slope_at(f64 row) const -> f64 { return (_centerY - row) / _projPlaneDist; }
auto camera::max_shift_per_unit() const -> f64 { return std::abs(_invDet) * (std::sqrt(_plane.dot(_plane)) + std::sqrt(_direction.dot(_direction))); }
