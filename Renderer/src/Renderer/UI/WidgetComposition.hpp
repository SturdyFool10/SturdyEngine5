#pragma once

#include <Foundation/Foundation.hpp>

#pragma region Imports
#include <functional>
#include <optional>
#pragma endregion

#include <Renderer/UI/Context.hpp>
#include <Renderer/UI/Style.hpp>


namespace SFT::UI {

    struct PartVisualState {
        bool enabled = true;
        bool hovered = false;
        bool pressed = false;
        bool active = false;
        bool focused = false;
        bool selected = false;
    };


    struct ElementVisualPatch {
        std::optional<Color> background_color;
        std::optional<CornerRadius> corner_radius;
        std::optional<BorderStyle> border;
    };

    struct PartVisualStyle {
        ElementVisualPatch idle{};
        ElementVisualPatch selected{};
        ElementVisualPatch hovered{};
        ElementVisualPatch focused{};
        ElementVisualPatch pressed{};
        ElementVisualPatch active{};
        ElementVisualPatch disabled{};
    };

    /// Applies element visual patch using the supplied arguments and current state.
    ///
    /// @param decl `decl` value used by the operation.
    /// @param patch `patch` value used by the operation.
    ///
    /// @note This function does not throw exceptions.
    void apply_element_visual_patch(ElementDecl &decl, const ElementVisualPatch &patch) noexcept;


    /// Applies part visual using the supplied arguments and current state.
    ///
    /// @param decl `decl` value used by the operation.
    /// @param style `style` value used by the operation.
    /// @param state `state` value used by the operation.
    ///
    /// @note This function does not throw exceptions.
    void apply_part_visual(ElementDecl &decl, const PartVisualStyle &style, const PartVisualState &state) noexcept;

    /// Clears element visual.
    ///
    /// @param decl `decl` value used by the operation.
    ///
    /// @note This function does not throw exceptions.
    void clear_element_visual(ElementDecl &decl) noexcept;

    template <typename BuildContext>
    struct PartSlot {


        bool visible = true;
        bool enabled = true;


        bool render_default = true;
        PartVisualStyle visual{};


        std::function<void(ElementDecl &, const BuildContext &)> alter_decl;

        std::function<void(Context &, const BuildContext &)> build;
    };

    /// Shapes the element declaration of one widget part from its slot: drops the default look when the slot replaces it, layers the slot's
    /// state-dependent visual on top, then lets the slot's `alter_decl` have the last word.
    ///
    /// @param decl The part's default declaration; modified in place.
    /// @param slot The caller's customization of the part.
    /// @param visual The part's current state, which picks the visual patch.
    /// @param part_context What `slot.alter_decl` is told about the part.
    template <typename BuildContext>
    void style_part_decl(ElementDecl &decl, const PartSlot<BuildContext> &slot, const PartVisualState &visual, const BuildContext &part_context) {
        if (!slot.render_default) clear_element_visual(decl);
        apply_part_visual(decl, slot.visual, visual);
        if (slot.alter_decl) slot.alter_decl(decl, part_context);
    }

    /// Renders a leaf-style part: styles `decl` (see `style_part_decl`), names it `part_context.id`, opens its element, and runs the slot's
    /// `build` callback inside it. `BuildContext` needs `visual` and `id` members.
    template <typename BuildContext>
    void render_part(Context &ctx, const PartSlot<BuildContext> &slot, ElementDecl decl, const BuildContext &part_context) {
        style_part_decl(decl, slot, part_context.visual, part_context);
        decl.id = part_context.id;
        auto scope = ctx.element(decl);
        (void)scope;
        if (slot.build) slot.build(ctx, part_context);
    }

} // namespace SFT::UI
