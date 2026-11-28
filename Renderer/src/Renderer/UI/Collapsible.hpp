#pragma once

#include <Foundation/Foundation.hpp>

#include <algorithm>

#include <Renderer/UI/Context.hpp>
#include <Renderer/UI/Style.hpp>

namespace SFT::UI {

    /// How to draw a collapsible body this frame. See `collapse`.
    struct CollapseFrame {
        /// 0 closed .. 1 open, eased.
        f32 progress = 0.0f;
        /// Draw the body at all: false once it is fully closed (it takes no room and need not be built).
        bool visible = false;
        /// The body element's height: `Fit` when fully open (so it can still resize with its content), a fixed fraction of the content's
        /// height while it animates, zero when closed.
        SizingAxis height = SizingAxis::fixed(0.0f);
        /// The body element must clip its children (vertically) while it animates.
        bool clip = false;
    };

    /// The id the body's *content* element must carry: one inner element, child of the body, whose height is the body's natural height.
    /// `collapse` reads it to know how tall to open to; the body element itself is what gets `CollapseFrame::height`.
    [[nodiscard]] inline UString collapse_content_id(const UString &id) { return UString{id.cpp_string() + "/content"}; }

    /// A height transition for a collapsible section, without the application storing a height: the open fraction is a tween on `id`, the
    /// natural height comes from the content element of the previous frame (`fallback_height` until there is one).
    ///
    /// ```
    /// const CollapseFrame c = collapse(ctx, id, open, 0.2f);
    /// if (c.visible) {
    ///     auto body = ctx.element(ElementDecl{.sizing = {SizingAxis::grow(), c.height}, .clip = {.vertical = c.clip}, .id = id});
    ///     auto content = ctx.element(ElementDecl{.direction = LayoutDirection::TopToBottom, .id = collapse_content_id(id)});
    ///     ... children ...
    /// }
    /// ```
    [[nodiscard]] inline CollapseFrame collapse(Context &ctx, const UString &id, bool open, f32 duration = 0.2f, EasingFn easing = nullptr,
                                                f32 fallback_height = 0.0f) {
        CollapseFrame frame;
        frame.progress = std::clamp(ctx.tween(UString{id.cpp_string() + "/collapse"}, open ? 1.0f : 0.0f, duration, easing), 0.0f, 1.0f);
        if (open && frame.progress >= 1.0f) {
            frame.visible = true;
            frame.height = SizingAxis::fit();
            return frame;
        }
        if (!open && frame.progress <= 0.0f) {
            return frame; // closed: nothing drawn, nothing measured
        }
        const std::optional<ElementBounds> content = ctx.element_bounds(collapse_content_id(id));
        const f32 natural = content ? content->size.y : fallback_height;
        frame.visible = true;
        frame.clip = true;
        frame.height = SizingAxis::fixed(natural * frame.progress);
        return frame;
    }

} // namespace SFT::UI
