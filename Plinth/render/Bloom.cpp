// Copyright (c) 2026 Tobias Bohnen
//
// This software is released under the MIT License.
// https://opensource.org/licenses/MIT

#include "Bloom.hpp"

#include <algorithm>
#include <vector>

#include "Common.hpp"

constexpr i32 BLOOM_SCALE {4};       // the glow is worked out at a quarter of the resolution
constexpr u32 BLOOM_THRESHOLD {160}; // only a brightest channel above this glows
constexpr f64 BLOOM_GAIN {2.0};      // blurring spreads the light thin

// box blur of one row or column, repeating the pixels at the ends
static void BlurLine(u32 const* src, u32* dst, isize count, isize stride, isize radius)
{
    auto const at {[&](isize i) { return src[std::clamp<isize>(i, 0, count - 1) * stride]; }};

    u32 r {0};
    u32 g {0};
    u32 b {0};
    for (isize i {-radius}; i <= radius; ++i) {
        u32 const px {at(i)};
        r += px & 0xFFu;
        g += (px >> 8) & 0xFFu;
        b += (px >> 16) & 0xFFu;
    }

    u32 const size {static_cast<u32>((2 * radius) + 1)};
    for (isize i {0}; i < count; ++i) {
        dst[i * stride] = (r / size) | ((g / size) << 8) | ((b / size) << 16);

        u32 const in {at(i + radius + 1)};
        u32 const out {at(i - radius)};
        r += (in & 0xFFu) - (out & 0xFFu);
        g += ((in >> 8) & 0xFFu) - ((out >> 8) & 0xFFu);
        b += ((in >> 16) & 0xFFu) - ((out >> 16) & 0xFFu);
    }
}

// a + (b - a) * f / 8, on all three channels
static auto MixEighths(u32 a, u32 b, u32 f) -> u32
{
    u32 const rb {((((a & 0x00FF00FFu) * (8 - f)) + ((b & 0x00FF00FFu) * f)) >> 3) & 0x00FF00FFu};
    u32 const g {((((a & 0x0000FF00u) * (8 - f)) + ((b & 0x0000FF00u) * f)) >> 3) & 0x0000FF00u};
    return rb | g;
}

void bloom::apply(task_manager& taskManager, u32* picture, size_i size, f64 strength)
{
    u32 const weight {static_cast<u32>(std::clamp(strength, 0.0, 1.0) * BLOOM_GAIN * 256.0)};
    if (weight == 0) { return; }

    _size = {(size.Width + BLOOM_SCALE - 1) / BLOOM_SCALE, (size.Height + BLOOM_SCALE - 1) / BLOOM_SCALE};
    _bright.resize(static_cast<usize>(_size.area()));
    _temp.resize(static_cast<usize>(_size.area()));

    extract(taskManager, picture, size);
    blur(taskManager);
    blur(taskManager); // twice, so that the glow falls off softly instead of ending in a box
    add(taskManager, picture, size, weight);
}

void bloom::extract(task_manager& taskManager, u32 const* picture, size_i size)
{
    taskManager.run_parallel([&](par_task const& ctx) {
        for (isize y {ctx.Start}; y < ctx.End; ++y) {
            for (isize x {0}; x < _size.Width; ++x) {
                u32 r {0};
                u32 g {0};
                u32 b {0};
                for (isize sy {y * BLOOM_SCALE}; sy < std::min<isize>((y + 1) * BLOOM_SCALE, size.Height); ++sy) {
                    for (isize sx {x * BLOOM_SCALE}; sx < std::min<isize>((x + 1) * BLOOM_SCALE, size.Width); ++sx) {
                        u32 const px {picture[(sy * size.Width) + sx]};
                        u32 const pr {px & 0xFFu};
                        u32 const pg {(px >> 8) & 0xFFu};
                        u32 const pb {(px >> 16) & 0xFFu};

                        u32 const peak {std::max({pr, pg, pb})};
                        if (peak <= BLOOM_THRESHOLD) { continue; }

                        // fades in above the threshold, keeping the hue
                        u32 const share {((peak - BLOOM_THRESHOLD) * 256) / (255 - BLOOM_THRESHOLD)};
                        r += (pr * share) >> 8;
                        g += (pg * share) >> 8;
                        b += (pb * share) >> 8;
                    }
                }

                constexpr u32 COUNT {BLOOM_SCALE * BLOOM_SCALE};
                _bright[static_cast<usize>((y * _size.Width) + x)] = (r / COUNT) | ((g / COUNT) << 8) | ((b / COUNT) << 16);
            }
        }
    },
                             _size.Height);
}

void bloom::blur(task_manager& taskManager)
{
    isize const radius {std::max(_size.Width / 40, 1)}; // the same share of the picture at every resolution

    taskManager.run_parallel([&](par_task const& ctx) {
        for (isize y {ctx.Start}; y < ctx.End; ++y) {
            BlurLine(_bright.data() + (y * _size.Width), _temp.data() + (y * _size.Width), _size.Width, 1, radius);
        }
    },
                             _size.Height);

    taskManager.run_parallel([&](par_task const& ctx) {
        for (isize x {ctx.Start}; x < ctx.End; ++x) {
            BlurLine(_temp.data() + x, _bright.data() + x, _size.Height, _size.Width, radius);
        }
    },
                             _size.Width);
}

void bloom::add(task_manager& taskManager, u32* picture, size_i size, u32 weight) const
{
    taskManager.run_parallel([&](par_task const& ctx) {
        for (isize y {ctx.Start}; y < ctx.End; ++y) {
            // position between the glow pixels, in eighths
            isize const v {std::clamp<isize>((2 * y) - 3, 0, (_size.Height - 1) * 8)};
            u32 const*  above {_bright.data() + ((v / 8) * _size.Width)};
            u32 const*  below {_bright.data() + (std::min<isize>((v / 8) + 1, _size.Height - 1) * _size.Width)};
            u32 const   fy {static_cast<u32>(v % 8)};

            u32* row {picture + (y * size.Width)};
            for (isize x {0}; x < size.Width; ++x) {
                isize const u {std::clamp<isize>((2 * x) - 3, 0, (_size.Width - 1) * 8)};
                isize const left {u / 8};
                isize const right {std::min<isize>(left + 1, _size.Width - 1)};
                u32 const   fx {static_cast<u32>(u % 8)};

                u32 const glow {MixEighths(MixEighths(above[left], above[right], fx), MixEighths(below[left], below[right], fx), fy)};
                if (glow == 0) { continue; }

                u32 const px {row[x]};
                u32 const r {std::min((px & 0xFFu) + (((glow & 0xFFu) * weight) >> 8), 255u)};
                u32 const g {std::min(((px >> 8) & 0xFFu) + ((((glow >> 8) & 0xFFu) * weight) >> 8), 255u)};
                u32 const b {std::min(((px >> 16) & 0xFFu) + ((((glow >> 16) & 0xFFu) * weight) >> 8), 255u)};
                row[x] = 0xFF000000u | (b << 16) | (g << 8) | r;
            }
        }
    },
                             size.Height);
}
