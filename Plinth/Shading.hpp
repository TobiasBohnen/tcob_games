// Copyright (c) 2026 Tobias Bohnen
//
// This software is released under the MIT License.
// https://opensource.org/licenses/MIT

#pragma once

#include "Common.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <span>

////////////////////////////////////////////////////////////

inline auto ApplyTint(u8 r, u8 g, u8 b, color_d tint) -> u32
{
    u8 const tr {static_cast<u8>(std::min(r * tint.R, 255.0))};
    u8 const tg {static_cast<u8>(std::min(g * tint.G, 255.0))};
    u8 const tb {static_cast<u8>(std::min(b * tint.B, 255.0))};
    return PackABGR(tr, tg, tb);
}

inline auto HashUnit(i32 gx, i32 gy, u32 index, u32 salt) -> f64
{
    u32 h {(static_cast<u32>(gx) * 73856093u) ^ (static_cast<u32>(gy) * 19349663u) ^ (index * 83492791u) ^ (salt * 2654435761u)};
    h ^= h >> 16;
    h *= 0x7feb352du;
    h ^= h >> 15;
    h *= 0x846ca68bu;
    h ^= h >> 16;
    return static_cast<f64>(h) / 4294967296.0;
}

inline auto BlendPixel(u32 a, u32 b, f64 t) -> u32
{
    u32 const w {static_cast<u32>(std::clamp(t, 0.0, 1.0) * 256.0)};
    u32 const inv {256 - w};
    u32 const rb {((((a & 0x00FF00FFu) * inv) + ((b & 0x00FF00FFu) * w)) >> 8) & 0x00FF00FFu};
    u32 const g {((((a & 0x0000FF00u) * inv) + ((b & 0x0000FF00u) * w)) >> 8) & 0x0000FF00u};
    return 0xFF000000u | rb | g;
}

inline auto SmoothStep(f64 e0, f64 e1, f64 x) -> f64
{
    f64 const u {std::clamp((x - e0) / (e1 - e0), 0.0, 1.0)};
    return u * u * (3.0 - (2.0 * u));
}

inline void CopyPixel(u32* dst, usize dstIdx, u8 const* src, usize srcIdx, color_d tint) { dst[dstIdx] = ApplyTint(src[srcIdx + 0], src[srcIdx + 1], src[srcIdx + 2], tint); }

inline auto DitherTint(color_d tint, isize x, isize y) -> color_d
{
    constexpr static f64 DITHERING_LIGHT_BANDS {8};

    constexpr static std::array<f64, 16> BAYER_4X4 {0.03125, 0.53125, 0.15625, 0.65625,
                                                    0.78125, 0.28125, 0.90625, 0.40625,
                                                    0.21875, 0.71875, 0.09375, 0.59375,
                                                    0.96875, 0.46875, 0.84375, 0.34375};

    f64 const  invBands {1.0 / DITHERING_LIGHT_BANDS};
    f64 const  threshold {BAYER_4X4[static_cast<usize>(((y & 3) << 2) | (x & 3))]};
    auto const quantize {[&](f64 t) { return static_cast<f64>(static_cast<i32>((t * DITHERING_LIGHT_BANDS) + threshold)) * invBands; }}; // a tint is never negative, so truncating is flooring
    return color_d {.R = quantize(tint.R), .G = quantize(tint.G), .B = quantize(tint.B)};
}

inline void ReducePalette(std::span<u32> screen, i32 steps)
{
    if (steps < 2) { return; }

    f64 const levels {static_cast<f64>(steps - 1)};

    std::array<u8, 256> reduced {};
    for (usize c {0}; c < reduced.size(); ++c) {
        f64 const level {std::round(std::sqrt(static_cast<f64>(c) / 255.0) * levels) / levels};
        reduced[c] = static_cast<u8>(std::round(level * level * 255.0));
    }

    for (auto& pixel : screen) {
        pixel = PackABGR(reduced[pixel & 0xFF], reduced[(pixel >> 8) & 0xFF], reduced[(pixel >> 16) & 0xFF]);
    }
}

// adds `add`, scaled by t, to a pixel
inline auto AddPixel(u32 px, u32 add, f64 t) -> u32
{
    u32 const w {static_cast<u32>(std::clamp(t, 0.0, 1.0) * 256.0)};
    u32 const r {std::min((px & 0xFFu) + (((add & 0xFFu) * w) >> 8), 255u)};
    u32 const g {std::min(((px >> 8) & 0xFFu) + ((((add >> 8) & 0xFFu) * w) >> 8), 255u)};
    u32 const b {std::min(((px >> 16) & 0xFFu) + ((((add >> 16) & 0xFFu) * w) >> 8), 255u)};
    return PackABGR(static_cast<u8>(r), static_cast<u8>(g), static_cast<u8>(b));
}

// a voxel color with the tint of an effect: the tint times the brightness of the color, blended in by `amount`, then lit
inline auto EffectPixel(color const& surface, color_d tint, f64 amount, color_d light) -> u32
{
    auto const own {ToColorD(surface)};
    f64 const  gray {(0.299 * own.R) + (0.587 * own.G) + (0.114 * own.B)};
    return ApplyTint(255, 255, 255, own.lerp(tint * gray, amount) * light);
}
