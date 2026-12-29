// Rust <-> SturdyEngine 5 shim for devices that compute without a window. See src/compute.rs.
#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>

#include <rust/cxx.h>

#include <Core/ComputeContext.hpp>

namespace sturdy_rs::compute {

    /// `Core::ComputeContext`: a graphics device with no window, owned by whoever holds the `UniquePtr`.
    using ComputeContext = SFT::Core::ComputeContext;

    struct ComputeThreading;

    /// Makes a device through backend `backend` (0 Auto, 1 Vulkan, 2 D3D12, 3 Metal, 4 WebGPU) on the GPU with this physical device id (empty: the
    /// backend's best). Null, with the reason in `message`, if it could not.
    std::unique_ptr<ComputeContext> open_compute(std::uint8_t backend, rust::Str physical_device_id, rust::String &message);
    /// The device's `RHI::RhiDevice*` as an integer (the bridges of the RHI own that type), 0 if there is none.
    std::size_t compute_rhi_device(ComputeContext &context) noexcept;
    ComputeThreading compute_threading(const ComputeContext &context) noexcept;
    rust::String compute_adapter_name(const ComputeContext &context);
    void compute_wait_idle(ComputeContext &context) noexcept;

} // namespace sturdy_rs::compute
