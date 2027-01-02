#include "sturdy_rs/names.hpp"

#include <WindowManager/InputDevices.hpp>
#include <WindowManager/Keyboard.hpp>
#include <WindowManager/WindowEffect.hpp>
#include <WindowManager/WindowError.hpp>
#include <WindowManager/WindowFeatures.hpp>

namespace sturdy_rs::names {
    namespace {
        namespace W = SFT::WindowManager;

        [[nodiscard]] rust::String text(std::string_view value) { return rust::String::lossy(value.data(), value.size()); }
    } // namespace

    rust::String window_feature_name(std::uint32_t feature) { return text(W::window_feature_name(static_cast<W::WindowFeature>(feature))); }
    rust::String window_error_code_name(std::uint32_t code) { return text(W::window_error_code_name(static_cast<W::WindowErrorCode>(code))); }
    rust::String window_effect_kind_name(std::uint32_t kind) { return text(W::window_effect_kind_name(static_cast<W::WindowEffectKind>(kind))); }
    rust::String input_scheme_name(std::uint32_t scheme) {
        return text(W::InputDevices::scheme_name(static_cast<W::InputDevices::Scheme>(static_cast<std::uint8_t>(scheme))));
    }
    std::int32_t keyboard_key_from_ascii(std::int32_t ascii) { return static_cast<std::int32_t>(W::keyboard_key_from_ascii(ascii)); }
    bool keyboard_is_modifier_key(std::int32_t key) { return W::is_modifier_key(static_cast<W::KeyboardKey>(key)); }
    std::uint32_t keyboard_modifier_for_key(std::int32_t key) { return static_cast<std::uint32_t>(W::modifier_for_key(static_cast<W::KeyboardKey>(key))); }
    bool keyboard_has_modifier(std::uint32_t modifiers, std::uint32_t flag) {
        return W::has_modifier(static_cast<W::KeyModifiers>(modifiers), static_cast<W::KeyModifiers>(flag));
    }

} // namespace sturdy_rs::names
