/// C ABI for the window package's small pure helpers: names of window features, errors, effect kinds and input schemes, and the keyboard's key and modifier
/// helpers. They take and return plain numbers; the numbering is the one the other `sturdy_window_*` and `sturdy_input_*` calls use.

#include <Foundation/Foundation.hpp>

#include <string>

#include <WindowManager/InputDevices.hpp>
#include <WindowManager/Keyboard.hpp>
#include <WindowManager/WindowEffect.hpp>
#include <WindowManager/WindowError.hpp>
#include <WindowManager/WindowFeatures.hpp>

#include <FFI/AbiSupport.hpp>

namespace {

    namespace W = SFT::WindowManager;
    using SFT::Ffi::copy_string_out;
    using SFT::Ffi::guarded;
    using SFT::Ffi::set_error;

    [[nodiscard]] SturdyResult string_out(std::string_view text, char *buffer, uint64_t capacity, uint64_t *out_length) noexcept {
        SFT::usize length = 0;
        const SturdyResult result = copy_string_out(text, buffer, static_cast<SFT::usize>(capacity), &length);
        if (out_length != nullptr) *out_length = length;
        return result;
    }

} // namespace

extern "C" {

SturdyResult STURDY_ABI_CALL sturdy_window_feature_name(uint32_t feature, char *buffer, uint64_t capacity, uint64_t *out_length) {
    return guarded([&]() -> SturdyResult { return string_out(W::window_feature_name(static_cast<W::WindowFeature>(feature)), buffer, capacity, out_length); });
}

SturdyResult STURDY_ABI_CALL sturdy_window_error_code_name(uint32_t code, char *buffer, uint64_t capacity, uint64_t *out_length) {
    return guarded([&]() -> SturdyResult { return string_out(W::window_error_code_name(static_cast<W::WindowErrorCode>(code)), buffer, capacity, out_length); });
}

SturdyResult STURDY_ABI_CALL sturdy_window_effect_kind_name(uint32_t kind, char *buffer, uint64_t capacity, uint64_t *out_length) {
    return guarded([&]() -> SturdyResult { return string_out(W::window_effect_kind_name(static_cast<W::WindowEffectKind>(kind)), buffer, capacity, out_length); });
}

SturdyResult STURDY_ABI_CALL sturdy_input_scheme_name(uint32_t scheme, char *buffer, uint64_t capacity, uint64_t *out_length) {
    return guarded([&]() -> SturdyResult { return string_out(W::InputDevices::scheme_name(static_cast<W::InputDevices::Scheme>(static_cast<uint8_t>(scheme))), buffer, capacity, out_length); });
}

SturdyResult STURDY_ABI_CALL sturdy_keyboard_key_from_ascii(int32_t ascii, int32_t *out_key) {
    return guarded([&]() -> SturdyResult {
        if (out_key == nullptr) return set_error(STURDY_ERROR_INVALID_ARGUMENT, "out_key must not be null");
        *out_key = static_cast<int32_t>(W::keyboard_key_from_ascii(ascii));
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_keyboard_is_modifier_key(int32_t key, SturdyBool *out_is_modifier) {
    return guarded([&]() -> SturdyResult {
        if (out_is_modifier == nullptr) return set_error(STURDY_ERROR_INVALID_ARGUMENT, "out_is_modifier must not be null");
        *out_is_modifier = W::is_modifier_key(static_cast<W::KeyboardKey>(key)) ? STURDY_TRUE : STURDY_FALSE;
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_keyboard_modifier_for_key(int32_t key, uint32_t *out_modifier) {
    return guarded([&]() -> SturdyResult {
        if (out_modifier == nullptr) return set_error(STURDY_ERROR_INVALID_ARGUMENT, "out_modifier must not be null");
        *out_modifier = static_cast<uint32_t>(W::modifier_for_key(static_cast<W::KeyboardKey>(key)));
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_keyboard_has_modifier(uint32_t modifiers, uint32_t flag, SturdyBool *out_has) {
    return guarded([&]() -> SturdyResult {
        if (out_has == nullptr) return set_error(STURDY_ERROR_INVALID_ARGUMENT, "out_has must not be null");
        *out_has = W::has_modifier(static_cast<W::KeyModifiers>(modifiers), static_cast<W::KeyModifiers>(flag)) ? STURDY_TRUE : STURDY_FALSE;
        return STURDY_OK;
    });
}

} // extern "C"
