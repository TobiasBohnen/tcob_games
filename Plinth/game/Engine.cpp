// Copyright (c) 2026 Tobias Bohnen
//
// This software is released under the MIT License.
// https://opensource.org/licenses/MIT

#include "Engine.hpp"

#include <format>
#include <functional>
#include <optional>
#include <utility>

#include "Common.hpp"
#include "Level.hpp"
#include "Player.hpp"
#include "TextureCache.hpp"
#include "Walls.hpp"

using namespace scripting;

engine::engine(texture_cache const& cache)
    : _cache {cache}
{
    _script.open_libraries(library::Table, library::String, library::Math);
    _script.open_addons();
    _script.Warning.connect([](script::warning_event const& ev) {
        logger::Warning(ev.Message);
    });

    create_env();
    create_wrappers();
}

engine::~engine()
{
}

void engine::run(string const& file)
{
    // require
    auto const path {io::get_parent_folder(file)};

    auto func {make_unique_closure(std::function {[this, path](char const* module) {
        auto env {**_script.Environment};
        if (env.has("package", "loaded", module)) { return env["package"]["loaded"][module].as<table>(); }

        if (auto pkg {_script.run_file<table>(std::format("{}/{}.lua", path, module))}) {
            auto& val {pkg.value()};
            env["package"]["loaded"][module] = val;
            return val;
        }

        _script.view().error("module %s not found", module);
        return _script.create_table();
    }})};

    auto env {**_script.Environment};
    env["require"] = func.get();
    _funcs.push_back(std::move(func));

    _table = *_script.run_file<table>(file);
}

void engine::generate_level(level& level, player& player)
{
    (*_table.get<function<void>>("generate_level"))(&level, &player);
}

auto engine::update(seconds /* deltaTime */) -> bool
{
    return true;
}

void engine::create_env()
{
    auto& global {_script.global_table()};

    // create environment
    table env {_script.create_table()};
    env["table"]              = global["table"];
    env["string"]             = global["string"];
    env["math"]               = global["math"];
    env["math"]["randomseed"] = nullptr;
    env["assert"]             = global["assert"];
    env["pairs"]              = global["pairs"];
    env["ipairs"]             = global["ipairs"];
    env["print"]              = global["print"];
    env["type"]               = global["type"];
    env["tonumber"]           = global["tonumber"];
    env["tostring"]           = global["tostring"];

    auto func {make_unique_closure(std::function {[this](i32 m, std::optional<i32> n) {
        if (n) { return _rng(m, *n); }
        return _rng(1, m);
    }})};
    env["math"]["random"] = func.get();
    _funcs.push_back(std::move(func));

    auto& playerWrapper {*_script.create_wrapper<player>("player")};
    playerWrapper["position"] = property {
        [](player* player) -> point_d { return player->Position; },
        [](player* player, point_d pos) { player->Position = pos; }};

    auto& levelWrapper {*_script.create_wrapper<level>("level")};
    levelWrapper["set_size"] = [](level* level, size_i size) {
        if (size.Width <= 0 || size.Width > 256 || size.Height <= 0 || size.Height > 256) { return; } // TODO: warning
        level->map().set_size(size);
    };
    levelWrapper["set_cell"] = [this](level* level, i32 x, i32 y, table const& cellTable) {
        point_i const pos {x, y};
        auto&         map {level->map()};

        if (!map.size().contains(pos)) { return; } // TODO: warning

        auto const read_surfaces {[&cellTable](auto& cell) {
            cellTable.try_get(cell.Surface.FloorTexture, "FloorTexture");
            cellTable.try_get(cell.Surface.CeilingTexture, "CeilingTexture");
            cellTable.try_get(cell.Surface.FloorReflectivity, "FloorReflectivity");
            cellTable.try_get(cell.Surface.FloorZ, "FloorZ");
            cellTable.try_get(cell.Surface.CeilingZ, "CeilingZ");
            cellTable.try_get(cell.Surface.Level, "Level");
            cellTable.try_get(cell.Surface.Motes, "Motes");
            cellTable.try_get(cell.Surface.FloorEmissive, "FloorEmissive");
            cellTable.try_get(cell.Surface.FloorGlowRange, "FloorGlowRange");
            cellTable.try_get(cell.Surface.FloorGlowColor, "FloorGlowColor");
            cellTable.try_get(cell.Surface.FloorSelfGlow, "FloorSelfGlow");
        }};

        if (string type; cellTable.try_get(type, "type")) {
            if (type == "floor_cell") {
                floor_cell f {};
                read_surfaces(f);
                map.set_cell(pos, f);
            } else if (type == "normal_wall") {
                normal_wall w {};
                cellTable.try_get(w.Texture, "Texture");
                map.set_cell(pos, w);
            } else if (type == "door_wall") {
                door_wall d {};
                cellTable.try_get(d.Texture, "Texture");
                cellTable.try_get(d.FrameTexture, "FrameTexture");
                cellTable.try_get(d.Orientation, "Orientation");
                read_surfaces(d);
                map.set_cell(pos, d);
            } else if (type == "push_wall") {
                push_wall p {};
                cellTable.try_get(p.Texture, "Texture");
                cellTable.try_get(p.PushDirection, "PushDirection");
                read_surfaces(p);
                map.set_cell(pos, p);
            } else if (type == "pillar") {
                pillar p {};
                cellTable.try_get(p.Texture, "Texture");
                cellTable.try_get(p.Radius, "Radius");
                read_surfaces(p);
                map.set_cell(pos, p);
            } else if (type == "diagonal_wall") {
                diagonal_wall dg {};
                cellTable.try_get(dg.Texture, "Texture");
                cellTable.try_get(dg.Orientation, "Orientation");
                read_surfaces(dg);
                map.set_cell(pos, dg);
            } else if (type == "cutout_wall") {
                cutout_wall c {};
                cellTable.try_get(c.Texture, "Texture");
                cellTable.try_get(c.Orientation, "Orientation");
                cellTable.try_get(c.Thickness, "Thickness");
                read_surfaces(c);
                c.Holes = _cache.holes(c.Texture);
                map.set_cell(pos, c);
            }
        }
    };
    _script.Environment = env;
}

void engine::create_wrappers()
{
}
