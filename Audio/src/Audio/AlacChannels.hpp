#pragma once

#include <Foundation/Foundation.hpp>

#include <array>
#include <optional>

namespace SFT::Audio::detail {

    /// ALAC stores 1-8 channels in Apple's layout order (C; L R; C L R; C L R Cs; C L R Ls Rs; C L R Ls Rs LFE; C L R Ls Rs Cs LFE;
    /// C Lc Rc L R Ls Rs LFE), the engine uses WAVE_FORMAT_EXTENSIBLE order (FL FR FC LFE BL BR ...). `destination[i]` is where ALAC channel `i`
    /// sits in WAVE order, and `wave_mask` is the speaker mask that describes the layout. Shared by the decoder and the encoder.
    struct AlacChannelMap {
        u32 wave_mask = 0;
        std::array<u8, 8> destination{};
    };

    [[nodiscard]] inline std::optional<AlacChannelMap> alac_channel_map(u32 channels) {
        switch (channels) {
            case 1: return AlacChannelMap{0x4, {0}};
            case 2: return AlacChannelMap{0x3, {0, 1}};
            case 3: return AlacChannelMap{0x7, {2, 0, 1}};                 // C L R
            case 4: return AlacChannelMap{0x107, {2, 0, 1, 3}};            // C L R Cs
            case 5: return AlacChannelMap{0x37, {2, 0, 1, 3, 4}};          // C L R Ls Rs
            case 6: return AlacChannelMap{0x3F, {2, 0, 1, 4, 5, 3}};       // C L R Ls Rs LFE
            case 7: return AlacChannelMap{0x13F, {2, 0, 1, 4, 5, 6, 3}};   // C L R Ls Rs Cs LFE
            case 8: return AlacChannelMap{0xFF, {2, 6, 7, 0, 1, 4, 5, 3}}; // C Lc Rc L R Ls Rs LFE
            default: return std::nullopt;
        }
    }

} // namespace SFT::Audio::detail
