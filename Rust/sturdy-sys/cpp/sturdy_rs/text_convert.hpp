// Text from the engine, as the strings the Rust side takes. The engine's messages are `UString`s (UTF-8 that is checked where it is made), other text is
// still `std::string`; either way the Rust side gets a `rust::String`, with anything that is not valid UTF-8 replaced.

#pragma once

#include <string>
#include <string_view>

#include <Foundation/Foundation.hpp>
#include <rust/cxx.h>

namespace sturdy_rs {

    inline rust::String lossy(std::string_view text) { return rust::String::lossy(text.data(), text.size()); }

    inline rust::String lossy(const std::string &text) { return rust::String::lossy(text.data(), text.size()); }

    inline rust::String lossy(const char *text) { return rust::String::lossy(text); }

    inline rust::String lossy(const SFT::UString &text) {
        const auto view = text.cpp_string_view();
        return rust::String::lossy(view.data(), view.size());
    }

} // namespace sturdy_rs
