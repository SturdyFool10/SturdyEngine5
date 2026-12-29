
#pragma region Imports
#if defined(__clang__)
#pragma clang diagnostic ignored "-Wmissing-designated-field-initializers"
#endif
#include "volk.h"
#include <span>
#include <utility>
#include <vector>
#pragma endregion

#include <Foundation/Foundation.hpp>

#include <Core/Vulkan/VulkanDevice.hpp>
#include <Core/Vulkan/VulkanQueue.hpp>
#include <Core/Vulkan/Rhi/VulkanRhiBridge.hpp>
#include <Core/Vulkan/VulkanRhiConvert.hpp>
#include <Core/Vulkan/VulkanSync.hpp>
#include <RHI/RHI.hpp>

#include <tracy/Tracy.hpp>

using std::span;
using std::vector;

namespace SFT::Core::Vulkan {

    namespace rhi = SFT::RHI;

    namespace {

        /// Performs the same queue lane operation for `Vulkan` using the supplied arguments.
        ///
        /// @param lhs Left-hand operand.
        /// @param rhs Right-hand operand.
        ///
        /// @return Returns the boolean result of the operation.
        /// @note This function does not throw exceptions.
        [[nodiscard]] constexpr bool same_queue_lane(rhi::QueueLane lhs, rhi::QueueLane rhs) noexcept {
            return lhs.queue == rhs.queue && lhs.index == rhs.index;
        }

    } // namespace

    /// Submits the requested work.
    ///
    /// @param desc Description of the resource or operation to perform.
    ///
    /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
    /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
    /// @note Error/status alternatives explicitly produced by this implementation include `RhiErrorCode::OperationFailed`, `RhiErrorCode::InvalidArgument`.
    rhi::RhiResult VulkanRhiDeviceBridge::submit(const rhi::SubmitDesc &desc) {
        ZoneScopedN("VulkanRhiDeviceBridge::submit");
        if (graphics_queue_ == nullptr) {
            return rhi::rhi_error(rhi::RhiErrorCode::OperationFailed,
                                  "Vulkan RHI bridge cannot run submit: device resources are not ready.");
        }
        if (auto queue_valid = validate_queue_lane(desc.queue, "submit"); !queue_valid.has_value()) {
            return queue_valid;
        }
        VulkanQueue *queue = queue_for_lane(desc.queue);
        if (queue == nullptr) {
            return rhi::rhi_error(rhi::RhiErrorCode::InvalidArgument, "submit: queue lane is not available.");
        }

        // submit() can run concurrently on several threads (one per window's render thread, plus async compute),
        // so the scratch vectors below are thread_local rather than shared: each calling thread settles into zero
        // heap traffic here after its first few calls, with no cross-thread reuse to make safe.
        thread_local vector<VkCommandBufferSubmitInfo> command_buffers;
        command_buffers.clear();
        command_buffers.reserve(desc.command_buffers.size());
        for (const rhi::CommandBufferHandle handle : desc.command_buffers) {
            CommandBufferRecord *record = command_buffers_.find(handle);
            if (record == nullptr) {
                return rhi::rhi_error(rhi::RhiErrorCode::InvalidArgument, "submit: unknown command buffer handle.");
            }
            if (!same_queue_lane(record->queue, desc.queue)) {
                return rhi::rhi_error(rhi::RhiErrorCode::InvalidArgument,
                                      "submit: command buffer was recorded for a different queue lane than SubmitDesc::queue.");
            }
            command_buffers.push_back(record->command_buffer.submit_info());
        }

        thread_local vector<VkSemaphoreSubmitInfo> waits;
        waits.clear();
        waits.reserve(desc.waits.size() + desc.presented_textures.size());
        for (const rhi::QueueSemaphoreWait &wait : desc.waits) {
            VulkanSemaphore *semaphore = semaphores_.find(wait.semaphore);
            if (semaphore == nullptr) {
                return rhi::rhi_error(rhi::RhiErrorCode::InvalidArgument, "submit: unknown wait semaphore handle.");
            }
            waits.push_back(semaphore->submit_info(to_vk(wait.stages), wait.value));
        }

        // Device-local uploads made without waiting (see UploadState) finish before anything submitted after them runs, on whichever queue.
        if (const u64 issued = upload_issued_.load(std::memory_order_acquire); issued != 0) {
            if (upload_completed_.load(std::memory_order_relaxed) < issued) {
                reclaim_completed_uploads();
            }
            if (upload_completed_.load(std::memory_order_relaxed) < issued) {
                waits.push_back(VkSemaphoreSubmitInfo{
                    .sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO,
                    .semaphore = upload_timeline_handle_.load(std::memory_order_acquire),
                    .value = issued,
                    .stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                });
            }
        }

        thread_local vector<VkSemaphoreSubmitInfo> signals;
        signals.clear();
        signals.reserve(desc.signals.size() + desc.presented_textures.size());
        for (const rhi::QueueSemaphoreSignal &signal : desc.signals) {
            VulkanSemaphore *semaphore = semaphores_.find(signal.semaphore);
            if (semaphore == nullptr) {
                return rhi::rhi_error(rhi::RhiErrorCode::InvalidArgument, "submit: unknown signal semaphore handle.");
            }
            signals.push_back(semaphore->submit_info(to_vk(signal.stages), signal.value));
        }

        for (const rhi::SurfaceTexture &texture : desc.presented_textures) {
            SwapchainRecord *swapchain = swapchains_.find(texture.swapchain);
            if (swapchain == nullptr) {
                return rhi::rhi_error(rhi::RhiErrorCode::InvalidArgument,
                                      "submit: presented texture references an unknown swapchain.");
            }
            if (texture.image_index >= swapchain->image_available_signal_indices.size() ||
                texture.image_index >= swapchain->render_finished_semaphores.size()) {
                return rhi::rhi_error(rhi::RhiErrorCode::InvalidArgument,
                                      "submit: presented texture image index is out of range.");
            }
            const u32 image_available_index = swapchain->image_available_signal_indices[texture.image_index];
            if (image_available_index >= swapchain->image_available_semaphores.size()) {
                return rhi::rhi_error(rhi::RhiErrorCode::InvalidArgument,
                                      "submit: presented texture's acquisition semaphore slot is out of range.");
            }
            if ((desc.flags & rhi::SubmitFlags::PresentSignalOnly) == rhi::SubmitFlags::None) {
                waits.push_back(swapchain->image_available_semaphores[image_available_index].submit_info(
                    VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, 0));
            }

            if ((desc.flags & rhi::SubmitFlags::PresentWaitOnly) == rhi::SubmitFlags::None) {
                const VkPipelineStageFlags2 render_complete_stage = swapchain->is_composition_present()
                    ? VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT
                    : VK_PIPELINE_STAGE_2_ALL_GRAPHICS_BIT;
                signals.push_back(swapchain->render_finished_semaphores[texture.image_index].submit_info(
                    render_complete_stage, 0));
            }
        }

        VkFence fence = VK_NULL_HANDLE;
        if (desc.fence.is_valid()) {
            VulkanFence *record = fences_.find(desc.fence);
            if (record == nullptr) {
                return rhi::rhi_error(rhi::RhiErrorCode::InvalidArgument, "submit: unknown fence handle.");
            }
            fence = record->vk_handle();
        }

        const VkSubmitInfo2 submit_info{
            .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2,
            .waitSemaphoreInfoCount = static_cast<u32>(waits.size()),
            .pWaitSemaphoreInfos = waits.empty() ? nullptr : waits.data(),
            .commandBufferInfoCount = static_cast<u32>(command_buffers.size()),
            .pCommandBufferInfos = command_buffers.empty() ? nullptr : command_buffers.data(),
            .signalSemaphoreInfoCount = static_cast<u32>(signals.size()),
            .pSignalSemaphoreInfos = signals.empty() ? nullptr : signals.data(),
        };

        if (auto submitted = queue->submit(span{&submit_info, 1}, fence); !submitted) {
            return rhi_error_from_graphics(submitted.error());
        }
        return {};
    }

    /// Creates a semaphore from the supplied parameters.
    ///
    /// @param desc Description of the resource or operation to perform.
    ///
    /// @return Returns the value alternative on success; the error alternative describes why the operation failed.
    /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
    rhi::RhiExpected<rhi::SemaphoreHandle> VulkanRhiDeviceBridge::create_semaphore(const rhi::SemaphoreDesc &desc) {
        ZoneScopedN("VulkanRhiDeviceBridge::create_semaphore");
        if (logical_device_ == nullptr) {
            return device_not_ready<rhi::SemaphoreHandle>("create_semaphore");
        }
        auto semaphore = VulkanSemaphore::create_timeline(logical_device_->vk_handle(), desc.initial_value);
        if (!semaphore) {
            return rhi_error_from_graphics(semaphore.error());
        }
        return semaphores_.insert(std::move(*semaphore));
    }

    /// Destroys the semaphore identified by the supplied parameters.
    ///
    /// @param handle Handle identifying the target object or resource.
    ///
    /// @return Returns the value produced by the operation.
    /// @note This function does not throw exceptions.
    void VulkanRhiDeviceBridge::destroy_semaphore(rhi::SemaphoreHandle handle) noexcept {
        ZoneScopedN("VulkanRhiDeviceBridge::destroy_semaphore");
        semaphores_.erase(handle);
    }

    /// Performs the semaphore value operation for `Vulkan` using the supplied arguments.
    ///
    /// @param handle Handle identifying the target object or resource.
    ///
    /// @return Returns the value alternative on success; the error alternative describes why the operation failed.
    /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
    /// @note Error/status alternatives explicitly produced by this implementation include `RhiErrorCode::InvalidArgument`.
    rhi::RhiExpected<u64> VulkanRhiDeviceBridge::semaphore_value(rhi::SemaphoreHandle handle) const {
        ZoneScopedN("VulkanRhiDeviceBridge::semaphore_value");
        const VulkanSemaphore *semaphore = semaphores_.find(handle);
        if (semaphore == nullptr) {
            return rhi::rhi_error(rhi::RhiErrorCode::InvalidArgument, "semaphore_value: unknown semaphore handle.");
        }
        auto value = semaphore->counter_value();
        if (!value) {
            return rhi_error_from_graphics(value.error());
        }
        return *value;
    }

    /// Waits for semaphore to complete.
    ///
    /// @param handle Handle identifying the target object or resource.
    /// @param value Value consumed by the operation.
    /// @param timeout_ns Maximum amount of time to wait before giving up.
    ///
    /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
    /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
    /// @note Error/status alternatives explicitly produced by this implementation include `RhiErrorCode::InvalidArgument`.
    rhi::RhiResult VulkanRhiDeviceBridge::wait_semaphore(rhi::SemaphoreHandle handle, u64 value, u64 timeout_ns) {
        ZoneScopedN("VulkanRhiDeviceBridge::wait_semaphore");
        VulkanSemaphore *semaphore = semaphores_.find(handle);
        if (semaphore == nullptr) {
            return rhi::rhi_error(rhi::RhiErrorCode::InvalidArgument, "wait_semaphore: unknown semaphore handle.");
        }
        if (auto waited = semaphore->wait(value, timeout_ns); !waited) {
            return rhi_error_from_graphics(waited.error());
        }
        return {};
    }

    /// Signals semaphore.
    ///
    /// @param handle Handle identifying the target object or resource.
    /// @param value Value consumed by the operation.
    ///
    /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
    /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
    /// @note Error/status alternatives explicitly produced by this implementation include `RhiErrorCode::InvalidArgument`.
    rhi::RhiResult VulkanRhiDeviceBridge::signal_semaphore(rhi::SemaphoreHandle handle, u64 value) {
        ZoneScopedN("VulkanRhiDeviceBridge::signal_semaphore");
        VulkanSemaphore *semaphore = semaphores_.find(handle);
        if (semaphore == nullptr) {
            return rhi::rhi_error(rhi::RhiErrorCode::InvalidArgument, "signal_semaphore: unknown semaphore handle.");
        }
        if (auto signaled = semaphore->signal(value); !signaled) {
            return rhi_error_from_graphics(signaled.error());
        }
        return {};
    }

    /// Creates a fence from the supplied parameters.
    ///
    /// @param desc Description of the resource or operation to perform.
    ///
    /// @return Returns the value alternative on success; the error alternative describes why the operation failed.
    /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
    rhi::RhiExpected<rhi::FenceHandle> VulkanRhiDeviceBridge::create_fence(const rhi::FenceDesc &desc) {
        ZoneScopedN("VulkanRhiDeviceBridge::create_fence");
        if (logical_device_ == nullptr) {
            return device_not_ready<rhi::FenceHandle>("create_fence");
        }
        auto fence = VulkanFence::create(logical_device_->vk_handle(), desc.signaled);
        if (!fence) {
            return rhi_error_from_graphics(fence.error());
        }
        return fences_.insert(std::move(*fence));
    }

    /// Destroys the fence identified by the supplied parameters.
    ///
    /// @param handle Handle identifying the target object or resource.
    ///
    /// @return Returns the value produced by the operation.
    /// @note This function does not throw exceptions.
    void VulkanRhiDeviceBridge::destroy_fence(rhi::FenceHandle handle) noexcept {
        ZoneScopedN("VulkanRhiDeviceBridge::destroy_fence");
        fences_.erase(handle);
    }

    /// Waits for fences to complete.
    ///
    /// @param fences Fence used or affected by the operation.
    /// @param wait_all `wait_all` value used by the operation.
    /// @param timeout_ns Maximum amount of time to wait before giving up.
    ///
    /// @return Returns the value alternative on success; the error alternative describes why the operation failed.
    /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
    /// @note Error/status alternatives explicitly produced by this implementation include `RhiErrorCode::OperationFailed`, `RhiErrorCode::InvalidArgument`.
    rhi::RhiExpected<bool> VulkanRhiDeviceBridge::wait_fences(span<const rhi::FenceHandle> fences, bool wait_all, u64 timeout_ns) {
        ZoneScopedN("VulkanRhiDeviceBridge::wait_fences");
        if (logical_device_ == nullptr) {
            return rhi::rhi_error(rhi::RhiErrorCode::OperationFailed,
                                  "Vulkan RHI bridge cannot run wait_fences: device resources are not ready.");
        }
        vector<VkFence> vk_fences;
        vk_fences.reserve(fences.size());
        for (const rhi::FenceHandle handle : fences) {
            VulkanFence *fence = fences_.find(handle);
            if (fence == nullptr) {
                return rhi::rhi_error(rhi::RhiErrorCode::InvalidArgument, "wait_fences: unknown fence handle.");
            }
            vk_fences.push_back(fence->vk_handle());
        }
        const VkResult result = vkWaitForFences(logical_device_->vk_handle(), static_cast<u32>(vk_fences.size()),
                                                vk_fences.data(), wait_all ? VK_TRUE : VK_FALSE, timeout_ns);
        if (result == VK_TIMEOUT) {
            return false;
        }
        if (result != VK_SUCCESS) {
            // A lost device has to reach the recovery path as a lost device, not as an anonymous failure.
            return rhi::rhi_error(result == VK_ERROR_DEVICE_LOST ? rhi::RhiErrorCode::DeviceLost
                                  : result == VK_ERROR_OUT_OF_HOST_MEMORY || result == VK_ERROR_OUT_OF_DEVICE_MEMORY
                                      ? rhi::RhiErrorCode::OutOfMemory
                                      : rhi::RhiErrorCode::OperationFailed,
                                  "wait_fences: " + vulkan_failure_message("vkWaitForFences", result));
        }
        return true;
    }

    /// Resets fences to its baseline state.
    ///
    /// @param fences Fence used or affected by the operation.
    ///
    /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
    /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
    /// @note Error/status alternatives explicitly produced by this implementation include `RhiErrorCode::OperationFailed`, `RhiErrorCode::InvalidArgument`.
    rhi::RhiResult VulkanRhiDeviceBridge::reset_fences(span<const rhi::FenceHandle> fences) {
        ZoneScopedN("VulkanRhiDeviceBridge::reset_fences");
        if (logical_device_ == nullptr) {
            return rhi::rhi_error(rhi::RhiErrorCode::OperationFailed,
                                  "Vulkan RHI bridge cannot run reset_fences: device resources are not ready.");
        }
        vector<VkFence> vk_fences;
        vk_fences.reserve(fences.size());
        for (const rhi::FenceHandle handle : fences) {
            VulkanFence *fence = fences_.find(handle);
            if (fence == nullptr) {
                return rhi::rhi_error(rhi::RhiErrorCode::InvalidArgument, "reset_fences: unknown fence handle.");
            }
            vk_fences.push_back(fence->vk_handle());
        }
        if (const VkResult reset = vkResetFences(logical_device_->vk_handle(), static_cast<u32>(vk_fences.size()), vk_fences.data());
            reset != VK_SUCCESS) {
            return rhi::rhi_error(rhi::RhiErrorCode::OperationFailed, "reset_fences: " + vulkan_failure_message("vkResetFences", reset));
        }
        return {};
    }

} // namespace SFT::Core::Vulkan
