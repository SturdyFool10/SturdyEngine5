#pragma once

#include <Audio/Edit.hpp>
#include <Audio/Source.hpp>

#include <Foundation/Foundation.hpp>

#include <expected>
#include <filesystem>
#include <string>

/// Whole-file and whole-sound operations as one set of entry points, so every front end (the C ABI, the Rust bindings, tools) runs the same code with the same
/// argument checks: reading what a file is, listing the formats this build handles, and applying an editing operation chosen by number.
namespace SFT::Audio {

    /// What a file is, without decoding it: codec, channels, sample rate, length, layout, tags, markers and loop region, as JSON.
    [[nodiscard]] std::expected<std::string, UString> probe_file_json(const std::filesystem::path &path);

    /// The formats this build can write and read: `{"encoders":[{"format":3,"name":"FLAC","extension":".flac"}...],"decoder_extensions":[...]}`.
    [[nodiscard]] std::string formats_json();

    /// The editing operations by number (the same numbers as the C ABI's `SturdyAudioEditOp`). `a` and `b` are the operation's parameters:
    ///  0 slice seconds [a, b)       1 remove seconds [a, b)     2 reverse                 3 gain a dB             4 fade in over a s       5 fade out over a s
    ///  6 normalize peak to a dBFS   7 normalize to a LUFS (b: ceiling dBFS, 0 = -1)       8 remove DC
    ///  9 trim silence below a dBFS (0 = -60), keeping b ms (0 = 10)     10 convert to a channels     11 convert to a Hz      12 change speed by a
    /// 13 time stretch to a x the length     14 pitch shift a semitones     15 pan (balance a, -1..1)     16 repeat a times
    /// 17 mid/side encode    18 mid/side decode    19 quantize to a bits (dither when b is non-zero)
    inline constexpr u32 edit_operation_count = 20;
    [[nodiscard]] std::expected<std::shared_ptr<SampleBuffer>, UString> apply_edit(const SampleBuffer &buffer, u32 operation, f64 a, f64 b);

} // namespace SFT::Audio
