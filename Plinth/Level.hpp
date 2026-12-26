// Copyright (c) 2026 Tobias Bohnen
//
// This software is released under the MIT License.
// https://opensource.org/licenses/MIT

#pragma once

#include "Common.hpp"

#include <functional>
#include <optional>
#include <span>
#include <utility>
#include <vector>

#include "Decals.hpp"
#include "LevelObject.hpp"
#include "Lighting.hpp"
#include "Map.hpp"
#include "Motes.hpp"
#include "Particles.hpp"
#include "Sky.hpp"

struct blocker {
    block_kind         Kind {block_kind::Wall};
    std::optional<uid> Object {}; // the object in the way, for block_kind::Object
    point_i            Cell {};   // the cell of the wall, floor or ceiling in the way, or of the object; outside the map at its edge
};

struct collision_event {
    uid      Id {};      // the object that was stopped
    blocker  By {};
    point3_d At {};      // where it stopped; Z is the absolute height
    vec3_d   Heading {}; // the direction it was going in
};

struct occupancy_event {
    std::optional<uid> Object {}; // empty for the player
    point_i            Cell {};
    point_d            Position {};
};

class level {
public:
    signal<std::vector<occupancy_event> const, level> Occupancies;

    void update(milliseconds deltaTime, i32 lightLosSamples, i32 maxLights, player const& player);

    void invalidate();

    auto can_move_to(point_d from, point_d to, f64 radius, f64 height, f64 z, bool flying, uid ignore) const -> bool;
    auto find_blocker(point_d from, point_d to, f64 radius, f64 height, f64 z, bool flying, uid ignore) const -> std::optional<blocker>;
    auto floor_z_at(point_d pos) const -> f64; // absolute height of the floor under a position

    void defer(std::function<void(level&)> action);

    void stamp_decal(u8 style, collision_event const& event);

    template <typename T, typename... Args>
    auto spawn_object(object_desc const& desc, Args&&... args) -> T&;

    auto find_object(uid id) -> level_object*;

    auto objects() const -> std::span<level_object const>;
    auto objects() -> std::span<level_object>;

    auto time() const -> milliseconds;

    auto lighting() -> ::lighting&;
    auto lighting() const -> ::lighting const&;

    auto map() -> ::map&;
    auto map() const -> ::map const&;

    auto motes_at(point_i pos) const -> mote_settings const&;
    auto motes() -> ::motes&;

    auto particles() -> ::particles&;
    auto particles() const -> ::particles const&;

    auto decals() -> ::decals&;
    auto decals() const -> ::decals const&;

    auto sky() -> ::sky&;
    auto sky() const -> ::sky const&;

private:
    void set_floor_height(level_object& o) const;

    ::map       _map;
    ::motes     _motes;
    ::particles _particles;
    ::decals    _decals;
    ::sky       _sky;
    ::lighting  _lighting;

    std::vector<level_object>                _objects;
    uid                                      _nextId {0};
    std::vector<std::function<void(level&)>> _deferred;

    milliseconds _time {};
};

template <typename T, typename... Args>
inline auto level::spawn_object(object_desc const& desc, Args&&... args) -> T&
{
    uid const id {_nextId++};
    auto&     created {_objects.emplace_back(std::in_place_type<T>, id, desc, std::forward<Args>(args)...)};
    set_floor_height(created);
    return std::get<T>(created);
}
