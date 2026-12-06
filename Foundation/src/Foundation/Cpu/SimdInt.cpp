// @pre
#include <Foundation/Cpu/SimdInt.hpp>

#include <Foundation/Cpu/IsaScope.hpp>
// @code

#include "SimdIntKernels.inl"

namespace SFT::Foundation::Cpu {

    namespace {

        namespace k = sturdy_simdint;

        // The kernels take the engine's i16/usize, which are exactly int16_t/size_t.
        static_assert(sizeof(i16) == sizeof(int16_t) && sizeof(usize) == sizeof(size_t));

        i16 max_scalar(const i16 *p, usize n, i16 floor) noexcept { return k::max_i16_scalar(p, n, floor); }
        void raise_scalar(i16 *p, usize n, i16 value) noexcept { k::raise_i16_scalar(p, n, value); }

        constexpr SimdIntKernels scalar_table{IsaTier::Scalar, "scalar", max_scalar, raise_scalar};

#if defined(STURDY_SIMDINT_X86)
        i16 max_sse2(const i16 *p, usize n, i16 floor) noexcept { return k::max_i16_sse2(p, n, floor); }
        void raise_sse2(i16 *p, usize n, i16 value) noexcept { k::raise_i16_sse2(p, n, value); }
        i16 max_avx2(const i16 *p, usize n, i16 floor) noexcept { return k::max_i16_avx2(p, n, floor); }
        void raise_avx2(i16 *p, usize n, i16 value) noexcept { k::raise_i16_avx2(p, n, value); }
        i16 max_avx512(const i16 *p, usize n, i16 floor) noexcept { return k::max_i16_avx512(p, n, floor); }
        void raise_avx512(i16 *p, usize n, i16 value) noexcept { k::raise_i16_avx512(p, n, value); }

        constexpr SimdIntKernels sse2_table{IsaTier::X86Sse2, "sse2", max_sse2, raise_sse2};
        constexpr SimdIntKernels avx2_table{IsaTier::X86Avx2, "avx2", max_avx2, raise_avx2};
        constexpr SimdIntKernels avx512_table{IsaTier::X86Avx512, "avx512", max_avx512, raise_avx512};
#elif defined(STURDY_SIMDINT_ARM64)
        i16 max_neon(const i16 *p, usize n, i16 floor) noexcept { return k::max_i16_neon(p, n, floor); }
        void raise_neon(i16 *p, usize n, i16 value) noexcept { k::raise_i16_neon(p, n, value); }

        constexpr SimdIntKernels neon_table{IsaTier::ArmNeon, "neon", max_neon, raise_neon};
#elif defined(STURDY_SIMDINT_RISCV64)
        i16 max_rvv(const i16 *p, usize n, i16 floor) noexcept { return k::max_i16_rvv(p, n, floor); }
        void raise_rvv(i16 *p, usize n, i16 value) noexcept { k::raise_i16_rvv(p, n, value); }

        constexpr SimdIntKernels rvv_table{IsaTier::RiscvV, "rvv", max_rvv, raise_rvv};
#endif

    } // namespace

    const SimdIntKernels &simd_int_kernels_scalar() noexcept { return scalar_table; }

    const SimdIntKernels *simd_int_kernels_for(IsaTier tier) noexcept {
        switch (tier) {
            case IsaTier::Scalar:
                return &scalar_table;
#if defined(STURDY_SIMDINT_X86)
            case IsaTier::X86Sse2:
                return &sse2_table;
            case IsaTier::X86Avx2:
                return &avx2_table;
            case IsaTier::X86Avx512:
                return &avx512_table;
#elif defined(STURDY_SIMDINT_ARM64)
            case IsaTier::ArmNeon:
                return &neon_table;
#elif defined(STURDY_SIMDINT_RISCV64)
            case IsaTier::RiscvV:
                return &rvv_table;
#endif
            default:
                return nullptr; // AVX (no 256-bit integer lanes, so nothing to gain over SSE2 here), SVE2 (not implemented), other architectures
        }
    }

    const SimdIntKernels &simd_int_kernels() noexcept {
#if defined(STURDY_SIMDINT_X86)
        switch (best_tier(current_isa_requirements())) {
            case IsaTier::X86Avx512:
                return avx512_table;
            case IsaTier::X86Avx2:
                return avx2_table;
            default:
                return sse2_table; // the baseline of x86-64: always runnable
        }
#elif defined(STURDY_SIMDINT_ARM64)
        return neon_table; // the baseline of AArch64
#elif defined(STURDY_SIMDINT_RISCV64)
        if (current_isa_requirements().contains(required_extensions(IsaTier::RiscvV))) {
            return rvv_table;
        }
        return scalar_table;
#else
        return scalar_table;
#endif
    }

} // namespace SFT::Foundation::Cpu
