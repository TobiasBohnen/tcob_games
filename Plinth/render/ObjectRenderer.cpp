// Copyright (c) 2026 Tobias Bohnen
//
// This software is released under the MIT License.
// https://opensource.org/licenses/MIT

#include "ObjectRenderer.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <optional>
#include <utility>
#include <vector>

#include "Camera.hpp"
#include "CellWalk.hpp"
#include "Common.hpp"
#include "DrawBuffer.hpp"
#include "Level.hpp"
#include "LevelObject.hpp"
#include "Lighting.hpp"
#include "Player.hpp"
#include "Quality.hpp"
#include "RenderContext.hpp"
#include "Shading.hpp"
#include "TextureCache.hpp"
#include "Voxel.hpp"

object_renderer::object_renderer(texture_cache& cache, task_manager& taskManager)
    : _cache {cache}
    , _taskManager {taskManager}
{
}

void object_renderer::draw_contact_shadows(render_context const& context, draw_buffer& buffer)
{
    constexpr static f64 GAP {0.15};     // an object this far above a surface no longer shades it
    constexpr static f64 SUNK {0.02};    // how far a surface may reach into the object
    constexpr static f64 STRENGTH {0.6}; // darkening where the object touches

    player const& player {context.Player};
    auto const&   camera {context.Camera};

    // the bottom of a part: from world x and y to the columns of its grid
    struct contact {
        voxel_grid const* Grid;
        point_d           Origin;
        vec_d             AxisX;
        vec_d             AxisY;
        f64               Bottom {};
    };
    std::vector<contact> contacts;

    for (auto& o : context.Level.objects()) {
        auto&       go {base_of(o)};
        auto const* vo {go.voxel()};
        if (!vo || !vo->ContactShadow) { continue; }

        contacts.clear();
        f64 minX {INFINITE_DIST}, maxX {-INFINITE_DIST}, minY {INFINITE_DIST}, maxY {-INFINITE_DIST};
        f64 lowest {INFINITE_DIST}, highest {-INFINITE_DIST};

        for (auto const& part : vo->Parts) {
            if (!part.Grid) { continue; }

            auto const xf {vo->make_transform(go.world_position(), part)};

            f64 base {INFINITE_DIST};
            for (auto const& corner : part.Grid->corners()) { base = std::min(base, xf.to_world(corner).Z); }

            // the box around the grid, widened by the margin of the shadow
            f64 const margin {static_cast<f64>(part.Grid->contact_margin())};
            for (auto const& corner : part.Grid->corners()) {
                auto const world {xf.to_world({.X = corner.X > 0.0 ? corner.X + margin : -margin, .Y = corner.Y > 0.0 ? corner.Y + margin : -margin, .Z = corner.Z})};
                minX = std::min(minX, world.X);
                maxX = std::max(maxX, world.X);
                minY = std::min(minY, world.Y);
                maxY = std::max(maxY, world.Y);
            }

            auto const origin {xf.to_local({.X = 0.0, .Y = 0.0, .Z = base})};
            auto const alongX {xf.to_local({.X = 1.0, .Y = 0.0, .Z = base})};
            auto const alongY {xf.to_local({.X = 0.0, .Y = 1.0, .Z = base})};
            contacts.push_back({.Grid   = part.Grid,
                                .Origin = {origin.X, origin.Y},
                                .AxisX  = {alongX.X - origin.X, alongX.Y - origin.Y},
                                .AxisY  = {alongY.X - origin.X, alongY.Y - origin.Y},
                                .Bottom = base});

            lowest  = std::min(lowest, base - GAP);
            highest = std::max(highest, base + SUNK);
        }
        if (contacts.empty()) { continue; }

        // where everything that the object can shade lands on screen
        f64 left {INFINITE_DIST}, right {-INFINITE_DIST}, top {INFINITE_DIST}, bottom {-INFINITE_DIST};
        i32 behind {0};
        for (i32 i {0}; i < 8; ++i) {
            auto const projected {camera.project({(i & 1) != 0 ? maxX : minX, (i & 2) != 0 ? maxY : minY})};
            if (projected.Depth <= EPSILON) {
                ++behind;
                continue;
            }

            f64 const row {camera.screen_y((i & 4) != 0 ? lowest : highest, projected)};
            left   = std::min(left, projected.ScreenX);
            right  = std::max(right, projected.ScreenX);
            top    = std::min(top, row);
            bottom = std::max(bottom, row);
        }
        if (behind == 8) { continue; }

        // a box that reaches behind the camera has no bounds on screen
        auto const clampTo {[](f64 value, i32 size) { return static_cast<i32>(std::clamp(value, 0.0, static_cast<f64>(size))); }};
        i32 const  x0 {behind > 0 ? 0 : clampTo(left, buffer.Size.Width)};
        i32 const  x1 {behind > 0 ? buffer.Size.Width : clampTo(right + 1.0, buffer.Size.Width)};
        i32 const  y0 {behind > 0 ? 0 : clampTo(top, buffer.Size.Height)};
        i32 const  y1 {behind > 0 ? buffer.Size.Height : clampTo(bottom + 1.0, buffer.Size.Height)};
        if (x0 >= x1 || y0 >= y1) { continue; }

        _taskManager.run_parallel([&](par_task const& ctx) {
            for (isize row {ctx.Start}; row < ctx.End; ++row) {
                i32 const y {y0 + static_cast<i32>(row)};
                f64 const slope {camera.slope_at(y + 0.5)};

                for (i32 x {x0}; x < x1; ++x) {
                    usize const idx {PixelIndex(buffer.Size.Width, x, y)};

                    // the point of the level that this pixel shows
                    f64 const depth {buffer.ObjectDepth[idx]};
                    f64 const z {player.EyeZ + (slope * depth)};
                    if (z < lowest || z > highest) { continue; }

                    auto const pos {player.Position + (camera.ray_dir(x) * depth)};
                    if (pos.X < minX || pos.X > maxX || pos.Y < minY || pos.Y > maxY) { continue; }

                    f64 strength {0.0};
                    for (auto const& c : contacts) {
                        f64 const gap {std::max(c.Bottom - z, 0.0)};
                        if (z > c.Bottom + SUNK || gap >= GAP) { continue; }

                        f64 const close {c.Grid->contact_at(c.Origin.X + (c.AxisX.X * pos.X) + (c.AxisY.X * pos.Y),
                                                            c.Origin.Y + (c.AxisX.Y * pos.X) + (c.AxisY.Y * pos.Y))};
                        strength = std::max(strength, STRENGTH * close * (1.0 - (gap / GAP)));
                    }
                    if (strength <= 0.0) { continue; }

                    u32 const keep {256 - static_cast<u32>(strength * 256.0)};
                    u32&      pixel {buffer.Pixels[idx]};
                    pixel = 0xFF000000u | ((((pixel & 0x00FF00FFu) * keep) >> 8) & 0x00FF00FFu) | ((((pixel & 0x0000FF00u) * keep) >> 8) & 0x0000FF00u);
                }
            }
        },
                                  y1 - y0);
    }
}

void object_renderer::draw_sprites(render_context const& context, draw_buffer& buffer)
{
    auto&       level {context.Level};
    auto const& player {context.Player};

    rect_i const screenRect {point_i::Zero, buffer.Size};

    u32* screenBuf {buffer.Pixels.data()};
    for (auto& o : level.objects()) {
        auto&       go {base_of(o)};
        auto const* spr {go.sprite()};
        if (!spr) { continue; }

        go.set_seen(false);
        auto const goXY {go.position().xy()};

        auto const p {context.Camera.project(goXY)};
        if (p.Depth <= 0) { continue; }
        f64 const depth {p.Depth};

        i32 const    spriteScreenX {static_cast<i32>(p.ScreenX)};
        auto const   spriteSize {spr->screen_size(p.Scale)};
        rect_i const spriteRect {point_i {spriteScreenX - (spriteSize.Width / 2),
                                          static_cast<i32>(context.Camera.screen_y(go.world_z(), p)) - spriteSize.Height},
                                 spriteSize};
        if (!screenRect.intersects(spriteRect, true)) { continue; }

        point_i const drawStart {std::max(spriteRect.left(), 0), std::max(spriteRect.top(), 0)};
        point_i const drawEnd {std::min(spriteRect.right(), buffer.Size.Width), std::min(spriteRect.bottom(), buffer.Size.Height)};

        i32 const   facing {spr->facing_index(goXY, player.Position)};
        auto const* tex {_cache.texture(spr->Texture, facing)};
        auto const  texSize {_cache.texture_size(spr->Texture, facing)};

        f64 const texStepY {static_cast<f64>(texSize.Height) / spriteSize.Height};
        f64 const texPosYStart {(drawStart.Y - spriteRect.top()) * texStepY};

        auto const spriteCell {WorldToCell(goXY)};
        auto       spriteTint {context.accumulate_light(goXY, go.world_z(), spriteCell)};
        if (spr->Glow > 0.0) {
            if (auto const light {world_light(o)}) { spriteTint = spriteTint.lerp(light->Color, spr->Glow); }
        }
        bool const inLight {IsVisiblyLit(spriteTint)};

        for (i32 x {drawStart.X}; x < drawEnd.X; ++x) {
            if (depth >= buffer.WallDepth[x]) { continue; }

            i32 const texX {std::clamp(((x - spriteRect.left()) * texSize.Width) / spriteSize.Width, 0, texSize.Width - 1)};
            f64       texPos {texPosYStart};

            for (i32 y {drawStart.Y}; y < drawEnd.Y; ++y) {
                i32 const texY {std::clamp(static_cast<i32>(texPos), 0, texSize.Height - 1)};
                texPos += texStepY;

                usize const idx {PixelIndex(buffer.Size.Width, x, y)};
                if (depth >= buffer.ObjectDepth[idx]) { continue; }

                i32 const texOffset {TexelOffset(texX, texY, texSize.Width)};
                if (IsMagenta(tex, texOffset)) { continue; }

                buffer.ObjectDepth[idx] = depth;
                if (inLight) { go.set_seen(true); }
                CopyPixel(screenBuf, idx, tex, texOffset, spriteTint);
            }
        }
    }
}

void object_renderer::draw_voxel_objects(render_context const& context, draw_buffer& buffer, std::vector<screen_target>& targets)
{
    level&        level {context.Level};
    player const& player {context.Player};
    auto const&   camera {context.Camera};

    // screen x, screen y and depth of a world point; depth is 0 for anything not safely in front of the camera
    auto const project {[&](point3_d const& world) -> point3_d {
        auto const p {camera.project(world.xy())};
        if (p.Depth <= EPSILON) { return {}; }

        return {.X = p.ScreenX, .Y = camera.screen_y(world.Z, p), .Z = p.Depth};
    }};

    rect_i const screenRect {point_i::Zero, buffer.Size};
    u32*         screenBuf {buffer.Pixels.data()};

    // where an object lands on screen, nothing if it is off screen or hidden behind walls
    auto const measure {[&](object_base const& go) -> std::optional<screen_bounds> {
        auto const* vo {go.voxel()};

        f64  minX {INFINITE_DIST}, maxX {-INFINITE_DIST}, minY {INFINITE_DIST}, maxY {-INFINITE_DIST}, minDepth {INFINITE_DIST};
        bool behindCamera {false};

        for (auto const& part : vo->Parts) {
            if (!part.Grid) { continue; }

            auto const xf {vo->make_transform(go.world_position(), part)};
            for (auto const& corner : part.Grid->corners()) {
                auto const s {project(xf.to_world(corner))};
                if (s.Z <= 0.0) {
                    behindCamera = true;
                    continue;
                }

                minX     = std::min(minX, s.X);
                maxX     = std::max(maxX, s.X);
                minY     = std::min(minY, s.Y);
                maxY     = std::max(maxY, s.Y);
                minDepth = std::min(minDepth, s.Z);
            }
        }
        if (minDepth == INFINITE_DIST) { return std::nullopt; } // no corner in front of the camera

        rect_i const bbox {{static_cast<i32>(minX), static_cast<i32>(minY)},
                           {static_cast<i32>(maxX - minX) + 1, static_cast<i32>(maxY - minY) + 1}};
        if (!screenRect.intersects(bbox, true)) { return std::nullopt; }

        auto const clampX {[&](i32 v) { return std::clamp(v, 0, buffer.Size.Width); }};
        auto const clampY {[&](i32 v) { return std::clamp(v, 0, buffer.Size.Height); }};

        screen_bounds b {.Left    = clampX(bbox.Position.X),
                         .Right   = clampX(bbox.Position.X + bbox.Size.Width),
                         .Top     = clampY(bbox.Position.Y),
                         .Bottom  = clampY(bbox.Position.Y + bbox.Size.Height),
                         .Nearest = behindCamera ? 0.0 : minDepth};

        for (i32 x {b.Left}; x < b.Right; ++x) { b.MaxWallDist = std::max(b.MaxWallDist, buffer.WallDepth[x]); }

        return b.Nearest < b.MaxWallDist ? std::optional {b} : std::nullopt;
    }};

    // nearest first, so pixels that are already covered reject the objects behind them
    _voxelOrder.clear();
    targets.clear();
    for (auto& o : level.objects()) {
        auto&       go {base_of(o)};
        auto* const vo {go.voxel()};
        if (!vo) { continue; }

        auto const goXY {go.position().xy()};
        go.set_seen(false);

        auto const toObject {goXY - player.Position};
        _voxelOrder.emplace_back(toObject.length_squared(), &go);
    }
    std::ranges::sort(_voxelOrder, [](auto const& a, auto const& b) { return a.first < b.first; });

    std::vector<std::optional<screen_bounds>> screenBounds(_voxelOrder.size());
    std::vector<usize>                        measured;
    for (usize oi {0}; oi < _voxelOrder.size(); ++oi) {
        screenBounds[oi] = measure(*_voxelOrder[oi].second);
        if (screenBounds[oi]) { measured.push_back(oi); }
    }

    // The pixel budget is shared out fairly: an object that fits within an equal share keeps full
    // resolution and hands what it does not use to the rest, so only the big, close objects get coarser.
    auto const area_of {[&](usize oi) { return static_cast<f64>(screenBounds[oi]->area()); }};
    std::ranges::sort(measured, [&](usize a, usize b) { return area_of(a) < area_of(b); }); // smallest first

    std::vector<i32> strides(_voxelOrder.size(), 1);
    f64              remaining {static_cast<f64>(context.Quality.VoxelPixelBudget)};
    for (usize i {0}; i < measured.size(); ++i) {
        f64 const area {area_of(measured[i])};
        f64 const share {std::max(remaining / static_cast<f64>(measured.size() - i), 1.0)};
        i32 const s {area > share ? static_cast<i32>(std::ceil(std::sqrt(area / share))) : 1};

        strides[measured[i]] = s;
        remaining            = std::max(remaining - (area / (static_cast<f64>(s) * static_cast<f64>(s))), 0.0);
    }

    for (usize oi {0}; oi < _voxelOrder.size(); ++oi) {
        auto&       go {*_voxelOrder[oi].second};
        auto const* vo {go.voxel()};

        auto const& bounds {screenBounds[oi]};
        if (!bounds) { continue; }

        // what the effect of the object does to its colors
        static voxel_effect const NO_EFFECT {};

        auto const& fx {vo->Effect ? *vo->Effect : NO_EFFECT};
        auto const  effectTint {fx.Tint.value_or(voxel_effect_tint {})};

        f64 const  fxStrength {fx.tint_strength()};
        f64 const  fxGlow {fxStrength * effectTint.Glow};
        auto const fxTint {effectTint.Color};
        f64 const  fxDissolved {fx.dissolved()};
        bool const fxSweep {fx.Sweep};
        f64 const  fxHeight {fxSweep ? std::max(vo->height(), EPSILON) : 1.0};

        std::optional<point3_d> fxOrigin;
        f64                     fxReach {1.0};
        if (fxSweep && vo->Effect->Sweep->Origin) {
            fxOrigin = vo->from_object(go.world_position(), *vo->Effect->Sweep->Origin);
            fxReach  = std::max(vo->reach(go.world_position(), *fxOrigin), EPSILON);
        }

        auto const [left, right, top, bottom, nearest, maxWallDist] {*bounds};

        auto const edge_len_sq {[&](i32 col) { return camera.ray_dir(col).length_squared(); }};
        f64 const  maxLenSq {std::max(edge_len_sq(bounds->Left), edge_len_sq(right - 1))};
        f64 const  maxSlope {std::max(std::abs(camera.slope_at(top)), std::abs(camera.slope_at(bottom)))};
        f64 const  maxReach {maxWallDist * std::sqrt(maxLenSq + (maxSlope * maxSlope))};

        // every part is traced in its own space
        struct part_view {
            voxel_part const* Part;
            voxel_transform   Xf;
            point3_d          LocalOrigin;
            f64               MaxT;
        };
        std::vector<part_view> views;
        for (auto const& part : vo->Parts) {
            if (!part.Grid) { continue; }

            auto const xf {vo->make_transform(go.world_position(), part)};
            views.push_back({.Part = &part, .Xf = xf, .LocalOrigin = xf.to_local(point3_d::Lift(player.Position, player.EyeZ)), .MaxT = maxReach + vo->world_diagonal(part)});
        }

        i32 const stride {strides[oi]};
        i32 const strideCols {((right - bounds->Left) + stride - 1) / stride};

        std::atomic_bool drawn {false}; // set when a visibly lit pixel of the object was written

        _taskManager.run_parallel([&](par_task const& ctx) {
            bool wrote {false};

            // neighbouring pixels mostly share a cell, so its lights are looked up once for all of them
            std::optional<lit_surface> surface;
            point_i                    surfaceCell {};

            auto const light_at {[&](point_d pos, f64 z, vec3_d const& normal) {
                auto const cell {WorldToCell(pos)};
                if (!surface || cell != surfaceCell) {
                    surface.emplace(context.Level.lighting().surface_in_cell(context.Level.map(), context.Viewer, cell));
                    surfaceCell = cell;
                }
                return surface->at(pos, z, normal);
            }};

            for (isize scol {ctx.Start}; scol < ctx.End; ++scol) {
                i32 const x {static_cast<i32>(PixelIndex(stride, left, scol))};
                if (x >= right) { continue; }

                i32 const xBlockEnd {std::min(x + stride, right)};

                // the whole object is behind the walls in these columns
                f64 blockWall {0.0};
                for (i32 bx {x}; bx < xBlockEnd; ++bx) { blockWall = std::max(blockWall, buffer.WallDepth[bx]); }
                if (nearest >= blockWall) { continue; }

                auto const rayDir2D {camera.ray_dir(x + ((stride - 1) / 2))};

                for (i32 y {top}; y < bottom; y += stride) {
                    // already covered by something nearer than the whole object
                    if (stride == 1 && nearest >= buffer.ObjectDepth[PixelIndex(buffer.Size.Width, x, y)]) { continue; }

                    f64 const  rayDirZ {camera.slope_at(y + (0.5 * stride))};
                    auto const rayDir3D {vec3_d::Lift(rayDir2D, rayDirZ).normalized()};

                    // the nearest hit of any part
                    f64              depth {INFINITE_DIST};
                    voxel_ray_hit    nearestHit {};
                    part_view const* nearestView {nullptr};
                    point3_d         nearestLocal {};
                    point3_d         nearestWorld {};

                    for (auto const& v : views) {
                        auto const localDir {v.Xf.dir_to_local(rayDir3D)};

                        auto const hit {v.Part->Grid->raycast(v.LocalOrigin, localDir, v.MaxT, fxDissolved)};
                        if (!hit.Hit) { continue; }

                        auto const localHitPos {v.LocalOrigin + (localDir * hit.T)};
                        auto const worldHit {v.Xf.to_world(localHitPos)};
                        auto const partDepth {project(worldHit).Z};

                        // blocks are cut to the walls of each of their columns when they are drawn
                        if (partDepth <= 0.0 || partDepth >= blockWall || partDepth >= depth) { continue; }

                        depth        = partDepth;
                        nearestHit   = hit;
                        nearestView  = &v;
                        nearestLocal = localHitPos;
                        nearestWorld = worldHit;
                    }
                    if (!nearestView) { continue; }

                    // only the part in front is shaded
                    f64 const aoFactor {context.Quality.VoxelAo ? nearestView->Part->Grid->face_ao(nearestHit, nearestLocal) : 1.0};

                    // nudged back toward the viewer so that lighting it never looks inside a wall
                    auto const litPos {nearestWorld - (rayDir3D * SURFACE_LIGHT_BIAS)};
                    auto const litPosXY {litPos.xy()};

                    // the direction the hit face points, in the world
                    vec3_d const localNormal {.X = nearestHit.FaceAxis == 0 ? static_cast<f64>(nearestHit.FaceSign) : 0.0,
                                              .Y = nearestHit.FaceAxis == 1 ? static_cast<f64>(nearestHit.FaceSign) : 0.0,
                                              .Z = nearestHit.FaceAxis == 2 ? static_cast<f64>(nearestHit.FaceSign) : 0.0};
                    auto const   normal {Mat3Rotate(nearestView->Xf.Rotation, localNormal)};

                    color base {nearestHit.Color};
                    f64   glow {fxGlow};
                    if (fxSweep) {
                        // by the center of the voxel, so that it changes as a whole
                        auto const center {nearestView->Xf.to_world({.X = nearestHit.Cell.X + 0.5, .Y = nearestHit.Cell.Y + 0.5, .Z = nearestHit.Cell.Z + 0.5})};
                        f64        along {(center.Z - go.world_z()) / fxHeight};
                        if (fxOrigin) {
                            auto const d {center - *fxOrigin};
                            along = std::sqrt(d.dot(d)) / fxReach;
                        }
                        auto const swept {vo->Effect->shade_voxel(base, VoxelNoise(nearestHit.Cell), std::clamp(along, 0.0, 1.0))};
                        base = swept.Color;
                        glow = std::max(glow, swept.Glow);
                    }

                    auto const tint {light_at(litPosXY, litPos.Z, normal) * aoFactor};
                    auto const shade {tint.lerp(COLOR_WHITE, glow)};
                    u32 const  pixelColor {fxStrength > 0.0 ? EffectPixel(base, fxTint, fxStrength, shade) : ApplyTint(base.R, base.G, base.B, shade)};
                    bool const lit {IsVisiblyLit(shade)};

                    i32 const yBlockEnd {std::min(y + stride, bottom)};
                    for (i32 by {y}; by < yBlockEnd; ++by) {
                        for (i32 bx {x}; bx < xBlockEnd; ++bx) {
                            usize const depthIndex {PixelIndex(buffer.Size.Width, bx, by)};
                            if (buffer.is_hidden(bx, depthIndex, depth)) { continue; }

                            buffer.ObjectDepth[depthIndex] = depth;
                            screenBuf[depthIndex]          = pixelColor;
                            if (lit) { wrote = true; }
                        }
                    }
                }
            }

            if (wrote) { drawn.store(true, std::memory_order_relaxed); }
        },
                                  strideCols);

        bool const seen {drawn.load(std::memory_order_relaxed)};
        go.set_seen(seen);
        if (seen) { targets.push_back({.Name = go.name(), .Bounds = *bounds}); }
    }
}
