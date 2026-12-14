// Copyright (c) 2026 Tobias Bohnen
//
// This software is released under the MIT License.
// https://opensource.org/licenses/MIT

#pragma once

#include "Common.hpp"

#include <vector>

////////////////////////////////////////////////////////////

// PLACEHOLDER START
inline constexpr i32 handTexture {666};
inline constexpr i32 compassTexture {777};
inline constexpr i32 ballTexture {123};

inline constexpr i32 FONT_TEXTURE_NORMAL {815};

// PLACEHOLDER END

////////////////////////////////////////////////////////////

class texture_cache final {
public:
    auto texture(i32 idx, i32 variant) -> u8*;
    auto texture_size(i32 idx, i32 variant) const -> size_i;

    void load();

private:
    struct texture_entry {
        usize  Offset {};
        size_i Size {};
    };

    auto get_entry(i32 idx, i32 variant) const -> texture_entry const&;

    void load_image(i32 idx, i32 variant, string const& file);

    std::vector<u8> _textures;

    std::vector<std::vector<texture_entry>> _directory {}; // by texture id, then variant; a variant that was not loaded has no size
};
