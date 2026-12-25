/// C ABI implementation of the RHI introspection surface.
///
/// Reports what device the engine actually got: backend, adapter identity, limits, negotiated
/// features, queue families, enabled extensions. This is what a consumer needs to make its own
/// decisions — pick a quality preset, warn about a weak GPU, or find out whether the native-access
/// extension is live before reaching for raw handles.
///
/// Features are addressed by index and name rather than through a mirrored enum. The engine has
/// several hundred and gains more over time; restating that list in the header would guarantee the
/// two drift, and a name-based lookup means a binding compiled today keeps working against a newer
/// engine that added features it has never heard of.

#include <Foundation/Foundation.hpp>

#include <string_view>

#include <Engine/Engine.hpp>
#include <RHI/RHI.hpp>

#include <FFI/AbiSupport.hpp>

namespace {

    using SFT::Ffi::copy_string_out;
    using SFT::Ffi::guarded;
    using SFT::Ffi::resolve_engine;
    using SFT::Ffi::set_error;
    using SFT::u32;
    using SFT::usize;

    /// Resolves an engine handle to its active RHI device.
    ///
    /// @param engine Handle supplied to a game-logic callback.
    /// @param out_device Receives the borrowed device on success.
    ///
    /// @return `STURDY_OK`; `STURDY_ERROR_NOT_AVAILABLE` when the engine has no device yet, which
    ///         is the case before initialization completes.
    /// @note This function does not throw exceptions.
    [[nodiscard]] SturdyResult resolve_device(SturdyEngine engine, SFT::RHI::RhiDevice **out_device) noexcept {
        SFT::Engine::Engine *resolved_engine = nullptr;
        const SturdyResult resolved = resolve_engine(engine, &resolved_engine);
        if (resolved != STURDY_OK) {
            return resolved;
        }

        SFT::RHI::RhiDevice *device = resolved_engine->rhi_device();
        if (device == nullptr) {
            return set_error(STURDY_ERROR_NOT_AVAILABLE, "the engine has no active RHI device");
        }
        *out_device = device;
        return STURDY_OK;
    }

    /// Translates the engine's backend enumeration to the ABI's.
    ///
    /// @param backend Engine-side value.
    /// @param out_backend Receives the translated value.
    ///
    /// @return Returns `true` when the backend has an ABI spelling; otherwise `false`.
    /// @note This function does not throw exceptions.
    [[nodiscard]] bool translate_backend(SFT::RHI::BackendType backend, SturdyBackend *out_backend) noexcept {
        switch (backend) {
        case SFT::RHI::BackendType::Vulkan:
            *out_backend = STURDY_BACKEND_VULKAN;
            return true;
        case SFT::RHI::BackendType::D3D12:
            *out_backend = STURDY_BACKEND_D3D12;
            return true;
        case SFT::RHI::BackendType::WebGpu:
            *out_backend = STURDY_BACKEND_WEBGPU;
            return true;
        case SFT::RHI::BackendType::Metal:
        default:
            // Metal has an ABI spelling (STURDY_BACKEND_METAL) but no backend implementation at
            // all yet (Core/Metal does not exist as a package -- see the D3D12/Vulkan completeness
            // audits in [[project_webgpu_backend]]), so device->backend_type() can never actually
            // report it; this branch is unreachable today, not a gap. Reporting an unrecognized
            // value as unavailable is still correct in general, rather than silently mapping it
            // onto Vulkan and making a caller's backend check wrong.
            return false;
        }
    }

    /// Translates the engine's device-type enumeration to the ABI's.
    ///
    /// @param type Engine-side value.
    ///
    /// @return The ABI spelling, defaulting to `STURDY_DEVICE_TYPE_OTHER`.
    /// @note This function does not throw exceptions.
    [[nodiscard]] SturdyDeviceType translate_device_type(SFT::RHI::DeviceType type) noexcept {
        switch (type) {
        case SFT::RHI::DeviceType::IntegratedGpu:
            return STURDY_DEVICE_TYPE_INTEGRATED_GPU;
        case SFT::RHI::DeviceType::DiscreteGpu:
            return STURDY_DEVICE_TYPE_DISCRETE_GPU;
        case SFT::RHI::DeviceType::VirtualGpu:
            return STURDY_DEVICE_TYPE_VIRTUAL_GPU;
        case SFT::RHI::DeviceType::Software:
            return STURDY_DEVICE_TYPE_SOFTWARE;
        case SFT::RHI::DeviceType::Emulated:
            return STURDY_DEVICE_TYPE_EMULATED;
        case SFT::RHI::DeviceType::Other:
        default:
            return STURDY_DEVICE_TYPE_OTHER;
        }
    }

    /// Translates the engine's queue-class enumeration to the ABI's.
    ///
    /// @param queue Engine-side value.
    ///
    /// @return The ABI spelling, defaulting to `STURDY_QUEUE_CLASS_GRAPHICS`.
    /// @note This function does not throw exceptions.
    [[nodiscard]] SturdyQueueClass translate_queue_class(SFT::RHI::QueueClass queue) noexcept {
        switch (queue) {
        case SFT::RHI::QueueClass::Compute:
            return STURDY_QUEUE_CLASS_COMPUTE;
        case SFT::RHI::QueueClass::Transfer:
            return STURDY_QUEUE_CLASS_TRANSFER;
        case SFT::RHI::QueueClass::Sparse:
            return STURDY_QUEUE_CLASS_SPARSE;
        case SFT::RHI::QueueClass::VideoDecode:
            return STURDY_QUEUE_CLASS_VIDEO_DECODE;
        case SFT::RHI::QueueClass::VideoEncode:
            return STURDY_QUEUE_CLASS_VIDEO_ENCODE;
        case SFT::RHI::QueueClass::Graphics:
        default:
            return STURDY_QUEUE_CLASS_GRAPHICS;
        }
    }

} // namespace

extern "C" {

SturdyResult STURDY_ABI_CALL sturdy_rhi_backend(SturdyEngine engine, SturdyBackend *out_backend) {
    return guarded([&]() -> SturdyResult {
        if (out_backend == nullptr) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, "output pointer must not be null");
        }

        SFT::RHI::RhiDevice *device = nullptr;
        const SturdyResult resolved = resolve_device(engine, &device);
        if (resolved != STURDY_OK) {
            return resolved;
        }
        if (!translate_backend(device->backend_type(), out_backend)) {
            return set_error(STURDY_ERROR_NOT_AVAILABLE,
                             "the active graphics backend has no spelling in this ABI version");
        }
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_rhi_adapter_info(SturdyEngine engine, SturdyAdapterInfo *out_info) {
    return guarded([&]() -> SturdyResult {
        if (out_info == nullptr) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, "output pointer must not be null");
        }

        SFT::RHI::RhiDevice *device = nullptr;
        const SturdyResult resolved = resolve_device(engine, &device);
        if (resolved != STURDY_OK) {
            return resolved;
        }

        const SFT::RHI::AdapterInfo &info = device->adapter_info();
        *out_info = SturdyAdapterInfo{};
        out_info->struct_size = static_cast<uint32_t>(sizeof(SturdyAdapterInfo));
        out_info->vendor_id = info.vendor_id;
        out_info->device_id = info.device_id;
        out_info->device_type = translate_device_type(info.device_type);
        out_info->is_discrete = info.is_discrete ? STURDY_TRUE : STURDY_FALSE;
        // An adapter whose backend has no ABI spelling still reports everything else; only the
        // backend field falls back, and sturdy_rhi_backend() is where that is reported as an error.
        if (!translate_backend(info.backend, &out_info->backend)) {
            out_info->backend = STURDY_BACKEND_DEFAULT;
        }
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_rhi_adapter_string(SturdyEngine engine,
                                                       SturdyAdapterString which,
                                                       char *buffer,
                                                       size_t capacity,
                                                       size_t *out_length) {
    return guarded([&]() -> SturdyResult {
        SFT::RHI::RhiDevice *device = nullptr;
        const SturdyResult resolved = resolve_device(engine, &device);
        if (resolved != STURDY_OK) {
            return resolved;
        }

        const SFT::RHI::AdapterInfo &info = device->adapter_info();
        std::string_view text;
        switch (which) {
        case STURDY_ADAPTER_STRING_NAME:
            text = info.name;
            break;
        case STURDY_ADAPTER_STRING_VENDOR:
            text = info.vendor;
            break;
        case STURDY_ADAPTER_STRING_DRIVER_VERSION:
            text = info.driver_version;
            break;
        case STURDY_ADAPTER_STRING_API_VERSION:
            text = info.api_version;
            break;
        case STURDY_ADAPTER_STRING_PHYSICAL_DEVICE_ID:
            text = info.physical_device_id;
            break;
        case STURDY_ADAPTER_STRING_FORCE_U32:
        default:
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, "unrecognized adapter string selector");
        }
        return copy_string_out(text, buffer, capacity, out_length);
    });
}

SturdyResult STURDY_ABI_CALL sturdy_rhi_device_limits(SturdyEngine engine, SturdyDeviceLimits *out_limits) {
    return guarded([&]() -> SturdyResult {
        if (out_limits == nullptr) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, "output pointer must not be null");
        }

        SFT::RHI::RhiDevice *device = nullptr;
        const SturdyResult resolved = resolve_device(engine, &device);
        if (resolved != STURDY_OK) {
            return resolved;
        }

        const SFT::RHI::DeviceLimits &limits = device->limits();
        *out_limits = SturdyDeviceLimits{};
        out_limits->struct_size = static_cast<uint32_t>(sizeof(SturdyDeviceLimits));
        out_limits->max_texture_dimension_2d = limits.max_texture_dimension_2d;
        out_limits->max_texture_array_layers = limits.max_texture_array_layers;
        out_limits->max_bind_groups = limits.max_bind_groups;
        out_limits->max_push_constants_size = limits.max_push_constants_size;
        out_limits->max_vertex_buffers = limits.max_vertex_buffers;
        out_limits->max_vertex_attributes = limits.max_vertex_attributes;
        out_limits->max_color_attachments = limits.max_color_attachments;
        out_limits->max_framebuffer_sample_count = limits.max_framebuffer_sample_count;
        out_limits->framebuffer_sample_counts = limits.framebuffer_sample_counts;
        out_limits->max_compute_workgroup_size_x = limits.max_compute_workgroup_size_x;
        out_limits->max_compute_workgroup_size_y = limits.max_compute_workgroup_size_y;
        out_limits->max_compute_workgroup_size_z = limits.max_compute_workgroup_size_z;
        out_limits->timestamp_valid_bits = limits.timestamp_valid_bits;
        out_limits->min_uniform_buffer_offset_alignment = limits.min_uniform_buffer_offset_alignment;
        out_limits->min_storage_buffer_offset_alignment = limits.min_storage_buffer_offset_alignment;
        out_limits->timestamp_period_ns = limits.timestamp_period_ns;
        out_limits->supports_minimum_depth_resolve =
            limits.supports_minimum_depth_resolve ? STURDY_TRUE : STURDY_FALSE;
        out_limits->supports_bc_texture_compression =
            limits.supports_bc_texture_compression ? STURDY_TRUE : STURDY_FALSE;
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_rhi_feature_count(uint32_t *out_count) {
    return guarded([&]() -> SturdyResult {
        if (out_count == nullptr) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, "output pointer must not be null");
        }
        *out_count = static_cast<uint32_t>(SFT::RHI::feature_count);
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_rhi_feature_name(uint32_t index,
                                                     char *buffer,
                                                     size_t capacity,
                                                     size_t *out_length) {
    return guarded([&]() -> SturdyResult {
        if (index >= SFT::RHI::feature_count) {
            return set_error(STURDY_ERROR_OUT_OF_RANGE, "feature index is out of range");
        }
        const char *name = SFT::RHI::feature_name(static_cast<SFT::RHI::Feature>(index));
        return copy_string_out(name != nullptr ? std::string_view{name} : std::string_view{}, buffer,
                               capacity, out_length);
    });
}

SturdyResult STURDY_ABI_CALL sturdy_rhi_feature_index(const char *name, uint32_t *out_index) {
    return guarded([&]() -> SturdyResult {
        if (name == nullptr || out_index == nullptr) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, "name and output pointer must not be null");
        }

        const std::string_view requested{name};
        for (usize index = 0; index < SFT::RHI::feature_count; ++index) {
            const char *candidate = SFT::RHI::feature_name(static_cast<SFT::RHI::Feature>(index));
            if (candidate != nullptr && requested == candidate) {
                *out_index = static_cast<uint32_t>(index);
                return STURDY_OK;
            }
        }
        return set_error(STURDY_ERROR_NOT_AVAILABLE, "this engine build has no feature with that name");
    });
}

SturdyResult STURDY_ABI_CALL sturdy_rhi_feature_enabled(SturdyEngine engine,
                                                        uint32_t index,
                                                        SturdyBool *out_enabled) {
    return guarded([&]() -> SturdyResult {
        if (out_enabled == nullptr) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, "output pointer must not be null");
        }
        if (index >= SFT::RHI::feature_count) {
            return set_error(STURDY_ERROR_OUT_OF_RANGE, "feature index is out of range");
        }

        SFT::RHI::RhiDevice *device = nullptr;
        const SturdyResult resolved = resolve_device(engine, &device);
        if (resolved != STURDY_OK) {
            return resolved;
        }
        *out_enabled = device->enabled_features().has(static_cast<SFT::RHI::Feature>(index)) ? STURDY_TRUE
                                                                                            : STURDY_FALSE;
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_rhi_queue_count(SturdyEngine engine, uint32_t *out_count) {
    return guarded([&]() -> SturdyResult {
        if (out_count == nullptr) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, "output pointer must not be null");
        }

        SFT::RHI::RhiDevice *device = nullptr;
        const SturdyResult resolved = resolve_device(engine, &device);
        if (resolved != STURDY_OK) {
            return resolved;
        }
        *out_count = static_cast<uint32_t>(device->queue_infos().size());
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_rhi_queue_info(SturdyEngine engine,
                                                   uint32_t index,
                                                   SturdyQueueInfo *out_info) {
    return guarded([&]() -> SturdyResult {
        if (out_info == nullptr) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, "output pointer must not be null");
        }

        SFT::RHI::RhiDevice *device = nullptr;
        const SturdyResult resolved = resolve_device(engine, &device);
        if (resolved != STURDY_OK) {
            return resolved;
        }

        const auto queues = device->queue_infos();
        if (index >= queues.size()) {
            return set_error(STURDY_ERROR_OUT_OF_RANGE, "queue index is out of range");
        }

        const SFT::RHI::QueueInfo &info = queues[index];
        *out_info = SturdyQueueInfo{};
        out_info->struct_size = static_cast<uint32_t>(sizeof(SturdyQueueInfo));
        out_info->queue_class = translate_queue_class(info.queue);
        out_info->capabilities = static_cast<uint32_t>(info.capabilities);
        out_info->lane_count = info.lane_count;
        out_info->physical_group = info.physical_group;
        out_info->likely_parallel_with_graphics =
            info.likely_parallel_with_graphics ? STURDY_TRUE : STURDY_FALSE;
        out_info->dedicated = info.dedicated ? STURDY_TRUE : STURDY_FALSE;
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_rhi_extension_count(SturdyEngine engine, uint32_t *out_count) {
    return guarded([&]() -> SturdyResult {
        if (out_count == nullptr) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, "output pointer must not be null");
        }

        SFT::RHI::RhiDevice *device = nullptr;
        const SturdyResult resolved = resolve_device(engine, &device);
        if (resolved != STURDY_OK) {
            return resolved;
        }
        *out_count = static_cast<uint32_t>(device->enabled_extensions().size());
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_rhi_extension_name(SturdyEngine engine,
                                                       uint32_t index,
                                                       char *buffer,
                                                       size_t capacity,
                                                       size_t *out_length,
                                                       uint32_t *out_version) {
    return guarded([&]() -> SturdyResult {
        SFT::RHI::RhiDevice *device = nullptr;
        const SturdyResult resolved = resolve_device(engine, &device);
        if (resolved != STURDY_OK) {
            return resolved;
        }

        const auto extensions = device->enabled_extensions();
        if (index >= extensions.size()) {
            return set_error(STURDY_ERROR_OUT_OF_RANGE, "extension index is out of range");
        }

        const SFT::RHI::ExtensionId &extension = extensions[index];
        if (out_version != nullptr) {
            *out_version = extension.version;
        }

        // Joined rather than reported as two fields: an extension is identified by the pair, and a
        // single "namespace.name" string is what a caller can compare or log directly.
        std::string qualified;
        qualified.reserve(extension.name_space.size() + extension.name.size() + 1);
        qualified.append(extension.name_space);
        qualified.push_back('.');
        qualified.append(extension.name);
        return copy_string_out(qualified, buffer, capacity, out_length);
    });
}

SturdyResult STURDY_ABI_CALL sturdy_rhi_host_visible_device_memory(SturdyEngine engine, SturdyHostVisibleDeviceMemory *out_memory) {
    return guarded([&]() -> SturdyResult {
        if (out_memory == nullptr) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, "output pointer must not be null");
        }
        SFT::RHI::RhiDevice *device = nullptr;
        const SturdyResult resolved = resolve_device(engine, &device);
        if (resolved != STURDY_OK) {
            return resolved;
        }
        const SFT::RHI::HostVisibleDeviceMemory memory = device->host_visible_device_memory();
        out_memory->kind = static_cast<SturdyHostVisibleMemoryKind>(memory.kind);
        out_memory->bytes = memory.bytes;
        out_memory->usable = memory.usable() ? STURDY_TRUE : STURDY_FALSE;
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_rhi_memory_report_summary(SturdyEngine engine, SturdyMemoryReportSummary *out_summary) {
    return guarded([&]() -> SturdyResult {
        if (out_summary == nullptr) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, "output pointer must not be null");
        }
        SFT::RHI::RhiDevice *device = nullptr;
        const SturdyResult resolved = resolve_device(engine, &device);
        if (resolved != STURDY_OK) {
            return resolved;
        }
        const auto report = device->memory_report();
        if (!report) {
            return set_error(STURDY_ERROR_NOT_AVAILABLE, "this backend does not track its GPU allocations");
        }
        out_summary->live_bytes = report->live_bytes;
        out_summary->live_count = report->live_count;
        out_summary->peak_bytes = report->peak_bytes;
        out_summary->allocator_bytes = report->allocator_bytes;
        out_summary->tracked_allocator_bytes = report->tracked_allocator_bytes;
        out_summary->swept_count = report->swept_count;
        out_summary->untracked_bytes = report->untracked_bytes();
        out_summary->allocator_measured = report->allocator_measured ? STURDY_TRUE : STURDY_FALSE;
        out_summary->kind_count = static_cast<uint32_t>(SFT::RHI::kAllocationKindCount);
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_rhi_memory_report_kind(SturdyEngine engine, uint32_t kind, SturdyMemoryKindTotals *out_totals, char *name, size_t capacity,
                                                           size_t *out_name_length) {
    return guarded([&]() -> SturdyResult {
        if (kind >= SFT::RHI::kAllocationKindCount) {
            return set_error(STURDY_ERROR_OUT_OF_RANGE, "kind index is past kind_count");
        }
        SFT::RHI::RhiDevice *device = nullptr;
        const SturdyResult resolved = resolve_device(engine, &device);
        if (resolved != STURDY_OK) {
            return resolved;
        }
        const auto report = device->memory_report();
        if (!report) {
            return set_error(STURDY_ERROR_NOT_AVAILABLE, "this backend does not track its GPU allocations");
        }
        if (out_totals != nullptr) {
            const SFT::RHI::AllocationKindTotals &totals = report->by_kind[kind];
            out_totals->live_count = totals.live_count;
            out_totals->live_bytes = totals.live_bytes;
            out_totals->peak_bytes = totals.peak_bytes;
            out_totals->allocated_count = totals.allocated_count;
            out_totals->freed_count = totals.freed_count;
        }
        if (name == nullptr && out_name_length == nullptr) {
            return STURDY_OK;
        }
        return copy_string_out(SFT::RHI::allocation_kind_name(static_cast<SFT::RHI::AllocationKind>(kind)), name, capacity, out_name_length);
    });
}

SturdyResult STURDY_ABI_CALL sturdy_rhi_memory_report_allocations(SturdyEngine engine, SturdyTrackedAllocation *buffer, size_t capacity, size_t *out_count) {
    return guarded([&]() -> SturdyResult {
        SFT::RHI::RhiDevice *device = nullptr;
        const SturdyResult resolved = resolve_device(engine, &device);
        if (resolved != STURDY_OK) {
            return resolved;
        }
        const auto report = device->memory_report();
        if (!report) {
            return set_error(STURDY_ERROR_NOT_AVAILABLE, "this backend does not track its GPU allocations");
        }
        if (out_count != nullptr) {
            *out_count = report->live.size();
        }
        if (buffer != nullptr) {
            for (size_t i = 0; i < report->live.size() && i < capacity; ++i) {
                const SFT::RHI::TrackedAllocation &allocation = report->live[i];
                buffer[i].id = allocation.id;
                buffer[i].size_bytes = allocation.size_bytes;
                buffer[i].kind = static_cast<uint32_t>(allocation.kind);
                buffer[i].device_local = allocation.device_local ? STURDY_TRUE : STURDY_FALSE;
            }
        }
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_rhi_memory_allocation_label(SturdyEngine engine, uint64_t id, char *buffer, size_t capacity, size_t *out_length) {
    return guarded([&]() -> SturdyResult {
        SFT::RHI::RhiDevice *device = nullptr;
        const SturdyResult resolved = resolve_device(engine, &device);
        if (resolved != STURDY_OK) {
            return resolved;
        }
        const auto report = device->memory_report();
        if (!report) {
            return set_error(STURDY_ERROR_NOT_AVAILABLE, "this backend does not track its GPU allocations");
        }
        for (const SFT::RHI::TrackedAllocation &allocation : report->live) {
            if (allocation.id == id) {
                return copy_string_out(allocation.label, buffer, capacity, out_length);
            }
        }
        return set_error(STURDY_ERROR_NOT_AVAILABLE, "no live allocation has that id");
    });
}

SturdyResult STURDY_ABI_CALL sturdy_rhi_feature_status(SturdyEngine engine, uint32_t index, SturdyFeatureStatus *out_status) {
    return guarded([&]() -> SturdyResult {
        if (out_status == nullptr) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, "output pointer must not be null");
        }
        if (index >= SFT::RHI::feature_count) {
            return set_error(STURDY_ERROR_OUT_OF_RANGE, "feature index is out of range");
        }
        SFT::RHI::RhiDevice *device = nullptr;
        const SturdyResult resolved = resolve_device(engine, &device);
        if (resolved != STURDY_OK) {
            return resolved;
        }
        const SFT::RHI::FeatureNegotiationReport &report = device->feature_negotiation_report();
        const auto feature = static_cast<SFT::RHI::Feature>(index);
        const auto flag = [](bool value) { return value ? STURDY_TRUE : STURDY_FALSE; };
        out_status->supported = flag(report.supported_features.has(feature));
        out_status->requested_required = flag(report.requested_required_features.has(feature));
        out_status->requested_optional = flag(report.requested_optional_features.has(feature));
        out_status->enabled = flag(device->enabled_features().has(feature));
        out_status->missing_required = flag(report.missing_required_features.has(feature));
        out_status->unavailable_optional = flag(report.unavailable_optional_features.has(feature));
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_rhi_feature_properties(SturdyEngine engine, SturdyFeatureProperties *out_properties) {
    return guarded([&]() -> SturdyResult {
        if (out_properties == nullptr) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, "output pointer must not be null");
        }
        SFT::RHI::RhiDevice *device = nullptr;
        const SturdyResult resolved = resolve_device(engine, &device);
        if (resolved != STURDY_OK) {
            return resolved;
        }
        const SFT::RHI::FeatureProperties &properties = device->feature_properties();
        const auto flag = [](bool value) { return value ? STURDY_TRUE : STURDY_FALSE; };
        *out_properties = SturdyFeatureProperties{};
        out_properties->struct_size = static_cast<uint32_t>(sizeof(SturdyFeatureProperties));
        out_properties->mesh_max_task_work_group_invocations = properties.mesh_shader.max_task_work_group_invocations;
        out_properties->mesh_max_mesh_work_group_invocations = properties.mesh_shader.max_mesh_work_group_invocations;
        out_properties->mesh_max_output_vertices = properties.mesh_shader.max_mesh_output_vertices;
        out_properties->mesh_max_output_primitives = properties.mesh_shader.max_mesh_output_primitives;
        out_properties->mesh_max_multiview_view_count = properties.mesh_shader.max_mesh_multiview_view_count;
        out_properties->mesh_max_payload_size = properties.mesh_shader.max_mesh_payload_size;
        out_properties->shading_rate_min_tile_width = properties.variable_rate_shading.min_tile_width;
        out_properties->shading_rate_min_tile_height = properties.variable_rate_shading.min_tile_height;
        out_properties->shading_rate_max_tile_width = properties.variable_rate_shading.max_tile_width;
        out_properties->shading_rate_max_tile_height = properties.variable_rate_shading.max_tile_height;
        out_properties->subgroup_min_size = properties.subgroup.min_subgroup_size;
        out_properties->subgroup_max_size = properties.subgroup.max_subgroup_size;
        out_properties->subgroup_supported_stage_mask = properties.subgroup.supported_stage_mask;
        out_properties->subgroup_supported_operation_mask = properties.subgroup.supported_operation_mask;
        out_properties->descriptor_max_update_after_bind = properties.descriptor_indexing.max_update_after_bind_descriptors;
        out_properties->descriptor_max_variable_count = properties.descriptor_indexing.max_variable_descriptor_count;
        out_properties->sparse_standard_2d_block_shape = flag(properties.sparse_resources.residency_standard_2d_block_shape);
        out_properties->sparse_standard_3d_block_shape = flag(properties.sparse_resources.residency_standard_3d_block_shape);
        out_properties->sparse_aligned_mip_size = flag(properties.sparse_resources.residency_aligned_mip_size);
        out_properties->sparse_non_resident_strict = flag(properties.sparse_resources.residency_non_resident_strict);
        return STURDY_OK;
    });
}

} // extern "C"
