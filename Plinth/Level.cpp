// Copyright (c) 2026 Tobias Bohnen
//
// This software is released under the MIT License.
// https://opensource.org/licenses/MIT

#include "Level.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <concepts>
#include <cstdlib>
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
#include "Player.hpp"
#include "Sky.hpp"
#include "Walls.hpp"

void level::update(milliseconds deltaTime, i32 lightLosSamples, i32 maxLights, player& player)
{
    constexpr static f64 EYE_HEIGHT {0.5}; // eye height above the floor under the player
    player.EyeZ = floor_z_at(player.Position) + EYE_HEIGHT;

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
    for (auto const& ev : occupancies) {
        if (!map_grid::Size.contains(ev.Cell)) { continue; }

        auto const* door {std::get_if<door_wall>(&_map.get_cell(ev.Cell))};
        if (door && door->State == wall_state::Closing) { _map.toggle_wall(ev.Cell); }
    }

    if (!occupancies.empty()) { Occupancies(occupancies); }

    _map.update(dt);
    if (_map.light_changed()) { _lighting.invalidate(); }

    for (auto& obj : _objects) {
        std::visit([&](auto& x) {
            set_floor_height(obj);
            x.update(*this, deltaTime);
        },
                   obj);
    }

    // after the loop, so an object cannot add to the list it is being updated in
    for (auto const& action : std::exchange(_deferred, {})) { action(*this); }

    // a handler can spawn or kill objects; whatever it kills is removed right below
    if (auto const collisions {std::exchange(_collisions, {})}; !collisions.empty()) { Collisions(collisions); }

    std::erase_if(_objects, [](level_object const& go) { return base_of(go).dead(); });

    _lighting.update(*this, static_cast<usize>(lightLosSamples), static_cast<usize>(maxLights), player.Position);
}

void level::invalidate() { _lighting.invalidate(); }

void level::report_collision(collision_event const& event) { _collisions.push_back(event); }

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

auto level::can_move_to(point_d from, point_d to, f64 radius, f64 z, bool flying, uid ignore) const -> bool
{
    return !find_blocker(from, to, radius, z, flying, ignore);
}

auto level::find_blocker(point_d from, point_d to, f64 radius, f64 z, bool flying, uid ignore) const -> std::optional<blocker>
{
    constexpr static f64 MAX_CLIMB {0.25};

    // true if `pred` holds for every cell in the bounding box of the circle at `pos`; it gets the cell and the point of it nearest to `pos`
    auto const all_cells_in_box {[&](point_d pos, auto&& pred) -> bool {
        for (i32 ty {static_cast<i32>(std::floor(pos.Y - radius))}; ty <= static_cast<i32>(std::floor(pos.Y + radius)); ++ty) {
            for (i32 tx {static_cast<i32>(std::floor(pos.X - radius))}; tx <= static_cast<i32>(std::floor(pos.X + radius)); ++tx) {
                point_d const closest {std::clamp(pos.X, static_cast<f64>(tx), tx + 1.0), std::clamp(pos.Y, static_cast<f64>(ty), ty + 1.0)};
                if (!pred(point_i {tx, ty}, closest)) { return false; }
            }
        }
        return true;
    }};

    // the same for the cells that the circle actually overlaps
    auto const all_cells_under_circle {[&](point_d pos, auto&& pred) -> bool {
        return all_cells_in_box(pos, [&](point_i cell, point_d closest) { return (pos - closest).length_squared() >= radius * radius || pred(cell, closest); });
    }};

    // no wall geometry within `radius` of `pos`, and inside the map
    auto const no_wall_at {[&](point_d pos) -> bool {
        return all_cells_in_box(pos, [&](point_i cell, point_d /* closest */) {
            if (!map_grid::Size.contains(cell)) { return false; }

            auto const wall {_map.closest_point_on_wall(cell, pos)};
            return !wall || (pos - *wall).length_squared() >= radius * radius;
        });
    }};

    // no wall geometry along the move: the circle is tested every `radius`, so no wall can slip between two tests
    auto const no_wall_along {[&](point_d start, point_d end) -> bool {
        f64 const step {std::max(radius, 0.05)};
        i32 const count {std::max(1, static_cast<i32>(std::ceil((end - start).length() / step)))};

        for (i32 i {1}; i <= count; ++i) {
            if (!no_wall_at(start + ((end - start) * (static_cast<f64>(i) / count)))) { return false; }
        }
        return true;
    }};

    // every floor under the circle at `pos` is within climbing range of the floor at `standing`
    auto const floor_climbable {[&](point_d pos, point_d standing) -> bool {
        point_i const standingCell {WorldToCell(standing)};
        f64 const     standingHeight {HeightAt(_map.slopes_at(standingCell).Floor, standingCell, standing)};

        return all_cells_under_circle(pos, [&](point_i cell, point_d closest) {
            return std::abs(HeightAt(_map.slopes_at(cell).Floor, cell, closest) - standingHeight) <= MAX_CLIMB;
        });
    }};

    // a flying object is a sphere at `height`. Its center and eight points on its rim are tested against the floor and ceiling
    // of the cell they are in: a slope under the rim touches the sphere before the center sees any rise.
    auto const fits_vertically {[&](point_d pos, f64 height) -> bool {
        constexpr static f64 DIAG {0.7071067811865476};

        std::array<point_d, 9> const samples {{{0.0, 0.0}, {1.0, 0.0}, {-1.0, 0.0}, {0.0, 1.0}, {0.0, -1.0}, {DIAG, DIAG}, {DIAG, -DIAG}, {-DIAG, DIAG}, {-DIAG, -DIAG}}};

        return std::ranges::all_of(samples, [&](point_d const& offset) {
            point_d const p {pos + (offset * radius)};
            point_i const cell {WorldToCell(p)};
            auto const    s {_map.slopes_at(cell)};
            return HeightAt(s.Floor, cell, p) <= height - radius && HeightAt(s.Ceiling, cell, p) >= height + radius;
        });
    }};

    // walls first: a flyer next to a wall also fails the floor and ceiling test, which would hide what it really hit
    if (!no_wall_along(from, to)) { return blocker {.Kind = block_kind::Wall}; }

    // walkers only make moves that can be undone, otherwise the player can walk into a spot the same rule won't let them leave;
    // flyers are stopped by risers, slopes and ceilings in their way
    bool const surface_clear {flying ? fits_vertically(to, z) : (floor_climbable(to, from) && floor_climbable(from, to))};
    if (!surface_clear) { return blocker {.Kind = block_kind::Surface}; }

    // the first other solid object that the move runs into; voxel objects are tested against their actual voxels at height z
    auto const hitObject {std::ranges::find_if(_objects, [&](level_object const& go) { return base_of(go).id() != ignore && overlaps(go, from, to, radius, z); })};
    if (hitObject != _objects.end()) { return blocker {.Kind = block_kind::Object, .Object = base_of(*hitObject).id()}; }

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

auto level::sky() -> ::sky& { return _sky; }
auto level::sky() const -> ::sky const& { return _sky; }
