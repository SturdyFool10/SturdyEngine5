#pragma once

#include <Foundation/Cpu/IsaSet.hpp>
#include <Foundation/Types.hpp>

// Integer array kernels with one variant per instruction-set tier, all bit-identical to the scalar reference (see SimdIntKernels.inl).
//
// Which variant runs follows the same contract as SimdMath: a wider tier is chosen only inside an active Cpu::IsaScope that asked for it
// (the scope pins the thread to cores that have the instructions, which matters on hybrid CPUs). The baseline instruction set of the
// architecture, SSE2 on x86-64 and NEON on AArch64, needs no scope: the build already assumes it.
//
// A scope costs an allocation and two affinity changes, so it is meant to be held for the lifetime of a worker thread, not opened per call.
// Resolve the table once (per frame, per batch) and call through it; never call `simd_int_kernels()` per element.

namespace SFT::Foundation::Cpu {

    struct SimdIntKernels {
        /// The tier this table is written for.
        IsaTier tier;
        const char *name;
        /// Largest of `floor` and `p[0..n)`.
        i16 (*max_i16)(const i16 *p, usize n, i16 floor) noexcept;
        /// `p[i] = max(p[i], value)` for `i` in `[0, n)`.
        void (*raise_i16)(i16 *p, usize n, i16 value) noexcept;
    };

    /// The table for the calling thread's active ISA scope: the widest tier the scope allows and this build contains a variant for, never
    /// below the architecture's baseline (or scalar, where the architecture has none).
    [[nodiscard]] const SimdIntKernels &simd_int_kernels() noexcept;

    /// The scalar reference, always available.
    [[nodiscard]] const SimdIntKernels &simd_int_kernels_scalar() noexcept;

    /// The table written for `tier`, or null if this build has no variant for it (a tier of another architecture, or one not implemented).
    /// A non-null table is not necessarily runnable here: check the CPU (`current_core_isa_set().contains(required_extensions(tier))`)
    /// before calling anything above the baseline. Meant for tests and benchmarks that compare tiers.
    [[nodiscard]] const SimdIntKernels *simd_int_kernels_for(IsaTier tier) noexcept;

} // namespace SFT::Foundation::Cpu
