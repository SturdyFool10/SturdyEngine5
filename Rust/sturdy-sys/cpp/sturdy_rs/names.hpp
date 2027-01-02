// Rust <-> SturdyEngine 5 shim for the window package's small pure helpers. See src/names.rs.
#pragma once

#include <cstdint>

#include <rust/cxx.h>

namespace sturdy_rs::names {

    rust::String window_feature_name(std::uint32_t feature);
    rust::String window_error_code_name(std::uint32_t code);
    rust::String window_effect_kind_name(std::uint32_t kind);
    rust::String input_scheme_name(std::uint32_t scheme);
    std::int32_t keyboard_key_from_ascii(std::int32_t ascii);
    bool keyboard_is_modifier_key(std::int32_t key);
    std::uint32_t keyboard_modifier_for_key(std::int32_t key);
    bool keyboard_has_modifier(std::uint32_t modifiers, std::uint32_t flag);

} // namespace sturdy_rs::names
