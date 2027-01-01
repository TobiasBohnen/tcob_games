// Copyright (c) 2026 Tobias Bohnen
//
// This software is released under the MIT License.
// https://opensource.org/licenses/MIT

#pragma once

#include "Common.hpp"

enum class quality_level : u8 {
    Low,
    Normal,
    High,
    Custom
};

struct quality_settings {
    size_i Resolution;
    i32    VoxelPixelBudget {};
    i32    LightLosSamples {};
    i32    MaxLights {};
    bool   VoxelAo {};
    bool   Dithering {};
    bool   ContactShadows {};
    bool   ObjectShadows {};
    bool   HalfColumns {};
    f64    SoftPixels {};
    f64    Bloom {};
};
