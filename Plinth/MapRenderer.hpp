// Copyright (c) 2026 Tobias Bohnen
//
// This software is released under the MIT License.
// https://opensource.org/licenses/MIT

#pragma once

#include "Common.hpp"

#include <span>

enum class map_mode : u8 {
    Full,
    Far,
    Near
};

class map_renderer {
public:
    void draw(level const& lvl, player const& player, std::span<u32> screen, size_i screenSize, map_mode mode) const;

    static auto ShownSize(size_i mapSize, map_mode mode) -> size_i;
};
