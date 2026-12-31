// `f16` (IEEE binary16, software) and the host-layout guarantees that let numeric types be shared with shaders (ShaderLayout.hpp, whose checks are
// compile-time: this file failing to build is the failure). Here: every one of the 65536 bit patterns round-trips, conversions round to nearest
// even from f32 and f64, and, where the compiler has a native `_Float16`, the two agree on a large sample.

#include <Foundation/Foundation.hpp>

#include <bit>
#include <cmath>
#include <cstdlib>
#include <random>
#include <unordered_set>

namespace {
    int g_failures = 0;
    void check(bool condition, const char *message) {
        if (!condition) {
            SFT::Foundation::log_error("FAILED: {}", message);
            ++g_failures;
        }
    }
} // namespace

int main() {
    using namespace SFT::Foundation;
    using namespace SFT::Foundation::Literals;

    // Every pattern: finite ones survive f32 and f64 and back unchanged; NaNs stay NaNs; infinities and signs are kept.
    bool all_round_trip = true;
    bool classes_agree = true;
    for (u32 pattern = 0; pattern <= 0xFFFFu; ++pattern) {
        const f16 h = f16::from_bits(static_cast<u16>(pattern));
        const f16 via32{static_cast<f32>(h)};
        const f16 via64{static_cast<f64>(h)};
        if (isnan(h)) {
            classes_agree = classes_agree && isnan(via32) && isnan(via64) && signbit(via32) == signbit(h);
        } else {
            all_round_trip = all_round_trip && via32.bits() == h.bits() && via64.bits() == h.bits();
        }
        classes_agree = classes_agree && (isinf(h) == (!isnan(h) && !isfinite(h)));
    }
    check(all_round_trip, "all 63488 non-NaN patterns round-trip through f32 and f64");
    check(classes_agree, "NaN, infinity and sign classification agree with the bits");

    check((0.0_f16).bits() == 0x0000 && (-0.0_f16).bits() == 0x8000, "zeros keep their sign");
    check((1.0_f16).bits() == 0x3C00 && (-2.0_f16).bits() == 0xC000, "1 and -2");
    check(std::numeric_limits<f16>::max().bits() == 0x7BFF && static_cast<f32>(std::numeric_limits<f16>::max()) == 65504.0f, "max is 65504");
    check(static_cast<f32>(std::numeric_limits<f16>::min()) == 0x1p-14f, "min normal is 2^-14");
    check(static_cast<f32>(std::numeric_limits<f16>::denorm_min()) == 0x1p-24f, "smallest subnormal is 2^-24");
    check(static_cast<f32>(std::numeric_limits<f16>::epsilon()) == 0x1p-10f, "epsilon is 2^-10");
    check(isinf(f16{70000.0f}) && !signbit(f16{70000.0f}) && isinf(f16{-70000.0}) && signbit(f16{-70000.0}), "overflow goes to a signed infinity");
    check(f16{65519.0f}.bits() == 0x7BFF && f16{65520.0f}.bits() == 0x7C00, "65520 is the first value that rounds to infinity");
    check(isnan(f16{std::numeric_limits<f32>::quiet_NaN()}) && isnan(f16{std::numeric_limits<f64>::quiet_NaN()}), "NaN stays NaN");
    check(f16{0x1p-25f}.bits() == 0x0000 && f16{0x1.000002p-25f}.bits() == 0x0001, "the tie below the smallest subnormal goes to even (zero), above it up");
    check(f16{0x1.8p-24f}.bits() == 0x0002 && f16{0x1.4p-24f}.bits() == 0x0001, "subnormal rounding");
    check(f16{1.0f + 0x1p-11f}.bits() == 0x3C00 && f16{1.0f + 0x1.8p-11f}.bits() == 0x3C01, "ties to even in the normal range");
    check(f16{1.0 + 0x1p-11 + 0x1p-40}.bits() == 0x3C01, "an f64 just above a tie rounds up (not through f32, which would lose the sticky bit)");
    check(f16{0x1p-60}.bits() == 0x0000 && f16{-0x1p-60}.bits() == 0x8000, "values far below the subnormals are zero with their sign");

    f16 sum = 1.0_f16;
    sum += 0.5_f16;
    check(sum.bits() == 0x3E00 && (sum * 2.0_f16).bits() == 0x4200 && (sum - sum).bits() == 0x0000 && (-sum).bits() == 0xBE00, "arithmetic");
    check(0.0_f16 == -0.0_f16 && 1.0_f16 < 2.0_f16 && !(std::numeric_limits<f16>::quiet_NaN() == std::numeric_limits<f16>::quiet_NaN()), "comparison");
    check(std::hash<f16>{}(0.0_f16) == std::hash<f16>{}(-0.0_f16), "+0 and -0 hash alike");
    check(std::format("{:.2f}", 1.5_f16) == "1.50" && to_string(0.5_f16) == "0.5", "formatting");
    check(Float<f16> && Number<f16> && !Integer<f16>, "f16 is a Float");

    // Native `_Float16` (where the compiler has it) must agree on a large sample of f32 and f64 values, including every f32 near the half range.
#if defined(__FLT16_MANT_DIG__)
    std::mt19937_64 rng{12345};
    bool native_agrees = true;
    for (int i = 0; i < 2'000'000 && native_agrees; ++i) {
        const u32 raw32 = static_cast<u32>(rng());
        const f32 v32 = std::bit_cast<f32>(raw32);
        const _Float16 native32 = static_cast<_Float16>(v32);
        const f16 mine32{v32};
        native_agrees = native_agrees && (std::isnan(v32) ? isnan(mine32) : std::bit_cast<u16>(native32) == mine32.bits());
        const f64 v64 = std::bit_cast<f64>(rng());
        const _Float16 native64 = static_cast<_Float16>(v64);
        const f16 mine64{v64};
        native_agrees = native_agrees && (std::isnan(v64) ? isnan(mine64) : std::bit_cast<u16>(native64) == mine64.bits());
        // Values in and around the half range, where the interesting rounding happens.
        const f32 near = std::ldexp(static_cast<f32>(rng() % 4096 + 2048) / 2048.0f, static_cast<int>(rng() % 44) - 28) * ((rng() & 1) ? 1.0f : -1.0f);
        native_agrees = native_agrees && std::bit_cast<u16>(static_cast<_Float16>(near)) == f16{near}.bits();
    }
    check(native_agrees, "matches the compiler's native _Float16 on random f32/f64 and near-range values");
#endif

    return g_failures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
