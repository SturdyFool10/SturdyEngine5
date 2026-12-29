
#pragma region Imports
#if defined(__clang__)
#pragma clang diagnostic ignored "-Wmissing-designated-field-initializers"
#endif
#include "volk.h"
#if defined(__clang__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wnullability-extension"
#pragma clang diagnostic ignored "-Wnullability-completeness"
#pragma clang diagnostic ignored "-Wmissing-field-initializers"
#endif
#include <vk_mem_alloc.h>
#if defined(__clang__)
#pragma clang diagnostic pop
#endif
#include <algorithm>
#include <utility>
#include <vector>
#pragma endregion

#include <Foundation/Foundation.hpp>

#include <Core/Vulkan/VulkanAllocator.hpp>
#include <Core/Vulkan/VulkanDevice.hpp>
#include <Core/Vulkan/VulkanImage.hpp>
#include <Core/Vulkan/Rhi/VulkanRhiBridge.hpp>
#include <Core/Vulkan/VulkanRhiConvert.hpp>
#include <RHI/RHI.hpp>

#include <tracy/Tracy.hpp>

using std::span;
using std::vector;

namespace SFT::Core::Vulkan {

    namespace rhi = SFT::RHI;

    /// Creates a texture from the supplied parameters.
    ///
    /// @param desc Description of the resource or operation to perform.
    ///
    /// @return Returns the value alternative on success; the error alternative describes why the operation failed.
    /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
    VkImageCreateInfo VulkanRhiDeviceBridge::texture_image_info(const rhi::TextureDesc &desc, vector<u32> &concurrent_families) const {
        VkExtent3D extent{desc.extent.width, desc.extent.height, 1};
        u32 array_layers = 1;
        if (desc.dimension == rhi::TextureDimension::Dim3D) {
            extent.depth = desc.extent.depth_or_layers;
        } else {
            array_layers = desc.extent.depth_or_layers;
        }


        VkImageCreateFlags create_flags = 0;
        if (desc.dimension == rhi::TextureDimension::Dim2D && array_layers >= 6 && array_layers % 6 == 0 &&
            extent.width == extent.height) {
            create_flags |= VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT;
        }
        if (desc.dimension == rhi::TextureDimension::Dim3D) {
            create_flags |= VK_IMAGE_CREATE_2D_ARRAY_COMPATIBLE_BIT;
        }


        concurrent_families.clear();
        for (const rhi::QueueClass queue_class : desc.concurrent_queue_classes) {
            const u32 family = queue_family_for_lane(rhi::QueueLane{queue_class, 0});
            if (family != VK_QUEUE_FAMILY_IGNORED &&
                !Foundation::iter(concurrent_families).any([family](u32 existing) { return existing == family; })) {
                concurrent_families.push_back(family);
            }
        }
        const bool use_concurrent = concurrent_families.size() > 1;

        VkImageCreateInfo image_info{
            .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
            .flags = create_flags,
            .imageType = to_vk(desc.dimension),
            .format = to_vk(desc.format),
            .extent = extent,
            .mipLevels = desc.mip_levels,
            .arrayLayers = array_layers,
            .samples = to_vk(desc.samples),
            .tiling = VK_IMAGE_TILING_OPTIMAL,
            .usage = to_vk(desc.usage),
            .sharingMode = use_concurrent ? VK_SHARING_MODE_CONCURRENT : VK_SHARING_MODE_EXCLUSIVE,
            .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
        };
        if (use_concurrent) {
            image_info.queueFamilyIndexCount = static_cast<u32>(concurrent_families.size());
            image_info.pQueueFamilyIndices = concurrent_families.data();
        }
        return image_info;
    }

    rhi::RhiExpected<rhi::TextureHandle> VulkanRhiDeviceBridge::create_texture(const rhi::TextureDesc &desc) {
        ZoneScopedN("VulkanRhiDeviceBridge::create_texture");
        if (allocator_ == nullptr || logical_device_ == nullptr) {
            return device_not_ready<rhi::TextureHandle>("create_texture");
        }
        vector<u32> concurrent_families;
        const VkImageCreateInfo image_info = texture_image_info(desc, concurrent_families);
        const bool transient_attachment = rhi::has_any(desc.usage, rhi::TextureUsage::TransientAttachment);
        const VmaAllocationCreateInfo alloc_info{
            .usage = transient_attachment ? VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE : VMA_MEMORY_USAGE_AUTO,


            .preferredFlags = transient_attachment ? VK_MEMORY_PROPERTY_LAZILY_ALLOCATED_BIT : 0u,
        };

        auto image = allocator_->create_image(logical_device_->vk_handle(), image_info, alloc_info);
        if (!image) {
            return rhi_error_from_graphics(image.error());
        }

        const bool shared_with_upload_queue = image_info.sharingMode == VK_SHARING_MODE_CONCURRENT && upload_queue_ != nullptr &&
                                              Foundation::iter(concurrent_families).any([this](u32 family) { return family == upload_queue_->family_index(); });
        return textures_.insert(TextureRecord{std::move(*image), desc.format, to_vk(desc.samples), shared_with_upload_queue});
    }

    rhi::RhiExpected<rhi::MemoryHeapHandle> VulkanRhiDeviceBridge::create_memory_heap(span<const rhi::TextureDesc> members, const char *label) {
        ZoneScopedN("VulkanRhiDeviceBridge::create_memory_heap");
        if (allocator_ == nullptr || logical_device_ == nullptr) {
            return device_not_ready<rhi::MemoryHeapHandle>("create_memory_heap");
        }
        if (members.empty()) {
            return rhi::rhi_error(rhi::RhiErrorCode::InvalidArgument, "create_memory_heap: a heap needs at least one member texture description.");
        }
        // The block must satisfy every member: the largest size and alignment, and only memory types all of them accept.
        VkMemoryRequirements combined{.size = 0, .alignment = 1, .memoryTypeBits = ~0u};
        for (const rhi::TextureDesc &member : members) {
            vector<u32> families;
            const VkImageCreateInfo info = texture_image_info(member, families);
            auto probe = VulkanImage::create(logical_device_->vk_handle(), info); // an image with no memory, only to ask what it needs
            if (!probe) {
                return rhi_error_from_graphics(probe.error());
            }
            const VkMemoryRequirements need = probe->memory_requirements();
            combined.size = std::max(combined.size, need.size);
            combined.alignment = std::max(combined.alignment, need.alignment);
            combined.memoryTypeBits &= need.memoryTypeBits;
        }
        if (combined.memoryTypeBits == 0) {
            return rhi::rhi_error(rhi::RhiErrorCode::Unsupported, "create_memory_heap: the member textures have no memory type in common.");
        }
        // Raw memory requirements carry no buffer/image usage, so VMA's AUTO usages cannot choose a type; ask for device-local memory by flags.
        const VmaAllocationCreateInfo alloc_info{.preferredFlags = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT};
        VmaAllocation allocation = VK_NULL_HANDLE;
        if (const VkResult result = vmaAllocateMemory(allocator_->vk_handle(), &combined, &alloc_info, &allocation, nullptr); result != VK_SUCCESS) {
            return rhi::rhi_error(result == VK_ERROR_OUT_OF_DEVICE_MEMORY || result == VK_ERROR_OUT_OF_HOST_MEMORY ? rhi::RhiErrorCode::OutOfMemory : rhi::RhiErrorCode::OperationFailed,
                                  "create_memory_heap: vmaAllocateMemory of " + std::to_string(combined.size) + " bytes failed (VkResult " + std::to_string(static_cast<int>(result)) + ").");
        }
        if (label != nullptr) {
            vmaSetAllocationName(allocator_->vk_handle(), allocation, label);
        }
        VmaAllocationInfo heap_info{};
        vmaGetAllocationInfo(allocator_->vk_handle(), allocation, &heap_info);
        // Registered so the heap is counted and, if its owner never frees it, freed with the device.
        RHI::AllocationTracker::Lease lease = allocator_->tracker().track(
            RHI::AllocationKind::MemoryHeap, heap_info.size, true, label != nullptr ? std::string(label) : std::string(),
            [vma = allocator_->vk_handle(), allocation] { vmaFreeMemory(vma, allocation); });
        return memory_heaps_.insert(MemoryHeapRecord{allocator_->vk_handle(), allocation, std::move(lease)});
    }

    rhi::RhiExpected<rhi::TextureHandle> VulkanRhiDeviceBridge::create_placed_texture(rhi::MemoryHeapHandle heap, const rhi::TextureDesc &desc) {
        ZoneScopedN("VulkanRhiDeviceBridge::create_placed_texture");
        if (allocator_ == nullptr || logical_device_ == nullptr) {
            return device_not_ready<rhi::TextureHandle>("create_placed_texture");
        }
        MemoryHeapRecord *record = memory_heaps_.find(heap);
        if (record == nullptr) {
            return rhi::rhi_error(rhi::RhiErrorCode::InvalidArgument, "create_placed_texture: unknown memory heap handle.");
        }
        vector<u32> families;
        const VkImageCreateInfo info = texture_image_info(desc, families);
        auto image = VulkanImage::create(logical_device_->vk_handle(), info); // owns the VkImage, not the memory (the heap does)
        if (!image) {
            return rhi_error_from_graphics(image.error());
        }
        const VkMemoryRequirements need = image->memory_requirements();
        VmaAllocationInfo heap_info{};
        vmaGetAllocationInfo(record->allocator, record->allocation, &heap_info);
        if (need.size > heap_info.size || (need.memoryTypeBits & (1u << heap_info.memoryType)) == 0) {
            return rhi::rhi_error(rhi::RhiErrorCode::InvalidArgument,
                                  "create_placed_texture: the texture needs " + std::to_string(need.size) + " bytes (memory types 0x" + std::to_string(need.memoryTypeBits) +
                                      ") but the heap holds " + std::to_string(heap_info.size) + " bytes of memory type " + std::to_string(heap_info.memoryType) + "; list its description in create_memory_heap.");
        }
        if (const VkResult result = vmaBindImageMemory(record->allocator, record->allocation, image->vk_handle()); result != VK_SUCCESS) {
            return rhi::rhi_error(rhi::RhiErrorCode::OperationFailed, "create_placed_texture: vmaBindImageMemory failed (VkResult " + std::to_string(static_cast<int>(result)) + ").");
        }
        return textures_.insert(TextureRecord{std::move(*image), desc.format, to_vk(desc.samples)});
    }

    void VulkanRhiDeviceBridge::destroy_memory_heap(rhi::MemoryHeapHandle heap) noexcept {
        ZoneScopedN("VulkanRhiDeviceBridge::destroy_memory_heap");
        memory_heaps_.erase(heap);
    }

    /// Destroys the texture identified by the supplied parameters.
    ///
    /// @param handle Handle identifying the target object or resource.
    ///
    /// @return Returns the value produced by the operation.
    /// @note This function does not throw exceptions.
    void VulkanRhiDeviceBridge::destroy_texture(rhi::TextureHandle handle) noexcept {
        ZoneScopedN("VulkanRhiDeviceBridge::destroy_texture");
        // A queued write may still be copying into it.
        if (const TextureRecord *record = textures_.find(handle)) {
            settle_uploads_to_image(record->image.vk_handle());
        }
        textures_.erase(handle);
    }

    /// Creates a texture view from the supplied parameters.
    ///
    /// @param desc Description of the resource or operation to perform.
    ///
    /// @return Returns the value alternative on success; the error alternative describes why the operation failed.
    /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
    /// @note Error/status alternatives explicitly produced by this implementation include `RhiErrorCode::InvalidArgument`.
    rhi::RhiExpected<rhi::TextureViewHandle> VulkanRhiDeviceBridge::create_texture_view(const rhi::TextureViewDesc &desc) {
        ZoneScopedN("VulkanRhiDeviceBridge::create_texture_view");
        if (logical_device_ == nullptr) {
            return device_not_ready<rhi::TextureViewHandle>("create_texture_view");
        }

        TextureRecord *record = textures_.find(desc.texture);
        if (record == nullptr) {
            return rhi::rhi_error(rhi::RhiErrorCode::InvalidArgument, "create_texture_view: unknown texture handle.");
        }

        const rhi::Format view_format = desc.format == rhi::Format::Undefined ? record->format : desc.format;
        const VkImageViewCreateInfo view_info{
            .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
            .image = record->image.vk_handle(),
            .viewType = to_vk(desc.view_type),
            .format = to_vk(view_format),
            .components = {
                VK_COMPONENT_SWIZZLE_IDENTITY,
                VK_COMPONENT_SWIZZLE_IDENTITY,
                VK_COMPONENT_SWIZZLE_IDENTITY,
                VK_COMPONENT_SWIZZLE_IDENTITY,
            },
            .subresourceRange = {
                .aspectMask = aspect_for_format(view_format),
                .baseMipLevel = desc.base_mip_level,
                .levelCount = desc.mip_level_count,
                .baseArrayLayer = desc.base_array_layer,
                .layerCount = desc.array_layer_count,
            },
        };

        auto view = VulkanImageView::create(logical_device_->vk_handle(), view_info);
        if (!view) {
            return rhi_error_from_graphics(view.error());
        }

        view->set_samples(record->samples);
        return texture_views_.insert(std::move(*view));
    }

    /// Destroys the texture view identified by the supplied parameters.
    ///
    /// @param handle Handle identifying the target object or resource.
    ///
    /// @return Returns the value produced by the operation.
    /// @note This function does not throw exceptions.
    void VulkanRhiDeviceBridge::destroy_texture_view(rhi::TextureViewHandle handle) noexcept {
        ZoneScopedN("VulkanRhiDeviceBridge::destroy_texture_view");
        texture_views_.erase(handle);
    }

} // namespace SFT::Core::Vulkan
