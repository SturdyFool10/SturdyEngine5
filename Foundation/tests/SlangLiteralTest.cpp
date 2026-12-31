// slang_literal / slang_declaration: host values as the constructor text Shaders/sturdy_common.slang defines. The exact strings are the contract
// (tools/wide_literal.py prints the same forms), so they are compared whole.

#include <Foundation/Foundation.hpp>
#include <Foundation/SlangLiteral.hpp>

#include <cstdlib>

namespace {
    int g_failures = 0;
    template <class A>
    void check_eq(const A &actual, const char *expected, const char *message) {
        if (!(actual == expected)) {
            SFT::Foundation::log_error("FAILED: {} (got \"{}\")", message, actual);
            ++g_failures;
        }
    }
} // namespace

int main() {
    using namespace SFT::Foundation;
    using namespace SFT::Foundation::Literals;

    check_eq(slang_literal(1.5), "1.5lf", "double");
    check_eq(slang_literal(2.0), "2.0lf", "double with no fraction still has a point");
    check_eq(slang_literal(1e-30), "1e-30lf", "small double");
    check_eq(slang_literal(1.5f), "1.5", "float");
    check_eq(slang_literal(100.0f), "100.0", "whole float");
    check_eq(slang_literal(std::numeric_limits<f32>::infinity()), "asfloat(0x7F800000u)", "float infinity");
    check_eq(slang_literal(-std::numeric_limits<f64>::infinity()), "asdouble(0u, 0xFFF00000u)", "double -infinity");
    check_eq(slang_literal(std::numeric_limits<f64>::quiet_NaN()), "asdouble(0u, 0x7FF80000u)", "double NaN");
    check_eq(slang_literal(1.5_f16), "1.5h", "half");
    check_eq(slang_literal(0.1_f16), "0.0999755859375h", "half is printed exactly");

    check_eq(slang_literal(3.5_f128), "f128(3.5lf, 0.0lf)", "f128");
    check_eq(slang_literal(f128{1.0, 0x1p-60}), "f128(1.0lf, 8.673617379884035e-19lf)", "f128 with a low part");
    check_eq(slang_literal(f256{1.0, 0x1p-60, -0x1p-120, 0x1p-170}), "f256(1.0lf, 8.673617379884035e-19lf, -7.52316384526264e-37lf, 6.681911775230489e-52lf)", "f256");

    check_eq(slang_literal(u128{1} << 100), "u128(0x00000000u, 0x00000000u, 0x00000000u, 0x00000010u)", "u128");
    check_eq(slang_literal(i128{-1}), "i128(0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu)", "i128 -1");
    check_eq(slang_literal(u256{1} << 200), "u256(uint4(0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u), uint4(0x00000000u, 0x00000000u, 0x00000100u, 0x00000000u))",
             "u256 (bit 200 is word 6, bit 8)");
    check_eq(slang_literal(-(i256{1} << 255)), "i256(u256(uint4(0x00000000u, 0x00000000u, 0x00000000u, 0x00000000u), uint4(0x00000000u, 0x00000000u, 0x00000000u, 0x80000000u)))", "i256 min");

    check_eq(slang_literal(-5), "-5", "int");
    check_eq(slang_literal(5u), "5u", "uint");
    check_eq(slang_literal(i64{-5}), "-5ll", "int64");
    check_eq(slang_literal(u64{5}), "5ull", "uint64");
    check_eq(slang_literal(std::numeric_limits<i64>::min()), "(-9223372036854775807ll - 1)", "int64 min has no literal");
    check_eq(slang_literal(std::numeric_limits<i32>::min()), "(-2147483647 - 1)", "int32 min has no literal");
    check_eq(slang_literal(true), "true", "bool");

    check_eq(slang_declaration("SFT_RATE", 3.5_f128), "static const f128 SFT_RATE = f128(3.5lf, 0.0lf);", "declaration f128");
    check_eq(slang_declaration("SFT_COUNT", 7u), "static const uint SFT_COUNT = 7u;", "declaration uint");
    check_eq(slang_declaration("SFT_BIG", u64{1} << 40), "static const uint64_t SFT_BIG = 1099511627776ull;", "declaration uint64");
    check_eq(slang_declaration("SFT_ID", u128{3}), "static const u128 SFT_ID = u128(0x00000003u, 0x00000000u, 0x00000000u, 0x00000000u);", "declaration u128");

    return g_failures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
