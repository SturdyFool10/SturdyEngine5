// The interaction layer the application used to hand-roll: click-outside that ignores the click that opened a popup, double clicks, drag and
// drop, tweens, anchored popovers that flip, named layers, floating children clipped to their parent, and containers that scroll once their
// content outgrows a maximum height. All CPU: a layout context and a hand-made pointer.

#include <Renderer/UI/UI.hpp>
#include <Renderer/UI/IdTable.hpp>
#include <Renderer/UI/Popover.hpp>
#include <Renderer/UI/Collapsible.hpp>
#include <Renderer/UI/TextInput.hpp>

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>
#include <Renderer/Text/Text.hpp>
#include <Renderer/Text/EmbeddedFont.hpp>

#undef assert
#define assert(condition)               \
    ((condition) ? static_cast<void>(0) \
                 : (std::fprintf(stderr, "check failed at %s:%d: %s\n", __FILE__, __LINE__, #condition), std::abort()))

namespace {

    using namespace SFT;

    constexpr glm::vec2 kViewport{400.0f, 300.0f};
    constexpr f32 kDt = 1.0f / 60.0f;

    UI::Context make_context() {
        UI::Context::Config config{};
        config.load_default_font = false;
        auto created = UI::Context::create(config);
        assert(created.has_value());
        return std::move(*created);
    }

    UI::ElementDecl box(const char *id, f32 w, f32 h) {
        return UI::ElementDecl{.sizing = {UI::SizingAxis::fixed(w), UI::SizingAxis::fixed(h)},
                               .background_color = UI::Color{1.0, 1.0, 1.0, 1.0},
                               .id = UString{id}};
    }

    bool near(f32 a, f32 b, f32 eps = 1.0e-3f) { return std::abs(a - b) <= eps; }

    void id_table() {
        UI::IdTable<int> table;
        assert(table.empty() && table.find(7) == nullptr);
        for (u32 id = 0; id < 1000; ++id) {
            table.insert_or_assign(id * 2654435761u, static_cast<int>(id));
        }
        assert(table.size() == 1000);
        for (u32 id = 0; id < 1000; ++id) {
            const int *found = table.find(id * 2654435761u);
            assert(found != nullptr && *found == static_cast<int>(id));
        }
        table.insert_or_assign(0u, -1); // id 0 is usable
        assert(table.find(0u) != nullptr && *table.find(0u) == -1);
        table.insert_or_assign(5u, 1);
        table.insert_or_assign(5u, 2);
        assert(*table.find(5u) == 2);
        const usize before = table.size();
        table.clear();
        assert(table.empty() && table.find(5u) == nullptr && before > 1000);
        table.insert_or_assign(5u, 3);
        assert(*table.find(5u) == 3);
        static_assert(sizeof(UI::Context::DragInfo) <= 48, "DragInfo stays small");
    }

    void layers() {
        static_assert(UI::z_index(UI::UiLayer::Popover, 3) == 3003);
        static_assert(UI::z_index(UI::UiLayer::Modal) > UI::z_index(UI::UiLayer::Popover, 999));
        static_assert(UI::z_index(UI::UiLayer::Base, 5000) == 999, "a sub-order never leaves its layer");
        static_assert(static_cast<int>(UI::UiLayer::Debug) < 32767, "every layer fits a floating z");
        assert(UI::FloatingConfig{}.clip_to == UI::FloatingClipTo::Auto);
    }

    void popovers() {
        const UI::ElementBounds anchor{.position = {100.0f, 100.0f}, .size = {80.0f, 30.0f}};
        // Room below: opens below, aligned to the anchor's left edge, `gap` away.
        {
            const UI::PopoverPlacement p = UI::place_popover(anchor, {120.0f, 100.0f}, {400.0f, 600.0f});
            assert(p.side == UI::PopoverSide::Bottom && !p.flipped);
            assert(near(p.position.x, 100.0f) && near(p.position.y, 134.0f));
        }
        // No room below, room above: flips.
        {
            const UI::ElementBounds low{.position = {100.0f, 500.0f}, .size = {80.0f, 30.0f}};
            const UI::PopoverPlacement p = UI::place_popover(low, {120.0f, 200.0f}, {400.0f, 600.0f});
            assert(p.side == UI::PopoverSide::Top && p.flipped);
            assert(near(p.position.y, 500.0f - 4.0f - 200.0f));
        }
        // Flip disabled: stays and is slid back into the window instead.
        {
            const UI::ElementBounds low{.position = {100.0f, 500.0f}, .size = {80.0f, 30.0f}};
            UI::PopoverOptions options;
            options.flip = false;
            const UI::PopoverPlacement p = UI::place_popover(low, {120.0f, 200.0f}, {400.0f, 600.0f}, options);
            assert(p.side == UI::PopoverSide::Bottom && !p.flipped);
            assert(near(p.position.y, 600.0f - 8.0f - 200.0f));
        }
        // Too wide for the room on the right: shifts left to stay on screen, keeps its margin.
        {
            const UI::ElementBounds right{.position = {350.0f, 100.0f}, .size = {40.0f, 30.0f}};
            const UI::PopoverPlacement p = UI::place_popover(right, {120.0f, 50.0f}, {400.0f, 600.0f});
            assert(near(p.position.x, 400.0f - 8.0f - 120.0f));
        }
        // Alignment: centered and end-aligned, and a popover to the side.
        {
            UI::PopoverOptions options;
            options.align = UI::PopoverAlign::Center;
            assert(near(UI::place_popover(anchor, {120.0f, 50.0f}, {400.0f, 600.0f}, options).position.x, 140.0f - 60.0f));
            options.align = UI::PopoverAlign::End;
            assert(near(UI::place_popover(anchor, {120.0f, 50.0f}, {400.0f, 600.0f}, options).position.x, 180.0f - 120.0f));
            options = {};
            options.side = UI::PopoverSide::Right;
            const UI::PopoverPlacement p = UI::place_popover(anchor, {120.0f, 50.0f}, {400.0f, 600.0f}, options);
            assert(near(p.position.x, 184.0f) && near(p.position.y, 100.0f));
        }
        // From a context: the anchor is read from the last frame, and the pointer stands in when there is none.
        {
            UI::Context ui = make_context();
            for (int frame = 0; frame < 2; ++frame) {
                UI::PointerState pointer;
                pointer.position = {250.0f, 220.0f};
                ui.begin_layout(kViewport, pointer, kDt);
                {
                    auto root = ui.element(UI::ElementDecl{.direction = UI::LayoutDirection::TopToBottom});
                    { auto spacer = ui.element(UI::ElementDecl{.sizing = {UI::SizingAxis::fixed(10.0f), UI::SizingAxis::fixed(60.0f)}}); }
                    auto anchor_element = ui.element(box("anchor", 80.0f, 30.0f));
                    const UI::PopoverPlacement known = UI::place_popover(ui, UString{"anchor"}, {100.0f, 50.0f});
                    assert(known.anchored == (frame == 1));
                    if (frame == 1) {
                        assert(near(known.position.x, 8.0f) && near(known.position.y, 94.0f)); // x: pulled in to the viewport margin
                    } else {
                        assert(near(known.position.x, 250.0f)); // hangs off the pointer
                    }
                }
                (void)ui.finish_frame();
            }
        }
        const UI::FloatingConfig floating = UI::popover_floating(UI::PopoverPlacement{.position = {12.0f, 34.0f}});
        assert(floating.attach_to == UI::FloatingAttachTo::Root && near(floating.offset.x, 12.0f) && floating.z_index == 3000);
    }

    void click_outside_ignores_the_opening_click() {
        UI::Context ui = make_context();
        const auto run = [&](bool pressed, glm::vec2 at, bool show_popup, bool *outside, u8 clicks = 0) {
            UI::PointerState pointer;
            pointer.position = at;
            pointer.down = pressed;
            pointer.pressed = pressed;
            pointer.press_position = pressed ? std::optional<glm::vec2>{at} : std::nullopt;
            pointer.click_count = pressed ? (clicks != 0 ? clicks : u8{1}) : u8{0};
            ui.begin_layout(kViewport, pointer, kDt);
            {
                auto root = ui.element(UI::ElementDecl{});
                auto button = ui.element(box("button", 80.0f, 30.0f));
                if (show_popup) {
                    auto popup = ui.element(UI::ElementDecl{.sizing = {UI::SizingAxis::fixed(120.0f), UI::SizingAxis::fixed(80.0f)},
                                                            .background_color = UI::Color{0.0, 0.0, 0.0, 1.0},
                                                            .id = UString{"popup"},
                                                            .floating = UI::popover_floating(UI::PopoverPlacement{.position = {200.0f, 100.0f}})});
                    if (outside != nullptr) {
                        *outside = ui.clicked_outside(UString{"popup"});
                    }
                }
            }
            (void)ui.finish_frame();
        };
        bool outside = true;
        run(false, {40.0f, 15.0f}, false, nullptr); // warm-up: the button has bounds
        // The click on the button opens the popup in the same frame: it is not "outside" of something that did not exist.
        run(true, {40.0f, 15.0f}, true, &outside);
        assert(!outside);
        // The popup now exists; the button is still held, no fresh press.
        run(false, {40.0f, 15.0f}, true, &outside);
        assert(!outside);
        // A click inside the popup is not outside it.
        run(true, {250.0f, 140.0f}, true, &outside);
        assert(!outside);
        run(false, {250.0f, 140.0f}, true, &outside);
        // A click elsewhere is.
        run(true, {20.0f, 250.0f}, true, &outside);
        assert(outside);

        // The same click arriving a frame after the popup first appears (the app opened it from last frame's click): still the same press.
        UI::Context late = make_context();
        {
            const auto frame = [&](bool pressed, glm::vec2 at, bool show_popup, bool *out) {
                UI::PointerState pointer;
                pointer.position = at;
                pointer.down = pressed;
                pointer.pressed = pressed;
                pointer.press_position = pressed ? std::optional<glm::vec2>{at} : std::nullopt;
                late.begin_layout(kViewport, pointer, kDt);
                {
                    auto root = late.element(UI::ElementDecl{});
                    if (show_popup) {
                        auto popup = late.element(box("popup", 50.0f, 50.0f));
                        *out = late.clicked_outside(UString{"popup"});
                    }
                }
                (void)late.finish_frame();
            };
            bool result = true;
            frame(false, {300.0f, 250.0f}, false, &result);
            frame(true, {300.0f, 250.0f}, true, &result); // opened by this very press
            assert(!result);
            frame(false, {300.0f, 250.0f}, true, &result);
            frame(true, {300.0f, 250.0f}, true, &result); // a second, separate press elsewhere
            assert(result);
        }
    }

    void double_clicks() {
        UI::Context ui = make_context();
        const auto run = [&](bool pressed, u8 count) {
            UI::PointerState pointer;
            pointer.position = {40.0f, 15.0f};
            pointer.down = pressed;
            pointer.pressed = pressed;
            pointer.press_position = pressed ? std::optional<glm::vec2>{pointer.position} : std::nullopt;
            pointer.click_count = count;
            ui.begin_layout(kViewport, pointer, kDt);
            bool single = false;
            bool dbl = false;
            {
                auto root = ui.element(UI::ElementDecl{});
                auto button = ui.element(box("button", 80.0f, 30.0f));
                single = ui.clicked(UString{"button"});
                dbl = ui.double_clicked(UString{"button"});
            }
            (void)ui.finish_frame();
            return std::pair{single, dbl};
        };
        (void)run(false, 0);
        assert(run(true, 1) == std::pair(true, false));
        (void)run(false, 0);
        assert(run(true, 2) == std::pair(true, true));
        assert(run(false, 0) == std::pair(false, false));
        // A source that does not count presses: every press is a single click.
        assert(run(true, 0) == std::pair(true, false));
    }

    void drag_and_drop() {
        UI::Context ui = make_context();
        struct Seen {
            bool dragging = false;
            UI::Context::DragInfo drag;
            UI::Context::DropInfo drop;
        };
        const auto run = [&](glm::vec2 at, bool down, bool pressed, bool released, bool cancelled = false) {
            UI::PointerState pointer;
            pointer.position = at;
            pointer.down = down;
            pointer.pressed = pressed;
            pointer.released = released;
            pointer.cancelled = cancelled;
            pointer.press_position = pressed ? std::optional<glm::vec2>{at} : std::nullopt;
            ui.begin_layout(kViewport, pointer, kDt);
            Seen seen;
            {
                auto root = ui.element(UI::ElementDecl{.direction = UI::LayoutDirection::TopToBottom, .child_gap = 10});
                {
                    auto source = ui.element(box("row-a", 100.0f, 50.0f));
                    ui.drag_source(UString{"row-a"}, 7);
                }
                {
                    auto target = ui.element(box("row-b", 100.0f, 50.0f));
                    seen.drop = ui.drop_target(UString{"row-b"});
                }
                seen.dragging = ui.dragging(UString{"row-a"});
                seen.drag = ui.drag();
            }
            (void)ui.finish_frame();
            return seen;
        };
        (void)run({300.0f, 250.0f}, false, false, false); // layout exists
        // Press on the source: armed, not yet a drag.
        Seen s = run({10.0f, 10.0f}, true, true, false);
        assert(!s.dragging && !s.drag.active);
        // A wiggle inside the threshold is still not a drag.
        s = run({12.0f, 11.0f}, true, false, false);
        assert(!s.drag.active);
        // Far enough: a drag, carrying the payload, over the second row (y 60..110).
        s = run({10.0f, 70.0f}, true, false, false);
        assert(s.dragging && s.drag.active && !s.drag.dropped && s.drag.payload == 7);
        assert(near(s.drag.start.y, 10.0f) && near(s.drag.delta.y, 60.0f));
        assert(s.drop.over && !s.drop.dropped && s.drop.payload == 7);
        // Released over the target: the drop frame.
        s = run({10.0f, 70.0f}, false, false, true);
        assert(s.drag.active && s.drag.dropped && s.drop.dropped && s.drop.payload == 7);
        assert(near(s.drop.local.y, 10.0f) && near(s.drop.fraction.y, 0.2f) && near(s.drop.fraction.x, 0.1f));
        // The next frame the drag is over.
        s = run({10.0f, 70.0f}, false, false, false);
        assert(!s.drag.active && !s.drop.over && !s.dragging);

        // Released away from every target: it ends, nothing drops on a target.
        (void)run({10.0f, 10.0f}, true, true, false);
        s = run({300.0f, 250.0f}, true, false, false);
        assert(s.drag.active && !s.drop.over);
        s = run({300.0f, 250.0f}, false, false, true);
        assert(s.drag.dropped && !s.drop.dropped);
        (void)run({300.0f, 250.0f}, false, false, false);

        // Cancelled (focus lost, Escape): no drop at all.
        (void)run({10.0f, 10.0f}, true, true, false);
        s = run({10.0f, 70.0f}, true, false, false);
        assert(s.drag.active);
        s = run({10.0f, 70.0f}, false, false, false, true);
        assert(!s.drag.active && !s.drop.dropped);

        // A press that never moved is a click, not a drag, and releasing it drops nothing.
        (void)run({10.0f, 10.0f}, true, true, false);
        s = run({10.0f, 10.0f}, false, false, true);
        assert(!s.drag.active);
    }

    void tweens() {
        UI::Context ui = make_context();
        const auto frame = [&](f32 target, bool ask = true, f32 *active_out = nullptr) {
            ui.begin_layout(kViewport, {}, 0.1f);
            f32 value = -1.0f;
            {
                auto root = ui.element(UI::ElementDecl{});
                if (ask) {
                    value = ui.tween(UString{"fade"}, target, 0.4f, UI::Easing::linear);
                    if (active_out != nullptr) {
                        *active_out = ui.tween_active(UString{"fade"}) ? 1.0f : 0.0f;
                    }
                }
            }
            (void)ui.finish_frame();
            return value;
        };
        assert(near(frame(0.0f), 0.0f)); // nothing animates in from nowhere
        assert(!ui.any_tween_active());
        f32 active = 0.0f;
        assert(near(frame(1.0f, true, &active), 0.0f)); // retarget: restarts from where it was
        assert(active == 1.0f && ui.any_tween_active());
        assert(near(frame(1.0f), 0.25f));
        assert(near(frame(1.0f), 0.5f));
        // Retargeting mid-flight continues from the current value, not from the old start.
        const f32 mid = frame(0.0f);
        assert(near(mid, 0.5f));
        assert(near(frame(0.0f), 0.5f - 0.5f * 0.25f));
        for (int i = 0; i < 6; ++i) {
            (void)frame(0.0f);
        }
        assert(near(frame(0.0f, true, &active), 0.0f) && active == 0.0f && !ui.any_tween_active());
        // Not asked for during a frame: gone, and the next ask starts at its target.
        (void)frame(1.0f);
        (void)frame(1.0f, false);
        assert(near(frame(9.0f), 9.0f));

        // Four lanes share one clock.
        ui.begin_layout(kViewport, {}, 0.1f);
        {
            auto root = ui.element(UI::ElementDecl{});
            const glm::vec4 first = ui.tween(UString{"color"}, glm::vec4{0.0f}, 0.2f, UI::Easing::linear);
            assert(first == glm::vec4{0.0f});
        }
        (void)ui.finish_frame();
        ui.begin_layout(kViewport, {}, 0.1f);
        {
            auto root = ui.element(UI::ElementDecl{});
            const glm::vec4 second = ui.tween(UString{"color"}, glm::vec4{1.0f, 2.0f, 4.0f, 8.0f}, 0.2f, UI::Easing::linear);
            assert(second == glm::vec4{0.0f});
        }
        (void)ui.finish_frame();
        ui.begin_layout(kViewport, {}, 0.1f);
        {
            auto root = ui.element(UI::ElementDecl{});
            const glm::vec4 third = ui.tween(UString{"color"}, glm::vec4{1.0f, 2.0f, 4.0f, 8.0f}, 0.2f, UI::Easing::linear);
            assert(near(third.x, 0.5f) && near(third.y, 1.0f) && near(third.z, 2.0f) && near(third.w, 4.0f));
        }
        (void)ui.finish_frame();
    }

    void floating_children_are_clipped_to_their_parent() {
        UI::Context ui = make_context();
        const auto child_scissor_width = [&](UI::FloatingClipTo clip, UI::FloatingAttachTo attach) {
            ui.begin_layout(kViewport, {}, kDt);
            {
                auto root = ui.element(UI::ElementDecl{});
                auto parent = ui.element(UI::ElementDecl{.sizing = {UI::SizingAxis::fixed(100.0f), UI::SizingAxis::fixed(100.0f)},
                                                         .clip = UI::ClipConfig{.horizontal = true, .vertical = true}});
                auto child = ui.element(UI::ElementDecl{
                    .sizing = {UI::SizingAxis::fixed(300.0f), UI::SizingAxis::fixed(40.0f)},
                    .background_color = UI::Color{1.0, 0.0, 0.0, 1.0},
                    .floating = UI::FloatingConfig{.attach_to = attach,
                                                   .element_attach_point = UI::FloatingAttachPoint::LeftTop,
                                                   .parent_attach_point = UI::FloatingAttachPoint::LeftTop,
                                                   .capture_pointer = false,
                                                   .clip_to = clip}});
            }
            UI::FrameSnapshot snapshot = ui.finish_frame();
            u32 width = 0;
            for (const UI::QuadDraw &quad : snapshot.quads()) {
                if (quad.instance.fill_color.x > 0.9f && quad.instance.fill_color.y < 0.1f) {
                    width = quad.scissor.width;
                }
            }
            return width;
        };
        // The default (Auto) cuts a child attached to its parent; attached to the root (a popup) it is not cut; explicit choices win.
        assert(child_scissor_width(UI::FloatingClipTo::Auto, UI::FloatingAttachTo::Parent) <= 100);
        assert(child_scissor_width(UI::FloatingClipTo::None, UI::FloatingAttachTo::Parent) > 100);
        assert(child_scissor_width(UI::FloatingClipTo::Auto, UI::FloatingAttachTo::Root) > 100);
        assert(child_scissor_width(UI::FloatingClipTo::AttachedParent, UI::FloatingAttachTo::Parent) <= 100);
    }

    /// The text caret is a floating child with a z_index of 0 inside whatever panel the field lives in. A panel that floats at a high z
    /// (a modal, a card, a menu) used to hide it: floats were ordered by their own z alone, so the caret was drawn under its own panel.
    void floating_child_sorts_above_its_floating_panel() {
        UI::Context ui = make_context();
        const auto orders = [&](UI::FloatingAttachTo child_attach, i16 child_z) {
            ui.begin_layout(kViewport, {}, kDt);
            {
                auto root = ui.element(UI::ElementDecl{});
                auto panel = ui.element(UI::ElementDecl{
                    .sizing = {UI::SizingAxis::fixed(200.0f), UI::SizingAxis::fixed(100.0f)},
                    .background_color = UI::Color{0.0, 0.0, 1.0, 1.0},
                    .floating = UI::FloatingConfig{.attach_to = UI::FloatingAttachTo::Root, .z_index = 1500, .clip_to = UI::FloatingClipTo::None}});
                auto field = ui.element(UI::ElementDecl{.sizing = {UI::SizingAxis::fixed(100.0f), UI::SizingAxis::fixed(20.0f)}});
                auto caret = ui.element(UI::ElementDecl{
                    .sizing = {UI::SizingAxis::fixed(2.0f), UI::SizingAxis::fixed(14.0f)},
                    .background_color = UI::Color{1.0, 0.0, 0.0, 1.0},
                    .floating = UI::FloatingConfig{.attach_to = child_attach, .z_index = child_z, .capture_pointer = false}});
            }
            UI::FrameSnapshot snapshot = ui.finish_frame();
            std::pair<u32, u32> result{0, 0}; // paint order of {panel, caret}
            for (const UI::QuadDraw &quad : snapshot.quads()) {
                if (quad.instance.fill_color.z > 0.9f) result.first = quad.paint.order;
                if (quad.instance.fill_color.x > 0.9f && quad.instance.fill_color.z < 0.1f) result.second = quad.paint.order;
            }
            return result;
        };
        const auto inside = orders(UI::FloatingAttachTo::Parent, 0);
        assert(inside.second > inside.first);
        // Its own z still orders floats inside the panel: a higher one is above a lower one.
        const auto raised = orders(UI::FloatingAttachTo::Parent, 5);
        assert(raised.second > raised.first);
    }

    /// The real thing the floating-z fix is for: the engine's own text caret, in a field inside a panel that floats at a high z.
    void text_caret_is_drawn_above_a_floating_panel() {
        UI::Context ui = make_context();
        UI::TextEditState state;
        state.set_text(UString{"hello"});
        state.set_focused(true);
        UI::TextEditStyle style{};
        style.caret_color = UI::Color{1.0, 1.0, 1.0, 1.0};
        std::pair<u32, u32> orders{0, 0};
        bool found_caret = false;
        for (int frame = 0; frame < 3; ++frame) {
            ui.begin_layout(kViewport, {}, kDt);
            {
                auto root = ui.element(UI::ElementDecl{});
                auto panel = ui.element(UI::ElementDecl{
                    .sizing = {UI::SizingAxis::fixed(300.0f), UI::SizingAxis::fixed(80.0f)},
                    .background_color = UI::Color{0.0, 0.0, 1.0, 1.0},
                    .floating = UI::FloatingConfig{.attach_to = UI::FloatingAttachTo::Root, .z_index = 1500}});
                (void)UI::text_input(ui, UI::ElementDecl{.sizing = {UI::SizingAxis::fixed(200.0f), UI::SizingAxis::fixed(30.0f)}, .id = UString{"field"}},
                                     style, state, UI::TextEditInput{}, kDt);
            }
            UI::FrameSnapshot snapshot = ui.finish_frame();
            found_caret = false;
            for (const UI::QuadDraw &quad : snapshot.quads()) {
                if (quad.instance.fill_color.z > 0.9f && quad.instance.fill_color.x < 0.1f) orders.first = quad.paint.order;
                if (quad.instance.fill_color.x > 0.9f && quad.instance.fill_color.y > 0.9f && quad.instance.fill_color.z > 0.9f &&
                    near(quad.instance.size.x, 2.0f)) {
                    orders.second = quad.paint.order;
                    found_caret = true;
                }
            }
        }
        assert(found_caret);
        assert(orders.second > orders.first);
    }

    /// Registers the embedded font as font 0 (the context keeps pointing at it, so it lives for the whole run). Call it on the context
    /// that will be used: a registration does not survive moving the context.
    void register_test_font(UI::Context &ui) {
        static auto font = SFT::Text::Font::load(SFT::Text::embedded_default_font_bytes());
        assert(font.has_value());
        ui.register_font(0, *font);
    }

    /// A scroll container used to count its children's minimum size (the gaps between them above all), so a long list made its container
    /// taller than the room it was given. A scroll axis shrinks below its content now: `Grow` plus a clip is a container that fills the
    /// room and scrolls.
    void scroll_containers_shrink_below_their_children() {
        UI::Context ui = make_context();
        const auto frame = [&](int rows) {
            ui.begin_layout(kViewport, {}, kDt);
            {
                auto root = ui.element(UI::ElementDecl{.sizing = {UI::SizingAxis::fixed(400.0f), UI::SizingAxis::fixed(300.0f)},
                                                       .direction = UI::LayoutDirection::TopToBottom,
                                                       .id = UString{"root"}});
                { auto header = ui.element(box("header", 400.0f, 40.0f)); }
                auto scroller = ui.element(UI::ElementDecl{.sizing = {UI::SizingAxis::grow(), UI::SizingAxis::grow()},
                                                           .child_gap = 4,
                                                           .direction = UI::LayoutDirection::TopToBottom,
                                                           .clip = UI::ClipConfig{.vertical = true},
                                                           .id = UString{"list"}});
                for (int i = 0; i < rows; ++i) {
                    auto row = ui.element(box(("row" + std::to_string(i)).c_str(), 100.0f, 20.0f));
                }
            }
            (void)ui.finish_frame();
        };
        frame(50);
        frame(50);
        assert(near(ui.element_bounds(UString{"root"})->size.y, 300.0f));
        assert(near(ui.element_bounds(UString{"list"})->size.y, 260.0f));
        const UI::Context::ScrollMetrics metrics = ui.scroll_metrics(UString{"list"});
        assert(metrics.vertical && near(metrics.content_size.y, 50 * 20.0f + 49 * 4.0f));
        // And a small list is still just the room it is given (Grow), not its own height.
        frame(3);
        frame(3);
        assert(near(ui.element_bounds(UString{"list"})->size.y, 260.0f));
    }

    /// A finger is not a mouse: dragging a list scrolls it and does not press what the finger started on; a tap over a list still presses, on
    /// lifting; a finger that lifted hovers nothing.
    void touch_scrolls_lists_and_taps_press() {
        UI::Context ui = make_context();
        int row_presses = 0;
        bool row_hovered = false;
        const auto frame = [&](UI::PointerState pointer) {
            ui.begin_layout(kViewport, pointer, kDt);
            {
                auto root = ui.element(UI::ElementDecl{.sizing = {UI::SizingAxis::fixed(400.0f), UI::SizingAxis::fixed(300.0f)},
                                                       .direction = UI::LayoutDirection::TopToBottom,
                                                       .id = UString{"root"}});
                auto scroller = ui.element(UI::ElementDecl{.sizing = {UI::SizingAxis::grow(), UI::SizingAxis::grow()},
                                                           .direction = UI::LayoutDirection::TopToBottom,
                                                           .clip = UI::ClipConfig{.vertical = true},
                                                           .id = UString{"list"}});
                for (int i = 0; i < 30; ++i) {
                    const UString id{("row" + std::to_string(i)).c_str()};
                    { auto row = ui.element(box(("row" + std::to_string(i)).c_str(), 100.0f, 20.0f)); }
                    if (ui.clicked(id)) ++row_presses;
                    if (i == 2 && ui.hovered(id)) row_hovered = true;
                }
            }
            (void)ui.finish_frame();
        };
        const auto touch = [](glm::vec2 position, bool down, bool pressed, bool released) {
            UI::PointerState pointer;
            pointer.position = position;
            pointer.down = down;
            pointer.pressed = pressed;
            pointer.released = released;
            pointer.touch = true;
            if (pressed) pointer.press_position = position;
            return pointer;
        };
        frame({});
        frame({});
        // Press on row 2 and drag up 60 px: the list scrolls, and no row was pressed.
        frame(touch({50.0f, 50.0f}, true, true, false));
        for (int step = 1; step <= 6; ++step) {
            frame(touch({50.0f, 50.0f - 10.0f * static_cast<f32>(step)}, true, false, false));
        }
        frame(touch({50.0f, -10.0f}, false, false, true));
        assert(row_presses == 0);
        assert(ui.scroll_metrics(UString{"list"}).offset.y < -10.0f);
        // A tap: down and up in place presses once (the press goes out with the lift).
        row_presses = 0;
        frame(touch({50.0f, 50.0f}, true, true, false));
        assert(row_presses == 0);
        frame(touch({50.0f, 50.0f}, false, false, true));
        assert(row_presses == 1);
        frame(touch({50.0f, 50.0f}, false, false, false));
        // The finger is up: nothing is hovered.
        row_hovered = false;
        frame(touch({50.0f, 50.0f}, false, false, false));
        assert(!row_hovered);
    }

    void wrap_modes() {
        UI::Context ui = make_context();
        register_test_font(ui);
        const std::string url = "https://example.com/a/very/long/path/that/never/breaks/anywhere/by/itself.html";
        const auto laid_out = [&](UI::TextWrapMode mode, const std::string &text, f32 width) {
            ui.begin_layout(kViewport, {}, kDt);
            {
                auto root = ui.element(UI::ElementDecl{.sizing = {UI::SizingAxis::fixed(width), UI::SizingAxis::fit()},
                                                       .direction = UI::LayoutDirection::TopToBottom});
                auto holder = ui.element(UI::ElementDecl{.sizing = {UI::SizingAxis::grow(), UI::SizingAxis::fit()}, .id = UString{"holder"}});
                const UString content{text};
                ui.text(content.as_ustr(), UI::TextStyle{.font_id = 0, .font_size = 16, .wrap_mode = mode});
            }
            (void)ui.finish_frame();
            return ui.element_bounds(UString{"holder"})->size;
        };
        const f32 line = laid_out(UI::TextWrapMode::None, "x", 300.0f).y;
        assert(line > 0.0f);
        // A long unbroken word: Words leaves it on one line however narrow the box; Anywhere breaks it between characters.
        assert(near(laid_out(UI::TextWrapMode::Words, url, 120.0f).y, line));
        assert(near(laid_out(UI::TextWrapMode::None, url, 120.0f).y, line));
        const glm::vec2 broken = laid_out(UI::TextWrapMode::Anywhere, url, 120.0f);
        assert(broken.y > line * 2.5f);
        assert(broken.x <= 120.5f);
        // Text with spaces still breaks at them in Anywhere, and None never breaks, newlines included.
        const std::string prose = "one two three four five six seven eight nine ten";
        assert(laid_out(UI::TextWrapMode::Anywhere, prose, 120.0f).y > line * 1.5f);
        assert(near(laid_out(UI::TextWrapMode::None, prose, 120.0f).y, line));
        // Newlines: breaks only at "\n".
        assert(near(laid_out(UI::TextWrapMode::Newlines, prose, 120.0f).y, line));
        assert(near(laid_out(UI::TextWrapMode::Newlines, "a\nb\nc", 120.0f).y, 3.0f * line));

        // measure_text_wrapped agrees with the layout, in the frame it is asked.
        UI::TextStyle style{.font_id = 0, .font_size = 16, .wrap_mode = UI::TextWrapMode::Words};
        const glm::vec2 measured = ui.measure_text_wrapped(style, prose, 120.0f);
        const glm::vec2 real = laid_out(UI::TextWrapMode::Words, prose, 120.0f);
        assert(near(measured.y, real.y, 0.6f));
        assert(measured.x <= 120.5f);
        style.wrap_mode = UI::TextWrapMode::Anywhere;
        const glm::vec2 measured_url = ui.measure_text_wrapped(style, url, 120.0f);
        assert(near(measured_url.y, broken.y, 0.6f) && measured_url.x <= 120.5f);

        // ellipsize: fits unchanged; otherwise the longest whole-character prefix plus the mark that fits.
        const UI::TextStyle plain{.font_id = 0, .font_size = 16};
        assert(ui.ellipsize(plain, "short", 400.0f) == "short");
        const std::string cut = ui.ellipsize(plain, url, 120.0f);
        assert(cut.size() < url.size() && cut.ends_with("\xE2\x80\xA6"));
        assert(ui.measure_text(plain, cut).x <= 120.0f);
        assert(url.starts_with(cut.substr(0, cut.size() - 3)));
        const std::string longer = url.substr(0, cut.size() - 3 + 1) + "\xE2\x80\xA6";
        assert(ui.measure_text(plain, longer).x > 120.0f); // one more character would not have fit
    }

    void lifecycle_and_follow_end() {
        UI::Context ui = make_context();
        const auto frame = [&](bool show, int rows, bool *is_new = nullptr) {
            ui.begin_layout(kViewport, {}, kDt);
            {
                auto root = ui.element(UI::ElementDecl{.direction = UI::LayoutDirection::TopToBottom});
                if (show) {
                    if (is_new != nullptr) *is_new = ui.is_new(UString{"popup"});
                    auto popup = ui.element(box("popup", 50.0f, 50.0f));
                }
                auto log = ui.element(UI::ElementDecl{.sizing = {UI::SizingAxis::fixed(100.0f), UI::SizingAxis::fixed(100.0f)},
                                                       .direction = UI::LayoutDirection::TopToBottom,
                                                       .clip = UI::ClipConfig{.vertical = true},
                                                       .id = UString{"log"}});
                for (int i = 0; i < rows; ++i) {
                    auto row = ui.element(box(("line" + std::to_string(i)).c_str(), 100.0f, 20.0f));
                }
            }
            (void)ui.finish_frame();
        };
        bool is_new = false;
        frame(true, 3, &is_new);
        assert(is_new);
        frame(true, 3, &is_new);
        assert(!is_new);
        frame(false, 3);
        frame(true, 3, &is_new); // it was not drawn for a frame: new again
        assert(is_new);

        // Pinned to the end while content grows.
        ui.set_scroll_follow_end(UString{"log"}, true);
        frame(false, 3);
        int rows = 3;
        for (; rows < 12; ++rows) {
            frame(false, rows);
            (void)ui.take_relayout_request();
        }
        frame(false, rows);
        frame(false, rows);
        UI::Context::ScrollMetrics m = ui.scroll_metrics(UString{"log"});
        assert(near(m.offset.y, std::min(0.0f, 100.0f - rows * 20.0f)));
        // The user scrolls up: it stays where they put it while more arrives.
        assert(ui.set_scroll_offset(UString{"log"}, {0.0f, -40.0f}));
        frame(false, rows);
        for (int i = 0; i < 4; ++i) {
            ++rows;
            frame(false, rows);
        }
        m = ui.scroll_metrics(UString{"log"});
        assert(near(m.offset.y, -40.0f));
        // Back to the end: pinned again.
        assert(ui.set_scroll_offset(UString{"log"}, {0.0f, -10000.0f}));
        frame(false, rows);
        for (int i = 0; i < 3; ++i) {
            ++rows;
            frame(false, rows);
            frame(false, rows);
        }
        m = ui.scroll_metrics(UString{"log"});
        assert(near(m.offset.y, 100.0f - rows * 20.0f));
    }

    void collapsing_sections() {
        UI::Context ui = make_context();
        const auto frame = [&](bool open) {
            ui.begin_layout(kViewport, {}, 0.1f);
            UI::CollapseFrame c;
            {
                auto root = ui.element(UI::ElementDecl{.direction = UI::LayoutDirection::TopToBottom});
                c = UI::collapse(ui, UString{"section"}, open, 0.4f, UI::Easing::linear);
                if (c.visible) {
                    auto body = ui.element(UI::ElementDecl{.sizing = {UI::SizingAxis::grow(), c.height},
                                                           .clip = UI::ClipConfig{.vertical = c.clip},
                                                           .id = UString{"section"}});
                    auto content = ui.element(UI::ElementDecl{.sizing = {UI::SizingAxis::fixed(100.0f), UI::SizingAxis::fit()},
                                                              .direction = UI::LayoutDirection::TopToBottom,
                                                              .id = UI::collapse_content_id(UString{"section"})});
                    auto inner = ui.element(box("inner", 100.0f, 80.0f));
                }
            }
            (void)ui.finish_frame();
            return c;
        };
        assert(!frame(false).visible); // starts closed: nothing drawn
        assert(!frame(false).visible);
        UI::CollapseFrame c = frame(true); // opening: the first frame has no measurement yet
        assert(c.visible && c.clip);
        c = frame(true);
        assert(c.visible && c.clip && near(c.progress, 0.25f, 0.01f));
        assert(c.height.kind == UI::SizingKind::Fixed && near(c.height.value, 80.0f * 0.25f, 0.5f));
        (void)frame(true);
        (void)frame(true);
        c = frame(true);
        assert(c.visible && !c.clip && c.height.kind == UI::SizingKind::Fit && near(c.progress, 1.0f));
        assert(near(ui.element_bounds(UString{"section"})->size.y, 80.0f)); // fully open: as tall as its content
        c = frame(false); // closing: the first frame starts from where it was
        assert(c.visible && c.clip);
        c = frame(false);
        assert(c.visible && c.clip && c.progress < 1.0f);
        for (int i = 0; i < 6; ++i) {
            c = frame(false);
        }
        assert(!c.visible && near(c.progress, 0.0f));
    }

    void input_filters_and_focus() {
        UI::Context ui = make_context();
        register_test_font(ui);
        const auto typed = [&](UI::TextInputFilter filter, const std::string &keys, const std::string &start = {}) {
            UI::TextEditState state;
            state.set_text(UString{start});
            state.set_focused(true);
            state.select_range(start.size(), start.size());
            UI::TextEditStyle style{};
            style.features.input_filter = filter;
            ui.begin_layout(kViewport, {}, kDt);
            UI::TextEditInput input{};
            input.typed_text = keys;
            bool focused_in_context = false;
            {
                auto root = ui.element(UI::ElementDecl{});
                (void)UI::text_input(ui, UI::ElementDecl{.sizing = {UI::SizingAxis::fixed(200.0f), UI::SizingAxis::fixed(30.0f)}, .id = UString{"field"}},
                                     style, state, input, kDt);
                focused_in_context = ui.has_focus(UString{"field"});
            }
            (void)ui.finish_frame();
            assert(focused_in_context == state.focused());
            return state.text().cpp_string();
        };
        assert(typed(UI::TextInputFilter::Any, "a-1.b") == "a-1.b");
        assert(typed(UI::TextInputFilter::Integer, "12a-3.4") == "1234");
        assert(typed(UI::TextInputFilter::Integer, "-12") == "-12");
        assert(typed(UI::TextInputFilter::UnsignedInteger, "-12") == "12");
        assert(typed(UI::TextInputFilter::Decimal, "-1.2.3") == "-1.23");
        assert(typed(UI::TextInputFilter::UnsignedDecimal, "1.5e3") == "1.53");
        assert(typed(UI::TextInputFilter::Hex, "xyzAF9g") == "AF9");
        assert(typed(UI::TextInputFilter::Decimal, "5", "1.2") == "1.25");
        assert(typed(UI::TextInputFilter::Decimal, ".", "1.2") == "1.2"); // a second point is refused
        assert(UI::Detail::filter_accepts(UI::TextInputFilter::Decimal, "-") && UI::Detail::filter_accepts(UI::TextInputFilter::Decimal, "1."));
        assert(!UI::Detail::filter_accepts(UI::TextInputFilter::UnsignedInteger, "1-"));
    }

    /// A button floating in a list captures hover and clicks, but the mouse wheel over it still scrolls the list.
    void wheel_reaches_the_list_under_a_capturing_float() {
        UI::Context ui = make_context();
        ui.set_scroll_settings(UI::ScrollSettings{.click_and_drag_scroll = false, .smooth_scrolling = false, .wheel_multiplier = 1.0f});
        const auto frame = [&](glm::vec2 at, glm::vec2 wheel) {
            UI::PointerState pointer;
            pointer.position = at;
            pointer.scroll_delta = wheel;
            ui.begin_layout(kViewport, pointer, kDt);
            {
                auto root = ui.element(UI::ElementDecl{});
                auto list = ui.element(UI::ElementDecl{.sizing = {UI::SizingAxis::fixed(200.0f), UI::SizingAxis::fixed(100.0f)},
                                                       .direction = UI::LayoutDirection::TopToBottom,
                                                       .clip = UI::ClipConfig{.vertical = true},
                                                       .id = UString{"list"}});
                { auto tall = ui.element(box("tall", 200.0f, 500.0f)); }
                auto button = ui.element(UI::ElementDecl{.sizing = {UI::SizingAxis::fixed(60.0f), UI::SizingAxis::fixed(40.0f)},
                                                         .background_color = UI::Color{1.0, 0.0, 0.0, 1.0},
                                                         .id = UString{"button"},
                                                         .floating = UI::FloatingConfig{.attach_to = UI::FloatingAttachTo::Parent,
                                                                                         .element_attach_point = UI::FloatingAttachPoint::LeftTop,
                                                                                         .parent_attach_point = UI::FloatingAttachPoint::LeftTop,
                                                                                         .capture_pointer = true}});
            }
            (void)ui.finish_frame();
        };
        frame({150.0f, 80.0f}, {0.0f, 0.0f});
        frame({150.0f, 80.0f}, {0.0f, 0.0f});
        frame({150.0f, 80.0f}, {0.0f, -20.0f}); // beside the button: the list scrolls (the baseline)
        const f32 beside = ui.scroll_metrics(UString{"list"}).offset.y;
        assert(beside < -1.0f);
        assert(ui.set_scroll_offset(UString{"list"}, {0.0f, 0.0f}));
        frame({20.0f, 20.0f}, {0.0f, 0.0f});
        frame({20.0f, 20.0f}, {0.0f, -20.0f}); // over the capturing button
        assert(ui.scroll_metrics(UString{"list"}).offset.y < -1.0f);
    }

    /// `layout_twice`: what is asked about other elements' sizes is this frame's, and one-frame pointer edges are handled once.
    void two_pass_frames() {
        UI::Context ui = make_context();
        int clicks = 0;
        bool anchored = false;
        f32 sibling_width = -1.0f;
        std::vector<int> passes;
        const auto build = [&](int pass) {
            passes.push_back(pass);
            auto root = ui.element(UI::ElementDecl{.direction = UI::LayoutDirection::TopToBottom});
            { auto spacer = ui.element(UI::ElementDecl{.sizing = {UI::SizingAxis::fixed(10.0f), UI::SizingAxis::fixed(60.0f)}}); }
            {
                auto anchor_element = ui.element(box("anchor", 80.0f, 30.0f));
                if (ui.clicked(UString{"anchor"})) ++clicks;
            }
            anchored = UI::place_popover(ui, UString{"anchor"}, {100.0f, 50.0f}).anchored;
            if (const auto a = ui.element_bounds(UString{"anchor"})) sibling_width = a->size.x;
        };
        // The very first frame, with a press on the anchor's spot: it has never been laid out, yet the second run sees it.
        UI::PointerState pointer;
        pointer.position = {40.0f, 75.0f};
        pointer.down = true;
        pointer.pressed = true;
        pointer.press_position = pointer.position;
        (void)ui.layout_twice(kViewport, pointer, kDt, build);
        assert((passes == std::vector<int>{0, 1}));
        assert(anchored);
        assert(near(sibling_width, 80.0f));
        // The click is the first run's: the anchor was not laid out then (first frame), and the second run has no edge to see.
        assert(clicks == 0);
        // Next frame, the press arrives on a laid-out anchor: handled once, not twice.
        (void)ui.layout_twice(kViewport, pointer.without_edges(), kDt, build);
        clicks = 0;
        pointer.position = {40.0f, 75.0f};
        (void)ui.layout_twice(kViewport, pointer, kDt, build);
        assert(clicks == 1);
        // A single pass on a fresh context cannot know the anchor yet.
        UI::Context fresh = make_context();
        bool fresh_anchored = true;
        fresh.begin_layout(kViewport, {}, kDt);
        {
            auto root = fresh.element(UI::ElementDecl{.direction = UI::LayoutDirection::TopToBottom});
            auto anchor_element = fresh.element(box("anchor", 80.0f, 30.0f));
            fresh_anchored = UI::place_popover(fresh, UString{"anchor"}, {100.0f, 50.0f}).anchored;
        }
        (void)fresh.finish_frame();
        assert(!fresh_anchored);
        assert(!(UI::PointerState{.pressed = true, .click_count = 2}).without_edges().pressed);
    }

    void tooltips() {
        UI::Context ui = make_context();
        register_test_font(ui);
        const UI::TextStyle style{.font_id = 0, .font_size = 14};
        UI::TooltipPlan plan;
        for (int frame = 0; frame < 2; ++frame) {
            ui.begin_layout(kViewport, {}, kDt);
            {
                auto root = ui.element(UI::ElementDecl{.direction = UI::LayoutDirection::TopToBottom});
                { auto spacer = ui.element(UI::ElementDecl{.sizing = {UI::SizingAxis::fixed(10.0f), UI::SizingAxis::fixed(200.0f)}}); }
                auto anchor = ui.element(box("anchor", 80.0f, 30.0f));
                UI::TooltipOptions options;
                options.max_width = 150.0f;
                plan = UI::plan_tooltip(ui, UString{"anchor"}, "A tooltip long enough that it has to wrap onto several lines", style, options);
            }
            (void)ui.finish_frame();
        }
        assert(plan.placement.anchored);
        assert(plan.size.x <= 150.0f + 0.01f && plan.size.y > 2.0f * 8.0f + 14.0f); // wrapped to several rows
        // Above the anchor (y 200..230), centered on it, inside the viewport, above popovers, and it takes no pointer.
        assert(plan.placement.side == UI::PopoverSide::Top && near(plan.placement.position.y, 200.0f - 6.0f - plan.size.y));
        assert(plan.placement.position.x >= 8.0f && plan.placement.position.x + plan.size.x <= kViewport.x - 8.0f + 0.01f);
        assert(plan.floating.z_index == UI::z_index(UI::UiLayer::Tooltip) && !plan.floating.capture_pointer);
    }

    /// Tiles keep their shape from an aspect ratio, and lazy loading asks how close a tile is to being seen.
    void gallery_tiles() {
        UI::Context ui = make_context();
        const auto frame = [&](f32 scrolled) {
            ui.begin_layout(kViewport, {}, kDt);
            {
                auto root = ui.element(UI::ElementDecl{.sizing = {UI::SizingAxis::fixed(400.0f), UI::SizingAxis::fixed(300.0f)}});
                auto list = ui.element(UI::ElementDecl{.sizing = {UI::SizingAxis::fixed(200.0f), UI::SizingAxis::fixed(300.0f)},
                                                       .direction = UI::LayoutDirection::TopToBottom,
                                                       .clip = UI::ClipConfig{.vertical = true},
                                                       .id = UString{"gallery"}});
                for (int i = 0; i < 20; ++i) {
                    // A tile as wide as the list, 2:1, whatever is (not yet) in it.
                    UI::ElementDecl tile = box(("tile" + std::to_string(i)).c_str(), 0.0f, 0.0f);
                    tile.sizing = {UI::SizingAxis::grow(), UI::SizingAxis::fit()};
                    tile.aspect_ratio = 2.0f;
                    auto element = ui.element(tile);
                }
            }
            (void)ui.finish_frame();
            (void)scrolled;
        };
        frame(0.0f);
        frame(0.0f);
        const auto first = ui.element_bounds(UString{"tile0"});
        assert(first && near(first->size.x, 200.0f) && near(first->size.y, 100.0f)); // 2:1, from the width alone
        // Tiles 0..2 are on screen (300 / 100); with a margin of one tile, 3 is near too; the rest are far.
        assert(ui.proximity(UString{"tile0"}, 0.0f, UString{"gallery"}) == UI::Context::Proximity::Near);
        assert(ui.proximity(UString{"tile2"}, 0.0f, UString{"gallery"}) == UI::Context::Proximity::Near);
        assert(ui.proximity(UString{"tile3"}, 0.0f, UString{"gallery"}) == UI::Context::Proximity::Far);
        assert(ui.proximity(UString{"tile3"}, 100.0f, UString{"gallery"}) == UI::Context::Proximity::Near);
        assert(ui.proximity(UString{"tile9"}, 100.0f) == UI::Context::Proximity::Far);
        assert(ui.proximity(UString{"never drawn"}) == UI::Context::Proximity::Unknown);
    }

    void max_height_containers_scroll() {
        UI::Context ui = make_context();
        const auto frame = [&](f32 content_height) {
            ui.begin_layout(kViewport, {}, kDt);
            {
                auto root = ui.element(UI::ElementDecl{});
                auto scroller = ui.element(UI::ElementDecl{
                    .sizing = {UI::SizingAxis::fixed(100.0f), UI::SizingAxis::fit(0.0f, 120.0f)},
                    .direction = UI::LayoutDirection::TopToBottom,
                    .clip = UI::ClipConfig{.vertical = true},
                    .id = UString{"scroller"}});
                auto content = ui.element(box("content", 100.0f, content_height));
            }
            (void)ui.finish_frame();
        };
        frame(300.0f);
        frame(300.0f);
        const auto tall = ui.element_bounds(UString{"scroller"});
        assert(tall && near(tall->size.y, 120.0f));
        const UI::Context::ScrollMetrics metrics = ui.scroll_metrics(UString{"scroller"});
        assert(metrics.found && metrics.vertical && near(metrics.content_size.y, 300.0f) && near(metrics.container_size.y, 120.0f));
        frame(40.0f);
        frame(40.0f);
        const auto small = ui.element_bounds(UString{"scroller"});
        assert(small && near(small->size.y, 40.0f)); // short content: the container is only as tall as it needs to be
    }

} // namespace

int main() {
    id_table();
    layers();
    popovers();
    click_outside_ignores_the_opening_click();
    double_clicks();
    drag_and_drop();
    tweens();
    floating_children_are_clipped_to_their_parent();
    floating_child_sorts_above_its_floating_panel();
    text_caret_is_drawn_above_a_floating_panel();
    max_height_containers_scroll();
    scroll_containers_shrink_below_their_children();
    touch_scrolls_lists_and_taps_press();
    wrap_modes();
    lifecycle_and_follow_end();
    collapsing_sections();
    input_filters_and_focus();
    wheel_reaches_the_list_under_a_capturing_float();
    two_pass_frames();
    tooltips();
    gallery_tiles();
    std::puts("UiInteractionTest passed");
    return 0;
}
