/// Engine::inject_* events must take the same path as platform events: they reach the ECS event
/// channels and the UI pointer state on the next update.

#include <Async/Scheduler.hpp>
#include <Engine/ScreenUi.hpp>
#include <Engine/EngineModule.hpp>

#include <iostream>

namespace {
    int failures = 0;
    void check(bool condition, const char *message) {
        if (!condition) {
            std::cerr << "FAILED: " << message << '\n';
            ++failures;
        }
    }

    struct Seen {
        int key_presses = 0;
        int key_releases = 0;
        int text_events = 0;
        std::string text;
        int wheel_events = 0;
    };
    Seen seen;
} // namespace

int main() {
    using namespace SFT;
    Engine::Engine engine;
    const WindowManager::WindowId window{1};

    // The on-screen UI is application code; it drives itself from the same events.
    Engine::ScreenUi screen_ui{engine};

    engine.update_schedule().add_system([](Ecs::EventReader<Engine::KeyboardEvent> keys,
                                           Ecs::EventReader<Engine::TextInputEvent> text,
                                           Ecs::EventReader<Engine::MouseWheelEvent> wheel) noexcept {
        for (const Engine::KeyboardEvent &event : keys.read()) {
            (event.action == Engine::ButtonAction::Pressed ? seen.key_presses : seen.key_releases) += 1;
            if (event.key_code != WindowManager::KeyboardKey::Space) {
                seen.key_presses += 100;
            }
        }
        for (const Engine::TextInputEvent &event : text.read()) {
            ++seen.text_events;
            seen.text += event.text.utf8;
        }
        for ([[maybe_unused]] const Engine::MouseWheelEvent &event : wheel.read()) {
            ++seen.wheel_events;
        }
    });

    engine.inject_key_event(window, WindowManager::KeyboardKey::Space, true);
    engine.inject_key_event(window, WindowManager::KeyboardKey::Space, false);
    engine.inject_text_event(window, "héllo");
    engine.inject_mouse_move(window, 120.0f, 45.0f);
    engine.inject_mouse_button(window, WindowManager::MouseButton::Left, true, 120.0f, 45.0f);
    engine.inject_mouse_wheel(window, 0.0f, 1.0f);
    engine.update(1.0 / 60.0);

    check(seen.key_presses == 1 && seen.key_releases == 1, "an injected key press and release must reach KeyboardEvent readers with the right key");
    check(seen.text_events == 1 && seen.text == "héllo", "injected text must arrive intact through TextInputEvent");
    check(seen.wheel_events == 1, "an injected wheel event must reach MouseWheelEvent readers");
    const auto &pointer = screen_ui.input().pointer();
    check(pointer.position.x == 120.0f && pointer.position.y == 45.0f, "an injected pointer move must update the UI pointer position");
    check(pointer.down, "an injected left press must set the UI pointer down");

    // Text longer than one event's buffer is split, not truncated, and never mid-character.
    seen = {};
    std::string long_text;
    for (int i = 0; i < 60; ++i) {
        long_text += "é€";
    }
    engine.inject_text_event(window, long_text);
    engine.update(1.0 / 60.0);
    check(seen.text_events > 1, "over-long injected text must be split across events");
    check(seen.text == long_text, "split text must reassemble to the original");

    // ---- Interrupted interactions: nothing may stay "held" once its release can no longer arrive. ----
    const auto send_state = [&](WindowManager::WindowEventKind kind) {
        WindowManager::WindowEvent event;
        event.kind = kind;
        engine.queue_window_event(window, event);
    };
    using WindowManager::MouseButton;
    // Press with the pointer inside, then the window loses focus mid-drag (the release goes to another app).
    engine.inject_mouse_button(window, MouseButton::Left, false, 120.0f, 45.0f); // end the press from above
    engine.update(1.0 / 60.0);
    engine.inject_mouse_button(window, MouseButton::Left, true, 10.0f, 10.0f);
    engine.inject_mouse_button(window, MouseButton::Right, true, 10.0f, 10.0f);
    engine.inject_key_event(window, WindowManager::KeyboardKey::Space, true);
    engine.update(1.0 / 60.0);
    check(screen_ui.input().pointer().down, "the left press must be held before focus is lost");
    check(engine.input_state().mouse_down(MouseButton::Right), "the right press must be held (several buttons at once)");
    check(engine.input_state().key_down(WindowManager::KeyboardKey::Space), "the key must be held before focus is lost");
    send_state(WindowManager::WindowEventKind::FocusLost);
    engine.update(1.0 / 60.0);
    check(!screen_ui.input().pointer().down, "focus loss must end the UI drag");
    check(!engine.input_state().mouse_down(MouseButton::Left) && !engine.input_state().mouse_down(MouseButton::Right),
          "focus loss must leave no mouse button held in InputState");
    check(!engine.input_state().key_down(WindowManager::KeyboardKey::Space), "focus loss must release held keys");
    check(engine.input_state().mouse_just_released(MouseButton::Left), "the engine-made release must be reported as a release");

    // A new interaction right after the interrupted one works normally.
    engine.inject_mouse_move(window, 30.0f, 30.0f);
    engine.inject_mouse_button(window, MouseButton::Left, true, 30.0f, 30.0f);
    engine.update(1.0 / 60.0);
    check(screen_ui.input().pointer().down && engine.input_state().mouse_down(MouseButton::Left),
          "a press right after an interrupted one must be a normal press");
    engine.inject_mouse_button(window, MouseButton::Left, false, 30.0f, 30.0f);
    engine.update(1.0 / 60.0);
    check(!screen_ui.input().pointer().down, "a normal release after recovery must end the press");

    // Minimizing or hiding mid-drag ends it too; a window that never had a press is left alone.
    for (const auto kind : {WindowManager::WindowEventKind::Minimized, WindowManager::WindowEventKind::Hidden}) {
        engine.inject_mouse_button(window, MouseButton::Left, true, 5.0f, 5.0f);
        engine.update(1.0 / 60.0);
        send_state(kind);
        engine.update(1.0 / 60.0);
        check(!screen_ui.input().pointer().down && !engine.input_state().mouse_down(MouseButton::Left),
              "minimize/hide mid-drag must end the press");
    }
    // The engine-made release must not drag the pointer to the origin.
    check(screen_ui.input().pointer().position.x == 5.0f, "a synthetic release must not move the pointer");
    Async::Scheduler::shutdown();
    return failures == 0 ? 0 : 1;
}
