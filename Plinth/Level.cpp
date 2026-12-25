// Copyright (c) 2026 Tobias Bohnen
//
// This software is released under the MIT License.
// https://opensource.org/licenses/MIT

#include "Level.hpp"

#include <algorithm>
#include <concepts>
#include <functional>
#include <optional>
#include <span>
#include <utility>
#include <variant>
#include <vector>

#include "Common.hpp"
#include "LevelObject.hpp"
#include "Lighting.hpp"
#include "Map.hpp"
#include "Motes.hpp"
#include "Particles.hpp"
#include "Player.hpp"
#include "Sky.hpp"
#include "Walls.hpp"

void level::update(milliseconds deltaTime, i32 lightLosSamples, i32 maxLights, player const& player)
{
    _time += deltaTime;
    _sky.update(_time);

    f64 const dt {deltaTime.count() / 1000};

    std::vector<occupancy_event> occupancies;
    occupancies.reserve(_objects.size() + 1);
    occupancies.push_back({.Cell = WorldToCell(player.Position), .Position = player.Position});
    for (auto const& obj : _objects) {
        auto const& base {base_of(obj)};
        occupancies.push_back({.Object = base.id(), .Cell = WorldToCell(base.position().xy()), .Position = base.position().xy()});
    }

    // a closing door opens again while someone is in its cell
    auto const mapSize {_map.size()};
    for (auto const& ev : occupancies) {
        if (!mapSize.contains(ev.Cell)) { continue; }

        auto const* door {std::get_if<door_wall>(&_map.get_cell(ev.Cell))};
        if (door && door->State == wall_state::Closing) { _map.toggle_wall(ev.Cell); }
    }

    if (!occupancies.empty()) { Occupancies(occupancies); }

    _map.update(dt);

    for (auto& obj : _objects) {
        std::visit([&](auto& x) {
            set_floor_height(obj);
            x.update(*this, deltaTime);
        },
                   obj);
    }

    // after the loop, so an object cannot add to the list it is being updated in; an action can spawn or kill objects, whatever it kills is removed right below
    for (auto const& action : std::exchange(_deferred, {})) { action(*this); }

    std::erase_if(_objects, [](level_object const& go) { return base_of(go).dead(); });

    _particles.update(dt, _map);

    if (_map.light_changed()) { _lighting.invalidate(); }

    std::vector<light_source> fixedLights;
    std::vector<light_source> movingLights;
    for (auto const& obj : _objects) { collect_lights(obj, fixedLights, movingLights); }

    _lighting.update(_map, std::move(fixedLights), std::move(movingLights), static_cast<usize>(lightLosSamples), static_cast<usize>(maxLights), player.Position, _sky.light());
}

void level::invalidate() { _lighting.invalidate(); }

void level::defer(std::function<void(level&)> action) { _deferred.push_back(std::move(action)); }

auto level::floor_z_at(point_d pos) const -> f64
{
    auto const cell {WorldToCell(pos)};
    return HeightAt(_map.slopes_at(cell).Floor, cell, pos);
}

void level::set_floor_height(level_object& o) const
{
    auto& base {base_of(o)};
    base.set_floor_z(is_flying(o) ? 0.0 : floor_z_at(base.position().xy()));
}

auto level::can_move_to(point_d from, point_d to, f64 radius, f64 height, f64 z, bool flying, uid ignore) const -> bool
{
    return !find_blocker(from, to, radius, height, z, flying, ignore);
}

auto level::find_blocker(point_d from, point_d to, f64 radius, f64 height, f64 z, bool flying, uid ignore) const -> std::optional<blocker>
{
    if (auto const kind {_map.terrain_blocker(from, to, radius, height, z, flying)}) { return blocker {.Kind = kind->Kind, .Cell = kind->Cell}; }

    // the first other solid object that the move runs into; voxel objects are tested against their actual voxels at height z
    auto const hitObject {std::ranges::find_if(_objects, [&](level_object const& go) { return base_of(go).id() != ignore && overlaps(go, from, to, radius, z); })};
    if (hitObject != _objects.end()) { return blocker {.Kind = block_kind::Object, .Object = base_of(*hitObject).id(), .Cell = WorldToCell(base_of(*hitObject).position().xy())}; }

    return std::nullopt;
}

auto level::find_object(uid id) -> level_object*
{
    auto const it {std::ranges::lower_bound(_objects, id, {}, [](level_object const& o) { return base_of(o).id(); })};
    return (it != _objects.end() && base_of(*it).id() == id) ? &*it : nullptr;
}

auto level::objects() const -> std::span<level_object const>
{
    return _objects;
}

auto level::objects() -> std::span<level_object>
{
    return _objects;
}

auto level::time() const -> milliseconds
{
    return _time;
}

auto level::lighting() -> ::lighting& { return _lighting; }
auto level::lighting() const -> ::lighting const& { return _lighting; }

auto level::map() const -> ::map const& { return _map; }
auto level::map() -> ::map& { return _map; }

auto level::motes_at(point_i pos) const -> mote_settings const& { return _motes.at(_map.surface_at(pos).Motes); }
auto level::motes() -> ::motes& { return _motes; }

auto level::particles() -> ::particles& { return _particles; }
auto level::particles() const -> ::particles const& { return _particles; }

auto level::sky() -> ::sky& { return _sky; }
auto level::sky() const -> ::sky const& { return _sky; }
