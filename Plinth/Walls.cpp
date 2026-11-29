// Copyright (c) 2026 Tobias Bohnen
//
// This software is released under the MIT License.
// https://opensource.org/licenses/MIT

#include "Walls.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <limits>
#include <numbers>
#include <optional>

#include "Common.hpp"

static auto ClosestPointInCell(point_i cellPos, point_d pos) -> point_d
{
    rect_d const cellRect {static_cast<f64>(cellPos.X), static_cast<f64>(cellPos.Y), 1.0, 1.0};
    return {std::clamp(pos.X, cellRect.left(), cellRect.right()), std::clamp(pos.Y, cellRect.top(), cellRect.bottom())};
}

auto floor_cell::intersect(cell_intersect const& /* ci */) const -> std::optional<wall_hit>
{
    return std::nullopt;
}

auto floor_cell::closest_point(point_i /*cellPos*/, point_d /*pos*/) const -> std::optional<point_d>
{
    return std::nullopt;
}

auto normal_wall::intersect(cell_intersect const& ci) const -> std::optional<wall_hit>
{
    // wallX: fractional hit position on the wall face
    f64 wallX {!ci.Side ? ci.RayOrigin.Y + (ci.Distance * ci.RayDir.Y)
                        : ci.RayOrigin.X + (ci.Distance * ci.RayDir.X)};
    wallX -= std::floor(wallX);

    // mirror texture on specific faces to avoid backwards-looking textures
    bool const mirror {(!ci.Side && ci.RayDir.X > 0) || (ci.Side && ci.RayDir.Y < 0)};
    f64 const  segmentT {mirror ? 1.0 - wallX : wallX};

    return wall_hit {.Distance = ci.Distance, .SegmentT = segmentT, .Side = ci.Side ? hit_side::WestEast : hit_side::NorthSouth, .Texture = Texture};
}

auto normal_wall::closest_point(point_i cellPos, point_d pos) const -> std::optional<point_d>
{
    return ClosestPointInCell(cellPos, pos);
}

auto door_wall::intersect(cell_intersect const& ci) const -> std::optional<wall_hit>
{
    bool const isNS {Orientation == orientation::BlocksNorthSouth};

    f64 const rdLeaf {isNS ? ci.RayDir.Y : ci.RayDir.X};
    f64 const roLeaf {isNS ? ci.RayOrigin.Y : ci.RayOrigin.X};
    f64 const cLeaf {static_cast<f64>(isNS ? ci.Cell.Y : ci.Cell.X)};

    f64 const rdCross {isNS ? ci.RayDir.X : ci.RayDir.Y};
    f64 const roCross {isNS ? ci.RayOrigin.X : ci.RayOrigin.Y};
    f64 const cCross {static_cast<f64>(isNS ? ci.Cell.X : ci.Cell.Y)};

    std::optional<wall_hit> closestHit {std::nullopt};
    f64                     minT {1e30};

    if (rdLeaf != 0.0) {
        f64 const t = (cLeaf + 0.5 - roLeaf) / rdLeaf;
        if (t >= 0.0 && t < minT) {
            f64 const hitCross {roCross + (rdCross * t)};
            f64 const segStart {isNS ? cCross + Timer : cCross};
            f64 const segEnd {isNS ? cCross + 1.0 : cCross + (1.0 - Timer)};
            if (hitCross >= segStart && hitCross <= segEnd) {
                f64 const segmentT {isNS ? hitCross - segStart : segEnd - hitCross};
                closestHit = {.Distance = t, .SegmentT = segmentT, .Side = ci.Side ? hit_side::WestEast : hit_side::NorthSouth, .Texture = Texture};
                minT       = t;
            }
        }
    }

    if (rdCross != 0.0) {
        for (f64 const offset : {0.0, 1.0}) {
            f64 const t {(cCross + offset - roCross) / rdCross};
            if (t >= 0.0 && t < minT) {
                f64 const hitLeaf {roLeaf + (rdLeaf * t)};
                if (hitLeaf >= cLeaf && hitLeaf <= cLeaf + 1.0) {
                    closestHit = {.Distance = t, .SegmentT = hitLeaf - cLeaf, .Side = ci.Side ? hit_side::NorthSouth : hit_side::WestEast, .Texture = FrameTexture};
                    minT       = t;
                }
            }
        }
    }

    return closestHit;
}

void door_wall::update(f64 dt)
{
    if (State == wall_state::Opening) {
        Timer += dt * OpenSpeed;
        if (Timer >= 1.0) {
            Timer = 1.0;
            State = wall_state::Open;
        }
        return;
    }
    if (State == wall_state::Closing) {
        Timer -= dt * OpenSpeed;
        if (Timer <= 0.0) {
            Timer = 0;
            State = wall_state::Closed;
        }
        return;
    }
}

void door_wall::toggle()
{
    switch (State) {
    case wall_state::Closed:
    case wall_state::Closing:
        State = wall_state::Opening;
        break;
    case wall_state::Open:
    case wall_state::Opening:
        State = wall_state::Closing;
        break;
    }
}

auto door_wall::closest_point(point_i cellPos, point_d pos) const -> std::optional<point_d>
{
    if (State == wall_state::Open || Timer >= 1.0) { return std::nullopt; }

    f64 const cX {static_cast<f64>(cellPos.X)};
    f64 const cY {static_cast<f64>(cellPos.Y)};

    // the leaf is a slab through the middle of the cell, sliding out as Timer goes from 0 to 1
    if (Orientation == orientation::BlocksNorthSouth) {
        return point_d {std::clamp(pos.X, cX + Timer, cX + 1.0), cY + 0.5};
    }
    return point_d {cX + 0.5, std::clamp(pos.Y, cY, cY + 1.0 - Timer)};
}

auto push_wall::intersect(cell_intersect const& ci) const -> std::optional<wall_hit>
{
    if (State == wall_state::Open) { return std::nullopt; }

    if (PushDirection.X != 0) {
        if ((ci.RayDir.X > 0 && PushDirection.X < 0) || (ci.RayDir.X < 0 && PushDirection.X > 0)) { return std::nullopt; } // backface culling

        f64 const nearEdgeX {PushDirection.X > 0 ? static_cast<f64>(ci.Cell.X) : static_cast<f64>(ci.Cell.X) + 1.0};
        f64 const faceX {nearEdgeX + (PushDirection.X * Timer)};

        if (ci.RayDir.X == 0.0) { return std::nullopt; }

        f64 const t {(faceX - ci.RayOrigin.X) / ci.RayDir.X};
        if (t < 0.0) { return std::nullopt; }

        f64 const hitY {ci.RayOrigin.Y + (ci.RayDir.Y * t)};
        f64 const segStart {static_cast<f64>(ci.Cell.Y)};
        f64 const segEnd {static_cast<f64>(ci.Cell.Y) + 1.0};

        if (hitY < segStart || hitY > segEnd) { return std::nullopt; }

        f64 const segmentT {hitY - segStart};
        return wall_hit {.Distance = t, .SegmentT = segmentT, .Side = ci.Side ? hit_side::WestEast : hit_side::NorthSouth, .Texture = Texture};
    }

    if (PushDirection.Y != 0) {
        if ((ci.RayDir.Y > 0 && PushDirection.Y < 0) || (ci.RayDir.Y < 0 && PushDirection.Y > 0)) { return std::nullopt; } // backface culling

        f64 const nearEdgeY {PushDirection.Y > 0 ? static_cast<f64>(ci.Cell.Y) : static_cast<f64>(ci.Cell.Y) + 1.0};
        f64 const faceY {nearEdgeY + (PushDirection.Y * Timer)};

        if (ci.RayDir.Y == 0.0) { return std::nullopt; }

        f64 const t {(faceY - ci.RayOrigin.Y) / ci.RayDir.Y};
        if (t < 0.0) { return std::nullopt; }

        f64 const hitX {ci.RayOrigin.X + (ci.RayDir.X * t)};
        f64 const segStart {static_cast<f64>(ci.Cell.X)};
        f64 const segEnd {static_cast<f64>(ci.Cell.X) + 1.0};

        if (hitX < segStart || hitX > segEnd) { return std::nullopt; }

        f64 const segmentT {hitX - segStart};
        return wall_hit {.Distance = t, .SegmentT = segmentT, .Side = ci.Side ? hit_side::WestEast : hit_side::NorthSouth, .Texture = Texture};
    }

    return std::nullopt;
}

void push_wall::update(f64 dt)
{
    if (State == wall_state::Opening) {
        Timer += dt * OpenSpeed;
        if (Timer >= 1.0) {
            Timer = 1.0;
            State = wall_state::Open;
        }
        return;
    }
    if (State == wall_state::Closing) {
        Timer -= dt * OpenSpeed;
        if (Timer <= 0.0) {
            Timer = 0;
            State = wall_state::Closed;
        }
        return;
    }
}

void push_wall::toggle()
{
    switch (State) {
    case wall_state::Closed:
    case wall_state::Closing:
        State = wall_state::Opening;
        break;
    case wall_state::Open:
    case wall_state::Opening:
        break;
    }
}

auto push_wall::closest_point(point_i cellPos, point_d pos) const -> std::optional<point_d>
{
    if (State == wall_state::Open) { return std::nullopt; }
    return ClosestPointInCell(cellPos, pos);
}

auto obstacle::intersect(cell_intersect const& ci) const -> std::optional<wall_hit>
{
    std::optional<wall_hit> closest {std::nullopt};
    f64                     minT {std::numeric_limits<f64>::infinity()};

    for (auto const& shape : Shapes) {
        rect_d r {shape.LocalBounds};
        r.move_by(ci.Cell);

        std::optional<wall_hit> hit {std::nullopt};

        if (shape.IsRound) {
            point_d const center {r.center()};
            auto const [a, b] {r.local_center()};
            if (a <= 0.0 || b <= 0.0) { continue; }

            point_d const oc {(ci.RayOrigin.X - center.X) / a, (ci.RayOrigin.Y - center.Y) / b};
            point_d const dir {ci.RayDir.X / a, ci.RayDir.Y / b};

            f64 const qa {dir.dot(dir)};
            f64 const qb {2.0 * oc.dot(dir)};
            f64 const qc {oc.dot(oc) - 1.0};
            f64 const discriminant {(qb * qb) - (4.0 * qa * qc)};
            if (discriminant < 0.0) { continue; }

            f64 const t {(-qb - std::sqrt(discriminant)) / (2.0 * qa)};
            if (t < 0.0 || t >= minT) { continue; }

            point_d const uv {oc.X + (dir.X * t), oc.Y + (dir.Y * t)};
            f64 const     angle {std::atan2(uv.Y, uv.X)};
            f64 const     segmentT {(angle + std::numbers::pi) / (2.0 * std::numbers::pi)};
            bool const    hitSide {std::abs(uv.Y) > std::abs(uv.X)};

            hit = {.Distance = t, .SegmentT = segmentT, .Side = hitSide ? hit_side::WestEast : hit_side::NorthSouth, .Texture = shape.Texture};
        } else {
            f64 const minX {r.left()};
            f64 const minY {r.top()};
            f64 const maxX {r.right()};
            f64 const maxY {r.bottom()};

            f64 tMinX {0}, tMaxX {0};
            if (ci.RayDir.X != 0.0) {
                f64 const t1 {(minX - ci.RayOrigin.X) / ci.RayDir.X};
                f64 const t2 {(maxX - ci.RayOrigin.X) / ci.RayDir.X};
                tMinX = std::min(t1, t2);
                tMaxX = std::max(t1, t2);
            } else {
                if (ci.RayOrigin.X < minX || ci.RayOrigin.X > maxX) { continue; }
                tMinX = -std::numeric_limits<f64>::infinity();
                tMaxX = std::numeric_limits<f64>::infinity();
            }

            f64 tMinY {0}, tMaxY {0};
            if (ci.RayDir.Y != 0.0) {
                f64 const t1 {(minY - ci.RayOrigin.Y) / ci.RayDir.Y};
                f64 const t2 {(maxY - ci.RayOrigin.Y) / ci.RayDir.Y};
                tMinY = std::min(t1, t2);
                tMaxY = std::max(t1, t2);
            } else {
                if (ci.RayOrigin.Y < minY || ci.RayOrigin.Y > maxY) { continue; }
                tMinY = -std::numeric_limits<f64>::infinity();
                tMaxY = std::numeric_limits<f64>::infinity();
            }

            f64 const tEnter {std::max(tMinX, tMinY)};
            f64 const tExit {std::min(tMaxX, tMaxY)};
            if (tEnter > tExit || tExit < 0.0) { continue; }

            f64 const t {tEnter >= 0.0 ? tEnter : tExit};
            if (t >= minT) { continue; }

            f64 segmentT {0};
            if (tMinX > tMinY) {
                f64 const hitY {ci.RayOrigin.Y + (ci.RayDir.Y * t)};
                segmentT = (maxY > minY) ? (hitY - minY) / (maxY - minY) : 0.0;
            } else {
                f64 const hitX {ci.RayOrigin.X + (ci.RayDir.X * t)};
                segmentT = (maxX > minX) ? (hitX - minX) / (maxX - minX) : 0.0;
            }
            bool const hitSide {tMinX <= tMinY};

            hit = {.Distance = t, .SegmentT = segmentT, .Side = hitSide ? hit_side::WestEast : hit_side::NorthSouth, .Texture = shape.Texture};
        }

        if (hit && hit->Distance < minT) {
            minT    = hit->Distance;
            closest = hit;
        }
    }

    return closest;
}

auto obstacle::closest_point(point_i cellPos, point_d pos) const -> std::optional<point_d>
{
    std::optional<point_d> closest {};
    f64                    minDistSq {std::numeric_limits<f64>::infinity()};

    for (auto const& shape : Shapes) {
        rect_d r {shape.LocalBounds};
        r.move_by(cellPos);

        point_d candidate {};
        if (shape.IsRound) {
            point_d const center {r.center()};
            auto const [a, b] {r.local_center()};
            if (a <= 0.0 || b <= 0.0) {
                candidate = center;
            } else {
                point_d const uv {(pos.X - center.X) / a, (pos.Y - center.Y) / b};
                f64 const     len {uv.length()};
                if (len == 0.0) {
                    candidate = center;
                } else {
                    point_d const onUnitCircle {uv.X / len, uv.Y / len};
                    candidate = point_d {center.X + (onUnitCircle.X * a), center.Y + (onUnitCircle.Y * b)};
                }
            }
        } else {
            candidate = point_d {std::clamp(pos.X, r.left(), r.right()), std::clamp(pos.Y, r.top(), r.bottom())};
        }

        f64 const distSq {(pos - candidate).length_squared()};
        if (distSq < minDistSq) {
            minDistSq = distSq;
            closest   = candidate;
        }
    }

    return closest;
}

auto diagonal_wall::intersect(cell_intersect const& ci) const -> std::optional<wall_hit>
{
    f64 const cX {static_cast<f64>(ci.Cell.X)};
    f64 const cY {static_cast<f64>(ci.Cell.Y)};

    f64 t {-1.0};

    if (Orientation == orientation::NorthWestToSouthEast) {
        f64 const denom {ci.RayDir.X - ci.RayDir.Y};
        if (std::abs(denom) > EPSILON) {
            t = ((cX - cY) - (ci.RayOrigin.X - ci.RayOrigin.Y)) / denom;
        }
    } else {
        f64 const denom {ci.RayDir.X + ci.RayDir.Y};
        if (std::abs(denom) > EPSILON) {
            t = ((cX + cY + 1.0) - (ci.RayOrigin.X + ci.RayOrigin.Y)) / denom;
        }
    }

    if (t < 0.0) { return std::nullopt; }

    f64 const hitX {ci.RayOrigin.X + (ci.RayDir.X * t)};
    f64 const hitY {ci.RayOrigin.Y + (ci.RayDir.Y * t)};

    if (hitX < cX || hitX > cX + 1.0 || hitY < cY || hitY > cY + 1.0) {
        return std::nullopt;
    }

    f64 segmentT {0.0};
    if (Orientation == orientation::NorthWestToSouthEast) {
        segmentT = hitX - cX;
    } else {
        segmentT = 1.0 - (hitX - cX);
    }

    return wall_hit {.Distance = t, .SegmentT = segmentT, .Side = hit_side::Diagonal, .Texture = Texture};
}

auto diagonal_wall::closest_point(point_i cellPos, point_d pos) const -> std::optional<point_d>
{
    f64 const     cX {static_cast<f64>(cellPos.X)};
    f64 const     cY {static_cast<f64>(cellPos.Y)};
    bool const    nwSe {Orientation == orientation::NorthWestToSouthEast};
    point_d const a {cX, nwSe ? cY : cY + 1.0};
    point_d const b {cX + 1.0, nwSe ? cY + 1.0 : cY};
    point_d const ab {b.X - a.X, b.Y - a.Y};
    f64 const     t {std::clamp(((pos.X - a.X) * ab.X + (pos.Y - a.Y) * ab.Y) / (ab.X * ab.X + ab.Y * ab.Y), 0.0, 1.0)};
    return point_d {a.X + (t * ab.X), a.Y + (t * ab.Y)};
}
