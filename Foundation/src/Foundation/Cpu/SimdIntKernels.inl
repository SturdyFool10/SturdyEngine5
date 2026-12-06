// Integer array kernels, one implementation per instruction-set tier, all bit-identical to the scalar reference.
//
// Included inside `SimdInt.cpp` (and, for compile checks of targets that cannot be run here, on its own). It depends only on <stddef.h> and
// <stdint.h> plus the architecture's intrinsic header, never on the engine's headers, so a cross-compile with `--target=aarch64-...` or
// `--target=riscv64-...` and `-ffreestanding` can check the NEON and RVV variants on any machine.
//
// Kernels:
//   max_i16(p, n, floor)    largest of `floor` and p[0..n)
//   raise_i16(p, n, value)  p[i] = max(p[i], value) for i in [0, n)
//
// Rules every variant follows (they are what make the tiers interchangeable):
//   * integer arithmetic only: no rounding, no fused operations, so results cannot differ between tiers or machines;
//   * unaligned loads and stores, any `n` including 0, no read or write outside [p, p + n);
//   * a variant exists only where its instructions do: x86 variants are `[[gnu::target]]` functions that must be called only after the
//     tier has been checked (see SimdInt.cpp); the baseline variant of an architecture needs no check.

#include <stddef.h>
#include <stdint.h>

// x86-64 only: the SSE2 variant is the baseline and must be assumed, which 32-bit x86 does not guarantee.
#if defined(__x86_64__) || defined(_M_X64)
    #define STURDY_SIMDINT_X86 1
    #include <immintrin.h>
#elif defined(__aarch64__) || defined(_M_ARM64)
    #define STURDY_SIMDINT_ARM64 1
    #include <arm_neon.h>
#elif defined(__riscv) && (__riscv_xlen == 64)
    // Not gated on __riscv_v_intrinsic: that macro exists only when the whole file is compiled with the vector extension, which would let
    // the compiler use it anywhere in the file and break cores without it. The RVV kernels below carry their own target attribute instead.
    #define STURDY_SIMDINT_RISCV64 1
    #include <riscv_vector.h>
#endif

namespace sturdy_simdint {

    // ─── Scalar reference ─────────────────────────────────────────────────────────────────────────────────────────────────────────────────

    // Written so that no compiler turns it into vector code: this is the definition the other variants are tested against, and the code
    // that runs when nothing else is allowed.
#if defined(__clang__)
    #define STURDY_SIMDINT_NO_VECTORIZE _Pragma("clang loop vectorize(disable) interleave(disable) unroll(disable)")
#else
    #define STURDY_SIMDINT_NO_VECTORIZE
#endif

    inline int16_t max_i16_scalar(const int16_t *p, size_t n, int16_t floor) noexcept {
        int16_t best = floor;
        STURDY_SIMDINT_NO_VECTORIZE
        for (size_t i = 0; i < n; ++i) {
            best = p[i] > best ? p[i] : best;
        }
        return best;
    }

    inline void raise_i16_scalar(int16_t *p, size_t n, int16_t value) noexcept {
        STURDY_SIMDINT_NO_VECTORIZE
        for (size_t i = 0; i < n; ++i) {
            p[i] = p[i] > value ? p[i] : value;
        }
    }

#if defined(STURDY_SIMDINT_X86)

    // ─── x86: SSE2 (baseline of every x86-64 target; no feature check needed) ─────────────────────────────────────────────────────────────

    inline int16_t reduce_max_epi16_128(__m128i v) noexcept {
        v = _mm_max_epi16(v, _mm_shuffle_epi32(v, _MM_SHUFFLE(1, 0, 3, 2)));
        v = _mm_max_epi16(v, _mm_shuffle_epi32(v, _MM_SHUFFLE(2, 3, 0, 1)));
        v = _mm_max_epi16(v, _mm_srli_epi32(v, 16));
        return static_cast<int16_t>(_mm_cvtsi128_si32(v));
    }

    inline int16_t max_i16_sse2(const int16_t *p, size_t n, int16_t floor) noexcept {
        __m128i acc = _mm_set1_epi16(floor);
        size_t i = 0;
        for (; i + 8 <= n; i += 8) {
            acc = _mm_max_epi16(acc, _mm_loadu_si128(reinterpret_cast<const __m128i *>(p + i)));
        }
        int16_t best = reduce_max_epi16_128(acc);
        for (; i < n; ++i) {
            best = p[i] > best ? p[i] : best;
        }
        return best;
    }

    inline void raise_i16_sse2(int16_t *p, size_t n, int16_t value) noexcept {
        const __m128i v = _mm_set1_epi16(value);
        size_t i = 0;
        for (; i + 8 <= n; i += 8) {
            __m128i *q = reinterpret_cast<__m128i *>(p + i);
            _mm_storeu_si128(q, _mm_max_epi16(_mm_loadu_si128(q), v));
        }
        for (; i < n; ++i) {
            p[i] = p[i] > value ? p[i] : value;
        }
    }

    // ─── x86: AVX2 (256-bit integer lanes) ────────────────────────────────────────────────────────────────────────────────────────────────

    [[gnu::target("avx2")]] inline int16_t max_i16_avx2(const int16_t *p, size_t n, int16_t floor) noexcept {
        __m256i acc = _mm256_set1_epi16(floor);
        size_t i = 0;
        for (; i + 16 <= n; i += 16) {
            acc = _mm256_max_epi16(acc, _mm256_loadu_si256(reinterpret_cast<const __m256i *>(p + i)));
        }
        // A remaining 8..15 elements go through a 128-bit step before the scalar tail.
        __m128i low = _mm_max_epi16(_mm256_castsi256_si128(acc), _mm256_extracti128_si256(acc, 1));
        if (i + 8 <= n) {
            low = _mm_max_epi16(low, _mm_loadu_si128(reinterpret_cast<const __m128i *>(p + i)));
            i += 8;
        }
        int16_t best = reduce_max_epi16_128(low);
        for (; i < n; ++i) {
            best = p[i] > best ? p[i] : best;
        }
        return best;
    }

    [[gnu::target("avx2")]] inline void raise_i16_avx2(int16_t *p, size_t n, int16_t value) noexcept {
        const __m256i v = _mm256_set1_epi16(value);
        size_t i = 0;
        for (; i + 16 <= n; i += 16) {
            __m256i *q = reinterpret_cast<__m256i *>(p + i);
            _mm256_storeu_si256(q, _mm256_max_epi16(_mm256_loadu_si256(q), v));
        }
        if (i + 8 <= n) {
            __m128i *q = reinterpret_cast<__m128i *>(p + i);
            _mm_storeu_si128(q, _mm_max_epi16(_mm_loadu_si128(q), _mm256_castsi256_si128(v)));
            i += 8;
        }
        for (; i < n; ++i) {
            p[i] = p[i] > value ? p[i] : value;
        }
    }

    // ─── x86: AVX-512 (F + BW for 16-bit lanes, VL for the narrow reduction; masked tails, no scalar loop) ───────────────────────────────

    [[gnu::target("avx512f,avx512bw,avx512vl")]] inline int16_t max_i16_avx512(const int16_t *p, size_t n, int16_t floor) noexcept {
        __m512i acc = _mm512_set1_epi16(floor);
        size_t i = 0;
        for (; i + 32 <= n; i += 32) {
            acc = _mm512_max_epi16(acc, _mm512_loadu_si512(p + i));
        }
        if (i < n) {
            // Masked-off lanes keep `floor`, which cannot raise the maximum, and are never read from memory.
            const __mmask32 tail = static_cast<__mmask32>((uint64_t{1} << (n - i)) - 1);
            acc = _mm512_max_epi16(acc, _mm512_mask_loadu_epi16(_mm512_set1_epi16(floor), tail, p + i));
        }
        const __m256i half = _mm256_max_epi16(_mm512_castsi512_si256(acc), _mm512_extracti64x4_epi64(acc, 1));
        return reduce_max_epi16_128(_mm_max_epi16(_mm256_castsi256_si128(half), _mm256_extracti128_si256(half, 1)));
    }

    [[gnu::target("avx512f,avx512bw,avx512vl")]] inline void raise_i16_avx512(int16_t *p, size_t n, int16_t value) noexcept {
        const __m512i v = _mm512_set1_epi16(value);
        size_t i = 0;
        for (; i + 32 <= n; i += 32) {
            _mm512_storeu_si512(p + i, _mm512_max_epi16(_mm512_loadu_si512(p + i), v));
        }
        if (i < n) {
            const __mmask32 tail = static_cast<__mmask32>((uint64_t{1} << (n - i)) - 1);
            _mm512_mask_storeu_epi16(p + i, tail, _mm512_max_epi16(_mm512_maskz_loadu_epi16(tail, p + i), v));
        }
    }

#endif // STURDY_SIMDINT_X86

#if defined(STURDY_SIMDINT_ARM64)

    // ─── ARM64: NEON (baseline of every AArch64 target; no feature check needed) ──────────────────────────────────────────────────────────

    inline int16_t max_i16_neon(const int16_t *p, size_t n, int16_t floor) noexcept {
        int16x8_t acc = vdupq_n_s16(floor);
        size_t i = 0;
        for (; i + 8 <= n; i += 8) {
            acc = vmaxq_s16(acc, vld1q_s16(p + i));
        }
        int16_t best = vmaxvq_s16(acc);
        for (; i < n; ++i) {
            best = p[i] > best ? p[i] : best;
        }
        return best;
    }

    inline void raise_i16_neon(int16_t *p, size_t n, int16_t value) noexcept {
        const int16x8_t v = vdupq_n_s16(value);
        size_t i = 0;
        for (; i + 8 <= n; i += 8) {
            vst1q_s16(p + i, vmaxq_s16(vld1q_s16(p + i), v));
        }
        for (; i < n; ++i) {
            p[i] = p[i] > value ? p[i] : value;
        }
    }

#endif // STURDY_SIMDINT_ARM64

#if defined(STURDY_SIMDINT_RISCV64)

    // ─── RISC-V: RVV 1.0 (vector-length agnostic: `vsetvl` decides how much each pass takes, and the tail needs no special case) ──────────

    [[gnu::target("arch=+v")]] inline int16_t max_i16_rvv(const int16_t *p, size_t n, int16_t floor) noexcept {
        const size_t full = __riscv_vsetvlmax_e16m1();
        vint16m1_t acc = __riscv_vmv_s_x_i16m1(floor, full);
        for (size_t i = 0; i < n;) {
            const size_t vl = __riscv_vsetvl_e16m1(n - i);
            acc = __riscv_vredmax_vs_i16m1_i16m1(__riscv_vle16_v_i16m1(p + i, vl), acc, vl);
            i += vl;
        }
        return __riscv_vmv_x_s_i16m1_i16(acc);
    }

    [[gnu::target("arch=+v")]] inline void raise_i16_rvv(int16_t *p, size_t n, int16_t value) noexcept {
        for (size_t i = 0; i < n;) {
            const size_t vl = __riscv_vsetvl_e16m1(n - i);
            __riscv_vse16_v_i16m1(p + i, __riscv_vmax_vx_i16m1(__riscv_vle16_v_i16m1(p + i, vl), value, vl), vl);
            i += vl;
        }
    }

#endif // STURDY_SIMDINT_RISCV64

} // namespace sturdy_simdint
