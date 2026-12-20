#pragma once

// Properties of an element: facts about it for the renderer to act on across the whole frame, rather than a shader run over it (that is `UiEffect`). An element can have both.
// `ElementDecl::properties` names them; the layout marks the element and everything inside it with a scope, and for each property the frame has, the renderer draws just the
// scopes that have it into one image (the property's *mask*, the scopes' draws exactly as they were drawn, clipped as their containers clip them), hands that to the
// property's handler, which adds passes to the render graph and says how its result is laid over the frame.
//
// Glow is such a property, and a standard one: `Properties::glow` below, `ElementDecl::properties = Properties::of({Properties::glow()})`. Its handler is registered the way
// an application's own is (`register_ui_property`), with no more access than that gives. One bloom is made for every glowing element of the frame, from their mask, so a list
// of glowing names costs one pyramid and not one for each name.

#include <Foundation/Foundation.hpp>

#include <array>
#include <memory>
#include <span>
#include <vector>

namespace SFT::UI {

    /// The properties the engine ships handlers for. Applications use `kFirstCustomProperty` and up.
    inline constexpr u32 kPropertyGlow = 1;
    inline constexpr u32 kFirstCustomProperty = 1024;

    /// One property of an element: which, how much of it (`weight`, 1 is the usual; the scope's draws are scaled by it in the mask, so a glow of 0.5 is half as bright), and
    /// whatever else the property's handler reads (`values`).
    struct UiProperty {
        u32 id = 0;
        f32 weight = 1.0f;
        std::array<f32, 6> values{};
    };

    /// The properties of one element.
    struct UiProperties {
        std::vector<UiProperty> list;

        [[nodiscard]] const UiProperty *find(u32 id) const noexcept {
            for (const UiProperty &property : list) {
                if (property.id == id) {
                    return &property;
                }
            }
            return nullptr;
        }
    };

    namespace Properties {
        /// How far a glow can be asked to spread, in halvings of the image (the halo reaches about 2^(levels + 2) pixels).
        inline constexpr u32 kGlowMaxLevels = 8;

        /// The glow of an element: it blooms, with no threshold (everything of it glows; which parts of the interface glow is chosen by which elements say so, not by how bright
        /// they are). `intensity` is how much light it adds (1 as much as it has), `scatter` 0..1 how far the glow spreads through the image's levels, `levels` how many halvings
        /// (1..`kGlowMaxLevels`). The levels, scatter and threshold are those of the first glowing element of the frame (one bloom serves them all); the intensity is each one's own.
        /// A `threshold` above 0 would keep only what is brighter than it, with a `soft_knee`.
        [[nodiscard]] inline UiProperty glow(f32 intensity = 0.9f, f32 scatter = 0.7f, u32 levels = 5, f32 threshold = 0.0f, f32 soft_knee = 0.5f) {
            return UiProperty{.id = kPropertyGlow, .weight = intensity, .values = {scatter, static_cast<f32>(levels), threshold, soft_knee, 0.0f, 0.0f}};
        }

        [[nodiscard]] inline std::shared_ptr<const UiProperties> of(std::vector<UiProperty> list) {
            auto properties = std::make_shared<UiProperties>();
            properties->list = std::move(list);
            return properties;
        }
    } // namespace Properties

} // namespace SFT::UI
