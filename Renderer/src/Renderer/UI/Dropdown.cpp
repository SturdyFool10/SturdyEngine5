#include <Renderer/UI/Dropdown.hpp>


namespace SFT::UI {

    /// Performs the dropdown part ID operation for `UI` using the supplied arguments.
    ///
    /// @param id Identifier of the target object or resource.
    /// @param part `part` value used by the operation.
    /// @param option_index Zero-based index of the target element or entry.
    ///
    /// @return Returns an engaged optional containing the result on success; returns `std::nullopt` when no result can be produced.
    UString dropdown_part_id(const UString &id, DropdownVisualPart part, std::optional<usize> option_index) {
        if (part == DropdownVisualPart::Trigger)
            return id;
        if (part == DropdownVisualPart::Option && option_index.has_value())
            return UString{id.cpp_string() + "#" + std::to_string(*option_index)};
        const char *suffix = part == DropdownVisualPart::Anchor      ? "#anchor"
                             : part == DropdownVisualPart::Indicator ? "#indicator"
                             : part == DropdownVisualPart::List      ? "#list"
                             : part == DropdownVisualPart::Header    ? "#header"
                             : part == DropdownVisualPart::Footer    ? "#footer"
                             : part == DropdownVisualPart::Empty     ? "#empty"
                             : part == DropdownVisualPart::Tooltip   ? "#tooltip"
                                                                     : "#option";
        return UString{id.cpp_string() + suffix};
    }

    namespace {

        bool attaches_right(FloatingAttachPoint point) noexcept {
            return point == FloatingAttachPoint::RightTop || point == FloatingAttachPoint::RightCenter || point == FloatingAttachPoint::RightBottom;
        }

        bool attaches_left(FloatingAttachPoint point) noexcept {
            return point == FloatingAttachPoint::LeftTop || point == FloatingAttachPoint::LeftCenter || point == FloatingAttachPoint::LeftBottom;
        }

        /// Where the list opens relative to the trigger, and how tall it may be there.
        struct ListPlacement {
            bool open_upward = false;
            f32 height = 0.0f;
        };

        /// One dropdown call: the anchor holds the trigger, the list and the tooltip, each of which is a method here.
        class DropdownFrame {
          public:
            DropdownFrame(Context &ctx, const UString &id, const ElementDecl &trigger_decl, const DropdownStyle &style, DropdownState &state,
                          f32 delta_seconds, usize selected_index, span<const DropdownOption> options, bool enabled, const DropdownComposition &composition)
                : ctx_(ctx), id_(id), trigger_decl_(trigger_decl), style_(style), state_(state), delta_seconds_(delta_seconds), options_(options),
                  composition_(composition), result_{.selected_index = selected_index}, selected_index_(selected_index) {
                anchor_enabled_ = enabled && composition.anchor.enabled;
                trigger_enabled_ = anchor_enabled_ && composition.trigger.enabled && composition.trigger.visible;
                if (!anchor_enabled_ || !composition.anchor.visible || !trigger_enabled_) state.open = false;
                tooltip_target_ = id;
            }

            [[nodiscard]] DropdownResult run() {
                if (!composition_.anchor.visible) return result_;
                trigger_bounds_ = ctx_.element_bounds(id_);
                auto anchor = begin_anchor();
                (void)anchor;
                if (composition_.trigger.visible) render_trigger();
                if (state_.open && composition_.list.visible) render_list();
                render_tooltip();
                return result_;
            }

          private:
            [[nodiscard]] bool has_selection() const noexcept { return selected_index_ < options_.size(); }

            [[nodiscard]] DropdownPartContext make_context(DropdownVisualPart part, const UString &part_id, const PartVisualState &visual,
                                                           std::optional<usize> option_index = std::nullopt, const DropdownOption *option = nullptr) const {
                return DropdownPartContext{
                    .part = part,
                    .visual = visual,
                    .id = part_id,
                    .open = state_.open,
                    .selected_index = selected_index_,
                    .option_index = option_index,
                    .option = option,
                    .trigger_bounds = trigger_bounds_,
                    .bounds = ctx_.element_bounds(part_id),
                };
            }

            // ---- anchor and trigger ----

            [[nodiscard]] ElementScope begin_anchor() {
                const PartVisualState visual{.enabled = anchor_enabled_, .active = state_.open};
                const UString anchor_id = dropdown_part_id(id_, DropdownVisualPart::Anchor);
                const DropdownPartContext context = make_context(DropdownVisualPart::Anchor, anchor_id, visual);
                ElementDecl decl{.sizing = {SizingAxis::fit(), SizingAxis::fit()}};
                style_part_decl(decl, composition_.anchor, visual, context);
                decl.id = anchor_id;
                auto scope = ctx_.element(decl);
                if (composition_.anchor.build) composition_.anchor.build(ctx_, context);
                return scope;
            }

            [[nodiscard]] bool shows_indicator() const {
                return composition_.indicator.visible && (style_.show_arrow_indicator || static_cast<bool>(composition_.indicator.build));
            }

            /// Pads the trigger on the indicator's side so its content does not run underneath the arrow.
            void reserve_indicator_space(ElementDecl &trigger) const {
                const auto reserved = static_cast<u16>(style_.arrow_reserved_space);
                if (attaches_right(style_.arrow_attach_point)) trigger.padding.right = std::max<u16>(trigger.padding.right, reserved);
                else if (attaches_left(style_.arrow_attach_point)) trigger.padding.left = std::max<u16>(trigger.padding.left, reserved);
            }

            void render_trigger() {
                trigger_hovered_ = trigger_enabled_ && ctx_.hovered(id_);
                const bool pressed = trigger_enabled_ && ctx_.pointer_down(id_);
                const bool clicked = trigger_enabled_ && ctx_.clicked(id_);
                const PartVisualState visual{
                    .enabled = trigger_enabled_,
                    .hovered = trigger_hovered_,
                    .pressed = pressed,
                    .active = state_.open,
                    .selected = has_selection(),
                };
                const DropdownPartContext context = make_context(DropdownVisualPart::Trigger, id_, visual,
                                                                 has_selection() ? std::optional<usize>{selected_index_} : std::nullopt,
                                                                 has_selection() ? &options_[selected_index_] : nullptr);
                const bool show_indicator = shows_indicator();

                state_.trigger_state.update(trigger_hovered_, pressed, trigger_enabled_, style_.trigger, delta_seconds_);
                ElementDecl trigger = trigger_decl_;
                trigger.background_color = state_.trigger_state.current_color();
                trigger.corner_radius = style_.trigger.corner_radius;
                trigger.border = style_.trigger.border;
                if (style_.center_trigger_content_vertically) trigger.child_alignment.y = AlignY::Center;
                if (show_indicator) reserve_indicator_space(trigger);
                style_part_decl(trigger, composition_.trigger, visual, context);
                if (trigger.cursor == CursorIcon::Auto) trigger.cursor = trigger_enabled_ ? CursorIcon::Pointer : CursorIcon::NotAllowed;
                trigger.id = id_;
                auto trigger_scope = ctx_.element(trigger);
                (void)trigger_scope;

                if (clicked) state_.open = !state_.open;
                if (composition_.trigger.render_default && has_selection() && options_[selected_index_].build) options_[selected_index_].build(ctx_);
                if (composition_.trigger.build) composition_.trigger.build(ctx_, context);
                if (show_indicator) render_indicator();
            }

            void render_indicator() {
                const UString indicator_id = dropdown_part_id(id_, DropdownVisualPart::Indicator);
                const PartVisualState visual{.enabled = trigger_enabled_, .active = state_.open};
                const DropdownPartContext context = make_context(DropdownVisualPart::Indicator, indicator_id, visual);
                ElementDecl decl{
                    .sizing = {SizingAxis::fit(), SizingAxis::fit()},
                    .floating = FloatingConfig{
                        .attach_to = FloatingAttachTo::Parent,
                        .element_attach_point = style_.arrow_attach_point,
                        .parent_attach_point = style_.arrow_attach_point,
                        .offset = style_.arrow_offset,
                        .capture_pointer = false,
                        .clip_to = FloatingClipTo::AttachedParent,
                    },
                };
                style_part_decl(decl, composition_.indicator, visual, context);
                decl.id = indicator_id;
                auto scope = ctx_.element(decl);
                (void)scope;
                if (composition_.indicator.render_default && style_.show_arrow_indicator) {
                    ctx_.text(u8"▾"_ustr, TextStyle{.color = style_.arrow_color, .font_id = style_.arrow_font_id, .font_size = style_.arrow_font_size});
                }
                if (composition_.indicator.build) composition_.indicator.build(ctx_, context);
            }

            // ---- list ----

            /// Floating lists must remain entirely usable inside the current UI context. Trigger bounds come from the prior completed layout
            /// (the same frame-to-frame source used for hover testing); prefer the larger side, opening upward near the viewport bottom.
            [[nodiscard]] ListPlacement place_list() const {
                const glm::vec2 viewport = ctx_.viewport_size();
                const f32 margin = std::max(style_.viewport_margin, 0.0f);
                const f32 trigger_top = trigger_bounds_ ? trigger_bounds_->position.y : margin;
                const f32 trigger_bottom = trigger_bounds_ ? trigger_bounds_->position.y + trigger_bounds_->size.y : margin;
                const f32 available_above = std::max(trigger_top - margin - list_gap, 0.0f);
                const f32 available_below = std::max(viewport.y - trigger_bottom - margin - list_gap, 0.0f);
                ListPlacement placement;
                placement.open_upward = trigger_bounds_.has_value() && available_above > available_below;
                const f32 available_height = std::max(placement.open_upward ? available_above : available_below, 1.0f);
                const f32 estimated_content_height = std::max(style_.estimated_option_height,
                                                              static_cast<f32>(options_.size()) * std::max(style_.estimated_option_height, 1.0f));
                placement.height = std::min(estimated_content_height, available_height);
                return placement;
            }

            void render_list() {
                const UString list_id = dropdown_part_id(id_, DropdownVisualPart::List);
                const PartVisualState visual{.enabled = anchor_enabled_ && composition_.list.enabled, .active = true};
                const DropdownPartContext context = make_context(DropdownVisualPart::List, list_id, visual);
                const ListPlacement placement = place_list();
                const bool up = placement.open_upward;
                ElementDecl decl{
                    .sizing = {SizingAxis::fit(), SizingAxis::fixed(placement.height)},
                    .direction = LayoutDirection::TopToBottom,
                    .background_color = style_.list_background,
                    .corner_radius = style_.corner_radius,
                    .border = style_.border,
                    .clip = ClipConfig{.vertical = true},
                    .floating = FloatingConfig{
                        .attach_to = FloatingAttachTo::Parent,
                        .element_attach_point = up ? FloatingAttachPoint::LeftBottom : FloatingAttachPoint::LeftTop,
                        .parent_attach_point = up ? FloatingAttachPoint::LeftTop : FloatingAttachPoint::LeftBottom,
                        .offset = {0.0f, up ? -list_gap : list_gap},
                        .z_index = static_cast<i16>(style_.list_z_index),
                    },
                };
                style_part_decl(decl, composition_.list, visual, context);
                decl.id = list_id;
                auto scope = ctx_.element(decl);
                (void)scope;
                if (composition_.list.build) composition_.list.build(ctx_, context);

                render_auxiliary(DropdownVisualPart::Header, composition_.header);
                if (options_.empty()) {
                    render_auxiliary(DropdownVisualPart::Empty, composition_.empty);
                } else if (composition_.option.visible) {
                    for (usize i = 0; i < options_.size(); ++i) render_option(i);
                }
                render_auxiliary(DropdownVisualPart::Footer, composition_.footer);

                // Opening a long menu should expose its current selection immediately instead of forcing the user to scroll from the first
                // row to discover it.
                if (has_selection()) (void)ctx_.scroll_into_view(list_id, dropdown_part_id(id_, DropdownVisualPart::Option, selected_index_));
            }

            /// Header, empty-state and footer rows: full-width parts with no interaction of their own.
            void render_auxiliary(DropdownVisualPart part, const PartSlot<DropdownPartContext> &slot) {
                if (!slot.visible) return;
                const UString part_id = dropdown_part_id(id_, part);
                const PartVisualState visual{.enabled = anchor_enabled_ && slot.enabled, .active = state_.open};
                render_part(ctx_, slot, ElementDecl{.sizing = {SizingAxis::grow(), SizingAxis::fit()}}, make_context(part, part_id, visual));
            }

            void render_option(usize i) {
                const UString option_id = dropdown_part_id(id_, DropdownVisualPart::Option, i);
                const bool predicate_enabled = !composition_.option_enabled || composition_.option_enabled(i);
                const bool enabled = anchor_enabled_ && composition_.list.enabled && composition_.option.enabled && predicate_enabled;
                const bool hovered = enabled && ctx_.hovered(option_id);
                const bool pressed = enabled && ctx_.pointer_down(option_id);
                if (enabled && ctx_.clicked(option_id)) {
                    result_.selected_index = i;
                    result_.changed = i != selected_index_;
                    state_.open = false;
                }
                if (hovered) {
                    tooltip_option_ = i;
                    tooltip_target_ = option_id;
                }
                const PartVisualState visual{.enabled = enabled, .hovered = hovered, .pressed = pressed, .selected = i == selected_index_};
                const DropdownPartContext context = make_context(DropdownVisualPart::Option, option_id, visual, i, &options_[i]);
                ElementDecl row{
                    .sizing = {SizingAxis::grow(), SizingAxis::fit()},
                    .padding = Padding::symmetric(style_.option_padding, style_.option_padding / 2),
                    .background_color = hovered ? style_.option_hovered : Color{0.0, 0.0, 0.0, 0.0},
                };
                style_part_decl(row, composition_.option, visual, context);
                if (row.cursor == CursorIcon::Auto) row.cursor = enabled ? CursorIcon::Pointer : CursorIcon::NotAllowed;
                row.id = option_id;
                auto scope = ctx_.element(row);
                (void)scope;
                if (composition_.option.render_default && options_[i].build) options_[i].build(ctx_);
                if (composition_.option.build) composition_.option.build(ctx_, context);
            }

            // ---- tooltip ----

            void render_tooltip() {
                if (!composition_.tooltip.visible || !composition_.tooltip.build || !(trigger_hovered_ || tooltip_option_.has_value())) return;
                const UString tooltip_id = dropdown_part_id(id_, DropdownVisualPart::Tooltip);
                const PartVisualState visual{.enabled = anchor_enabled_ && composition_.tooltip.enabled, .active = state_.open};
                const DropdownOption *option = tooltip_option_.has_value() ? &options_[*tooltip_option_] : (has_selection() ? &options_[selected_index_] : nullptr);
                const DropdownPartContext context = make_context(DropdownVisualPart::Tooltip, tooltip_id, visual, tooltip_option_, option);
                render_part(ctx_, composition_.tooltip,
                            ElementDecl{
                                .sizing = {SizingAxis::fit(), SizingAxis::fit()},
                                .floating = FloatingConfig{
                                    .attach_to = FloatingAttachTo::ElementWithId,
                                    .parent_id = tooltip_target_,
                                    .element_attach_point = FloatingAttachPoint::LeftBottom,
                                    .parent_attach_point = FloatingAttachPoint::LeftTop,
                                    .offset = {0.0f, -4.0f},
                                    .z_index = static_cast<i16>(style_.list_z_index + 1),
                                    .capture_pointer = false,
                                },
                            },
                            context);
            }

            static constexpr f32 list_gap = 4.0f;

            Context &ctx_;
            const UString &id_;
            const ElementDecl &trigger_decl_;
            const DropdownStyle &style_;
            DropdownState &state_;
            f32 delta_seconds_;
            span<const DropdownOption> options_;
            const DropdownComposition &composition_;
            DropdownResult result_;
            usize selected_index_;

            bool anchor_enabled_ = false;
            bool trigger_enabled_ = false;
            std::optional<ElementBounds> trigger_bounds_;
            bool trigger_hovered_ = false;
            std::optional<usize> tooltip_option_;
            UString tooltip_target_;
        };

    } // namespace
    /// Performs the dropdown operation for `UI` using the supplied arguments.
    ///
    /// @param ctx `ctx` value used by the operation.
    /// @param id Identifier of the target object or resource.
    /// @param trigger_decl `trigger_decl` value used by the operation.
    /// @param style `style` value used by the operation.
    /// @param state `state` value used by the operation.
    /// @param delta_seconds `delta_seconds` value used by the operation.
    /// @param selected_index Zero-based index of the target element or entry.
    /// @param options Configuration values controlling the operation.
    /// @param enabled Whether the associated behavior is enabled.
    /// @param composition `composition` value used by the operation.
    ///
    /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
    /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
    DropdownResult dropdown(Context &ctx, const UString &id, const ElementDecl &trigger_decl, const DropdownStyle &style, DropdownState &state, f32 delta_seconds, usize selected_index, span<const DropdownOption> options, bool enabled, const DropdownComposition &composition) {
        return DropdownFrame(ctx, id, trigger_decl, style, state, delta_seconds, selected_index, options, enabled, composition).run();
    }

    /// Performs the dropdown operation for `UI` using the supplied arguments.
    ///
    /// @param ctx `ctx` value used by the operation.
    /// @param id Identifier of the target object or resource.
    /// @param trigger_decl `trigger_decl` value used by the operation.
    /// @param style `style` value used by the operation.
    /// @param state `state` value used by the operation.
    /// @param delta_seconds `delta_seconds` value used by the operation.
    /// @param selected_index Zero-based index of the target element or entry.
    /// @param options Configuration values controlling the operation.
    /// @param enabled Whether the associated behavior is enabled.
    ///
    /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
    /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
    DropdownResult dropdown(Context &ctx, const UString &id, const ElementDecl &trigger_decl, const DropdownStyle &style, DropdownState &state, f32 delta_seconds, usize selected_index, span<const DropdownOption> options, bool enabled) {
        return dropdown(ctx, id, trigger_decl, style, state, delta_seconds, selected_index, options, enabled, DropdownComposition{});
    }

} // namespace SFT::UI

