#pragma once

#include <RHI/RHI.hpp>

namespace SFT::Core {

    /// Enumerates physical GPUs across every graphics backend compiled into Core.
    /// Every backend compiled into this build, registered in priority order: what the engine can ask to create an instance of.
    [[nodiscard]] RHI::BackendRegistry make_backend_registry();

    [[nodiscard]] RHI::GpuInventory enumerate_gpu_inventory(const RHI::InstanceDesc &instance_desc);

} // namespace SFT::Core
