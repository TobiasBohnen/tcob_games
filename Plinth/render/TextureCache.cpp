// Copyright (c) 2026 Tobias Bohnen
//
// This software is released under the MIT License.
// https://opensource.org/licenses/MIT

#include "TextureCache.hpp"

#include "Common.hpp"
#include "Walls.hpp"

#include <cassert>

auto texture_cache::get_entry(i32 idx, i32 variant) const -> texture_entry const&
{
    assert(idx >= 0 && static_cast<usize>(idx) < _directory.size());

    auto const& variants {_directory[static_cast<usize>(idx)]};
    if (variant > 0 && static_cast<usize>(variant) < variants.size() && variants[static_cast<usize>(variant)].Size.Width != 0) { return variants[static_cast<usize>(variant)]; }

    return variants[0];
}

void texture_cache::load_image(i32 idx, i32 variant, string const& file)
{
    auto img {*gfx::image::Load(file)};

    assert(idx >= 0 && variant >= 0);

    if (static_cast<usize>(idx) >= _directory.size()) { _directory.resize(static_cast<usize>(idx) + 1); }
    auto& variants {_directory[static_cast<usize>(idx)]};
    if (static_cast<usize>(variant) >= variants.size()) { variants.resize(static_cast<usize>(variant) + 1); }

    variants[static_cast<usize>(variant)] = {.Offset = _textures.size(), .Size = img.info().Size};

    _textures.append_range(gfx::filters::alpha_remover {}(img).data());

    if (variant != 0 || img.info().Size != WALL_SIZE) { return; }

    u8 const* tex {_textures.data() + variants[0].Offset};
    for (i32 y {0}; y < WALL_SIZE.Height; ++y) {
        for (i32 x {0}; x < WALL_SIZE.Width; ++x) {
            if (IsMagenta(tex, TexelOffset(x, y, WALL_SIZE.Width))) { _holes[idx][static_cast<usize>(y)] |= u64 {1} << x; }
        }
    }
}

auto texture_cache::texture(i32 idx, i32 variant) -> u8*
{
    return _textures.data() + get_entry(idx, variant).Offset;
}

auto texture_cache::texture_size(i32 idx, i32 variant) const -> size_i
{
    return get_entry(idx, variant).Size;
}

auto texture_cache::holes(i32 idx) const -> hole_mask const*
{
    auto const it {_holes.find(idx)};
    return it != _holes.end() ? &it->second : nullptr;
}

void texture_cache::load()
{
    io::create_folder("cache");

    // PLACEHOLDER START

    // SPRITES
    load_image(1, 0, "res/wall0.png");
    load_image(2, 0, "res/wall1.png");
    load_image(3, 0, "res/wall2.png");
    load_image(4, 0, "res/wall3.png");
    load_image(5, 0, "res/wall4.png");
    load_image(6, 0, "res/wall5.png");
    load_image(7, 0, "res/wall7.png");
    load_image(8, 0, "res/wall7.png");
    load_image(9, 0, "res/wall7.png");
    load_image(66, 0, "res/door.png");
    load_image(67, 0, "res/door_frame.png");
    load_image(10, 0, "res/floor.png");
    load_image(11, 0, "res/ceiling.png");
    load_image(15, 0, "res/transparent.png");
    load_image(FONT_TEXTURE_NORMAL, 0, "res/font.png");
    load_image(handTexture, 0, "res/hand.png");
    load_image(compassTexture, 0, "res/compass.png");
    load_image(ballTexture, 0, "res/ball.png");

    // PLACEHOLDER END
}
