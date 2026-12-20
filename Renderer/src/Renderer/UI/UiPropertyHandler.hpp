#pragma once

// What a property's handler is given and can do (see UI/UiProperties.hpp). The renderer draws the elements that have the property into one image, the property's mask, and calls
// the handler once for it each frame it is present; the handler adds passes to the render graph (reading the mask) and says what to lay over the frame, which is drawn after
// everything else the interface drew. Glow's handler is registered with `register_ui_property` like any other and has no access that one does not.

#include <Foundation/Foundation.hpp>

#include <functional>
#include <glm/vec2.hpp>
#include <vector>

#include <Core/Core.hpp>
#include <RHI/RHI.hpp>
#include <Renderer/Renderer.hpp>
#include <Renderer/RenderGraph.hpp>
#include <Renderer/UI/UiEffect.hpp>
#include <Renderer/UI/UiProperties.hpp>

namespace SFT::UI {

    /// An image the handler reads or writes: its place in the render graph, and the view and revision the quad pipeline draws it by.
    struct PropertyTarget {
        Renderer::RenderGraphTextureHandle texture{};
        RHI::TextureViewHandle view{};
        u64 revision = 0;
        Core::Extent2D extent{};
        RHI::Format format = RHI::Format::Undefined;
    };

    struct PropertyPassContext {
        Renderer::Renderer &renderer;
        Renderer::RenderGraph &graph;
        std::vector<RHI::BindGroupHandle> &transient_bind_groups;
        /// What the elements that have the property drew, premultiplied, each scaled by its property's `weight` (every color of a quad, glyph, fill, stroke or sector; a custom shader
        /// draws as it is). It covers only the part of the interface the elements are in, plus the property's `reach` around them: `origin` is where its top left is on the interface.
        PropertyTarget mask;
        glm::vec2 origin{0.0f};
        /// The property of the elements this call serves: those with the same id and `values`, so a call serves all the elements of one setting.
        UiProperty first;
        /// An image of this size and format that is kept between frames in this property's slot `slot` (0 and up), to write to.
        std::function<Core::RendererExpected<PropertyTarget>(u32 slot, RHI::Format format, Core::Extent2D extent)> output;
        /// Lays `target` over the interface once everything else is drawn, at `origin`, with this blend (`Additive` adds it as light).
        std::function<void(const PropertyTarget &target, UiEffectBlend blend)> composite;
    };

    using UiPropertyHandler = std::function<Core::RendererResult(PropertyPassContext &)>;

    /// How far, in pixels, what the handler makes spreads beyond the elements that have the property (a glow's reach): the mask and the handler's images cover the elements and this
    /// much around them. A negative answer, or no function, is the whole interface.
    using UiPropertyReach = std::function<f32(const UiProperty &)>;

    /// Registers (or replaces) the handler of property `id`, and how far it reaches. Thread-safe; takes effect from the next frame.
    void register_ui_property(u32 id, UiPropertyHandler handler, UiPropertyReach reach = {});

    /// How far property `id` reaches for this property, in pixels (negative: the whole interface).
    [[nodiscard]] f32 ui_property_reach(const UiProperty &property);

    /// The handler of property `id`, or an empty function.
    [[nodiscard]] UiPropertyHandler find_ui_property_handler(u32 id);

} // namespace SFT::UI
