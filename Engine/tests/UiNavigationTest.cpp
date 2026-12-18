/// Controller navigation moves a cursor between a UI's controls by where they are on screen, presses them, and yields to the application.

#include <Async/Scheduler.hpp>
#include <Engine/EngineModule.hpp>
#include <Engine/UiNavigation.hpp>
#include <Engine/UiTree.hpp>

namespace {
    using namespace SFT;
    int failures = 0;
    void check(bool condition, const char *message) {
        if (!condition) {
            Foundation::log_error("FAILED: {}", message);
            ++failures;
        }
    }
    UString id(std::string_view text) { return UString{text}; }
    namespace Pads = WindowManager::Gamepads;
} // namespace

int main() {
    Engine::Engine engine;
    const WindowManager::WindowId window{1};
    Engine::WindowSnapshot snapshot{};
    snapshot.id = window;
    snapshot.size = {400u, 400u};
    snapshot.framebuffer_size = {400u, 400u};
    engine.window_state().sync({snapshot}, window);

    int clicked_b = 0;
    const Ecs::Entity entity = engine.spawn_ui_tree({.name = "menu", .target = Engine::UiHeadlessTarget{{200u, 200u}}, .builder = [&](Engine::UiTreeFrame &frame) {
        auto root = frame.ui.element(UI::ElementDecl{.direction = UI::LayoutDirection::TopToBottom});
        for (const char *name : {"a", "b", "c"}) {
            auto box = frame.ui.element(UI::ElementDecl{.sizing = {UI::SizingAxis::fixed(50.0f), UI::SizingAxis::fixed(50.0f)}, .id = id(name)});
            if (frame.ui.hovered(id(name)) && name[0] == 'b' && frame.ui.clicked(id(name))) ++clicked_b;
            else if (std::string_view{name} == "b" && frame.ui.clicked(id(name))) ++clicked_b;
        }
    }, .rebuild = Engine::UiRebuildPolicy::EveryUpdate});
    Engine::UiTree tree = *engine.ecs_world().get_component<Engine::UiTree>(entity);

    Engine::UiNavigation nav{engine, Engine::navigation_surface(tree)};
    engine.update(1.0 / 60.0);
    engine.update(1.0 / 60.0);

    const auto press = [&](Pads::Button button, Engine::InputEventType type = Engine::InputEventType::ControllerButtonDown) {
        Engine::InputEvent event;
        event.type = type;
        event.device = {Engine::InputDeviceKind::Gamepad, 1};
        event.control = static_cast<u32>(button);
        return engine.input_events().dispatch(event);
    };
    const auto pointer = [&] {
        glm::vec2 position{-1.0f};
        tree.with_surface([&](UI::UiInput &input, UI::Context &) { position = input.pointer().position; });
        return position;
    };

    // First push: no cursor yet, so it lands on the control nearest the pointer (a at the top-left); then down goes to b, then c.
    press(Pads::Button::DpadDown);
    engine.update(1.0 / 60.0);
    const glm::vec2 first = pointer();
    check(first.x > 0.0f && first.y > 0.0f && first.y < 50.0f, "the first push lands on the control nearest the pointer");
    press(Pads::Button::DpadDown);
    engine.update(1.0 / 60.0);
    const glm::vec2 second = pointer();
    check(second.y > 50.0f && second.y < 100.0f, "pushing down moves to the control below, by where it is");
    press(Pads::Button::DpadUp);
    engine.update(1.0 / 60.0);
    check(pointer().y < 50.0f, "pushing up moves back");

    // Activate presses the control under the cursor.
    press(Pads::Button::DpadDown);
    engine.update(1.0 / 60.0);
    press(Pads::Button::South);
    engine.update(1.0 / 60.0);
    press(Pads::Button::South, Engine::InputEventType::ControllerButtonUp);
    engine.update(1.0 / 60.0);
    check(clicked_b >= 1, "activate presses the control the cursor is on");

    // An application listener at a higher priority consumes the event and navigation does not move.
    const glm::vec2 before = pointer();
    const auto blocker = engine.input_events().add_listener(Engine::InputEventType::ControllerButtonDown,
                                                            [](const Engine::InputEvent &) { return Engine::Propagation::Consume; }, {.priority = 0});
    press(Pads::Button::DpadDown);
    engine.update(1.0 / 60.0);
    check(pointer() == before, "a listener that consumes the event keeps navigation out of it");
    engine.input_events().remove_listener(blocker);

    // The override picks the destination.
    nav.config().spatial.override_move = [&](const UI::NavQuery &query) -> std::optional<UI::NavChoice> {
        for (const auto &target : query.targets) {
            if (target.box.position.y < 1.0f) return UI::NavChoice{target.key};
        }
        return std::nullopt;
    };
    press(Pads::Button::DpadDown);
    engine.update(1.0 / 60.0);
    check(pointer().y < 50.0f, "an application's override decides where a push goes");

    nav.set_enabled(false);
    const glm::vec2 parked = pointer();
    press(Pads::Button::DpadDown);
    engine.update(1.0 / 60.0);
    check(pointer() == parked, "a disabled navigation does nothing");

    Async::Scheduler::shutdown();
    return failures == 0 ? 0 : 1;
}
