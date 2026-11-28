#pragma once

#include <RHI/HandlePool.hpp>

namespace SFT::Core::Vulkan {

    /// The Vulkan RHI's handle tables are the shared lock-free generational pool (`RHI/HandlePool.hpp`): a lookup takes no lock and writes
    /// nothing shared, which matters because every bound resource of every draw is looked up, from every recording thread.
    template <typename HandleT, typename Stored>
    using VulkanRhiResourcePool = RHI::HandlePool<HandleT, Stored>;

} // namespace SFT::Core::Vulkan
