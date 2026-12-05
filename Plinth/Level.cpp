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
#include <optional>
#include <span>
#include <type_traits>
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

    std::vector<collision_event> collisions;
    std::vector<beam_fork>       forks;

    for (auto& obj : _objects) {
        std::visit([&](auto& x) {
            using kind = std::remove_cvref_t<decltype(x)>;

            set_floor_height(obj);
            x.age(deltaTime);
            if (x.dead()) { return; }

            if constexpr (std::same_as<kind, beam> || std::same_as<kind, projectile>) {
                if (x.Effect) { x.Effect->Time += dt; }
            }

            if constexpr (std::same_as<kind, beam>) {
                update_beam(x, forks, collisions, dt);
                return;
            } else if constexpr (std::derived_from<kind, movable> && std::derived_from<kind, solid>) {
                update_movable(obj, x, x, dt, collisions);
                return;
            }
        },
                   obj);
    }
    for (auto const& fork : forks) { spawn_object<beam>(fork.Desc, fork.Look, fork.Owner, fork.Motion, fork.Effect); }

    // after the loop, so a handler can spawn or kill objects; whatever it kills is removed right below
    if (!collisions.empty()) { Collisions(collisions); }

    std::erase_if(_objects, [](level_object const& go) { return base_of(go).dead(); });

    _lighting.update(*this, static_cast<usize>(lightLosSamples), static_cast<usize>(maxLights), player.Position);
}

void level::invalidate() { _lighting.invalidate(); }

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

void level::update_beam(beam& beam, std::vector<beam_fork>& forks, std::vector<collision_event>& collisions, f64 dt)
{
    constexpr i32 REFINE_STEPS {5};

    if (!beam.Motion) { return; } // static
    auto const& motion {*beam.Motion};

    point3_d const origin {beam.world_position()};
    point3_d const dir {motion.Direction};
    f64 const      step {motion.Speed * dt};

    // what the head runs into on its way from distance `from` to distance `to`
    auto const blocked_between {[&](f64 from, f64 to) {
        return find_blocker((origin + (dir * from)).xy(), (origin + (dir * to)).xy(), beam.Look.Radius, origin.Z + (dir.Z * to), true, beam.id());
    }};

    // the head flies until it runs into something
    if (!beam.Blocked) {
        f64 const next {beam.Head + step};
        if (auto const hit {blocked_between(beam.Head, next)}) {
            // close in on the obstacle
            f64 free {beam.Head};
            f64 blocked {next};
            for (i32 i {0}; i < REFINE_STEPS; ++i) {
                f64 const mid {(free + blocked) * 0.5};
                if (blocked_between(free, mid)) {
                    blocked = mid;
                } else {
                    free = mid;
                }
            }

            collisions.push_back({.Id = beam.id(), .By = *hit, .At = (origin + (dir * free)).xy()});
            beam.Head    = free;
            beam.Blocked = true;
        } else {
            beam.Head = next;
        }
    }

    // the tail trails the head by Length; once the head is stopped it catches up, and the beam is gone
    beam.Tail       = beam.Blocked ? std::min(beam.Tail + step, beam.Head) : std::max(0.0, beam.Head - motion.Length);
    beam.Look.Start = dir * beam.Tail;
    beam.Look.End   = dir * beam.Head;

    if (beam.Blocked) {
        if (beam.Tail >= beam.Head) { beam.kill(); }
        return;
    }

    // fork off a child from the head
    static rng gen;
    if (motion.Forks <= 0 || gen(0.0, 1.0) >= motion.ForkChance * dt) { return; }

    f64 const angle {gen(-motion.ForkSpread, motion.ForkSpread)};

    beam_fork fork {.Desc = {}, .Look = beam.Look, .Owner = beam.Owner, .Motion = motion, .Effect = beam.Effect};
    fork.Desc.Name     = "beam fork";
    fork.Desc.Position = origin + beam.Look.End;
    fork.Look.Start    = {};
    fork.Look.End      = {};

    fork.Motion.Direction = {.X = (dir.X * std::cos(angle)) - (dir.Y * std::sin(angle)), .Y = (dir.X * std::sin(angle)) + (dir.Y * std::cos(angle)), .Z = dir.Z};
    fork.Motion.Forks     = motion.Forks - 1;
    forks.push_back(fork);
}

void level::update_movable(level_object& obj, solid const& body, movable& mover, f64 dt, std::vector<collision_event>& collisions)
{
    auto& base {base_of(obj)};

    auto const oldPos {base.position().xy()};
    auto const newPos {oldPos + (mover.Direction * dt)};
    if (newPos == oldPos) { return; }

    auto const hit {find_blocker(oldPos, newPos, body.Radius, base.center_z(), is_flying(obj), base.id())};
    if (!hit) {
        mover.Blocked = false;
        base.set_xy(newPos);
        set_floor_height(obj);
        return;
    }

    // reported once, when the object runs into something; it stays put until it moves again or the game removes it
    if (!mover.Blocked) {
        mover.Blocked = true;
        collisions.push_back({.Id = base.id(), .By = *hit, .At = oldPos});
    }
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
