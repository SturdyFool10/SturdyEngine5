#pragma once

#include <FFI/Sturdy.h>

#include <Renderer/Text/FontManager.hpp>

namespace SFT::Ffi {

    /// The font manager request a `SturdyFontRequest` describes; NULL is the default (`ui` role). Fails with `STURDY_ERROR_INVALID_ARGUMENT` for an unknown
    /// role and `STURDY_ERROR_UNSUPPORTED_STRUCT_SIZE` for a struct built against another header.
    [[nodiscard]] SturdyResult to_stack_request(const SturdyFontRequest *font, Text::StackRequest &out);

} // namespace SFT::Ffi
