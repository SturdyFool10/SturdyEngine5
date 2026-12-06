#pragma once

#include <cstddef>
#include <span>
#include <string_view>

namespace SFT::Core {

    /// Microsoft's DirectX 12 Agility SDK runtime (`D3D12Core.dll`, and `d3d12SDKLayers.dll` for the debug layer) as embedded into the engine at
    /// build time. Empty on every platform that does not need it, and when the build could not fetch or embed it (see
    /// `sturdy_configure_bundled_agility` in cmake/SturdyShaders.cmake), in which case `unavailable_reason` says why. The D3D12 backend writes the
    /// files to a per-user cache and asks the runtime for a device factory from there (D3D12/RHI/D3D12AgilitySdk.cpp).
    struct BundledAgility {
        /// Names the pinned release; part of the directory the files are extracted to, so two releases never share one.
        std::string_view version;
        /// The `D3D12_SDK_VERSION` the embedded runtime was built for (621 for Agility SDK 1.621); it must match for the runtime to be accepted.
        unsigned sdk_version = 0;
        std::span<const std::byte> d3d12_core;
        std::span<const std::byte> d3d12_sdk_layers;
        /// Why nothing is embedded; empty when something is.
        std::string_view unavailable_reason;

        [[nodiscard]] bool available() const noexcept { return sdk_version != 0 && !d3d12_core.empty(); }
    };

    /// The embedded Agility SDK runtime; defined by the generated `BundledAgilityEmbed.cpp`.
    [[nodiscard]] BundledAgility bundled_agility() noexcept;

} // namespace SFT::Core
