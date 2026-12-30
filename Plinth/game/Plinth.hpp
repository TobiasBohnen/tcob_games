// Copyright (c) 2026 Tobias Bohnen
//
// This software is released under the MIT License.
// https://opensource.org/licenses/MIT

#pragma once

#include <future>
#include <memory>
#include <unordered_map>
#include <vector>

#include "Common.hpp"
#include "Engine.hpp"
#include "MapRenderer.hpp"
#include "Player.hpp"
#include "Quality.hpp"
#include "SceneRenderer.hpp"
#include "ScreenEffect.hpp"
#include "ScreenOverlay.hpp"
#include "TextureCache.hpp"

enum class game_action : u8 {
    MoveForward,
    MoveBackward,
    StrafeLeft,
    StrafeRight,
    RotateLeft,
    RotateRight,
    LookUp,
    LookDown,
    Fire,
    AltFire,
    ToggleWall,
    ToggleMap,
    CycleMapMode,
    CycleNextHand,
    SlideLeft,
    SlideRight
};

struct input_mapping {
    std::unordered_map<game_action, input::scan_code> KeyboardBindings {
        {game_action::MoveForward, input::scan_code::W},
        {game_action::MoveBackward, input::scan_code::S},
        {game_action::StrafeLeft, input::scan_code::A},
        {game_action::StrafeRight, input::scan_code::D},
        {game_action::RotateLeft, input::scan_code::LEFT},
        {game_action::RotateRight, input::scan_code::RIGHT},
        {game_action::LookUp, input::scan_code::UP},
        {game_action::LookDown, input::scan_code::DOWN},
        {game_action::Fire, input::scan_code::F},
        {game_action::ToggleWall, input::scan_code::SPACE},
        {game_action::ToggleMap, input::scan_code::TAB},
        {game_action::CycleMapMode, input::scan_code::M},
        {game_action::CycleNextHand, input::scan_code::E},
        {game_action::SlideLeft, input::scan_code::Z},
        {game_action::SlideRight, input::scan_code::C}};

    std::unordered_map<game_action, input::controller::button> ControllerBindings {
        {game_action::MoveForward, input::controller::button::DPadUp},
        {game_action::MoveBackward, input::controller::button::DPadDown},
        {game_action::StrafeLeft, input::controller::button::DPadLeft},
        {game_action::StrafeRight, input::controller::button::DPadRight},
        {game_action::Fire, input::controller::button::A},
        {game_action::ToggleWall, input::controller::button::X},
        {game_action::ToggleMap, input::controller::button::Back},
        {game_action::CycleNextHand, input::controller::button::Y},
        {game_action::SlideLeft, input::controller::button::LeftShoulder},
        {game_action::SlideRight, input::controller::button::RightShoulder}};
};

class Plinth final : public scene {
public:
    explicit Plinth(game& game);
    ~Plinth() override;

    void on_start() override;

    void on_draw_to(gfx::render_target& target, transform const& xform) override;
    void on_fixed_update(milliseconds deltaTime) override;
    void on_update(milliseconds deltaTime) override;

    void on_key_down(input::keyboard::event const& ev) override;
    void on_controller_axis_motion(input::controller::axis_event const& ev) override;
    void on_controller_button_down(input::controller::button_event const& ev) override;
    void on_mouse_motion(input::mouse::motion_event const& ev) override;
    void on_mouse_button_down(input::mouse::button_event const& ev) override;
    void on_mouse_wheel(input::mouse::wheel_event const& ev) override;

    void on_text_input(input::keyboard::text_input_event const& ev) override;

private:
    void handle_action(game_action action);

    void move_player(milliseconds deltaTime);

    void action_toggle_wall();
    void action_toggle_map();
    void action_cycle_map_mode();

    void set_quality(quality_level level);
    void set_quality(quality_settings quality);

    std::unique_ptr<texture_cache> _cache;
    std::unique_ptr<level>         _level;
    player                         _player;

    scene_renderer                 _sceneRenderer;
    screen_overlay                 _screenOverlay;
    map_renderer                   _mapRenderer;
    quality_settings               _quality;
    bool                           _drawMap {false};
    map_mode                       _mapMode {map_mode::Full};
    std::shared_ptr<screen_effect> _effect;

    i32           _mouseX {0};
    i32           _mouseY {0};
    bool          _controllerFireDown {false};
    utf8_string   _keyCache;
    input_mapping _inputMapping {};

    engine _engine;

    asset_owner_ptr<gfx::material> _material;
    asset_owner_ptr<gfx::texture>  _texture;
    gfx::renderer                  _renderer {gfx::buffer_usage_hint::StaticDraw};

    std::vector<gfx::image_frame> _frames;
    milliseconds                  _frameTimer {0};
    bool                          _startRecord {false};
    std::future<bool>             _clipFtr;
};
