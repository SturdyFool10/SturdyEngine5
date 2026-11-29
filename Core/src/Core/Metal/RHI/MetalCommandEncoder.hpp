#pragma once

// Objective-C++ only. Command recording for the Metal RHI device. Experimental and uncompiled: see plans/metal-backend.md.

#include <Core/Metal/RHI/MetalDevice.hpp>

namespace SFT::Core::Metal {

    class MetalCommandEncoder;

    /// State shared by render and compute pass encoders: the first error a pass recorded, and the push-constant shadow.
    class MetalRenderPassEncoder final : public rhi::RenderPassEncoder {
      public:
        MetalRenderPassEncoder(MetalCommandEncoder &parent, id<MTLRenderCommandEncoder> encoder, rhi::Extent2D extent);
        /// The render command encoder, for the bundle replay and for tools that need to reach below the RHI.
        [[nodiscard]] id<MTLRenderCommandEncoder> native() const noexcept { return encoder_; }
        ~MetalRenderPassEncoder() override;

        void set_pipeline(rhi::RenderPipelineHandle pipeline) override;
        void set_bind_group(u32 index, rhi::BindGroupHandle bind_group, span<const u32> dynamic_offsets = {}) override;
        void set_vertex_buffer(u32 slot, rhi::BufferHandle buffer, u64 offset = 0) override;
        void set_index_buffer(rhi::BufferHandle buffer, rhi::IndexFormat format, u64 offset = 0) override;
        void set_push_constants(rhi::ShaderStage stages, u32 offset, span<const std::byte> data) override;
        void set_viewport(const rhi::Viewport &viewport) override;
        void set_scissor(const rhi::Rect2D &scissor) override;
        void set_sample_locations(u32 samples_per_pixel, rhi::Extent2D grid_size, span<const rhi::SampleLocation> locations) override;
        void set_blend_constant(const rhi::ClearColor &color) override;
        void set_stencil_reference(u32 reference) override;
        void set_depth_bounds(f32 min_depth, f32 max_depth) override;
        void set_shading_rate(rhi::ShadingRate rate, rhi::ShadingRateCombiner primitive_combiner, rhi::ShadingRateCombiner attachment_combiner) override;
        void draw(const rhi::DrawArgs &args) override;
        void draw_indexed(const rhi::DrawIndexedArgs &args) override;
        void draw_mesh_tasks(const rhi::DrawMeshTasksArgs &args) override;
        void draw_indirect(rhi::BufferHandle indirect_buffer, u64 offset) override;
        void draw_indexed_indirect(rhi::BufferHandle indirect_buffer, u64 offset) override;
        void draw_indirect(rhi::BufferHandle indirect_buffer, u64 offset, u32 draw_count, u32 stride) override;
        void draw_indexed_indirect(rhi::BufferHandle indirect_buffer, u64 offset, u32 draw_count, u32 stride) override;
        void draw_indirect_count(rhi::BufferHandle indirect_buffer, u64 indirect_offset, rhi::BufferHandle count_buffer, u64 count_offset, u32 max_draws, u32 stride) override;
        void draw_indexed_indirect_count(rhi::BufferHandle indirect_buffer, u64 indirect_offset, rhi::BufferHandle count_buffer, u64 count_offset, u32 max_draws, u32 stride) override;
        void draw_mesh_tasks_indirect(rhi::BufferHandle indirect_buffer, u64 offset) override;
        void draw_mesh_tasks_indirect_count(rhi::BufferHandle indirect_buffer, u64 indirect_offset, rhi::BufferHandle count_buffer, u64 count_offset, u32 max_draws, u32 stride) override;
        void execute_bundles(span<const rhi::RenderBundleHandle> bundles) override;
        void begin_occlusion_query(rhi::QuerySetHandle query_set, u32 index) override;
        void end_occlusion_query() override;
        void end() override;

      private:
        void flush_push_constants();

        MetalCommandEncoder &parent_;
        id<MTLRenderCommandEncoder> encoder_ = nil;
        rhi::Extent2D extent_{};
        rhi::PipelineLayoutHandle layout_{};
        vector<std::byte> push_data_;
        bool push_dirty_ = false;
        bool ended_ = false;
        bool mesh_pipeline_ = false;
        MTLSize object_threads_ = {1, 1, 1};
        MTLSize mesh_threads_ = {1, 1, 1};
        MTLPrimitiveType topology_ = MTLPrimitiveTypeTriangle;
        id<MTLBuffer> index_buffer_ = nil;
        u64 index_offset_ = 0;
        MTLIndexType index_type_ = MTLIndexTypeUInt32;
        u32 index_size_ = 4;
    };

    class MetalComputePassEncoder final : public rhi::ComputePassEncoder {
      public:
        MetalComputePassEncoder(MetalCommandEncoder &parent, id<MTLComputeCommandEncoder> encoder);
        ~MetalComputePassEncoder() override;

        void set_pipeline(rhi::ComputePipelineHandle pipeline) override;
        void set_bind_group(u32 index, rhi::BindGroupHandle bind_group, span<const u32> dynamic_offsets = {}) override;
        void set_push_constants(rhi::ShaderStage stages, u32 offset, span<const std::byte> data) override;
        void dispatch(u32 group_count_x, u32 group_count_y = 1, u32 group_count_z = 1) override;
        void dispatch_indirect(rhi::BufferHandle indirect_buffer, u64 offset) override;
        void end() override;

      private:
        void flush_push_constants();

        MetalCommandEncoder &parent_;
        id<MTLComputeCommandEncoder> encoder_ = nil;
        rhi::PipelineLayoutHandle layout_{};
        MTLSize threads_ = {1, 1, 1};
        vector<std::byte> push_data_;
        bool push_dirty_ = false;
        bool ended_ = false;
    };

    class MetalCommandEncoder final : public rhi::CommandEncoder {
      public:
        MetalCommandEncoder(MetalDevice &device, const rhi::CommandEncoderDesc &desc);
        ~MetalCommandEncoder() override;

        [[nodiscard]] rhi::RhiExpected<unique_ptr<rhi::RenderPassEncoder>> begin_render_pass(const rhi::RenderPassDesc &desc) override;
        [[nodiscard]] rhi::RhiExpected<unique_ptr<rhi::ComputePassEncoder>> begin_compute_pass(const rhi::ComputePassDesc &desc) override;
        void copy_buffer_to_buffer(rhi::BufferHandle src, rhi::BufferHandle dst, const rhi::BufferCopy &region) override;
        void copy_buffer_to_texture(rhi::BufferHandle src, rhi::TextureHandle dst, const rhi::BufferTextureCopy &region) override;
        void copy_texture_to_buffer(rhi::TextureHandle src, rhi::BufferHandle dst, const rhi::BufferTextureCopy &region) override;
        void copy_texture_to_texture(rhi::TextureHandle src, rhi::TextureHandle dst, const rhi::TextureCopy &region) override;
        void blit_texture(rhi::TextureHandle src, rhi::TextureHandle dst, const rhi::TextureBlit &region, rhi::Filter filter) override;
        void fill_buffer(rhi::BufferHandle buffer, u64 offset, u64 size, u32 value) override;
        void update_buffer(rhi::BufferHandle buffer, u64 offset, span<const std::byte> data) override;
        void clear_color_texture(rhi::TextureHandle texture, const rhi::ClearColor &color, const rhi::TextureSubresourceRange &range) override;
        void clear_depth_stencil_texture(rhi::TextureHandle texture, const rhi::ClearDepthStencil &value, const rhi::TextureSubresourceRange &range) override;
        void build_acceleration_structures(span<const rhi::AccelerationStructureBuildDesc> builds) override;
        void build_opacity_micromaps(span<const rhi::OpacityMicromapBuildDesc> builds) override;
        void copy_acceleration_structure(const rhi::AccelerationStructureCopyDesc &copy) override;
        void set_ray_tracing_pipeline(rhi::RayTracingPipelineHandle pipeline) override;
        void trace_rays(const rhi::TraceRaysDesc &desc) override;
        void barrier(span<const rhi::GlobalBarrier> global_barriers, span<const rhi::BufferBarrier> buffer_barriers,
                     span<const rhi::TextureBarrier> texture_barriers) override;
        void reset_query_set(rhi::QuerySetHandle query_set, u32 first, u32 count) override;
        void write_timestamp(rhi::PipelineStage stage, rhi::QuerySetHandle query_set, u32 index) override;
        void begin_pipeline_statistics_query(rhi::QuerySetHandle query_set, u32 index) override;
        void end_pipeline_statistics_query() override;
        void resolve_query_set(rhi::QuerySetHandle query_set, u32 first, u32 count, rhi::BufferHandle dst, u64 dst_offset, u64 stride,
                               rhi::QueryResultFlags flags) override;
        void push_debug_group(const char *label) override;
        void pop_debug_group() override;
        [[nodiscard]] rhi::RhiExpected<rhi::CommandBufferHandle> finish() override;

        // Used by the pass encoders.
        [[nodiscard]] MetalDevice &device() noexcept { return device_; }
        /// Records the first error; it is returned from `finish()`, since the encoding calls themselves return nothing.
        void fail(std::string message);
        void pass_ended() noexcept { pass_open_ = false; }

      private:
        /// The blit encoder is opened on first use and closed before any render/compute pass begins or the buffer finishes.
        [[nodiscard]] id<MTLBlitCommandEncoder> blit();
        void end_blit();

        MetalDevice &device_;
        id<MTLCommandBuffer> command_buffer_ = nil;
        id<MTLBlitCommandEncoder> blit_ = nil;
        std::string error_;
        bool pass_open_ = false;
        bool finished_ = false;
    };

    /// Binds every resource of `group` into the encoder's argument tables (`dynamic_offsets` apply, in binding order, to the entries
    /// that were declared with a dynamic offset).
    void bind_group_to_render_encoder(id<MTLRenderCommandEncoder> encoder, const BindGroupRecord &group, span<const u32> dynamic_offsets,
                                      bool mesh_pipeline = false);
    void bind_group_to_compute_encoder(id<MTLComputeCommandEncoder> encoder, const BindGroupRecord &group, span<const u32> dynamic_offsets);

} // namespace SFT::Core::Metal
