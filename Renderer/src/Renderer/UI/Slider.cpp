#include <Renderer/UI/Slider.hpp>


namespace SFT::UI {

    /// Performs the slider part ID operation for `UI` using the supplied arguments.
    ///
    /// @param id Identifier of the target object or resource.
    /// @param part `part` value used by the operation.
    /// @param occurrence `occurrence` value used by the operation.
    ///
    /// @return Returns the value produced by the operation.
    /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
    UString slider_part_id(const ustr &id, SliderVisualPart part, usize occurrence) {
        if (part == SliderVisualPart::Root)
            return UString{id};
        const char *suffix = part == SliderVisualPart::Track         ? "#track"
                             : part == SliderVisualPart::Fill        ? "#fill"
                             : part == SliderVisualPart::Thumb       ? "#thumb"
                             : part == SliderVisualPart::Marker      ? "#marker:"
                             : part == SliderVisualPart::MarkerLabel ? "#marker-label:"
                             : part == SliderVisualPart::Label       ? "#label"
                                                                     : "#tooltip";
        const bool repeated = part == SliderVisualPart::Marker || part == SliderVisualPart::MarkerLabel;
        UString result{id};
        result.append(suffix);
        if (repeated) {
            const auto occurrence_text = std::to_string(occurrence);
            result.append(occurrence_text.c_str());
        }
        return result;
    }

    /// Performs the slider part ID operation for `UI` using the supplied arguments.
    ///
    /// @param id Identifier of the target object or resource.
    /// @param part `part` value used by the operation.
    /// @param occurrence `occurrence` value used by the operation.
    ///
    /// @return Returns the value produced by the operation.
    /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
    UString slider_part_id(const UString &id, SliderVisualPart part, usize occurrence) {
        return slider_part_id(id.as_ustr(), part, occurrence);
    }

    /// Returns the current or globally available dragging value.
    ///
    /// @return Returns the current dragging value.
    /// @note This function does not throw exceptions.
    bool SliderState::dragging() const noexcept { return dragging_; }

    /// Performs the dragging operation for `UI` using the supplied arguments.
    ///
    /// @param state `state` value used by the operation.
    ///
    /// @return Returns a reference to the requested state; the reference is tied to the lifetime of its owning object.
    /// @note This function does not throw exceptions.
    bool &DetailSliderAccess::dragging(SliderState &state) noexcept { return state.dragging_; }

    /// Performs the gesture changed operation for `UI` using the supplied arguments.
    ///
    /// @param state `state` value used by the operation.
    ///
    /// @return Returns a reference to the requested state; the reference is tied to the lifetime of its owning object.
    /// @note This function does not throw exceptions.
    bool &DetailSliderAccess::gesture_changed(SliderState &state) noexcept { return state.changed_during_gesture_; }

    /// Performs the drag from thumb operation for `UI` using the supplied arguments.
    ///
    /// @param state `state` value used by the operation.
    ///
    /// @return Returns a reference to the requested state; the reference is tied to the lifetime of its owning object.
    /// @note This function does not throw exceptions.
    bool &DetailSliderAccess::drag_from_thumb(SliderState &state) noexcept { return state.drag_from_thumb_; }

    /// Computes the grab offset required by the supplied values.
    ///
    /// @param state `state` value used by the operation.
    ///
    /// @return Returns a reference to the requested state; the reference is tied to the lifetime of its owning object.
    /// @note This function does not throw exceptions.
    f32 &DetailSliderAccess::grab_offset(SliderState &state) noexcept { return state.grab_offset_; }

    /// Performs the slider operation for `UI` using the supplied arguments.
    ///
    /// @param ctx `ctx` value used by the operation.
    /// @param decl `decl` value used by the operation.
    /// @param config Configuration values controlling the operation.
    /// @param style `style` value used by the operation.
    /// @param state `state` value used by the operation.
    /// @param value Value consumed by the operation.
    /// @param input `input` value used by the operation.
    /// @param enabled Whether the associated behavior is enabled.
    /// @param composition `composition` value used by the operation.
    ///
    /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
    /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
    namespace {

        /// One slider call: first the interaction (pointer, focus, keyboard) that decides the new value, then the elements that draw the
        /// slider's parts. Each is a handful of small methods so a part or an input can be changed on its own.
        class SliderFrame {
          public:
            SliderFrame(Context &ctx, const ElementDecl &decl, const SliderConfig &config, const SliderStyle &style, SliderState &state,
                        f64 value, const SliderInput &input, bool enabled, const SliderComposition &composition)
                : ctx_(ctx), decl_(decl), config_(config), style_(style), input_(input), composition_(composition), range_(Detail::slider_range(config)),
                  dragging_(DetailSliderAccess::dragging(state)), gesture_changed_(DetailSliderAccess::gesture_changed(state)),
                  drag_from_thumb_(DetailSliderAccess::drag_from_thumb(state)), grab_offset_(DetailSliderAccess::grab_offset(state)),
                  thumb_id_(slider_part_id(decl.id.as_ustr(), SliderVisualPart::Thumb)),
                  horizontal_(config.orientation == SliderOrientation::Horizontal), thumb_size_(std::max(style.thumb_size, 1.0f)) {
                result_.value = Detail::sanitize_slider_value(value, range_);
                result_.adjusted = !std::isfinite(value) || !Detail::slider_values_equal(result_.value, value, range_);

                root_visible_ = composition.root.visible;
                slider_enabled_ = enabled && root_visible_ && composition.root.enabled;
                track_enabled_ = slider_enabled_ && composition.track.visible && composition.track.enabled;
                thumb_enabled_ = slider_enabled_ && composition.thumb.visible && composition.thumb.enabled;
                result_.hovered = slider_enabled_ && (ctx.hovered(decl.id) || (composition.thumb.visible && ctx.hovered(thumb_id_)));
            }

            [[nodiscard]] SliderResult run() {
                interact();
                result_.dragging = dragging_ && ctx_.has_pointer_capture(decl_.id);
                result_.focused = slider_enabled_ && ctx_.has_focus(decl_.id);
                if (root_visible_) render();
                return result_;
            }

          private:
            // ---- value geometry ----

            /// Where along the screen axis (0 = left/top) a value fraction (0 = min) lands, given orientation and reversal.
            [[nodiscard]] f64 to_screen_fraction(f64 fraction) const noexcept {
                return horizontal_ == config_.reversed ? 1.0 - fraction : fraction;
            }

            // ---- interaction ----

            void end_gesture() noexcept {
                dragging_ = false;
                gesture_changed_ = false;
            }

            void interact() {
                release_drag_if_part_disabled();
                if (!slider_enabled_ || decl_.id.empty()) {
                    if (ctx_.has_pointer_capture(decl_.id)) ctx_.release_pointer(decl_.id);
                    ctx_.clear_focus(decl_.id);
                    end_gesture();
                    return;
                }
                if (dragging_ && !ctx_.has_pointer_capture(decl_.id)) {
                    end_gesture();
                    result_.cancelled = true;
                }
                if (input_.request_blur) ctx_.clear_focus(decl_.id);
                if (input_.request_focus) ctx_.focus(decl_.id);

                const optional<ElementBounds> bounds = ctx_.element_bounds(decl_.id);
                begin_drag_if_pressed(bounds);
                if (dragging_ && ctx_.has_pointer_capture(decl_.id)) continue_drag(bounds);
                if (ctx_.pointer_pressed_this_frame() && !result_.hovered && !dragging_) ctx_.clear_focus(decl_.id);
                if (ctx_.has_focus(decl_.id) && !dragging_) apply_keyboard();
            }

            /// A drag that started on a part that has since been disabled or hidden is cancelled.
            void release_drag_if_part_disabled() {
                if (!dragging_ || (drag_from_thumb_ ? thumb_enabled_ : track_enabled_)) return;
                if (ctx_.has_pointer_capture(decl_.id)) ctx_.release_pointer(decl_.id);
                end_gesture();
                result_.cancelled = true;
            }

            /// The pointer's offset from the thumb's centre, so grabbing the thumb off-centre does not make it jump.
            [[nodiscard]] f32 thumb_grab_offset(const ElementBounds &bounds) const {
                const f64 screen_fraction = to_screen_fraction(Detail::slider_fraction(result_.value, range_));
                const f32 length = horizontal_ ? bounds.size.x : bounds.size.y;
                const f32 origin = horizontal_ ? bounds.position.x : bounds.position.y;
                const f32 pointer = horizontal_ ? ctx_.pointer_position().x : ctx_.pointer_position().y;
                const f32 thumb_center = origin + thumb_size_ * 0.5f + static_cast<f32>(screen_fraction) * std::max(length - thumb_size_, 0.0f);
                return pointer - thumb_center;
            }

            void begin_drag_if_pressed(const optional<ElementBounds> &bounds) {
                const bool thumb_pressed = thumb_enabled_ && ctx_.clicked(thumb_id_);
                const bool track_pressed = track_enabled_ && ctx_.clicked(decl_.id);
                if (!(thumb_pressed || track_pressed) || !bounds.has_value() || !ctx_.try_capture_pointer(decl_.id)) return;
                ctx_.focus(decl_.id);
                dragging_ = true;
                gesture_changed_ = false;
                drag_from_thumb_ = thumb_pressed;
                grab_offset_ = thumb_pressed ? thumb_grab_offset(*bounds) : 0.0f;
            }

            void continue_drag(const optional<ElementBounds> &bounds) {
                if (ctx_.pointer_cancelled_this_frame()) {
                    result_.cancelled = true;
                    end_gesture();
                    ctx_.release_pointer(decl_.id);
                } else if (bounds.has_value()) {
                    const f64 next = Detail::pointer_slider_value(ctx_, *bounds, config_, range_, thumb_size_, grab_offset_);
                    if (!Detail::slider_values_equal(next, result_.value, range_)) {
                        result_.value = next;
                        result_.changed = true;
                        gesture_changed_ = true;
                    }
                }
                if (dragging_ && (ctx_.pointer_released_this_frame() || (!ctx_.pointer_is_down() && !ctx_.pointer_pressed_this_frame()))) {
                    result_.committed = gesture_changed_;
                    end_gesture();
                    ctx_.release_pointer(decl_.id);
                }
            }

            [[nodiscard]] f64 page_step(f64 small_step) const {
                if (config_.page_step.has_value() && std::isfinite(*config_.page_step) && *config_.page_step > 0.0) return *config_.page_step;
                return std::max(small_step * 10.0, (range_.max - range_.min) / 10.0);
            }

            [[nodiscard]] f64 value_after_key(SliderKey key, f64 small_step, f64 page) const {
                switch (key) {
                    case SliderKey::Decrement: return result_.value - small_step;
                    case SliderKey::Increment: return result_.value + small_step;
                    case SliderKey::PageDecrement: return result_.value - page;
                    case SliderKey::PageIncrement: return result_.value + page;
                    case SliderKey::Minimum: return range_.min;
                    case SliderKey::Maximum: return range_.max;
                }
                return result_.value;
            }

            void apply_keyboard() {
                const f64 small_step = Detail::keyboard_step(config_, range_);
                const f64 page = page_step(small_step);
                for (SliderKey key : input_.keys) {
                    const f64 next = Detail::sanitize_slider_value(value_after_key(key, small_step, page), range_);
                    if (!Detail::slider_values_equal(next, result_.value, range_)) {
                        result_.value = next;
                        result_.changed = true;
                        result_.committed = true;
                    }
                }
            }

            // ---- rendering ----

            /// A floating element attached to the slider's root that neither captures the pointer nor draws outside it.
            [[nodiscard]] static FloatingConfig anchored_to_root(FloatingAttachPoint element_point, FloatingAttachPoint parent_point, glm::vec2 offset) {
                return FloatingConfig{
                    .attach_to = FloatingAttachTo::Parent,
                    .element_attach_point = element_point,
                    .parent_attach_point = parent_point,
                    .offset = offset,
                    .capture_pointer = false,
                    .clip_to = FloatingClipTo::AttachedParent,
                };
            }

            /// Offset along the slider's axis for something at `screen_fraction` of the thumb's travel.
            [[nodiscard]] glm::vec2 axis_offset(f64 screen_fraction) const {
                const f32 along = thumb_size_ * 0.5f + static_cast<f32>(screen_fraction) * travel_;
                return horizontal_ ? glm::vec2{along, 0.0f} : glm::vec2{0.0f, along};
            }

            [[nodiscard]] SliderPartContext make_context(SliderVisualPart part, const UString &part_id, const PartVisualState &visual,
                                                         f64 part_screen_fraction = 0.0, optional<f64> marker_value = std::nullopt,
                                                         usize marker_index = 0, bool generated_marker = false) const {
                return SliderPartContext{
                    .part = part,
                    .visual = visual,
                    .id = part_id,
                    .orientation = config_.orientation,
                    .reversed = config_.reversed,
                    .value = result_.value,
                    .min = range_.min,
                    .max = range_.max,
                    .value_fraction = value_fraction_,
                    .screen_fraction = part_screen_fraction,
                    .marker_value = marker_value,
                    .marker_index = marker_index,
                    .generated_marker = generated_marker,
                    .bounds = ctx_.element_bounds(part_id),
                };
            }

            void render_slot(const PartSlot<SliderPartContext> &slot, ElementDecl part_decl, const SliderPartContext &part_context) {
                if (slot.visible) render_part(ctx_, slot, std::move(part_decl), part_context);
            }

            /// Declares the root element; the returned scope keeps every other part inside it until it is destroyed.
            [[nodiscard]] ElementScope begin_root() {
                ElementDecl root = decl_;
                root.child_alignment = {AlignX::Center, AlignY::Center};
                if (result_.focused) root.border = style_.focused_border;
                style_part_decl(root, composition_.root, root_context_.visual, root_context_);
                if (root.cursor == CursorIcon::Auto) {
                    root.cursor = !slider_enabled_ ? CursorIcon::NotAllowed : result_.dragging ? CursorIcon::Grabbing : CursorIcon::Pointer;
                }
                root.id = decl_.id;
                return ctx_.element(root);
            }

            void render_label() {
                if (!composition_.label.visible) return;
                const UString label_id = slider_part_id(decl_.id.as_ustr(), SliderVisualPart::Label);
                const PartVisualState visual{.enabled = slider_enabled_ && composition_.label.enabled};
                render_slot(composition_.label,
                            ElementDecl{
                                .sizing = {SizingAxis::fit(), SizingAxis::fit()},
                                .floating = anchored_to_root(FloatingAttachPoint::RightCenter, FloatingAttachPoint::LeftCenter, {-8.0f, 0.0f}),
                            },
                            make_context(SliderVisualPart::Label, label_id, visual, screen_fraction_));
            }

            [[nodiscard]] Sizing along_axis_sizing(f32 length) const {
                return horizontal_ ? Sizing{SizingAxis::fixed(length), SizingAxis::fixed(style_.track_thickness)}
                                   : Sizing{SizingAxis::fixed(style_.track_thickness), SizingAxis::fixed(length)};
            }

            void render_track() {
                const UString track_id = slider_part_id(decl_.id.as_ustr(), SliderVisualPart::Track);
                const PartVisualState visual{
                    .enabled = track_enabled_,
                    .hovered = track_enabled_ && ctx_.hovered(decl_.id),
                    .pressed = track_enabled_ && ctx_.pointer_down(decl_.id),
                    .active = result_.dragging && !drag_from_thumb_,
                    .focused = result_.focused,
                };
                render_slot(composition_.track,
                            ElementDecl{
                                .sizing = along_axis_sizing(travel_),
                                .background_color = track_enabled_ ? style_.track : style_.track_disabled,
                                .corner_radius = CornerRadius::all(style_.track_thickness * 0.5f),
                            },
                            make_context(SliderVisualPart::Track, track_id, visual, screen_fraction_));
            }

            void render_fill() {
                if (!composition_.fill.visible) return;
                const f32 fill_length = static_cast<f32>(value_fraction_) * travel_;
                const UString fill_id = slider_part_id(decl_.id.as_ustr(), SliderVisualPart::Fill);
                const PartVisualState visual{
                    .enabled = slider_enabled_ && composition_.fill.enabled,
                    .hovered = result_.hovered,
                    .active = result_.dragging,
                    .focused = result_.focused,
                };
                // The fill grows from the min end, which is the far end when reversed.
                const FloatingAttachPoint start = horizontal_ ? (config_.reversed ? FloatingAttachPoint::RightCenter : FloatingAttachPoint::LeftCenter)
                                                              : (config_.reversed ? FloatingAttachPoint::CenterTop : FloatingAttachPoint::CenterBottom);
                const glm::vec2 offset = horizontal_ ? glm::vec2{config_.reversed ? -thumb_size_ * 0.5f : thumb_size_ * 0.5f, 0.0f}
                                                     : glm::vec2{0.0f, config_.reversed ? thumb_size_ * 0.5f : -thumb_size_ * 0.5f};
                render_slot(composition_.fill,
                            ElementDecl{
                                .sizing = along_axis_sizing(fill_length),
                                .background_color = visual.enabled ? style_.fill : style_.fill_disabled,
                                .corner_radius = CornerRadius::all(style_.track_thickness * 0.5f),
                                .floating = anchored_to_root(start, start, offset),
                            },
                            make_context(SliderVisualPart::Fill, fill_id, visual, screen_fraction_));
            }

            void render_marker(f64 tick_value, bool generated) {
                if (!composition_.marker.visible || !std::isfinite(tick_value) || tick_value < range_.min || tick_value > range_.max) return;
                const f64 fraction = to_screen_fraction(Detail::slider_fraction(tick_value, range_));
                const glm::vec2 offset = axis_offset(fraction);
                const FloatingAttachPoint root_point = horizontal_ ? FloatingAttachPoint::LeftCenter : FloatingAttachPoint::CenterTop;
                const UString marker_id = slider_part_id(decl_.id.as_ustr(), SliderVisualPart::Marker, marker_index_);
                const PartVisualState marker_visual{.enabled = slider_enabled_ && composition_.marker.enabled};
                render_slot(composition_.marker,
                            ElementDecl{
                                .sizing = horizontal_ ? Sizing{SizingAxis::fixed(style_.tick_thickness), SizingAxis::fixed(style_.tick_length)}
                                                      : Sizing{SizingAxis::fixed(style_.tick_length), SizingAxis::fixed(style_.tick_thickness)},
                                .background_color = style_.tick,
                                .floating = anchored_to_root(FloatingAttachPoint::CenterCenter, root_point, offset),
                            },
                            make_context(SliderVisualPart::Marker, marker_id, marker_visual, fraction, tick_value, marker_index_, generated));

                if (composition_.marker_label.visible) {
                    const UString label_id = slider_part_id(decl_.id.as_ustr(), SliderVisualPart::MarkerLabel, marker_index_);
                    const PartVisualState label_visual{.enabled = slider_enabled_ && composition_.marker_label.enabled};
                    const glm::vec2 label_offset = offset + (horizontal_ ? glm::vec2{0.0f, style_.tick_length * 0.5f + 2.0f}
                                                                         : glm::vec2{style_.tick_length * 0.5f + 2.0f, 0.0f});
                    render_slot(composition_.marker_label,
                                ElementDecl{
                                    .sizing = {SizingAxis::fit(), SizingAxis::fit()},
                                    .floating = anchored_to_root(horizontal_ ? FloatingAttachPoint::CenterTop : FloatingAttachPoint::LeftCenter,
                                                                 root_point, label_offset),
                                },
                                make_context(SliderVisualPart::MarkerLabel, label_id, label_visual, fraction, tick_value, marker_index_, generated));
                }
                ++marker_index_;
            }

            /// Explicit ticks first, then (when enabled) one per step up to the generated-tick cap.
            void render_markers() {
                for (const SliderTick &tick : config_.ticks) render_marker(tick.value, false);
                if (!config_.show_step_ticks || !range_.step.has_value() || !(*range_.step > 0.0) || config_.max_generated_ticks == 0) return;
                const f64 count_f = std::floor((range_.max - range_.min) / *range_.step) + 1.0;
                const usize count = static_cast<usize>(std::min<f64>(count_f, static_cast<f64>(config_.max_generated_ticks)));
                for (usize i = 0; i < count; ++i) render_marker(range_.min + static_cast<f64>(i) * *range_.step, true);
            }

            void render_thumb() {
                if (!composition_.thumb.visible) return;
                const bool thumb_hovered = thumb_enabled_ && result_.hovered;
                const PartVisualState visual{
                    .enabled = thumb_enabled_,
                    .hovered = thumb_hovered,
                    .pressed = thumb_enabled_ && ctx_.pointer_down(thumb_id_),
                    .active = result_.dragging && drag_from_thumb_,
                    .focused = result_.focused,
                };
                const Color thumb_color = !thumb_enabled_ ? style_.thumb_disabled
                                          : result_.dragging ? style_.thumb_dragging
                                          : thumb_hovered    ? style_.thumb_hovered
                                                             : style_.thumb;
                render_slot(composition_.thumb,
                            ElementDecl{
                                .sizing = {SizingAxis::fixed(thumb_size_), SizingAxis::fixed(thumb_size_)},
                                .background_color = thumb_color,
                                .corner_radius = CornerRadius::all(thumb_size_ * 0.5f),
                                .floating = anchored_to_root(FloatingAttachPoint::CenterCenter,
                                                             horizontal_ ? FloatingAttachPoint::LeftCenter : FloatingAttachPoint::CenterTop,
                                                             axis_offset(screen_fraction_)),
                                .cursor = !thumb_enabled_ ? CursorIcon::NotAllowed : visual.active ? CursorIcon::Grabbing : CursorIcon::Grab,
                            },
                            make_context(SliderVisualPart::Thumb, thumb_id_, visual, screen_fraction_));
            }

            void render_tooltip() {
                if (!composition_.tooltip.visible || !composition_.tooltip.build || !(result_.hovered || result_.focused || result_.dragging)) return;
                const UString tooltip_id = slider_part_id(decl_.id.as_ustr(), SliderVisualPart::Tooltip);
                const PartVisualState visual{
                    .enabled = slider_enabled_ && composition_.tooltip.enabled,
                    .hovered = result_.hovered,
                    .active = result_.dragging,
                    .focused = result_.focused,
                };
                render_slot(composition_.tooltip,
                            ElementDecl{
                                .sizing = {SizingAxis::fit(), SizingAxis::fit()},
                                .floating = FloatingConfig{
                                    .attach_to = FloatingAttachTo::ElementWithId,
                                    .parent_id = composition_.thumb.visible ? thumb_id_ : decl_.id,
                                    .element_attach_point = FloatingAttachPoint::LeftBottom,
                                    .parent_attach_point = FloatingAttachPoint::LeftTop,
                                    .offset = {0.0f, -4.0f},
                                    .z_index = 100,
                                    .capture_pointer = false,
                                },
                            },
                            make_context(SliderVisualPart::Tooltip, tooltip_id, visual, screen_fraction_));
            }

            void render() {
                value_fraction_ = Detail::slider_fraction(result_.value, range_);
                screen_fraction_ = to_screen_fraction(value_fraction_);
                const optional<ElementBounds> bounds = ctx_.element_bounds(decl_.id);
                const f32 length = bounds.has_value() ? (horizontal_ ? bounds->size.x : bounds->size.y)
                                                      : Detail::declared_axis_size(decl_, config_.orientation);
                travel_ = std::max(length - thumb_size_, 0.0f);

                root_context_ = make_context(SliderVisualPart::Root, decl_.id,
                                             PartVisualState{
                                                 .enabled = slider_enabled_,
                                                 .hovered = result_.hovered,
                                                 .active = result_.dragging,
                                                 .focused = result_.focused,
                                             },
                                             screen_fraction_);
                auto root_scope = begin_root();
                (void)root_scope;

                render_label();
                render_track();
                render_fill();
                render_markers();
                render_thumb();
                render_tooltip();
                if (composition_.root.build) composition_.root.build(ctx_, root_context_);
            }

            Context &ctx_;
            const ElementDecl &decl_;
            const SliderConfig &config_;
            const SliderStyle &style_;
            const SliderInput &input_;
            const SliderComposition &composition_;
            Detail::SliderRange range_;
            bool &dragging_;
            bool &gesture_changed_;
            bool &drag_from_thumb_;
            f32 &grab_offset_;
            UString thumb_id_;
            bool horizontal_;
            f32 thumb_size_;

            SliderResult result_{};
            bool root_visible_ = false;
            bool slider_enabled_ = false;
            bool track_enabled_ = false;
            bool thumb_enabled_ = false;

            // Filled in by `render()`.
            f64 value_fraction_ = 0.0;
            f64 screen_fraction_ = 0.0;
            f32 travel_ = 0.0f;
            usize marker_index_ = 0;
            SliderPartContext root_context_{};
        };

    } // namespace

    SliderResult slider(Context &ctx, const ElementDecl &decl, const SliderConfig &config, const SliderStyle &style, SliderState &state, f64 value, const SliderInput &input, bool enabled, const SliderComposition &composition) {
        return SliderFrame(ctx, decl, config, style, state, value, input, enabled, composition).run();
    }

    /// Performs the slider operation for `UI` using the supplied arguments.
    ///
    /// @param ctx `ctx` value used by the operation.
    /// @param decl `decl` value used by the operation.
    /// @param config Configuration values controlling the operation.
    /// @param style `style` value used by the operation.
    /// @param state `state` value used by the operation.
    /// @param value Value consumed by the operation.
    /// @param input `input` value used by the operation.
    /// @param enabled Whether the associated behavior is enabled.
    ///
    /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
    /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
    SliderResult slider(Context &ctx, const ElementDecl &decl, const SliderConfig &config, const SliderStyle &style, SliderState &state, f64 value, const SliderInput &input, bool enabled) {
        return slider(ctx, decl, config, style, state, value, input, enabled, SliderComposition{});
    }

} // namespace SFT::UI

namespace SFT::UI::Detail {

    /// Performs the slider range operation for `Detail` using the supplied arguments.
    ///
    /// @param config Configuration values controlling the operation.
    ///
    /// @return Returns the value produced by the operation.
    /// @note This function does not throw exceptions.
    SliderRange slider_range(const SliderConfig &config) noexcept {
        SliderRange result;
        result.min = std::isfinite(config.min) ? config.min : 0.0;
        result.max = std::isfinite(config.max) ? config.max : 100.0;
        if (result.max < result.min) {
            result.max = result.min;
        }
        if (!config.step.has_value()) {
            result.step = std::nullopt;
        } else {
            const f64 step = *config.step;
            result.step = std::isfinite(step) && step > 0.0 ? step : 1.0;
        }
        return result;
    }

    /// Performs the sanitize slider value operation for `Detail` using the supplied arguments.
    ///
    /// @param value Value consumed by the operation.
    /// @param range Range of values to process.
    ///
    /// @return Returns the value produced by the operation.
    /// @note This function does not throw exceptions.
    f64 sanitize_slider_value(f64 value, const SliderRange &range) noexcept {
        if (!std::isfinite(value)) {
            value = range.min + (range.max - range.min) * 0.5;
        }
        value = std::clamp(value, range.min, range.max);
        if (range.step.has_value() && range.max > range.min) {
            const f64 steps = (value - range.min) / *range.step;
            const f64 max_steps = std::floor((range.max - range.min) / *range.step);


            const f64 snapped_steps = std::clamp(std::floor(steps + 0.5), 0.0, max_steps);
            value = range.min + snapped_steps * *range.step;
        }
        return value;
    }

    /// Performs the slider values equal operation for `Detail` using the supplied arguments.
    ///
    /// @param lhs Left-hand operand.
    /// @param rhs Right-hand operand.
    /// @param range Range of values to process.
    ///
    /// @return Returns the boolean result of the operation.
    /// @note This function does not throw exceptions.
    bool slider_values_equal(f64 lhs, f64 rhs, const SliderRange &range) noexcept {
        if (lhs == rhs) {
            return true;
        }
        const f64 scale = std::max({1.0, std::abs(lhs), std::abs(rhs), std::abs(range.max - range.min)});
        return std::abs(lhs - rhs) <= std::numeric_limits<f64>::epsilon() * scale * 8.0;
    }

    /// Performs the slider fraction operation for `Detail` using the supplied arguments.
    ///
    /// @param value Value consumed by the operation.
    /// @param range Range of values to process.
    ///
    /// @return Returns the value produced by the operation.
    /// @note This function does not throw exceptions.
    f64 slider_fraction(f64 value, const SliderRange &range) noexcept {
        return range.max > range.min ? std::clamp((value - range.min) / (range.max - range.min), 0.0, 1.0) : 0.0;
    }

    /// Returns the declared axis size for this `Detail`.
    ///
    /// @param decl `decl` value used by the operation.
    /// @param orientation `orientation` value used by the operation.
    ///
    /// @return Returns the requested count or size.
    /// @note This function does not throw exceptions.
    f32 declared_axis_size(const ElementDecl &decl, SliderOrientation orientation) noexcept {
        const SizingAxis &axis = orientation == SliderOrientation::Horizontal ? decl.sizing.width : decl.sizing.height;
        return axis.kind == SizingKind::Fixed ? std::max(axis.value, 0.0f) : 0.0f;
    }

    /// Performs the pointer slider value operation for `Detail` using the supplied arguments.
    ///
    /// @param ctx `ctx` value used by the operation.
    /// @param bounds `bounds` value used by the operation.
    /// @param config Configuration values controlling the operation.
    /// @param range Range of values to process.
    /// @param thumb_size Requested or available size for the operation.
    /// @param grab_offset Offset from the beginning of the relevant range or buffer.
    ///
    /// @return Returns the value produced by the operation.
    /// @note This function does not throw exceptions.
    f64 pointer_slider_value(const Context &ctx, const ElementBounds &bounds, const SliderConfig &config, const SliderRange &range, f32 thumb_size, f32 grab_offset) noexcept {
        const bool horizontal = config.orientation == SliderOrientation::Horizontal;
        const f32 length = horizontal ? bounds.size.x : bounds.size.y;
        const f32 origin = horizontal ? bounds.position.x : bounds.position.y;
        const f32 pointer = horizontal ? ctx.pointer_position().x : ctx.pointer_position().y;
        const f32 travel = std::max(length - thumb_size, 0.0f);
        if (travel <= 0.0f || range.max <= range.min) {
            return range.min;
        }
        const f64 screen_fraction = std::clamp(static_cast<f64>((pointer - origin - thumb_size * 0.5f - grab_offset) / travel), 0.0, 1.0);
        f64 value_fraction = screen_fraction;
        if (horizontal) {
            if (config.reversed)
                value_fraction = 1.0 - value_fraction;
        } else if (!config.reversed) {
            value_fraction = 1.0 - value_fraction;
        }
        return sanitize_slider_value(range.min + value_fraction * (range.max - range.min), range);
    }

    /// Performs the keyboard step operation for `Detail` using the supplied arguments.
    ///
    /// @param config Configuration values controlling the operation.
    /// @param range Range of values to process.
    ///
    /// @return Returns the value produced by the operation.
    /// @note This function does not throw exceptions.
    f64 keyboard_step(const SliderConfig &config, const SliderRange &range) noexcept {
        if (config.keyboard_step.has_value() && std::isfinite(*config.keyboard_step) && *config.keyboard_step > 0.0) {
            return *config.keyboard_step;
        }
        if (range.step.has_value()) {
            return *range.step;
        }
        return std::max((range.max - range.min) / 100.0, std::numeric_limits<f64>::epsilon());
    }

    /// Renders slider mark using the current rendering state.
    ///
    /// @param ctx `ctx` value used by the operation.
    /// @param orientation `orientation` value used by the operation.
    /// @param screen_fraction `screen_fraction` value used by the operation.
    /// @param travel `travel` value used by the operation.
    /// @param thumb_size Requested or available size for the operation.
    /// @param style `style` value used by the operation.
    ///
    /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
    void render_slider_mark(Context &ctx, SliderOrientation orientation, f64 screen_fraction, f32 travel, f32 thumb_size, const SliderStyle &style) {
        ElementDecl mark{
            .sizing = orientation == SliderOrientation::Horizontal
                          ? Sizing{SizingAxis::fixed(style.tick_thickness), SizingAxis::fixed(style.tick_length)}
                          : Sizing{SizingAxis::fixed(style.tick_length), SizingAxis::fixed(style.tick_thickness)},
            .background_color = style.tick,
            .floating = FloatingConfig{
                .attach_to = FloatingAttachTo::Parent,
                .element_attach_point = FloatingAttachPoint::CenterCenter,
                .parent_attach_point = orientation == SliderOrientation::Horizontal
                                           ? FloatingAttachPoint::LeftCenter
                                           : FloatingAttachPoint::CenterTop,
                .offset = orientation == SliderOrientation::Horizontal
                              ? glm::vec2{thumb_size * 0.5f + static_cast<f32>(screen_fraction) * travel, 0.0f}
                              : glm::vec2{0.0f, thumb_size * 0.5f + static_cast<f32>(screen_fraction) * travel},
                .capture_pointer = false,


                .clip_to = FloatingClipTo::AttachedParent,
            },
        };
        auto scope = ctx.element(mark);
        (void)scope;
    }

} // namespace SFT::UI::Detail

