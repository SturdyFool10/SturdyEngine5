#pragma once

// Objective-C++ only. The Metal RHI device. Experimental and uncompiled: see plans/metal-backend.md.


#include <Foundation/Foundation.hpp>

#include <atomic>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include <RHI/HandlePool.hpp>
#include <RHI/RHI.hpp>

#include <Core/Metal/RHI/MetalConvert.hpp>

namespace SFT::Core::Metal {

    using std::span;
    using std::unique_ptr;
    using std::vector;

    [[nodiscard]] rhi::RhiError metal_error(std::string_view what, std::string_view detail = {});
    [[nodiscard]] rhi::RhiError unsupported_by_metal(std::string_view what);

    struct BufferEntry {
        id<MTLBuffer> buffer = nil;
        u64 size = 0;
        rhi::MemoryLocation memory = rhi::MemoryLocation::DeviceLocal;
    };

    struct TextureEntry {
        id<MTLTexture> texture = nil;
        rhi::Format format = rhi::Format::Undefined;
        rhi::Extent3D extent{};
        u32 mip_levels = 1;
        u32 samples = 1;
        rhi::TextureDimension dimension = rhi::TextureDimension::Dim2D;
    };

    struct TextureViewEntry {
        id<MTLTexture> view = nil;
        rhi::TextureHandle texture{};
        rhi::Format format = rhi::Format::Undefined;
    };

    struct SamplerEntry {
        id<MTLSamplerState> sampler = nil;
    };

    struct ShaderModuleEntry {
        id<MTLLibrary> library = nil;
        /// Threadgroup size per compute entry point, read back from the trailer the shader compiler appends (see ShaderImpl.cpp).
        u32 threads[3] = {0, 0, 0};
    };

    struct BindGroupLayoutEntryRecord {
        vector<rhi::BindGroupLayoutEntry> entries;
    };

    /// One resolved binding of a bind group: what to bind at which slot, for which stages.
    struct ResolvedBinding {
        rhi::BindingType type = rhi::BindingType::UniformBuffer;
        u32 slot = 0;
        rhi::ShaderStage visibility = rhi::ShaderStage::None;
        bool dynamic_offset = false;
        id<MTLBuffer> buffer = nil;
        u64 offset = 0;
        id<MTLTexture> texture = nil;
        id<MTLSamplerState> sampler = nil;
        /// Set only for a combined image-sampler; the sampler slot is then this, the texture slot is `slot`.
        u32 sampler_slot = ~0u;
    };

    struct BindGroupRecord {
        vector<ResolvedBinding> bindings;
    };

    struct PipelineLayoutRecord {
        vector<rhi::PushConstantRange> push_constants;
        u32 push_size = 0;
    };

    struct RenderPipelineRecord {
        id<MTLRenderPipelineState> state = nil;
        id<MTLDepthStencilState> depth_stencil = nil;
        MTLPrimitiveType topology = MTLPrimitiveTypeTriangle;
        MTLCullMode cull = MTLCullModeBack;
        MTLWinding winding = MTLWindingCounterClockwise;
        MTLTriangleFillMode fill = MTLTriangleFillModeFill;
        MTLDepthClipMode depth_clip = MTLDepthClipModeClip;
        f32 depth_bias = 0.0f;
        f32 depth_slope = 0.0f;
        f32 depth_clamp = 0.0f;
        rhi::PipelineLayoutHandle layout{};
    };

    struct ComputePipelineRecord {
        id<MTLComputePipelineState> state = nil;
        MTLSize threads = {1, 1, 1};
        rhi::PipelineLayoutHandle layout{};
    };

    struct CommandBufferRecord {
        id<MTLCommandBuffer> command_buffer = nil;
        /// A Metal command buffer can be committed exactly once, so a `MultiSubmit` buffer cannot be resubmitted.
        bool committed = false;
    };

    struct QuerySetRecord {
        rhi::QueryType type = rhi::QueryType::Occlusion;
        u32 count = 0;
        id<MTLBuffer> results = nil;
    };

    struct SemaphoreRecord {
        id<MTLSharedEvent> event = nil;
    };

    /// Fences are completion flags a command buffer's completion handler raises; a condition variable lets `wait_fences` sleep on them.
    struct FenceRecord {
        std::mutex mutex;
        std::condition_variable cv;
        bool signaled = false;
    };

    struct SurfaceRecord {
        void *window = nullptr; // the NSWindow, owned by the window system
        CAMetalLayer *layer = nil;
        std::string label;
    };

    struct SwapchainSlot {
        id<CAMetalDrawable> drawable = nil;
        rhi::TextureHandle texture{};
        rhi::TextureViewHandle view{};
        bool presented_by_submit = false;
    };

    struct SwapchainRecord {
        rhi::SurfaceHandle surface{};
        rhi::PresentationResolution resolution{};
        u32 width = 0;
        u32 height = 0;
        vector<SwapchainSlot> slots;
    };

    class MetalCommandEncoder;

    class MetalDevice final : public rhi::RhiDevice {
      public:
        MetalDevice(id<MTLDevice> device, rhi::AdapterInfo info, rhi::DeviceLimits limits, rhi::FeatureSet features,
                    rhi::FeatureProperties properties);
        ~MetalDevice() override;

        [[nodiscard]] id<MTLDevice> mtl_device() const noexcept { return device_; }
        [[nodiscard]] id<MTLCommandQueue> mtl_queue() const noexcept { return queue_; }

        [[nodiscard]] rhi::BackendType backend_type() const noexcept override { return rhi::BackendType::Metal; }
        [[nodiscard]] const rhi::AdapterInfo &adapter_info() const noexcept override { return adapter_info_; }
        [[nodiscard]] const rhi::DeviceLimits &limits() const noexcept override { return limits_; }
        [[nodiscard]] rhi::FormatCapabilities format_capabilities(rhi::Format format) const noexcept override;
        [[nodiscard]] const rhi::FeatureNegotiationReport &feature_negotiation_report() const noexcept override { return report_; }
        [[nodiscard]] const rhi::FeatureSet &enabled_features() const noexcept override { return features_; }
        [[nodiscard]] const rhi::FeatureProperties &feature_properties() const noexcept override { return properties_; }
        [[nodiscard]] span<const rhi::QueueInfo> queue_infos() const noexcept override { return queue_infos_; }
        [[nodiscard]] span<const rhi::ExtensionId> enabled_extensions() const noexcept override { return {}; }
        [[nodiscard]] rhi::RhiDeviceExtension *extension_interface(rhi::ExtensionId) noexcept override { return nullptr; }

        [[nodiscard]] rhi::RhiExpected<rhi::BufferHandle> create_buffer(const rhi::BufferDesc &desc) override;
        void destroy_buffer(rhi::BufferHandle handle) noexcept override;
        [[nodiscard]] rhi::RhiExpected<rhi::TextureHandle> create_texture(const rhi::TextureDesc &desc) override;
        void destroy_texture(rhi::TextureHandle handle) noexcept override;
        [[nodiscard]] rhi::RhiExpected<rhi::TextureViewHandle> create_texture_view(const rhi::TextureViewDesc &desc) override;
        void destroy_texture_view(rhi::TextureViewHandle handle) noexcept override;
        [[nodiscard]] rhi::RhiExpected<rhi::SamplerHandle> create_sampler(const rhi::SamplerDesc &desc) override;
        void destroy_sampler(rhi::SamplerHandle handle) noexcept override;
        [[nodiscard]] rhi::RhiExpected<rhi::ShaderModuleHandle> create_shader_module(const rhi::ShaderModuleDesc &desc) override;
        void destroy_shader_module(rhi::ShaderModuleHandle handle) noexcept override;
        [[nodiscard]] rhi::RhiExpected<rhi::BindGroupLayoutHandle> create_bind_group_layout(const rhi::BindGroupLayoutDesc &desc) override;
        void destroy_bind_group_layout(rhi::BindGroupLayoutHandle handle) noexcept override;
        [[nodiscard]] rhi::RhiExpected<rhi::BindGroupHandle> create_bind_group(const rhi::BindGroupDesc &desc) override;
        void destroy_bind_group(rhi::BindGroupHandle handle) noexcept override;
        [[nodiscard]] rhi::RhiExpected<rhi::PipelineLayoutHandle> create_pipeline_layout(const rhi::PipelineLayoutDesc &desc) override;
        void destroy_pipeline_layout(rhi::PipelineLayoutHandle handle) noexcept override;
        [[nodiscard]] rhi::RhiExpected<rhi::RenderPipelineHandle> create_render_pipeline(const rhi::RenderPipelineDesc &desc) override;
        void destroy_render_pipeline(rhi::RenderPipelineHandle handle) noexcept override;
        [[nodiscard]] rhi::RhiExpected<rhi::ComputePipelineHandle> create_compute_pipeline(const rhi::ComputePipelineDesc &desc) override;
        void destroy_compute_pipeline(rhi::ComputePipelineHandle handle) noexcept override;

        // Ray tracing, acceleration structures and opacity micromaps: Metal has its own ray-tracing API (MTLAccelerationStructure and
        // intersection function tables) that does not map to this RHI's pipeline model; none of it is provided.
        [[nodiscard]] rhi::RhiExpected<rhi::RayTracingPipelineHandle> create_ray_tracing_pipeline(const rhi::RayTracingPipelineDesc &) override;
        void destroy_ray_tracing_pipeline(rhi::RayTracingPipelineHandle) noexcept override {}
        [[nodiscard]] rhi::RhiResult write_ray_tracing_shader_group_handles(rhi::RayTracingPipelineHandle, u32, u32, span<std::byte>) override;
        [[nodiscard]] rhi::RhiExpected<rhi::AccelerationStructureBuildSizes> acceleration_structure_build_sizes(const rhi::AccelerationStructureBuildDesc &) const override;
        [[nodiscard]] rhi::RhiExpected<rhi::AccelerationStructureHandle> create_acceleration_structure(const rhi::AccelerationStructureDesc &) override;
        void destroy_acceleration_structure(rhi::AccelerationStructureHandle) noexcept override {}
        [[nodiscard]] rhi::RhiExpected<rhi::OpacityMicromapBuildSizes> opacity_micromap_build_sizes(const rhi::OpacityMicromapDesc &) const override;
        [[nodiscard]] rhi::RhiExpected<rhi::OpacityMicromapHandle> create_opacity_micromap(const rhi::OpacityMicromapDesc &, u64) override;
        void destroy_opacity_micromap(rhi::OpacityMicromapHandle) noexcept override {}
        [[nodiscard]] rhi::RhiExpected<u64> buffer_device_address(rhi::BufferHandle buffer) const override;
        [[nodiscard]] rhi::RhiExpected<u64> acceleration_structure_device_address(rhi::AccelerationStructureHandle) const override;

        [[nodiscard]] rhi::RhiResult write_buffer(rhi::BufferHandle buffer, u64 offset, span<const std::byte> data) override;
        [[nodiscard]] rhi::RhiExpected<span<std::byte>> map_buffer(rhi::BufferHandle buffer) override;
        void unmap_buffer(rhi::BufferHandle buffer) noexcept override;

        [[nodiscard]] rhi::RhiExpected<unique_ptr<rhi::CommandEncoder>> create_command_encoder(const rhi::CommandEncoderDesc &desc) override;
        void destroy_command_buffer(rhi::CommandBufferHandle handle) noexcept override;
        [[nodiscard]] rhi::RhiExpected<unique_ptr<rhi::RenderBundleEncoder>> create_render_bundle_encoder(const rhi::RenderBundleDesc &desc) override;
        void destroy_render_bundle(rhi::RenderBundleHandle) noexcept override {}
        [[nodiscard]] rhi::RhiResult submit(const rhi::SubmitDesc &desc) override;

        [[nodiscard]] rhi::RhiExpected<rhi::SurfaceHandle> create_surface(const rhi::SurfaceDesc &desc) override;
        void destroy_surface(rhi::SurfaceHandle handle) noexcept override;
        [[nodiscard]] rhi::RhiExpected<rhi::SwapchainHandle> create_swapchain(const rhi::SwapchainDesc &desc) override;
        void destroy_swapchain(rhi::SwapchainHandle handle) noexcept override;
        [[nodiscard]] rhi::PresentationResolution presentation_resolution(rhi::SwapchainHandle handle) const noexcept override;
        [[nodiscard]] rhi::RhiExpected<rhi::SurfaceHdrCapabilityQuery> query_hdr_capabilities(rhi::SurfaceHandle handle) const override;
        [[nodiscard]] rhi::RhiResult update_hdr_content_light_level(rhi::SwapchainHandle handle, const rhi::HdrContentLightLevelUpdate &update) override;
        [[nodiscard]] rhi::RhiExpected<rhi::SurfaceTexture> acquire_next_texture(rhi::SwapchainHandle swapchain, u32 frame_slot_index) override;
        [[nodiscard]] rhi::RhiExpected<rhi::PresentOutcome> present(const rhi::PresentDesc &desc, f64 *queue_lock_wait_ms = nullptr) override;

        [[nodiscard]] rhi::RhiExpected<rhi::SemaphoreHandle> create_semaphore(const rhi::SemaphoreDesc &desc) override;
        void destroy_semaphore(rhi::SemaphoreHandle handle) noexcept override;
        [[nodiscard]] rhi::RhiExpected<u64> semaphore_value(rhi::SemaphoreHandle handle) const override;
        [[nodiscard]] rhi::RhiResult wait_semaphore(rhi::SemaphoreHandle handle, u64 value, u64 timeout_ns = rhi::wait_forever) override;
        [[nodiscard]] rhi::RhiResult signal_semaphore(rhi::SemaphoreHandle handle, u64 value) override;
        [[nodiscard]] rhi::RhiExpected<rhi::FenceHandle> create_fence(const rhi::FenceDesc &desc) override;
        void destroy_fence(rhi::FenceHandle handle) noexcept override;
        [[nodiscard]] rhi::RhiExpected<bool> wait_fences(span<const rhi::FenceHandle> fences, bool wait_all = true, u64 timeout_ns = rhi::wait_forever) override;
        [[nodiscard]] rhi::RhiResult reset_fences(span<const rhi::FenceHandle> fences) override;

        [[nodiscard]] rhi::RhiExpected<rhi::QuerySetHandle> create_query_set(const rhi::QuerySetDesc &desc) override;
        void destroy_query_set(rhi::QuerySetHandle handle) noexcept override;
        [[nodiscard]] rhi::RhiResult get_query_set_results(rhi::QuerySetHandle query_set, u32 first, u32 count, span<std::byte> dst, u64 stride,
                                                           rhi::QueryResultFlags flags = rhi::QueryResultFlags::Result64Bit) override;
        void reset_query_set(rhi::QuerySetHandle query_set, u32 first, u32 count) noexcept override;
        void wait_idle() noexcept override;

        // Lookups used by the command encoders. They return pointers into the handle pools, valid until the resource is destroyed.
        [[nodiscard]] BufferEntry *buffer(rhi::BufferHandle handle) noexcept { return buffers_.find(handle); }
        [[nodiscard]] TextureEntry *texture(rhi::TextureHandle handle) noexcept { return textures_.find(handle); }
        [[nodiscard]] TextureViewEntry *texture_view(rhi::TextureViewHandle handle) noexcept { return texture_views_.find(handle); }
        [[nodiscard]] BindGroupRecord *bind_group(rhi::BindGroupHandle handle) noexcept { return bind_groups_.find(handle); }
        [[nodiscard]] PipelineLayoutRecord *pipeline_layout(rhi::PipelineLayoutHandle handle) noexcept { return pipeline_layouts_.find(handle); }
        [[nodiscard]] RenderPipelineRecord *render_pipeline(rhi::RenderPipelineHandle handle) noexcept { return render_pipelines_.find(handle); }
        [[nodiscard]] ComputePipelineRecord *compute_pipeline(rhi::ComputePipelineHandle handle) noexcept { return compute_pipelines_.find(handle); }
        [[nodiscard]] QuerySetRecord *query_set(rhi::QuerySetHandle handle) noexcept { return query_sets_.find(handle); }
        [[nodiscard]] rhi::CommandBufferHandle store_command_buffer(id<MTLCommandBuffer> command_buffer);
        [[nodiscard]] bool depth24_supported() const noexcept { return depth24_supported_; }

      private:
        [[nodiscard]] rhi::RhiResult wait_for_event(id<MTLSharedEvent> event, u64 value, u64 timeout_ns) const;

        id<MTLDevice> device_ = nil;
        id<MTLCommandQueue> queue_ = nil;
        rhi::AdapterInfo adapter_info_{};
        rhi::DeviceLimits limits_{};
        rhi::FeatureSet features_{};
        rhi::FeatureProperties properties_{};
        rhi::FeatureNegotiationReport report_{};
        vector<rhi::QueueInfo> queue_infos_;
        bool depth24_supported_ = false;

        rhi::HandlePool<rhi::BufferHandle, BufferEntry> buffers_;
        rhi::HandlePool<rhi::TextureHandle, TextureEntry> textures_;
        rhi::HandlePool<rhi::TextureViewHandle, TextureViewEntry> texture_views_;
        rhi::HandlePool<rhi::SamplerHandle, SamplerEntry> samplers_;
        rhi::HandlePool<rhi::ShaderModuleHandle, ShaderModuleEntry> shader_modules_;
        rhi::HandlePool<rhi::BindGroupLayoutHandle, BindGroupLayoutEntryRecord> bind_group_layouts_;
        rhi::HandlePool<rhi::BindGroupHandle, BindGroupRecord> bind_groups_;
        rhi::HandlePool<rhi::PipelineLayoutHandle, PipelineLayoutRecord> pipeline_layouts_;
        rhi::HandlePool<rhi::RenderPipelineHandle, RenderPipelineRecord> render_pipelines_;
        rhi::HandlePool<rhi::ComputePipelineHandle, ComputePipelineRecord> compute_pipelines_;
        rhi::HandlePool<rhi::CommandBufferHandle, CommandBufferRecord> command_buffers_;
        rhi::HandlePool<rhi::QuerySetHandle, QuerySetRecord> query_sets_;
        rhi::HandlePool<rhi::SemaphoreHandle, SemaphoreRecord> semaphores_;
        rhi::HandlePool<rhi::FenceHandle, std::shared_ptr<FenceRecord>> fences_;
        rhi::HandlePool<rhi::SurfaceHandle, SurfaceRecord> surfaces_;
        rhi::HandlePool<rhi::SwapchainHandle, SwapchainRecord> swapchains_;
    };

} // namespace SFT::Core::Metal
