#include <Engine/ScreenUi.hpp>

#include <Engine/EngineModule.hpp>

namespace SFT::Engine {

    void apply_window_event(UI::UiInput &input, const MouseMoveEvent &event, glm::vec2 pixel_density) noexcept {
        // Mouse events arrive in window coordinates; UiInput works in framebuffer pixels.
        input.set_pointer_touch(event.source.origin != WindowManager::EventOrigin::Hardware);
        input.move_pointer(glm::vec2{event.mouse.x, event.mouse.y} * pixel_density);
        // Every motion event says which buttons are down *now*. A release that happened outside the window (or while
        // another window had focus) is never delivered as a button event, so a drag would stay held forever; the first
        // motion afterwards (including the pointer coming back) puts the state right.
        constexpr u32 left_button_mask = 1u; // SDL_BUTTON_LMASK
        if (input.pointer().down && (event.mouse.buttons & left_button_mask) == 0) {
            input.set_pointer_down(false);
        }
    }

    void apply_window_event(UI::UiInput &input, const MouseButtonEvent &event, glm::vec2 pixel_density) noexcept {
        if (event.mouse.button_code != WindowManager::MouseButton::Left) {
            return;
        }
        // A synthetic release carries no position; the pointer stays where it was.
        if (!event.synthetic) {
            input.set_pointer_touch(event.source.origin != WindowManager::EventOrigin::Hardware);
            input.move_pointer(glm::vec2{event.mouse.x, event.mouse.y} * pixel_density);
        }
        if (event.cancelled) {
            input.cancel_pointer();
            return;
        }
        input.set_pointer_down(event.action == ButtonAction::Pressed);
    }

    void apply_window_event(UI::UiInput &input, const TouchEvent &event, glm::vec2 pixel_density) noexcept {
        using Kind = WindowManager::WindowEventKind;
        if (event.touch.surface != WindowManager::TouchSurface::Touchscreen && event.touch.surface != WindowManager::TouchSurface::Unknown) {
            return;
        }
        const bool lifted = event.kind == Kind::TouchUp || event.kind == Kind::TouchCanceled;
        input.set_touch(event.touch.finger, glm::vec2{event.touch.x, event.touch.y} * pixel_density, !lifted, event.touch.pressure,
                        event.kind == Kind::TouchCanceled);
    }

    void apply_gesture(UI::UiInput &input, const Gesture &gesture, glm::vec2 pixel_density) noexcept {
        const glm::vec2 center = glm::vec2{gesture.x, gesture.y} * pixel_density;
        switch (gesture.kind) {
            case GestureKind::Tap: input.add_tap(gesture.taps, center, 1); break;
            case GestureKind::TwoFingerTap: input.add_tap(1, center, 2); break;
            case GestureKind::LongPress: input.add_long_press(center); break;
            case GestureKind::Pan: input.add_pan(glm::vec2{gesture.dx, gesture.dy} * pixel_density, center); break;
            case GestureKind::Swipe: input.add_swipe(glm::vec2{gesture.vx, gesture.vy} * pixel_density); break;
            case GestureKind::Pinch: input.add_pinch(1.0f + gesture.scale_delta / std::max(gesture.scale - gesture.scale_delta, 1.0e-3f), gesture.scale, center); break;
            case GestureKind::Rotate: input.add_rotation(gesture.rotation_delta, center); break;
            case GestureKind::PanBegin:
            case GestureKind::PanEnd: break;
        }
    }

    void apply_window_event(UI::UiInput &input, const MouseWheelEvent &event) noexcept {
        input.add_scroll({-event.wheel.x, event.wheel.y});
    }

    void apply_window_event(UI::UiInput &input, const TextInputEvent &event) { input.add_text(event.text.utf8); }

    void apply_window_event(UI::UiInput &input, const TextEditingEvent &event) { input.set_composition(event.text.utf8); }

    void apply_window_event(UI::UiInput &input, const KeyboardEvent &event) {
        // Modifiers are tracked as held state and are not edits themselves.
        if (event.key_code == KeyboardKey::LeftShift || event.key_code == KeyboardKey::RightShift) {
            input.set_shift_held(event.pressed());
            return;
        }
        if (event.key_code == KeyboardKey::LeftControl || event.key_code == KeyboardKey::RightControl) {
            input.set_word_modifier_held(event.pressed());
            return;
        }
        if (!event.pressed()) {
            return;
        }
        if (input.word_modifier_held()) {
            switch (event.key_code) {
                case KeyboardKey::A: input.press_key(UI::EditKey::SelectAll); break;
                case KeyboardKey::C: input.press_key(UI::EditKey::Copy); break;
                case KeyboardKey::X: input.press_key(UI::EditKey::Cut); break;
                case KeyboardKey::V: input.press_key(UI::EditKey::Paste); break;
                case KeyboardKey::Z: input.press_key(input.shift_held() ? UI::EditKey::Redo : UI::EditKey::Undo); break;
                case KeyboardKey::Y: input.press_key(UI::EditKey::Redo); break;
                default: break;
            }
        }
        switch (event.key_code) {
            case KeyboardKey::Left: input.press_key(UI::EditKey::Left); break;
            case KeyboardKey::Right: input.press_key(UI::EditKey::Right); break;
            case KeyboardKey::Up: input.press_key(UI::EditKey::Up); break;
            case KeyboardKey::Down: input.press_key(UI::EditKey::Down); break;
            case KeyboardKey::Home: input.press_key(UI::EditKey::Home); break;
            case KeyboardKey::End: input.press_key(UI::EditKey::End); break;
            case KeyboardKey::Backspace: input.press_key(UI::EditKey::Backspace); break;
            case KeyboardKey::Delete: input.press_key(UI::EditKey::Delete); break;
            case KeyboardKey::Enter: input.press_key(UI::EditKey::Enter); break;
            case KeyboardKey::Escape: input.press_key(UI::EditKey::Escape); break;
            default: break;
        }
    }

    ScreenUi::ScreenUi(Engine &engine) : engine_(engine) {
        systems_.push_back(engine.update_schedule().add_system(
            [this](Ecs::EventReader<MouseMoveEvent> mouse_move, Ecs::EventReader<MouseButtonEvent> mouse_button,
                   Ecs::EventReader<MouseWheelEvent> mouse_wheel, Ecs::EventReader<TouchEvent> touch) noexcept {
                const auto wanted = [this](WindowManager::WindowId window) { return !window_ || *window_ == window; };
                for (const MouseMoveEvent &event : mouse_move.read()) {
                    if (wanted(event.window)) apply_window_event(surface_.input(), event, pixel_density_for(event.window));
                }
                for (const MouseButtonEvent &event : mouse_button.read()) {
                    if (wanted(event.window)) apply_window_event(surface_.input(), event, pixel_density_for(event.window));
                }
                for (const MouseWheelEvent &event : mouse_wheel.read()) {
                    if (wanted(event.window)) apply_window_event(surface_.input(), event);
                }
                for (const TouchEvent &event : touch.read()) {
                    if (wanted(event.window)) apply_window_event(surface_.input(), event, pixel_density_for(event.window));
                }
                const glm::vec2 density = pixel_density_for(window_ ? *window_ : WindowManager::WindowId{});
                for (const Gesture &gesture : engine_.input_state().gestures()) {
                    apply_gesture(surface_.input(), gesture, window_ ? density : glm::vec2{1.0f});
                }
            }));
        systems_.push_back(engine.update_schedule().add_system(
            [this](Ecs::EventReader<KeyboardEvent> keyboard, Ecs::EventReader<TextInputEvent> text,
                   Ecs::EventReader<TextEditingEvent> text_editing) noexcept {
                const auto wanted = [this](WindowManager::WindowId window) { return !window_ || *window_ == window; };
                for (const KeyboardEvent &event : keyboard.read()) {
                    if (wanted(event.window)) apply_window_event(surface_.input(), event);
                }
                for (const TextInputEvent &event : text.read()) {
                    if (wanted(event.window)) apply_window_event(surface_.input(), event);
                }
                for (const TextEditingEvent &event : text_editing.read()) {
                    if (wanted(event.window)) apply_window_event(surface_.input(), event);
                }
            }));
        // Losing focus mid-drag (alt-tab, a popup from another app) means the release will go to someone else: cancel the
        // press so widgets drop their drags instead of waiting for it.
        systems_.push_back(engine.update_schedule().add_system(
            [this](Ecs::EventReader<WindowStateEvent> state) noexcept {
                for (const WindowStateEvent &event : state.read()) {
                    if (event.kind == WindowManager::WindowEventKind::FocusLost && (!window_ || *window_ == event.window) &&
                        surface_.input().pointer().down) {
                        surface_.input().cancel_pointer();
                    }
                }
            }));
        // A live device switch destroys the UI's GPU renderer against the old device while it is still alive; the
        // layout context (fonts, text caches, widget state) is kept and `ensure_ready` rebuilds the renderer.
        device_observer_ = engine.add_device_observer([this](const DeviceChangeEvent &event) {
            if (event.kind == DeviceChangeKind::Switching) {
                release_gpu_objects();
            }
        });
    }

    ScreenUi::~ScreenUi() {
        engine_.remove_device_observer(device_observer_);
        for (const Ecs::SystemHandle system : systems_) {
            (void)engine_.update_schedule().remove_system(system);
        }
        if (RHI::RhiDevice *device = engine_.rhi_device()) {
            surface_.destroy(*device);
        }
    }

    bool ScreenUi::ensure_ready(RHI::Format color_format) {
        RHI::RhiDevice *device = engine_.rhi_device();
        return device != nullptr && surface_.ensure_ready(*device, color_format);
    }

    const WindowSnapshot *ScreenUi::tracked_window() const noexcept {
        const WindowState &windows = engine_.window_state();
        return window_ ? windows.find(*window_) : windows.primary();
    }

    glm::vec2 ScreenUi::pixel_density_for(WindowManager::WindowId window) const noexcept {
        const WindowSnapshot *snapshot = engine_.window_state().find(window);
        return snapshot != nullptr ? snapshot->pixel_density() : glm::vec2{1.0f};
    }

    UI::Context &ScreenUi::begin_frame(glm::vec2 viewport, f32 delta_seconds) {
        if (const WindowSnapshot *window = tracked_window()) {
            surface_.set_content_scale(window->content_scale);
        }
        surface_.set_texture_resolver(engine_.renderer());
        return surface_.begin_frame(viewport, delta_seconds);
    }

    std::vector<Renderer::OverlayPass> ScreenUi::finish_overlays(UI::UiOverlayOptions options) {
        return surface_.finish_overlays(engine_.renderer(), std::move(options));
    }

    Renderer::OverlayPass ScreenUi::finish_overlay(UI::UiOverlayOptions options) {
        return surface_.finish_overlay(engine_.renderer(), std::move(options));
    }

    void ScreenUi::release_gpu_objects() noexcept {
        if (RHI::RhiDevice *device = engine_.rhi_device()) {
            surface_.release_renderer(*device);
        }
    }

} // namespace SFT::Engine
