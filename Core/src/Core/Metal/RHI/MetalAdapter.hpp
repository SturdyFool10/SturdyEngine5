#pragma once

#include <Foundation/Foundation.hpp>

#include <RHI/Backend.hpp>

namespace SFT::Core::Metal {

    /// Returns this backend's registration entry, for `RHI::BackendRegistry`.
    ///
    /// The Metal backend is experimental: it was written without access to Apple hardware and has never been compiled or run (see
    /// plans/metal-backend.md). It is compiled only with `STURDY_ENABLE_METAL` on macOS.
    ///
    /// @return Returns the current backend registration value.
    /// @note This function does not throw exceptions.
    [[nodiscard]] RHI::BackendRegistration metal_backend_registration() noexcept;

} // namespace SFT::Core::Metal
