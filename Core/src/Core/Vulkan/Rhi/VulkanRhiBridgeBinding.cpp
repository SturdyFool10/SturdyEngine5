

#pragma region Imports
#if defined(__clang__)
#pragma clang diagnostic ignored "-Wmissing-designated-field-initializers"
#endif
#include "volk.h"
#include <algorithm>
#include <array>
#include <utility>
#include <vector>
#pragma endregion

#include <Foundation/Foundation.hpp>

#include <Core/Vulkan/VulkanDescriptors.hpp>
#include <Core/Vulkan/VulkanDevice.hpp>
#include <Core/Vulkan/VulkanPipeline.hpp>
#include <Core/Vulkan/Rhi/VulkanRhiBridge.hpp>
#include <Core/Vulkan/VulkanRhiConvert.hpp>
#include <RHI/RHI.hpp>

#include <tracy/Tracy.hpp>

using std::array;
using std::vector;

namespace SFT::Core::Vulkan {

    namespace rhi = SFT::RHI;

    namespace {


        constexpr u32 kDescriptorPoolChunkMaxSets = 256;
        constexpr u32 kDescriptorPoolChunkTypeCapacity = 1024;

        /// Creates a descriptor pool chunk from the supplied parameters.
        ///
        /// @param device Device used or affected by the operation.
        ///
        /// @return Returns the value alternative on success; the error alternative describes why the operation failed.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        [[nodiscard]] RendererExpected<VulkanDescriptorPool> create_descriptor_pool_chunk(VkDevice device, bool frame_transient) {


            if (!frame_transient) {
                Foundation::log_info(
                    "Vulkan: creating a new persistent descriptor pool chunk ({} sets, {} descriptors/type capacity).",
                    kDescriptorPoolChunkMaxSets, kDescriptorPoolChunkTypeCapacity);
            }
            const array<VkDescriptorPoolSize, 7> sizes{
                VkDescriptorPoolSize{.type = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, .descriptorCount = kDescriptorPoolChunkTypeCapacity},
                VkDescriptorPoolSize{.type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .descriptorCount = kDescriptorPoolChunkTypeCapacity},
                VkDescriptorPoolSize{.type = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, .descriptorCount = kDescriptorPoolChunkTypeCapacity},
                VkDescriptorPoolSize{.type = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, .descriptorCount = kDescriptorPoolChunkTypeCapacity},
                VkDescriptorPoolSize{.type = VK_DESCRIPTOR_TYPE_SAMPLER, .descriptorCount = kDescriptorPoolChunkTypeCapacity},
                VkDescriptorPoolSize{.type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .descriptorCount = kDescriptorPoolChunkTypeCapacity},
                VkDescriptorPoolSize{.type = VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT, .descriptorCount = kDescriptorPoolChunkTypeCapacity},
            };
            return VulkanDescriptorPool::create_from_sizes(
                device, sizes, kDescriptorPoolChunkMaxSets,
                frame_transient ? 0u : static_cast<VkDescriptorPoolCreateFlags>(VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT));
        }

    } // namespace

    /// Creates a bind group layout from the supplied parameters.
    ///
    /// @param desc Description of the resource or operation to perform.
    ///
    /// @return Returns the value alternative on success; the error alternative describes why the operation failed.
    /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
    rhi::RhiExpected<rhi::BindGroupLayoutHandle> VulkanRhiDeviceBridge::create_bind_group_layout(
        const rhi::BindGroupLayoutDesc &desc) {
        ZoneScopedN("VulkanRhiDeviceBridge::create_bind_group_layout");
        if (logical_device_ == nullptr) {
            return device_not_ready<rhi::BindGroupLayoutHandle>("create_bind_group_layout");
        }

        vector<VkDescriptorSetLayoutBinding> bindings;
        vector<VkDescriptorBindingFlags> binding_flags;
        bindings.reserve(desc.entries.size());
        binding_flags.reserve(desc.entries.size());
        bool any_binding_flags = false;
        bool any_update_after_bind = false;
        for (const rhi::BindGroupLayoutEntry &entry : desc.entries) {
            bindings.push_back(VkDescriptorSetLayoutBinding{
                .binding = entry.binding,
                .descriptorType = to_vk(entry.type),
                .descriptorCount = entry.count,
                .stageFlags = to_vk(entry.visibility),
                .pImmutableSamplers = nullptr,
            });
            const VkDescriptorBindingFlags vk_flags = to_vk(entry.flags);
            binding_flags.push_back(vk_flags);
            any_binding_flags = any_binding_flags || vk_flags != 0;
            any_update_after_bind = any_update_after_bind ||
                                    rhi::has_any(entry.flags, rhi::BindingFlags::UpdateAfterBind);
        }


        const VkDescriptorSetLayoutBindingFlagsCreateInfo binding_flags_info{
            .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO,
            .pNext = nullptr,
            .bindingCount = static_cast<u32>(binding_flags.size()),
            .pBindingFlags = binding_flags.empty() ? nullptr : binding_flags.data(),
        };
        // A push-descriptor layout (the caller asked for one and the device has the feature): its sets are pushed into command buffers. It cannot also
        // be update-after-bind or carry binding flags.
        const bool push_descriptor = desc.push_descriptor && enabled_features_.has(rhi::Feature::PushDescriptors) && !any_update_after_bind &&
                                     !any_binding_flags;
        const VkDescriptorSetLayoutCreateInfo layout_info{
            .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
            .pNext = any_binding_flags ? &binding_flags_info : nullptr,
            .flags = push_descriptor
                         ? static_cast<VkDescriptorSetLayoutCreateFlags>(VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT)
                     : any_update_after_bind
                         ? static_cast<VkDescriptorSetLayoutCreateFlags>(VK_DESCRIPTOR_SET_LAYOUT_CREATE_UPDATE_AFTER_BIND_POOL_BIT)
                         : 0u,
            .bindingCount = static_cast<u32>(bindings.size()),
            .pBindings = bindings.empty() ? nullptr : bindings.data(),
        };
        auto layout = VulkanDescriptorSetLayout::create(logical_device_->vk_handle(), layout_info);
        if (!layout) {
            return rhi_error_from_graphics(layout.error());
        }

        return bind_group_layouts_.insert(BindGroupLayoutRecord{
            std::move(*layout),
            vector<rhi::BindGroupLayoutEntry>(desc.entries.begin(), desc.entries.end()),
            push_descriptor,
        });
    }

    /// Destroys the bind group layout identified by the supplied parameters.
    ///
    /// @param handle Handle identifying the target object or resource.
    ///
    /// @return Returns the value produced by the operation.
    /// @note This function does not throw exceptions.
    void VulkanRhiDeviceBridge::destroy_bind_group_layout(rhi::BindGroupLayoutHandle handle) noexcept {
        ZoneScopedN("VulkanRhiDeviceBridge::destroy_bind_group_layout");
        bind_group_layouts_.erase(handle);
    }

    /// Creates a bind group from the supplied parameters.
    ///
    /// @param desc Description of the resource or operation to perform.
    ///
    /// @return Returns the value alternative on success; the error alternative describes why the operation failed.
    /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
    /// @note Error/status alternatives explicitly produced by this implementation include `RhiErrorCode::InvalidArgument`.
    rhi::RhiExpected<rhi::BindGroupHandle> VulkanRhiDeviceBridge::create_bind_group(const rhi::BindGroupDesc &desc) {
        ZoneScopedN("VulkanRhiDeviceBridge::create_bind_group");
        if (logical_device_ == nullptr) {
            return device_not_ready<rhi::BindGroupHandle>("create_bind_group");
        }

        BindGroupLayoutRecord *layout_record = bind_group_layouts_.find(desc.layout);
        if (layout_record == nullptr) {
            return rhi::rhi_error(rhi::RhiErrorCode::InvalidArgument, "create_bind_group: unknown bind group layout handle.");
        }
        if (layout_record->push_descriptor) {
            return rhi::rhi_error(rhi::RhiErrorCode::InvalidArgument,
                                  "create_bind_group: the layout is a push-descriptor layout; its groups are pushed with ComputePassEncoder::push_bind_group.");
        }


        bool needs_update_after_bind = false;
        bool has_variable_count = false;
        bool has_acceleration_structure = false;
        u32 variable_binding = 0;
        u32 variable_count = 0;
        u32 maximum_binding = 0;
        for (const rhi::BindGroupLayoutEntry &entry : layout_record->entries) {
            maximum_binding = std::max(maximum_binding, entry.binding);
            if (rhi::has_any(entry.flags, rhi::BindingFlags::UpdateAfterBind)) {
                needs_update_after_bind = true;
            }
            if (rhi::has_any(entry.flags, rhi::BindingFlags::VariableDescriptorCount)) {
                if (has_variable_count) {
                    return rhi::rhi_error(rhi::RhiErrorCode::InvalidArgument,
                                          "create_bind_group: a layout may have only one variable-count binding.");
                }
                has_variable_count = true;
                variable_binding = entry.binding;
                variable_count = desc.variable_descriptor_count == 0 ? entry.count : desc.variable_descriptor_count;
                if (variable_count == 0 || variable_count > entry.count) {
                    return rhi::rhi_error(rhi::RhiErrorCode::InvalidArgument,
                                          "create_bind_group: requested variable descriptor count is outside the layout maximum.");
                }
            }
            if (entry.type == rhi::BindingType::AccelerationStructure) {
                has_acceleration_structure = true;
            }
        }
        if (has_variable_count && variable_binding != maximum_binding) {
            return rhi::rhi_error(rhi::RhiErrorCode::InvalidArgument,
                                  "create_bind_group: variable-count binding must be the highest binding in its set.");
        }

        for (const rhi::BindGroupEntry &entry : desc.entries) {
            const rhi::BindGroupLayoutEntry *layout_entry = nullptr;
            for (const rhi::BindGroupLayoutEntry &candidate : layout_record->entries) {
                if (candidate.binding == entry.binding) {
                    layout_entry = &candidate;
                    break;
                }
            }
            if (layout_entry == nullptr) {
                return rhi::rhi_error(rhi::RhiErrorCode::InvalidArgument,
                                      "create_bind_group: entry binding is not present in the bind group's layout.");
            }
            const u32 descriptor_count = has_variable_count && entry.binding == variable_binding
                ? variable_count : layout_entry->count;
            if (entry.array_element >= descriptor_count) {
                return rhi::rhi_error(rhi::RhiErrorCode::InvalidArgument,
                                      "create_bind_group: descriptor array element is outside the allocated binding range.");
            }
        }

        VulkanDescriptorPool dedicated_pool;
        VkDescriptorSet set = VK_NULL_HANDLE;
        i32 shared_chunk_index = -1;

        if (needs_update_after_bind || has_variable_count || has_acceleration_structure) {


            vector<VkDescriptorPoolSize> pool_sizes;
            for (const rhi::BindGroupLayoutEntry &entry : layout_record->entries) {
                const VkDescriptorType type = to_vk(entry.type);
                const u32 descriptor_count = has_variable_count && entry.binding == variable_binding
                    ? variable_count : entry.count;
                bool merged = false;
                for (VkDescriptorPoolSize &size : pool_sizes) {
                    if (size.type == type) {
                        size.descriptorCount += descriptor_count;
                        merged = true;
                        break;
                    }
                }
                if (!merged) {
                    pool_sizes.push_back(VkDescriptorPoolSize{.type = type, .descriptorCount = descriptor_count});
                }
            }
            if (pool_sizes.empty()) {
                pool_sizes.push_back(VkDescriptorPoolSize{.type = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, .descriptorCount = 1});
            }
            const VkDescriptorPoolCreateFlags pool_flags =
                needs_update_after_bind
                    ? static_cast<VkDescriptorPoolCreateFlags>(VK_DESCRIPTOR_POOL_CREATE_UPDATE_AFTER_BIND_BIT)
                    : 0u;

            auto pool = VulkanDescriptorPool::create_from_sizes(logical_device_->vk_handle(), pool_sizes, 1, pool_flags);
            if (!pool) {
                return rhi_error_from_graphics(pool.error());
            }
            auto allocated = has_variable_count
                           ? pool->allocate_one(layout_record->layout.vk_handle(), variable_count)
                           : pool->allocate_one(layout_record->layout.vk_handle());
            if (!allocated) {
                return rhi_error_from_graphics(allocated.error());
            }
            dedicated_pool = std::move(*pool);
            set = *allocated;
        } else {


            const bool frame_transient = desc.lifetime == rhi::BindGroupLifetime::FrameTransient;
            auto chunks = descriptor_pool_chunks_.lock();
            for (usize index = 0; index < chunks->size(); ++index) {
                DescriptorPoolChunk &chunk = (*chunks)[index];
                if (chunk.frame_transient != frame_transient || chunk.live_sets >= kDescriptorPoolChunkMaxSets) {
                    continue;
                }

                if (frame_transient && chunk.live_sets == 0) {
                    if (!chunk.pool.reset().has_value()) {
                        continue;
                    }
                }

                auto allocated = chunk.pool.allocate_one(layout_record->layout.vk_handle());
                if (!allocated && !frame_transient && chunk.live_sets == 0) {
                    if (chunk.pool.reset().has_value()) {
                        allocated = chunk.pool.allocate_one(layout_record->layout.vk_handle());
                    }
                }
                if (!allocated) {
                    continue;
                }

                shared_chunk_index = static_cast<i32>(index);
                ++chunk.live_sets;
                set = *allocated;
                break;
            }

            if (set == VK_NULL_HANDLE) {
                auto pool = create_descriptor_pool_chunk(logical_device_->vk_handle(), frame_transient);
                if (!pool) {
                    return rhi_error_from_graphics(pool.error());
                }
                chunks->push_back(DescriptorPoolChunk{.pool = std::move(*pool), .live_sets = 0, .frame_transient = frame_transient});
                DescriptorPoolChunk &chunk = chunks->back();
                auto allocated = chunk.pool.allocate_one(layout_record->layout.vk_handle());
                if (!allocated) {
                    chunks->pop_back();
                    return rhi_error_from_graphics(allocated.error());
                }
                shared_chunk_index = static_cast<i32>(chunks->size() - 1);
                ++chunk.live_sets;
                set = *allocated;
            }
        }


        const rhi::RhiExpected<void> write_result = [&]() -> rhi::RhiExpected<void> {
        DescriptorSetWriter writer;
        writer.set_descriptor_set(set);
        for (const rhi::BindGroupEntry &entry : desc.entries) {
            const rhi::BindGroupLayoutEntry *layout_entry = nullptr;
            for (const rhi::BindGroupLayoutEntry &candidate : layout_record->entries) {
                if (candidate.binding == entry.binding) {
                    layout_entry = &candidate;
                    break;
                }
            }
            if (layout_entry == nullptr) {
                return rhi::rhi_error(rhi::RhiErrorCode::InvalidArgument,
                                      "create_bind_group: entry binding is not present in the bind group's layout.");
            }
            const u32 descriptor_count = has_variable_count && entry.binding == variable_binding
                ? variable_count : layout_entry->count;
            if (entry.array_element >= descriptor_count) {
                return rhi::rhi_error(rhi::RhiErrorCode::InvalidArgument,
                                      "create_bind_group: descriptor array element is outside the allocated binding range.");
            }

            switch (layout_entry->type) {
                case rhi::BindingType::UniformBuffer:
                case rhi::BindingType::StorageBuffer:
                case rhi::BindingType::ReadOnlyStorageBuffer: {
                    BufferRecord *buffer_record = buffers_.find(entry.buffer);
                    if (buffer_record == nullptr) {
                        return rhi::rhi_error(rhi::RhiErrorCode::InvalidArgument,
                                              "create_bind_group: unknown buffer handle for a buffer binding.");
                    }
                    const VkDeviceSize range = entry.size == 0 ? VK_WHOLE_SIZE : static_cast<VkDeviceSize>(entry.size);
                    writer.write_buffer(entry.binding, to_vk(layout_entry->type), buffer_record->buffer.vk_handle(),
                                        entry.offset, range, entry.array_element);
                    break;
                }
                case rhi::BindingType::SampledTexture:
                case rhi::BindingType::StorageTexture:
                case rhi::BindingType::InputAttachment: {
                    VulkanImageView *view = texture_views_.find(entry.texture_view);
                    if (view == nullptr) {
                        return rhi::rhi_error(rhi::RhiErrorCode::InvalidArgument,
                                              "create_bind_group: unknown texture view handle for an image binding.");
                    }
                    const VkImageLayout layout_for_image = layout_entry->type == rhi::BindingType::StorageTexture
                                                                ? VK_IMAGE_LAYOUT_GENERAL
                                                                : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
                    writer.write_image(entry.binding, to_vk(layout_entry->type), view->vk_handle(), layout_for_image,
                                       VK_NULL_HANDLE, entry.array_element);
                    break;
                }
                case rhi::BindingType::Sampler: {
                    VulkanSampler *sampler = samplers_.find(entry.sampler);
                    if (sampler == nullptr) {
                        return rhi::rhi_error(rhi::RhiErrorCode::InvalidArgument,
                                              "create_bind_group: unknown sampler handle for a sampler binding.");
                    }
                    writer.write_sampler(entry.binding, sampler->vk_handle(), entry.array_element);
                    break;
                }
                case rhi::BindingType::CombinedImageSampler: {
                    VulkanImageView *view = texture_views_.find(entry.texture_view);
                    VulkanSampler *sampler = samplers_.find(entry.sampler);
                    if (view == nullptr || sampler == nullptr) {
                        return rhi::rhi_error(rhi::RhiErrorCode::InvalidArgument,
                                              "create_bind_group: unknown texture view/sampler handle for a "
                                              "combined-image-sampler binding.");
                    }
                    writer.write_combined_image_sampler(entry.binding, view->vk_handle(), sampler->vk_handle(),
                                                        VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, entry.array_element);
                    break;
                }
                case rhi::BindingType::AccelerationStructure: {
                    AccelerationStructureRecord *as_record = acceleration_structures_.find(entry.acceleration_structure);
                    if (as_record == nullptr) {
                        return rhi::rhi_error(rhi::RhiErrorCode::InvalidArgument,
                                              "create_bind_group: unknown acceleration structure handle for an AS binding.");
                    }
                    writer.write_acceleration_structure(entry.binding, as_record->acceleration_structure.vk_handle(),
                                                        entry.array_element);
                    break;
                }
            }
        }
        writer.update(logical_device_->vk_handle());
        return {};
        }();

        if (!write_result.has_value()) {
            if (shared_chunk_index >= 0) {
                auto chunks = descriptor_pool_chunks_.lock();
                DescriptorPoolChunk &chunk = (*chunks)[static_cast<usize>(shared_chunk_index)];
                if (chunk.frame_transient) {
                    if (chunk.live_sets > 0) {
                        --chunk.live_sets;
                    }
                    if (chunk.live_sets == 0) {
                        (void)chunk.pool.reset();
                    }
                } else if (chunk.pool.free(span<const VkDescriptorSet>{&set, 1}).has_value()) {
                    if (chunk.live_sets > 0) {
                        --chunk.live_sets;
                    }
                }
            }
            return std::unexpected(write_result.error());
        }

        return bind_groups_.insert(BindGroupRecord{std::move(dedicated_pool), set, shared_chunk_index});
    }

    /// Destroys the bind group identified by the supplied parameters.
    ///
    /// @param handle Handle identifying the target object or resource.
    ///
    /// @return Returns the value produced by the operation.
    /// @note This function does not throw exceptions.
    void VulkanRhiDeviceBridge::destroy_bind_group(rhi::BindGroupHandle handle) noexcept {
        ZoneScopedN("VulkanRhiDeviceBridge::destroy_bind_group");
        BindGroupRecord *record = bind_groups_.find(handle);
        if (record == nullptr) {
            return;
        }
        if (record->shared_chunk_index >= 0) {
            auto chunks = descriptor_pool_chunks_.lock();
            DescriptorPoolChunk &chunk = (*chunks)[static_cast<usize>(record->shared_chunk_index)];
            if (chunk.frame_transient) {
                if (chunk.live_sets > 0) {
                    --chunk.live_sets;
                }
                if (chunk.live_sets == 0) {
                    if (auto reset = chunk.pool.reset(); !reset.has_value()) {
                        Foundation::log_warn("Vulkan: failed to reset an empty frame-transient descriptor pool chunk.");
                    }
                }
            } else {
                if (auto freed = chunk.pool.free(span<const VkDescriptorSet>{&record->set, 1}); freed.has_value()) {
                    if (chunk.live_sets > 0) {
                        --chunk.live_sets;
                    }
                } else {
                    Foundation::log_warn("Vulkan: failed to free a persistent descriptor set; retaining pool occupancy accounting.");
                }
            }
        }
        bind_groups_.erase(handle);
    }

    /// Creates a pipeline layout from the supplied parameters.
    ///
    /// @param desc Description of the resource or operation to perform.
    ///
    /// @return Returns the value alternative on success; the error alternative describes why the operation failed.
    /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
    /// @note Error/status alternatives explicitly produced by this implementation include `RhiErrorCode::InvalidArgument`.
    rhi::RhiExpected<rhi::PipelineLayoutHandle> VulkanRhiDeviceBridge::create_pipeline_layout(
        const rhi::PipelineLayoutDesc &desc) {
        ZoneScopedN("VulkanRhiDeviceBridge::create_pipeline_layout");
        if (logical_device_ == nullptr) {
            return device_not_ready<rhi::PipelineLayoutHandle>("create_pipeline_layout");
        }

        vector<VkDescriptorSetLayout> set_layouts;
        set_layouts.reserve(desc.bind_group_layouts.size());
        for (rhi::BindGroupLayoutHandle handle : desc.bind_group_layouts) {
            BindGroupLayoutRecord *record = bind_group_layouts_.find(handle);
            if (record == nullptr) {
                return rhi::rhi_error(rhi::RhiErrorCode::InvalidArgument,
                                      "create_pipeline_layout: unknown bind group layout handle.");
            }
            set_layouts.push_back(record->layout.vk_handle());
        }

        vector<VkPushConstantRange> push_constants;
        push_constants.reserve(desc.push_constant_ranges.size());
        for (const rhi::PushConstantRange &range : desc.push_constant_ranges) {
            push_constants.push_back(VkPushConstantRange{
                .stageFlags = to_vk(range.stages),
                .offset = range.offset,
                .size = range.size,
            });
        }

        auto layout = VulkanPipelineLayout::create_from_sets(logical_device_->vk_handle(), set_layouts, push_constants);
        if (!layout) {
            return rhi_error_from_graphics(layout.error());
        }
        return pipeline_layouts_.insert(std::move(*layout));
    }

    /// Destroys the pipeline layout identified by the supplied parameters.
    ///
    /// @param handle Handle identifying the target object or resource.
    ///
    /// @return Returns the value produced by the operation.
    /// @note This function does not throw exceptions.
    void VulkanRhiDeviceBridge::destroy_pipeline_layout(rhi::PipelineLayoutHandle handle) noexcept {
        ZoneScopedN("VulkanRhiDeviceBridge::destroy_pipeline_layout");
        pipeline_layouts_.erase(handle);
    }

    rhi::RhiResult VulkanRhiDeviceBridge::push_descriptors(VkCommandBuffer command_buffer, VkPipelineBindPoint bind_point, VkPipelineLayout pipeline_layout,
                                                           u32 set, rhi::BindGroupLayoutHandle layout, std::span<const rhi::BindGroupEntry> entries) {
        ZoneScopedN("VulkanRhiDeviceBridge::push_descriptors");
        const BindGroupLayoutRecord *layout_record = bind_group_layouts_.find(layout);
        if (layout_record == nullptr || !layout_record->push_descriptor) {
            return rhi::rhi_error(rhi::RhiErrorCode::InvalidArgument, "push_bind_group: the layout is unknown or was not created as a push-descriptor layout.");
        }
        DescriptorSetWriter writer;
        for (const rhi::BindGroupEntry &entry : entries) {
            const rhi::BindGroupLayoutEntry *layout_entry = nullptr;
            for (const rhi::BindGroupLayoutEntry &candidate : layout_record->entries) {
                if (candidate.binding == entry.binding) {
                    layout_entry = &candidate;
                    break;
                }
            }
            if (layout_entry == nullptr) {
                return rhi::rhi_error(rhi::RhiErrorCode::InvalidArgument, "push_bind_group: entry binding is not present in the layout.");
            }
            switch (layout_entry->type) {
                case rhi::BindingType::UniformBuffer:
                case rhi::BindingType::StorageBuffer:
                case rhi::BindingType::ReadOnlyStorageBuffer: {
                    BufferRecord *buffer_record = buffers_.find(entry.buffer);
                    if (buffer_record == nullptr) {
                        return rhi::rhi_error(rhi::RhiErrorCode::InvalidArgument, "push_bind_group: unknown buffer handle for a buffer binding.");
                    }
                    writer.write_buffer(entry.binding, to_vk(layout_entry->type), buffer_record->buffer.vk_handle(), entry.offset,
                                        entry.size == 0 ? VK_WHOLE_SIZE : static_cast<VkDeviceSize>(entry.size), entry.array_element);
                    break;
                }
                case rhi::BindingType::SampledTexture:
                case rhi::BindingType::StorageTexture:
                case rhi::BindingType::InputAttachment: {
                    VulkanImageView *view = texture_views_.find(entry.texture_view);
                    if (view == nullptr) {
                        return rhi::rhi_error(rhi::RhiErrorCode::InvalidArgument, "push_bind_group: unknown texture view handle for an image binding.");
                    }
                    writer.write_image(entry.binding, to_vk(layout_entry->type), view->vk_handle(),
                                       layout_entry->type == rhi::BindingType::StorageTexture ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                                       VK_NULL_HANDLE, entry.array_element);
                    break;
                }
                case rhi::BindingType::Sampler: {
                    VulkanSampler *sampler = samplers_.find(entry.sampler);
                    if (sampler == nullptr) {
                        return rhi::rhi_error(rhi::RhiErrorCode::InvalidArgument, "push_bind_group: unknown sampler handle for a sampler binding.");
                    }
                    writer.write_sampler(entry.binding, sampler->vk_handle(), entry.array_element);
                    break;
                }
                case rhi::BindingType::CombinedImageSampler: {
                    VulkanImageView *view = texture_views_.find(entry.texture_view);
                    VulkanSampler *sampler = samplers_.find(entry.sampler);
                    if (view == nullptr || sampler == nullptr) {
                        return rhi::rhi_error(rhi::RhiErrorCode::InvalidArgument, "push_bind_group: unknown view/sampler for a combined-image-sampler binding.");
                    }
                    writer.write_combined_image_sampler(entry.binding, view->vk_handle(), sampler->vk_handle(), VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                                                        entry.array_element);
                    break;
                }
                case rhi::BindingType::AccelerationStructure: {
                    AccelerationStructureRecord *as_record = acceleration_structures_.find(entry.acceleration_structure);
                    if (as_record == nullptr) {
                        return rhi::rhi_error(rhi::RhiErrorCode::InvalidArgument, "push_bind_group: unknown acceleration structure handle.");
                    }
                    writer.write_acceleration_structure(entry.binding, as_record->acceleration_structure.vk_handle(), entry.array_element);
                    break;
                }
            }
        }
        writer.push(command_buffer, bind_point, pipeline_layout, set);
        return {};
    }

} // namespace SFT::Core::Vulkan
