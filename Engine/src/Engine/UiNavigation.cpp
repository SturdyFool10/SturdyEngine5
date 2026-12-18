#include <Engine/UiNavigation.hpp>

#include <Engine/EngineModule.hpp>
#include <Engine/ScreenUi.hpp>
#include <Engine/UiTree.hpp>

#include <algorithm>
#include <cmath>

namespace SFT::Engine {

    namespace {
        using Pad = WindowManager::Gamepads::Button;
        glm::vec2 center_of(const UI::InteractionTarget &target) { return target.box.position + target.box.size * 0.5f; }
    } // namespace

    UiNavigation::UiNavigation(Engine &engine, UiNavigationSurface surface, UiNavigationConfig config)
        : engine_(engine), surface_(std::move(surface)), config_(std::move(config)), listeners_(engine.input_events()) {
        install();
        // Controls are recorded from now on, so the first push already knows where they are.
        surface_([](UI::UiInput &input, UI::Context &context) {
            input.set_collect_targets(true);
            context.set_collect_interaction_targets(true);
        });
    }

    UiNavigationSurface navigation_surface(ScreenUi &ui) {
        return [&ui](const std::function<void(UI::UiInput &, UI::Context &)> &fn) { fn(ui.input(), ui.context()); };
    }

    UiNavigationSurface navigation_surface(UiTree &tree) {
        return [&tree](const std::function<void(UI::UiInput &, UI::Context &)> &fn) { tree.with_surface(fn); };
    }

    UiNavigation::~UiNavigation() {
        listeners_.reset();
        (void)engine_.update_schedule().remove_system(system_);
    }

    void UiNavigation::set_context(ContextId context) {
        context_ = context;
        listeners_.reset();
        install();
    }

    void UiNavigation::install() {
        InputEvents &bus = engine_.input_events();
        ListenerOptions options;
        options.priority = config_.listener_priority;
        options.context = context_;
        options.device_kind = InputDeviceKind::Gamepad;
        const auto on_button = [this](const InputEvent &event) {
            if (!config_.enabled) return Propagation::Continue;
            active_pad_ = event.device.id;
            const auto button = static_cast<Pad>(event.control);
            const bool press = event.type == InputEventType::ControllerButtonDown;
            const bool repeat = event.type == InputEventType::ControllerButtonRepeat;
            const bool release = event.type == InputEventType::ControllerButtonUp;
            if (button == config_.activate) {
                if (press) activate(true);
                if (release) activate(false);
                return press || release ? Propagation::Consume : Propagation::Continue;
            }
            if (button == config_.cancel && press) {
                surface_([](UI::UiInput &input, UI::Context &) { input.press_key(UI::EditKey::Escape); });
                return Propagation::Consume;
            }
            if (!press && !repeat) return Propagation::Continue;
            std::optional<UI::NavDirection> direction;
            if (button == Pad::DpadUp) direction = UI::NavDirection::Up;
            else if (button == Pad::DpadDown) direction = UI::NavDirection::Down;
            else if (button == Pad::DpadLeft) direction = UI::NavDirection::Left;
            else if (button == Pad::DpadRight) direction = UI::NavDirection::Right;
            if (!direction) return Propagation::Continue;
            if (!pressed_) move(*direction);
            return Propagation::Consume;
        };
        listeners_.add(bus.add_listener({InputEventType::ControllerButtonDown, InputEventType::ControllerButtonUp, InputEventType::ControllerButtonRepeat},
                                        on_button, options));
        // The stick is read each update (it only reports when it changes, and a held push has to repeat).
        if (!system_) {
            system_ = engine_.update_schedule().add_system([this](Ecs::EventReader<WindowStateEvent>) noexcept {
                try {
                    tick(static_cast<f32>(engine_.frame_time().unscaled_delta_seconds()));
                } catch (...) {
                }
            });
        }
    }

    bool UiNavigation::move(UI::NavDirection direction) {
        bool moved = false;
        surface_([&](UI::UiInput &input, UI::Context &context) {
            input.set_collect_targets(true);
            context.set_collect_interaction_targets(true);
            // A mouse moved the pointer since the last step: the cursor starts from there, not from the control it left.
            const glm::vec2 pointer = input.pointer().position;
            if (have_cursor_ && glm::distance(pointer, cursor_) > 2.0f) {
                current_.reset();
            }
            UI::NavQuery query;
            query.targets = context.interaction_targets();
            query.current = current_;
            query.from = pointer;
            query.direction = direction;
            // First push with no cursor yet: land on the nearest control instead of leaving it.
            navigator_.config() = config_.spatial;
            const std::optional<u32> chosen = navigator_.pick(query);
            if (!chosen) return;
            for (const UI::InteractionTarget &target : query.targets) {
                if (target.key == *chosen) {
                    current_ = target.key;
                    cursor_ = center_of(target);
                    have_cursor_ = true;
                    input.move_pointer(cursor_);
                    moved = true;
                    break;
                }
            }
        });
        return moved;
    }

    void UiNavigation::activate(bool down) {
        surface_([&](UI::UiInput &input, UI::Context &context) {
            context.set_collect_interaction_targets(true);
            if (down && !have_cursor_) {
                // Nothing selected yet: press where the pointer is.
                cursor_ = input.pointer().position;
                have_cursor_ = true;
            }
            input.move_pointer(cursor_);
            input.set_pointer_down(down);
        });
        pressed_ = down;
        if (!down) stick_direction_.reset();
    }

    void UiNavigation::tick(f32 dt) {
        navigator_.config() = config_.spatial;
        if (!config_.enabled || !config_.use_left_stick) return;
        InputEvents &bus = engine_.input_events();
        const f32 x = bus.controller_axis(active_pad_, static_cast<u32>(WindowManager::Gamepads::Axis::LeftX));
        const f32 y = bus.controller_axis(active_pad_, static_cast<u32>(WindowManager::Gamepads::Axis::LeftY));
        if (pressed_) {
            // Dragging: the stick moves the cursor itself.
            if (std::abs(x) > 0.05f || std::abs(y) > 0.05f) {
                cursor_ += glm::vec2{x, y} * config_.drag_speed * dt;
                current_.reset();
                surface_([&](UI::UiInput &input, UI::Context &) { input.move_pointer(cursor_); });
            }
            return;
        }
        std::optional<UI::NavDirection> direction;
        if (std::max(std::abs(x), std::abs(y)) >= config_.stick_threshold) {
            direction = std::abs(x) > std::abs(y) ? (x > 0 ? UI::NavDirection::Right : UI::NavDirection::Left)
                                                  : (y > 0 ? UI::NavDirection::Down : UI::NavDirection::Up);
        }
        if (!direction) {
            stick_direction_.reset();
            stick_hold_ = 0.0f;
            return;
        }
        if (stick_direction_ != direction) {
            stick_direction_ = direction;
            stick_hold_ = 0.0f;
            stick_next_ = config_.repeat_delay_seconds;
            move(*direction);
            return;
        }
        stick_hold_ += dt;
        if (stick_hold_ >= stick_next_) {
            stick_next_ = stick_hold_ + config_.repeat_interval_seconds;
            move(*direction);
        }
    }

} // namespace SFT::Engine
