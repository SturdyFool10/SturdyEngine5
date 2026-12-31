#pragma once

#include <Foundation/Types.hpp>

#include <bit>
#include <cmath>
#include <compare>
#include <cstring>
#include <format>
#include <functional>
#include <limits>
#include <ostream>
#include <string>

// `f16`: IEEE 754 binary16 (1 sign, 5 exponent, 10 mantissa bits, bias 15), stored as its 2 bytes.
//
// Done in software on purpose. The compilers' native half types (`_Float16`, `__fp16`, `std::float16_t`) exist on some targets and not others
// (MSVC has none, GCC/Clang x86 gained `_Float16` late, and what they compile to differs: F16C, AVX512-FP16, a library call, or float
// emulation), so using one would make the type's size, alignment, rounding and constant-evaluation depend on the host. This one is the same bits
// everywhere, works in constant expressions, and is the exact layout of a shader's `half`/`float16_t` in a buffer (2 bytes, 2-byte aligned,
// little-endian; `ShaderLayout.hpp` checks the host is little-endian).
//
// Conversions round to nearest, ties to even, and go straight from the source's bits (a `f64` is not squeezed through `f32` first, which
// would round twice). Overflow goes to infinity, tiny values to subnormals then to zero, NaN stays NaN (payload's top bits kept, always quiet).
// Arithmetic is done in `f32` and rounded back; for + - * / that is exactly what a correctly rounded half operation gives (a 24-bit
// intermediate is wide enough for an 11-bit result).

namespace SFT::Foundation {

    class f16;

    namespace Detail {

        /// Rounds `value >> shift` to nearest, ties to even. Shifts of 64 or more are below half a unit, so they give 0.
        [[nodiscard]] constexpr u64 f16_round_shift(u64 value, u32 shift) noexcept {
            if (shift == 0)
                return value;
            if (shift >= 64)
                return 0;
            u64 quotient = value >> shift;
            const u64 remainder = value & ((u64{1} << shift) - 1);
            const u64 halfway = u64{1} << (shift - 1);
            if (remainder > halfway || (remainder == halfway && (quotient & 1) != 0))
                ++quotient;
            return quotient;
        }

        /// The binary16 bits nearest to `value`.
        [[nodiscard]] constexpr u16 f64_to_f16_bits(f64 value) noexcept {
            const u64 bits = std::bit_cast<u64>(value);
            const u16 sign = static_cast<u16>((bits >> 48) & 0x8000u);
            const u32 exponent = static_cast<u32>((bits >> 52) & 0x7FFu);
            const u64 mantissa = bits & ((u64{1} << 52) - 1);
            if (exponent == 0x7FFu) {
                if (mantissa == 0)
                    return static_cast<u16>(sign | 0x7C00u);
                return static_cast<u16>(sign | 0x7E00u | ((mantissa >> 42) & 0x1FFu));
            }
            if (exponent == 0)
                return sign; // zero and f64 subnormals (all far below half's smallest subnormal)
            const i32 unbiased = static_cast<i32>(exponent) - 1023;
            if (unbiased >= 16)
                return static_cast<u16>(sign | 0x7C00u);
            const u64 significand = mantissa | (u64{1} << 52);
            if (unbiased >= -14) {
                // Normal: keep 11 bits (hidden one included). A carry out of the mantissa bumps the exponent, and out of the top becomes infinity.
                const u64 rounded = f16_round_shift(significand, 42);
                const u32 field = (static_cast<u32>(unbiased + 15 - 1) << 10) + static_cast<u32>(rounded);
                return static_cast<u16>(sign | field);
            }
            // Subnormal: the result is a count of 2^-24 units. A carry into 0x400 is the smallest normal, which is right.
            const u64 rounded = f16_round_shift(significand, static_cast<u32>(28 - unbiased));
            return static_cast<u16>(sign | static_cast<u32>(rounded));
        }

        /// The exact `f64` value of binary16 `bits`.
        [[nodiscard]] constexpr f64 f16_bits_to_f64(u16 bits) noexcept {
            const u64 sign = static_cast<u64>(bits & 0x8000u) << 48;
            const u32 exponent = (bits >> 10) & 0x1Fu;
            const u64 mantissa = bits & 0x3FFu;
            if (exponent == 0) {
                const f64 magnitude = static_cast<f64>(mantissa) * 0x1p-24;
                return (sign != 0) ? -magnitude : magnitude;
            }
            if (exponent == 0x1Fu)
                return std::bit_cast<f64>(sign | (u64{0x7FF} << 52) | (mantissa << 42));
            return std::bit_cast<f64>(sign | (static_cast<u64>(exponent - 15 + 1023) << 52) | (mantissa << 42));
        }

    } // namespace Detail

    class f16 {
      public:
        /// Positive zero.
        constexpr f16() noexcept = default;
        /// The binary16 value nearest to `value`.
        constexpr explicit f16(f32 value) noexcept
            : bits_(Detail::f64_to_f16_bits(static_cast<f64>(value))) {
        }
        /// The binary16 value nearest to `value`, rounded once.
        constexpr explicit f16(f64 value) noexcept
            : bits_(Detail::f64_to_f16_bits(value)) {
        }

        /// Reinterprets raw binary16 bits (no conversion).
        [[nodiscard]] static constexpr f16 from_bits(u16 bits) noexcept {
            f16 result;
            result.bits_ = bits;
            return result;
        }
        /// The raw binary16 bits, as a shader's `half` is stored.
        [[nodiscard]] constexpr u16 bits() const noexcept {
            return bits_;
        }

        [[nodiscard]] constexpr explicit operator f32() const noexcept {
            return static_cast<f32>(Detail::f16_bits_to_f64(bits_));
        }
        [[nodiscard]] constexpr explicit operator f64() const noexcept {
            return Detail::f16_bits_to_f64(bits_);
        }

        [[nodiscard]] constexpr f16 operator-() const noexcept {
            return from_bits(static_cast<u16>(bits_ ^ 0x8000u));
        }
        [[nodiscard]] constexpr f16 operator+() const noexcept {
            return *this;
        }

        friend constexpr f16 operator+(f16 a, f16 b) noexcept {
            return f16(static_cast<f32>(a) + static_cast<f32>(b));
        }
        friend constexpr f16 operator-(f16 a, f16 b) noexcept {
            return f16(static_cast<f32>(a) - static_cast<f32>(b));
        }
        friend constexpr f16 operator*(f16 a, f16 b) noexcept {
            return f16(static_cast<f32>(a) * static_cast<f32>(b));
        }
        friend constexpr f16 operator/(f16 a, f16 b) noexcept {
            return f16(static_cast<f32>(a) / static_cast<f32>(b));
        }
        constexpr f16 &operator+=(f16 other) noexcept {
            return *this = *this + other;
        }
        constexpr f16 &operator-=(f16 other) noexcept {
            return *this = *this - other;
        }
        constexpr f16 &operator*=(f16 other) noexcept {
            return *this = *this * other;
        }
        constexpr f16 &operator/=(f16 other) noexcept {
            return *this = *this / other;
        }

        /// IEEE comparison: NaN is unordered, +0 equals -0.
        friend constexpr bool operator==(f16 a, f16 b) noexcept {
            return static_cast<f32>(a) == static_cast<f32>(b);
        }
        friend constexpr std::partial_ordering operator<=>(f16 a, f16 b) noexcept {
            return static_cast<f32>(a) <=> static_cast<f32>(b);
        }

      private:
        u16 bits_ = 0;
    };

    static_assert(sizeof(f16) == 2 && alignof(f16) == 2);
    static_assert(is_trivially_copyable_v<f16>);
    static_assert(is_standard_layout_v<f16>);

    // Declaring the f16 overloads in this namespace would hide the standard ones from unqualified calls elsewhere in Foundation (`isnan(some_f64)`).
    using std::isfinite;
    using std::isinf;
    using std::isnan;
    using std::signbit;

    [[nodiscard]] constexpr bool isnan(f16 x) noexcept {
        return (x.bits() & 0x7FFFu) > 0x7C00u;
    }
    [[nodiscard]] constexpr bool isinf(f16 x) noexcept {
        return (x.bits() & 0x7FFFu) == 0x7C00u;
    }
    [[nodiscard]] constexpr bool isfinite(f16 x) noexcept {
        return (x.bits() & 0x7C00u) != 0x7C00u;
    }
    [[nodiscard]] constexpr bool signbit(f16 x) noexcept {
        return (x.bits() & 0x8000u) != 0;
    }
    [[nodiscard]] constexpr f16 abs(f16 x) noexcept {
        return f16::from_bits(static_cast<u16>(x.bits() & 0x7FFFu));
    }
    [[nodiscard]] constexpr f16 copysign(f16 magnitude, f16 sign_source) noexcept {
        return f16::from_bits(static_cast<u16>((magnitude.bits() & 0x7FFFu) | (sign_source.bits() & 0x8000u)));
    }

    /// The value as text (the exact decimal expansion of the nearest `f32`, which is the half's own value).
    [[nodiscard]] inline std::string to_string(f16 v) {
        return std::format("{}", static_cast<f32>(v));
    }

    inline std::ostream &operator<<(std::ostream &os, f16 v) {
        return os << static_cast<f32>(v);
    }

} // namespace SFT::Foundation

namespace std {

    template <>
    struct numeric_limits<SFT::Foundation::f16> {
        static constexpr bool is_specialized = true;
        static constexpr bool is_signed = true;
        static constexpr bool is_integer = false;
        static constexpr bool is_exact = false;
        static constexpr bool is_bounded = true;
        static constexpr bool is_modulo = false;
        static constexpr bool is_iec559 = true;
        static constexpr bool has_infinity = true;
        static constexpr bool has_quiet_NaN = true;
        static constexpr bool has_signaling_NaN = true;
        static constexpr float_denorm_style has_denorm = denorm_present;
        static constexpr bool has_denorm_loss = false;
        static constexpr bool traps = false;
        static constexpr bool tinyness_before = false;
        static constexpr float_round_style round_style = round_to_nearest;
        static constexpr int radix = 2;
        static constexpr int digits = 11;
        static constexpr int digits10 = 3;
        static constexpr int max_digits10 = 5;
        static constexpr int min_exponent = -13;
        static constexpr int min_exponent10 = -4;
        static constexpr int max_exponent = 16;
        static constexpr int max_exponent10 = 4;
        /// Smallest positive normal value, 2^-14.
        static constexpr SFT::Foundation::f16 min() noexcept {
            return SFT::Foundation::f16::from_bits(0x0400);
        }
        /// Largest finite value, 65504.
        static constexpr SFT::Foundation::f16 max() noexcept {
            return SFT::Foundation::f16::from_bits(0x7BFF);
        }
        static constexpr SFT::Foundation::f16 lowest() noexcept {
            return SFT::Foundation::f16::from_bits(0xFBFF);
        }
        /// 2^-10, the gap between 1 and the next value.
        static constexpr SFT::Foundation::f16 epsilon() noexcept {
            return SFT::Foundation::f16::from_bits(0x1400);
        }
        static constexpr SFT::Foundation::f16 round_error() noexcept {
            return SFT::Foundation::f16::from_bits(0x3800);
        }
        static constexpr SFT::Foundation::f16 infinity() noexcept {
            return SFT::Foundation::f16::from_bits(0x7C00);
        }
        static constexpr SFT::Foundation::f16 quiet_NaN() noexcept {
            return SFT::Foundation::f16::from_bits(0x7E00);
        }
        static constexpr SFT::Foundation::f16 signaling_NaN() noexcept {
            return SFT::Foundation::f16::from_bits(0x7D00);
        }
        /// Smallest positive subnormal value, 2^-24.
        static constexpr SFT::Foundation::f16 denorm_min() noexcept {
            return SFT::Foundation::f16::from_bits(0x0001);
        }
    };

    /// Equal values hash equal: +0 and -0 share a hash.
    template <>
    struct hash<SFT::Foundation::f16> {
        [[nodiscard]] SFT::usize operator()(SFT::Foundation::f16 v) const noexcept {
            const SFT::u16 bits = (v.bits() & 0x7FFFu) == 0 ? SFT::u16{0} : v.bits();
            return std::hash<SFT::u16>{}(bits);
        }
    };

    /// Takes the same format specifiers as `float`.
    template <>
    struct formatter<SFT::Foundation::f16> : formatter<float> {
        auto format(SFT::Foundation::f16 v, auto &ctx) const {
            return formatter<float>::format(static_cast<float>(v), ctx);
        }
    };

} // namespace std

/// `1.5_f16`, `2_f16`.
[[nodiscard]] constexpr SFT::Foundation::f16 operator""_f16(long double v) noexcept {
    return SFT::Foundation::f16(static_cast<SFT::Foundation::f64>(v));
}
[[nodiscard]] constexpr SFT::Foundation::f16 operator""_f16(unsigned long long v) noexcept {
    return SFT::Foundation::f16(static_cast<SFT::Foundation::f64>(v));
}

namespace SFT::Foundation {

    namespace Literals {
        using ::operator""_f16;
    }

    namespace Detail {
        [[nodiscard]] consteval bool f16_smoke_test() noexcept {
            using SFT::Foundation::Literals::operator""_f16;
            return (1.0_f16).bits() == 0x3C00 && (-2.0_f16).bits() == 0xC000 && (65504.0_f16).bits() == 0x7BFF &&
                   (65520.0_f16).bits() == 0x7C00 && (0x1p-24_f16).bits() == 0x0001 && (0x1p-25_f16).bits() == 0x0000 &&
                   (0x1.8p-25_f16).bits() == 0x0001 && (0.1_f16).bits() == 0x2E66 && (1.0_f16 + 0.5_f16).bits() == 0x3E00 &&
                   static_cast<f32>(f16::from_bits(0x3555)) == 0.333251953125f;
        }
        static_assert(f16_smoke_test());
    } // namespace Detail

} // namespace SFT::Foundation

namespace SFT {
    using f16 = Foundation::f16;
} // namespace SFT
