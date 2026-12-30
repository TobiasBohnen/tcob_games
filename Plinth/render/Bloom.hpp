// Copyright (c) 2026 Tobias Bohnen
//
// This software is released under the MIT License.
// https://opensource.org/licenses/MIT

#pragma once

#include "Common.hpp"

#include <vector>

class bloom {
public:
    void apply(task_manager& taskManager, u32* picture, size_i size, f64 strength);

private:
    void extract(task_manager& taskManager, u32 const* picture, size_i size);
    void blur(task_manager& taskManager);
    void add(task_manager& taskManager, u32* picture, size_i size, u32 weight) const;

    size_i           _size;
    std::vector<u32> _bright;
    std::vector<u32> _temp;
};
