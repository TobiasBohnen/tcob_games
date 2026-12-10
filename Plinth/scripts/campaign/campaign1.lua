-- Copyright (c) 2026 Tobias Bohnen
--
-- This software is released under the MIT License.
-- https://opensource.org/licenses/MIT

local M = {}

-- params: width, height, default_wall_texture (required);
--         placement_attempts, corridor_radius, floor_texture, ceiling_texture (optional;
--         the textures apply to corridors)
-- Returns the complete map as a flat, row-major list of cells: index = (y - 1) * width + x.
function M.generate(params)
    local defaults = {
        placement_attempts = 50,
        corridor_radius    = 0,
        floor_texture      = 10,
        ceiling_texture    = 11,
    }

    return generate(table.merge(params, table.merge(defaults, {})))
end

return M
