#pragma once

#include <Foundation/Foundation.hpp>

#pragma region Imports
#include <cstddef>
#include <memory>
#include <span>
#include <string>
#include <vector>
#pragma endregion

#include <RHI/AllocationTracker.hpp>
#include <RHI/Binding.hpp>
#include <RHI/Command.hpp>
#include <RHI/Error.hpp>
#include <RHI/Execution.hpp>
#include <RHI/Extensions.hpp>
#include <RHI/Features.hpp>
#include <RHI/Handles.hpp>
#include <RHI/HdrDisplay.hpp>
#include <RHI/Pipeline.hpp>
#include <RHI/Queries.hpp>
#include <RHI/Queues.hpp>
#include <RHI/RayTracing.hpp>
#include <RHI/Resources.hpp>
#include <RHI/Shader.hpp>
#include <RHI/Swapchain.hpp>
#include <RHI/Types.hpp>

using std::span;
using std::string;
using std::unique_ptr;

namespace SFT::RHI {


    enum class BackendType : u32 {
        Vulkan,
        D3D12,
        Metal,
        WebGpu,
    };

    /// Returns a human-readable name for the supplied backend type value.
    ///
    /// @param backend Backend value to inspect, select, or convert.
    ///
    /// @return Returns a pointer to a static null-terminated label; the returned pointer is not owned by the caller.
    /// @note This function does not throw exceptions.
    [[nodiscard]] constexpr const char *backend_type_name(BackendType backend) noexcept {
        switch (backend) {
            case BackendType::Vulkan:
                return "Vulkan";
            case BackendType::D3D12:
                return "D3D12";
            case BackendType::Metal:
                return "Metal";
            case BackendType::WebGpu:
                return "WebGPU";
        }
        return "<unknown>";
    }


    /// What kind of adapter a backend is talking to. Every backend fills `AdapterInfo::device_type` with one of these, so code above the RHI never
    /// has to guess from names or API-specific flags. Numeric values are part of the C ABI (`SturdyDeviceType`) and must not be renumbered.
    enum class DeviceType : u32 {
        /// Hardware the backend could not classify.
        Other,
        /// A GPU that shares system memory with the CPU (APU / SoC graphics).
        IntegratedGpu,
        /// A GPU with its own dedicated video memory.
        DiscreteGpu,
        /// A GPU exposed through a virtual machine or paravirtualisation layer (GPU-PV, virtio-gpu / Venus, a hypervisor adapter).
        VirtualGpu,
        /// A software rasteriser running on the CPU (WARP, llvmpipe, SwiftShader, a WebGPU fallback adapter).
        Software,
        /// A translation layer presenting one API on top of another (MoltenVK, Mesa Dozen, Vulkan Portability): real hardware underneath, but every
        /// call is mapped through another API, so expect missing features and extra overhead compared with a native driver.
        Emulated,
    };

    /// Returns a human-readable name for the supplied device type value.
    ///
    /// @param type Type value to inspect, select, or convert.
    ///
    /// @return Returns a pointer to a static null-terminated label; the returned pointer is not owned by the caller.
    /// @note This function does not throw exceptions.
    [[nodiscard]] constexpr const char *device_type_name(DeviceType type) noexcept {
        switch (type) {
            case DeviceType::Other:
                return "Other";
            case DeviceType::IntegratedGpu:
                return "Integrated GPU";
            case DeviceType::DiscreteGpu:
                return "Discrete GPU";
            case DeviceType::VirtualGpu:
                return "Virtual GPU";
            case DeviceType::Software:
                return "Software";
            case DeviceType::Emulated:
                return "Emulated";
        }
        return "<unknown>";
    }


    struct AdapterInfo {
        string name;
        string vendor;
        string driver_version;
        string api_version;
        BackendType backend = BackendType::Vulkan;
        DeviceType device_type = DeviceType::Other;
        u32 vendor_id = 0;
        u32 device_id = 0;
        /// The highest HLSL shader model the driver supports, encoded like `D3D_SHADER_MODEL` (0x66 is 6.6); 0 where the backend has no such
        /// notion (everything but D3D12). The shader profile to compile for is chosen from it.
        u32 shader_model = 0;


        string physical_device_id;

        bool is_discrete = false;
    };


    struct DeviceLimits {
        u32 max_texture_dimension_2d = 0;
        u32 max_texture_array_layers = 0;
        /// The most views one multiview pass can render (`RenderPassDesc::view_mask` bits; 0 without `Feature::Multiview`). 2 is enough for a headset, 4 for a quad-view one.
        u32 max_multiview_view_count = 0;
        u32 max_bind_groups = 0;
        u32 max_push_constants_size = 0;
        u32 max_vertex_buffers = 0;
        u32 max_vertex_attributes = 0;
        u32 max_color_attachments = 0;
        u32 max_framebuffer_sample_count = 1;

        u32 framebuffer_sample_counts = 1;
        bool supports_minimum_depth_resolve = false;


        bool supports_bc_texture_compression = false;
        u32 max_compute_workgroup_size_x = 0;
        u32 max_compute_workgroup_size_y = 0;
        u32 max_compute_workgroup_size_z = 0;
        u64 min_uniform_buffer_offset_alignment = 0;
        u64 min_storage_buffer_offset_alignment = 0;


        f32 timestamp_period_ns = 0.0f;
        u32 timestamp_valid_bits = 0;

        /// Largest anisotropy a sampler may use (`SamplerDesc::max_anisotropy` is clamped to it); 0 when anisotropic filtering
        /// is unavailable.
        f32 max_sampler_anisotropy = 0.0f;
    };

    /// What a device can do with one texture format (optimally tiled 2D textures). Every flag is a guarantee: `false` means
    /// unsupported *or not known*. A backend that cannot query reports `portable_format_capabilities`.
    struct FormatCapabilities {
        bool sampled = false;
        /// Linear filtering when sampled.
        bool filterable = false;
        bool color_attachment = false;
        /// Blending when used as a color attachment.
        bool blendable = false;
        /// Read-write storage-image access from shaders.
        bool storage = false;
        /// Sample counts it supports as a multisampled color attachment, as a mask whose bits are the counts (1 | 2 | 4 ...),
        /// like `DeviceLimits::framebuffer_sample_counts`.
        u32 sample_counts = 0;

        friend bool operator==(const FormatCapabilities &, const FormatCapabilities &) = default;
    };

    /// What every backend supports for `format` (the WebGPU core guarantees, which Vulkan and D3D12 hardware meet): the floor a
    /// device reports when it cannot be asked. All-false for formats outside the common color set.
    [[nodiscard]] FormatCapabilities portable_format_capabilities(Format format) noexcept;


    /// One range of a batched buffer write (`RhiDevice::write_buffers`).
    struct BufferWrite {
        BufferHandle buffer{};
        u64 offset = 0;
        span<const std::byte> data{};
    };

    /// One region of a queued texture write (`RhiDevice::write_texture`): `data` holds the region's texels in tightly packed rows (rows of blocks for a
    /// block-compressed format), covering `extent` at `offset` of mip `mip_level`.
    struct TextureWrite {
        u32 mip_level = 0;
        u32 base_array_layer = 0;
        u32 array_layer_count = 1;
        Offset3D offset{0, 0, 0};
        Extent3D extent{};
        span<const std::byte> data{};
    };

    /// One memory heap of the device as the operating system sees this process's use of it.
    struct MemoryHeapBudget {
        /// The heap's physical capacity.
        u64 size_bytes = 0;
        /// How much of it this process may use before the OS starts evicting (paging) its allocations. Equal to `size_bytes` when not measured.
        u64 budget_bytes = 0;
        /// How much of it this process uses now. Zero when not measured.
        u64 usage_bytes = 0;
        /// Fast memory the GPU reads directly (VRAM on a discrete GPU) as opposed to system memory the GPU reaches over the bus.
        bool device_local = false;
    };

    /// What the device reports about memory pressure; see `RhiDevice::memory_budget`.
    struct MemoryBudget {
        std::vector<MemoryHeapBudget> heaps;
        /// True when `budget_bytes` and `usage_bytes` come from the operating system (VK_EXT_memory_budget, DXGI video memory info). False
        /// when they are the device's own accounting or an estimate: usage then counts only what this device allocated.
        bool measured = false;
    };

    /// How the CPU can reach the device's fast memory.
    enum class HostVisibleDeviceMemoryKind : u8 {
        /// Fast memory is behind the bus and the CPU cannot map it: every upload to a device-local buffer goes through a staging copy.
        None,
        /// A small window of fast memory (typically 256 MiB) is mappable without Resizable BAR. Too small to place buffers in freely, and the
        /// driver uses it for its own work, so the engine keeps to staging.
        SmallAperture,
        /// Resizable BAR (or the D3D12 GPU upload heap): the CPU maps and writes the discrete GPU's memory directly, so uploads skip staging and
        /// per-frame data the GPU reads can live in VRAM instead of crossing the bus on every read.
        ResizableBar,
        /// One memory serves both (an integrated GPU, Apple silicon): host-visible and device-local are the same thing.
        Unified,
    };

    /// What `RhiDevice::host_visible_device_memory` reports.
    struct HostVisibleDeviceMemory {
        HostVisibleDeviceMemoryKind kind = HostVisibleDeviceMemoryKind::None;
        /// Size of the CPU-mappable fast memory; zero when the backend cannot say.
        u64 bytes = 0;

        /// Whether the engine places data in fast memory the CPU maps directly (Resizable BAR or unified), as opposed to staging it.
        [[nodiscard]] constexpr bool usable() const noexcept {
            return kind == HostVisibleDeviceMemoryKind::ResizableBar || kind == HostVisibleDeviceMemoryKind::Unified;
        }
    };

    /// The name of a kind, for logs and tools.
    [[nodiscard]] constexpr const char *host_visible_device_memory_kind_name(HostVisibleDeviceMemoryKind kind) noexcept {
        switch (kind) {
            case HostVisibleDeviceMemoryKind::None: return "none";
            case HostVisibleDeviceMemoryKind::SmallAperture: return "small aperture";
            case HostVisibleDeviceMemoryKind::ResizableBar: return "resizable BAR";
            case HostVisibleDeviceMemoryKind::Unified: return "unified";
        }
        return "unknown";
    }

    /// Whether a buffer the GPU reads while shaders run (as opposed to one only copied from) wants fast memory when the CPU can reach it.
    /// A `HostUpload` buffer used this way sits in system memory on a plain GPU and is read across the bus every frame.
    [[nodiscard]] constexpr bool gpu_reads_directly(BufferUsage usage) noexcept {
        return has_any(usage, BufferUsage::Uniform | BufferUsage::Vertex | BufferUsage::Index | BufferUsage::Indirect | BufferUsage::ShaderBindingTable);
    }

    class RhiDevice {
      public:
        /// Destroys the `RhiDevice` and releases resources owned by it.
        ///
        /// @note This function does not throw exceptions.
        virtual ~RhiDevice() = default;

        /// Disables this construction form for `RhiDevice`.
        ///
        /// @note This overload is deleted; attempting to call it is a compile-time error.
        RhiDevice(const RhiDevice &) = delete;
        /// Assigns a new value to this `RhiDevice`.
        ///
        /// @return Returns `*this` so the operation can be chained.
        /// @note This overload is deleted; attempting to call it is a compile-time error.
        RhiDevice &operator=(const RhiDevice &) = delete;
        /// Disables this construction form for `RhiDevice`.
        ///
        /// @note This overload is deleted; attempting to call it is a compile-time error.
        RhiDevice(RhiDevice &&) = delete;
        /// Assigns a new value to this `RhiDevice`.
        ///
        /// @return Returns `*this` so the operation can be chained.
        /// @note This overload is deleted; attempting to call it is a compile-time error.
        RhiDevice &operator=(RhiDevice &&) = delete;


        /// Returns the current or globally available backend type value.
        ///
        /// @return Returns the current backend type value.
        /// @note Concrete implementations define backend-specific failure details and must honor this declaration's result/error contract.
        /// @note This function does not throw exceptions.
        [[nodiscard]] virtual BackendType backend_type() const noexcept = 0;
        /// Returns the current adapter info.
        ///
        /// @return Returns a read-only reference to the requested state; the reference is tied to the lifetime of its owning object.
        /// @note Concrete implementations define backend-specific failure details and must honor this declaration's result/error contract.
        /// @note This function does not throw exceptions.
        [[nodiscard]] virtual const AdapterInfo &adapter_info() const noexcept = 0;
        /// Returns the current or globally available limits value.
        ///
        /// @return Returns a read-only reference to the requested state; the reference is tied to the lifetime of its owning object.
        /// @note Concrete implementations define backend-specific failure details and must honor this declaration's result/error contract.
        /// @note This function does not throw exceptions.
        [[nodiscard]] virtual const DeviceLimits &limits() const noexcept = 0;

        /// What this device can do with `format` (see `FormatCapabilities`). The default is `portable_format_capabilities`;
        /// backends that can ask the driver override it.
        [[nodiscard]] virtual FormatCapabilities format_capabilities(Format format) const noexcept {
            return portable_format_capabilities(format);
        }


        /// Returns the current or globally available feature negotiation report value.
        ///
        /// @return Returns a read-only reference to the requested state; the reference is tied to the lifetime of its owning object.
        /// @note Concrete implementations define backend-specific failure details and must honor this declaration's result/error contract.
        /// @note This function does not throw exceptions.
        [[nodiscard]] virtual const FeatureNegotiationReport &feature_negotiation_report() const noexcept = 0;


        /// Returns the current or globally available enabled features value.
        ///
        /// @return Returns a read-only reference to the requested state; the reference is tied to the lifetime of its owning object.
        /// @note Concrete implementations define backend-specific failure details and must honor this declaration's result/error contract.
        /// @note This function does not throw exceptions.
        [[nodiscard]] virtual const FeatureSet &enabled_features() const noexcept = 0;


        /// Returns the current or globally available feature properties value.
        ///
        /// @return Returns a read-only reference to the requested state; the reference is tied to the lifetime of its owning object.
        /// @note Concrete implementations define backend-specific failure details and must honor this declaration's result/error contract.
        /// @note This function does not throw exceptions.
        [[nodiscard]] virtual const FeatureProperties &feature_properties() const noexcept = 0;


        /// Returns the current or globally available queue infos value.
        ///
        /// @return Returns a non-owning view of the underlying data; the view remains valid only while that storage is not invalidated.
        /// @note Concrete implementations define backend-specific failure details and must honor this declaration's result/error contract.
        /// @note This function does not throw exceptions.
        [[nodiscard]] virtual span<const QueueInfo> queue_infos() const noexcept = 0;


        /// Returns the current or globally available enabled extensions value.
        ///
        /// @return Returns a non-owning view of the underlying data; the view remains valid only while that storage is not invalidated.
        /// @note Concrete implementations define backend-specific failure details and must honor this declaration's result/error contract.
        /// @note This function does not throw exceptions.
        [[nodiscard]] virtual span<const ExtensionId> enabled_extensions() const noexcept = 0;


        /// Reports whether enabled holds for this `RhiDevice`.
        ///
        /// @param feature `feature` value used by the operation.
        ///
        /// @return Returns `true` when the stated condition holds; otherwise returns `false`.
        /// @note This function does not throw exceptions.
        [[nodiscard]] bool is_enabled(Feature feature) const noexcept;

        /// Reports whether extension enabled holds for this `RhiDevice`.
        ///
        /// @param extension `extension` value used by the operation.
        ///
        /// @return Returns `true` when the stated condition holds; otherwise returns `false`.
        /// @note This function does not throw exceptions.
        [[nodiscard]] bool is_extension_enabled(ExtensionId extension) const noexcept;


        /// Performs the extension interface operation for `RhiDevice` using the supplied arguments.
        ///
        /// @param extension `extension` value used by the operation.
        ///
        /// @return Returns a pointer to the requested object/resource; ownership is not transferred unless the API explicitly states otherwise.
        /// @note Concrete implementations define backend-specific failure details and must honor this declaration's result/error contract.
        /// @note This function does not throw exceptions.
        [[nodiscard]] virtual RhiDeviceExtension *extension_interface(ExtensionId extension) noexcept = 0;


        /// Creates a buffer from the supplied parameters.
        ///
        /// @param desc Description of the resource or operation to perform.
        ///
        /// @return Returns the value alternative on success; the error alternative describes why the operation failed.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        [[nodiscard]] virtual RhiExpected<BufferHandle> create_buffer(const BufferDesc &desc) = 0;
        /// Destroys the buffer identified by the supplied parameters.
        ///
        /// @param handle Handle identifying the target object or resource.
        ///
        /// @note Concrete implementations define backend-specific failure details and must honor this declaration's result/error contract.
        /// @note This function does not throw exceptions.
        virtual void destroy_buffer(BufferHandle handle) noexcept = 0;

        /// Creates a texture from the supplied parameters.
        ///
        /// @param desc Description of the resource or operation to perform.
        ///
        /// @return Returns the value alternative on success; the error alternative describes why the operation failed.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        [[nodiscard]] virtual RhiExpected<TextureHandle> create_texture(const TextureDesc &desc) = 0;
        /// Destroys the texture identified by the supplied parameters.
        ///
        /// @param handle Handle identifying the target object or resource.
        ///
        /// @note Concrete implementations define backend-specific failure details and must honor this declaration's result/error contract.
        /// @note This function does not throw exceptions.
        virtual void destroy_texture(TextureHandle handle) noexcept = 0;

        /// Placed resources: textures that share one block of device memory (aliasing), for transient resources whose uses do not overlap in time.
        /// `create_memory_heap` allocates a block big enough, and of a memory type usable, for every texture in `members` (the largest of each
        /// requirement); `create_placed_texture` then creates a texture of any member's description on it. Textures on one heap overlap: only one
        /// may be in use at a time, and the next user must start from `TextureLayout::Undefined` (contents are not preserved). Destroy the
        /// textures before their heap. Backends without placed memory return `Unsupported`.
        [[nodiscard]] virtual RhiExpected<MemoryHeapHandle> create_memory_heap(span<const TextureDesc> members, const char *label = nullptr) {
            (void)members;
            (void)label;
            return rhi_error(RhiErrorCode::Unsupported, "this backend has no placed (aliasing) memory");
        }
        [[nodiscard]] virtual RhiExpected<TextureHandle> create_placed_texture(MemoryHeapHandle heap, const TextureDesc &desc) {
            (void)heap;
            (void)desc;
            return rhi_error(RhiErrorCode::Unsupported, "this backend has no placed (aliasing) memory");
        }
        virtual void destroy_memory_heap(MemoryHeapHandle heap) noexcept { (void)heap; }

        /// Creates a texture view from the supplied parameters.
        ///
        /// @param desc Description of the resource or operation to perform.
        ///
        /// @return Returns the value alternative on success; the error alternative describes why the operation failed.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        [[nodiscard]] virtual RhiExpected<TextureViewHandle> create_texture_view(const TextureViewDesc &desc) = 0;
        /// Destroys the texture view identified by the supplied parameters.
        ///
        /// @param handle Handle identifying the target object or resource.
        ///
        /// @note Concrete implementations define backend-specific failure details and must honor this declaration's result/error contract.
        /// @note This function does not throw exceptions.
        virtual void destroy_texture_view(TextureViewHandle handle) noexcept = 0;

        /// Creates a sampler from the supplied parameters.
        ///
        /// @param desc Description of the resource or operation to perform.
        ///
        /// @return Returns the value alternative on success; the error alternative describes why the operation failed.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        [[nodiscard]] virtual RhiExpected<SamplerHandle> create_sampler(const SamplerDesc &desc) = 0;
        /// Destroys the sampler identified by the supplied parameters.
        ///
        /// @param handle Handle identifying the target object or resource.
        ///
        /// @note Concrete implementations define backend-specific failure details and must honor this declaration's result/error contract.
        /// @note This function does not throw exceptions.
        virtual void destroy_sampler(SamplerHandle handle) noexcept = 0;

        /// Creates a shader module from the supplied parameters.
        ///
        /// @param desc Description of the resource or operation to perform.
        ///
        /// @return Returns the value alternative on success; the error alternative describes why the operation failed.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        [[nodiscard]] virtual RhiExpected<ShaderModuleHandle> create_shader_module(const ShaderModuleDesc &desc) = 0;
        /// Destroys the shader module identified by the supplied parameters.
        ///
        /// @param handle Handle identifying the target object or resource.
        ///
        /// @note Concrete implementations define backend-specific failure details and must honor this declaration's result/error contract.
        /// @note This function does not throw exceptions.
        virtual void destroy_shader_module(ShaderModuleHandle handle) noexcept = 0;

        /// Creates a bind group layout from the supplied parameters.
        ///
        /// @param desc Description of the resource or operation to perform.
        ///
        /// @return Returns the value alternative on success; the error alternative describes why the operation failed.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        [[nodiscard]] virtual RhiExpected<BindGroupLayoutHandle> create_bind_group_layout(const BindGroupLayoutDesc &desc) = 0;
        /// Destroys the bind group layout identified by the supplied parameters.
        ///
        /// @param handle Handle identifying the target object or resource.
        ///
        /// @note Concrete implementations define backend-specific failure details and must honor this declaration's result/error contract.
        /// @note This function does not throw exceptions.
        virtual void destroy_bind_group_layout(BindGroupLayoutHandle handle) noexcept = 0;

        /// Creates a bind group from the supplied parameters.
        ///
        /// @param desc Description of the resource or operation to perform.
        ///
        /// @return Returns the value alternative on success; the error alternative describes why the operation failed.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        [[nodiscard]] virtual RhiExpected<BindGroupHandle> create_bind_group(const BindGroupDesc &desc) = 0;
        /// Destroys the bind group identified by the supplied parameters.
        ///
        /// @param handle Handle identifying the target object or resource.
        ///
        /// @note Concrete implementations define backend-specific failure details and must honor this declaration's result/error contract.
        /// @note This function does not throw exceptions.
        virtual void destroy_bind_group(BindGroupHandle handle) noexcept = 0;

        /// Creates a pipeline layout from the supplied parameters.
        ///
        /// @param desc Description of the resource or operation to perform.
        ///
        /// @return Returns the value alternative on success; the error alternative describes why the operation failed.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        [[nodiscard]] virtual RhiExpected<PipelineLayoutHandle> create_pipeline_layout(const PipelineLayoutDesc &desc) = 0;
        /// Destroys the pipeline layout identified by the supplied parameters.
        ///
        /// @param handle Handle identifying the target object or resource.
        ///
        /// @note Concrete implementations define backend-specific failure details and must honor this declaration's result/error contract.
        /// @note This function does not throw exceptions.
        virtual void destroy_pipeline_layout(PipelineLayoutHandle handle) noexcept = 0;

        /// Creates a render pipeline from the supplied parameters.
        ///
        /// @param desc Description of the resource or operation to perform.
        ///
        /// @return Returns the value alternative on success; the error alternative describes why the operation failed.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        [[nodiscard]] virtual RhiExpected<RenderPipelineHandle> create_render_pipeline(const RenderPipelineDesc &desc) = 0;
        /// Destroys the render pipeline identified by the supplied parameters.
        ///
        /// @param handle Handle identifying the target object or resource.
        ///
        /// @note Concrete implementations define backend-specific failure details and must honor this declaration's result/error contract.
        /// @note This function does not throw exceptions.
        virtual void destroy_render_pipeline(RenderPipelineHandle handle) noexcept = 0;

        /// Creates a compute pipeline from the supplied parameters.
        ///
        /// @param desc Description of the resource or operation to perform.
        ///
        /// @return Returns the value alternative on success; the error alternative describes why the operation failed.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        [[nodiscard]] virtual RhiExpected<ComputePipelineHandle> create_compute_pipeline(const ComputePipelineDesc &desc) = 0;
        /// Destroys the compute pipeline identified by the supplied parameters.
        ///
        /// @param handle Handle identifying the target object or resource.
        ///
        /// @note Concrete implementations define backend-specific failure details and must honor this declaration's result/error contract.
        /// @note This function does not throw exceptions.
        virtual void destroy_compute_pipeline(ComputePipelineHandle handle) noexcept = 0;

        /// Creates a ray tracing pipeline from the supplied parameters.
        ///
        /// @param desc Description of the resource or operation to perform.
        ///
        /// @return Returns the value alternative on success; the error alternative describes why the operation failed.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        [[nodiscard]] virtual RhiExpected<RayTracingPipelineHandle> create_ray_tracing_pipeline(
            const RayTracingPipelineDesc &desc) = 0;
        /// Destroys the ray tracing pipeline identified by the supplied parameters.
        ///
        /// @param handle Handle identifying the target object or resource.
        ///
        /// @note Concrete implementations define backend-specific failure details and must honor this declaration's result/error contract.
        /// @note This function does not throw exceptions.
        virtual void destroy_ray_tracing_pipeline(RayTracingPipelineHandle handle) noexcept = 0;
        /// Writes ray tracing shader group handles to the associated destination.
        ///
        /// @param pipeline Pipeline used or affected by the operation.
        /// @param first_group `first_group` value used by the operation.
        /// @param group_count Number of elements or operations to process.
        /// @param dst Destination value or resource.
        ///
        /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        [[nodiscard]] virtual RhiResult write_ray_tracing_shader_group_handles(
            RayTracingPipelineHandle pipeline,
            u32 first_group,
            u32 group_count,
            span<std::byte> dst) = 0;

        /// Performs the acceleration structure build sizes operation for `RhiDevice` using the supplied arguments.
        ///
        /// @param desc Description of the resource or operation to perform.
        ///
        /// @return Returns the value alternative on success; the error alternative describes why the operation failed.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        [[nodiscard]] virtual RhiExpected<AccelerationStructureBuildSizes> acceleration_structure_build_sizes(
            const AccelerationStructureBuildDesc &desc) const = 0;
        /// Creates a acceleration structure from the supplied parameters.
        ///
        /// @param desc Description of the resource or operation to perform.
        ///
        /// @return Returns the value alternative on success; the error alternative describes why the operation failed.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        [[nodiscard]] virtual RhiExpected<AccelerationStructureHandle> create_acceleration_structure(
            const AccelerationStructureDesc &desc) = 0;
        /// Destroys the acceleration structure identified by the supplied parameters.
        ///
        /// @param handle Handle identifying the target object or resource.
        ///
        /// @note Concrete implementations define backend-specific failure details and must honor this declaration's result/error contract.
        /// @note This function does not throw exceptions.
        virtual void destroy_acceleration_structure(AccelerationStructureHandle handle) noexcept = 0;

        /// Reports the backing-storage and build-scratch sizes an opacity micromap with this usage
        /// table would need. Requires Feature::OpacityMicromap.
        ///
        /// @param desc Description of the resource or operation to perform.
        ///
        /// @return Returns the value alternative on success; the error alternative describes why the operation failed.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        [[nodiscard]] virtual RhiExpected<OpacityMicromapBuildSizes> opacity_micromap_build_sizes(
            const OpacityMicromapDesc &desc) const = 0;
        /// Creates an opacity micromap from the supplied parameters. Requires Feature::OpacityMicromap.
        ///
        /// @param desc Description of the resource or operation to perform.
        /// @param size Backing-storage size, from a prior opacity_micromap_build_sizes() call.
        ///
        /// @return Returns the value alternative on success; the error alternative describes why the operation failed.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        [[nodiscard]] virtual RhiExpected<OpacityMicromapHandle> create_opacity_micromap(
            const OpacityMicromapDesc &desc, u64 size) = 0;
        /// Destroys the opacity micromap identified by the supplied parameters.
        ///
        /// @param handle Handle identifying the target object or resource.
        ///
        /// @note Concrete implementations define backend-specific failure details and must honor this declaration's result/error contract.
        /// @note This function does not throw exceptions.
        virtual void destroy_opacity_micromap(OpacityMicromapHandle handle) noexcept = 0;


        /// Performs the buffer device address operation for `RhiDevice` using the supplied arguments.
        ///
        /// @param buffer Buffer used or affected by the operation.
        ///
        /// @return Returns the value alternative on success; the error alternative describes why the operation failed.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        [[nodiscard]] virtual RhiExpected<u64> buffer_device_address(BufferHandle buffer) const = 0;


        /// Performs the acceleration structure device address operation for `RhiDevice` using the supplied arguments.
        ///
        /// @param handle Handle identifying the target object or resource.
        ///
        /// @return Returns the value alternative on success; the error alternative describes why the operation failed.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        [[nodiscard]] virtual RhiExpected<u64> acceleration_structure_device_address(
            AccelerationStructureHandle handle) const = 0;


        /// Writes buffer to the associated destination.
        ///
        /// @param buffer Buffer used or affected by the operation.
        /// @param offset Offset from the beginning of the relevant range or buffer.
        /// @param data Data consumed or referenced by the operation.
        ///
        /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        [[nodiscard]] virtual RhiResult write_buffer(BufferHandle buffer, u64 offset, span<const std::byte> data) = 0;

        /// Writes several ranges, possibly of several buffers, in one go. The result is the same as `write_buffer` for each in order; the
        /// point is cost: a backend that has to stage a write to device-local memory (a copy on the GPU, then a wait) can do all of them
        /// with one staging buffer, one submission and one wait instead of one each. Use it where a resource is made of several writes
        /// (a mesh's vertices and its indices). The default writes them one at a time.
        [[nodiscard]] virtual RhiResult write_buffers(span<const BufferWrite> writes);

        /// Writes the first contents of a texture that nothing has used yet, without the calling thread waiting for the GPU: the data is staged, copied on a
        /// queue other than the graphics queue where the device has one (the texture was created with `TextureDesc::concurrent_queue_classes` naming that queue's
        /// class), left in `ShaderReadOnly`, and every later queue submission waits for the copy. The texture must be in `Undefined` (just created, or just
        /// re-created after a device switch) and not yet read or written by anything: there is no ordering against earlier GPU work, which is exactly what makes
        /// it free to overlap it. Destroying the texture waits for a copy still writing it.
        ///
        /// @return `RhiErrorCode::Unsupported` when the device or the texture cannot do it (no second queue family, an exclusive texture, a depth format, a
        ///         backend without it); the caller then uploads through a command encoder and a fence as before.
        [[nodiscard]] virtual RhiResult write_texture(TextureHandle texture, span<const TextureWrite> regions);


        /// Maps buffer for access.
        ///
        /// @param buffer Buffer used or affected by the operation.
        ///
        /// @return Returns the value alternative on success; the error alternative describes why the operation failed.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        [[nodiscard]] virtual RhiExpected<span<std::byte>> map_buffer(BufferHandle buffer) = 0;
        /// Unmaps buffer.
        ///
        /// @param buffer Buffer used or affected by the operation.
        ///
        /// @note Concrete implementations define backend-specific failure details and must honor this declaration's result/error contract.
        /// @note This function does not throw exceptions.
        virtual void unmap_buffer(BufferHandle buffer) noexcept = 0;


        /// Creates a command encoder from the supplied parameters.
        ///
        /// @return Returns the value alternative on success; the error alternative describes why the operation failed.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        [[nodiscard]] RhiExpected<unique_ptr<CommandEncoder>> create_command_encoder();
        /// Creates a command encoder from the supplied parameters.
        ///
        /// @param desc Description of the resource or operation to perform.
        ///
        /// @return Returns the value alternative on success; the error alternative describes why the operation failed.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        [[nodiscard]] virtual RhiExpected<unique_ptr<CommandEncoder>> create_command_encoder(
            const CommandEncoderDesc &desc) = 0;
        /// Destroys the command buffer identified by the supplied parameters.
        ///
        /// @param handle Handle identifying the target object or resource.
        ///
        /// @note Concrete implementations define backend-specific failure details and must honor this declaration's result/error contract.
        /// @note This function does not throw exceptions.
        virtual void destroy_command_buffer(CommandBufferHandle handle) noexcept = 0;

        /// Creates a render bundle encoder from the supplied parameters.
        ///
        /// @param desc Description of the resource or operation to perform.
        ///
        /// @return Returns the value alternative on success; the error alternative describes why the operation failed.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        [[nodiscard]] virtual RhiExpected<unique_ptr<RenderBundleEncoder>> create_render_bundle_encoder(
            const RenderBundleDesc &desc) = 0;
        /// Destroys the render bundle identified by the supplied parameters.
        ///
        /// @param handle Handle identifying the target object or resource.
        ///
        /// @note Concrete implementations define backend-specific failure details and must honor this declaration's result/error contract.
        /// @note This function does not throw exceptions.
        virtual void destroy_render_bundle(RenderBundleHandle handle) noexcept = 0;

        /// Submits the requested work.
        ///
        /// @param command_buffers Buffer used or affected by the operation.
        ///
        /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        [[nodiscard]] RhiResult submit(span<const CommandBufferHandle> command_buffers);
        /// Submits the requested work.
        ///
        /// @param desc Description of the resource or operation to perform.
        ///
        /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        [[nodiscard]] virtual RhiResult submit(const SubmitDesc &desc) = 0;


        /// Creates a surface from the supplied parameters.
        ///
        /// @param desc Description of the resource or operation to perform.
        ///
        /// @return Returns the value alternative on success; the error alternative describes why the operation failed.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        [[nodiscard]] virtual RhiExpected<SurfaceHandle> create_surface(const SurfaceDesc &desc) = 0;
        /// Destroys the surface identified by the supplied parameters.
        ///
        /// @param handle Handle identifying the target object or resource.
        ///
        /// @note Concrete implementations define backend-specific failure details and must honor this declaration's result/error contract.
        /// @note This function does not throw exceptions.
        virtual void destroy_surface(SurfaceHandle handle) noexcept = 0;

        /// Creates a swapchain from the supplied parameters.
        ///
        /// @param desc Description of the resource or operation to perform.
        ///
        /// @return Returns the value alternative on success; the error alternative describes why the operation failed.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        [[nodiscard]] virtual RhiExpected<SwapchainHandle> create_swapchain(const SwapchainDesc &desc) = 0;
        /// Destroys the swapchain identified by the supplied parameters.
        ///
        /// @param handle Handle identifying the target object or resource.
        ///
        /// @note Concrete implementations define backend-specific failure details and must honor this declaration's result/error contract.
        /// @note This function does not throw exceptions.
        virtual void destroy_swapchain(SwapchainHandle handle) noexcept = 0;


        /// Presents the completed frame to the target surface or swapchain.
        ///
        /// @param handle Handle identifying the target object or resource.
        ///
        /// @return Returns the value produced by the operation.
        /// @note Concrete implementations define backend-specific failure details and must honor this declaration's result/error contract.
        /// @note This function does not throw exceptions.
        [[nodiscard]] virtual PresentationResolution presentation_resolution(SwapchainHandle handle) const noexcept = 0;


        /// Queries HDR capabilities from the active backend or runtime state.
        ///
        /// @param handle Handle identifying the target object or resource.
        ///
        /// @return Returns the value alternative on success; the error alternative describes why the operation failed.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        [[nodiscard]] virtual RhiExpected<SurfaceHdrCapabilityQuery> query_hdr_capabilities(
            SurfaceHandle handle) const = 0;


        /// Updates HDR content light level from the supplied values.
        ///
        /// @param handle Handle identifying the target object or resource.
        /// @param update `update` value used by the operation.
        ///
        /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        [[nodiscard]] virtual RhiResult update_hdr_content_light_level(
            SwapchainHandle handle,
            const HdrContentLightLevelUpdate &update) = 0;


        /// Acquires next texture.
        ///
        /// @param swapchain Swapchain used or affected by the operation.
        /// @param frame_slot_index Zero-based index of the target element or entry.
        ///
        /// @return Returns the value alternative on success; the error alternative describes why the operation failed.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        [[nodiscard]] virtual RhiExpected<SurfaceTexture> acquire_next_texture(SwapchainHandle swapchain, u32 frame_slot_index) = 0;


        /// Presents the completed frame to the target surface or swapchain.
        ///
        /// @param desc Description of the resource or operation to perform.
        /// @param queue_lock_wait_ms Queue used or affected by the operation.
        ///
        /// @return Returns the value alternative on success; the error alternative describes why the operation failed.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        [[nodiscard]] virtual RhiExpected<PresentOutcome> present(const PresentDesc &desc, f64 *queue_lock_wait_ms = nullptr) = 0;

        /// Presentation-engine timing supported by `swapchain` (frame pacing; see plans/frame-pacing.md).
        /// Backends without any report everything unsupported.
        ///
        /// @note This function does not throw exceptions.
        [[nodiscard]] virtual PresentTimingCapabilities present_timing_capabilities(SwapchainHandle swapchain) const noexcept {
            (void)swapchain;
            return {};
        }

        /// The presentation engine's refresh duration and fixed/variable refresh mode for `swapchain`.
        ///
        /// @return The timing, or `RhiErrorCode::Unsupported` without presentation-engine timing.
        [[nodiscard]] virtual RhiExpected<SwapchainTiming> swapchain_timing(SwapchainHandle swapchain) {
            (void)swapchain;
            return rhi_error(RhiErrorCode::Unsupported, "swapchain_timing: this backend has no presentation-engine timing.");
        }

        /// Blocks until the present carrying `present_id` has reached the display (or been replaced without being
        /// shown), or `timeout_ns` elapses. May run concurrently with `present()` on another thread, but not with
        /// swapchain creation/destruction.
        ///
        /// @return `true` once presented, `false` on timeout; `RhiErrorCode::Unsupported` without present wait.
        [[nodiscard]] virtual RhiExpected<bool> wait_for_present(SwapchainHandle swapchain, u64 present_id, u64 timeout_ns) {
            (void)swapchain;
            (void)present_id;
            (void)timeout_ns;
            return rhi_error(RhiErrorCode::Unsupported, "wait_for_present: this backend has no present wait.");
        }

        /// Appends to `out` every completed display timing the presentation engine has collected for `swapchain`
        /// since the last call, in present order. Each result is reported once.
        ///
        /// @return `RhiErrorCode::Unsupported` without display timing feedback.
        [[nodiscard]] virtual RhiResult drain_past_presentation_timings(SwapchainHandle swapchain,
                                                                        std::vector<PastPresentTiming> &out) {
            (void)swapchain;
            (void)out;
            return rhi_error(RhiErrorCode::Unsupported,
                             "drain_past_presentation_timings: this backend has no display timing feedback.");
        }


        /// Creates a semaphore from the supplied parameters.
        ///
        /// @param desc Description of the resource or operation to perform.
        ///
        /// @return Returns the value alternative on success; the error alternative describes why the operation failed.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        [[nodiscard]] virtual RhiExpected<SemaphoreHandle> create_semaphore(const SemaphoreDesc &desc) = 0;
        /// Destroys the semaphore identified by the supplied parameters.
        ///
        /// @param handle Handle identifying the target object or resource.
        ///
        /// @note Concrete implementations define backend-specific failure details and must honor this declaration's result/error contract.
        /// @note This function does not throw exceptions.
        virtual void destroy_semaphore(SemaphoreHandle handle) noexcept = 0;
        /// Performs the semaphore value operation for `RhiDevice` using the supplied arguments.
        ///
        /// @param handle Handle identifying the target object or resource.
        ///
        /// @return Returns the value alternative on success; the error alternative describes why the operation failed.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        [[nodiscard]] virtual RhiExpected<u64> semaphore_value(SemaphoreHandle handle) const = 0;
        /// Waits for semaphore to complete.
        ///
        /// @param handle Handle identifying the target object or resource.
        /// @param value Value consumed by the operation.
        /// @param timeout_ns Maximum amount of time to wait before giving up.
        ///
        /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        [[nodiscard]] virtual RhiResult wait_semaphore(SemaphoreHandle handle,
                                                       u64 value,
                                                       u64 timeout_ns = wait_forever) = 0;
        /// Signals semaphore.
        ///
        /// @param handle Handle identifying the target object or resource.
        /// @param value Value consumed by the operation.
        ///
        /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        [[nodiscard]] virtual RhiResult signal_semaphore(SemaphoreHandle handle, u64 value) = 0;

        /// Creates a fence from the supplied parameters.
        ///
        /// @param desc Description of the resource or operation to perform.
        ///
        /// @return Returns the value alternative on success; the error alternative describes why the operation failed.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        [[nodiscard]] virtual RhiExpected<FenceHandle> create_fence(const FenceDesc &desc) = 0;
        /// Destroys the fence identified by the supplied parameters.
        ///
        /// @param handle Handle identifying the target object or resource.
        ///
        /// @note Concrete implementations define backend-specific failure details and must honor this declaration's result/error contract.
        /// @note This function does not throw exceptions.
        virtual void destroy_fence(FenceHandle handle) noexcept = 0;


        /// Waits for fences to complete.
        ///
        /// @param fences Fence used or affected by the operation.
        /// @param wait_all `wait_all` value used by the operation.
        /// @param timeout_ns Maximum amount of time to wait before giving up.
        ///
        /// @return Returns the value alternative on success; the error alternative describes why the operation failed.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        [[nodiscard]] virtual RhiExpected<bool> wait_fences(span<const FenceHandle> fences,
                                                            bool wait_all = true,
                                                            u64 timeout_ns = wait_forever) = 0;
        /// Resets fences to its baseline state.
        ///
        /// @param fences Fence used or affected by the operation.
        ///
        /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        [[nodiscard]] virtual RhiResult reset_fences(span<const FenceHandle> fences) = 0;


        /// Creates a query set from the supplied parameters.
        ///
        /// @param desc Description of the resource or operation to perform.
        ///
        /// @return Returns the value alternative on success; the error alternative describes why the operation failed.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        [[nodiscard]] virtual RhiExpected<QuerySetHandle> create_query_set(const QuerySetDesc &desc) = 0;
        /// Destroys the query set identified by the supplied parameters.
        ///
        /// @param handle Handle identifying the target object or resource.
        ///
        /// @note Concrete implementations define backend-specific failure details and must honor this declaration's result/error contract.
        /// @note This function does not throw exceptions.
        virtual void destroy_query_set(QuerySetHandle handle) noexcept = 0;


        /// Returns the query set results associated with this `RhiDevice`.
        ///
        /// @param query_set `query_set` value used by the operation.
        /// @param first First position or element included in the operation.
        /// @param count Number of elements or operations to process.
        /// @param dst Destination value or resource.
        /// @param stride `stride` value used by the operation.
        /// @param flags Flags controlling optional behavior.
        ///
        /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        [[nodiscard]] virtual RhiResult get_query_set_results(QuerySetHandle query_set, u32 first, u32 count, span<std::byte> dst, u64 stride, QueryResultFlags flags = QueryResultFlags::Result64Bit) = 0;


        /// Resets query set to its baseline state.
        ///
        /// @param query_set `query_set` value used by the operation.
        /// @param first First position or element included in the operation.
        /// @param count Number of elements or operations to process.
        ///
        /// @note Concrete implementations define backend-specific failure details and must honor this declaration's result/error contract.
        /// @note This function does not throw exceptions.
        virtual void reset_query_set(QuerySetHandle query_set, u32 first, u32 count) noexcept = 0;


        /// Waits for idle to complete.
        ///
        /// @note Concrete implementations define backend-specific failure details and must honor this declaration's result/error contract.
        /// @note This function does not throw exceptions.
        virtual void wait_idle() noexcept = 0;

        /// Every live GPU allocation of this device, by kind, with the allocator's own total to compare against: a nonzero
        /// `untracked_bytes()` means memory was allocated without being registered. The same registry frees anything still alive
        /// when the device shuts down.
        ///
        /// @return The report, or `RhiErrorCode::Unsupported` when the backend does not track its allocations.
        [[nodiscard]] virtual RhiExpected<MemoryReport> memory_report() const {
            return rhi_error(RhiErrorCode::Unsupported, "memory_report: this backend does not track its allocations.");
        }

        /// The registry behind `memory_report`, or null when the backend does not track. An application that allocates GPU memory itself (through
        /// the device's native handles, or another API) registers it with `track_external` so it shows beside the engine's; nothing limits what
        /// it may allocate.
        [[nodiscard]] virtual AllocationTracker *allocation_tracker() noexcept { return nullptr; }

        /// How much memory this process is using on the device and how much it may use before the operating system starts evicting, per heap.
        /// Use it to shrink caches or lower texture quality before an allocation fails or the OS pages the working set out from under a frame.
        /// Cheap enough to call once per frame.
        ///
        /// @return The heaps, or `RhiErrorCode::Unsupported` when the backend has no way to know (WebGPU).
        [[nodiscard]] virtual RhiExpected<MemoryBudget> memory_budget() const {
            return rhi_error(RhiErrorCode::Unsupported, "memory_budget: this backend does not report memory usage.");
        }

        /// How the CPU can reach this device's fast memory (see `HostVisibleDeviceMemoryKind`). When `usable()`, the backend writes device-local
        /// buffers directly instead of staging them, and places host-written buffers the GPU reads every frame (uniforms, vertex data) in fast
        /// memory. `STURDY_RHI_REBAR=0` turns that off, `=1` is the default; the answer here still describes the hardware.
        [[nodiscard]] virtual HostVisibleDeviceMemory host_visible_device_memory() const noexcept { return {}; }

        /// What the driver can say about why the device was just lost: the fault description and faulting addresses (VK_EXT_device_fault),
        /// or the removal reason and the last GPU work that ran (D3D12 device-removed reason and DRED). Call it after an operation reported
        /// `RhiErrorCode::DeviceLost`, before the device is destroyed. Empty when the backend has nothing to report or the device is fine.
        [[nodiscard]] virtual std::string device_lost_report() noexcept { return {}; }

      protected:
        /// Constructs a `RhiDevice` in its default state.
        ///
        /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
        RhiDevice() = default;
    };

} // namespace SFT::RHI
