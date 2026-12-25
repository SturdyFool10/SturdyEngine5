#pragma region Imports
#if defined(__clang__)
#pragma clang diagnostic ignored "-Wmissing-designated-field-initializers"
#endif
#include "volk.h"
#include <vk_mem_alloc.h>

#include <algorithm>
#include <format>
#include <string>
#include <vector>
#pragma endregion

#include <Foundation/Foundation.hpp>

#include <Core/Vulkan/VulkanAllocator.hpp>
#include <Core/Vulkan/VulkanBackend.hpp>
#include <Core/Vulkan/VulkanDevice.hpp>
#include <Core/Vulkan/VulkanPhysicalDevice.hpp>
#include <Core/Vulkan/Rhi/VulkanRhiBridge.hpp>
#include <RHI/RHI.hpp>

#include <tracy/Tracy.hpp>

namespace SFT::Core::Vulkan {

    namespace rhi = SFT::RHI;

    namespace {

        [[nodiscard]] const char *fault_address_type_name(VkDeviceFaultAddressTypeEXT type) noexcept {
            switch (type) {
                case VK_DEVICE_FAULT_ADDRESS_TYPE_NONE_EXT: return "none";
                case VK_DEVICE_FAULT_ADDRESS_TYPE_READ_INVALID_EXT: return "invalid read";
                case VK_DEVICE_FAULT_ADDRESS_TYPE_WRITE_INVALID_EXT: return "invalid write";
                case VK_DEVICE_FAULT_ADDRESS_TYPE_EXECUTE_INVALID_EXT: return "invalid execute";
                case VK_DEVICE_FAULT_ADDRESS_TYPE_INSTRUCTION_POINTER_UNKNOWN_EXT: return "instruction pointer, unknown";
                case VK_DEVICE_FAULT_ADDRESS_TYPE_INSTRUCTION_POINTER_INVALID_EXT: return "instruction pointer, invalid";
                case VK_DEVICE_FAULT_ADDRESS_TYPE_INSTRUCTION_POINTER_FAULT_EXT: return "instruction pointer, fault";
                default: return "unknown";
            }
        }

    } // namespace

    rhi::RhiExpected<rhi::MemoryReport> VulkanRhiDeviceBridge::memory_report() const {
        ZoneScopedN("VulkanRhiDeviceBridge::memory_report");
        if (allocator_ == nullptr || !allocator_->is_valid()) {
            return rhi::rhi_error(rhi::RhiErrorCode::OperationFailed, "memory_report: the device is not ready.");
        }
        return allocator_->report();
    }

    rhi::RhiExpected<rhi::MemoryBudget> VulkanRhiDeviceBridge::memory_budget() const {
        ZoneScopedN("VulkanRhiDeviceBridge::memory_budget");
        if (physical_device_ == nullptr || allocator_ == nullptr || allocator_->vk_handle() == VK_NULL_HANDLE) {
            return rhi::rhi_error(rhi::RhiErrorCode::OperationFailed, "memory_budget: the device is not ready.");
        }
        const VkPhysicalDeviceMemoryProperties &properties = physical_device_->memory_properties();
        // VMA answers in every case: with VK_EXT_memory_budget enabled (the device enables it when present, and the allocator is created
        // with its flag) the numbers are the operating system's; without it VMA reports its own accounting and a conservative budget.
        VmaBudget budgets[VK_MAX_MEMORY_HEAPS]{};
        vmaGetHeapBudgets(allocator_->vk_handle(), budgets);

        rhi::MemoryBudget result;
        result.measured = backend_ != nullptr && backend_->memory_budget_enabled();
        result.heaps.reserve(properties.memoryHeapCount);
        for (u32 heap = 0; heap < properties.memoryHeapCount && heap < VK_MAX_MEMORY_HEAPS; ++heap) {
            const u64 size = properties.memoryHeaps[heap].size;
            result.heaps.push_back(rhi::MemoryHeapBudget{
                .size_bytes = size,
                .budget_bytes = result.measured ? std::min<u64>(budgets[heap].budget, size) : size,
                .usage_bytes = budgets[heap].usage,
                .device_local = (properties.memoryHeaps[heap].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) != 0,
            });
        }
        return result;
    }

    std::string VulkanRhiDeviceBridge::device_lost_report() noexcept {
        ZoneScopedN("VulkanRhiDeviceBridge::device_lost_report");
        if (backend_ == nullptr || !backend_->device_fault_enabled() || logical_device_ == nullptr || vkGetDeviceFaultInfoEXT == nullptr) {
            return {};
        }
        try {
            // Two calls, as the extension defines it: the first asks how many address and vendor records there are, the second fills them.
            VkDeviceFaultCountsEXT counts{.sType = VK_STRUCTURE_TYPE_DEVICE_FAULT_COUNTS_EXT};
            const VkResult counted = vkGetDeviceFaultInfoEXT(logical_device_->vk_handle(), &counts, nullptr);
            if (counted != VK_SUCCESS && counted != VK_INCOMPLETE) {
                return {};
            }
            std::vector<VkDeviceFaultAddressInfoEXT> addresses(counts.addressInfoCount);
            std::vector<VkDeviceFaultVendorInfoEXT> vendors(counts.vendorInfoCount);
            counts.vendorBinarySize = 0; // the opaque vendor crash dump is not requested
            VkDeviceFaultInfoEXT info{.sType = VK_STRUCTURE_TYPE_DEVICE_FAULT_INFO_EXT};
            info.pAddressInfos = addresses.empty() ? nullptr : addresses.data();
            info.pVendorInfos = vendors.empty() ? nullptr : vendors.data();
            info.pVendorBinaryData = nullptr;
            const VkResult fetched = vkGetDeviceFaultInfoEXT(logical_device_->vk_handle(), &counts, &info);
            if (fetched != VK_SUCCESS && fetched != VK_INCOMPLETE) {
                return {};
            }

            std::string report = std::format("Vulkan device fault: {}", info.description[0] != '\0' ? info.description : "(no description)");
            for (u32 i = 0; i < counts.addressInfoCount; ++i) {
                const VkDeviceFaultAddressInfoEXT &a = addresses[i];
                report += std::format("\n  {} at 0x{:016X} (within {} bytes)", fault_address_type_name(a.addressType), a.reportedAddress,
                                      a.addressPrecision);
            }
            for (u32 i = 0; i < counts.vendorInfoCount; ++i) {
                report += std::format("\n  vendor: {} (code 0x{:X}, data 0x{:X})", vendors[i].description, vendors[i].vendorFaultCode,
                                      vendors[i].vendorFaultData);
            }
            return report;
        } catch (...) {
            return {};
        }
    }

} // namespace SFT::Core::Vulkan
