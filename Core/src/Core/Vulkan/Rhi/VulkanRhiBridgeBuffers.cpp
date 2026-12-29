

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
#include <cstddef>
#include <mutex>
#include <span>
#include <utility>
#pragma endregion

#include <Foundation/Foundation.hpp>

#include <Core/GraphicsBackendError.hpp>
#include <Core/Vulkan/VulkanAllocator.hpp>
#include <Core/Vulkan/VulkanBuffer.hpp>
#include <Core/Vulkan/VulkanCommandBuffer.hpp>
#include <Core/Vulkan/VulkanCommandPool.hpp>
#include <Core/Vulkan/VulkanDevice.hpp>
#include <Core/Vulkan/VulkanQueue.hpp>
#include <Core/Vulkan/Rhi/VulkanRhiBridge.hpp>

#include <algorithm>
#include <cstdlib>
#include <Core/Vulkan/VulkanHostVisibleMemory.hpp>
#include <Core/Vulkan/VulkanRhiConvert.hpp>
#include <Core/Vulkan/VulkanSync.hpp>
#include <RHI/RHI.hpp>

#include <tracy/Tracy.hpp>

using std::span;

namespace SFT::Core::Vulkan {

    namespace rhi = SFT::RHI;

    /// Creates a buffer from the supplied parameters.
    ///
    /// @param desc Description of the resource or operation to perform.
    ///
    /// @return Returns the value alternative on success; the error alternative describes why the operation failed.
    /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
    rhi::RhiExpected<rhi::BufferHandle> VulkanRhiDeviceBridge::create_buffer(const rhi::BufferDesc &desc) {
        ZoneScopedN("VulkanRhiDeviceBridge::create_buffer");
        if (allocator_ == nullptr || logical_device_ == nullptr) {
            return device_not_ready<rhi::BufferHandle>("create_buffer");
        }

        // Buffers are used from several queue families (staged uploads on the transfer queue, dispatches on the async compute queue, draws on
        // graphics), so with more than one family they are CONCURRENT: no ownership transfers, and no cost for buffers on any driver.
        const bool concurrent = buffer_sharing_families_.size() > 1;
        const VkBufferCreateInfo buffer_info{
            .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
            .size = static_cast<VkDeviceSize>(desc.size),
            .usage = to_vk(desc.usage),
            .sharingMode = concurrent ? VK_SHARING_MODE_CONCURRENT : VK_SHARING_MODE_EXCLUSIVE,
            .queueFamilyIndexCount = concurrent ? static_cast<u32>(buffer_sharing_families_.size()) : 0u,
            .pQueueFamilyIndices = concurrent ? buffer_sharing_families_.data() : nullptr,
        };
        const rhi::HostVisibleDeviceMemory fast_host_memory = host_visible_device_memory();
        const VmaMapping mapping = to_vma(desc.memory);
        VmaAllocationCreateInfo alloc_info{
            .flags = mapping.flags,
            .usage = mapping.usage,
        };
        if (desc.memory == rhi::MemoryLocation::DeviceLocal && !fast_host_memory.usable()) {
            // A small BAR aperture is not worth filling and the driver needs it for itself: without Resizable BAR a device-local buffer stays in
            // plain VRAM and is written through staging, instead of VMA squeezing it into the window.
            alloc_info.flags &= ~(VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_HOST_ACCESS_ALLOW_TRANSFER_INSTEAD_BIT |
                                  VMA_ALLOCATION_CREATE_MAPPED_BIT);
        } else if (desc.memory == rhi::MemoryLocation::HostUpload && fast_host_memory.usable() && rhi::gpu_reads_directly(desc.usage)) {
            // Written by the CPU, read by the GPU every frame (uniforms, vertex data): with Resizable BAR, put it where the GPU reads it fastest.
            // The CPU still only writes it, sequentially, which is what write-combined BAR memory is good at.
            alloc_info.preferredFlags = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
        }

        auto buffer = allocator_->create_buffer(logical_device_->vk_handle(), buffer_info, alloc_info);
        if (!buffer) {
            return rhi_error_from_graphics(buffer.error());
        }

        // Queried once here (rather than on every write_buffer()/map_buffer() call) — see
        // BufferRecord::host_visible's own doc comment for why a DeviceLocal buffer's placement isn't
        // knowable ahead of time (opportunistic Resizable BAR vs. plain device-local fallback).
        // STURDY_RHI_FORCE_STAGED_UPLOADS=1 treats every device-local buffer as unmappable, so the staging path (the only one on a GPU
        // without resizable BAR) can be exercised and tested on a machine that has it.
        static const bool force_staged_uploads = [] {
            const char *value = std::getenv("STURDY_RHI_FORCE_STAGED_UPLOADS");
            return value != nullptr && value[0] != '\0' && value[0] != '0';
        }();
        const bool host_visible = buffer->is_host_visible() && !(force_staged_uploads && desc.memory == rhi::MemoryLocation::DeviceLocal);
        return buffers_.insert(BufferRecord{std::move(*buffer), desc.memory, host_visible});
    }

    /// Destroys the buffer identified by the supplied parameters.
    ///
    /// @param handle Handle identifying the target object or resource.
    ///
    /// @return Returns the value produced by the operation.
    /// @note This function does not throw exceptions.
    void VulkanRhiDeviceBridge::destroy_buffer(rhi::BufferHandle handle) noexcept {
        ZoneScopedN("VulkanRhiDeviceBridge::destroy_buffer");
        // A staged upload may still be writing this buffer on the GPU.
        if (const BufferRecord *record = buffers_.find(handle)) {
            settle_uploads_to(record->buffer.vk_handle());
        }
        buffers_.erase(handle);
    }

    /// Writes buffer to the associated destination.
    ///
    /// @param buffer Buffer used or affected by the operation.
    /// @param offset Offset from the beginning of the relevant range or buffer.
    /// @param data Data consumed or referenced by the operation.
    ///
    /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
    /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
    /// @note Error/status alternatives explicitly produced by this implementation include `RhiErrorCode::InvalidArgument`.
    rhi::RhiResult VulkanRhiDeviceBridge::write_buffer(rhi::BufferHandle buffer, u64 offset, span<const std::byte> data) {
        ZoneScopedN("VulkanRhiDeviceBridge::write_buffer");
        BufferRecord *record = buffers_.find(buffer);
        if (record == nullptr) {
            return rhi::rhi_error(rhi::RhiErrorCode::InvalidArgument, "write_buffer: unknown buffer handle.");
        }

        // A DeviceLocal buffer that opportunistically landed in HOST_VISIBLE memory (Resizable BAR —
        // see VulkanRhiConvert.hpp's to_vma() and BufferRecord::host_visible's own doc comment) writes
        // directly below, exactly like HostUpload, skipping the staging-buffer-and-copy round trip (a
        // fresh buffer allocation, a GPU submit, and a synchronous fence wait) entirely. Only a
        // DeviceLocal buffer that landed in plain device-local memory — always true without Resizable
        // BAR — needs that path.
        if (record->memory == rhi::MemoryLocation::DeviceLocal && !record->host_visible) {
            return upload_via_staging(record->buffer, offset, data);
        }

        if (auto uploaded = record->buffer.upload(data.data(), data.size(), offset); !uploaded) {
            return rhi_error_from_graphics(uploaded.error());
        }
        return {};
    }

    /// Maps buffer for access.
    ///
    /// @param buffer Buffer used or affected by the operation.
    ///
    /// @return Returns the value alternative on success; the error alternative describes why the operation failed.
    /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
    /// @note Error/status alternatives explicitly produced by this implementation include `RhiErrorCode::InvalidArgument`.
    rhi::RhiExpected<span<std::byte>> VulkanRhiDeviceBridge::map_buffer(rhi::BufferHandle buffer) {
        ZoneScopedN("VulkanRhiDeviceBridge::map_buffer");
        BufferRecord *record = buffers_.find(buffer);
        if (record == nullptr) {
            return rhi::rhi_error(rhi::RhiErrorCode::InvalidArgument, "map_buffer: unknown buffer handle.");
        }
        if (record->memory == rhi::MemoryLocation::DeviceLocal) {
            return rhi::rhi_error(rhi::RhiErrorCode::InvalidArgument,
                                  "map_buffer: buffer is DeviceLocal memory, which is not host-mappable.");
        }

        auto mapped = record->buffer.map();
        if (!mapped) {
            return rhi_error_from_graphics(mapped.error());
        }
        return span<std::byte>(static_cast<std::byte *>(*mapped), static_cast<usize>(record->buffer.size()));
    }

    /// Unmaps buffer.
    ///
    /// @param buffer Buffer used or affected by the operation.
    ///
    /// @return Returns the value produced by the operation.
    /// @note This function does not throw exceptions.
    void VulkanRhiDeviceBridge::unmap_buffer(rhi::BufferHandle buffer) noexcept {
        ZoneScopedN("VulkanRhiDeviceBridge::unmap_buffer");
        if (BufferRecord *record = buffers_.find(buffer)) {
            record->buffer.unmap();
        }
    }

    /// Acquires upload resources.
    ///
    /// @return Returns the current acquire upload resources value.
    /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
    VulkanRhiDeviceBridge::UploadResources VulkanRhiDeviceBridge::acquire_upload_resources() {
        ZoneScopedN("VulkanRhiDeviceBridge::acquire_upload_resources");
        {
            auto pool = upload_pool_.lock();
            if (!pool->empty()) {
                UploadResources resources = std::move(pool->back());
                pool->pop_back();
                return resources;
            }
        }
        UploadResources resources{};
        if (auto pool_created = VulkanCommandPool::create(logical_device_->vk_handle(), upload_queue_->family_index());
            pool_created.has_value()) {
            resources.command_pool = std::move(*pool_created);
        }
        if (auto fence = VulkanFence::create(logical_device_->vk_handle()); fence.has_value()) {
            resources.fence = std::move(*fence);
        }
        return resources;
    }

    /// Releases upload resources using the supplied arguments and current state.
    ///
    /// @param resources `resources` value used by the operation.
    ///
    /// @return Returns the value produced by the operation.
    /// @note This function does not throw exceptions.
    void VulkanRhiDeviceBridge::release_upload_resources(UploadResources resources) noexcept {
        ZoneScopedN("VulkanRhiDeviceBridge::release_upload_resources");
        if (!resources.command_pool.is_valid() || !resources.fence.is_valid()) {
            return;
        }
        upload_pool_.lock()->push_back(std::move(resources));
    }

    /// Uploads via staging using the supplied arguments and current state.
    ///
    /// @param destination Destination value or resource.
    /// @param offset Offset from the beginning of the relevant range or buffer.
    /// @param data Data consumed or referenced by the operation.
    ///
    /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
    /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
    /// @note Error/status alternatives explicitly produced by this implementation include `RhiErrorCode::OperationFailed`.
    rhi::RhiResult VulkanRhiDeviceBridge::upload_via_staging(VulkanBuffer &destination, u64 offset, span<const std::byte> data) {
        const StagedRegion region{&destination, offset, data};
        return upload_regions_via_staging(span<const StagedRegion>{&region, 1});
    }

    rhi::RhiResult VulkanRhiDeviceBridge::write_buffers(span<const rhi::BufferWrite> writes) {
        ZoneScopedN("VulkanRhiDeviceBridge::write_buffers");
        vector<StagedRegion> staged;
        for (const rhi::BufferWrite &write : writes) {
            BufferRecord *record = buffers_.find(write.buffer);
            if (record == nullptr) {
                return rhi::rhi_error(rhi::RhiErrorCode::InvalidArgument, "write_buffers: unknown buffer handle.");
            }
            if (write.data.empty()) {
                continue;
            }
            if (record->memory == rhi::MemoryLocation::DeviceLocal && !record->host_visible) {
                staged.push_back(StagedRegion{&record->buffer, write.offset, write.data});
            } else if (auto uploaded = record->buffer.upload(write.data.data(), write.data.size(), write.offset); !uploaded) {
                return rhi_error_from_graphics(uploaded.error());
            }
        }
        if (staged.empty()) {
            return {};
        }
        return upload_regions_via_staging(staged);
    }

    void VulkanRhiDeviceBridge::reclaim_completed_uploads() noexcept {
        if (upload_completed_.load(std::memory_order_relaxed) >= upload_issued_.load(std::memory_order_acquire)) {
            return; // nothing outstanding
        }
        auto state = upload_state_.lock();
        if (state->pending.empty() || !state->timeline.is_valid()) {
            return;
        }
        auto counter = state->timeline.counter_value();
        if (!counter) {
            return;
        }
        upload_completed_.store(*counter, std::memory_order_relaxed);
        for (usize i = 0; i < state->pending.size();) {
            PendingUpload &pending = state->pending[i];
            if (pending.value > *counter) {
                ++i;
                continue;
            }
            pending.command_buffer = VulkanCommandBuffer{}; // free it, then recycle the pool it came from
            if (pending.resources.command_pool.is_valid()) {
                (void)pending.resources.command_pool.reset();
            }
            release_upload_resources(std::move(pending.resources));
            state->pending.erase(state->pending.begin() + static_cast<std::ptrdiff_t>(i)); // staging buffer is destroyed with it
        }
    }

    void VulkanRhiDeviceBridge::settle_uploads_to_image(VkImage image) noexcept {
        if (upload_completed_.load(std::memory_order_relaxed) >= upload_issued_.load(std::memory_order_acquire)) {
            return;
        }
        u64 wait_for = 0;
        {
            auto state = upload_state_.lock();
            for (const PendingUpload &pending : state->pending) {
                if (std::ranges::find(pending.image_destinations, image) != pending.image_destinations.end()) {
                    wait_for = std::max(wait_for, pending.value);
                }
            }
            if (wait_for == 0) {
                return;
            }
            (void)state->timeline.wait(wait_for);
        }
        reclaim_completed_uploads();
    }

    /// Queued first write of a texture: staged, copied on the upload queue, ordered before every later submission by the upload timeline (see
    /// `rhi::RhiDevice::write_texture`).
    rhi::RhiResult VulkanRhiDeviceBridge::write_texture(rhi::TextureHandle handle, span<const rhi::TextureWrite> regions) {
        ZoneScopedN("VulkanRhiDeviceBridge::write_texture");
        TextureRecord *record = textures_.find(handle);
        if (record == nullptr) {
            return rhi::rhi_error(rhi::RhiErrorCode::InvalidArgument, "write_texture: unknown texture handle.");
        }
        if (allocator_ == nullptr || logical_device_ == nullptr || upload_queue_ == nullptr || upload_queue_ == graphics_queue_ ||
            !record->shared_with_upload_queue || rhi::format_has_depth(record->format) || rhi::format_has_stencil(record->format)) {
            return rhi::rhi_error(rhi::RhiErrorCode::Unsupported, "write_texture: needs a color texture shared with a separate upload queue.");
        }
        constexpr u64 kStagingAlignment = 16; // a multiple of every texel block size and of 4, as a buffer-image copy offset must be
        u64 total = 0;
        for (const rhi::TextureWrite &region : regions) {
            total += (region.data.size() + kStagingAlignment - 1) / kStagingAlignment * kStagingAlignment;
        }
        if (total == 0) {
            return {};
        }
        reclaim_completed_uploads();

        UploadResources upload = acquire_upload_resources();
        if (!upload.command_pool.is_valid()) {
            return rhi::rhi_error(rhi::RhiErrorCode::OperationFailed, "write_texture: failed to create a staging command pool.");
        }
        bool submitted_to_gpu = false;
        struct ReleaseGuard {
            VulkanRhiDeviceBridge &bridge;
            UploadResources &resources;
            bool &submitted;
            ~ReleaseGuard() {
                if (!submitted) {
                    (void)resources.command_pool.reset();
                    bridge.release_upload_resources(std::move(resources));
                }
            }
        } release_guard{*this, upload, submitted_to_gpu};

        const VkBufferCreateInfo staging_info{
            .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
            .size = static_cast<VkDeviceSize>(total),
            .usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
            .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
        };
        const VmaAllocationCreateInfo staging_alloc_info{
            .flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT,
            .usage = VMA_MEMORY_USAGE_AUTO,
        };
        auto staging = allocator_->create_buffer(logical_device_->vk_handle(), staging_info, staging_alloc_info, AllocationTag{RHI::AllocationKind::Staging, "texture upload staging"});
        if (!staging) {
            return rhi_error_from_graphics(staging.error());
        }
        vector<VkBufferImageCopy> copies;
        copies.reserve(regions.size());
        u64 cursor = 0;
        for (const rhi::TextureWrite &region : regions) {
            if (region.data.empty()) {
                continue;
            }
            if (auto uploaded = staging->upload(region.data.data(), region.data.size(), cursor); !uploaded) {
                return rhi_error_from_graphics(uploaded.error());
            }
            copies.push_back(VkBufferImageCopy{
                .bufferOffset = cursor,
                .bufferRowLength = 0,   // tightly packed
                .bufferImageHeight = 0,
                .imageSubresource = VkImageSubresourceLayers{.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
                                                             .mipLevel = region.mip_level,
                                                             .baseArrayLayer = region.base_array_layer,
                                                             .layerCount = region.array_layer_count},
                .imageOffset = VkOffset3D{region.offset.x, region.offset.y, region.offset.z},
                .imageExtent = VkExtent3D{region.extent.width, region.extent.height, region.extent.depth_or_layers},
            });
            cursor += (region.data.size() + kStagingAlignment - 1) / kStagingAlignment * kStagingAlignment;
        }

        auto command_buffer = VulkanCommandBuffer::allocate(logical_device_->vk_handle(), upload.command_pool.vk_handle());
        if (!command_buffer) {
            return rhi_error_from_graphics(command_buffer.error());
        }
        if (auto began = command_buffer->begin(VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT); !began) {
            return rhi_error_from_graphics(began.error());
        }
        const VkImageSubresourceRange all{.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT, .baseMipLevel = 0, .levelCount = VK_REMAINING_MIP_LEVELS,
                                          .baseArrayLayer = 0, .layerCount = VK_REMAINING_ARRAY_LAYERS};
        const VkImageMemoryBarrier2 to_transfer{
            .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
            .srcStageMask = VK_PIPELINE_STAGE_2_NONE,
            .srcAccessMask = VK_ACCESS_2_NONE,
            .dstStageMask = VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT,
            .dstAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT,
            .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
            .newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .image = record->image.vk_handle(),
            .subresourceRange = all,
        };
        command_buffer->pipeline_barrier2(span<const VkImageMemoryBarrier2>{&to_transfer, 1});
        command_buffer->copy_buffer_to_image(staging->vk_handle(), record->image.vk_handle(), VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, copies);
        // To the layout shaders sample in. The image is CONCURRENT, so no ownership moves; the semaphore signalled at the end of this submission and
        // waited by every later submission makes the writes visible to whoever samples next.
        const VkImageMemoryBarrier2 to_sampled{
            .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
            .srcStageMask = VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT,
            .srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT,
            .dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
            .dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT,
            .oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
            .newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .image = record->image.vk_handle(),
            .subresourceRange = all,
        };
        command_buffer->pipeline_barrier2(span<const VkImageMemoryBarrier2>{&to_sampled, 1});
        if (auto ended = command_buffer->end(); !ended) {
            return rhi_error_from_graphics(ended.error());
        }

        auto state = upload_state_.lock();
        if (!state->timeline.is_valid()) {
            auto created = VulkanSemaphore::create_timeline(logical_device_->vk_handle(), 0);
            if (!created) {
                return rhi_error_from_graphics(created.error());
            }
            state->timeline = std::move(*created);
            upload_timeline_handle_.store(state->timeline.vk_handle(), std::memory_order_release);
        }
        const u64 value = state->issued + 1;
        const VkSemaphoreSubmitInfo signal = state->timeline.submit_info(VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, value);
        if (auto submitted = upload_queue_->submit(command_buffer->submit_info(), {}, span<const VkSemaphoreSubmitInfo>{&signal, 1}); !submitted) {
            return rhi_error_from_graphics(submitted.error());
        }
        state->issued = value;
        upload_issued_.store(value, std::memory_order_release);
        submitted_to_gpu = true;
        state->pending.push_back(PendingUpload{value, std::move(upload), std::move(*staging), std::move(*command_buffer), {}, {record->image.vk_handle()}});
        return {};
    }

    void VulkanRhiDeviceBridge::settle_uploads_to(VkBuffer buffer) noexcept {
        if (upload_completed_.load(std::memory_order_relaxed) >= upload_issued_.load(std::memory_order_acquire)) {
            return;
        }
        u64 wait_for = 0;
        {
            auto state = upload_state_.lock();
            for (const PendingUpload &pending : state->pending) {
                if (std::ranges::find(pending.destinations, buffer) != pending.destinations.end()) {
                    wait_for = std::max(wait_for, pending.value);
                }
            }
            if (wait_for == 0) {
                return;
            }
            (void)state->timeline.wait(wait_for);
        }
        reclaim_completed_uploads();
    }

    rhi::RhiResult VulkanRhiDeviceBridge::upload_regions_via_staging(span<const StagedRegion> regions) {
        ZoneScopedN("VulkanRhiDeviceBridge::upload_regions_via_staging");
        if (allocator_ == nullptr || logical_device_ == nullptr || upload_queue_ == nullptr) {
            return rhi::rhi_error(rhi::RhiErrorCode::OperationFailed,
                                  "Vulkan RHI bridge cannot stage an upload: device resources are not ready.");
        }
        // Each region starts on a 16-byte boundary of the staging buffer.
        constexpr u64 kStagingAlignment = 16;
        u64 total = 0;
        for (const StagedRegion &region : regions) {
            total += (region.data.size() + kStagingAlignment - 1) / kStagingAlignment * kStagingAlignment;
        }
        if (total == 0) {
            return {};
        }
        reclaim_completed_uploads();

        UploadResources upload = acquire_upload_resources();
        if (!upload.command_pool.is_valid()) {
            return rhi::rhi_error(rhi::RhiErrorCode::OperationFailed, "staged upload: failed to create a staging command pool.");
        }
        // Until the submission succeeds the resources go straight back to the pool; afterwards they belong to the pending upload.
        bool submitted_to_gpu = false;
        struct ReleaseGuard {
            VulkanRhiDeviceBridge &bridge;
            UploadResources &resources;
            bool &submitted;
            ~ReleaseGuard() {
                if (!submitted) {
                    (void)resources.command_pool.reset();
                    bridge.release_upload_resources(std::move(resources));
                }
            }
        } release_guard{*this, upload, submitted_to_gpu};

        const VkBufferCreateInfo staging_info{
            .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
            .size = static_cast<VkDeviceSize>(total),
            .usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
            .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
        };
        const VmaAllocationCreateInfo staging_alloc_info{
            .flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT,
            .usage = VMA_MEMORY_USAGE_AUTO,
        };
        auto staging = allocator_->create_buffer(logical_device_->vk_handle(), staging_info, staging_alloc_info, AllocationTag{RHI::AllocationKind::Staging, "upload staging"});
        if (!staging) {
            return rhi_error_from_graphics(staging.error());
        }
        u64 cursor = 0;
        for (const StagedRegion &region : regions) {
            if (auto uploaded = staging->upload(region.data.data(), region.data.size(), cursor); !uploaded) {
                return rhi_error_from_graphics(uploaded.error());
            }
            cursor += (region.data.size() + kStagingAlignment - 1) / kStagingAlignment * kStagingAlignment;
        }

        auto command_buffer = VulkanCommandBuffer::allocate(logical_device_->vk_handle(), upload.command_pool.vk_handle());
        if (!command_buffer) {
            return rhi_error_from_graphics(command_buffer.error());
        }
        if (auto began = command_buffer->begin(VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT); !began) {
            return rhi_error_from_graphics(began.error());
        }
        cursor = 0;
        vector<VkBuffer> destinations;
        destinations.reserve(regions.size());
        for (const StagedRegion &region : regions) {
            command_buffer->copy_buffer(staging->vk_handle(), region.destination->vk_handle(), region.data.size(), cursor, region.offset);
            destinations.push_back(region.destination->vk_handle());
            cursor += (region.data.size() + kStagingAlignment - 1) / kStagingAlignment * kStagingAlignment;
        }
        if (auto ended = command_buffer->end(); !ended) {
            return rhi_error_from_graphics(ended.error());
        }

        // Submit signalling the next upload value. The value is issued and the submission made under one lock so values reach the
        // semaphore in increasing order whatever the threads do.
        {
            auto state = upload_state_.lock();
            if (!state->timeline.is_valid()) {
                auto created = VulkanSemaphore::create_timeline(logical_device_->vk_handle(), 0);
                if (!created) {
                    return rhi_error_from_graphics(created.error());
                }
                state->timeline = std::move(*created);
                upload_timeline_handle_.store(state->timeline.vk_handle(), std::memory_order_release);
            }
            const u64 value = state->issued + 1;
            const VkSemaphoreSubmitInfo signal = state->timeline.submit_info(VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, value);
            if (auto submitted = upload_queue_->submit(command_buffer->submit_info(), {}, span<const VkSemaphoreSubmitInfo>{&signal, 1});
                !submitted) {
                return rhi_error_from_graphics(submitted.error());
            }
            state->issued = value;
            upload_issued_.store(value, std::memory_order_release);
            submitted_to_gpu = true;
            state->pending.push_back(PendingUpload{value, std::move(upload), std::move(*staging), std::move(*command_buffer), std::move(destinations)});
        }
        return {};
    }

} // namespace SFT::Core::Vulkan

namespace SFT::Core::Vulkan {

    /// How the CPU can reach this device's fast memory; `STURDY_RHI_REBAR=0` makes the engine behave as if it could not (the answer here is
    /// then `None`, so the placement policy and the staging paths agree).
    rhi::HostVisibleDeviceMemory VulkanRhiDeviceBridge::host_visible_device_memory() const noexcept {
        if (physical_device_ == nullptr) {
            return {};
        }
        static const bool disabled = [] {
            const char *value = std::getenv("STURDY_RHI_REBAR");
            return value != nullptr && value[0] == '0';
        }();
        if (disabled) {
            return {};
        }
        return classify_host_visible_device_memory(physical_device_->memory_properties(),
                                                   physical_device_->properties().deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU);
    }

} // namespace SFT::Core::Vulkan
