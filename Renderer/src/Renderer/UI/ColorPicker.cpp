#include <Renderer/UI/ColorPicker.hpp>


namespace SFT::UI {

    /// Performs the color picker components operation for `UI` using the supplied arguments.
    ///
    /// @param color_space `color_space` value used by the operation.
    ///
    /// @return Returns a non-owning view of the underlying data; the view remains valid only while that storage is not invalidated.
    /// @note This function does not throw exceptions.
    span<const ColorPickerComponent> color_picker_components(ColorPickerColorSpace color_space) noexcept {
        static constexpr array<ColorPickerComponent, 3> rgb{{{"R", 0.0, 1.0}, {"G", 0.0, 1.0}, {"B", 0.0, 1.0}}};
        static constexpr array<ColorPickerComponent, 3> xyz{{{"X", 0.0, 1.1}, {"Y", 0.0, 1.0}, {"Z", 0.0, 1.1}}};
        static constexpr array<ColorPickerComponent, 3> hsl{{{"H", 0.0, 360.0}, {"S", 0.0, 1.0}, {"L", 0.0, 1.0}}};
        static constexpr array<ColorPickerComponent, 3> hsv{{{"H", 0.0, 360.0}, {"S", 0.0, 1.0}, {"V", 0.0, 1.0}}};
        static constexpr array<ColorPickerComponent, 3> hwb{{{"H", 0.0, 360.0}, {"W", 0.0, 1.0}, {"B", 0.0, 1.0}}};
        static constexpr array<ColorPickerComponent, 3> lab{{{"L", 0.0, 100.0}, {"a", -128.0, 128.0}, {"b", -128.0, 128.0}}};
        static constexpr array<ColorPickerComponent, 3> lch{{{"L", 0.0, 100.0}, {"C", 0.0, 150.0}, {"H", 0.0, 360.0}}};
        static constexpr array<ColorPickerComponent, 3> luv{{{"L", 0.0, 100.0}, {"u", -220.0, 220.0}, {"v", -220.0, 220.0}}};
        static constexpr array<ColorPickerComponent, 3> oklab{{{"L", 0.0, 1.0}, {"a", -0.4, 0.4}, {"b", -0.4, 0.4}}};
        static constexpr array<ColorPickerComponent, 3> oklch{{{"L", 0.0, 1.0}, {"C", 0.0, 0.4}, {"H", 0.0, 360.0}}};
        switch (color_space) {
            case ColorPickerColorSpace::Xyz:
                return xyz;
            case ColorPickerColorSpace::Hsl:
                return hsl;
            case ColorPickerColorSpace::Hsv:
                return hsv;
            case ColorPickerColorSpace::Hwb:
                return hwb;
            case ColorPickerColorSpace::Lab:
                return lab;
            case ColorPickerColorSpace::Lch:
                return lch;
            case ColorPickerColorSpace::Luv:
                return luv;
            case ColorPickerColorSpace::Oklab:
                return oklab;
            case ColorPickerColorSpace::Oklch:
                return oklch;
            case ColorPickerColorSpace::Srgb:
            case ColorPickerColorSpace::Linear:
            case ColorPickerColorSpace::AdobeRgb:
            case ColorPickerColorSpace::DisplayP3:
            case ColorPickerColorSpace::Rec2020:
            case ColorPickerColorSpace::Count:
                break;
        }
        return rgb;
    }

    /// Returns a human-readable name for the supplied color picker space value.
    ///
    /// @param color_space `color_space` value used by the operation.
    ///
    /// @return Returns a pointer to a static null-terminated label; the returned pointer is not owned by the caller.
    /// @note This function does not throw exceptions.
    const char *color_picker_space_name(ColorPickerColorSpace color_space) noexcept {
        switch (color_space) {
            case ColorPickerColorSpace::Srgb:
                return "sRGB";
            case ColorPickerColorSpace::Linear:
                return "Linear RGB";
            case ColorPickerColorSpace::Xyz:
                return "CIE XYZ";
            case ColorPickerColorSpace::AdobeRgb:
                return "Adobe RGB";
            case ColorPickerColorSpace::DisplayP3:
                return "Display P3";
            case ColorPickerColorSpace::Rec2020:
                return "Rec. 2020";
            case ColorPickerColorSpace::Hsl:
                return "HSL";
            case ColorPickerColorSpace::Hsv:
                return "HSV";
            case ColorPickerColorSpace::Hwb:
                return "HWB";
            case ColorPickerColorSpace::Lab:
                return "CIELAB";
            case ColorPickerColorSpace::Lch:
                return "CIELCh";
            case ColorPickerColorSpace::Luv:
                return "CIELUV";
            case ColorPickerColorSpace::Oklab:
                return "Oklab";
            case ColorPickerColorSpace::Oklch:
                return "Oklch";
            case ColorPickerColorSpace::Count:
                break;
        }
        return "sRGB";
    }

    /// Performs the color picker component values operation for `UI` using the supplied arguments.
    ///
    /// @param value Value consumed by the operation.
    ///
    /// @return Returns the value produced by the operation.
    /// @note This function does not throw exceptions.
    array<f64, 4> color_picker_component_values(const ColorPickerValue &value) noexcept {
        using Foundation::Color::AdobeRgb;
        using Foundation::Color::DisplayP3;
        using Foundation::Color::Hsl;
        using Foundation::Color::Hsv;
        using Foundation::Color::Hwb;
        using Foundation::Color::Lab;
        using Foundation::Color::Lch;
        using Foundation::Color::Linear;
        using Foundation::Color::Luv;
        using Foundation::Color::Oklab;
        using Foundation::Color::Oklch;
        using Foundation::Color::Rec2020;
        using Foundation::Color::Srgb;
        using Foundation::Color::Xyz;
        return std::visit(
            [](const auto &typed) -> array<f64, 4> {
                using T = std::decay_t<decltype(typed)>;
                if constexpr (std::is_same_v<T, Srgb> || std::is_same_v<T, Linear> || std::is_same_v<T, AdobeRgb> ||
                              std::is_same_v<T, DisplayP3> || std::is_same_v<T, Rec2020>) {
                    return {typed.r, typed.g, typed.b, typed.a};
                } else if constexpr (std::is_same_v<T, Xyz>) {
                    return {typed.x, typed.y, typed.z, typed.alpha};
                } else if constexpr (std::is_same_v<T, Hsl>) {
                    return {typed.h, typed.s, typed.l, typed.a};
                } else if constexpr (std::is_same_v<T, Hsv>) {
                    return {typed.h, typed.s, typed.v, typed.a};
                } else if constexpr (std::is_same_v<T, Hwb>) {
                    return {typed.h, typed.w, typed.b, typed.a};
                } else if constexpr (std::is_same_v<T, Lab> || std::is_same_v<T, Oklab>) {
                    return {typed.l, typed.a, typed.b, typed.alpha};
                } else if constexpr (std::is_same_v<T, Lch>) {
                    return {typed.l, typed.c, typed.h, typed.a};
                } else if constexpr (std::is_same_v<T, Luv>) {
                    return {typed.l, typed.u, typed.v, typed.alpha};
                } else {
                    static_assert(std::is_same_v<T, Oklch>);
                    return {typed.l, typed.c, typed.h, typed.alpha};
                }
            },
            value);
    }

    /// Performs the color picker part ID operation for `UI` using the supplied arguments.
    ///
    /// @param id Identifier of the target object or resource.
    /// @param part `part` value used by the operation.
    /// @param target `target` value used by the operation.
    ///
    /// @return Returns the value produced by the operation.
    /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
    UString color_picker_part_id(const ustr &id, ColorPickerVisualPart part, ColorPickerVisualPart target) {
        const char *suffix = part == ColorPickerVisualPart::Dropdown                ? "#color-space"
                             : part == ColorPickerVisualPart::SaturationValue       ? "#sv"
                             : part == ColorPickerVisualPart::SaturationValueMarker ? "#sv-marker"
                             : part == ColorPickerVisualPart::Hue                   ? "#hue"
                             : part == ColorPickerVisualPart::HueMarker             ? "#hue-marker"
                             : part == ColorPickerVisualPart::Alpha                 ? "#alpha"
                             : part == ColorPickerVisualPart::AlphaMarker           ? "#alpha-marker"
                             : part == ColorPickerVisualPart::Preview               ? "#preview"
                             : part == ColorPickerVisualPart::Tooltip               ? "#tooltip"
                             : part == ColorPickerVisualPart::Label                 ? "#label:"
                                                                                    : "";
        if (part == ColorPickerVisualPart::Root)
            return UString{id};
        const bool targeted = part == ColorPickerVisualPart::Label;
        UString result{id};
        result.append(suffix);
        if (targeted) {
            const auto target_text = std::to_string(static_cast<u8>(target));
            result.append(target_text.c_str());
        }
        return result;
    }

    /// Performs the color picker part ID operation for `UI` using the supplied arguments.
    ///
    /// @param id Identifier of the target object or resource.
    /// @param part `part` value used by the operation.
    /// @param target `target` value used by the operation.
    ///
    /// @return Returns the value produced by the operation.
    /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
    UString color_picker_part_id(const UString &id, ColorPickerVisualPart part, ColorPickerVisualPart target) {
        return color_picker_part_id(id.as_ustr(), part, target);
    }

    /// Returns the current or globally available active part value.
    ///
    /// @return Returns the current active part value.
    /// @note This function does not throw exceptions.
    ColorPickerPart ColorPickerState::active_part() const noexcept { return active_part_; }

    /// Returns the current or globally available color space value.
    ///
    /// @return Returns the current color space value.
    /// @note This function does not throw exceptions.
    ColorPickerColorSpace ColorPickerState::color_space() const noexcept { return color_space_; }

    /// Sets the color space for this `UI`.
    ///
    /// @param color_space `color_space` value used by the operation.
    ///
    /// @return Returns the value produced by the operation.
    /// @note This function does not throw exceptions.
    void ColorPickerState::set_color_space(ColorPickerColorSpace color_space) noexcept {
        if (color_space < ColorPickerColorSpace::Count) {
            color_space_ = color_space;
        }
    }

    /// Performs the initialized operation for `UI` using the supplied arguments.
    ///
    /// @param s `s` value used by the operation.
    ///
    /// @return Returns a reference to the requested state; the reference is tied to the lifetime of its owning object.
    /// @note This function does not throw exceptions.
    bool &DetailColorPickerAccess::initialized(ColorPickerState &s) noexcept { return s.initialized_; }

    /// Performs the hue operation for `UI` using the supplied arguments.
    ///
    /// @param s `s` value used by the operation.
    ///
    /// @return Returns a reference to the requested state; the reference is tied to the lifetime of its owning object.
    /// @note This function does not throw exceptions.
    f64 &DetailColorPickerAccess::hue(ColorPickerState &s) noexcept { return s.hue_; }

    /// Performs the saturation operation for `UI` using the supplied arguments.
    ///
    /// @param s `s` value used by the operation.
    ///
    /// @return Returns a reference to the requested state; the reference is tied to the lifetime of its owning object.
    /// @note This function does not throw exceptions.
    f64 &DetailColorPickerAccess::saturation(ColorPickerState &s) noexcept { return s.saturation_; }

    /// Performs the value operation for `UI` using the supplied arguments.
    ///
    /// @param s `s` value used by the operation.
    ///
    /// @return Returns a reference to the requested state; the reference is tied to the lifetime of its owning object.
    /// @note This function does not throw exceptions.
    f64 &DetailColorPickerAccess::value(ColorPickerState &s) noexcept { return s.value_; }

    /// Performs the alpha operation for `UI` using the supplied arguments.
    ///
    /// @param s `s` value used by the operation.
    ///
    /// @return Returns a reference to the requested state; the reference is tied to the lifetime of its owning object.
    /// @note This function does not throw exceptions.
    f64 &DetailColorPickerAccess::alpha(ColorPickerState &s) noexcept { return s.alpha_; }

    /// Performs the last output operation for `UI` using the supplied arguments.
    ///
    /// @param s `s` value used by the operation.
    ///
    /// @return Returns a reference to the requested state; the reference is tied to the lifetime of its owning object.
    /// @note This function does not throw exceptions.
    Color &DetailColorPickerAccess::last_output(ColorPickerState &s) noexcept { return s.last_output_; }

    /// Performs the active operation for `UI` using the supplied arguments.
    ///
    /// @param s `s` value used by the operation.
    ///
    /// @return Returns a reference to the requested state; the reference is tied to the lifetime of its owning object.
    /// @note This function does not throw exceptions.
    ColorPickerPart &DetailColorPickerAccess::active(ColorPickerState &s) noexcept { return s.active_part_; }

    /// Performs the gesture changed operation for `UI` using the supplied arguments.
    ///
    /// @param s `s` value used by the operation.
    ///
    /// @return Returns a reference to the requested state; the reference is tied to the lifetime of its owning object.
    /// @note This function does not throw exceptions.
    bool &DetailColorPickerAccess::gesture_changed(ColorPickerState &s) noexcept { return s.changed_during_gesture_; }

    /// Performs the color space operation for `UI` using the supplied arguments.
    ///
    /// @param s `s` value used by the operation.
    ///
    /// @return Returns a reference to the requested state; the reference is tied to the lifetime of its owning object.
    /// @note This function does not throw exceptions.
    ColorPickerColorSpace &DetailColorPickerAccess::color_space(ColorPickerState &s) noexcept { return s.color_space_; }

    /// Performs the color space dropdown operation for `UI` using the supplied arguments.
    ///
    /// @param s `s` value used by the operation.
    ///
    /// @return Returns a reference to the requested state; the reference is tied to the lifetime of its owning object.
    /// @note This function does not throw exceptions.
    DropdownState &DetailColorPickerAccess::color_space_dropdown(ColorPickerState &s) noexcept { return s.color_space_dropdown_; }

    /// Performs the component sliders operation for `UI` using the supplied arguments.
    ///
    /// @param s `s` value used by the operation.
    ///
    /// @return Returns a reference to the requested state; the reference is tied to the lifetime of its owning object.
    /// @note This function does not throw exceptions.
    array<SliderState, 3> &DetailColorPickerAccess::component_sliders(ColorPickerState &s) noexcept { return s.component_sliders_; }

    /// Performs the component cache operation for `UI` using the supplied arguments.
    ///
    /// @param s `s` value used by the operation.
    ///
    /// @return Returns a reference to the requested state; the reference is tied to the lifetime of its owning object.
    /// @note This function does not throw exceptions.
    array<f64, 3> &DetailColorPickerAccess::component_cache(ColorPickerState &s) noexcept { return s.component_cache_; }

    /// Performs the component cache source operation for `UI` using the supplied arguments.
    ///
    /// @param s `s` value used by the operation.
    ///
    /// @return Returns a reference to the requested state; the reference is tied to the lifetime of its owning object.
    /// @note This function does not throw exceptions.
    Color &DetailColorPickerAccess::component_cache_source(ColorPickerState &s) noexcept { return s.component_cache_source_; }

    /// Performs the component cache space operation for `UI` using the supplied arguments.
    ///
    /// @param s `s` value used by the operation.
    ///
    /// @return Returns a reference to the requested state; the reference is tied to the lifetime of its owning object.
    /// @note This function does not throw exceptions.
    ColorPickerColorSpace &DetailColorPickerAccess::component_cache_space(ColorPickerState &s) noexcept { return s.component_cache_space_; }
    namespace {

        constexpr f64 hsv_epsilon = 1.0e-8;

        CursorIcon drag_cursor(bool enabled, bool active) noexcept {
            return !enabled ? CursorIcon::NotAllowed : active ? CursorIcon::Grabbing : CursorIcon::Grab;
        }

        /// The picker's colour in HSV plus alpha, taken before an edit so the edit can tell whether it changed anything.
        struct HsvaSnapshot {
            f64 hue, saturation, brightness, alpha;
        };

        /// One colour picker call: first the interaction (pointer drags, focus, keyboard, the colour-space dropdown and component sliders)
        /// that decides the new colour, then the elements that draw each part. One method per part and per input source.
        class ColorPickerFrame {
          public:
            ColorPickerFrame(Context &ctx, const UString &id, const ElementDecl &decl, const ColorPickerConfig &config, const ColorPickerStyle &style,
                             ColorPickerState &state, const Color &color, const ColorPickerInput &input, bool enabled,
                             const ColorPickerComposition &composition)
                : ctx_(ctx), id_(id), decl_(decl), config_(config), style_(style), state_(state), color_(color), input_(input), enabled_(enabled),
                  composition_(composition), initialized_(DetailColorPickerAccess::initialized(state)), hue_(DetailColorPickerAccess::hue(state)),
                  saturation_(DetailColorPickerAccess::saturation(state)), brightness_(DetailColorPickerAccess::value(state)),
                  alpha_(DetailColorPickerAccess::alpha(state)), last_output_(DetailColorPickerAccess::last_output(state)),
                  active_(DetailColorPickerAccess::active(state)), gesture_changed_(DetailColorPickerAccess::gesture_changed(state)),
                  color_space_(DetailColorPickerAccess::color_space(state)),
                  color_space_dropdown_(DetailColorPickerAccess::color_space_dropdown(state)),
                  sv_id_(color_picker_part_id(id.as_ustr(), ColorPickerVisualPart::SaturationValue)),
                  hue_id_(color_picker_part_id(id.as_ustr(), ColorPickerVisualPart::Hue)),
                  alpha_id_(color_picker_part_id(id.as_ustr(), ColorPickerVisualPart::Alpha)),
                  color_space_id_(color_picker_part_id(id.as_ustr(), ColorPickerVisualPart::Dropdown)) {}

            [[nodiscard]] ColorPickerResult run() {
                adopt_requested_color_space();
                adopt_external_color();
                compute_visibility();
                result_.color_space = color_space_;
                result_.hovered = (sv_enabled_ && ctx_.hovered(sv_id_)) || (hue_enabled_ && ctx_.hovered(hue_id_)) ||
                                  (alpha_enabled_ && ctx_.hovered(alpha_id_)) || (dropdown_enabled_ && ctx_.hovered(color_space_id_));
                interact();

                result_.color = Detail::picker_hsv_to_srgb(hue_, saturation_, brightness_, alpha_);
                last_output_ = result_.color;
                result_.value = Detail::color_picker_value(result_.color, color_space_);
                result_.color_space = color_space_;
                result_.active_part = active_;
                result_.focused_part = picker_enabled_ ? focused_part() : ColorPickerPart::None;
                if (root_visible_) render();
                result_.color_space = color_space_;
                result_.value = Detail::color_picker_value(result_.color, color_space_);
                return result_;
            }

          private:
            // ---- state sync ----

            void adopt_requested_color_space() {
                if (input_.requested_color_space.has_value() && *input_.requested_color_space < ColorPickerColorSpace::Count) {
                    color_space_ = *input_.requested_color_space;
                }
            }

            /// Takes the colour the caller passed in as the picker's HSV, keeping the old hue where the colour has none (grey or black).
            void adopt_external_color() {
                if (initialized_ && color_ == last_output_) return;
                const Detail::SrgbHsv external = Detail::srgb_to_picker_hsv(color_);
                if (!initialized_ || (external.s > hsv_epsilon && external.v > hsv_epsilon)) hue_ = external.h;
                saturation_ = external.s;
                brightness_ = external.v;
                alpha_ = std::isfinite(color_.a) ? std::clamp(color_.a, 0.0, 1.0) : 1.0;
                initialized_ = true;
                last_output_ = color_;
            }

            void compute_visibility() {
                root_visible_ = composition_.root.visible;
                picker_enabled_ = enabled_ && root_visible_ && composition_.root.enabled;
                show_sv_ = composition_.saturation_value.visible;
                show_dropdown_ = config_.show_color_space_dropdown && composition_.dropdown.visible;
                show_hue_ = composition_.hue.visible && !show_dropdown_;
                show_alpha_ = config_.show_alpha && composition_.alpha.visible;
                show_preview_ = config_.show_preview && composition_.preview.visible;
                sv_enabled_ = picker_enabled_ && show_sv_ && composition_.saturation_value.enabled;
                hue_enabled_ = picker_enabled_ && show_hue_ && composition_.hue.enabled;
                alpha_enabled_ = picker_enabled_ && show_alpha_ && composition_.alpha.enabled;
                dropdown_enabled_ = picker_enabled_ && show_dropdown_ && composition_.dropdown.enabled;
            }

            [[nodiscard]] const UString &id_for_part(ColorPickerPart part) const {
                if (part == ColorPickerPart::SaturationValue) return sv_id_;
                if (part == ColorPickerPart::Hue) return hue_id_;
                return alpha_id_;
            }

            [[nodiscard]] bool part_is_enabled(ColorPickerPart part) const noexcept {
                return part == ColorPickerPart::SaturationValue ? sv_enabled_
                       : part == ColorPickerPart::Hue           ? hue_enabled_
                       : part == ColorPickerPart::Alpha         ? alpha_enabled_
                                                                : false;
            }

            [[nodiscard]] ColorPickerPart focused_part() const {
                return Detail::focused_picker_part(ctx_, id_.as_ustr(), sv_enabled_, hue_enabled_, alpha_enabled_);
            }

            [[nodiscard]] HsvaSnapshot snapshot() const noexcept { return {hue_, saturation_, brightness_, alpha_}; }

            /// Whether the component `part` edits differs from `before`.
            [[nodiscard]] bool component_changed(ColorPickerPart part, const HsvaSnapshot &before) const noexcept {
                return part == ColorPickerPart::SaturationValue ? saturation_ != before.saturation || brightness_ != before.brightness
                       : part == ColorPickerPart::Hue           ? hue_ != before.hue
                                                                : alpha_ != before.alpha;
            }

            void end_gesture() noexcept {
                active_ = ColorPickerPart::None;
                gesture_changed_ = false;
            }

            void clear_part_focus() {
                ctx_.clear_focus(sv_id_);
                ctx_.clear_focus(hue_id_);
                ctx_.clear_focus(alpha_id_);
            }

            // ---- interaction ----

            /// A part that is not available gives up focus and any drag it held.
            void cancel_unavailable_part(ColorPickerPart part, const UString &part_id, bool available) {
                if (available) return;
                ctx_.clear_focus(part_id);
                if (active_ == part) {
                    ctx_.release_pointer(part_id);
                    end_gesture();
                    result_.cancelled = enabled_;
                }
            }

            void interact() {
                cancel_unavailable_part(ColorPickerPart::SaturationValue, sv_id_, sv_enabled_);
                cancel_unavailable_part(ColorPickerPart::Hue, hue_id_, hue_enabled_);
                cancel_unavailable_part(ColorPickerPart::Alpha, alpha_id_, alpha_enabled_);

                if (!picker_enabled_ || id_.empty()) {
                    if (active_ != ColorPickerPart::None) ctx_.release_pointer(id_for_part(active_));
                    clear_part_focus();
                    end_gesture();
                    return;
                }
                if (input_.request_blur) clear_part_focus();
                if (input_.request_focus.has_value() && part_is_enabled(*input_.request_focus)) ctx_.focus(id_for_part(*input_.request_focus));

                (void)(try_begin_gesture(ColorPickerPart::SaturationValue, sv_id_, sv_enabled_) ||
                       try_begin_gesture(ColorPickerPart::Hue, hue_id_, hue_enabled_) ||
                       try_begin_gesture(ColorPickerPart::Alpha, alpha_id_, alpha_enabled_));
                if (active_ != ColorPickerPart::None) continue_gesture();
                apply_keyboard();
            }

            [[nodiscard]] bool try_begin_gesture(ColorPickerPart part, const UString &part_id, bool part_enabled) {
                if (!part_enabled || !ctx_.clicked(part_id) || !ctx_.element_bounds(part_id).has_value() || !ctx_.try_capture_pointer(part_id)) return false;
                ctx_.focus(part_id);
                active_ = part;
                gesture_changed_ = false;
                return true;
            }

            /// Moves the dragged component to where the pointer is inside `bounds`.
            void drag_component(const ElementBounds &bounds) {
                const f64 x = bounds.size.x > 0.0f ? std::clamp(static_cast<f64>((ctx_.pointer_position().x - bounds.position.x) / bounds.size.x), 0.0, 1.0) : 0.0;
                const f64 y = bounds.size.y > 0.0f ? std::clamp(static_cast<f64>((ctx_.pointer_position().y - bounds.position.y) / bounds.size.y), 0.0, 1.0) : 0.0;
                const HsvaSnapshot before = snapshot();
                if (active_ == ColorPickerPart::SaturationValue) {
                    saturation_ = x;
                    brightness_ = 1.0 - y;
                } else if (active_ == ColorPickerPart::Hue) {
                    hue_ = std::min(x * 360.0, std::nextafter(360.0, 0.0));
                } else {
                    alpha_ = x;
                }
                if (component_changed(active_, before)) {
                    result_.changed = true;
                    gesture_changed_ = true;
                }
            }

            void continue_gesture() {
                const UString &active_id = id_for_part(active_);
                if (!ctx_.has_pointer_capture(active_id)) {
                    end_gesture();
                } else if (ctx_.pointer_cancelled_this_frame()) {
                    result_.cancelled = true;
                    ctx_.release_pointer(active_id);
                    end_gesture();
                } else if (const optional<ElementBounds> bounds = ctx_.element_bounds(active_id); bounds.has_value()) {
                    drag_component(*bounds);
                }
                if (active_ != ColorPickerPart::None &&
                    (ctx_.pointer_released_this_frame() || (!ctx_.pointer_is_down() && !ctx_.pointer_pressed_this_frame()))) {
                    result_.committed = gesture_changed_;
                    ctx_.release_pointer(id_for_part(active_));
                    end_gesture();
                }
            }

            void nudge_saturation_value(ColorPickerKey key, f64 step, f64 page) {
                switch (key) {
                    case ColorPickerKey::Left: saturation_ -= step; break;
                    case ColorPickerKey::Right: saturation_ += step; break;
                    case ColorPickerKey::Up: brightness_ += step; break;
                    case ColorPickerKey::Down: brightness_ -= step; break;
                    case ColorPickerKey::PageDecrement: brightness_ -= page; break;
                    case ColorPickerKey::PageIncrement: brightness_ += page; break;
                    case ColorPickerKey::Minimum: saturation_ = 0.0; brightness_ = 0.0; break;
                    case ColorPickerKey::Maximum: saturation_ = 1.0; brightness_ = 1.0; break;
                }
                saturation_ = std::clamp(saturation_, 0.0, 1.0);
                brightness_ = std::clamp(brightness_, 0.0, 1.0);
            }

            void nudge_hue(ColorPickerKey key, f64 step, f64 page) {
                const f64 degree_step = step * 360.0;
                const f64 degree_page = page * 360.0;
                switch (key) {
                    case ColorPickerKey::Left:
                    case ColorPickerKey::Down: hue_ -= degree_step; break;
                    case ColorPickerKey::Right:
                    case ColorPickerKey::Up: hue_ += degree_step; break;
                    case ColorPickerKey::PageDecrement: hue_ -= degree_page; break;
                    case ColorPickerKey::PageIncrement: hue_ += degree_page; break;
                    case ColorPickerKey::Minimum: hue_ = 0.0; break;
                    case ColorPickerKey::Maximum: hue_ = std::nextafter(360.0, 0.0); break;
                }
                hue_ = std::fmod(hue_, 360.0);
                if (hue_ < 0.0) hue_ += 360.0;
            }

            void nudge_alpha(ColorPickerKey key, f64 step, f64 page) {
                switch (key) {
                    case ColorPickerKey::Left:
                    case ColorPickerKey::Down: alpha_ -= step; break;
                    case ColorPickerKey::Right:
                    case ColorPickerKey::Up: alpha_ += step; break;
                    case ColorPickerKey::PageDecrement: alpha_ -= page; break;
                    case ColorPickerKey::PageIncrement: alpha_ += page; break;
                    case ColorPickerKey::Minimum: alpha_ = 0.0; break;
                    case ColorPickerKey::Maximum: alpha_ = 1.0; break;
                }
                alpha_ = std::clamp(alpha_, 0.0, 1.0);
            }

            /// Focus follows the pointer: a press outside the picker blurs it; arrow keys then edit the focused component.
            void apply_keyboard() {
                ColorPickerPart focused = focused_part();
                if (ctx_.pointer_pressed_this_frame() && !result_.hovered && active_ == ColorPickerPart::None) {
                    if (focused != ColorPickerPart::None) ctx_.clear_focus(id_for_part(focused));
                    focused = ColorPickerPart::None;
                }
                if (focused == ColorPickerPart::None || active_ != ColorPickerPart::None) return;
                const f64 step = std::isfinite(config_.keyboard_step) && config_.keyboard_step > 0.0 ? config_.keyboard_step : 0.01;
                const f64 page = std::isfinite(config_.page_step) && config_.page_step > 0.0 ? config_.page_step : 0.1;
                for (ColorPickerKey key : input_.keys) {
                    const HsvaSnapshot before = snapshot();
                    if (focused == ColorPickerPart::SaturationValue) nudge_saturation_value(key, step, page);
                    else if (focused == ColorPickerPart::Hue) nudge_hue(key, step, page);
                    else nudge_alpha(key, step, page);
                    if (component_changed(focused, before)) {
                        result_.changed = true;
                        result_.committed = true;
                    }
                }
            }

            // ---- rendering helpers ----

            [[nodiscard]] ColorPickerPartContext make_context(ColorPickerVisualPart part, const UString &part_id, const PartVisualState &visual,
                                                              glm::vec2 normalized = glm::vec2{0.0f},
                                                              ColorPickerVisualPart target = ColorPickerVisualPart::Root) const {
                return ColorPickerPartContext{
                    .part = part,
                    .target = target == ColorPickerVisualPart::Root ? part : target,
                    .visual = visual,
                    .id = part_id,
                    .color = result_.color,
                    .color_space = color_space_,
                    .hue = hue_,
                    .saturation = saturation_,
                    .value = brightness_,
                    .alpha = alpha_,
                    .normalized_position = normalized,
                    .bounds = ctx_.element_bounds(part_id),
                };
            }

            [[nodiscard]] f64 part_opacity(bool part_enabled) const noexcept { return part_enabled ? 1.0 : style_.disabled_opacity; }

            /// The small floating marker over a plane or bar (the cursor), pinned to the part's top-left or left-centre.
            [[nodiscard]] static FloatingConfig marker_floating(FloatingAttachPoint parent_point, glm::vec2 offset) {
                return FloatingConfig{
                    .attach_to = FloatingAttachTo::Parent,
                    .element_attach_point = FloatingAttachPoint::CenterCenter,
                    .parent_attach_point = parent_point,
                    .offset = offset,
                    .capture_pointer = false,
                    .clip_to = FloatingClipTo::AttachedParent,
                };
            }

            [[nodiscard]] ElementScope begin_root() {
                ElementDecl root = decl_;
                root.direction = LayoutDirection::TopToBottom;
                root.child_gap = style_.gap;
                style_part_decl(root, composition_.root, root_context_.visual, root_context_);
                root.id = id_;
                return ctx_.element(root);
            }

            void render_label(ColorPickerVisualPart target, bool target_enabled) {
                if (!composition_.label.visible) return;
                const UString label_id = color_picker_part_id(id_.as_ustr(), ColorPickerVisualPart::Label, target);
                const PartVisualState visual{.enabled = picker_enabled_ && composition_.label.enabled && target_enabled};
                render_part(ctx_, composition_.label, ElementDecl{.sizing = {SizingAxis::fit(), SizingAxis::fit()}},
                            make_context(ColorPickerVisualPart::Label, label_id, visual, glm::vec2{0.0f}, target));
            }

            // ---- colour-space dropdown ----

            void render_color_space_dropdown() {
                render_label(ColorPickerVisualPart::Dropdown, dropdown_enabled_);
                constexpr usize color_space_count = static_cast<usize>(ColorPickerColorSpace::Count);
                array<DropdownOption, color_space_count> options;
                for (usize i = 0; i < color_space_count; ++i) {
                    const ColorPickerColorSpace option_space = static_cast<ColorPickerColorSpace>(i);
                    options[i].build = [option_space, this](Context &option_ctx) {
                        Detail::render_color_space_label(option_ctx, option_space, style_.color_space_text);
                    };
                }

                // The dropdown's trigger carries the picker's dropdown slot, with the picker's context handed to its callbacks.
                DropdownComposition dropdown_composition;
                dropdown_composition.trigger.enabled = composition_.dropdown.enabled;
                dropdown_composition.trigger.render_default = composition_.dropdown.render_default;
                dropdown_composition.trigger.visual = composition_.dropdown.visual;
                dropdown_composition.trigger.alter_decl = [this](ElementDecl &dropdown_decl, const DropdownPartContext &dropdown_context) {
                    if (!composition_.dropdown.alter_decl) return;
                    composition_.dropdown.alter_decl(dropdown_decl, make_context(ColorPickerVisualPart::Dropdown, color_space_id_, dropdown_context.visual));
                };
                dropdown_composition.trigger.build = [this](Context &dropdown_ctx, const DropdownPartContext &dropdown_context) {
                    if (!composition_.dropdown.build) return;
                    composition_.dropdown.build(dropdown_ctx, make_context(ColorPickerVisualPart::Dropdown, color_space_id_, dropdown_context.visual));
                };

                const DropdownResult dropdown_result = dropdown(
                    ctx_, color_space_id_,
                    ElementDecl{
                        .sizing = {SizingAxis::fixed(style_.plane_size.x), SizingAxis::fixed(style_.color_space_dropdown_height)},
                        .padding = Padding::symmetric(10, 4),
                        .child_alignment = {AlignX::Left, AlignY::Center},
                    },
                    style_.color_space_dropdown, color_space_dropdown_, input_.delta_seconds, static_cast<usize>(color_space_), options,
                    dropdown_enabled_, dropdown_composition);
                if (dropdown_result.changed && dropdown_result.selected_index < color_space_count) {
                    color_space_ = static_cast<ColorPickerColorSpace>(dropdown_result.selected_index);
                    result_.color_space = color_space_;
                    result_.value = Detail::color_picker_value(result_.color, color_space_);
                    result_.color_space_changed = true;
                    result_.changed = true;
                    result_.committed = true;
                }
            }

            // ---- saturation/value plane ----

            void render_saturation_value() {
                render_label(ColorPickerVisualPart::SaturationValue, sv_enabled_);
                const PartVisualState visual{
                    .enabled = sv_enabled_,
                    .hovered = sv_enabled_ && ctx_.hovered(sv_id_),
                    .pressed = sv_enabled_ && ctx_.pointer_down(sv_id_),
                    .active = active_ == ColorPickerPart::SaturationValue,
                    .focused = result_.focused_part == ColorPickerPart::SaturationValue,
                };
                const ColorPickerPartContext context = make_context(ColorPickerVisualPart::SaturationValue, sv_id_, visual,
                                                                    glm::vec2{static_cast<f32>(saturation_), static_cast<f32>(1.0 - brightness_)});
                ElementDecl plane{
                    .sizing = {SizingAxis::fixed(style_.plane_size.x), SizingAxis::fixed(style_.plane_size.y)},
                    .direction = LayoutDirection::TopToBottom,
                    .border = visual.focused ? style_.focused_border : style_.border,
                };
                style_part_decl(plane, composition_.saturation_value, visual, context);
                if (plane.cursor == CursorIcon::Auto) plane.cursor = drag_cursor(sv_enabled_, visual.active);
                plane.id = sv_id_;
                auto plane_scope = ctx_.element(plane);
                (void)plane_scope;

                if (composition_.saturation_value.render_default) {
                    auto gradient = ctx_.custom_element(
                        ElementDecl{.sizing = {SizingAxis::fixed(style_.plane_size.x), SizingAxis::fixed(style_.plane_size.y)}},
                        Detail::sv_plane_shader(hue_, part_opacity(sv_enabled_), plane.corner_radius));
                    (void)gradient;
                }
                if (composition_.saturation_value.build) composition_.saturation_value.build(ctx_, context);
                render_saturation_value_marker(visual.active, context.normalized_position);
            }

            void render_saturation_value_marker(bool plane_active, glm::vec2 normalized) {
                const auto &slot = composition_.saturation_value_marker;
                if (!slot.visible) return;
                const UString marker_id = color_picker_part_id(id_.as_ustr(), ColorPickerVisualPart::SaturationValueMarker);
                const bool marker_enabled = picker_enabled_ && slot.enabled;
                const PartVisualState visual{.enabled = marker_enabled, .active = plane_active};
                const f32 cursor = std::max(style_.plane_cursor_size, 2.0f);
                render_part(ctx_, slot,
                            ElementDecl{
                                .sizing = {SizingAxis::fixed(cursor), SizingAxis::fixed(cursor)},
                                .background_color = Color{0.0, 0.0, 0.0, 0.0},
                                .corner_radius = CornerRadius::all(cursor * 0.5f),
                                .border = BorderStyle{.color = Detail::with_opacity(style_.cursor_color, part_opacity(marker_enabled)),
                                                      .width = BorderWidth::all(2)},
                                .floating = marker_floating(FloatingAttachPoint::LeftTop,
                                                            {static_cast<f32>(saturation_) * style_.plane_size.x,
                                                             static_cast<f32>(1.0 - brightness_) * style_.plane_size.y}),
                            },
                            make_context(ColorPickerVisualPart::SaturationValueMarker, marker_id, visual, normalized));
            }

            // ---- hue and alpha bars ----

            void render_bar(ColorPickerVisualPart part, ColorPickerVisualPart marker_part, const UString &part_id,
                            const PartSlot<ColorPickerPartContext> &part_slot, const PartSlot<ColorPickerPartContext> &marker_slot,
                            bool part_visible, bool part_enabled, ColorPickerPart interaction_part, f64 normalized, bool alpha_bar) {
                if (!part_visible) return;
                render_label(part, part_enabled);
                const PartVisualState visual{
                    .enabled = part_enabled,
                    .hovered = part_enabled && ctx_.hovered(part_id),
                    .pressed = part_enabled && ctx_.pointer_down(part_id),
                    .active = active_ == interaction_part,
                    .focused = result_.focused_part == interaction_part,
                };
                const glm::vec2 marker_position{static_cast<f32>(normalized), 0.5f};
                const ColorPickerPartContext context = make_context(part, part_id, visual, marker_position);
                ElementDecl bar{
                    .sizing = {SizingAxis::fixed(style_.plane_size.x), SizingAxis::fixed(style_.bar_height)},
                    .direction = LayoutDirection::LeftToRight,
                    .border = visual.focused ? style_.focused_border : style_.border,
                };
                style_part_decl(bar, part_slot, visual, context);
                if (bar.cursor == CursorIcon::Auto) bar.cursor = drag_cursor(part_enabled, visual.active);
                bar.id = part_id;
                auto bar_scope = ctx_.element(bar);
                (void)bar_scope;

                if (part_slot.render_default) {
                    const f64 opacity = part_opacity(part_enabled);
                    const CustomShaderRef shader =
                        alpha_bar ? Detail::alpha_bar_shader(Detail::picker_hsv_to_srgb(hue_, saturation_, brightness_), opacity, style_.checker_light,
                                                             style_.checker_dark, style_.checker_cell_size, bar.corner_radius)
                                  : Detail::hue_bar_shader(opacity, bar.corner_radius);
                    auto gradient = ctx_.custom_element(
                        ElementDecl{.sizing = {SizingAxis::fixed(style_.plane_size.x), SizingAxis::fixed(style_.bar_height)}}, shader);
                    (void)gradient;
                }
                if (part_slot.build) part_slot.build(ctx_, context);

                if (!marker_slot.visible) return;
                const UString marker_id = color_picker_part_id(id_.as_ustr(), marker_part);
                const bool marker_enabled = picker_enabled_ && marker_slot.enabled;
                const PartVisualState marker_visual{.enabled = marker_enabled, .active = visual.active};
                render_part(ctx_, marker_slot,
                            ElementDecl{
                                .sizing = {SizingAxis::fixed(style_.bar_cursor_width), SizingAxis::fixed(style_.bar_height + 4.0f)},
                                .background_color = Color{0.0, 0.0, 0.0, 0.0},
                                .border = BorderStyle{.color = Detail::with_opacity(style_.cursor_color, part_opacity(marker_enabled)),
                                                      .width = BorderWidth::all(1)},
                                .floating = marker_floating(FloatingAttachPoint::LeftCenter, {static_cast<f32>(normalized) * style_.plane_size.x, 0.0f}),
                            },
                            make_context(marker_part, marker_id, marker_visual, marker_position));
            }

            // ---- per-component sliders (shown with the dropdown) ----

            /// Re-derives the component values the sliders show when the colour or colour space changed since they were last computed.
            void refresh_component_cache(array<f64, 3> &component_values) {
                Color &cache_source = DetailColorPickerAccess::component_cache_source(state_);
                ColorPickerColorSpace &cache_space = DetailColorPickerAccess::component_cache_space(state_);
                const bool cache_stale = cache_space != color_space_ || cache_source.r != result_.color.r || cache_source.g != result_.color.g ||
                                         cache_source.b != result_.color.b;
                if (!cache_stale) return;
                const array<f64, 4> derived = color_picker_component_values(result_.value);
                component_values = {derived[0], derived[1], derived[2]};
                cache_space = color_space_;
                cache_source = result_.color;
            }

            [[nodiscard]] SliderComposition component_slider_composition(usize i, const ColorPickerComponent &component, const array<f64, 3> &component_values) {
                SliderComposition bar_composition{};
                bar_composition.fill.visible = false;
                bar_composition.track.render_default = false;
                bar_composition.track.alter_decl = [this](ElementDecl &track_decl, const SliderPartContext &) {
                    track_decl.sizing.height = SizingAxis::fixed(style_.bar_height);
                    track_decl.border = style_.border;
                };
                bar_composition.track.build = [this, i, &component, &component_values](Context &bar_ctx, const SliderPartContext &) {
                    auto gradient = bar_ctx.custom_element(
                        ElementDecl{.sizing = {SizingAxis::grow(), SizingAxis::grow()}},
                        Detail::component_bar_shader(color_space_, i, component, component_values, picker_enabled_ ? 1.0 : style_.disabled_opacity, CornerRadius{}));
                    (void)gradient;
                };
                bar_composition.thumb.alter_decl = [this](ElementDecl &thumb_decl, const SliderPartContext &) {
                    thumb_decl.sizing = {SizingAxis::fixed(style_.bar_cursor_width), SizingAxis::fixed(style_.bar_height + 4.0f)};
                    thumb_decl.background_color = style_.cursor_color;
                    thumb_decl.corner_radius = CornerRadius::all(1.0f);
                    thumb_decl.border = BorderStyle{.color = style_.cursor_shadow, .width = BorderWidth::all(1)};
                };
                return bar_composition;
            }

            /// Applies an edited component value to the picker's HSV, keeping the hue when the edit leaves it undefined.
            void apply_component_edit(const array<f64, 3> &component_values, bool slider_committed) {
                const Color edited = Detail::color_from_components(color_space_, component_values[0], component_values[1], component_values[2], alpha_);
                const Detail::SrgbHsv edited_hsv = Detail::srgb_to_picker_hsv(edited);
                if (edited_hsv.s > hsv_epsilon && edited_hsv.v > hsv_epsilon) hue_ = edited_hsv.h;
                saturation_ = edited_hsv.s;
                brightness_ = edited_hsv.v;
                result_.color = Detail::picker_hsv_to_srgb(hue_, saturation_, brightness_, alpha_);
                last_output_ = result_.color;
                result_.value = Detail::color_picker_value(result_.color, color_space_);
                result_.changed = true;
                result_.committed = result_.committed || slider_committed;
                DetailColorPickerAccess::component_cache_source(state_) = result_.color;
            }

            void render_component_row(usize i, const ColorPickerComponent &component, array<SliderState, 3> &component_states, array<f64, 3> &component_values) {
                const UString slider_id{id_.cpp_string() + "#component:" + std::to_string(i)};
                auto row = ctx_.element(ElementDecl{
                    .sizing = {SizingAxis::fixed(style_.plane_size.x), SizingAxis::fit()},
                    .child_gap = 6,
                    .child_alignment = {AlignX::Left, AlignY::Center},
                });
                (void)row;
                {
                    auto label_box = ctx_.element(ElementDecl{.sizing = {SizingAxis::fixed(style_.component_label_width), SizingAxis::fit()}});
                    (void)label_box;
                    const ustr label_text{string_view{component.label}};
                    ctx_.text(label_text, style_.color_space_text);
                }

                const SliderComposition bar_composition = component_slider_composition(i, component, component_values);
                const SliderResult slider_result = slider(
                    ctx_, ElementDecl{.sizing = {SizingAxis::grow(), SizingAxis::fixed(style_.bar_height)}, .id = slider_id},
                    SliderConfig{
                        .min = component.minimum,
                        .max = component.maximum,
                        .step = std::nullopt,
                        .keyboard_step = (component.maximum - component.minimum) * 0.01,
                    },
                    style_.component_slider, component_states[i], component_values[i], SliderInput{}, picker_enabled_, bar_composition);
                if (slider_result.hovered || slider_result.dragging) result_.hovered = true;
                if (slider_result.changed) {
                    component_values[i] = slider_result.value;
                    apply_component_edit(component_values, slider_result.committed);
                }
            }

            void render_component_sliders() {
                const span<const ColorPickerComponent> components = color_picker_components(color_space_);
                array<SliderState, 3> &component_states = DetailColorPickerAccess::component_sliders(state_);
                array<f64, 3> &component_values = DetailColorPickerAccess::component_cache(state_);
                refresh_component_cache(component_values);
                for (usize i = 0; i < components.size(); ++i) render_component_row(i, components[i], component_states, component_values);
            }

            // ---- preview and tooltip ----

            void render_preview() {
                render_label(ColorPickerVisualPart::Preview, picker_enabled_ && composition_.preview.enabled);
                const UString preview_id = color_picker_part_id(id_.as_ustr(), ColorPickerVisualPart::Preview);
                const bool preview_enabled = picker_enabled_ && composition_.preview.enabled;
                const PartVisualState visual{.enabled = preview_enabled};
                const ColorPickerPartContext context = make_context(ColorPickerVisualPart::Preview, preview_id, visual);
                ElementDecl preview{
                    .sizing = {SizingAxis::fixed(style_.plane_size.x), SizingAxis::fixed(style_.preview_height)},
                    .border = style_.border,
                };
                style_part_decl(preview, composition_.preview, visual, context);
                preview.id = preview_id;
                auto scope = ctx_.element(preview);
                (void)scope;
                if (composition_.preview.render_default) {
                    auto swatch = ctx_.custom_element(
                        ElementDecl{.sizing = {SizingAxis::fixed(style_.plane_size.x), SizingAxis::fixed(style_.preview_height)}},
                        Detail::preview_shader(result_.color, part_opacity(preview_enabled), style_.checker_light, style_.checker_dark,
                                               style_.checker_cell_size, preview.corner_radius));
                    (void)swatch;
                }
                if (composition_.preview.build) composition_.preview.build(ctx_, context);
            }

            /// The part the tooltip describes: the one being dragged, else the one under the pointer, else the focused one.
            [[nodiscard]] ColorPickerVisualPart tooltip_target() const {
                if (active_ == ColorPickerPart::SaturationValue) return ColorPickerVisualPart::SaturationValue;
                if (active_ == ColorPickerPart::Hue) return ColorPickerVisualPart::Hue;
                if (active_ == ColorPickerPart::Alpha) return ColorPickerVisualPart::Alpha;
                if (sv_enabled_ && ctx_.hovered(sv_id_)) return ColorPickerVisualPart::SaturationValue;
                if (hue_enabled_ && ctx_.hovered(hue_id_)) return ColorPickerVisualPart::Hue;
                if (alpha_enabled_ && ctx_.hovered(alpha_id_)) return ColorPickerVisualPart::Alpha;
                if (dropdown_enabled_ && ctx_.hovered(color_space_id_)) return ColorPickerVisualPart::Dropdown;
                if (result_.focused_part == ColorPickerPart::SaturationValue) return ColorPickerVisualPart::SaturationValue;
                if (result_.focused_part == ColorPickerPart::Hue) return ColorPickerVisualPart::Hue;
                if (result_.focused_part == ColorPickerPart::Alpha) return ColorPickerVisualPart::Alpha;
                return ColorPickerVisualPart::Root;
            }

            void render_tooltip() {
                const ColorPickerVisualPart target = tooltip_target();
                if (target == ColorPickerVisualPart::Root || !composition_.tooltip.visible || !composition_.tooltip.build) return;
                const UString tooltip_id = color_picker_part_id(id_.as_ustr(), ColorPickerVisualPart::Tooltip);
                const UString target_id = color_picker_part_id(id_.as_ustr(), target);
                const PartVisualState visual{
                    .enabled = picker_enabled_ && composition_.tooltip.enabled,
                    .hovered = result_.hovered,
                    .active = active_ != ColorPickerPart::None,
                    .focused = result_.focused_part != ColorPickerPart::None,
                };
                render_part(ctx_, composition_.tooltip,
                            ElementDecl{
                                .sizing = {SizingAxis::fit(), SizingAxis::fit()},
                                .floating = FloatingConfig{
                                    .attach_to = FloatingAttachTo::ElementWithId,
                                    .parent_id = target_id,
                                    .element_attach_point = FloatingAttachPoint::LeftBottom,
                                    .parent_attach_point = FloatingAttachPoint::LeftTop,
                                    .offset = {0.0f, -4.0f},
                                    .z_index = 100,
                                    .capture_pointer = false,
                                },
                            },
                            make_context(ColorPickerVisualPart::Tooltip, tooltip_id, visual, glm::vec2{0.0f}, target));
            }

            void render() {
                root_context_ = make_context(ColorPickerVisualPart::Root, id_,
                                             PartVisualState{
                                                 .enabled = picker_enabled_,
                                                 .hovered = result_.hovered,
                                                 .active = active_ != ColorPickerPart::None,
                                                 .focused = result_.focused_part != ColorPickerPart::None,
                                             });
                auto root_scope = begin_root();
                (void)root_scope;

                if (show_dropdown_) render_color_space_dropdown();
                else color_space_dropdown_.open = false;
                if (show_sv_) render_saturation_value();
                if (show_dropdown_) render_component_sliders();
                render_bar(ColorPickerVisualPart::Hue, ColorPickerVisualPart::HueMarker, hue_id_, composition_.hue, composition_.hue_marker, show_hue_,
                           hue_enabled_, ColorPickerPart::Hue, hue_ / 360.0, false);
                render_bar(ColorPickerVisualPart::Alpha, ColorPickerVisualPart::AlphaMarker, alpha_id_, composition_.alpha, composition_.alpha_marker,
                           show_alpha_, alpha_enabled_, ColorPickerPart::Alpha, alpha_, true);
                if (show_preview_) render_preview();
                render_tooltip();
                if (composition_.root.build) {
                    root_context_.color_space = color_space_;
                    composition_.root.build(ctx_, root_context_);
                }
            }

            Context &ctx_;
            const UString &id_;
            const ElementDecl &decl_;
            const ColorPickerConfig &config_;
            const ColorPickerStyle &style_;
            ColorPickerState &state_;
            const Color &color_;
            const ColorPickerInput &input_;
            bool enabled_;
            const ColorPickerComposition &composition_;

            // The picker's persistent state, held by reference.
            bool &initialized_;
            f64 &hue_;
            f64 &saturation_;
            f64 &brightness_;
            f64 &alpha_;
            Color &last_output_;
            ColorPickerPart &active_;
            bool &gesture_changed_;
            ColorPickerColorSpace &color_space_;
            DropdownState &color_space_dropdown_;

            UString sv_id_, hue_id_, alpha_id_, color_space_id_;

            ColorPickerResult result_{};
            bool root_visible_ = false;
            bool picker_enabled_ = false;
            bool show_sv_ = false;
            bool show_dropdown_ = false;
            bool show_hue_ = false;
            bool show_alpha_ = false;
            bool show_preview_ = false;
            bool sv_enabled_ = false;
            bool hue_enabled_ = false;
            bool alpha_enabled_ = false;
            bool dropdown_enabled_ = false;
            ColorPickerPartContext root_context_{};
        };

    } // namespace


    /// Performs the color picker operation for `UI` using the supplied arguments.
    ///
    /// @param ctx `ctx` value used by the operation.
    /// @param id Identifier of the target object or resource.
    /// @param decl `decl` value used by the operation.
    /// @param config Configuration values controlling the operation.
    /// @param style `style` value used by the operation.
    /// @param state `state` value used by the operation.
    /// @param color `color` value used by the operation.
    /// @param input `input` value used by the operation.
    /// @param enabled Whether the associated behavior is enabled.
    /// @param composition `composition` value used by the operation.
    ///
    /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
    /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
    ColorPickerResult color_picker(Context &ctx, const UString &id, const ElementDecl &decl, const ColorPickerConfig &config, const ColorPickerStyle &style, ColorPickerState &state, const Color &color, const ColorPickerInput &input, bool enabled, const ColorPickerComposition &composition) {
        return ColorPickerFrame(ctx, id, decl, config, style, state, color, input, enabled, composition).run();
    }

    /// Performs the color picker operation for `UI` using the supplied arguments.
    ///
    /// @param ctx `ctx` value used by the operation.
    /// @param id Identifier of the target object or resource.
    /// @param decl `decl` value used by the operation.
    /// @param config Configuration values controlling the operation.
    /// @param style `style` value used by the operation.
    /// @param state `state` value used by the operation.
    /// @param color `color` value used by the operation.
    /// @param input `input` value used by the operation.
    /// @param enabled Whether the associated behavior is enabled.
    ///
    /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
    /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
    ColorPickerResult color_picker(Context &ctx, const UString &id, const ElementDecl &decl, const ColorPickerConfig &config, const ColorPickerStyle &style, ColorPickerState &state, const Color &color, const ColorPickerInput &input, bool enabled) {
        return color_picker(ctx, id, decl, config, style, state, color, input, enabled, ColorPickerComposition{});
    }

} // namespace SFT::UI

namespace SFT::UI::Detail {

    /// Performs the sRGB to picker hsv operation for `Detail` using the supplied arguments.
    ///
    /// @param color `color` value used by the operation.
    ///
    /// @return Returns the value produced by the operation.
    /// @note This function does not throw exceptions.
    SrgbHsv srgb_to_picker_hsv(const Color &color) noexcept {
        const auto finite_channel = [](f64 channel) noexcept {
            return std::isfinite(channel) ? std::clamp(channel, 0.0, 1.0) : 0.0;
        };
        const f64 r = finite_channel(color.r);
        const f64 g = finite_channel(color.g);
        const f64 b = finite_channel(color.b);
        const f64 maximum = std::max({r, g, b});
        const f64 minimum = std::min({r, g, b});
        const f64 delta = maximum - minimum;
        SrgbHsv result{.s = maximum > 0.0 ? delta / maximum : 0.0, .v = maximum};
        if (delta <= 1.0e-12) {
            return result;
        }
        if (maximum == r) {
            result.h = 60.0 * std::fmod((g - b) / delta, 6.0);
        } else if (maximum == g) {
            result.h = 60.0 * ((b - r) / delta + 2.0);
        } else {
            result.h = 60.0 * ((r - g) / delta + 4.0);
        }
        if (result.h < 0.0)
            result.h += 360.0;
        return result;
    }

    /// Performs the picker hsv to sRGB operation for `Detail` using the supplied arguments.
    ///
    /// @param hue `hue` value used by the operation.
    /// @param saturation `saturation` value used by the operation.
    /// @param value Value consumed by the operation.
    /// @param alpha `alpha` value used by the operation.
    ///
    /// @return Returns the value produced by the operation.
    /// @note This function does not throw exceptions.
    Color picker_hsv_to_srgb(f64 hue, f64 saturation, f64 value, f64 alpha) noexcept {
        hue = std::isfinite(hue) ? std::fmod(hue, 360.0) : 0.0;
        if (hue < 0.0)
            hue += 360.0;
        saturation = std::isfinite(saturation) ? std::clamp(saturation, 0.0, 1.0) : 0.0;
        value = std::isfinite(value) ? std::clamp(value, 0.0, 1.0) : 0.0;
        alpha = std::isfinite(alpha) ? std::clamp(alpha, 0.0, 1.0) : 1.0;
        const f64 chroma = value * saturation;
        const f64 sector = hue / 60.0;
        const f64 x = chroma * (1.0 - std::abs(std::fmod(sector, 2.0) - 1.0));
        f64 r = 0.0;
        f64 g = 0.0;
        f64 b = 0.0;
        if (sector < 1.0) {
            r = chroma;
            g = x;
        } else if (sector < 2.0) {
            r = x;
            g = chroma;
        } else if (sector < 3.0) {
            g = chroma;
            b = x;
        } else if (sector < 4.0) {
            g = x;
            b = chroma;
        } else if (sector < 5.0) {
            r = x;
            b = chroma;
        } else {
            r = chroma;
            b = x;
        }
        const f64 match = value - chroma;
        return Color{r + match, g + match, b + match, alpha};
    }

    /// Returns a copy or derived value with opacity applied.
    ///
    /// @param color `color` value used by the operation.
    /// @param opacity `opacity` value used by the operation.
    ///
    /// @return Returns the value produced by the operation.
    /// @note This function does not throw exceptions.
    Color with_opacity(Color color, f64 opacity) noexcept {
        color.a *= std::clamp(opacity, 0.0, 1.0);
        return color;
    }

    /// Performs the composite opaque operation for `Detail` using the supplied arguments.
    ///
    /// @param foreground `foreground` value used by the operation.
    /// @param background `background` value used by the operation.
    ///
    /// @return Returns the value produced by the operation.
    /// @note This function does not throw exceptions.
    Color composite_opaque(const Color &foreground, const Color &background) noexcept {
        const f64 alpha = std::clamp(foreground.a, 0.0, 1.0);
        return Color{
            foreground.r * alpha + background.r * (1.0 - alpha),
            foreground.g * alpha + background.g * (1.0 - alpha),
            foreground.b * alpha + background.b * (1.0 - alpha),
            1.0,
        };
    }

    /// Packs gradient shader params using the supplied arguments and current state.
    ///
    /// @param vec4_fields `vec4_fields` value used by the operation.
    ///
    /// @return Returns the value produced by the operation.
    /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
    vector<std::byte> pack_gradient_shader_params(initializer_list<glm::vec4> vec4_fields) {
        vector<f32> words;
        words.reserve(vec4_fields.size() * 4);
        for (const glm::vec4 &field : vec4_fields) {
            words.push_back(field.x);
            words.push_back(field.y);
            words.push_back(field.z);
            words.push_back(field.w);
        }
        vector<std::byte> bytes(words.size() * sizeof(f32));
        std::memcpy(bytes.data(), words.data(), bytes.size());
        return bytes;
    }

    /// Performs the corner radius vec4 operation for `Detail` using the supplied arguments.
    ///
    /// @param radius `radius` value used by the operation.
    ///
    /// @return Returns the value produced by the operation.
    /// @note This function does not throw exceptions.
    glm::vec4 corner_radius_vec4(const CornerRadius &radius) noexcept {
        return glm::vec4{radius.top_left, radius.top_right, radius.bottom_left, radius.bottom_right};
    }

    /// Performs the sv plane shader operation for `Detail` using the supplied arguments.
    ///
    /// @param hue `hue` value used by the operation.
    /// @param opacity `opacity` value used by the operation.
    /// @param corner_radius `corner_radius` value used by the operation.
    ///
    /// @return Returns the value produced by the operation.
    /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
    CustomShaderRef sv_plane_shader(f64 hue, f64 opacity, const CornerRadius &corner_radius) {
        return CustomShaderRef{
            .shader_path = "Shaders/ui_color_picker_sv_plane.slang",
            .module_name = "ui_color_picker_sv_plane",
            .push_constants = pack_gradient_shader_params({
                glm::vec4{static_cast<f32>(hue), static_cast<f32>(opacity), 0.0f, 0.0f},
                corner_radius_vec4(corner_radius),
            }),
        };
    }

    /// Performs the hue bar shader operation for `Detail` using the supplied arguments.
    ///
    /// @param opacity `opacity` value used by the operation.
    /// @param corner_radius `corner_radius` value used by the operation.
    ///
    /// @return Returns the value produced by the operation.
    /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
    CustomShaderRef hue_bar_shader(f64 opacity, const CornerRadius &corner_radius) {
        return CustomShaderRef{
            .shader_path = "Shaders/ui_color_picker_hue_bar.slang",
            .module_name = "ui_color_picker_hue_bar",
            .push_constants = pack_gradient_shader_params({
                glm::vec4{static_cast<f32>(opacity), 0.0f, 0.0f, 0.0f},
                corner_radius_vec4(corner_radius),
            }),
        };
    }

    /// Performs the alpha bar shader operation for `Detail` using the supplied arguments.
    ///
    /// @param foreground `foreground` value used by the operation.
    /// @param opacity `opacity` value used by the operation.
    /// @param checker_light `checker_light` value used by the operation.
    /// @param checker_dark `checker_dark` value used by the operation.
    /// @param checker_cell_size Requested or available size for the operation.
    /// @param corner_radius `corner_radius` value used by the operation.
    ///
    /// @return Returns the value produced by the operation.
    /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
    CustomShaderRef alpha_bar_shader(const Color &foreground, f64 opacity, const Color &checker_light, const Color &checker_dark, f32 checker_cell_size, const CornerRadius &corner_radius) {
        return CustomShaderRef{
            .shader_path = "Shaders/ui_color_picker_alpha_bar.slang",
            .module_name = "ui_color_picker_alpha_bar",
            .push_constants = pack_gradient_shader_params({
                glm::vec4{static_cast<f32>(foreground.r), static_cast<f32>(foreground.g), static_cast<f32>(foreground.b), static_cast<f32>(opacity)},
                glm::vec4{static_cast<f32>(checker_light.r), static_cast<f32>(checker_light.g), static_cast<f32>(checker_light.b), static_cast<f32>(checker_light.a)},
                glm::vec4{static_cast<f32>(checker_dark.r), static_cast<f32>(checker_dark.g), static_cast<f32>(checker_dark.b), static_cast<f32>(checker_dark.a)},
                corner_radius_vec4(corner_radius),
                glm::vec4{checker_cell_size, 0.0f, 0.0f, 0.0f},
            }),
        };
    }

    /// Performs the component bar shader operation for `Detail` using the supplied arguments.
    ///
    /// @param color_space `color_space` value used by the operation.
    /// @param component_index Zero-based index of the target element or entry.
    /// @param component Component used or affected by the operation.
    /// @param values `values` value used by the operation.
    /// @param opacity `opacity` value used by the operation.
    /// @param corner_radius `corner_radius` value used by the operation.
    ///
    /// @return Returns the value produced by the operation.
    /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
    CustomShaderRef component_bar_shader(ColorPickerColorSpace color_space, usize component_index, const ColorPickerComponent &component, const array<f64, 3> &values, f64 opacity, const CornerRadius &corner_radius) {
        return CustomShaderRef{
            .shader_path = "Shaders/ui_color_picker_component_bar.slang",
            .module_name = "ui_color_picker_component_bar",
            .push_constants = pack_gradient_shader_params({
                glm::vec4{static_cast<f32>(color_space), static_cast<f32>(component_index), static_cast<f32>(component.minimum), static_cast<f32>(component.maximum)},
                glm::vec4{static_cast<f32>(values[0]), static_cast<f32>(values[1]), static_cast<f32>(values[2]), static_cast<f32>(opacity)},
                corner_radius_vec4(corner_radius),
            }),
        };
    }

    /// Performs the preview shader operation for `Detail` using the supplied arguments.
    ///
    /// @param color `color` value used by the operation.
    /// @param opacity `opacity` value used by the operation.
    /// @param checker_light `checker_light` value used by the operation.
    /// @param checker_dark `checker_dark` value used by the operation.
    /// @param checker_cell_size Requested or available size for the operation.
    /// @param corner_radius `corner_radius` value used by the operation.
    ///
    /// @return Returns the value produced by the operation.
    /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
    CustomShaderRef preview_shader(const Color &color, f64 opacity, const Color &checker_light, const Color &checker_dark, f32 checker_cell_size, const CornerRadius &corner_radius) {
        return CustomShaderRef{
            .shader_path = "Shaders/ui_color_picker_preview.slang",
            .module_name = "ui_color_picker_preview",
            .push_constants = pack_gradient_shader_params({
                glm::vec4{static_cast<f32>(color.r), static_cast<f32>(color.g), static_cast<f32>(color.b), static_cast<f32>(color.a)},
                glm::vec4{static_cast<f32>(opacity), checker_cell_size, 0.0f, 0.0f},
                glm::vec4{static_cast<f32>(checker_light.r), static_cast<f32>(checker_light.g), static_cast<f32>(checker_light.b), static_cast<f32>(checker_light.a)},
                glm::vec4{static_cast<f32>(checker_dark.r), static_cast<f32>(checker_dark.g), static_cast<f32>(checker_dark.b), static_cast<f32>(checker_dark.a)},
                corner_radius_vec4(corner_radius),
            }),
        };
    }

    /// Performs the color picker value operation for `Detail` using the supplied arguments.
    ///
    /// @param color `color` value used by the operation.
    /// @param color_space `color_space` value used by the operation.
    ///
    /// @return Returns the value produced by the operation.
    /// @note This function does not throw exceptions.
    ColorPickerValue color_picker_value(const Color &color,
                                                             ColorPickerColorSpace color_space) noexcept {
        switch (color_space) {
            case ColorPickerColorSpace::Srgb:
                return color;
            case ColorPickerColorSpace::Linear:
                return Foundation::Color::convert_to<Foundation::Color::Linear>(color);
            case ColorPickerColorSpace::Xyz:
                return Foundation::Color::convert_to<Foundation::Color::Xyz>(color);
            case ColorPickerColorSpace::AdobeRgb:
                return Foundation::Color::convert_to<Foundation::Color::AdobeRgb>(color);
            case ColorPickerColorSpace::DisplayP3:
                return Foundation::Color::convert_to<Foundation::Color::DisplayP3>(color);
            case ColorPickerColorSpace::Rec2020:
                return Foundation::Color::convert_to<Foundation::Color::Rec2020>(color);
            case ColorPickerColorSpace::Hsl:
                return Foundation::Color::convert_to<Foundation::Color::Hsl>(color);
            case ColorPickerColorSpace::Hsv:
                return Foundation::Color::convert_to<Foundation::Color::Hsv>(color);
            case ColorPickerColorSpace::Hwb:
                return Foundation::Color::convert_to<Foundation::Color::Hwb>(color);
            case ColorPickerColorSpace::Lab:
                return Foundation::Color::convert_to<Foundation::Color::Lab>(color);
            case ColorPickerColorSpace::Lch:
                return Foundation::Color::convert_to<Foundation::Color::Lch>(color);
            case ColorPickerColorSpace::Luv:
                return Foundation::Color::convert_to<Foundation::Color::Luv>(color);
            case ColorPickerColorSpace::Oklab:
                return Foundation::Color::convert_to<Foundation::Color::Oklab>(color);
            case ColorPickerColorSpace::Oklch:
                return Foundation::Color::convert_to<Foundation::Color::Oklch>(color);
            case ColorPickerColorSpace::Count:
                break;
        }
        return color;
    }

    /// Renders color space label using the current rendering state.
    ///
    /// @param ctx `ctx` value used by the operation.
    /// @param color_space `color_space` value used by the operation.
    /// @param style `style` value used by the operation.
    ///
    /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
    void render_color_space_label(Context &ctx, ColorPickerColorSpace color_space, const TextStyle &style) {
        const ustr name{string_view{color_picker_space_name(color_space)}};
        ctx.text(name, style);
    }

    /// Performs the color from components operation for `Detail` using the supplied arguments.
    ///
    /// @param color_space `color_space` value used by the operation.
    /// @param c0 `c0` value used by the operation.
    /// @param c1 `c1` value used by the operation.
    /// @param c2 `c2` value used by the operation.
    /// @param alpha `alpha` value used by the operation.
    ///
    /// @return Returns the value produced by the operation.
    /// @note This function does not throw exceptions.
    Color color_from_components(ColorPickerColorSpace color_space, f64 c0, f64 c1, f64 c2, f64 alpha) noexcept {
        using Foundation::Color::AdobeRgb;
        using Foundation::Color::DisplayP3;
        using Foundation::Color::Hsl;
        using Foundation::Color::Hsv;
        using Foundation::Color::Hwb;
        using Foundation::Color::Lab;
        using Foundation::Color::Lch;
        using Foundation::Color::Linear;
        using Foundation::Color::Luv;
        using Foundation::Color::Oklab;
        using Foundation::Color::Oklch;
        using Foundation::Color::Rec2020;
        using Foundation::Color::Srgb;
        using Foundation::Color::Xyz;
        using Foundation::Color::convert_to;
        switch (color_space) {
            case ColorPickerColorSpace::Srgb:
                return Color{c0, c1, c2, alpha};
            case ColorPickerColorSpace::Linear:
                return convert_to<Color>(Linear{c0, c1, c2, alpha});
            case ColorPickerColorSpace::Xyz:
                return convert_to<Color>(Xyz{c0, c1, c2, alpha});
            case ColorPickerColorSpace::AdobeRgb:
                return convert_to<Color>(AdobeRgb{c0, c1, c2, alpha});
            case ColorPickerColorSpace::DisplayP3:
                return convert_to<Color>(DisplayP3{c0, c1, c2, alpha});
            case ColorPickerColorSpace::Rec2020:
                return convert_to<Color>(Rec2020{c0, c1, c2, alpha});
            case ColorPickerColorSpace::Hsl:
                return convert_to<Color>(Hsl{c0, c1, c2, alpha});
            case ColorPickerColorSpace::Hsv:
                return convert_to<Color>(Hsv{c0, c1, c2, alpha});
            case ColorPickerColorSpace::Hwb:
                return convert_to<Color>(Hwb{c0, c1, c2, alpha});
            case ColorPickerColorSpace::Lab:
                return convert_to<Color>(Lab{c0, c1, c2, alpha});
            case ColorPickerColorSpace::Lch:
                return convert_to<Color>(Lch{c0, c1, c2, alpha});
            case ColorPickerColorSpace::Luv:
                return convert_to<Color>(Luv{c0, c1, c2, alpha});
            case ColorPickerColorSpace::Oklab:
                return convert_to<Color>(Oklab{c0, c1, c2, alpha});
            case ColorPickerColorSpace::Oklch:
                return convert_to<Color>(Oklch{c0, c1, c2, alpha});
            case ColorPickerColorSpace::Count:
                break;
        }
        return Color{c0, c1, c2, alpha};
    }

    /// Performs the picker part ID operation for `Detail` using the supplied arguments.
    ///
    /// @param id Identifier of the target object or resource.
    /// @param part `part` value used by the operation.
    ///
    /// @return Returns the value produced by the operation.
    /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
    UString picker_part_id(const ustr &id, ColorPickerPart part) {
        const char *suffix = part == ColorPickerPart::SaturationValue ? "#sv"
                             : part == ColorPickerPart::Hue           ? "#hue"
                             : part == ColorPickerPart::Alpha         ? "#alpha"
                                                                      : "";
        UString result{id};
        result.append(suffix);
        return result;
    }

    /// Performs the focused picker part operation for `Detail` using the supplied arguments.
    ///
    /// @param ctx `ctx` value used by the operation.
    /// @param id Identifier of the target object or resource.
    /// @param show_sv `show_sv` value used by the operation.
    /// @param show_hue `show_hue` value used by the operation.
    /// @param show_alpha `show_alpha` value used by the operation.
    ///
    /// @return Returns the value produced by the operation.
    /// @note This function does not throw exceptions.
    ColorPickerPart focused_picker_part(const Context &ctx, const ustr &id, bool show_sv, bool show_hue, bool show_alpha) noexcept {
        if (show_sv && ctx.has_focus(picker_part_id(id, ColorPickerPart::SaturationValue)))
            return ColorPickerPart::SaturationValue;
        if (show_hue && ctx.has_focus(picker_part_id(id, ColorPickerPart::Hue)))
            return ColorPickerPart::Hue;
        if (show_alpha && ctx.has_focus(picker_part_id(id, ColorPickerPart::Alpha)))
            return ColorPickerPart::Alpha;
        return ColorPickerPart::None;
    }

} // namespace SFT::UI::Detail

