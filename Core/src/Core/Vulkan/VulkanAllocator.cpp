#define VMA_IMPLEMENTATION
#include <Core/Vulkan/VulkanAllocator.hpp>

#include <Core/Vulkan/VulkanHelpers.hpp>

#include <tracy/Tracy.hpp>

#include <string>

namespace SFT::Core::Vulkan {

/// Destroys the `Vulkan` and releases resources owned by it.
///
/// @note Destruction does not return a failure status; resource-release failures are handled by the operations performed during teardown.
VulkanAllocator::~VulkanAllocator() { destroy(); }

/// Performs the vulkan allocator operation for `Vulkan` using the supplied arguments.
///
/// @param o `o` value used by the operation.
///
/// @note This function does not throw exceptions.
VulkanAllocator::VulkanAllocator(VulkanAllocator &&o) noexcept
            : allocator_(o.allocator_), memory_priority_(o.memory_priority_), tracker_(std::move(o.tracker_)) {
            ZoneScopedN("VulkanAllocator::VulkanAllocator");
            o.allocator_ = VK_NULL_HANDLE;
            o.tracker_ = std::make_shared<RHI::AllocationTracker>();
        }

/// Assigns a new value to this `Vulkan`.
///
/// @param o `o` value used by the operation.
///
/// @return Returns `*this` so the operation can be chained.
/// @note This function does not throw exceptions.
VulkanAllocator &VulkanAllocator::operator=(VulkanAllocator &&o) noexcept {
            ZoneScopedN("VulkanAllocator::operator=");
            if (this != &o) {
                destroy();
                allocator_ = o.allocator_;
                memory_priority_ = o.memory_priority_;
                tracker_ = std::move(o.tracker_);
                o.allocator_ = VK_NULL_HANDLE;
                o.tracker_ = std::make_shared<RHI::AllocationTracker>();
            }
            return *this;
        }

/// Creates a `Vulkan` resource or value from the supplied parameters.
///
/// @param desc Description of the resource or operation to perform.
///
/// @return Returns the value alternative on success; the error alternative describes why the operation failed.
/// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
/// @note Error/status alternatives explicitly produced by this implementation include `GraphicsBackendErrorCode::InitializationFailed`.
/// @note This function does not throw exceptions.
[[nodiscard]] RendererExpected<VulkanAllocator> VulkanAllocator::create(const VulkanAllocator::CreateDesc &desc) noexcept {
            ZoneScopedN("VulkanAllocator::create");
            VmaVulkanFunctions functions{};
            VmaAllocatorCreateInfo info{
                .flags = desc.flags,
                .physicalDevice = desc.physical_device,
                .device = desc.device,
                .pVulkanFunctions = &functions,
                .instance = desc.instance,
                .vulkanApiVersion = desc.api_version,
            };
            vmaImportVulkanFunctionsFromVolk(&info, &functions);

            VmaAllocator allocator = VK_NULL_HANDLE;
            if (const VkResult result = vmaCreateAllocator(&info, &allocator); result != VK_SUCCESS)
                return graphics_backend_error(GraphicsBackendErrorCode::InitializationFailed, vulkan_failure_message("vmaCreateAllocator", result));

            VulkanAllocator out;
            out.allocator_ = allocator;
            out.memory_priority_ = (desc.flags & VMA_ALLOCATOR_CREATE_EXT_MEMORY_PRIORITY_BIT) != 0;
            return out;
        }

/// Returns the Vulkan handle associated with this `Vulkan`.
///
/// @return Returns the current Vulkan handle value.
/// @note This function does not throw exceptions.
[[nodiscard]] VmaAllocator VulkanAllocator::vk_handle() const noexcept { return allocator_; }

/// Reports whether valid holds for this `Vulkan`.
///
/// @return Returns the current is valid value.
/// @note This function does not throw exceptions.
[[nodiscard]] bool VulkanAllocator::is_valid() const noexcept { return allocator_ != VK_NULL_HANDLE; }

/// Creates a image from the supplied parameters.
///
/// @param device Device used or affected by the operation.
/// @param image_info Description of the resource or operation to perform.
/// @param allocation_info Description of the resource or operation to perform.
///
/// @return Returns the value alternative on success; the error alternative describes why the operation failed.
/// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
/// @note This function does not throw exceptions.
[[nodiscard]] RendererExpected<VulkanImage> VulkanAllocator::create_image(
            VkDevice device,
            const VkImageCreateInfo &image_info,
            const VmaAllocationCreateInfo &allocation_info,
            AllocationTag tag) const noexcept {
            ZoneScopedN("VulkanAllocator::create_image");
            constexpr VkImageUsageFlags render_target_usage =
                VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_STORAGE_BIT;
            // At least a quarter of a megapixel (about 1 MiB at 4 bytes a pixel): big enough that a block of its own costs nothing and
            // the driver's preference for dedicated memory for such images is worth following.
            constexpr u64 large_image_texels = 256u * 1024u;
            const u64 texels = static_cast<u64>(image_info.extent.width) * image_info.extent.height * image_info.extent.depth *
                               image_info.arrayLayers * static_cast<u64>(image_info.samples);
            if (memory_priority_ && (image_info.usage & render_target_usage) != 0 && texels >= large_image_texels &&
                (allocation_info.flags & VMA_ALLOCATION_CREATE_DEDICATED_MEMORY_BIT) == 0 &&
                (image_info.usage & VK_IMAGE_USAGE_TRANSIENT_ATTACHMENT_BIT) == 0) {
                VmaAllocationCreateInfo prioritized = allocation_info;
                prioritized.flags |= VMA_ALLOCATION_CREATE_DEDICATED_MEMORY_BIT;
                prioritized.priority = 1.0f;
                if (tag.kind == RHI::AllocationKind::Texture) {
                    tag.kind = RHI::AllocationKind::RenderTarget;
                }
                return tracked_image(device, image_info, prioritized, tag);
            }
            return tracked_image(device, image_info, allocation_info, tag);
        }

/// Creates the image and registers its memory with the tracker. The registration is part of the image, so it ends with it.
[[nodiscard]] RendererExpected<VulkanImage> VulkanAllocator::tracked_image(
            VkDevice device,
            const VkImageCreateInfo &image_info,
            const VmaAllocationCreateInfo &allocation_info,
            const AllocationTag &tag) const noexcept {
            auto image = VulkanImage::create(device, allocator_, image_info, allocation_info);
            if (!image) {
                return image;
            }
            if (auto lease = lease_for(image->allocation(), tag, [allocator = allocator_, handle = image->vk_handle(), allocation = image->allocation()] {
                    vmaDestroyImage(allocator, handle, allocation);
                })) {
                image->lease_ = std::move(*lease);
                return image;
            }
            return graphics_backend_error(GraphicsBackendErrorCode::OutOfMemory, "VulkanAllocator: could not register an image allocation with the tracker.");
        }

/// The registration for `allocation`, sized and placed as the allocator placed it. `reclaim` frees it if its owner never does.
[[nodiscard]] std::optional<RHI::AllocationTracker::Lease> VulkanAllocator::lease_for(
            VmaAllocation allocation,
            const AllocationTag &tag,
            RHI::AllocationTracker::Reclaim reclaim) const noexcept {
            try {
                VmaAllocationInfo info{};
                vmaGetAllocationInfo(allocator_, allocation, &info);
                VkMemoryPropertyFlags flags = 0;
                vmaGetAllocationMemoryProperties(allocator_, allocation, &flags);
                return tracker_->track(tag.kind, info.size, (flags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) != 0, std::string(tag.label), std::move(reclaim));
            } catch (...) {
                return std::nullopt;
            }
        }

/// Creates a buffer from the supplied parameters.
///
/// @param device Device used or affected by the operation.
/// @param buffer_info Description of the resource or operation to perform.
/// @param allocation_info Description of the resource or operation to perform.
///
/// @return Returns the value alternative on success; the error alternative describes why the operation failed.
/// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
/// @note This function does not throw exceptions.
[[nodiscard]] RendererExpected<VulkanBuffer> VulkanAllocator::create_buffer(
            VkDevice device,
            const VkBufferCreateInfo &buffer_info,
            const VmaAllocationCreateInfo &allocation_info,
            AllocationTag tag) const noexcept {
            ZoneScopedN("VulkanAllocator::create_buffer");
            auto buffer = VulkanBuffer::create(device, allocator_, buffer_info, allocation_info);
            if (!buffer) {
                return buffer;
            }
            if (auto lease = lease_for(buffer->allocation(), tag, [allocator = allocator_, handle = buffer->vk_handle(), allocation = buffer->allocation()] {
                    vmaDestroyBuffer(allocator, handle, allocation);
                })) {
                buffer->lease_ = std::move(*lease);
                return buffer;
            }
            return graphics_backend_error(GraphicsBackendErrorCode::OutOfMemory, "VulkanAllocator: could not register a buffer allocation with the tracker.");
        }

/// Everything live, and the allocator's own count of what it holds.
[[nodiscard]] RHI::MemoryReport VulkanAllocator::report() const {
            RHI::MemoryReport out = tracker_->report();
            if (allocator_ != VK_NULL_HANDLE) {
                VmaTotalStatistics statistics{};
                vmaCalculateStatistics(allocator_, &statistics);
                out.allocator_bytes = statistics.total.statistics.allocationBytes;
                out.allocator_measured = true;
            }
            return out;
        }

/// Destroys or releases the `Vulkan` resource represented by the supplied parameters.
///
/// @return Returns the current destroy value.
/// @note This function does not throw exceptions.
void VulkanAllocator::destroy() noexcept {
            ZoneScopedN("VulkanAllocator::destroy");
            if (allocator_ == VK_NULL_HANDLE)
                return;
            // Nothing should be left: the resources are destroyed before their allocator. Whatever is, is a leak, and is freed here so
            // the device's memory is returned all the same.
            const std::vector<RHI::TrackedAllocation> leaked = tracker_->sweep();
            if (!leaked.empty()) {
                u64 bytes = 0;
                for (const RHI::TrackedAllocation &allocation : leaked) {
                    bytes += allocation.size_bytes;
                }
                Foundation::log_error("Vulkan: {} GPU allocation(s), {} bytes, were still alive when the allocator was destroyed and were freed by it.", leaked.size(), bytes);
                for (const RHI::TrackedAllocation &allocation : leaked) {
                    Foundation::log_error("  leaked {} #{} {} bytes{}{}", RHI::allocation_kind_name(allocation.kind), allocation.id, allocation.size_bytes,
                                          allocation.label.empty() ? "" : " ", allocation.label);
                }
            }
            vmaDestroyAllocator(allocator_);
            allocator_ = VK_NULL_HANDLE;
        }

} // namespace SFT::Core::Vulkan
