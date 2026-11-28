#pragma once

#pragma region Imports
#include <atomic>
#include <unordered_map>
#include <utility>
#pragma endregion

#include <Foundation/Foundation.hpp>
#include <RHI/HandlePool.hpp>

namespace SFT::D3D12 {


    template <typename HandleT, typename Stored>
    using D3D12ResourcePool = RHI::HandlePool<HandleT, Stored>;

} // namespace SFT::D3D12
