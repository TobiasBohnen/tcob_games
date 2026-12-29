// Copyright (c) 2026 Tobias Bohnen
//
// This software is released under the MIT License.
// https://opensource.org/licenses/MIT

#include "Raycaster.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <optional>
#include <span>
#include <utility>
#include <variant>
#include <vector>

#include "Camera.hpp"
#include "CellWalk.hpp"
#include "Common.hpp"
#include "Decals.hpp"
#include "Level.hpp"
#include "LevelObject.hpp"
#include "Lighting.hpp"
#include "Map.hpp"
#include "Player.hpp"
#include "Quality.hpp"
#include "Shading.hpp"
#include "Sky.hpp"
#include "TextureCache.hpp"
#include "Voxel.hpp"
#include "Walls.hpp"

constexpr f64 MIN_RAY_DIST {1e-4};     // keeps row projection finite for surfaces at the player
constexpr i32 LIGHT_ROW_STEP {4};      // the light along a run of pixels is worked out for every 4th one and blended in between
constexpr f64 CONTACT_SHADOW_WIDTH {0.2};
constexpr f64 CONTACT_SHADOW_STRENGTH {0.45};
constexpr f64 REFLECTION_HEIGHT {1.0}; // floor reflections fade out this far up a wall

// byte offset of a texel in a texture that is `width` texels wide
static auto TexelOffset(i32 x, i32 y, i32 width) -> i32 { return (x + (y * width)) * TEXTURE_BPP; }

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

static auto IsWithinPlayerLight(player const& player, point_i cell) -> bool
{
    f64 const  range {player.Settings.LightRange};
    auto const toCell {point_d {cell.X + 0.5, cell.Y + 0.5} - player.Position};
    return toCell.length_squared() <= range * range;
}

// whether a floor shows in its own glow color, whatever the light
static auto IsSelfLit(cell_surface const& surface) -> bool { return surface.FloorSelfGlow && surface.FloorEmissive > 0.0; }

////////////////////////////////////////////////////////////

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

    std::span<entry const> Crossed; // every cell the ray passed through, in order; the last one is the hit cell
    std::span<cell_cache>  Cells;   // by cell, of the whole map

    auto point_at(f64 t) const -> point_d { return Origin + (RayDir * t); }

    // the point at distance t, nudged back toward the open side so that lighting it never looks inside a wall
    auto lit_point_at(f64 t) const -> point_d { return point_at(std::max(t - SURFACE_LIGHT_BIAS, 0.0)); }
};

raycaster::raycaster(texture_cache& cache)
    : _cache {cache}
    , _taskManager {locate_service<task_manager>()}
{
}

auto raycaster::draw(level& level, player const& player) -> std::span<u32>
{
    update_view(player.Pitch, player.roll_angle());
    std::fill_n(_objectDepthBuffer.begin(), _screenSize.area(), INFINITE_DIST);

    i32 const screenCenterY {_axisY + static_cast<i32>(player.bob_amount() * _pitchCos)};

    frame frame {.Level   = level,
                 .MapSize = level.map().size(),
                 .Player  = player,
                 .Camera  = {player, _screenSize.Width, _outputSize.Width * _pitchCos, _drawPlaneDist, screenCenterY},
                 .Viewer  = MakeViewer(player.Position, player.EyeZ, player.Settings.LightRange, player.Settings.LightIntensity)};

    _taskManager.run_parallel([&](par_task const& ctx) {
        draw_columns(frame, static_cast<i32>(ctx.Start), static_cast<i32>(ctx.End));
    },
                              _screenSize.Width);

    draw_sprites(frame);
    draw_voxel_objects(frame);
    draw_motes(frame);
    draw_particles(frame);
    draw_beams(frame);

    std::span<u32> result {_screen.data(), static_cast<usize>(_outputSize.area())};
    if (_pitchSin != 0.0 || _rollSin != 0.0) {
        apply_view();
        std::erase_if(_targets, [&](screen_target& target) {
            auto const bounds {to_output(target.Bounds)};
            if (bounds) { target.Bounds = *bounds; }
            return !bounds;
        });
        result = _output;
    }

    u32 const weight {static_cast<u32>(std::clamp(_quality.SoftPixels, 0.0, 1.0) * 256.0)};
    if (weight == 0) { return result; }

    // from the drawing into the buffer that does not hold it
    u32 const*  src {result.data()};
    u32*        dst {src == _screen.data() ? _output.data() : _screen.data()};
    isize const width {_outputSize.Width};
    isize const lastRow {_outputSize.Height - 1};

    _taskManager.run_parallel([&](par_task const& ctx) {
        for (isize y {ctx.Start}; y < ctx.End; ++y) {
            SoftenRow(dst + (y * width), src + (std::max<isize>(y - 1, 0) * width), src + (y * width), src + (std::min(y + 1, lastRow) * width), width, weight);
        }
    },
                              _outputSize.Height);

    return {dst, result.size()};
}

void raycaster::set_quality(quality_settings const& quality, f64 projPlaneDist)
{
    _quality = quality;

    _outputSize    = _quality.Resolution;
    _screenSize    = _outputSize;
    _projPlaneDist = projPlaneDist;
    _drawPlaneDist = projPlaneDist;

    _screen.assign(static_cast<usize>(_screenSize.area()), 0);
    _output.assign(static_cast<usize>(_outputSize.area()), 0);
    _wallDepthBuffer.assign(static_cast<usize>(_screenSize.Width), 0.0);
    _objectDepthBuffer.assign(static_cast<usize>(_screenSize.area()), 0.0);
}

void raycaster::update_view(f64 pitch, f64 roll)
{
    _pitchCos = std::cos(pitch);
    _pitchSin = pitch == 0.0 ? 0.0 : std::sin(pitch);
    _rollCos  = std::cos(roll);
    _rollSin  = roll == 0.0 ? 0.0 : std::sin(roll);

    f64 halfWidth {_outputSize.Width / 2.0};
    f64 halfHeight {_outputSize.Height / 2.0};
    if (_rollSin != 0.0) {
        // a turned picture reaches as far as its corners in every direction
        halfWidth = halfHeight = std::hypot(halfWidth, halfHeight);
    }

    _drawPlaneDist = _projPlaneDist * _pitchCos;

    f64 const f {_drawPlaneDist};
    f64 const edge {halfHeight / _projPlaneDist};

    auto const height {[&](f64 y) { return ((y * _pitchCos) + _pitchSin) / (_pitchCos - (y * _pitchSin)); }};
    auto const stretch {[&](f64 y) { return 1.0 / (_pitchCos - (y * _pitchSin)); }};

    f64 const above {f * std::max(height(edge), height(-edge))};
    f64 const below {f * -std::min(height(edge), height(-edge))};
    f64 const reach {halfWidth * _pitchCos * std::max(stretch(edge), stretch(-edge))};

    constexpr f64 ROUNDING {1e-6}; // keeps exact sizes from growing by a row
    _axisY = static_cast<i32>(std::ceil(above - ROUNDING));

    _screenSize.Width  = 2 * static_cast<i32>(std::ceil(reach - ROUNDING));
    _screenSize.Height = _axisY + std::max(static_cast<i32>(std::ceil(below - ROUNDING)), 0);

    usize const area {static_cast<usize>(_screenSize.area())};
    if (_screen.size() < area) {
        _screen.resize(area);
        _objectDepthBuffer.resize(area);
    }
    if (_wallDepthBuffer.size() < static_cast<usize>(_screenSize.Width)) { _wallDepthBuffer.resize(static_cast<usize>(_screenSize.Width)); }

    f64 const w {_outputSize.Width / 2.0};
    f64 const h {_outputSize.Height / 2.0};
    _viewCorners = {view_source(-w, h), view_source(w, h), view_source(w, -h), view_source(-w, -h)};
}

// the point of the drawing that is shown at the given offset from the center of the picture
auto raycaster::view_source(f64 right, f64 up) const -> point_d
{
    f64 const y {((up * _rollCos) - (right * _rollSin)) / _projPlaneDist};
    f64 const stretch {1.0 / std::max(_pitchCos - (y * _pitchSin), EPSILON)};
    return {(_screenSize.Width / 2.0) + (((right * _rollCos) + (up * _rollSin)) * _pitchCos * stretch),
            static_cast<f64>(_axisY) - (_drawPlaneDist * (((y * _pitchCos) + _pitchSin) * stretch))};
}

// the rows [first, second) of a column of the drawing that end up in the picture
auto raycaster::visible_rows(isize column) const -> std::pair<i32, i32>
{
    // one column of margin on both sides
    f64 const left {static_cast<f64>(column) - 1.0};
    f64 const right {static_cast<f64>(column) + 2.0};

    f64 top {INFINITE_DIST};
    f64 bottom {-INFINITE_DIST};
    for (usize i {0}; i < _viewCorners.size(); ++i) {
        auto const a {_viewCorners[i]};
        auto const b {_viewCorners[(i + 1) % _viewCorners.size()]};
        if (std::max(a.X, b.X) < left || std::min(a.X, b.X) > right) { continue; }

        // the part of the edge that runs through the column
        f64 from {0.0};
        f64 to {1.0};
        if (a.X != b.X) {
            f64 const atLeft {(left - a.X) / (b.X - a.X)};
            f64 const atRight {(right - a.X) / (b.X - a.X)};
            from = std::clamp(std::min(atLeft, atRight), 0.0, 1.0);
            to   = std::clamp(std::max(atLeft, atRight), 0.0, 1.0);
        }

        f64 const y0 {helper::lerp(a.Y, b.Y, from)};
        f64 const y1 {helper::lerp(a.Y, b.Y, to)};
        top    = std::min({top, y0, y1});
        bottom = std::max({bottom, y0, y1});
    }

    if (top > bottom) { return {0, 0}; }

    return {std::clamp(static_cast<i32>(std::floor(top)) - 1, 0, _screenSize.Height),
            std::clamp(static_cast<i32>(std::ceil(bottom)) + 1, 0, _screenSize.Height)};
}

void raycaster::apply_view()
{
    constexpr i32 SPAN {16};       // the source is exact every this many pixels and stepped in between
    constexpr f64 FIXED {65536.0}; // 16.16

    f64 const halfOutW {_outputSize.Width / 2.0};
    f64 const halfOutH {_outputSize.Height / 2.0};
    i32 const lastRow {_screenSize.Height - 1};
    i32 const lastCol {_screenSize.Width - 1};
    i32 const span {_rollSin == 0.0 ? _outputSize.Width : SPAN}; // without roll, a row of the picture is a row of the drawing

    u32 const* screenBuf {_screen.data()};
    u32*       outputBuf {_output.data()};

    _taskManager.run_parallel([&](par_task const& ctx) {
        for (isize v {ctx.Start}; v < ctx.End; ++v) {
            f64 const up {halfOutH - (static_cast<f64>(v) + 0.5)};
            u32*      dst {outputBuf + PixelIndex(_outputSize.Width, 0, v)};

            auto start {view_source(0.5 - halfOutW, up)};
            for (i32 first {0}; first < _outputSize.Width; first += span) {
                i32 const  count {std::min(span, _outputSize.Width - first)};
                auto const end {view_source(first + count + 0.5 - halfOutW, up)};

                i32       col {static_cast<i32>(start.X * FIXED)};
                i32       row {static_cast<i32>(start.Y * FIXED)};
                i32 const colStep {static_cast<i32>((end.X - start.X) * FIXED / count)};
                i32 const rowStep {static_cast<i32>((end.Y - start.Y) * FIXED / count)};

                for (i32 u {first}; u < first + count; ++u) {
                    dst[u] = screenBuf[PixelIndex(_screenSize.Width, std::clamp(col >> 16, 0, lastCol), std::clamp(row >> 16, 0, lastRow))];
                    col += colStep;
                    row += rowStep;
                }

                start = end;
            }
        }
    },
                              _outputSize.Height);
}

// where a rectangle of the drawing lands on the picture
auto raycaster::to_output(screen_bounds const& bounds) const -> std::optional<screen_bounds>
{
    f64 const f {_projPlaneDist};

    f64 left {INFINITE_DIST};
    f64 right {-INFINITE_DIST};
    f64 top {INFINITE_DIST};
    f64 bottom {-INFINITE_DIST};
    for (auto const& [px, py] : {std::pair {bounds.Left, bounds.Top}, std::pair {bounds.Right, bounds.Top}, std::pair {bounds.Left, bounds.Bottom}, std::pair {bounds.Right, bounds.Bottom}}) {
        f64 const side {(px - (_screenSize.Width / 2.0)) / _drawPlaneDist};
        f64 const rise {(_axisY - py) / _drawPlaneDist};
        f64 const depth {std::max(_pitchCos + (rise * _pitchSin), EPSILON)};

        f64 const level {f * side / depth};
        f64 const lift {f * ((rise * _pitchCos) - _pitchSin) / depth};
        f64 const x {(_outputSize.Width / 2.0) + (level * _rollCos) - (lift * _rollSin)};
        f64 const y {(_outputSize.Height / 2.0) - (level * _rollSin) - (lift * _rollCos)};
        left   = std::min(left, x);
        right  = std::max(right, x);
        top    = std::min(top, y);
        bottom = std::max(bottom, y);
    }

    screen_bounds result {bounds};
    result.Left   = std::clamp(static_cast<i32>(std::floor(left)), 0, _outputSize.Width);
    result.Right  = std::clamp(static_cast<i32>(std::ceil(right)), 0, _outputSize.Width);
    result.Top    = std::clamp(static_cast<i32>(std::floor(top)), 0, _outputSize.Height);
    result.Bottom = std::clamp(static_cast<i32>(std::ceil(bottom)), 0, _outputSize.Height);

    if (result.Right <= result.Left || result.Bottom <= result.Top) { return std::nullopt; } // only in the part of the drawing that the picture does not show

    return result;
}

auto raycaster::accumulate_light(frame const& frame, point_d const& surfacePos, f64 surfaceZ, point_i cell, std::optional<vec3_d> const& normal) const -> color_d
{
    return frame.Level.lighting().surface_in_cell(frame.Level.map(), frame.Viewer, cell).at(surfacePos, surfaceZ, normal);
}

auto raycaster::is_hidden(isize column, usize pixel, f64 depth) const -> bool
{
    return depth >= _wallDepthBuffer[column] || depth >= _objectDepthBuffer[pixel];
}

void raycaster::draw_texel(frame const& frame, lit_texel const& texel)
{
    constexpr static f64 DITHER_MIN_DIST_SQ {0.5}; // closer than this, surfaces are drawn smooth

    auto const& player {frame.Player};

    auto tint {texel.Light * texel.Shade};
    if (texel.Glow > 0.0) { tint = tint.lerp(texel.GlowColor, texel.Glow); } // glows by itself, not lit by the level

    auto const toSurface {texel.WorldPos - player.Position};
    bool const close {toSurface.length_squared() < DITHER_MIN_DIST_SQ};
    auto const ditheredTint {close || !_quality.Dithering ? tint : DitherTint(tint, texel.Column, texel.Row)};

    u32*        screenBuf {_screen.data()};
    usize const idx {PixelIndex(_screenSize.Width, texel.Column, texel.Row)};
    if (texel.DecalAlpha <= 0.0) {
        CopyPixel(screenBuf, idx, texel.Texture, texel.Offset, ditheredTint);
        return;
    }

    u8 const*     src {texel.Texture + texel.Offset};
    color_d const own {.R = src[0] / 255.0, .G = src[1] / 255.0, .B = src[2] / 255.0};
    screenBuf[idx] = ApplyTint(255, 255, 255, own.lerp(texel.Decal, texel.DecalAlpha) * ditheredTint);
}

void raycaster::draw_columns(frame const& frame, i32 columnStart, i32 columnEnd)
{
    auto const& level {frame.Level};
    auto const& player {frame.Player};
    auto const& map {level.map()};

    if (!frame.MapSize.contains(WorldToCell(player.Position))) { return; }

    std::vector<column_hit::entry> crossed;
    crossed.reserve(static_cast<usize>(frame.MapSize.Width) + frame.MapSize.Height + 2); // a ray cannot cross more cells than this

    std::vector<cell_cache> cells(static_cast<usize>(frame.MapSize.area()));

    for (isize x {columnStart}; x < columnEnd; x++) {
        auto const rayDir {frame.Camera.ray_dir(x)};

        // Walk the cells in order. The first one is the player's own: the ray starts inside it, so its
        // "entry" is distance 0. For every other cell it is where the ray came in.
        cell_walk               walk {player.Position, rayDir};
        std::optional<wall_hit> hitResult;

        auto const intersect {[&](auto&& c) { return c.intersect({walk.cell(), player.Position, rayDir, walk.side(), walk.entry()}); }};

        crossed.clear();
        for (;;) {
            crossed.push_back({.Cell = walk.cell(), .Dist = walk.entry()});

            hitResult = std::visit(intersect, map.get_cell(walk.cell()));
            if (hitResult) { break; }

            walk.advance();
            if (!frame.MapSize.contains(walk.cell())) { break; }
        }

        bool const leftMap {!hitResult};
        if (leftMap) {
            hitResult           = wall_hit {};
            hitResult->Distance = walk.entry();
        }

        _wallDepthBuffer[x] = hitResult->Distance;

        bool const hitInPlayerCell {crossed.size() == 1};
        auto const prevCell {hitInPlayerCell ? walk.cell() : crossed[crossed.size() - 2].Cell}; // open cell the ray came from
        bool const recessed {hitInPlayerCell || ((hitResult->Distance - crossed.back().Dist) > EPSILON)};
        auto const baseCell {leftMap ? crossed.back().Cell : (recessed ? walk.cell() : prevCell)};
        auto const baseSlope {map.slopes_at(baseCell)};
        auto const hitPoint {player.Position + (rayDir * hitResult->Distance)};

        auto const [top, bottom] {visible_rows(x)};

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

        draw_floor_ceiling_column(frame, col);
        draw_wall_column(frame, col);
    }
}

void raycaster::draw_surface_riser(frame const& frame, column_hit& col, bool isFloor, point_i prevCell, point_i cell, f64 t)
{
    auto const& map {frame.Level.map()};
    auto const& player {frame.Player};
    auto const& camera {frame.Camera};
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

    i32 const from {std::max(ClampedRow(camera, std::max(hereZ, prevZ), t, _screenSize.Height), col.Top)};
    i32 const to {std::min(ClampedRow(camera, std::min(hereZ, prevZ), t, _screenSize.Height), col.Bottom)};
    if (from >= to) { return; }

    // like a wall, the texture runs left to right as seen from the open side
    bool const alongY {cell.X != prevCell.X};
    bool const mirror {alongY ? cell.X < prevCell.X : cell.Y > prevCell.Y};
    i32 const  texel {WrapTexel(alongY ? edge.Y : edge.X, WALL_SIZE.Width)};
    i32 const  texX {mirror ? (WALL_SIZE.Width - 1) - texel : texel};
    auto const litPos {col.lit_point_at(t)};

    auto const lit {frame.Level.lighting().surface_at(map, frame.Viewer, litPos)};
    auto const height_at {[&](i32 y) { return player.EyeZ + (camera.slope_at(y) * t); }};

    vec_i const normal {prevCell.X - cell.X, prevCell.Y - cell.Y};
    f64 const   along {alongY ? edge.Y : edge.X};
    auto const  faceDecals {frame.Level.decals().on_face(cell, normal, along)};

    light_ramp ramp {from, to - 1, LIGHT_ROW_STEP};
    for (i32 y {from}; y < to; ++y) {
        i32 const  texY {WallTexelY(height_at(y))};
        auto const light {ramp.at(y, [&](i32 row) { return lit.at(litPos, height_at(row)); })};

        auto const overlay {frame.Level.decals().overlay_at(faceDecals, along, height_at(y), frame.Level.time())};

        draw_texel(frame, {.Column = col.X, .Row = y, .Texture = tex, .Offset = TexelOffset(texX, texY, WALL_SIZE.Width), .WorldPos = litPos, .Light = light, .Decal = overlay.Color, .DecalAlpha = overlay.Alpha});
        _objectDepthBuffer[PixelIndex(_screenSize.Width, col.X, y)] = t;
    }

    if (isFloor) {
        col.Bottom = std::min(col.Bottom, from);
    } else {
        col.Top = std::max(col.Top, to);
    }
}

void raycaster::draw_flat_surface(frame const& frame, column_hit& col, bool isFloor, point_i cell, cell_surface const& surface, f64 tIn, f64 tOut, u32 walls)
{
    auto&       map {frame.Level.map()};
    auto const& player {frame.Player};
    auto const& camera {frame.Camera};
    auto const  slopes {map.slopes_at(cell)};
    auto const& slope {isFloor ? slopes.Floor : slopes.Ceiling};

    i32 const rowFar {ClampedRow(camera, HeightAt(slope, cell, col.point_at(tOut)), tOut, _screenSize.Height)};

    i32 const from {isFloor ? std::max(rowFar, col.Top) : col.Top};
    i32 const to {isFloor ? col.Bottom : std::min(rowFar, col.Bottom)};
    if (from >= to) { return; }

    u32* screenBuf {_screen.data()};

    if (!isFloor && surface.CeilingTexture == SKY_TEXTURE) {
        sky_context const ctx {.Noise         = &_noise,
                               .ProjPlaneDist = _drawPlaneDist,
                               .ViewPlaneDist = _projPlaneDist,
                               .HorizonY      = static_cast<f64>(_axisY)};
        for (i32 y {from}; y < to; ++y) {
            screenBuf[PixelIndex(_screenSize.Width, col.X, y)] = frame.Level.sky().pixel(ctx, y, col.RayDir);
        }
        col.Top = std::max(col.Top, to);
        return;
    }

    i32 const texId {isFloor ? surface.FloorTexture : surface.CeilingTexture};
    u8 const* tex {_cache.texture(texId, 0)};
    if (tex == nullptr) { return; }

    auto const lit {frame.Level.lighting().surface_in_cell(map, frame.Viewer, cell)};

    auto const surfaceDecals {frame.Level.decals().on_plane(cell, isFloor ? decal_plane::Floor : decal_plane::Ceiling)};

    auto const dp {player.Position - cell};
    auto const [vx, vy] {col.RayDir};

    // Substituting P = origin + t * rayDir into the bilinear cell height yields
    // A*t^2 + (s + B)*t + (C - eyeZ) = 0.
    f64 const  d {slope.BR - slope.BL - slope.TR + slope.TL};
    f64 const  a {d * vx * vy};
    f64 const  b {((slope.TR - slope.TL) * vx) + ((slope.BL - slope.TL) * vy) + (d * ((dp.X * vy) + (dp.Y * vx)))};
    f64 const  c {slope.TL + ((slope.TR - slope.TL) * dp.X) + ((slope.BL - slope.TL) * dp.Y) + (d * dp.X * dp.Y)};
    bool const linear {std::abs(a) < 1e-12};

    // Ray distance t within [tIn, tOut] where the ray for screen row y meets the slope.
    auto const solve_at_row {[&](i32 y) -> f64 {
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
    if (wallTexPtr != nullptr) { wallLit.emplace(frame.Level.lighting().surface_in_cell(map, frame.Viewer, WorldToCell(wallPos))); }

    light_ramp wallRamp {from, to - 1, LIGHT_ROW_STEP};
    auto const wall_light_at_row {[&](i32 y) {
        f64 const t {solve_at_row(y)};
        return wallLit->at(wallPos, col.WallBase + std::min(reflected_height(t, col.point_at(t)), reflectionLimit));
    }};

    light_ramp ramp {from, to - 1, LIGHT_ROW_STEP};
    for (i32 y {from}; y < to; ++y) {
        auto const light {ramp.at(y, light_at_row)};
        f64 const  t {y == sampledRow ? sampledT : solve_at_row(y)};
        auto const pos {col.point_at(t)};

        i32 const   texX {WrapTexel(pos.X, WALL_SIZE.Width)};
        i32 const   texY {WrapTexel(pos.Y, WALL_SIZE.Height)};
        usize const pxIdx {PixelIndex(_screenSize.Width, col.X, y)};

        auto const overlay {frame.Level.decals().overlay_at(surfaceDecals, pos.X, pos.Y, frame.Level.time())};

        draw_texel(frame, {.Column = col.X, .Row = y, .Texture = tex, .Offset = TexelOffset(texX, texY, WALL_SIZE.Width), .WorldPos = pos, .Light = light, .Glow = selfLit ? surface.FloorEmissive : 0.0, .GlowColor = glowColor, .Decal = overlay.Color, .DecalAlpha = overlay.Alpha});
        _objectDepthBuffer[pxIdx] = t;

        u32& pixel {screenBuf[pxIdx]};

        if (_quality.ContactShadows && !selfLit && (walls != 0 || (col.Hit.Distance - t) < CONTACT_SHADOW_WIDTH)) {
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
                auto const ditheredTint {_quality.Dithering ? DitherTint(wallTint, col.X, y) : wallTint};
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

void raycaster::draw_floor_ceiling_column(frame const& frame, column_hit& col)
{
    auto&       map {frame.Level.map()};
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
            draw_surface_riser(frame, col, true, prevCell, cell, t0);
            draw_surface_riser(frame, col, false, prevCell, cell, t0);
        }

        auto& known {col.Cells[PixelIndex(frame.MapSize.Width, cell.X, cell.Y)]};

        u32 walls {0};
        if (_quality.ContactShadows) {
            if (!known.WallsKnown) {
                known.Walls         = map.wall_sides(cell);
                known.FloorRisers   = map.riser_sides(cell, true);
                known.CeilingRisers = map.riser_sides(cell, false);
                known.WallsKnown    = true;
            }
            walls = known.Walls;
        }

        draw_flat_surface(frame, col, true, cell, surface, t0, t1, walls | known.FloorRisers);
        draw_flat_surface(frame, col, false, cell, surface, t0, t1, walls | known.CeilingRisers);

        // whether the cell is lit does not depend on the column, so the first column to draw some of it tells for all of them
        if ((col.Bottom < bottomBefore || col.Top > topBefore) && !known.Checked) {
            known.Checked = true;

            point_d const center {cell.X + 0.5, cell.Y + 0.5};
            f64 const     midZ {(HeightAt(slopes.Floor, cell, center) + HeightAt(slopes.Ceiling, cell, center)) * 0.5};
            if (IsSelfLit(surface) || IsVisiblyLit(accumulate_light(frame, center, midZ, cell))) {
                map.mark_visible(cell);
            }
        }
    }

    auto const litPos {col.lit_point_at(col.Hit.Distance)};
    if (!col.Void && col.Top < col.Bottom && IsVisiblyLit(accumulate_light(frame, litPos, (col.WallBase + col.WallTop) * 0.5, WorldToCell(litPos)))) {
        map.mark_visible(col.Cell);
    }
}

void raycaster::draw_wall_column(frame const& frame, column_hit const& col)
{
    constexpr static f64 CORNER_WIDTH {0.25}; // world units from an inside corner
    constexpr static f64 CORNER_STRENGTH {0.6};

    auto const& hit {col.Hit};

    if (col.Top >= col.Bottom) { return; }

    if (col.Void) {
        u32 const voidPixel {PackABGR(0, 0, 0)};
        for (i32 y {col.Top}; y < col.Bottom; ++y) {
            usize const idx {PixelIndex(_screenSize.Width, col.X, y)};
            _screen[idx]            = voidPixel;
            _objectDepthBuffer[idx] = hit.Distance;
        }
        return;
    }

    auto const* tex {_cache.texture(hit.Texture, 0)};
    if (tex == nullptr) { return; }

    auto&       map {frame.Level.map()};
    auto const& camera {frame.Camera};

    f64 const dist {std::max(hit.Distance, MIN_RAY_DIST)};
    f64 const rowsPerUnit {_drawPlaneDist / dist};
    f64 const wallBottomRow {std::round(camera.row_at(col.WallBase, dist))};

    i32 const texX {WallTexelX(hit)};
    f64 const texStep {static_cast<f64>(WALL_SIZE.Height) / rowsPerUnit};
    f64       texPos {static_cast<f64>(WALL_SIZE.Height) + ((static_cast<f64>(col.Top) - wallBottomRow) * texStep)};

    auto const surfacePos {col.lit_point_at(hit.Distance)};
    auto const normal {WallLightNormal(hit.Face)};

    auto const lit {frame.Level.lighting().surface_at(map, frame.Viewer, surfacePos)};
    auto const height_at {[&](i32 y) { return std::max(col.WallBase, std::min(col.WallBase + ((wallBottomRow - y) / rowsPerUnit), col.WallTop)); }};

    // darken near inside corners of normal walls: where the neighbouring cell along the wall is solid
    f64 cornerShade {1.0};
    if (_quality.ContactShadows && map.is_normal_wall(col.Cell)) {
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

    auto const faceDecals {frame.Level.decals().on_face(col.Cell, hit.Face.Normal, hit.Face.Along)};

    light_ramp ramp {col.Top, col.Bottom - 1, LIGHT_ROW_STEP};
    for (i32 y {col.Top}; y < col.Bottom; y++) {
        i32 const texY {static_cast<i32>(std::floor(texPos)) & (WALL_SIZE.Height - 1)};
        texPos += texStep;

        auto const light {ramp.at(y, [&](i32 row) { return lit.at(surfacePos, height_at(row), normal); })};
        f64 const  shade {1.0 - OcclusionShade(1.0 - cornerShade, light)};

        auto const overlay {frame.Level.decals().overlay_at(faceDecals, hit.Face.Along, height_at(y), frame.Level.time())};

        draw_texel(frame, {.Column = col.X, .Row = y, .Texture = tex, .Offset = TexelOffset(texX, texY, WALL_SIZE.Width), .WorldPos = surfacePos, .Light = light, .Shade = shade, .Decal = overlay.Color, .DecalAlpha = overlay.Alpha});
        _objectDepthBuffer[PixelIndex(_screenSize.Width, col.X, y)] = hit.Distance;
    }
}

void raycaster::draw_sprites(frame const& frame)
{
    auto&       level {frame.Level};
    auto const& player {frame.Player};

    rect_i const screenRect {point_i::Zero, _screenSize};

    u32* screenBuf {_screen.data()};
    for (auto& o : level.objects()) {
        auto&       go {base_of(o)};
        auto const* spr {go.sprite()};
        if (!spr) { continue; }

        go.set_seen(false);
        auto const goXY {go.position().xy()};

        auto const p {frame.Camera.project(goXY)};
        if (p.Depth <= 0) { continue; }
        f64 const depth {p.Depth};

        i32 const    spriteScreenX {static_cast<i32>(p.ScreenX)};
        auto const   spriteSize {spr->screen_size(p.Scale)};
        rect_i const spriteRect {point_i {spriteScreenX - (spriteSize.Width / 2),
                                          static_cast<i32>(frame.Camera.screen_y(go.world_z(), p)) - spriteSize.Height},
                                 spriteSize};
        if (!screenRect.intersects(spriteRect, true)) { continue; }

        point_i const drawStart {std::max(spriteRect.left(), 0), std::max(spriteRect.top(), 0)};
        point_i const drawEnd {std::min(spriteRect.right(), _screenSize.Width), std::min(spriteRect.bottom(), _screenSize.Height)};

        i32 const   facing {spr->facing_index(goXY, player.Position)};
        auto const* tex {_cache.texture(spr->Texture, facing)};
        auto const  texSize {_cache.texture_size(spr->Texture, facing)};

        f64 const texStepY {static_cast<f64>(texSize.Height) / spriteSize.Height};
        f64 const texPosYStart {(drawStart.Y - spriteRect.top()) * texStepY};

        auto const spriteCell {WorldToCell(goXY)};
        auto       spriteTint {accumulate_light(frame, goXY, go.world_z(), spriteCell)};
        if (spr->Glow > 0.0) {
            if (auto const light {world_light(o)}) { spriteTint = spriteTint.lerp(light->Color, spr->Glow); }
        }
        bool const inLight {IsVisiblyLit(spriteTint)};

        for (i32 x {drawStart.X}; x < drawEnd.X; ++x) {
            if (depth >= _wallDepthBuffer[x]) { continue; }

            i32 const texX {std::clamp(((x - spriteRect.left()) * texSize.Width) / spriteSize.Width, 0, texSize.Width - 1)};
            f64       texPos {texPosYStart};

            for (i32 y {drawStart.Y}; y < drawEnd.Y; ++y) {
                i32 const texY {std::clamp(static_cast<i32>(texPos), 0, texSize.Height - 1)};
                texPos += texStepY;

                usize const idx {PixelIndex(_screenSize.Width, x, y)};
                if (depth >= _objectDepthBuffer[idx]) { continue; }

                i32 const texOffset {TexelOffset(texX, texY, texSize.Width)};
                if (IsMagenta(tex, texOffset)) { continue; }

                _objectDepthBuffer[idx] = depth;
                if (inLight) { go.set_seen(true); }
                CopyPixel(screenBuf, idx, tex, texOffset, spriteTint);
            }
        }
    }
}

void raycaster::draw_voxel_objects(frame const& frame)
{
    level&        level {frame.Level};
    player const& player {frame.Player};
    auto const&   camera {frame.Camera};

    // screen x, screen y and depth of a world point; depth is 0 for anything not safely in front of the camera
    auto const project {[&](point3_d const& world) -> point3_d {
        auto const p {camera.project(world.xy())};
        if (p.Depth <= EPSILON) { return {}; }

        return {.X = p.ScreenX, .Y = camera.screen_y(world.Z, p), .Z = p.Depth};
    }};

    rect_i const screenRect {point_i::Zero, _screenSize};
    u32*         screenBuf {_screen.data()};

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

        auto const clampX {[&](i32 v) { return std::clamp(v, 0, _screenSize.Width); }};
        auto const clampY {[&](i32 v) { return std::clamp(v, 0, _screenSize.Height); }};

        screen_bounds b {.Left    = clampX(bbox.Position.X),
                         .Right   = clampX(bbox.Position.X + bbox.Size.Width),
                         .Top     = clampY(bbox.Position.Y),
                         .Bottom  = clampY(bbox.Position.Y + bbox.Size.Height),
                         .Nearest = behindCamera ? 0.0 : minDepth};

        for (i32 x {b.Left}; x < b.Right; ++x) { b.MaxWallDist = std::max(b.MaxWallDist, _wallDepthBuffer[x]); }

        return b.Nearest < b.MaxWallDist ? std::optional {b} : std::nullopt;
    }};

    // nearest first, so pixels that are already covered reject the objects behind them
    _voxelOrder.clear();
    _targets.clear();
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
    f64              remaining {static_cast<f64>(_quality.VoxelPixelBudget)};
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
                    surface.emplace(frame.Level.lighting().surface_in_cell(frame.Level.map(), frame.Viewer, cell));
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
                for (i32 bx {x}; bx < xBlockEnd; ++bx) { blockWall = std::max(blockWall, _wallDepthBuffer[bx]); }
                if (nearest >= blockWall) { continue; }

                auto const rayDir2D {camera.ray_dir(x + ((stride - 1) / 2))};

                for (i32 y {top}; y < bottom; y += stride) {
                    // already covered by something nearer than the whole object
                    if (stride == 1 && nearest >= _objectDepthBuffer[PixelIndex(_screenSize.Width, x, y)]) { continue; }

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
                    f64 const aoFactor {_quality.VoxelAo ? nearestView->Part->Grid->face_ao(nearestHit, nearestLocal) : 1.0};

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
                            usize const depthIndex {PixelIndex(_screenSize.Width, bx, by)};
                            if (is_hidden(bx, depthIndex, depth)) { continue; }

                            _objectDepthBuffer[depthIndex] = depth;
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
        if (seen) { _targets.push_back({.Name = go.name(), .Bounds = *bounds}); }
    }
}

void raycaster::draw_motes(frame const& frame)
{
    constexpr static f64 MIN_LIGHT {0.04}; // motes in less light than this are skipped

    auto const& level {frame.Level};
    auto const& map {level.map()};
    auto const& player {frame.Player};
    auto const& camera {frame.Camera};

    static auto frac {[](f64 v) -> f64 { return v - std::floor(v); }};

    f64 const t {seconds {level.time()}.count()};
    f64 const lightRange {player.Settings.LightRange};

    i32 const  reach {static_cast<i32>(std::ceil(lightRange))};
    auto const center {WorldToCell(player.Position)};
    u32*       screenBuf {_screen.data()};

    for (i32 cy {center.Y - reach}; cy <= center.Y + reach; ++cy) {
        for (i32 cx {center.X - reach}; cx <= center.X + reach; ++cx) {
            point_i const cell {cx, cy};
            if (!frame.MapSize.contains(cell) || map.is_normal_wall(cell) || !IsWithinPlayerLight(player, cell)) { continue; }

            auto const& motes {level.motes_at(cell)};
            if (motes.Count == 0) { continue; }

            // skip cells that are entirely behind the player or outside the view cone
            {
                auto const c {camera.project({cx + 0.5, cy + 0.5})};
                f64 const  slack {(0.7072 + motes.Drift + motes.Size) * camera.max_shift_per_unit()}; // cell half-diagonal, drift and mote size
                if (c.Depth < -slack || std::abs(c.Lateral) > (c.Depth * camera.lateral_limit()) + (2.0 * slack)) { continue; }
            }

            auto const slopes {map.slopes_at(cell)};
            auto const lit {level.lighting().surface_in_cell(map, frame.Viewer, cell)};

            for (u32 i {0}; i < motes.Count; ++i) {
                point_d const pos {cx + frac(HashUnit(cx, cy, i, 3) + (motes.Wind.X * t)) + (motes.Drift * std::sin((t * motes.DriftSpeed) + (HashUnit(cx, cy, i, 5) * TAU))),
                                   cy + frac(HashUnit(cx, cy, i, 4) + (motes.Wind.Y * t)) + (motes.Drift * std::sin((t * motes.DriftSpeed * 0.8) + (HashUnit(cx, cy, i, 6) * TAU)))};

                // falls (or rises) and wraps inside the height band
                f64 const fall {HashUnit(cx, cy, i, 7) - (t * motes.FallSpeed * (1.0 + (motes.SpeedJitter * ((2.0 * HashUnit(cx, cy, i, 8)) - 1.0))))};
                f64 const floorZ {HeightAt(slopes.Floor, cell, pos)};
                f64 const ceilZ {HeightAt(slopes.Ceiling, cell, pos)};
                f64 const z {std::min(floorZ + motes.MinHeight + (frac(fall) * (motes.MaxHeight - motes.MinHeight)), ceilZ)};

                auto const p {camera.project(pos)};
                f64 const  depth {p.Depth};
                if (depth <= 0.05) { continue; }

                i32 const sx {static_cast<i32>(std::floor(p.ScreenX))};
                i32 const sy {static_cast<i32>(std::floor(camera.screen_y(z, p)))};

                i32 const widthPx {std::max(1, static_cast<i32>(std::round(motes.Size * p.Scale)))};
                i32 const lengthPx {std::max(widthPx, static_cast<i32>(std::round(motes.Length * p.Scale)))};
                i32 const left {sx - (widthPx / 2)};
                if (left >= _screenSize.Width || left + widthPx <= 0 || sy - lengthPx >= _screenSize.Height || sy < 0) { continue; }

                auto tint {lit.at(pos, z)};
                tint = tint.lerp(COLOR_WHITE, motes.Emissive);
                if (!IsVisiblyLit(tint, MIN_LIGHT)) { continue; }

                f64 twinkle {1.0};
                if (motes.Twinkle > 0.0) {
                    f64 const pulse {0.5 + (0.5 * std::sin((t * motes.TwinkleSpeed * TAU * (0.5 + HashUnit(cx, cy, i, 9))) + (HashUnit(cx, cy, i, 10) * TAU)))};
                    twinkle = 1.0 - (motes.Twinkle * pulse);
                }

                auto base {COLOR_WHITE};
                if (!motes.Colors.empty()) {
                    f64 const   pick {HashUnit(cx, cy, i, 11) * static_cast<f64>(motes.Colors.size() - 1)};
                    usize const lo {static_cast<usize>(pick)};
                    usize const hi {std::min(lo + 1, motes.Colors.size() - 1)};
                    f64 const   mix {pick - static_cast<f64>(lo)};
                    auto const& c0 {motes.Colors[lo]};
                    auto const& c1 {motes.Colors[hi]};
                    base = c0.lerp(c1, mix);
                }

                f64 const fade {1.0 - std::min(depth / lightRange, 1.0)};
                u32 const moteColor {ApplyTint(255, 255, 255, base * tint)};

                for (i32 py {std::max(sy - lengthPx + 1, 0)}; py <= std::min(sy, _screenSize.Height - 1); ++py) {
                    f64 const trail {lengthPx > widthPx ? 1.0 - (static_cast<f64>(sy - py) / lengthPx) : 1.0};
                    f64 const alpha {motes.Alpha * fade * twinkle * trail};

                    for (i32 px {std::max(left, 0)}; px < std::min(left + widthPx, _screenSize.Width); ++px) {
                        usize const idx {PixelIndex(_screenSize.Width, px, py)};
                        if (is_hidden(px, idx, depth)) { continue; }

                        screenBuf[idx] = motes.Additive ? AddPixel(screenBuf[idx], moteColor, alpha) : BlendPixel(screenBuf[idx], moteColor, alpha);
                    }
                }
            }
        }
    }
}

void raycaster::draw_particles(frame const& frame)
{
    constexpr static f64 NEAR_DEPTH {0.05};

    auto const& camera {frame.Camera};
    auto const& store {frame.Level.particles()};
    u32*        screenBuf {_screen.data()};

    for (auto const& p : store.all()) {
        auto const proj {camera.project(p.Position.xy())};
        f64 const  depth {proj.Depth};
        if (depth <= NEAR_DEPTH) { continue; }

        auto const& style {store.style(p.Style)};
        f64 const   t {p.Age / p.Life};

        i32 const sizePx {std::max(1, static_cast<i32>(std::round(helper::lerp(style.SizeStart, style.SizeEnd, t) * proj.Scale)))};
        i32 const left {static_cast<i32>(std::floor(proj.ScreenX)) - (sizePx / 2)};
        i32 const top {static_cast<i32>(std::floor(camera.screen_y(p.Position.Z, proj))) - (sizePx / 2)};
        if (left >= _screenSize.Width || left + sizePx <= 0 || top >= _screenSize.Height || top + sizePx <= 0) { continue; }

        f64 const alpha {helper::lerp(style.AlphaStart, style.AlphaEnd, t)};
        u32 const pixelColor {ApplyTint(255, 255, 255, style.ColorStart.lerp(style.ColorEnd, t))};

        for (i32 py {std::max(top, 0)}; py < std::min(top + sizePx, _screenSize.Height); ++py) {
            for (i32 px {std::max(left, 0)}; px < std::min(left + sizePx, _screenSize.Width); ++px) {
                usize const idx {PixelIndex(_screenSize.Width, px, py)};
                if (is_hidden(px, idx, depth)) { continue; }

                screenBuf[idx] = style.Additive ? AddPixel(screenBuf[idx], pixelColor, alpha) : BlendPixel(screenBuf[idx], pixelColor, alpha);
            }
        }
    }
}

void raycaster::draw_beams(frame const& frame)
{
    constexpr static f64 NEAR_DEPTH {0.05};
    constexpr static f64 MIN_PIXEL_RADIUS {0.75}; // a beam is never thinner than this many pixels, so far away it does not break up

    // a beam, clipped to the front of the camera and projected
    struct beam_view {
        light_beam Beam;
        point3_d   Start;
        vec3_d     Segment;
        f64        SegmentLenSq {};
        color_d    Base;
        f64        NearestDepth {};
        f64        Pad {}; // how far the glow reaches around its line on screen
        f64        Ax {}, Ay {}, Bx {}, By {};
        i32        Left {}, Right {};
    };

    auto const& player {frame.Player};
    auto const& camera {frame.Camera};

    std::vector<beam_view> views;
    for (auto const& go : frame.Level.objects()) {
        auto const placed {world_beam(go)};
        if (!placed) { continue; }

        auto const& beam {*placed};

        // the part of the beam in front of the camera
        auto a {beam.Start};
        auto b {beam.End};

        f64 const depthA {camera.project(a.xy()).Depth};
        f64 const depthB {camera.project(b.xy()).Depth};
        if (depthA <= NEAR_DEPTH && depthB <= NEAR_DEPTH) { continue; }
        if (depthA <= NEAR_DEPTH) {
            a = a + ((b - a) * ((NEAR_DEPTH - depthA) / (depthB - depthA)));
        } else if (depthB <= NEAR_DEPTH) {
            b = b + ((a - b) * ((NEAR_DEPTH - depthB) / (depthA - depthB)));
        }

        auto const seg {b - a};
        f64 const  segLenSq {seg.length_squared()};
        if (segLenSq < EPSILON * EPSILON) { continue; }

        // where it lands on screen
        auto const pa {camera.project(a.xy())};
        auto const pb {camera.project(b.xy())};

        beam_view view {.Beam         = beam,
                        .Start        = a,
                        .Segment      = seg,
                        .SegmentLenSq = segLenSq,
                        .Base         = beam.Color,
                        .NearestDepth = std::min(pa.Depth, pb.Depth),
                        .Pad          = (beam.Radius * std::max(pa.Scale, pb.Scale)) + (2.0 * MIN_PIXEL_RADIUS),
                        .Ax           = pa.ScreenX,
                        .Ay           = camera.screen_y(a.Z, pa),
                        .Bx           = pb.ScreenX,
                        .By           = camera.screen_y(b.Z, pb)};
        view.Left  = std::clamp(static_cast<i32>(std::floor(std::min(view.Ax, view.Bx) - view.Pad)), 0, _screenSize.Width);
        view.Right = std::clamp(static_cast<i32>(std::ceil(std::max(view.Ax, view.Bx) + view.Pad)), 0, _screenSize.Width);
        if (view.Left < view.Right) { views.push_back(view); }
    }
    if (views.empty()) { return; }

    i32 const left {std::ranges::min(views, {}, &beam_view::Left).Left};
    i32 const right {std::ranges::max(views, {}, &beam_view::Right).Right};

    u32*       screenBuf {_screen.data()};
    auto const eye {point3_d::Lift(player.Position, player.EyeZ)};

    _taskManager.run_parallel([&](par_task const& ctx) {
        for (i32 x {left + static_cast<i32>(ctx.Start)}; x < left + static_cast<i32>(ctx.End); ++x) {
            auto const rayDir2D {camera.ray_dir(x)};

            for (auto const& v : views) {
                if (x < v.Left || x >= v.Right) { continue; }
                if (v.NearestDepth >= _wallDepthBuffer[x]) { continue; } // the whole beam is behind the wall of this column

                // the rows of this column that the beam's line crosses, give or take its width
                f64 yFrom {std::min(v.Ay, v.By) - v.Pad};
                f64 yTo {std::max(v.Ay, v.By) + v.Pad};
                if (std::abs(v.Bx - v.Ax) > EPSILON) {
                    f64 const  slope {std::abs(v.By - v.Ay) / std::abs(v.Bx - v.Ax)};
                    auto const line_y {[&](f64 sx) { return v.Ay + (std::clamp((sx - v.Ax) / (v.Bx - v.Ax), 0.0, 1.0) * (v.By - v.Ay)); }};
                    f64 const  half {v.Pad * std::sqrt(1.0 + (slope * slope))};
                    yFrom = std::min(line_y(x), line_y(x + 1.0)) - half;
                    yTo   = std::max(line_y(x), line_y(x + 1.0)) + half;
                }

                i32 const top {std::max(static_cast<i32>(std::floor(yFrom)), 0)};
                i32 const bottom {std::min(static_cast<i32>(std::ceil(yTo)), _screenSize.Height)};

                for (i32 y {top}; y < bottom; ++y) {
                    // the view ray of this pixel: its parameter is the depth, as in the depth buffers
                    vec3_d const dir {.X = rayDir2D.X, .Y = rayDir2D.Y, .Z = camera.slope_at(y + 0.5)};

                    // the point of the beam nearest to the ray, then the point of the ray nearest to that
                    auto const toEye {eye - v.Start};
                    f64 const  dd {dir.dot(dir)};
                    f64 const  ds {dir.dot(v.Segment)};
                    f64 const  de {dir.dot(toEye)};
                    f64 const  se {v.Segment.dot(toEye)};
                    f64 const  denom {(dd * v.SegmentLenSq) - (ds * ds)};

                    f64 const along {denom > 1e-9 * dd * v.SegmentLenSq ? ((dd * se) - (ds * de)) / denom : se / v.SegmentLenSq};
                    f64 const u {std::clamp(along, 0.0, 1.0)};

                    auto const onBeam {v.Start + (v.Segment * u)};
                    f64 const  depth {(onBeam - eye).dot(dir) / dd};
                    if (depth <= 0.0) { continue; }

                    usize const idx {PixelIndex(_screenSize.Width, x, y)};
                    if (depth >= _objectDepthBuffer[idx]) { continue; } // behind a wall, an object or the floor

                    f64 const radius {std::max(v.Beam.Radius, MIN_PIXEL_RADIUS * depth / _drawPlaneDist)};
                    f64 const dist {((eye + (dir * depth)) - onBeam).length()};
                    if (dist >= radius) { continue; }

                    // soft glow with a hot core
                    f64 const fade {1.0 - (dist / radius)};
                    f64 const glow {fade * fade};
                    f64 const core {glow * glow};

                    screenBuf[idx] = AddPixel(screenBuf[idx], ApplyTint(255, 255, 255, v.Base.lerp(COLOR_WHITE, core)), glow * v.Beam.Intensity);
                }
            }
        }
    },
                              right - left);
}
