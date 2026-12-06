// SimdInt: every instruction-set variant must agree exactly with the scalar reference, for every length and alignment, without touching a
// byte outside the range it was given; dispatch must follow the thread's ISA scope. SIMDINT_BENCH=1 also prints ns per call per tier.

#include <Foundation/Cpu/CpuId.hpp>
#include <Foundation/Cpu/IsaScope.hpp>
#include <Foundation/Cpu/SimdInt.hpp>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <random>
#include <vector>

namespace {
    int failures = 0;
    void check(bool ok, const char *what) {
        if (!ok) {
            std::fprintf(stderr, "FAILED: %s\n", what);
            ++failures;
        }
    }
} // namespace

int main() {
    using namespace SFT;
    using namespace SFT::Foundation::Cpu;

    const IsaTier tiers[] = {IsaTier::Scalar, IsaTier::X86Sse2, IsaTier::X86Avx2, IsaTier::X86Avx512, IsaTier::ArmNeon, IsaTier::RiscvV};
    const auto baseline = [](IsaTier tier) { return tier == IsaTier::Scalar || tier == IsaTier::X86Sse2 || tier == IsaTier::ArmNeon; };
    const IsaSet cpu = current_core_isa_set();

    const SimdIntKernels &reference = simd_int_kernels_scalar();
    std::mt19937 rng{777};
    int ran = 0;

    for (const IsaTier tier : tiers) {
        const SimdIntKernels *table = simd_int_kernels_for(tier);
        if (table == nullptr) {
            continue; // this build has no variant for that tier
        }
        if (!baseline(tier) && !cpu.contains(required_extensions(tier))) {
            std::printf("  skipping %s: this CPU does not have it\n", table->name);
            continue;
        }
        ++ran;
        std::printf("  testing %s\n", table->name);

        constexpr int pad = 64; // guard elements on both sides; a variant that writes outside its range disturbs them
        for (int trial = 0; trial < 4000; ++trial) {
            const usize n = static_cast<usize>(rng() % 300);
            const usize offset = static_cast<usize>(rng() % 40); // alignment of the range start
            std::vector<i16> base(n + pad * 2 + 64);
            for (i16 &v : base) {
                v = static_cast<i16>(static_cast<int>(rng() % 65536) - 32768); // the full i16 range, not only the values the UI uses
            }
            i16 *p = base.data() + pad + offset;

            const i16 floor = static_cast<i16>(static_cast<int>(rng() % 65536) - 32768);
            check(table->max_i16(p, n, floor) == reference.max_i16(p, n, floor), "max_i16 matches the scalar reference");

            std::vector<i16> expected = base;
            std::vector<i16> actual = base;
            const i16 value = static_cast<i16>(static_cast<int>(rng() % 65536) - 32768);
            reference.raise_i16(expected.data() + pad + offset, n, value);
            table->raise_i16(actual.data() + pad + offset, n, value);
            check(expected == actual, "raise_i16 matches the scalar reference and writes nothing outside its range");
        }
        // The extremes, where a signed/unsigned mix-up in a variant would show.
        {
            std::vector<i16> v(70, i16{-32768});
            v[37] = 32767;
            check(table->max_i16(v.data(), v.size(), -32768) == 32767, "max of the full range, extreme at an odd position");
            check(table->max_i16(v.data(), 0, -5) == -5, "an empty range returns the floor");
            check(table->max_i16(v.data(), 36, -32768) == -32768, "the max is not read past the range");
        }
    }
    check(ran >= 1, "at least the scalar reference ran");

    // Dispatch follows the ISA scope; the baseline needs none.
    {
        const SimdIntKernels &unscoped = simd_int_kernels();
        std::printf("  unscoped dispatch: %s\n", unscoped.name);
#if defined(__x86_64__) || defined(_M_X64)
        check(unscoped.tier == IsaTier::X86Sse2, "x86-64 without a scope uses the SSE2 baseline");
        for (const IsaTier wide : {IsaTier::X86Avx2, IsaTier::X86Avx512}) {
            if (!IsaScope::can_enter(required_extensions(wide))) {
                continue;
            }
            IsaScope scope(required_extensions(wide));
            if (scope.valid()) {
                check(simd_int_kernels().tier == wide, "inside a scope that asked for a wider tier, that tier runs");
            }
        }
        check(simd_int_kernels().tier == IsaTier::X86Sse2, "back to the baseline once the scope ends");
#elif defined(__aarch64__) || defined(_M_ARM64)
        check(unscoped.tier == IsaTier::ArmNeon, "AArch64 uses the NEON baseline");
#endif
    }

    // Optional: how long a typical call takes per tier, at the row lengths the UI's draw-ordering grid works with.
    if (std::getenv("SIMDINT_BENCH") != nullptr) {
        std::printf("\n  ns per call (max_i16 / raise_i16), best of 5 runs:\n  %-8s", "len");
        for (const IsaTier tier : tiers) {
            const SimdIntKernels *t = simd_int_kernels_for(tier);
            if (t != nullptr && (baseline(tier) || cpu.contains(required_extensions(tier)))) {
                std::printf(" %14s", t->name);
            }
        }
        std::printf("\n");
        for (const usize n : {8u, 16u, 32u, 64u, 128u, 512u, 2048u}) {
            std::vector<i16> data(n + 64, 3);
            std::printf("  %-8zu", n);
            for (const IsaTier tier : tiers) {
                const SimdIntKernels *t = simd_int_kernels_for(tier);
                if (t == nullptr || !(baseline(tier) || cpu.contains(required_extensions(tier)))) {
                    continue;
                }
                double best_max = 1e30, best_raise = 1e30;
                for (int run = 0; run < 5; ++run) {
                    constexpr int iterations = 400000;
                    volatile i16 sink = 0;
                    auto start = std::chrono::steady_clock::now();
                    for (int it = 0; it < iterations; ++it) {
                        sink = t->max_i16(data.data() + (it & 7), n, -1);
                    }
                    best_max = std::min(best_max, std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - start).count() / iterations);
                    start = std::chrono::steady_clock::now();
                    for (int it = 0; it < iterations; ++it) {
                        t->raise_i16(data.data() + (it & 7), n, static_cast<i16>(it & 1));
                    }
                    best_raise = std::min(best_raise, std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - start).count() / iterations);
                    (void)sink;
                }
                std::printf("   %5.1f /%5.1f ", best_max, best_raise);
            }
            std::printf("\n");
        }
    }

    if (failures != 0) {
        std::fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    std::puts("SimdIntTest passed");
    return 0;
}
