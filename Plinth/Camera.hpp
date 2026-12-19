// Copyright (c) 2026 Tobias Bohnen
//
// This software is released under the MIT License.
// https://opensource.org/licenses/MIT

#pragma once

#include "Common.hpp"
#include "Player.hpp"

// World to camera space, with the inverse determinant of the camera matrix [Direction | Plane]:
// [lateral]   1/det * [  Direction.Y  -Direction.X ] * [rel.X]
// [depth  ] =         [ -Plane.Y       Plane.X     ]   [rel.Y]
// Lateral is in plane units, depth is the distance along the view direction.
// Built once per frame from the player's camera; it holds copies, so it never dangles.
class camera {
public:
    struct projected {
        f64 Lateral {};
        f64 Depth {}; // zero or less: not in front of the camera, Scale and ScreenX stay unset
        f64 Scale {}; // screen pixels per world unit at this depth
        f64 ScreenX {};
    };

    // screenWidth: columns of the buffer that is drawn; viewWidth: columns that the field of view of the player spans, which is
    // fewer when the buffer is wider than the view (see raycaster::update_view)
    camera(player const& pl, i32 screenWidth, i32 viewWidth, f64 projPlaneDist, i32 screenCenterY);

    auto project(point_d const& world) const -> projected;
    auto ray_dir(isize x) const -> point_d;          // the direction of the ray through the center of screen column x
    auto lateral_limit() const -> f64;               // how far from the view direction, per unit of depth, in plane units, the buffer reaches

    auto screen_y(f64 worldZ, projected const& p) const -> f64;

    auto row_at(f64 worldZ, f64 depth) const -> f64; // the screen row, not rounded, where a point at this height shows at this depth
    auto slope_at(f64 row) const -> f64;             // height per unit of depth of the view ray through a screen row, positive upward

    auto max_shift_per_unit() const -> f64;          // upper bound for how far a world-space offset of length 1 can move a point in camera space

private:
    point_d _position {};
    point_d _direction {};
    point_d _plane {};
    f64     _eyeZ {};
    f64     _invDet {};
    f64     _halfScreen {};
    f64     _halfView {};
    f64     _projPlaneDist {};
    i32     _centerY {};
};
