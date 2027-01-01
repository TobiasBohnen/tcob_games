// Copyright (c) 2026 Tobias Bohnen
//
// This software is released under the MIT License.
// https://opensource.org/licenses/MIT

#include "Walls.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <numbers>
#include <optional>
#include <utility>

#include "CellWalk.hpp"
#include "Common.hpp"

static auto ClosestPointInCell(point_i cellPos, point_d pos) -> point_d
{
    rect_d const cellRect {static_cast<f64>(cellPos.X), static_cast<f64>(cellPos.Y), 1.0, 1.0};
    return {std::clamp(pos.X, cellRect.left(), cellRect.right()), std::clamp(pos.Y, cellRect.top(), cellRect.bottom())};
}

// how far along a face with this normal a point is
static auto AlongFace(vec_i normal, point_d point) -> f64
{
    return ((normal.X * point.Y) - (normal.Y * point.X)) / std::sqrt(static_cast<f64>((normal.X * normal.X) + (normal.Y * normal.Y)));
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

    vec_i const normal {!ci.Side ? vec_i {ci.RayDir.X > 0 ? -1 : 1, 0} : vec_i {0, ci.RayDir.Y > 0 ? -1 : 1}};
    auto const  hitPoint {ci.RayOrigin + (ci.RayDir * ci.Distance)};

    return wall_hit {.Distance = ci.Distance, .SegmentT = segmentT, .Texture = Texture, .Face = {.Normal = normal, .Along = AlongFace(normal, hitPoint)}};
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

                // measured on the leaf, so that what is stuck to it slides with it
                i32 const     toward {rdLeaf > 0.0 ? -1 : 1};
                vec_i const   normal {isNS ? vec_i {0, toward} : vec_i {toward, 0}};
                auto const    onLeaf {ci.RayOrigin + (ci.RayDir * t)};
                point_d const leafPoint {isNS ? point_d {onLeaf.X - Timer, onLeaf.Y} : point_d {onLeaf.X, onLeaf.Y + Timer}};

                closestHit = {.Distance = t, .SegmentT = segmentT, .Texture = Texture, .Face = {.Normal = normal, .Along = AlongFace(normal, leafPoint)}};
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
                    i32 const   toward {rdCross > 0.0 ? -1 : 1};
                    vec_i const normal {isNS ? vec_i {toward, 0} : vec_i {0, toward}};
                    auto const  onJamb {ci.RayOrigin + (ci.RayDir * t)};

                    closestHit = {.Distance = t, .SegmentT = hitLeaf - cLeaf, .Texture = FrameTexture, .Face = {.Normal = normal, .Along = AlongFace(normal, onJamb)}};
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

        vec_i const normal {-PushDirection.X, 0};
        return wall_hit {.Distance = t, .SegmentT = segmentT, .Texture = Texture, .Face = {.Normal = normal, .Along = AlongFace(normal, {faceX, hitY})}};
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

        vec_i const normal {0, -PushDirection.Y};
        return wall_hit {.Distance = t, .SegmentT = segmentT, .Texture = Texture, .Face = {.Normal = normal, .Along = AlongFace(normal, {hitX, faceY})}};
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

auto pillar::intersect(cell_intersect const& ci) const -> std::optional<wall_hit>
{
    if (Radius <= 0.0) { return std::nullopt; }

    point_d const center {ci.Cell.X + 0.5, ci.Cell.Y + 0.5};
    auto const    oc {ci.RayOrigin - center};

    f64 const qa {ci.RayDir.dot(ci.RayDir)};
    f64 const qb {2.0 * oc.dot(ci.RayDir)};
    f64 const qc {oc.dot(oc) - (Radius * Radius)};
    f64 const discriminant {(qb * qb) - (4.0 * qa * qc)};
    if (discriminant < 0.0) { return std::nullopt; }

    f64 const t {(-qb - std::sqrt(discriminant)) / (2.0 * qa)};
    if (t < 0.0) { return std::nullopt; }

    auto const local {oc + (ci.RayDir * t)};
    f64 const  angle {std::atan2(local.Y, local.X)};
    f64 const  segmentT {(angle + std::numbers::pi) / (2.0 * std::numbers::pi)};

    return wall_hit {.Distance = t, .SegmentT = segmentT, .Texture = Texture, .Face = {.Along = angle * Radius, .Wrap = 2.0 * std::numbers::pi * Radius}};
}

auto pillar::closest_point(point_i cellPos, point_d pos) const -> std::optional<point_d>
{
    point_d const center {cellPos.X + 0.5, cellPos.Y + 0.5};
    auto const    offset {pos - center};
    f64 const     lenSq {offset.length_squared()};

    // inside the pillar the position itself is the nearest solid point, so it is never taken for free space
    if (lenSq <= Radius * Radius) { return pos; }

    return center + (offset * (Radius / std::sqrt(lenSq)));
}

auto diagonal_wall::intersect(cell_intersect const& ci) const -> std::optional<wall_hit>
{
    f64 const cX {static_cast<f64>(ci.Cell.X)};
    f64 const cY {static_cast<f64>(ci.Cell.Y)};

    f64   t {-1.0};
    vec_i normal {};

    if (Orientation == orientation::NorthWestToSouthEast) {
        f64 const denom {ci.RayDir.X - ci.RayDir.Y};
        if (std::abs(denom) > EPSILON) {
            t      = ((cX - cY) - (ci.RayOrigin.X - ci.RayOrigin.Y)) / denom;
            normal = denom > 0.0 ? vec_i {-1, 1} : vec_i {1, -1};
        }
    } else {
        f64 const denom {ci.RayDir.X + ci.RayDir.Y};
        if (std::abs(denom) > EPSILON) {
            t      = ((cX + cY + 1.0) - (ci.RayOrigin.X + ci.RayOrigin.Y)) / denom;
            normal = denom > 0.0 ? vec_i {-1, -1} : vec_i {1, 1};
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

    return wall_hit {.Distance = t, .SegmentT = segmentT, .Texture = Texture, .Face = {.Normal = normal, .Along = AlongFace(normal, {hitX, hitY})}};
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

// the two corners of the slab
auto cutout_wall::bounds(point_i cellPos) const -> std::pair<point_d, point_d>
{
    f64 const cX {static_cast<f64>(cellPos.X)};
    f64 const cY {static_cast<f64>(cellPos.Y)};
    f64 const start {0.5 - (Thickness * 0.5)};
    f64 const end {0.5 + (Thickness * 0.5)};

    if (Orientation == orientation::BlocksNorthSouth) { return {{cX, cY + start}, {cX + 1.0, cY + end}}; }
    return {{cX + start, cY}, {cX + end, cY + 1.0}};
}

auto cutout_wall::span(cell_intersect const& ci) const -> std::optional<slab_span>
{
    auto const [low, high] {bounds(ci.Cell)};

    slab_span result {.In = 0.0, .Out = INFINITE_DIST};

    // cuts the ray down to what lies between two opposite sides
    auto const clip {[&](f64 origin, f64 dir, f64 from, f64 to, vec_i axis) {
        if (dir == 0.0) { return origin >= from && origin <= to; }

        f64 const t0 {((dir > 0.0 ? from : to) - origin) / dir};
        f64 const t1 {((dir > 0.0 ? to : from) - origin) / dir};
        if (t0 > result.In) {
            result.In     = t0;
            result.Normal = dir > 0.0 ? vec_i {-axis.X, -axis.Y} : axis;
        }
        result.Out = std::min(result.Out, t1);
        return true;
    }};

    if (!clip(ci.RayOrigin.X, ci.RayDir.X, low.X, high.X, {1, 0}) || !clip(ci.RayOrigin.Y, ci.RayDir.Y, low.Y, high.Y, {0, 1})) { return std::nullopt; }
    if (result.In >= result.Out) { return std::nullopt; }

    return result;
}

auto cutout_wall::intersect(cell_intersect const& ci) const -> std::optional<wall_hit>
{
    auto const slab {span(ci)};
    if (!slab) { return std::nullopt; }

    auto const hitPoint {ci.RayOrigin + (ci.RayDir * slab->In)};
    f64 const  cross {Orientation == orientation::BlocksNorthSouth ? hitPoint.X - ci.Cell.X : hitPoint.Y - ci.Cell.Y};

    return wall_hit {.Distance = slab->In, .SegmentT = cross, .Texture = Texture, .Face = {.Normal = slab->Normal, .Along = AlongFace(slab->Normal, hitPoint)}};
}

auto cutout_wall::closest_point(point_i cellPos, point_d pos) const -> std::optional<point_d>
{
    auto const [low, high] {bounds(cellPos)};
    return point_d {std::clamp(pos.X, low.X, high.X), std::clamp(pos.Y, low.Y, high.Y)};
}

// whether a sphere touches a solid part of the slab; the holes run straight through, so only the distance to the slab counts across it
auto cutout_wall::touches_sphere(point_i cellPos, point_d pos, f64 z, f64 radius) const -> bool
{
    auto const [low, high] {bounds(cellPos)};
    bool const isNS {Orientation == orientation::BlocksNorthSouth};

    f64 const leaf {isNS ? pos.Y : pos.X};
    f64 const depthGap {std::max({(isNS ? low.Y : low.X) - leaf, leaf - (isNS ? high.Y : high.X), 0.0})};
    f64 const reachSq {(radius * radius) - (depthGap * depthGap)};
    if (reachSq <= 0.0) { return false; }

    // in texels from here on: along the wall (u) and up (v)
    f64 const reach {std::sqrt(reachSq) * WALL_SIZE.Width};
    f64 const centerU {(isNS ? pos.X - cellPos.X : pos.Y - cellPos.Y) * WALL_SIZE.Width};
    f64 const centerV {z * WALL_SIZE.Height};

    i32 const firstU {std::max(static_cast<i32>(std::floor(centerU - reach)), 0)};
    i32 const lastU {std::min(static_cast<i32>(std::floor(centerU + reach)), WALL_SIZE.Width - 1)};
    for (i32 v {static_cast<i32>(std::floor(centerV - reach))}; v <= static_cast<i32>(std::floor(centerV + reach)); ++v) {
        u64 const row {(*Holes)[static_cast<usize>((WALL_SIZE.Height - 1) - (v & (WALL_SIZE.Height - 1)))]};
        f64 const gapV {std::clamp(centerV, static_cast<f64>(v), v + 1.0) - centerV};
        for (i32 u {firstU}; u <= lastU; ++u) {
            if (((row >> u) & 1) != 0) { continue; }

            f64 const gapU {std::clamp(centerU, static_cast<f64>(u), u + 1.0) - centerU};
            if ((gapU * gapU) + (gapV * gapV) < reach * reach) { return true; }
        }
    }
    return false;
}
