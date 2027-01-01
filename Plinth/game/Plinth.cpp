// Copyright (c) 2026 Tobias Bohnen
//
// This software is released under the MIT License.
// https://opensource.org/licenses/MIT

#include "Plinth.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <format>
#include <functional>
#include <future>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <variant>
#include <vector>

#include "CellWalk.hpp"
#include "Common.hpp"
#include "Decals.hpp"
#include "Level.hpp"
#include "LevelObject.hpp"
#include "Lighting.hpp"
#include "Map.hpp"
#include "MapRenderer.hpp"
#include "Motes.hpp"
#include "Particles.hpp"
#include "Player.hpp"
#include "Quality.hpp"
#include "SceneRenderer.hpp"
#include "ScreenEffect.hpp"
#include "ScreenOverlay.hpp"
#include "Sky.hpp"
#include "TextureCache.hpp"
#include "Voxel.hpp"
#include "Walls.hpp"

// PLACEHOLDER START

[[maybe_unused]] static mote_settings const MOTES_DUST {
    .Count       = 3,
    .FallSpeed   = 0.04,
    .SpeedJitter = 0.3,
    .Drift       = 0.25,
    .DriftSpeed  = 0.3,
    .Alpha       = 0.35,
    .Colors      = {{.R = 0.9, .G = 0.85, .B = 0.7}}};

[[maybe_unused]] static mote_settings const MOTES_SNOW {
    .Count       = 4,
    .FallSpeed   = 0.12,
    .SpeedJitter = 0.3,
    .Drift       = 0.4,
    .DriftSpeed  = 0.5,
    .Size        = 0.03,
    .Alpha       = 0.7,
    .Emissive    = 0.3,
    .Colors      = {{.R = 0.9, .G = 0.95, .B = 1.0}, {.R = 0.8, .G = 0.9, .B = 1.0}}};

// the trail of the ball: bluish sparks that drift off and fade
[[maybe_unused]] static particle_style const PARTICLES_BALL_TRAIL {
    .Life        = 0.45,
    .LifeJitter  = 0.4,
    .Speed       = 0.15,
    .SpeedJitter = 0.5,
    .Spread      = 0.6,
    .Drag        = 2.0,
    .SizeStart   = 0.03,
    .SizeEnd     = 0.0,
    .ColorStart  = {.R = 0.6, .G = 0.9, .B = 1.0},
    .ColorEnd    = {.R = 0.1, .G = 0.2, .B = 1.0},
    .AlphaStart  = 1.0,
    .AlphaEnd    = 0.0,
    .Additive    = true};

// the explosion of the ball: sparks that fly off and fall, and a soft glow that swells and fades
[[maybe_unused]] static particle_style const PARTICLES_BALL_SPARKS {
    .Life        = 0.6,
    .LifeJitter  = 0.5,
    .Speed       = 3.0,
    .SpeedJitter = 0.6,
    .Spread      = 1.4,
    .Gravity     = {.X = 0.0, .Y = 0.0, .Z = -4.0},
    .Drag        = 1.5,
    .SizeStart   = 0.03,
    .SizeEnd     = 0.0,
    .ColorStart  = {.R = 0.8, .G = 1.0, .B = 1.0},
    .ColorEnd    = {.R = 0.1, .G = 0.2, .B = 1.0},
    .AlphaStart  = 1.0,
    .AlphaEnd    = 0.0,
    .Additive    = true};

[[maybe_unused]] static particle_style const PARTICLES_BALL_GLOW {
    .Life        = 0.35,
    .LifeJitter  = 0.3,
    .Speed       = 0.6,
    .SpeedJitter = 0.5,
    .Spread      = 1.5,
    .Drag        = 3.0,
    .SizeStart   = 0.1,
    .SizeEnd     = 0.2,
    .ColorStart  = {.R = 0.3, .G = 0.6, .B = 1.0},
    .ColorEnd    = {.R = 0.05, .G = 0.1, .B = 0.6},
    .AlphaStart  = 0.6,
    .AlphaEnd    = 0.0,
    .Additive    = true};

// the scorch mark of the ball
[[maybe_unused]] static decal_style const DECALS_BALL_SCORCH {
    .Radius    = 0.12,
    .Roughness = 0.55,
    .Color     = {.R = 0.02, .G = 0.03, .B = 0.06},
    .Alpha     = 0.9,
    .Life      = 40s,
    .FadeTime  = 8s};

[[maybe_unused]] static mote_settings const MOTES_RAIN {
    .Count       = 24,
    .FallSpeed   = 1.5,
    .SpeedJitter = 0.2,
    .Wind        = {0.0, 0.0},
    .Length      = 0.25,
    .Alpha       = 0.25,
    .Emissive    = 0.6,
    .Colors      = {{.R = 0.6, .G = 0.7, .B = 0.9}, {.R = 0.7, .G = 0.8, .B = 1.0}}};

[[maybe_unused]] static mote_settings const MOTES_EMBERS {
    .Count        = 3,
    .FallSpeed    = -0.1,
    .SpeedJitter  = 0.3,
    .Drift        = 0.35,
    .DriftSpeed   = 0.3,
    .Alpha        = 0.8,
    .Twinkle      = 0.6,
    .TwinkleSpeed = 1.5,
    .Emissive     = 1.0,
    .Additive     = true,
    .Colors       = {{.R = 1.0, .G = 0.55, .B = 0.15}, {.R = 1.0, .G = 0.2, .B = 0.05}}};

[[maybe_unused]] static mote_settings const MOTES_ASH {
    .Count       = 4,
    .FallSpeed   = 0.06,
    .SpeedJitter = 0.3,
    .Wind        = {0.05, 0.02},
    .Drift       = 0.3,
    .DriftSpeed  = 0.3,
    .Size        = 0.02,
    .Alpha       = 0.5,
    .Emissive    = 0.1,
    .Colors      = {{.R = 0.55, .G = 0.55, .B = 0.55}, {.R = 0.3, .G = 0.3, .B = 0.3}}};

[[maybe_unused]] static mote_settings const MOTES_MIST {
    .Count       = 40,
    .FallSpeed   = 0.02,
    .SpeedJitter = 0.3,
    .Wind        = {0.05, 0.02},
    .Drift       = 0.25,
    .DriftSpeed  = 0.3,
    .MaxHeight   = 0.3,
    .Size        = 0.05,
    .Alpha       = 0.15,
    .Colors      = {{.R = 0.7, .G = 0.8, .B = 0.9}, {.R = 0.8, .G = 0.85, .B = 0.9}}};

[[maybe_unused]] static mote_settings const MOTES_SPORES {
    .Count        = 4,
    .FallSpeed    = -0.03,
    .SpeedJitter  = 0.3,
    .Drift        = 0.5,
    .DriftSpeed   = 0.4,
    .Size         = 0.02,
    .Alpha        = 0.8,
    .Twinkle      = 0.7,
    .TwinkleSpeed = 0.8,
    .Emissive     = 1.0,
    .Additive     = true,
    .Colors       = {{.R = 0.3, .G = 1.0, .B = 0.6}, {.R = 0.6, .G = 0.4, .B = 1.0}}};

[[maybe_unused]] static mote_settings const MOTES_POISON {
    .Count        = 40,
    .FallSpeed    = -0.1,
    .SpeedJitter  = 0.3,
    .Drift        = 0.35,
    .DriftSpeed   = 0.5,
    .Size         = 0.13,
    .Alpha        = 0.3,
    .Twinkle      = 0.6,
    .TwinkleSpeed = 1.5,
    .Emissive     = 1.0,
    .Additive     = true,
    .Colors       = {{.R = 0.0, .G = 0.55, .B = 0.15}, {.R = 0.0, .G = 0.25, .B = 0.15}, {.R = 0.0, .G = 0.45, .B = 0.15}, {.R = 0.0, .G = 0.2, .B = 0.05}}};

[[maybe_unused]] static sky_settings const SKY_DAY {};

[[maybe_unused]] static sky_settings const SKY_NIGHT {
    .TimeOfDay     = 0.0,
    .DayLength     = 8.0,
    .StarDensity   = 0.012,
    .StarSize      = 0.4,
    .CloudCoverage = 0.5,
    .Bodies        = {{.Azimuth    = radian_d {0.6},
                       .Elevation  = radian_d {0.2},
                       .Radius     = radian_d {0.06},
                       .OrbitSpeed = radian_d {0.01},
                       .Noise      = 0.9,
                       .NoiseColor = {.R = 1, .G = 0, .B = 0}}}};

[[maybe_unused]] static sky_settings const SKY_MAGIC {
    .TimeOfDay    = 0.3,
    .DayLength    = 18.0,
    .SunSize      = radian_d {0.07},
    .StarDensity  = 0.02,
    .StarTwinkle  = 0.8,
    .DayZenith    = {.R = 0.45, .G = 0.25, .B = 0.85},
    .DayHorizon   = {.R = 1.0, .G = 0.6, .B = 0.8},
    .NightZenith  = {.R = 0.02, .G = 0.0, .B = 0.1},
    .NightHorizon = {.R = 0.15, .G = 0.04, .B = 0.25},
    .DuskColor    = {.R = 1.0, .G = 0.3, .B = 0.6},
    .SunColor     = {.R = 1.0, .G = 0.85, .B = 0.95},
    .Bodies       = {
        {.Azimuth = radian_d {0.5}, .Elevation = radian_d {0.25}, .Radius = radian_d {0.07}, .OrbitSpeed = radian_d {0.01}},
        {.Azimuth = radian_d {2.4}, .Elevation = radian_d {0.35}, .Radius = radian_d {0.04}, .OrbitSpeed = radian_d {-0.02}, .Color = {.R = 0.6, .G = 0.9, .B = 1.0}},
        {.Azimuth = radian_d {4.2}, .Elevation = radian_d {0.1}, .Radius = radian_d {0.12}, .Ambient = 0.1, .Color = {.R = 0.9, .G = 0.55, .B = 0.3}}}};

static auto MakeSlide(f64 side) -> player_move
{
    return {{.Duration = seconds {0.1}, .Roll = side * TAU / 8.0},
            {.Duration = seconds {0.5}, .Strafe = side * 1.5}};
}

Plinth::Plinth(game& game)
    : scene {game}
    , _cache {std::make_unique<texture_cache>()}
    , _sceneRenderer {*_cache}
    , _screenOverlay {*_cache}
{
    // window().SystemCursorEnabled = false;
    window().RelativeMouseMode = true;

    _material->first_pass().Texture = _texture;
    _engine.run("res/main.lua");

    _cache->load();
    _level = std::make_unique<level>();
    _engine.generate_level(*_level, _player);

    // see-through walls need the holes of their texture, for what flies through them
    auto&      map {_level->map()};
    auto const mapSize {map.size()};
    for (i32 y {0}; y < mapSize.Height; ++y) {
        for (i32 x {0}; x < mapSize.Width; ++x) {
            if (auto const* current {std::get_if<cutout_wall>(&map.get_cell({x, y}))}) {
                cutout_wall cutout {*current};
                cutout.Holes = _cache->holes(cutout.Texture);
                map.set_cell({x, y}, cutout);
            }
        }
    }
    _level->motes().set(0, {});
    _level->motes().set(1, MOTES_RAIN);
    _level->particles().set_style(0, PARTICLES_BALL_TRAIL);
    _level->particles().set_style(1, PARTICLES_BALL_SPARKS);
    _level->particles().set_style(2, PARTICLES_BALL_GLOW);
    _level->decals().set_style(0, DECALS_BALL_SCORCH);
    _level->sky().set(SKY_NIGHT);
    _player.update(0ms, *_level);
    _level->update(0ms, 0, 0, _player);

    rng                         rng;
    std::unordered_set<point_i> used;
    auto const                  find_empty {[&]() {
        i32 x {0}, y {0};
        for (;;) {
            x = rng(0, 32);
            y = rng(0, 32);
            point_d const pos {static_cast<f64>(x), static_cast<f64>(y)};
            if (!used.contains({x, y}) && _level->can_move_to(pos, pos, 1, 0, 0, false, 0)) { break; }
        }
        used.insert({x, y});
        return point_d {static_cast<f64>(x) + 0.5f, static_cast<f64>(y) + 0.5f};
    }};

    static voxel_grid const testVoxelGrid {*LoadVoxels("res/ball1.vox")};

    for (i32 i {0}; i < 10; ++i) {
        f64 const scale {rng(0.3, 1.0)};
        f64 const maxDim {static_cast<f64>(std::max({testVoxelGrid.Size.X, testVoxelGrid.Size.Y, testVoxelGrid.Size.Z}))};

        object_desc const desc {.Name      = helper::random_string(12),
                                .Position  = point3_d::Lift(find_empty(), 0.0), // Z: height above the floor
                                .MapMarker = colors::Green,
                                .Visual    = voxel_object {
                                    .Scale = scale / maxDim,
                                    .Yaw   = degree_d {90.0 * i},
                                    .Grid  = &testVoxelGrid,
                                }};

        f64 const radius {(std::max(testVoxelGrid.Size.X, testVoxelGrid.Size.Y) / 2.0) * scale / maxDim};

        _level->spawn_object<enemy>(desc, radius, false, 1, vec3_d {.X = 0.1});
    }

    degree_d const angle {180};
    radian_d const rad {angle - degree_d {90}};
    _player.Direction = vec_d::FromDirection(angle);
    _player.Plane     = {-rad.sin(), rad.cos()};

    set_quality(quality_level::Normal);
}

Plinth::~Plinth() = default;

void Plinth::on_draw_to(gfx::render_target& target, transform const& /* xform */)
{
    auto screen {_sceneRenderer.draw(*_level, _player)};
    _screenOverlay.draw(_player, _sceneRenderer.targets(), screen, _quality.Resolution);

    if (_drawMap) {
        _mapRenderer.draw(*_level, _player, screen, _quality.Resolution, _mapMode);
    }
    _texture->update_data(screen.data(), 0);

    // aspect ratio correction
    size_i const size {*target.Size};

    f32 const srcAspect {_quality.Resolution.aspect_ratio()};
    f32 const dstAspect {size.aspect_ratio()};

    f32 destWidth {static_cast<f32>(size.Width)};
    f32 destHeight {static_cast<f32>(size.Height)};

    if (dstAspect > srcAspect) {
        destWidth = destHeight * srcAspect;
    } else {
        destHeight = destWidth / srcAspect;
    }
    /*
        f32 const heightStep {static_cast<f32>(_quality.Resolution.Height)};
        destHeight = std::floor(destHeight / heightStep) * heightStep;
        destWidth  = destHeight * srcAspect;
    */

    gfx::quad q {};
    gfx::geometry::set_color(q, colors::White);
    gfx::geometry::set_position(q, {0, 0, destWidth, destHeight});
    gfx::geometry::set_texcoords(q, {.UVRect = {0, 0, 1, 1}, .Level = 0});
    _renderer.set_geometry({.Vertices = q, .Indices = gfx::QuadIndicies, .Type = gfx::primitive_type::Triangles}, &_material->first_pass());
    _renderer.render_to_target(target, transform::Identity);
}

void Plinth::on_fixed_update(milliseconds /* deltaTime */)
{
    auto const& stats {locate_service<gfx::render_system>().statistics()};
    auto const& mouse {locate_service<input::system>().mouse().get_position()};
    window().Title = std::format("Plinth | FPS avg:{:.2f} best:{:.2f} worst:{:.2f} | x:{} y:{} ",
                                 stats.average_FPS(), stats.best_FPS(), stats.worst_FPS(),
                                 mouse.X, mouse.Y);
}

void Plinth::on_update(milliseconds deltaTime)
{
    auto const& input {locate_service<input::system>()};
    if (input.mouse().is_button_down(input::mouse::button::Left)) {
        handle_action(game_action::Fire);
    } else if (input.mouse().is_button_down(input::mouse::button::Right)) {
        handle_action(game_action::AltFire);
    }

    move_player(deltaTime);
    _player.update(deltaTime, *_level);
    _level->update(deltaTime, _quality.LightLosSamples, _quality.MaxLights, _player);

    if (_effect) { _effect->update(deltaTime); }
    _screenOverlay.update(deltaTime);

    // _frameTimer += deltaTime;
    // f64 const flicker {1.0 + (0.06 * std::sin(_frameTimer.count() / 1000.0 * 17.0)) + (0.04 * std::sin((_frameTimer.count() / 1000.0 * 29.3) + 1.7))};
    // _player.Settings.LightIntensity = 2 * flicker;

    if (_startRecord) {
        if (_clipFtr.valid()) {
            if (_clipFtr.wait_for(0ms) == std::future_status::ready) {
                logger::Info("capture saved");
                _startRecord = false;
                _frames.clear();
                _clipFtr = {};
            }
            return;
        }

        _frameTimer += deltaTime;
        if (_frameTimer >= 20ms) {
            auto img {window().copy_to_image()};
            _frames.push_back({.Image = img, .Duration = _frameTimer});
            _frameTimer = 0ms;
        }
        if (_frames.size() == 400) {
            logger::Info("capture done. saving...");
            _clipFtr = gfx::save_animation_async("clip.png", _frames);
        }
    }
}

void Plinth::move_player(milliseconds deltaTime)
{
    constexpr f64 keyboardRotateSpeed {3.0};   // radians/second
    constexpr f64 keyboardLookSpeed {1.5};     // radians/second
    constexpr f64 mouseSensitivity {0.002};    // radians/pixel
    constexpr f64 controllerRotateSpeed {3.0}; // radians/second
    constexpr f64 controllerDeadzone {5000.0};
    constexpr f64 maxAxisValue {32767.0};

    auto const& input {locate_service<input::system>()};

    f64 const dt {deltaTime.count() / 1000.0};
    f64 const moveSpeed {dt * _player.Settings.MoveSpeed};

    f64 forwardAmount {0.0};
    f64 strafeAmount {0.0};
    f64 rotateAmount {0.0};
    f64 lookAmount {0.0};

    if (input.InputMode == input::mode::KeyboardMouse) {
        auto const& keyboard {input.keyboard()};

        auto const isDown {[&keyboard, this](game_action action) {
            auto const it {_inputMapping.KeyboardBindings.find(action)};
            return it != _inputMapping.KeyboardBindings.end() && keyboard.is_key_down(it->second);
        }};

        if (isDown(game_action::MoveForward)) { forwardAmount += moveSpeed; }
        if (isDown(game_action::MoveBackward)) { forwardAmount -= moveSpeed; }

        if (isDown(game_action::StrafeLeft)) { strafeAmount += moveSpeed; }
        if (isDown(game_action::StrafeRight)) { strafeAmount -= moveSpeed; }

        if (isDown(game_action::RotateRight)) { rotateAmount += dt * keyboardRotateSpeed; }
        if (isDown(game_action::RotateLeft)) { rotateAmount -= dt * keyboardRotateSpeed; }

        if (isDown(game_action::LookUp)) { lookAmount += dt * keyboardLookSpeed; }
        if (isDown(game_action::LookDown)) { lookAmount -= dt * keyboardLookSpeed; }

        rotateAmount += static_cast<f64>(_mouseX) * mouseSensitivity;
        lookAmount -= static_cast<f64>(_mouseY) * mouseSensitivity;
    } else {
        static auto const normalizeAxis {[](auto value) -> f64 {
            f64 const axis {static_cast<f64>(value)};
            f64 const magnitude {std::abs(axis)};

            if (magnitude <= controllerDeadzone) { return 0.0; }

            f64 const normalizedMagnitude {std::clamp((magnitude - controllerDeadzone) / (maxAxisValue - controllerDeadzone), 0.0, 1.0)};
            return std::copysign(normalizedMagnitude, axis);
        }};

        auto const& controller {input.first_controller()};

        auto const isDown {[&controller, this](game_action action) {
            auto const it {_inputMapping.ControllerBindings.find(action)};
            return it != _inputMapping.ControllerBindings.end() && controller.is_button_pressed(it->second);
        }};

        if (isDown(game_action::MoveForward)) { forwardAmount += moveSpeed; }
        if (isDown(game_action::MoveBackward)) { forwardAmount -= moveSpeed; }

        if (isDown(game_action::StrafeLeft)) { strafeAmount += moveSpeed; }
        if (isDown(game_action::StrafeRight)) { strafeAmount -= moveSpeed; }

        forwardAmount -= normalizeAxis(controller.get_axis_value(input::controller::axis::LeftY)) * moveSpeed;
        strafeAmount -= normalizeAxis(controller.get_axis_value(input::controller::axis::LeftX)) * moveSpeed;
        rotateAmount += normalizeAxis(controller.get_axis_value(input::controller::axis::RightX)) * dt * controllerRotateSpeed;
        lookAmount -= normalizeAxis(controller.get_axis_value(input::controller::axis::RightY)) * dt * controllerRotateSpeed;
    }

    if (f64 const movementLength {std::hypot(forwardAmount, strafeAmount)};
        movementLength > moveSpeed && movementLength > 0.0) {
        f64 const scale {moveSpeed / movementLength};
        forwardAmount *= scale;
        strafeAmount *= scale;
    }

    _mouseX = 0;
    _mouseY = 0;
    _player.move(*_level, forwardAmount, strafeAmount, rotateAmount);
    _player.tilt(lookAmount);
}

void Plinth::action_toggle_wall()
{
    constexpr f64 USE_REACH {0.5};

    auto&     map {_level->map()};
    cell_walk walk {_player.Position, _player.Direction};
    for (; walk.entry() <= USE_REACH; walk.advance()) {
        if (map.toggle_wall(walk.cell())) { break; }       // door or push wall: toggled
        if (map.is_blocking_light(walk.cell())) { break; } // a wall is in the way
    }
}

void Plinth::action_toggle_map()
{
    _drawMap = !_drawMap;
}

void Plinth::action_cycle_map_mode()
{
    if (!_drawMap) { return; }

    auto const mapSize {_level->map().size()};
    switch (_mapMode) {
    case map_mode::Full: _mapMode = map_renderer::ShownSize(mapSize, map_mode::Far) == map_renderer::ShownSize(mapSize, map_mode::Near) ? map_mode::Near : map_mode::Far; break;
    case map_mode::Far:  _mapMode = map_mode::Near; break;
    case map_mode::Near: _mapMode = map_mode::Full; break;
    }
}

void Plinth::handle_action(game_action action)
{
    switch (action) {
    case game_action::Fire:          _player.fire(*_level, false); break;
    case game_action::AltFire:       _player.fire(*_level, true); break;
    case game_action::ToggleWall:    action_toggle_wall(); break;
    case game_action::ToggleMap:     action_toggle_map(); break;
    case game_action::CycleMapMode:  action_cycle_map_mode(); break;
    case game_action::CycleNextHand: _player.cycle_hand(true); break;
    case game_action::SlideLeft:     _player.set_move(MakeSlide(-1)); break;
    case game_action::SlideRight:    _player.set_move(MakeSlide(1)); break;
    default:
        break;
    }
}

constexpr auto make_quality(quality_level level) -> quality_settings
{
    switch (level) {
    case quality_level::Low:    return {.Resolution = {320, 180}, .VoxelPixelBudget = 8000, .LightLosSamples = 1, .MaxLights = 64, .VoxelAo = false, .Dithering = false, .ContactShadows = false, .ObjectShadows = false, .SoftPixels = 0.5f, .Bloom = 0.5};
    case quality_level::Normal: return {.Resolution = {640, 360}, .VoxelPixelBudget = 20000, .LightLosSamples = 5, .MaxLights = 128, .VoxelAo = true, .Dithering = true, .ContactShadows = true, .ObjectShadows = true, .SoftPixels = 0.5f, .Bloom = 0.5};
    case quality_level::High:   return {.Resolution = {960, 540}, .VoxelPixelBudget = 40000, .LightLosSamples = 5, .MaxLights = 256, .VoxelAo = true, .Dithering = true, .ContactShadows = true, .ObjectShadows = true, .SoftPixels = 0.5f, .Bloom = 0.5};
    case quality_level::Custom: break;
    }

    return {};
}

void Plinth::set_quality(quality_level level)
{
    set_quality(make_quality(level));
}

void Plinth::set_quality(quality_settings quality)
{
    _quality = quality;

    f64 const fov {FOV * TAU / 360.0};
    _player.Plane = _player.Plane * (std::tan(fov / 2.0) / _player.Plane.length());

    _texture->resize(_quality.Resolution, 1, gfx::texture::format::RGBA8);
    _texture->Filtering = gfx::texture::filtering::NearestNeighbor;

    _player.Settings.BobHeight = _quality.Resolution.Height / 60.0;

    _sceneRenderer.set_quality(_quality, (_quality.Resolution.Width / 2.0) / std::tan(fov / 2.0));
}

void Plinth::on_key_down(input::keyboard::event const& ev)
{
    if (ev.Repeat) { return; }

    switch (ev.ScanCode) { // NOLINT#
    case input::scan_code::BACKSPACE: {
        parent().pop_current_scene();
    } break;
    case input::scan_code::F9: {
        locate_service<gfx::render_system>().statistics().reset();
    } break;
    case input::scan_code::F11: {
        auto const fileName {[]() {
            for (i32 i {0};; ++i) {
                auto const name {std::format("screen{:02}.png", i)};
                if (!io::exists(name)) { return name; }
            }
        }()};
        std::ignore = window().copy_to_image().save(fileName);
    } break;
    case input::scan_code::F10:
        _startRecord = true;
        break;
#ifdef TCOB_DEBUG

    case input::scan_code::Q: {
        _quality.ObjectShadows = !_quality.ObjectShadows;
        set_quality(_quality);
    } break;

    case input::scan_code::K: {
        if (!_screenOverlay.ScreenEffect) {
            if (!_effect) {
                _effect = MakeDissolveEffect(_quality.Resolution);
            }
            _screenOverlay.ScreenEffect = std::ref(*_effect);
        } else {
            _screenOverlay.ScreenEffect = nullptr;
            _effect                     = nullptr;
        }

    } break;
#endif
    default: break;
    }

    auto const it {std::ranges::find_if(_inputMapping.KeyboardBindings, [&ev](auto const& binding) {
        return binding.second == ev.ScanCode;
    })};

    if (it != _inputMapping.KeyboardBindings.end()) {
        handle_action(it->first);
    }
}

void Plinth::on_controller_axis_motion(input::controller::axis_event const& ev)
{
    if (ev.Axis != input::controller::axis::RightTrigger) { return; }

    constexpr f64 pressThreshold {0.5};
    constexpr f64 releaseThreshold {0.4};

    f64 const value {static_cast<f64>(ev.Value) / static_cast<f64>(std::numeric_limits<decltype(ev.Value)>::max())};

    if (!_controllerFireDown && value >= pressThreshold) {
        _controllerFireDown = true;
        handle_action(game_action::Fire);
    } else if (_controllerFireDown && value <= releaseThreshold) {
        _controllerFireDown = false;
    }
}

void Plinth::on_controller_button_down(input::controller::button_event const& ev)
{
    auto const it {std::ranges::find_if(_inputMapping.ControllerBindings, [&ev](auto const& binding) {
        return binding.second == ev.Button;
    })};

    if (it != _inputMapping.ControllerBindings.end()) {
        handle_action(it->first);
    }
}

void Plinth::on_mouse_motion(input::mouse::motion_event const& ev)
{
    _mouseX += ev.RelativeMotion.X;
    _mouseY += ev.RelativeMotion.Y;
}

void Plinth::on_mouse_button_down(input::mouse::button_event const& /* ev */)
{
}

void Plinth::on_mouse_wheel(input::mouse::wheel_event const& ev)
{
    _player.cycle_hand(ev.Scroll.Y < 0);
}

void Plinth::on_text_input(input::keyboard::text_input_event const& ev)
{
    _keyCache += ev.Text;
    while (utf8::length(_keyCache) > 10) {
        _keyCache = utf8::remove(_keyCache, 0);
    }

    if (_keyCache.ends_with("givemap")) {
        _level->map().reveal_map();
        _screenOverlay.show_message("MAP REVEALED");
        _keyCache.clear();
        _player.Cheater = true;
        //   _screenOverlay->ScreenEffect = cheaterEffect;
    }
}

// PLACEHOLDER END
