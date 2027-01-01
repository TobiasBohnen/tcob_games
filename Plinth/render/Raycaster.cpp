// Copyright (c) 2026 Tobias Bohnen
//
// This software is released under the MIT License.
// https://opensource.org/licenses/MIT

#include "Raycaster.hpp"

#include <algorithm>
#include <cmath>
#include <optional>
#include <span>
#include <variant>
#include <vector>

#include "Camera.hpp"
#include "CellWalk.hpp"
#include "Common.hpp"
#include "Decals.hpp"
#include "DrawBuffer.hpp"
#include "Level.hpp"
#include "Lighting.hpp"
#include "Map.hpp"
#include "Player.hpp"
#include "Quality.hpp"
#include "RenderContext.hpp"
#include "Shading.hpp"
#include "Sky.hpp"
#include "TextureCache.hpp"
#include "ViewTransform.hpp"
#include "Walls.hpp"

constexpr f64 MIN_RAY_DIST {1e-4};     // keeps row projection finite for surfaces at the player
constexpr i32 LIGHT_ROW_STEP {4};      // the light along a run of pixels is worked out for every 4th one and blended in between
constexpr f64 CONTACT_SHADOW_WIDTH {0.2};
constexpr f64 CONTACT_SHADOW_STRENGTH {0.45};
constexpr f64 REFLECTION_HEIGHT {1.0}; // floor reflections fade out this far up a wall

// texel of a world coordinate on a texture that repeats once per world unit
static auto WrapTexel(f64 coord, i32 size) -> i32 { return static_cast<i32>(coord * size) & (size - 1); }

// column of the wall texture that a wall hit lands on
static auto WallTexelX(wall_hit const& hit) -> i32 { return std::clamp(static_cast<i32>((1.0 - hit.SegmentT) * static_cast<f64>(WALL_SIZE.Width)), 0, WALL_SIZE.Width - 1); }

// the direction a wall face points, for the light; none for a round face
static auto WallLightNormal(wall_face const& face) -> std::optional<vec3_d>
{
    if (face.Normal == vec_i {}) { return std::nullopt; }
    return vec3_d {.X = static_cast<f64>(face.Normal.X), .Y = static_cast<f64>(face.Normal.Y), .Z = 0.0}.normalized();
}

// row of the wall texture at a height: the texture repeats once per world unit and runs up from its bottom
static auto WallTexelY(f64 height) -> i32 { return (WALL_SIZE.Height - 1) - (static_cast<i32>(std::floor(height * WALL_SIZE.Height)) & (WALL_SIZE.Height - 1)); }

// screen row of a world height seen at a depth, rounded and kept to just outside the screen
static auto ClampedRow(camera const& camera, f64 worldZ, f64 depth, i32 screenHeight) -> i32 { return static_cast<i32>(std::clamp(std::round(camera.row_at(worldZ, std::max(depth, MIN_RAY_DIST))), -1.0, static_cast<f64>(screenHeight) + 1.0)); }

// whether a floor shows in its own glow color, whatever the light
static auto IsSelfLit(cell_surface const& surface) -> bool { return surface.FloorSelfGlow && surface.FloorEmissive > 0.0; }

////////////////////////////////////////////////////////////

// the side of a texel of a see-through wall that a ray meets
enum class texel_side : u8 {
    Face, // the front of the slab
    Wall, // a side of a hole that runs from the front to the back
    Ledge // the bottom or top of a hole
};

// what the columns of one task find out about a cell, so that the next column that crosses it does not do it again
struct cell_cache {
    u8   Walls {0};         // WALL_* of the cells around it, once known
    u8   FloorRisers {0};   // WALL_* of the sides where the floor steps up
    u8   CeilingRisers {0}; // WALL_* of the sides where the ceiling steps down
    bool WallsKnown {false};
    bool Checked {false};   // whether it was looked at for being seen
};

struct raycaster::column_hit {
    struct entry {
        point_i Cell;
        f64     Dist {}; // distance at which the ray entered the cell
    };

    isize    X {};
    point_d  Origin;                // where the ray starts: the player's position
    vec_d    RayDir;
    wall_hit Hit;
    point_i  Cell;                  // cell that was hit
    bool     Void {false};          // the ray left the map: Hit is the map edge, not a wall
    f64      WallBase {};           // world z of the bottom of the wall
    f64      WallTop {};            // world z of the top of the wall
    i32      Top {};                // rows [Top, Bottom) are still undrawn; the spans shrink this window, the wall fills what is left
    i32      Bottom {};
    bool     Masked {false};        // see-through walls are drawn already: what lies behind them leaves their pixels alone

    std::span<entry const> Crossed; // every cell the ray passed through, in order; the last one is the hit cell
    std::span<cell_cache>  Cells;   // by cell, of the whole map

    auto point_at(f64 t) const -> point_d { return Origin + (RayDir * t); }

    // the point at distance t, nudged back toward the open side so that lighting it never looks inside a wall
    auto lit_point_at(f64 t) const -> point_d { return point_at(std::max(t - SURFACE_LIGHT_BIAS, 0.0)); }
};

struct raycaster::cutout_hit {
    cutout_wall const* Wall {nullptr};
    point_i            Cell;
    slab_span          Span;
};

raycaster::raycaster(texture_cache& cache, task_manager& taskManager)
    : _cache {cache}
    , _taskManager {taskManager}
{
}

void raycaster::draw(render_context const& context, draw_buffer& buffer)
{
    // the distance to a flat surface only takes a multiplication with these
    _inverseRowSlopes.resize(static_cast<usize>(buffer.Size.Height));
    for (i32 y {0}; y < buffer.Size.Height; ++y) {
        f64 const slope {-context.Camera.slope_at(y)};
        _inverseRowSlopes[static_cast<usize>(y)] = std::abs(slope) > 1e-9 ? 1.0 / slope : INFINITE_DIST;
    }

    _taskManager.run_parallel([&](par_task const& ctx) {
        draw_columns(context, buffer, static_cast<i32>(ctx.Start), static_cast<i32>(ctx.End));
    },
                              buffer.Size.Width);
}

void raycaster::draw_texel(render_context const& context, draw_buffer& buffer, lit_texel const& texel)
{
    constexpr static f64 DITHER_MIN_DIST_SQ {0.5}; // closer than this, surfaces are drawn smooth

    auto const& player {context.Player};

    auto tint {texel.Light * texel.Shade};
    if (texel.Glow > 0.0) { tint = tint.lerp(texel.GlowColor, texel.Glow); } // glows by itself, not lit by the level

    // columns that are drawn in pairs share a column of the dither pattern
    isize const ditherColumn {context.Quality.HalfColumns ? texel.Column / 2 : texel.Column};

    auto const toSurface {texel.WorldPos - player.Position};
    bool const close {toSurface.length_squared() < DITHER_MIN_DIST_SQ};
    auto const ditheredTint {close || !context.Quality.Dithering ? tint : DitherTint(tint, ditherColumn, texel.Row)};

    u32*        screenBuf {buffer.Pixels.data()};
    usize const idx {PixelIndex(buffer.Size.Width, texel.Column, texel.Row)};
    if (texel.DecalAlpha <= 0.0) {
        CopyPixel(screenBuf, idx, texel.Texture, texel.Offset, ditheredTint);
        return;
    }

    u8 const*     src {texel.Texture + texel.Offset};
    color_d const own {.R = src[0] / 255.0, .G = src[1] / 255.0, .B = src[2] / 255.0};
    screenBuf[idx] = ApplyTint(255, 255, 255, own.lerp(texel.Decal, texel.DecalAlpha) * ditheredTint);
}

void raycaster::draw_columns(render_context const& context, draw_buffer& buffer, i32 columnStart, i32 columnEnd)
{
    auto const& level {context.Level};
    auto const& player {context.Player};
    auto const& map {level.map()};

    if (!context.MapSize.contains(WorldToCell(player.Position))) { return; }

    std::vector<column_hit::entry> crossed;
    crossed.reserve(static_cast<usize>(context.MapSize.Width) + context.MapSize.Height + 2); // a ray cannot cross more cells than this

    std::vector<cell_cache> cells(static_cast<usize>(context.MapSize.area()));

    std::vector<cutout_hit> cutouts;                      // the see-through walls the ray of a column passes, nearest first

    i32 const step {context.Quality.HalfColumns ? 2 : 1}; // how many columns share one ray

    // a pair belongs to the task that has its first column
    for (isize x {columnStart + (columnStart % step)}; x < columnEnd; x += step) {
        auto const rayDir {context.Camera.ray_dir(x)};

        // Walk the cells in order. The first one is the player's own: the ray starts inside it, so its
        // "entry" is distance 0. For every other cell it is where the ray came in.
        cell_walk               walk {player.Position, rayDir};
        std::optional<wall_hit> hitResult;

        auto const intersect {[&](auto&& c) { return c.intersect({walk.cell(), player.Position, rayDir, walk.side(), walk.entry()}); }};

        crossed.clear();
        cutouts.clear();
        for (;;) {
            crossed.push_back({.Cell = walk.cell(), .Dist = walk.entry()});

            auto const& current {map.get_cell(walk.cell())};
            if (auto const* cutout {std::get_if<cutout_wall>(&current)}) {
                // the ray goes on: what is behind shows through the holes
                if (auto const span {cutout->span({walk.cell(), player.Position, rayDir, walk.side(), walk.entry()})}) {
                    cutouts.push_back({.Wall = cutout, .Cell = walk.cell(), .Span = *span});
                }
            } else {
                hitResult = std::visit(intersect, current);
                if (hitResult) { break; }
            }

            walk.advance();
            if (!context.MapSize.contains(walk.cell())) { break; }
        }

        bool const leftMap {!hitResult};
        if (leftMap) {
            hitResult           = wall_hit {};
            hitResult->Distance = walk.entry();
        }

        buffer.WallDepth[x] = hitResult->Distance;

        bool const hitInPlayerCell {crossed.size() == 1};
        auto const prevCell {hitInPlayerCell ? walk.cell() : crossed[crossed.size() - 2].Cell}; // open cell the ray came from
        bool const recessed {hitInPlayerCell || ((hitResult->Distance - crossed.back().Dist) > EPSILON)};
        auto const baseCell {leftMap ? crossed.back().Cell : (recessed ? walk.cell() : prevCell)};
        auto const baseSlope {map.slopes_at(baseCell)};
        auto const hitPoint {player.Position + (rayDir * hitResult->Distance)};

        bool const doubled {step == 2 && x + 1 < buffer.Size.Width};

        auto [top, bottom] {context.View.visible_rows(x)};
        if (doubled) {
            auto const [nextTop, nextBottom] {context.View.visible_rows(x + 1)};
            top    = std::min(top, nextTop);
            bottom = std::max(bottom, nextBottom);
        }

        column_hit col {.X        = x,
                        .Origin   = player.Position,
                        .RayDir   = rayDir,
                        .Hit      = *hitResult,
                        .Cell     = leftMap ? crossed.back().Cell : walk.cell(),
                        .Void     = leftMap,
                        .WallBase = HeightAt(baseSlope.Floor, baseCell, hitPoint),
                        .WallTop  = HeightAt(baseSlope.Ceiling, baseCell, hitPoint),
                        .Top      = top,
                        .Bottom   = bottom,
                        .Crossed  = crossed,
                        .Cells    = cells};

        // the see-through walls come first, so that nothing is shaded behind their solid parts
        if (!cutouts.empty()) {
            col.Masked = true;
            for (i32 y {top}; y < bottom; ++y) { buffer.ObjectDepth[PixelIndex(buffer.Size.Width, x, y)] = INFINITE_DIST; }
            for (auto const& cutout : cutouts) { draw_cutout_column(context, buffer, col, cutout, top, bottom); }
        }

        draw_floor_ceiling_column(context, buffer, col);
        draw_wall_column(context, buffer, col);

        if (doubled) {
            buffer.WallDepth[x + 1] = buffer.WallDepth[x];
            for (i32 y {top}; y < bottom; ++y) {
                usize const from {PixelIndex(buffer.Size.Width, x, y)};
                usize const to {PixelIndex(buffer.Size.Width, x + 1, y)};
                buffer.Pixels[to]      = buffer.Pixels[from];
                buffer.ObjectDepth[to] = buffer.ObjectDepth[from];
            }
        }
    }
}

void raycaster::draw_surface_riser(render_context const& context, draw_buffer& buffer, column_hit& col, bool isFloor, point_i prevCell, point_i cell, f64 t)
{
    auto const& map {context.Level.map()};
    auto const& player {context.Player};
    auto const& camera {context.Camera};
    auto const  prevSlopes {map.slopes_at(prevCell)};
    auto const  slopes {map.slopes_at(cell)};

    auto const edge {col.point_at(t)};
    f64 const  prevZ {HeightAt(isFloor ? prevSlopes.Floor : prevSlopes.Ceiling, prevCell, edge)};
    f64 const  hereZ {HeightAt(isFloor ? slopes.Floor : slopes.Ceiling, cell, edge)};

    // Only draw faces turned toward the player: floor stepping up or ceiling stepping down. Nearly every cell edge has none.
    if ((isFloor ? hereZ - prevZ : prevZ - hereZ) <= MIN_RISER_HEIGHT) { return; }

    auto const surface {map.surface_at(cell)};
    i32 const  texId {isFloor ? surface.FloorTexture : surface.CeilingTexture};
    if (texId == SKY_TEXTURE) { return; }

    u8 const* tex {_cache.texture(texId, 0)};
    if (tex == nullptr) { return; }

    i32 const from {std::max(ClampedRow(camera, std::max(hereZ, prevZ), t, buffer.Size.Height), col.Top)};
    i32 const to {std::min(ClampedRow(camera, std::min(hereZ, prevZ), t, buffer.Size.Height), col.Bottom)};
    if (from >= to) { return; }

    // like a wall, the texture runs left to right as seen from the open side
    bool const alongY {cell.X != prevCell.X};
    bool const mirror {alongY ? cell.X < prevCell.X : cell.Y > prevCell.Y};
    i32 const  texel {WrapTexel(alongY ? edge.Y : edge.X, WALL_SIZE.Width)};
    i32 const  texX {mirror ? (WALL_SIZE.Width - 1) - texel : texel};
    auto const litPos {col.lit_point_at(t)};

    auto const lit {context.Level.lighting().surface_at(map, context.Viewer, litPos)};
    auto const height_at {[&](i32 y) { return player.EyeZ + (camera.slope_at(y) * t); }};

    vec_i const normal {prevCell.X - cell.X, prevCell.Y - cell.Y};
    f64 const   along {alongY ? edge.Y : edge.X};
    auto const  faceDecals {context.Level.decals().on_face(cell, normal, along)};

    light_ramp ramp {from, to - 1, LIGHT_ROW_STEP};
    for (i32 y {from}; y < to; ++y) {
        usize const idx {PixelIndex(buffer.Size.Width, col.X, y)};
        if (col.Masked && buffer.ObjectDepth[idx] < t) { continue; }

        i32 const  texY {WallTexelY(height_at(y))};
        auto const light {ramp.at(y, [&](i32 row) { return lit.at(litPos, height_at(row)); })};

        auto const overlay {context.Level.decals().overlay_at(faceDecals, along, height_at(y), context.Level.time())};

        draw_texel(context, buffer, {.Column = col.X, .Row = y, .Texture = tex, .Offset = TexelOffset(texX, texY, WALL_SIZE.Width), .WorldPos = litPos, .Light = light, .Decal = overlay.Color, .DecalAlpha = overlay.Alpha});
        buffer.ObjectDepth[idx] = t;
    }

    if (isFloor) {
        col.Bottom = std::min(col.Bottom, from);
    } else {
        col.Top = std::max(col.Top, to);
    }
}

void raycaster::draw_flat_surface(render_context const& context, draw_buffer& buffer, column_hit& col, bool isFloor, point_i cell, cell_surface const& surface, f64 tIn, f64 tOut, u32 walls)
{
    auto&       map {context.Level.map()};
    auto const& player {context.Player};
    auto const& camera {context.Camera};
    auto const  slopes {map.slopes_at(cell)};
    auto const& slope {isFloor ? slopes.Floor : slopes.Ceiling};

    i32 const rowFar {ClampedRow(camera, HeightAt(slope, cell, col.point_at(tOut)), tOut, buffer.Size.Height)};

    i32 const from {isFloor ? std::max(rowFar, col.Top) : col.Top};
    i32 const to {isFloor ? col.Bottom : std::min(rowFar, col.Bottom)};
    if (from >= to) { return; }

    u32* screenBuf {buffer.Pixels.data()};

    if (!isFloor && surface.CeilingTexture == SKY_TEXTURE) {
        sky_context const ctx {.Noise         = &_noise,
                               .ProjPlaneDist = context.View.draw_plane_dist(),
                               .ViewPlaneDist = context.View.proj_plane_dist(),
                               .HorizonY      = static_cast<f64>(context.View.axis_y())};
        for (i32 y {from}; y < to; ++y) {
            usize const idx {PixelIndex(buffer.Size.Width, col.X, y)};
            if (col.Masked && buffer.ObjectDepth[idx] < INFINITE_DIST) { continue; }

            screenBuf[idx]          = context.Level.sky().pixel(ctx, y, col.RayDir);
            buffer.ObjectDepth[idx] = INFINITE_DIST;
        }
        col.Top = std::max(col.Top, to);
        return;
    }

    i32 const texId {isFloor ? surface.FloorTexture : surface.CeilingTexture};
    u8 const* tex {_cache.texture(texId, 0)};
    if (tex == nullptr) { return; }

    auto const lit {context.Level.lighting().surface_in_cell(map, context.Viewer, cell)};

    auto const surfaceDecals {context.Level.decals().on_plane(cell, isFloor ? decal_plane::Floor : decal_plane::Ceiling)};

    auto const dp {player.Position - cell};
    auto const [vx, vy] {col.RayDir};

    // Substituting P = origin + t * rayDir into the bilinear cell height yields
    // A*t^2 + (s + B)*t + (C - eyeZ) = 0.
    f64 const  d {slope.BR - slope.BL - slope.TR + slope.TL};
    f64 const  a {d * vx * vy};
    f64 const  b {((slope.TR - slope.TL) * vx) + ((slope.BL - slope.TL) * vy) + (d * ((dp.X * vy) + (dp.Y * vx)))};
    f64 const  c {slope.TL + ((slope.TR - slope.TL) * dp.X) + ((slope.BL - slope.TL) * dp.Y) + (d * dp.X * dp.Y)};
    bool const linear {std::abs(a) < 1e-12};
    bool const flat {linear && b == 0.0};

    // Ray distance t within [tIn, tOut] where the ray for screen row y meets the slope.
    auto const solve_at_row {[&](i32 y) -> f64 {
        if (flat) { return std::clamp((player.EyeZ - c) * _inverseRowSlopes[static_cast<usize>(y)], tIn, tOut); }

        f64 const s {-camera.slope_at(y)}; // downward, the way the surface drops
        f64 const term {s + b};

        if (linear) {
            if (std::abs(term) <= 1e-9) { return tOut; }
            return std::clamp((player.EyeZ - c) / term, tIn, tOut);
        }

        f64 const discriminant {(term * term) - (4.0 * a * (c - player.EyeZ))};
        if (discriminant < 0.0) { return tOut; }

        f64 const sqrtDisc {std::sqrt(discriminant)};
        f64 const t1 {(-term - sqrtDisc) / (2.0 * a)};
        f64 const t2 {(-term + sqrtDisc) / (2.0 * a)};

        auto const gap {[&](f64 r) { return std::max(std::max(tIn - r, r - tOut), 0.0); }};
        return std::clamp(gap(t1) <= gap(t2) ? t1 : t2, tIn, tOut);
    }};

    i32 sampledRow {-1}; // the row the light was last worked out for, and where its ray meets the surface: the drawing loop reaches that row next
    f64 sampledT {0.0};

    auto const light_at_row {[&](i32 y) {
        sampledRow = y;
        sampledT   = solve_at_row(y);

        auto const pos {col.point_at(sampledT)};
        return lit.at(pos, HeightAt(slope, cell, pos));
    }};

    bool const selfLit {isFloor && IsSelfLit(surface)};
    auto const glowColor {ToColorD(surface.FloorGlowColor)};
    u8 const*  wallTexPtr {isFloor && !col.Void && surface.FloorReflectivity > 0.0 ? _cache.texture(col.Hit.Texture, 0) : nullptr};

    // how far up the wall the floor mirrors at distance t
    auto const reflected_height {[&](f64 t, point_d const& pos) {
        f64 const z {HeightAt(slope, cell, pos)};
        return std::max(z - col.WallBase + ((player.EyeZ - z) * ((col.Hit.Distance / std::max(t, MIN_RAY_DIST)) - 1.0)), 0.0);
    }};

    f64 const  reflectionLimit {std::min(REFLECTION_HEIGHT, col.WallTop - col.WallBase)};
    auto const wallPos {col.point_at(col.Hit.Distance)};

    std::optional<lit_surface> wallLit;
    if (wallTexPtr != nullptr) { wallLit.emplace(context.Level.lighting().surface_in_cell(map, context.Viewer, WorldToCell(wallPos))); }

    light_ramp wallRamp {from, to - 1, LIGHT_ROW_STEP};
    auto const wall_light_at_row {[&](i32 y) {
        f64 const t {solve_at_row(y)};
        return wallLit->at(wallPos, col.WallBase + std::min(reflected_height(t, col.point_at(t)), reflectionLimit));
    }};

    light_ramp ramp {from, to - 1, LIGHT_ROW_STEP};
    for (i32 y {from}; y < to; ++y) {
        usize const pxIdx {PixelIndex(buffer.Size.Width, col.X, y)};
        // covered for sure if it is nearer than anything this surface can reach
        if (col.Masked && buffer.ObjectDepth[pxIdx] < tIn) { continue; }

        auto const light {ramp.at(y, light_at_row)};
        f64 const  t {y == sampledRow ? sampledT : solve_at_row(y)};
        if (col.Masked && buffer.ObjectDepth[pxIdx] < t) { continue; }

        auto const pos {col.point_at(t)};
        i32 const  texX {WrapTexel(pos.X, WALL_SIZE.Width)};
        i32 const  texY {WrapTexel(pos.Y, WALL_SIZE.Height)};

        auto const overlay {context.Level.decals().overlay_at(surfaceDecals, pos.X, pos.Y, context.Level.time())};

        draw_texel(context, buffer, {.Column = col.X, .Row = y, .Texture = tex, .Offset = TexelOffset(texX, texY, WALL_SIZE.Width), .WorldPos = pos, .Light = light, .Glow = selfLit ? surface.FloorEmissive : 0.0, .GlowColor = glowColor, .Decal = overlay.Color, .DecalAlpha = overlay.Alpha});
        buffer.ObjectDepth[pxIdx] = t;

        u32& pixel {screenBuf[pxIdx]};

        if (context.Quality.ContactShadows && !selfLit && (walls != 0 || (col.Hit.Distance - t) < CONTACT_SHADOW_WIDTH)) {
            f64 const fx {pos.X - cell.X};
            f64 const fy {pos.Y - cell.Y};

            f64 dist {std::max(col.Hit.Distance - t, 0.0)};
            if ((walls & WALL_W) != 0) { dist = std::min(dist, fx); }
            if ((walls & WALL_E) != 0) { dist = std::min(dist, 1.0 - fx); }
            if ((walls & WALL_N) != 0) { dist = std::min(dist, fy); }
            if ((walls & WALL_S) != 0) { dist = std::min(dist, 1.0 - fy); }

            auto const corner {[&](u32 bit, u32 sideA, u32 sideB, f64 cx, f64 cy) {
                if ((walls & bit) != 0 && (walls & (sideA | sideB)) == 0) {
                    dist = std::min(dist, std::hypot(fx - cx, fy - cy));
                }
            }};
            corner(WALL_NW, WALL_N, WALL_W, 0.0, 0.0);
            corner(WALL_NE, WALL_N, WALL_E, 1.0, 0.0);
            corner(WALL_SW, WALL_S, WALL_W, 0.0, 1.0);
            corner(WALL_SE, WALL_S, WALL_E, 1.0, 1.0);

            if (dist < CONTACT_SHADOW_WIDTH) {
                f64 const shd {1.0 - (dist / CONTACT_SHADOW_WIDTH)};
                pixel = BlendPixel(pixel, 0xFF000000u, OcclusionShade(CONTACT_SHADOW_STRENGTH * shd * shd, light));
            }
        }

        if (wallLit) {
            f64 const height {reflected_height(t, pos)};
            if (height < reflectionLimit) {
                i32 const wallTexX {WallTexelX(col.Hit)};
                i32 const wallTexY {WallTexelY(height)};
                i32 const wallSrc {TexelOffset(wallTexX, wallTexY, WALL_SIZE.Width)};

                auto const wallTint {wallRamp.at(y, wall_light_at_row)};
                auto const ditheredTint {context.Quality.Dithering ? DitherTint(wallTint, context.Quality.HalfColumns ? col.X / 2 : col.X, y) : wallTint};
                u32 const  reflected {ApplyTint(wallTexPtr[wallSrc + 0], wallTexPtr[wallSrc + 1], wallTexPtr[wallSrc + 2], ditheredTint)};

                pixel = BlendPixel(pixel, reflected, surface.FloorReflectivity * (1.0 - (height / REFLECTION_HEIGHT)));
            }
        }
    }

    if (isFloor) {
        col.Bottom = std::min(col.Bottom, from);
    } else {
        col.Top = std::max(col.Top, to);
    }
}

void raycaster::draw_floor_ceiling_column(render_context const& context, draw_buffer& buffer, column_hit& col)
{
    auto&       map {context.Level.map()};
    usize const count {col.Crossed.size()};

    for (usize i {0}; i < count; ++i) {
        f64 const  t0 {col.Crossed[i].Dist};
        bool const isLast {i + 1 == count};

        if (isLast && (col.Hit.Distance - t0) <= EPSILON) { break; }

        f64 const t1 {isLast ? col.Hit.Distance : col.Crossed[i + 1].Dist};
        if (t1 <= t0) { continue; }

        auto const cell {col.Crossed[i].Cell};
        auto const surface {map.surface_at(cell)};
        auto const slopes {map.slopes_at(cell)};

        i32 const bottomBefore {col.Bottom};
        i32 const topBefore {col.Top};

        if (i > 0) {
            auto const prevCell {col.Crossed[i - 1].Cell};
            draw_surface_riser(context, buffer, col, true, prevCell, cell, t0);
            draw_surface_riser(context, buffer, col, false, prevCell, cell, t0);
        }

        auto& known {col.Cells[PixelIndex(context.MapSize.Width, cell.X, cell.Y)]};

        u32 walls {0};
        if (context.Quality.ContactShadows) {
            if (!known.WallsKnown) {
                known.Walls         = map.wall_sides(cell);
                known.FloorRisers   = map.riser_sides(cell, true);
                known.CeilingRisers = map.riser_sides(cell, false);
                known.WallsKnown    = true;
            }
            walls = known.Walls;
        }

        draw_flat_surface(context, buffer, col, true, cell, surface, t0, t1, walls | known.FloorRisers);
        draw_flat_surface(context, buffer, col, false, cell, surface, t0, t1, walls | known.CeilingRisers);

        // whether the cell is lit does not depend on the column, so the first column to draw some of it tells for all of them
        if ((col.Bottom < bottomBefore || col.Top > topBefore) && !known.Checked) {
            known.Checked = true;

            point_d const center {cell.X + 0.5, cell.Y + 0.5};
            f64 const     midZ {(HeightAt(slopes.Floor, cell, center) + HeightAt(slopes.Ceiling, cell, center)) * 0.5};
            if (IsSelfLit(surface) || IsVisiblyLit(context.accumulate_light(center, midZ, cell))) {
                map.mark_visible(cell);
            }
        }
    }

    auto const litPos {col.lit_point_at(col.Hit.Distance)};
    if (!col.Void && col.Top < col.Bottom && IsVisiblyLit(context.accumulate_light(litPos, (col.WallBase + col.WallTop) * 0.5, WorldToCell(litPos)))) {
        map.mark_visible(col.Cell);
    }
}

void raycaster::draw_wall_column(render_context const& context, draw_buffer& buffer, column_hit const& col)
{
    constexpr static f64 CORNER_WIDTH {0.25}; // world units from an inside corner
    constexpr static f64 CORNER_STRENGTH {0.6};

    auto const& hit {col.Hit};

    if (col.Top >= col.Bottom) { return; }

    if (col.Void) {
        u32 const voidPixel {PackABGR(0, 0, 0)};
        for (i32 y {col.Top}; y < col.Bottom; ++y) {
            usize const idx {PixelIndex(buffer.Size.Width, col.X, y)};
            if (col.Masked && buffer.ObjectDepth[idx] < hit.Distance) { continue; }

            buffer.Pixels[idx]      = voidPixel;
            buffer.ObjectDepth[idx] = hit.Distance;
        }
        return;
    }

    auto const* tex {_cache.texture(hit.Texture, 0)};
    if (tex == nullptr) { return; }

    auto&       map {context.Level.map()};
    auto const& camera {context.Camera};

    f64 const dist {std::max(hit.Distance, MIN_RAY_DIST)};
    f64 const rowsPerUnit {context.View.draw_plane_dist() / dist};
    f64 const wallBottomRow {std::round(camera.row_at(col.WallBase, dist))};

    i32 const texX {WallTexelX(hit)};
    f64 const texStep {static_cast<f64>(WALL_SIZE.Height) / rowsPerUnit};
    f64       texPos {static_cast<f64>(WALL_SIZE.Height) + ((static_cast<f64>(col.Top) - wallBottomRow) * texStep)};

    auto const surfacePos {col.lit_point_at(hit.Distance)};
    auto const normal {WallLightNormal(hit.Face)};

    auto const lit {context.Level.lighting().surface_at(map, context.Viewer, surfacePos)};
    auto const height_at {[&](i32 y) { return std::max(col.WallBase, std::min(col.WallBase + ((wallBottomRow - y) / rowsPerUnit), col.WallTop)); }};

    // darken near inside corners of normal walls: where the neighbouring cell along the wall is solid
    f64 cornerShade {1.0};
    if (context.Quality.ContactShadows && map.is_normal_wall(col.Cell)) {
        bool const xFace {hit.Face.Normal.X != 0};
        auto const hitPoint {col.point_at(hit.Distance)};
        f64 const  frac {std::clamp((xFace ? hitPoint.Y - col.Cell.Y : hitPoint.X - col.Cell.X), 0.0, 1.0)};
        auto const open {col.Cell + hit.Face.Normal};
        auto const lowStep {xFace ? vec_i {0, -1} : vec_i {-1, 0}};

        for (i32 sign : {1, -1}) {
            f64 const edgeDist {sign == 1 ? frac : 1.0 - frac};
            if (edgeDist >= CORNER_WIDTH) { continue; }

            auto const neighbor {open + (lowStep * sign)};
            if (!map.is_normal_wall(neighbor)) { continue; }

            f64 const t {1.0 - (edgeDist / CORNER_WIDTH)};
            cornerShade *= 1.0 - (CORNER_STRENGTH * t * t);
        }
    }

    auto const faceDecals {context.Level.decals().on_face(col.Cell, hit.Face.Normal, hit.Face.Along)};

    light_ramp ramp {col.Top, col.Bottom - 1, LIGHT_ROW_STEP};
    for (i32 y {col.Top}; y < col.Bottom; y++) {
        i32 const texY {static_cast<i32>(std::floor(texPos)) & (WALL_SIZE.Height - 1)};
        texPos += texStep;

        usize const idx {PixelIndex(buffer.Size.Width, col.X, y)};
        if (col.Masked && buffer.ObjectDepth[idx] < hit.Distance) { continue; }

        auto const light {ramp.at(y, [&](i32 row) { return lit.at(surfacePos, height_at(row), normal); })};
        f64 const  shade {1.0 - OcclusionShade(1.0 - cornerShade, light)};

        auto const overlay {context.Level.decals().overlay_at(faceDecals, hit.Face.Along, height_at(y), context.Level.time())};

        draw_texel(context, buffer, {.Column = col.X, .Row = y, .Texture = tex, .Offset = TexelOffset(texX, texY, WALL_SIZE.Width), .WorldPos = surfacePos, .Light = light, .Shade = shade, .Decal = overlay.Color, .DecalAlpha = overlay.Alpha});
        buffer.ObjectDepth[idx] = hit.Distance;
    }
}

// The holes go straight through the slab, so for every pixel the ray is walked over the texels of the part of it that lies inside,
// until it meets a solid one. Where the ray gets through, the pixel is left to what is behind the slab, which is drawn afterwards.
void raycaster::draw_cutout_column(render_context const& context, draw_buffer& buffer, column_hit const& col, cutout_hit const& cutout, i32 top, i32 bottom)
{
    constexpr static f64 SIDE_SHADE {0.6};  // the sides of the holes that face along the wall
    constexpr static f64 LEDGE_SHADE {0.8}; // and those that face up or down

    auto const* tex {_cache.texture(cutout.Wall->Texture, 0)};
    if (tex == nullptr) { return; }

    auto&       map {context.Level.map()};
    auto const& player {context.Player};
    auto const& camera {context.Camera};
    auto const [tIn, tOut, entryNormal] {cutout.Span};

    auto const slopes {map.slopes_at(cutout.Cell)};
    auto const frontPoint {col.point_at(tIn)};
    f64 const  floorZ {HeightAt(slopes.Floor, cutout.Cell, frontPoint)};
    f64 const  ceilingZ {HeightAt(slopes.Ceiling, cutout.Cell, frontPoint)};

    i32 const from {std::max(std::min(ClampedRow(camera, ceilingZ, tIn, buffer.Size.Height), ClampedRow(camera, ceilingZ, tOut, buffer.Size.Height)), top)};
    i32 const to {std::min(std::max(ClampedRow(camera, floorZ, tIn, buffer.Size.Height), ClampedRow(camera, floorZ, tOut, buffer.Size.Height)) + 1, bottom)};
    if (from >= to) { return; }

    bool const isNS {cutout.Wall->Orientation == cutout_wall::orientation::BlocksNorthSouth};
    bool const entersFace {isNS ? entryNormal.Y != 0 : entryNormal.X != 0};

    // the texture runs along the wall with the world, so it is the same from both sides
    f64 const crossStart {isNS ? player.Position.X - cutout.Cell.X : player.Position.Y - cutout.Cell.Y};
    f64 const crossDir {isNS ? col.RayDir.X : col.RayDir.Y};

    // how deep in the slab the ray is, from the side that is turned to the player
    f64 const leafStart {isNS ? player.Position.Y - cutout.Cell.Y : player.Position.X - cutout.Cell.X};
    f64 const leafDir {isNS ? col.RayDir.Y : col.RayDir.X};
    f64 const front {0.5 - (std::copysign(cutout.Wall->Thickness, leafDir) * 0.5)};

    // lit like the face that is turned to the player
    vec3_d const normal {isNS ? vec3_d {.X = 0.0, .Y = col.RayDir.Y > 0.0 ? -1.0 : 1.0, .Z = 0.0}
                              : vec3_d {.X = col.RayDir.X > 0.0 ? -1.0 : 1.0, .Y = 0.0, .Z = 0.0}};
    auto const   litPos {col.lit_point_at(tIn)};
    auto const   lit {context.Level.lighting().surface_at(map, context.Viewer, litPos)};
    auto const   light_at_row {[&](i32 row) { return lit.at(litPos, std::clamp(player.EyeZ + (camera.slope_at(row) * tIn), floorZ, ceilingZ), normal); }};

    // the column of texels the ray meets on the front is the same for every row
    i32 const frontU {std::clamp(static_cast<i32>(std::floor((crossStart + (crossDir * tIn)) * WALL_SIZE.Width)), 0, WALL_SIZE.Width - 1)};

    auto const texel_at {[&](i32 tu, i32 tv) { return TexelOffset(tu & (WALL_SIZE.Width - 1), (WALL_SIZE.Height - 1) - (tv & (WALL_SIZE.Height - 1)), WALL_SIZE.Width); }};

    light_ramp ramp {from, to - 1, LIGHT_ROW_STEP};
    auto const draw_solid {[&](i32 y, usize idx, i32 offset, f64 t, f64 shade) {
        draw_texel(context, buffer, {.Column = col.X, .Row = y, .Texture = tex, .Offset = offset, .WorldPos = col.point_at(t), .Light = ramp.at(y, light_at_row), .Shade = shade});
        buffer.ObjectDepth[idx] = t;
    }};

    for (i32 y {from}; y < to; ++y) {
        usize const idx {PixelIndex(buffer.Size.Width, col.X, y)};
        if (tIn >= buffer.ObjectDepth[idx]) { continue; } // a nearer slab is in the way

        f64 const slope {camera.slope_at(y)};

        // most pixels meet a solid part of the front, which needs no walk through the slab
        if (entersFace) {
            f64 const z {player.EyeZ + (slope * tIn)};
            if (z >= floorZ && z <= ceilingZ) {
                i32 const offset {texel_at(frontU, static_cast<i32>(std::floor(z * WALL_SIZE.Height)))};
                if (!IsMagenta(tex, offset)) {
                    draw_solid(y, idx, offset, tIn, 1.0);
                    continue;
                }
            }
        }

        // the part of the ray that is inside the slab and between floor and ceiling
        f64 t {tIn};
        f64 end {tOut};
        if (slope != 0.0) {
            f64 const atFloor {(floorZ - player.EyeZ) / slope};
            f64 const atCeiling {(ceilingZ - player.EyeZ) / slope};
            t   = std::max(t, std::min(atFloor, atCeiling));
            end = std::min(end, std::max(atFloor, atCeiling));
        } else if (player.EyeZ < floorZ || player.EyeZ > ceilingZ) {
            continue;
        }
        if (t >= end) { continue; }

        // the texel the ray is in, along the wall (u) and up (v), and where it gets to the next one
        f64 const uStart {(crossStart + (crossDir * t)) * WALL_SIZE.Width};
        f64 const vStart {(player.EyeZ + (slope * t)) * WALL_SIZE.Height};
        f64 const uSpeed {crossDir * WALL_SIZE.Width};
        f64 const vSpeed {slope * WALL_SIZE.Height};

        i32 u {std::clamp(static_cast<i32>(std::floor(uStart)), 0, WALL_SIZE.Width - 1)};
        i32 v {static_cast<i32>(std::floor(vStart))};

        f64 const uDelta {uSpeed != 0.0 ? std::abs(1.0 / uSpeed) : INFINITE_DIST};
        f64 const vDelta {vSpeed != 0.0 ? std::abs(1.0 / vSpeed) : INFINITE_DIST};
        f64       uNext {uSpeed != 0.0 ? t + (((uSpeed > 0.0 ? u + 1.0 : u) - uStart) / uSpeed) : INFINITE_DIST};
        f64       vNext {vSpeed != 0.0 ? t + (((vSpeed > 0.0 ? v + 1.0 : v) - vStart) / vSpeed) : INFINITE_DIST};

        i32 const uStep {uSpeed > 0.0 ? 1 : -1};
        i32 const vStep {vSpeed > 0.0 ? 1 : -1};

        texel_side side {entersFace ? texel_side::Face : texel_side::Wall};
        for (;;) {
            i32 offset {texel_at(u, v)};
            if (!IsMagenta(tex, offset)) {
                f64 shade {1.0};
                if (side != texel_side::Face) {
                    bool const ledge {side == texel_side::Ledge};
                    shade = ledge ? LEDGE_SHADE : SIDE_SHADE;

                    // the texture bends around the edge: on the side of a hole it goes on from the nearer face into the solid part,
                    // which looks the same from both sides of the wall
                    f64 const inside {std::clamp((leafStart + (leafDir * t) - front) * std::copysign(1.0, leafDir), 0.0, cutout.Wall->Thickness)};
                    i32 const depth {static_cast<i32>(std::min(inside, cutout.Wall->Thickness - inside) * WALL_SIZE.Width)};

                    i32 const bent {ledge ? texel_at(u, v + (vStep * depth)) : texel_at(u + (uStep * depth), v)};
                    if (!IsMagenta(tex, bent)) { offset = bent; } // a part thinner than the slab is deep keeps its edge
                }

                draw_solid(y, idx, offset, t, shade);
                break;
            }

            if (uNext < vNext) {
                t = uNext;
                u += uStep;
                uNext += uDelta;
                side = texel_side::Wall;
                if (u < 0 || u >= WALL_SIZE.Width) { break; }
            } else {
                t = vNext;
                v += vStep;
                vNext += vDelta;
                side = texel_side::Ledge;
            }
            if (t >= end) { break; }
        }
    }
}
