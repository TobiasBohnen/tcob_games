// Copyright (c) 2026 Tobias Bohnen
//
// This software is released under the MIT License.
// https://opensource.org/licenses/MIT

#include "EffectRenderer.hpp"

#include <algorithm>
#include <cmath>
#include <vector>

#include "Camera.hpp"
#include "Common.hpp"
#include "DrawBuffer.hpp"
#include "Level.hpp"
#include "LevelObject.hpp"
#include "Lighting.hpp"
#include "Map.hpp"
#include "Particles.hpp"
#include "Player.hpp"
#include "RenderContext.hpp"
#include "Shading.hpp"
#include "ViewTransform.hpp"

static auto IsWithinPlayerLight(player const& player, point_i cell) -> bool
{
    f64 const  range {player.Settings.LightRange};
    auto const toCell {point_d {cell.X + 0.5, cell.Y + 0.5} - player.Position};
    return toCell.length_squared() <= range * range;
}

effect_renderer::effect_renderer(task_manager& taskManager)
    : _taskManager {taskManager}
{
}

void effect_renderer::draw_motes(render_context const& context, draw_buffer& buffer) const
{
    constexpr static f64 MIN_LIGHT {0.04}; // motes in less light than this are skipped

    auto const& level {context.Level};
    auto const& map {level.map()};
    auto const& player {context.Player};
    auto const& camera {context.Camera};

    static auto frac {[](f64 v) -> f64 { return v - std::floor(v); }};

    f64 const t {seconds {level.time()}.count()};
    f64 const lightRange {player.Settings.LightRange};

    i32 const  reach {static_cast<i32>(std::ceil(lightRange))};
    auto const center {WorldToCell(player.Position)};
    u32*       screenBuf {buffer.Pixels.data()};

    for (i32 cy {center.Y - reach}; cy <= center.Y + reach; ++cy) {
        for (i32 cx {center.X - reach}; cx <= center.X + reach; ++cx) {
            point_i const cell {cx, cy};
            if (!context.MapSize.contains(cell) || map.is_normal_wall(cell) || !IsWithinPlayerLight(player, cell)) { continue; }

            auto const& motes {level.motes_at(cell)};
            if (motes.Count == 0) { continue; }

            // skip cells that are entirely behind the player or outside the view cone
            {
                auto const c {camera.project({cx + 0.5, cy + 0.5})};
                f64 const  slack {(0.7072 + motes.Drift + motes.Size) * camera.max_shift_per_unit()}; // cell half-diagonal, drift and mote size
                if (c.Depth < -slack || std::abs(c.Lateral) > (c.Depth * camera.lateral_limit()) + (2.0 * slack)) { continue; }
            }

            auto const slopes {map.slopes_at(cell)};
            auto const lit {level.lighting().surface_in_cell(map, context.Viewer, cell)};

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
                if (left >= buffer.Size.Width || left + widthPx <= 0 || sy - lengthPx >= buffer.Size.Height || sy < 0) { continue; }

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

                for (i32 py {std::max(sy - lengthPx + 1, 0)}; py <= std::min(sy, buffer.Size.Height - 1); ++py) {
                    f64 const trail {lengthPx > widthPx ? 1.0 - (static_cast<f64>(sy - py) / lengthPx) : 1.0};
                    f64 const alpha {motes.Alpha * fade * twinkle * trail};

                    for (i32 px {std::max(left, 0)}; px < std::min(left + widthPx, buffer.Size.Width); ++px) {
                        usize const idx {PixelIndex(buffer.Size.Width, px, py)};
                        if (buffer.is_hidden(px, idx, depth)) { continue; }

                        screenBuf[idx] = motes.Additive ? AddPixel(screenBuf[idx], moteColor, alpha) : BlendPixel(screenBuf[idx], moteColor, alpha);
                    }
                }
            }
        }
    }
}

void effect_renderer::draw_particles(render_context const& context, draw_buffer& buffer) const
{
    constexpr static f64 NEAR_DEPTH {0.05};

    auto const& camera {context.Camera};
    auto const& store {context.Level.particles()};
    u32*        screenBuf {buffer.Pixels.data()};

    for (auto const& p : store.all()) {
        auto const proj {camera.project(p.Position.xy())};
        f64 const  depth {proj.Depth};
        if (depth <= NEAR_DEPTH) { continue; }

        auto const& style {store.style(p.Style)};
        f64 const   t {p.Age / p.Life};

        i32 const sizePx {std::max(1, static_cast<i32>(std::round(helper::lerp(style.SizeStart, style.SizeEnd, t) * proj.Scale)))};
        i32 const left {static_cast<i32>(std::floor(proj.ScreenX)) - (sizePx / 2)};
        i32 const top {static_cast<i32>(std::floor(camera.screen_y(p.Position.Z, proj))) - (sizePx / 2)};
        if (left >= buffer.Size.Width || left + sizePx <= 0 || top >= buffer.Size.Height || top + sizePx <= 0) { continue; }

        f64 const alpha {helper::lerp(style.AlphaStart, style.AlphaEnd, t)};
        u32 const pixelColor {ApplyTint(255, 255, 255, style.ColorStart.lerp(style.ColorEnd, t))};

        for (i32 py {std::max(top, 0)}; py < std::min(top + sizePx, buffer.Size.Height); ++py) {
            for (i32 px {std::max(left, 0)}; px < std::min(left + sizePx, buffer.Size.Width); ++px) {
                usize const idx {PixelIndex(buffer.Size.Width, px, py)};
                if (buffer.is_hidden(px, idx, depth)) { continue; }

                screenBuf[idx] = style.Additive ? AddPixel(screenBuf[idx], pixelColor, alpha) : BlendPixel(screenBuf[idx], pixelColor, alpha);
            }
        }
    }
}

void effect_renderer::draw_beams(render_context const& context, draw_buffer& buffer) const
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

    auto const& player {context.Player};
    auto const& camera {context.Camera};

    std::vector<beam_view> views;
    for (auto const& go : context.Level.objects()) {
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
        view.Left  = std::clamp(static_cast<i32>(std::floor(std::min(view.Ax, view.Bx) - view.Pad)), 0, buffer.Size.Width);
        view.Right = std::clamp(static_cast<i32>(std::ceil(std::max(view.Ax, view.Bx) + view.Pad)), 0, buffer.Size.Width);
        if (view.Left < view.Right) { views.push_back(view); }
    }
    if (views.empty()) { return; }

    i32 const left {std::ranges::min(views, {}, &beam_view::Left).Left};
    i32 const right {std::ranges::max(views, {}, &beam_view::Right).Right};

    u32*       screenBuf {buffer.Pixels.data()};
    auto const eye {point3_d::Lift(player.Position, player.EyeZ)};

    _taskManager.run_parallel([&](par_task const& ctx) {
        for (i32 x {left + static_cast<i32>(ctx.Start)}; x < left + static_cast<i32>(ctx.End); ++x) {
            auto const rayDir2D {camera.ray_dir(x)};

            for (auto const& v : views) {
                if (x < v.Left || x >= v.Right) { continue; }
                if (v.NearestDepth >= buffer.WallDepth[x]) { continue; } // the whole beam is behind the wall of this column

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
                i32 const bottom {std::min(static_cast<i32>(std::ceil(yTo)), buffer.Size.Height)};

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

                    usize const idx {PixelIndex(buffer.Size.Width, x, y)};
                    if (depth >= buffer.ObjectDepth[idx]) { continue; } // behind a wall, an object or the floor

                    f64 const radius {std::max(v.Beam.Radius, MIN_PIXEL_RADIUS * depth / context.View.draw_plane_dist())};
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
