#pragma once

#include <Foundation/Half.hpp>
#include <Foundation/ShaderLayout.hpp>
#include <Foundation/UText.hpp>
#include <Foundation/Wide.hpp>

#include <charconv>
#include <cmath>

// Host values as Slang source text, for the shader types in `Shaders/sturdy_common.slang`. Write a constant once, in C++, with the host's literals
// (`1.5_f128`, `0.1_f256`, `u256{1} << 200`) and put the result into a shader: through a `ShaderMacro` value, a generated `.slang` file, or a
// `static const` declaration. The text is the constructor form the shader module defines, so it reads the same as one written by hand:
//
//     slang_literal(0.1_f256)                  -> f256(0.1lf, -5.551115123125783e-18lf, 3.0814879110195774e-34lf, -1.7092776316529176e-50lf)
//     slang_declaration("SFT_RATE", 3.5_f128)  -> static const f128 SFT_RATE = f128(3.5lf, 0.0lf);
//     slang_literal(u128{1} << 100)            -> u128(0x00000000u, 0x00000000u, 0x00000000u, 0x00000010u)
//
// Every double is printed as the shortest text that reads back as the same value (so the shader sees exactly the host's bits); Slang parses
// `lf` suffixed literals exactly. Infinity and NaN, which have no literal, are written as the bit patterns the shader's `asfloat`/`asdouble` read.
// `tools/wide_literal.py` does the same from a decimal string, for a value not yet in C++.

namespace SFT::Foundation {

    namespace Detail {

        /// A shortest round-trip double with a decimal point or exponent (so it is a floating literal), without a suffix.
        [[nodiscard]] inline std::string slang_double_text(f64 value) {
            char buffer[64];
            const auto result = std::to_chars(buffer, buffer + sizeof buffer, value);
            std::string text{buffer, static_cast<usize>(result.ptr - buffer)};
            if (text.find_first_of(".eE") == std::string::npos)
                text += ".0";
            return text;
        }

        [[nodiscard]] inline std::string slang_hex_word(u32 word) {
            return std::format("0x{:08X}u", word);
        }

        [[nodiscard]] inline std::string slang_f64_literal(f64 value) {
            if (std::isnan(value))
                return "asdouble(0u, 0x7FF80000u)";
            if (std::isinf(value))
                return value < 0 ? "asdouble(0u, 0xFFF00000u)" : "asdouble(0u, 0x7FF00000u)";
            return slang_double_text(value) + "lf";
        }

    } // namespace Detail

    /// 32-bit float: `1.5`, `asfloat(0x7F800000u)` for infinity.
    [[nodiscard]] inline UString slang_literal(f32 value) {
        if (std::isnan(value))
            return UString{"asfloat(0x7FC00000u)"};
        if (std::isinf(value))
            return UString{value < 0 ? "asfloat(0xFF800000u)" : "asfloat(0x7F800000u)"};
        char buffer[64];
        const auto result = std::to_chars(buffer, buffer + sizeof buffer, value);
        std::string text{buffer, static_cast<usize>(result.ptr - buffer)};
        if (text.find_first_of(".eE") == std::string::npos)
            text += ".0";
        return UString{std::string_view{text}};
    }

    /// 64-bit float: `1.5lf`.
    [[nodiscard]] inline UString slang_literal(f64 value) {
        return UString{std::string_view{Detail::slang_f64_literal(value)}};
    }

    /// Half: `1.5h` (the shader needs the half feature); the value is exact, printed through the double that equals it.
    [[nodiscard]] inline UString slang_literal(f16 value) {
        const f64 exact = static_cast<f64>(value);
        if (!isfinite(value))
            return UString{std::string_view{"half(" + Detail::slang_f64_literal(exact) + ")"}};
        return UString{std::string_view{Detail::slang_double_text(exact) + "h"}};
    }

    /// `f128(hi, lo)`.
    [[nodiscard]] inline UString slang_literal(const f128 &value) {
        return UString{std::string_view{"f128(" + Detail::slang_f64_literal(value.hi) + ", " + Detail::slang_f64_literal(value.lo) + ")"}};
    }

    /// `f256(d0, d1, d2, d3)`, largest first.
    [[nodiscard]] inline UString slang_literal(const f256 &value) {
        return UString{std::string_view{"f256(" + Detail::slang_f64_literal(value.x[0]) + ", " + Detail::slang_f64_literal(value.x[1]) + ", " +
                                        Detail::slang_f64_literal(value.x[2]) + ", " + Detail::slang_f64_literal(value.x[3]) + ")"}};
    }

    namespace Detail {
        /// The four little-endian 32-bit words of a 128-bit value, as `0x........u, ...`.
        [[nodiscard]] inline std::string slang_words(u128 value) {
            std::string out;
            for (int i = 0; i < 4; ++i) {
                if (i != 0)
                    out += ", ";
                out += slang_hex_word(static_cast<u32>(value >> (32 * i)));
            }
            return out;
        }
    } // namespace Detail

    /// `u128(w0, w1, w2, w3)`, words least significant first.
    [[nodiscard]] inline UString slang_literal(u128 value) {
        return UString{std::string_view{"u128(" + Detail::slang_words(value) + ")"}};
    }
    [[nodiscard]] inline UString slang_literal(i128 value) {
        return UString{std::string_view{"i128(" + Detail::slang_words(static_cast<u128>(value)) + ")"}};
    }
    /// `u256(uint4(low words), uint4(high words))`.
    [[nodiscard]] inline UString slang_literal(const u256 &value) {
        return UString{std::string_view{"u256(uint4(" + Detail::slang_words(value.lo) + "), uint4(" + Detail::slang_words(value.hi) + "))"}};
    }
    [[nodiscard]] inline UString slang_literal(const i256 &value) {
        return UString{std::string_view{"i256(u256(uint4(" + Detail::slang_words(value.bits.lo) + "), uint4(" + Detail::slang_words(value.bits.hi) + ")))"}};
    }

    /// A built-in integer: `-5`, `5u`, `-5ll`, `5ull` (by size and signedness), and `true`/`false` for `bool`.
    template <class T>
        requires(std::integral<T> && !std::same_as<T, char> && !std::same_as<T, wchar_t> && !std::same_as<T, char8_t> && !std::same_as<T, char16_t> &&
                 !std::same_as<T, char32_t> && sizeof(T) <= 8)
    [[nodiscard]] UString slang_literal(T value) {
        if constexpr (std::same_as<T, bool>) {
            return UString{value ? "true" : "false"};
        } else if constexpr (sizeof(T) == 8) {
            if constexpr (std::is_signed_v<T>)
                return UString{std::string_view{value == std::numeric_limits<T>::min() ? std::string{"(-9223372036854775807ll - 1)"} : std::format("{}ll", value)}};
            else
                return UString{std::string_view{std::format("{}ull", value)}};
        } else if constexpr (std::is_signed_v<T>) {
            return UString{std::string_view{value == std::numeric_limits<T>::min() && sizeof(T) == 4 ? std::string{"(-2147483647 - 1)"} : std::format("{}", static_cast<i32>(value))}};
        } else {
            return UString{std::string_view{std::format("{}u", static_cast<u32>(value))}};
        }
    }

    /// `static const <type> <name> = <literal>;` for one of the types above, with the shader type's name.
    template <class T>
    [[nodiscard]] UString slang_declaration(std::string_view name, const T &value) {
        std::string_view type = "uint";
        if constexpr (std::same_as<T, f16>)
            type = "half";
        else if constexpr (std::same_as<T, f32>)
            type = "float";
        else if constexpr (std::same_as<T, f64>)
            type = "double";
        else if constexpr (std::same_as<T, f128>)
            type = "f128";
        else if constexpr (std::same_as<T, f256>)
            type = "f256";
        else if constexpr (std::same_as<T, u128>)
            type = "u128";
        else if constexpr (std::same_as<T, i128>)
            type = "i128";
        else if constexpr (std::same_as<T, u256>)
            type = "u256";
        else if constexpr (std::same_as<T, i256>)
            type = "i256";
        else if constexpr (std::same_as<T, bool>)
            type = "bool";
        else if constexpr (std::is_integral_v<T> && sizeof(T) == 8)
            type = std::is_signed_v<T> ? "int64_t" : "uint64_t";
        else if constexpr (std::is_integral_v<T> && std::is_signed_v<T>)
            type = "int";
        return uformat("static const {} {} = {};", type, name, slang_literal(value));
    }

} // namespace SFT::Foundation
