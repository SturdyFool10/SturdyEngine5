#pragma once

#include <Foundation/Foundation.hpp>

#include <algorithm>
#include <string_view>
#include <glm/vec2.hpp>

#include <Renderer/UI/Context.hpp>
#include <Renderer/UI/Style.hpp>

namespace SFT::UI {

    /// Which side of its anchor a popover opens on.
    enum class PopoverSide : u8 { Bottom, Top, Right, Left };

    /// Where the popover lines up along the anchor's edge: `Start` aligns the leading edges (left for Top/Bottom, top for Left/Right),
    /// `End` the trailing edges, `Center` the middles.
    enum class PopoverAlign : u8 { Start, Center, End };

    struct PopoverOptions {
        PopoverSide side = PopoverSide::Bottom;
        PopoverAlign align = PopoverAlign::Start;
        /// Space between the anchor and the popover, along `side`.
        f32 gap = 4.0f;
        /// The popover keeps at least this far from every viewport edge.
        f32 margin = 8.0f;
        /// Open on the opposite side when the preferred one does not fit and the opposite one fits better.
        bool flip = true;
        /// Slide along the anchor's edge to stay inside the viewport when the popover is wider/taller than the anchor allows.
        bool shift = true;
    };

    struct PopoverPlacement {
        /// The popover's top-left corner, in layout units.
        glm::vec2 position{0.0f};
        /// The side it ended up on (differs from the requested one when it flipped).
        PopoverSide side = PopoverSide::Bottom;
        bool flipped = false;
        /// False when the popover could not be placed from known geometry (its anchor has not been laid out yet): `position` is then a
        /// best guess and the application may prefer to wait a frame before showing it.
        bool anchored = true;
    };

    namespace Detail {
        /// The coordinate of the popover's leading edge along the main axis (the one `side` points along) for `side`.
        [[nodiscard]] inline f32 popover_main_start(const ElementBounds &anchor, f32 size, f32 gap, PopoverSide side, u8 axis) noexcept {
            switch (side) {
                case PopoverSide::Bottom:
                case PopoverSide::Right: return anchor.position[axis] + anchor.size[axis] + gap;
                case PopoverSide::Top:
                case PopoverSide::Left: return anchor.position[axis] - gap - size;
            }
            return anchor.position[axis];
        }
    } // namespace Detail

    /// Places a popover of `size` against `anchor` in a viewport of `viewport` units. A pure function: the same inputs always give the
    /// same placement, which is why popups no longer need to be nudged by hand and re-measured a frame later.
    [[nodiscard]] inline PopoverPlacement place_popover(const ElementBounds &anchor, glm::vec2 size, glm::vec2 viewport,
                                                        const PopoverOptions &options = {}) noexcept {
        const bool vertical_side = options.side == PopoverSide::Bottom || options.side == PopoverSide::Top;
        const u8 main = vertical_side ? 1 : 0;
        const u8 cross = vertical_side ? 0 : 1;

        const auto fits = [&](PopoverSide side) {
            const f32 start = Detail::popover_main_start(anchor, size[main], options.gap, side, main);
            return start >= options.margin && start + size[main] <= viewport[main] - options.margin;
        };
        const auto opposite = [](PopoverSide side) {
            switch (side) {
                case PopoverSide::Bottom: return PopoverSide::Top;
                case PopoverSide::Top: return PopoverSide::Bottom;
                case PopoverSide::Right: return PopoverSide::Left;
                case PopoverSide::Left: return PopoverSide::Right;
            }
            return PopoverSide::Bottom;
        };
        // Room on each side of the anchor along the main axis, to pick the roomier one when neither side fits.
        const f32 room_after = viewport[main] - options.margin - (anchor.position[main] + anchor.size[main] + options.gap);
        const f32 room_before = anchor.position[main] - options.gap - options.margin;
        const auto room = [&](PopoverSide side) {
            return (side == PopoverSide::Bottom || side == PopoverSide::Right) ? room_after : room_before;
        };

        PopoverPlacement placement;
        placement.side = options.side;
        if (options.flip && !fits(options.side)) {
            const PopoverSide other = opposite(options.side);
            if (fits(other) || room(other) > room(options.side)) {
                placement.side = other;
                placement.flipped = true;
            }
        }

        glm::vec2 position{0.0f};
        position[main] = Detail::popover_main_start(anchor, size[main], options.gap, placement.side, main);
        switch (options.align) {
            case PopoverAlign::Start: position[cross] = anchor.position[cross]; break;
            case PopoverAlign::Center: position[cross] = anchor.position[cross] + (anchor.size[cross] - size[cross]) * 0.5f; break;
            case PopoverAlign::End: position[cross] = anchor.position[cross] + anchor.size[cross] - size[cross]; break;
        }

        if (options.shift) {
            // A popover bigger than the room keeps its leading edge visible: the lower bound wins.
            const f32 lowest = options.margin;
            const f32 highest = viewport[cross] - options.margin - size[cross];
            position[cross] = std::max(std::min(position[cross], highest), lowest);
            // The main axis only slides when it did not fit on either side (a popover taller than the window).
            const f32 main_highest = viewport[main] - options.margin - size[main];
            position[main] = std::max(std::min(position[main], main_highest), options.margin);
        }
        placement.position = position;
        return placement;
    }

    /// Places a popover against the element `anchor_id`, using what the last frame laid out. When the anchor is not known yet (it was not
    /// drawn last frame) the popover hangs off the pointer instead, which is what a context menu wants anyway, and `anchored` is false.
    [[nodiscard]] inline PopoverPlacement place_popover(const Context &context, const UString &anchor_id, glm::vec2 size,
                                                        const PopoverOptions &options = {}) noexcept {
        const std::optional<ElementBounds> anchor = context.element_bounds(anchor_id);
        const ElementBounds box = anchor.value_or(ElementBounds{.position = context.pointer_position(), .size = glm::vec2{0.0f}});
        PopoverPlacement placement = place_popover(box, size, context.viewport_size(), options);
        placement.anchored = anchor.has_value();
        return placement;
    }

    /// The same, for a popover whose size is whatever its contents make it: `popover_id` is the id of the popover's own element, and its
    /// size is read from the last frame. Until it has been laid out once the size is `fallback_size`.
    [[nodiscard]] inline PopoverPlacement place_popover(const Context &context, const UString &anchor_id, const UString &popover_id,
                                                        glm::vec2 fallback_size, const PopoverOptions &options = {}) noexcept {
        const std::optional<ElementBounds> own = context.element_bounds(popover_id);
        return place_popover(context, anchor_id, own ? own->size : fallback_size, options);
    }

    /// A `FloatingConfig` that puts the top-left corner of an element at `placement.position`, in layout units from the layout's own
    /// top-left. Attached to the root, so no ancestor's clip or scroll moves or cuts it. `layer` orders it against other floating
    /// elements.
    [[nodiscard]] inline FloatingConfig popover_floating(const PopoverPlacement &placement, i16 z = z_index(UiLayer::Popover)) {
        FloatingConfig floating;
        floating.attach_to = FloatingAttachTo::Root;
        floating.element_attach_point = FloatingAttachPoint::LeftTop;
        floating.parent_attach_point = FloatingAttachPoint::LeftTop;
        floating.offset = placement.position;
        floating.z_index = z;
        floating.clip_to = FloatingClipTo::None;
        return floating;
    }

    struct TooltipOptions {
        /// The widest the tooltip (padding included) may be; longer text wraps.
        f32 max_width = 320.0f;
        /// Space between the text and the tooltip's edge, on every side.
        f32 padding = 8.0f;
        /// Where it goes against its anchor: above, centered, a few pixels away, flipping below when there is no room.
        PopoverOptions placement{.side = PopoverSide::Top, .align = PopoverAlign::Center, .gap = 6.0f};
        /// Its stacking order.
        i16 z = z_index(UiLayer::Tooltip);
    };

    /// Everything needed to draw a tooltip this frame.
    struct TooltipPlan {
        /// The tooltip's outer size (text plus padding): give its element exactly this, so the placement was made for the size it has.
        glm::vec2 size{0.0f};
        PopoverPlacement placement;
        /// For the tooltip's element: attached to the root at the placement, above popovers.
        FloatingConfig floating;
    };

    /// Plans a tooltip for `text` against the element `anchor_id` (or the pointer when it has no bounds yet), from what is known *now*: the
    /// text is measured wrapped to `max_width` in this frame, the placement flips and shifts to stay in the viewport. Nothing waits for a
    /// first layout of the tooltip, so it has the right size and side on the frame it appears.
    [[nodiscard]] inline TooltipPlan plan_tooltip(Context &context, const UString &anchor_id, string_view text, const TextStyle &text_style,
                                                  const TooltipOptions &options = {}) {
        TextStyle style = text_style;
        if (style.wrap_mode == TextWrapMode::None) {
            style.wrap_mode = TextWrapMode::Words;
        }
        const f32 inner_width = std::max(options.max_width - 2.0f * options.padding, 1.0f);
        const glm::vec2 measured = context.measure_text_wrapped(style, text, inner_width);
        TooltipPlan plan;
        plan.size = glm::vec2{std::min(measured.x, inner_width), measured.y} + glm::vec2{2.0f * options.padding};
        plan.placement = place_popover(context, anchor_id, plan.size, options.placement);
        plan.floating = popover_floating(plan.placement, options.z);
        plan.floating.capture_pointer = false; // a tooltip never takes the pointer from what it describes
        return plan;
    }

} // namespace SFT::UI
