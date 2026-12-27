// Copyright (c) 2026 Tobias Bohnen
//
// This software is released under the MIT License.
// https://opensource.org/licenses/MIT

#include "Level.hpp"

#include <algorithm>
#include <cmath>
#include <concepts>
#include <functional>
#include <optional>
#include <span>
#include <utility>
#include <variant>
#include <vector>

#include "CellWalk.hpp"
#include "Common.hpp"
#include "Decals.hpp"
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

struct wall_target {
    point_i   Cell;
    wall_face Face;
    point3_d  Point;
};

// the wall that the event was heading for, just ahead of where it stopped
static auto WallAhead(map const& terrain, collision_event const& event) -> std::optional<wall_target>
{
    constexpr static f64 REACH {1.0};

    auto const  origin {event.At.xy()};
    vec_d const flat {event.Heading.xy()};
    f64 const   length {std::sqrt(flat.length_squared())};
    if (length < EPSILON) { return std::nullopt; }

    vec_d const dir {flat * (1.0 / length)};

    cell_walk walk {origin, dir};
    for (; walk.entry() <= REACH && terrain.size().contains(walk.cell()); walk.advance()) {
        auto const hit {std::visit([&](auto const& c) { return c.intersect({walk.cell(), origin, dir, walk.side(), walk.entry()}); }, terrain.get_cell(walk.cell()))};
        if (hit) { return wall_target {.Cell = walk.cell(), .Face = hit->Face, .Point = point3_d::Lift(origin + (dir * hit->Distance), event.At.Z + (event.Heading.Z / length * hit->Distance))}; }
    }
    return std::nullopt;
}

// the step in the floor or ceiling that the event was heading for; the cell is the one that sticks out
static auto RiserAhead(map const& terrain, collision_event const& event) -> std::optional<wall_target>
{
    constexpr static f64 REACH {1.0};

    auto const  origin {event.At.xy()};
    vec_d const flat {event.Heading.xy()};
    f64 const   length {std::sqrt(flat.length_squared())};
    if (length < EPSILON) { return std::nullopt; }

    vec_d const dir {flat * (1.0 / length)};

    cell_walk walk {origin, dir};
    auto      prev {walk.cell()};
    for (walk.advance(); walk.entry() <= REACH; walk.advance()) {
        auto const cell {walk.cell()};
        if (!terrain.size().contains(cell) || terrain.is_normal_wall(cell)) { break; }

        auto const edge {origin + (dir * walk.entry())};
        f64 const  z {event.At.Z + (event.Heading.Z / length * walk.entry())};
        auto const from {terrain.slopes_at(prev)};
        auto const to {terrain.slopes_at(cell)};
        if (z <= HeightAt(from.Floor, prev, edge) || z >= HeightAt(from.Ceiling, prev, edge)) { break; } // the floor or ceiling comes first

        if (z <= HeightAt(to.Floor, cell, edge) || z >= HeightAt(to.Ceiling, cell, edge)) {
            vec_i const     normal {prev.X - cell.X, prev.Y - cell.Y};
            wall_face const face {.Normal = normal, .Along = normal.X != 0 ? edge.Y : edge.X};
            return wall_target {.Cell = cell, .Face = face, .Point = point3_d::Lift(edge, z)};
        }
        prev = cell;
    }
    return std::nullopt;
}

void level::stamp_decal(u8 style, collision_event const& event)
{
    auto const& by {event.By};
    if (by.Kind == block_kind::Object || !_map.size().contains(by.Cell)) { return; }

    decal d {.Position = event.At, .Cell = by.Cell, .Style = style};

    auto const target {by.Kind == block_kind::Wall ? WallAhead(_map, event) : RiserAhead(_map, event)};
    if (target) {
        d.Position = target->Point;
        d.Cell     = target->Cell;
        d.Face     = target->Face;
        d.Plane    = decal_plane::Wall;
    } else if (by.Kind == block_kind::Wall) {
        return;
    } else {
        auto const at {event.At.xy()};
        auto const slopes {_map.slopes_at(by.Cell)};
        f64 const  toFloor {std::abs(event.At.Z - HeightAt(slopes.Floor, by.Cell, at))};
        f64 const  toCeiling {std::abs(HeightAt(slopes.Ceiling, by.Cell, at) - event.At.Z)};
        d.Plane = toFloor <= toCeiling ? decal_plane::Floor : decal_plane::Ceiling;
    }

    _decals.add(d, _time);
}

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

auto level::decals() -> ::decals& { return _decals; }
auto level::decals() const -> ::decals const& { return _decals; }

auto level::sky() -> ::sky& { return _sky; }
auto level::sky() const -> ::sky const& { return _sky; }
