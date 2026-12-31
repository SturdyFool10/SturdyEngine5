#pragma once

#include <Foundation/Half.hpp>
#include <Foundation/Types.hpp>
#include <Foundation/Wide.hpp>

#include <bit>
#include <type_traits>

// What has to be true of the host for Foundation's numeric types to be copied into a GPU buffer as-is and read by the matching shader types
// in `Shaders/sturdy_common.slang` (`i8`..`u64`, `f16`..`f64`, `b8`, `u128`, `i128`, `u256`, `i256`, `f128`, `f256`). Every point is checked at
// compile time, so a host that breaks one fails to build here instead of producing garbage on the GPU.
//
//  * Little-endian. Every GPU the engine targets is, and the shader types describe 128/256-bit values as little-endian 32-bit words (word 0 is
//    the lowest). A big-endian host would have to swap bytes on the way in and out; none is supported.
//  * Sizes and alignments are fixed (below). `u128`/`i128` are 16-byte aligned on every host that has `__int128`, which is what `uint4` needs in
//    std430. In std140 (uniform buffers) an array's stride rounds up to 16 bytes, so `f256` (`double x[4]`) and arrays of scalars do not match
//    their host layout there; put them in storage buffers, or pad.
//  * IEEE 754 binary32/binary64 with the same byte order as integers (no mixed-endian doubles), so a `f32`/`f64` is the shader's `float`/`double`
//    bit for bit. `f16` is binary16 by construction (`Half.hpp`), and `f128`/`f256` are plain `f64` pairs/quads.
//  * `b8` is one byte holding 0 or 1. Shaders read it as a `u8` (`b8_value`); a shader `bool` is not a buffer type.
//
// What a shader needs from the device: 8/16-bit integers and `f16` in buffers need the 8/16-bit storage features, `i64`/`u64`/`f64` need
// `shaderInt64`/`shaderFloat64`. The shader helpers `unpack_f16x2` / `pack_f16x2` read and write `f16` pairs through a plain `u32` instead, and
// `u64_from_words` / `u64_words` do the same for 64-bit integers, for devices or targets (WGSL) without those features.

namespace SFT::Foundation {

    inline constexpr bool host_is_little_endian = std::endian::native == std::endian::little;
    static_assert(host_is_little_endian, "GPU-shared numeric types are laid out little-endian; a big-endian host is not supported.");

    namespace Detail {
        /// The host's `f32`/`f64` have the IEEE bit patterns the GPU uses (and the same byte order as integers).
        [[nodiscard]] consteval bool ieee_bit_patterns_match() noexcept {
            return std::bit_cast<u32>(1.0f) == 0x3F800000u && std::bit_cast<u32>(-2.0f) == 0xC0000000u &&
                   std::bit_cast<u64>(1.0) == 0x3FF0000000000000ull && std::bit_cast<u64>(-2.0) == 0xC000000000000000ull;
        }
        static_assert(ieee_bit_patterns_match());
    } // namespace Detail

    /// A type that can be written to a GPU buffer by copying its bytes.
    template <class T>
    concept ShaderShareable = is_trivially_copyable_v<T> && is_standard_layout_v<T>;

    static_assert(sizeof(i8) == 1 && alignof(i8) == 1 && ShaderShareable<i8>);
    static_assert(sizeof(u8) == 1 && alignof(u8) == 1 && ShaderShareable<u8>);
    static_assert(sizeof(b8) == 1 && alignof(b8) == 1 && ShaderShareable<b8>);
    static_assert(sizeof(i16) == 2 && alignof(i16) == 2 && ShaderShareable<i16>);
    static_assert(sizeof(u16) == 2 && alignof(u16) == 2 && ShaderShareable<u16>);
    static_assert(sizeof(f16) == 2 && alignof(f16) == 2 && ShaderShareable<f16>);
    static_assert(sizeof(i32) == 4 && alignof(i32) == 4 && ShaderShareable<i32>);
    static_assert(sizeof(u32) == 4 && alignof(u32) == 4 && ShaderShareable<u32>);
    static_assert(sizeof(f32) == 4 && alignof(f32) == 4 && ShaderShareable<f32>);
    static_assert(sizeof(i64) == 8 && alignof(i64) == 8 && ShaderShareable<i64>);
    static_assert(sizeof(u64) == 8 && alignof(u64) == 8 && ShaderShareable<u64>);
    static_assert(sizeof(f64) == 8 && alignof(f64) == 8 && ShaderShareable<f64>);
    static_assert(sizeof(i128) == 16 && alignof(i128) == 16 && ShaderShareable<i128>);
    static_assert(sizeof(u128) == 16 && alignof(u128) == 16 && ShaderShareable<u128>);
    static_assert(sizeof(f128) == 16 && alignof(f128) == 8 && ShaderShareable<f128>);
    static_assert(sizeof(i256) == 32 && alignof(i256) == 16 && ShaderShareable<i256>);
    static_assert(sizeof(u256) == 32 && alignof(u256) == 16 && ShaderShareable<u256>);
    static_assert(sizeof(f256) == 32 && alignof(f256) == 8 && ShaderShareable<f256>);

    /// `usize`/`isize` are as wide as the host's pointers; shaders have the 64-bit forms. A 32-bit host's values still fit, but the buffer
    /// layout would be 4 bytes, so convert to `u64`/`i64` before sharing them.
    static_assert(sizeof(usize) == 8, "usize/isize are shared with shaders as 64-bit; convert on 32-bit hosts.");

} // namespace SFT::Foundation
