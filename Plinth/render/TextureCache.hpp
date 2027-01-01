// Copyright (c) 2026 Tobias Bohnen
//
// This software is released under the MIT License.
// https://opensource.org/licenses/MIT

#pragma once

#include "Common.hpp"
#include "Walls.hpp"

#include <unordered_map>
#include <vector>

////////////////////////////////////////////////////////////

// PLACEHOLDER START
inline constexpr i32 handTexture {666};
inline constexpr i32 compassTexture {777};
inline constexpr i32 ballTexture {123};

inline constexpr i32 FONT_TEXTURE_NORMAL {815};

// PLACEHOLDER END

////////////////////////////////////////////////////////////

// byte offset of a texel in a texture that is `width` texels wide
inline auto TexelOffset(i32 x, i32 y, i32 width) -> i32 { return (x + (y * width)) * TEXTURE_BPP; }

class texture_cache final {
public:
    auto texture(i32 idx, i32 variant) -> u8*;
    auto texture_size(i32 idx, i32 variant) const -> size_i;
    auto holes(i32 idx) const -> hole_mask const*;

    void load();

private:
    struct texture_entry {
        usize  Offset {};
        size_i Size {};
    };

    auto get_entry(i32 idx, i32 variant) const -> texture_entry const&;

    void load_image(i32 idx, i32 variant, string const& file);

    std::vector<u8> _textures;

    std::vector<std::vector<texture_entry>> _directory {};

    std::unordered_map<i32, hole_mask> _holes; // of the wall textures that have magenta texels
};
