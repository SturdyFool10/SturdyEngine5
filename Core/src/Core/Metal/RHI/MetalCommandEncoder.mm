// Command recording for the Metal RHI device: render, compute and blit work.
//
// EXPERIMENTAL. Written without access to Apple hardware or a macOS SDK: it has never been compiled or run. See plans/metal-backend.md.

#include <Core/Metal/RHI/MetalCommandEncoder.hpp>

#include <algorithm>
#include <cstring>
#include <utility>

namespace SFT::Core::Metal {

    namespace {

        [[nodiscard]] bool bind_to_vertex(rhi::ShaderStage visibility) noexcept {
            return rhi::is_empty(visibility) || rhi::has_any(visibility, rhi::ShaderStage::Vertex);
        }
        [[nodiscard]] bool bind_to_fragment(rhi::ShaderStage visibility) noexcept {
            return rhi::is_empty(visibility) || rhi::has_any(visibility, rhi::ShaderStage::Fragment);
        }
        [[nodiscard]] bool bind_to_object(rhi::ShaderStage visibility) noexcept {
            return rhi::is_empty(visibility) || rhi::has_any(visibility, rhi::ShaderStage::Task);
        }
        [[nodiscard]] bool bind_to_mesh(rhi::ShaderStage visibility) noexcept {
            return rhi::is_empty(visibility) || rhi::has_any(visibility, rhi::ShaderStage::Mesh);
        }
        [[nodiscard]] bool bind_to_compute(rhi::ShaderStage visibility) noexcept {
            return rhi::is_empty(visibility) || rhi::has_any(visibility, rhi::ShaderStage::Compute);
        }

        [[nodiscard]] bool is_buffer_binding(rhi::BindingType type) noexcept {
            return type == rhi::BindingType::UniformBuffer || type == rhi::BindingType::StorageBuffer ||
                   type == rhi::BindingType::ReadOnlyStorageBuffer;
        }

        /// Row and image strides, in bytes, for a buffer<->texture copy of `format`.
        struct CopyStrides {
            u64 row = 0;
            u64 image = 0;
        };

        [[nodiscard]] CopyStrides copy_strides(rhi::Format format, const rhi::BufferTextureCopy &region) noexcept {
            const u32 block = format_block_bytes(format);
            const bool compressed = rhi::format_is_block_compressed(format);
            const u32 width = region.buffer_row_length != 0 ? region.buffer_row_length : region.texture_extent.width;
            const u32 height = region.buffer_image_height != 0 ? region.buffer_image_height : region.texture_extent.height;
            const u32 blocks_wide = compressed ? (width + 3) / 4 : width;
            const u32 blocks_high = compressed ? (height + 3) / 4 : height;
            const u64 row = static_cast<u64>(blocks_wide) * block;
            return CopyStrides{.row = row, .image = row * blocks_high};
        }

        [[nodiscard]] MTLSize copy_size(const TextureEntry &texture, const rhi::Extent3D &extent) noexcept {
            const bool is_3d = texture.dimension == rhi::TextureDimension::Dim3D;
            return MTLSizeMake(extent.width, texture.dimension == rhi::TextureDimension::Dim1D ? 1 : extent.height,
                               is_3d ? std::max(extent.depth_or_layers, 1u) : 1);
        }

    } // namespace

    // ---- Bind groups ---------------------------------------------------------------------------------------------------------------

    void bind_group_to_render_encoder(id<MTLRenderCommandEncoder> encoder, const BindGroupRecord &group, span<const u32> dynamic_offsets,
                                      bool mesh_pipeline) {
        usize next_dynamic = 0;
        for (const ResolvedBinding &binding : group.bindings) {
            // A mesh pipeline has object (task) and mesh stages in place of the vertex stage.
            const bool vertex = !mesh_pipeline && bind_to_vertex(binding.visibility);
            const bool object = mesh_pipeline && bind_to_object(binding.visibility);
            const bool mesh = mesh_pipeline && bind_to_mesh(binding.visibility);
            const bool fragment = bind_to_fragment(binding.visibility);
            if (binding.type == rhi::BindingType::AccelerationStructure) {
                // The structure is a buffer-table argument; it and every bottom-level structure under it must be named resident.
                if (@available(macOS 12.0, *)) {
                    if (vertex) [encoder setVertexAccelerationStructure:binding.accel atBufferIndex:binding.slot];
                    if (fragment) [encoder setFragmentAccelerationStructure:binding.accel atBufferIndex:binding.slot];
                    const MTLRenderStages stages = (vertex ? MTLRenderStageVertex : 0) | (fragment ? MTLRenderStageFragment : 0);
                    if (stages != 0) {
                        [encoder useResource:binding.accel usage:MTLResourceUsageRead stages:stages];
                        for (id<MTLAccelerationStructure> child : *binding.accel_children) {
                            [encoder useResource:child usage:MTLResourceUsageRead stages:stages];
                        }
                    }
                }
                continue;
            }
            if (is_buffer_binding(binding.type)) {
                u64 offset = binding.offset;
                if (binding.dynamic_offset && next_dynamic < dynamic_offsets.size()) {
                    offset += dynamic_offsets[next_dynamic++];
                }
                if (vertex) [encoder setVertexBuffer:binding.buffer offset:offset atIndex:binding.slot];
                if (fragment) [encoder setFragmentBuffer:binding.buffer offset:offset atIndex:binding.slot];
                if (@available(macOS 13.0, *)) {
                    if (object) [encoder setObjectBuffer:binding.buffer offset:offset atIndex:binding.slot];
                    if (mesh) [encoder setMeshBuffer:binding.buffer offset:offset atIndex:binding.slot];
                }
            } else if (binding.type == rhi::BindingType::Sampler) {
                if (vertex) [encoder setVertexSamplerState:binding.sampler atIndex:binding.slot];
                if (fragment) [encoder setFragmentSamplerState:binding.sampler atIndex:binding.slot];
                if (@available(macOS 13.0, *)) {
                    if (object) [encoder setObjectSamplerState:binding.sampler atIndex:binding.slot];
                    if (mesh) [encoder setMeshSamplerState:binding.sampler atIndex:binding.slot];
                }
            } else {
                if (vertex) [encoder setVertexTexture:binding.texture atIndex:binding.slot];
                if (fragment) [encoder setFragmentTexture:binding.texture atIndex:binding.slot];
                if (@available(macOS 13.0, *)) {
                    if (object) [encoder setObjectTexture:binding.texture atIndex:binding.slot];
                    if (mesh) [encoder setMeshTexture:binding.texture atIndex:binding.slot];
                }
                if (binding.sampler_slot != ~0u) {
                    if (vertex) [encoder setVertexSamplerState:binding.sampler atIndex:binding.sampler_slot];
                    if (fragment) [encoder setFragmentSamplerState:binding.sampler atIndex:binding.sampler_slot];
                    if (@available(macOS 13.0, *)) {
                        if (object) [encoder setObjectSamplerState:binding.sampler atIndex:binding.sampler_slot];
                        if (mesh) [encoder setMeshSamplerState:binding.sampler atIndex:binding.sampler_slot];
                    }
                }
            }
        }
    }

    void bind_group_to_compute_encoder(id<MTLComputeCommandEncoder> encoder, const BindGroupRecord &group, span<const u32> dynamic_offsets) {
        usize next_dynamic = 0;
        for (const ResolvedBinding &binding : group.bindings) {
            // A dynamic offset belongs to its binding whether or not that binding applies to this stage.
            u64 offset = binding.offset;
            if (binding.dynamic_offset && next_dynamic < dynamic_offsets.size()) {
                offset += dynamic_offsets[next_dynamic++];
            }
            if (!bind_to_compute(binding.visibility)) {
                continue;
            }
            if (binding.type == rhi::BindingType::AccelerationStructure) {
                if (@available(macOS 12.0, *)) {
                    [encoder setAccelerationStructure:binding.accel atBufferIndex:binding.slot];
                    [encoder useResource:binding.accel usage:MTLResourceUsageRead];
                    for (id<MTLAccelerationStructure> child : *binding.accel_children) {
                        [encoder useResource:child usage:MTLResourceUsageRead];
                    }
                }
                continue;
            }
            if (is_buffer_binding(binding.type)) {
                [encoder setBuffer:binding.buffer offset:offset atIndex:binding.slot];
            } else if (binding.type == rhi::BindingType::Sampler) {
                [encoder setSamplerState:binding.sampler atIndex:binding.slot];
            } else {
                [encoder setTexture:binding.texture atIndex:binding.slot];
                if (binding.sampler_slot != ~0u) {
                    [encoder setSamplerState:binding.sampler atIndex:binding.sampler_slot];
                }
            }
        }
    }

    // ---- CommandEncoder ------------------------------------------------------------------------------------------------------------

    MetalCommandEncoder::MetalCommandEncoder(MetalDevice &device, const rhi::CommandEncoderDesc &desc) : device_(device) {
        command_buffer_ = [device.mtl_queue() commandBuffer];
        if (desc.label != nullptr) {
            command_buffer_.label = [NSString stringWithUTF8String:desc.label];
        }
    }

    MetalCommandEncoder::~MetalCommandEncoder() {
        // Metal asserts when an encoder is released without endEncoding.
        if (!finished_) {
            end_blit();
        }
    }

    void MetalCommandEncoder::fail(std::string message) {
        Foundation::log_warn("Metal command encoder: {}", message);
        if (error_.empty()) {
            error_ = std::move(message);
        }
    }

    id<MTLBlitCommandEncoder> MetalCommandEncoder::blit() {
        if (blit_ == nil) {
            blit_ = [command_buffer_ blitCommandEncoder];
        }
        return blit_;
    }

    void MetalCommandEncoder::end_blit() {
        if (blit_ != nil) {
            [blit_ endEncoding];
            blit_ = nil;
        }
    }

    rhi::RhiExpected<unique_ptr<rhi::RenderPassEncoder>> MetalCommandEncoder::begin_render_pass(const rhi::RenderPassDesc &desc) {
        @autoreleasepool {
            if (pass_open_) {
                return std::unexpected(metal_error("begin_render_pass", "another pass is still open"));
            }
            u32 view_count = 0;
            u32 highest_view = 0;
            for (u32 bit = 0; bit < 32; ++bit) {
                if ((desc.view_mask & (1u << bit)) != 0) {
                    ++view_count;
                    highest_view = bit;
                }
            }
            if (view_count != 0 && ![device_.mtl_device() supportsVertexAmplificationCount:view_count]) {
                return std::unexpected(unsupported_by_metal(std::format("Multiview with {} views (vertex amplification)", view_count)));
            }
            end_blit();

            MTLRenderPassDescriptor *pass = [MTLRenderPassDescriptor renderPassDescriptor];
            pass.visibilityResultBuffer = device_.visibility_pool(); // occlusion queries write 8-byte slots of this shared buffer
            if (view_count != 0) {
                pass.renderTargetArrayLength = highest_view + 1; // each view renders to the array layer of its bit
            }
            rhi::Extent2D extent{};
            for (usize i = 0; i < desc.color_attachments.size(); ++i) {
                const rhi::ColorAttachment &attachment = desc.color_attachments[i];
                const TextureViewEntry *view = device_.texture_view(attachment.view);
                if (view == nullptr) {
                    return std::unexpected(metal_error("begin_render_pass", "unknown color attachment view"));
                }
                const TextureViewEntry *resolve = attachment.resolve_view.value != 0 ? device_.texture_view(attachment.resolve_view) : nullptr;
                MTLRenderPassColorAttachmentDescriptor *target = pass.colorAttachments[i];
                target.texture = view->view;
                target.loadAction = to_mtl_load(attachment.load_op);
                target.storeAction = to_mtl_store(attachment.store_op, resolve != nullptr);
                target.clearColor = MTLClearColorMake(attachment.clear_color.r, attachment.clear_color.g, attachment.clear_color.b,
                                                      attachment.clear_color.a);
                if (resolve != nullptr) {
                    target.resolveTexture = resolve->view;
                }
                extent = rhi::Extent2D{static_cast<u32>(view->view.width), static_cast<u32>(view->view.height)};
            }
            if (desc.depth_stencil.view.value != 0) {
                const rhi::DepthStencilAttachment &ds = desc.depth_stencil;
                const TextureViewEntry *view = device_.texture_view(ds.view);
                if (view == nullptr) {
                    return std::unexpected(metal_error("begin_render_pass", "unknown depth/stencil view"));
                }
                const TextureViewEntry *resolve = ds.resolve_view.value != 0 ? device_.texture_view(ds.resolve_view) : nullptr;
                if (format_has_depth(view->format)) {
                    pass.depthAttachment.texture = view->view;
                    pass.depthAttachment.loadAction = to_mtl_load(ds.depth_load_op);
                    pass.depthAttachment.storeAction = to_mtl_store(ds.depth_store_op, resolve != nullptr);
                    pass.depthAttachment.clearDepth = ds.clear_value.depth;
                    if (resolve != nullptr) {
                        pass.depthAttachment.resolveTexture = resolve->view;
                        pass.depthAttachment.depthResolveFilter = ds.depth_resolve_mode == rhi::ResolveMode::Minimum   ? MTLMultisampleDepthResolveFilterMin
                                                                  : ds.depth_resolve_mode == rhi::ResolveMode::Maximum ? MTLMultisampleDepthResolveFilterMax
                                                                                                                       : MTLMultisampleDepthResolveFilterSample0;
                    }
                }
                if (format_has_stencil(view->format)) {
                    pass.stencilAttachment.texture = view->view;
                    pass.stencilAttachment.loadAction = to_mtl_load(ds.stencil_load_op);
                    pass.stencilAttachment.storeAction = to_mtl_store(ds.stencil_store_op, false);
                    pass.stencilAttachment.clearStencil = ds.clear_value.stencil;
                }
                if (extent.width == 0) {
                    extent = rhi::Extent2D{static_cast<u32>(view->view.width), static_cast<u32>(view->view.height)};
                }
            }

            id<MTLRenderCommandEncoder> encoder = [command_buffer_ renderCommandEncoderWithDescriptor:pass];
            if (encoder == nil) {
                return std::unexpected(metal_error("begin_render_pass", "the device did not create a render encoder"));
            }
            if (desc.label != nullptr) {
                encoder.label = [NSString stringWithUTF8String:desc.label];
            }
            if (view_count != 0) {
                // View k of the mask draws the whole scene again with its render-target-array index offset by the bit's layer; the shader
                // reads its view through [[amplification_id]] (SV_ViewID).
                vector<MTLVertexAmplificationViewMapping> mappings;
                for (u32 bit = 0; bit < 32; ++bit) {
                    if ((desc.view_mask & (1u << bit)) != 0) {
                        mappings.push_back(MTLVertexAmplificationViewMapping{.viewportArrayIndexOffset = 0, .renderTargetArrayIndexOffset = bit});
                    }
                }
                [encoder setVertexAmplificationCount:mappings.size() viewMappings:mappings.data()];
            }
            pass_open_ = true;
            return unique_ptr<rhi::RenderPassEncoder>{std::make_unique<MetalRenderPassEncoder>(*this, encoder, extent)};
        }
    }

    rhi::RhiExpected<unique_ptr<rhi::ComputePassEncoder>> MetalCommandEncoder::begin_compute_pass(const rhi::ComputePassDesc &desc) {
        @autoreleasepool {
            if (pass_open_) {
                return std::unexpected(metal_error("begin_compute_pass", "another pass is still open"));
            }
            end_blit();
            id<MTLComputeCommandEncoder> encoder = [command_buffer_ computeCommandEncoder];
            if (encoder == nil) {
                return std::unexpected(metal_error("begin_compute_pass", "the device did not create a compute encoder"));
            }
            if (desc.label != nullptr) {
                encoder.label = [NSString stringWithUTF8String:desc.label];
            }
            pass_open_ = true;
            return unique_ptr<rhi::ComputePassEncoder>{std::make_unique<MetalComputePassEncoder>(*this, encoder)};
        }
    }

    void MetalCommandEncoder::copy_buffer_to_buffer(rhi::BufferHandle src, rhi::BufferHandle dst, const rhi::BufferCopy &region) {
        BufferEntry *from = device_.buffer(src);
        BufferEntry *to = device_.buffer(dst);
        if (from == nullptr || to == nullptr) {
            return fail("copy_buffer_to_buffer: unknown buffer");
        }
        [blit() copyFromBuffer:from->buffer sourceOffset:region.src_offset toBuffer:to->buffer destinationOffset:region.dst_offset size:region.size];
    }

    void MetalCommandEncoder::copy_buffer_to_texture(rhi::BufferHandle src, rhi::TextureHandle dst, const rhi::BufferTextureCopy &region) {
        BufferEntry *buffer = device_.buffer(src);
        TextureEntry *texture = device_.texture(dst);
        if (buffer == nullptr || texture == nullptr) {
            return fail("copy_buffer_to_texture: unknown resource");
        }
        const CopyStrides strides = copy_strides(texture->format, region);
        const MTLBlitOption options = format_has_stencil(texture->format) ? MTLBlitOptionDepthFromDepthStencil : MTLBlitOptionNone;
        for (u32 layer = 0; layer < std::max(region.array_layer_count, 1u); ++layer) {
            [blit() copyFromBuffer:buffer->buffer
                      sourceOffset:region.buffer_offset + layer * strides.image
                 sourceBytesPerRow:strides.row
               sourceBytesPerImage:strides.image
                        sourceSize:copy_size(*texture, region.texture_extent)
                         toTexture:texture->texture
                  destinationSlice:region.base_array_layer + layer
                  destinationLevel:region.mip_level
                 destinationOrigin:MTLOriginMake(region.texture_offset.x, region.texture_offset.y, region.texture_offset.z)
                           options:options];
        }
    }

    void MetalCommandEncoder::copy_texture_to_buffer(rhi::TextureHandle src, rhi::BufferHandle dst, const rhi::BufferTextureCopy &region) {
        TextureEntry *texture = device_.texture(src);
        BufferEntry *buffer = device_.buffer(dst);
        if (buffer == nullptr || texture == nullptr) {
            return fail("copy_texture_to_buffer: unknown resource");
        }
        const CopyStrides strides = copy_strides(texture->format, region);
        const MTLBlitOption options = format_has_stencil(texture->format) ? MTLBlitOptionDepthFromDepthStencil : MTLBlitOptionNone;
        for (u32 layer = 0; layer < std::max(region.array_layer_count, 1u); ++layer) {
            [blit() copyFromTexture:texture->texture
                        sourceSlice:region.base_array_layer + layer
                        sourceLevel:region.mip_level
                       sourceOrigin:MTLOriginMake(region.texture_offset.x, region.texture_offset.y, region.texture_offset.z)
                         sourceSize:copy_size(*texture, region.texture_extent)
                           toBuffer:buffer->buffer
                  destinationOffset:region.buffer_offset + layer * strides.image
             destinationBytesPerRow:strides.row
           destinationBytesPerImage:strides.image
                            options:options];
        }
    }

    void MetalCommandEncoder::copy_texture_to_texture(rhi::TextureHandle src, rhi::TextureHandle dst, const rhi::TextureCopy &region) {
        TextureEntry *from = device_.texture(src);
        TextureEntry *to = device_.texture(dst);
        if (from == nullptr || to == nullptr) {
            return fail("copy_texture_to_texture: unknown texture");
        }
        for (u32 layer = 0; layer < std::max(region.src_subresource.array_layer_count, 1u); ++layer) {
            [blit() copyFromTexture:from->texture
                        sourceSlice:region.src_subresource.base_array_layer + layer
                        sourceLevel:region.src_subresource.mip_level
                       sourceOrigin:MTLOriginMake(region.src_offset.x, region.src_offset.y, region.src_offset.z)
                         sourceSize:copy_size(*from, region.extent)
                          toTexture:to->texture
                   destinationSlice:region.dst_subresource.base_array_layer + layer
                   destinationLevel:region.dst_subresource.mip_level
                  destinationOrigin:MTLOriginMake(region.dst_offset.x, region.dst_offset.y, region.dst_offset.z)];
        }
    }

    void MetalCommandEncoder::blit_texture(rhi::TextureHandle src, rhi::TextureHandle dst, const rhi::TextureBlit &region, rhi::Filter) {
        // A Metal blit encoder copies; it does not scale or filter. Same-size blits become copies; resampling is the renderer's job
        // (Renderer::add_texture_blit_pass), as it already is on D3D12 and WebGPU, which have no native scaled blit either.
        const rhi::Extent3D src_extent{static_cast<u32>(region.src_max.x - region.src_min.x), static_cast<u32>(region.src_max.y - region.src_min.y),
                                       static_cast<u32>(std::max(region.src_max.z - region.src_min.z, 1))};
        const rhi::Extent3D dst_extent{static_cast<u32>(region.dst_max.x - region.dst_min.x), static_cast<u32>(region.dst_max.y - region.dst_min.y),
                                       static_cast<u32>(std::max(region.dst_max.z - region.dst_min.z, 1))};
        if (src_extent.width != dst_extent.width || src_extent.height != dst_extent.height) {
            return fail("blit_texture: Metal cannot scale in a blit encoder; use Renderer::add_texture_blit_pass");
        }
        copy_texture_to_texture(src, dst,
                                rhi::TextureCopy{.src_subresource = region.src_subresource,
                                                 .src_offset = region.src_min,
                                                 .dst_subresource = region.dst_subresource,
                                                 .dst_offset = region.dst_min,
                                                 .extent = src_extent});
    }

    void MetalCommandEncoder::fill_buffer(rhi::BufferHandle handle, u64 offset, u64 size, u32 value) {
        BufferEntry *buffer = device_.buffer(handle);
        if (buffer == nullptr) {
            return fail("fill_buffer: unknown buffer");
        }
        if (size == ~0ull) {
            size = buffer->size - offset;
        }
        const u8 byte0 = static_cast<u8>(value & 0xFFu);
        if (value == 0x01010101u * byte0) {
            [blit() fillBuffer:buffer->buffer range:NSMakeRange(offset, size) value:byte0];
            return;
        }
        // A word pattern that is not one repeated byte: stage it and copy.
        id<MTLBuffer> staging = [device_.mtl_device() newBufferWithLength:size options:MTLResourceStorageModeShared];
        const std::shared_ptr<RHI::AllocationTracker::Lease> staging_lease = device_.track_transient_buffer(staging, "fill_buffer staging");
        u32 *words = static_cast<u32 *>([staging contents]);
        for (u64 i = 0; i < size / 4; ++i) {
            words[i] = value;
        }
        [blit() copyFromBuffer:staging sourceOffset:0 toBuffer:buffer->buffer destinationOffset:offset size:size];
        [command_buffer_ addCompletedHandler:^(id<MTLCommandBuffer>) { (void)staging; (void)staging_lease; }];
    }

    void MetalCommandEncoder::update_buffer(rhi::BufferHandle handle, u64 offset, span<const std::byte> data) {
        BufferEntry *buffer = device_.buffer(handle);
        if (buffer == nullptr) {
            return fail("update_buffer: unknown buffer");
        }
        if (data.empty()) {
            return;
        }
        // The data must be captured now (the caller's span does not outlive this call) but applied in command-buffer order, so it is
        // staged in a temporary buffer the command buffer keeps alive until it completes.
        id<MTLBuffer> staging = [device_.mtl_device() newBufferWithBytes:data.data() length:data.size() options:MTLResourceStorageModeShared];
        const std::shared_ptr<RHI::AllocationTracker::Lease> staging_lease = device_.track_transient_buffer(staging, "update_buffer staging");
        [blit() copyFromBuffer:staging sourceOffset:0 toBuffer:buffer->buffer destinationOffset:offset size:data.size()];
        [command_buffer_ addCompletedHandler:^(id<MTLCommandBuffer>) { (void)staging; (void)staging_lease; }];
    }

    void MetalCommandEncoder::clear_color_texture(rhi::TextureHandle handle, const rhi::ClearColor &color, const rhi::TextureSubresourceRange &range) {
        @autoreleasepool {
            TextureEntry *texture = device_.texture(handle);
            if (texture == nullptr) {
                return fail("clear_color_texture: unknown texture");
            }
            end_blit();
            const u32 mips = range.mip_level_count == ~0u ? texture->mip_levels - range.base_mip_level : range.mip_level_count;
            const u32 total_layers = texture->dimension == rhi::TextureDimension::Dim3D ? 1u : std::max(texture->extent.depth_or_layers, 1u);
            const u32 layers = range.array_layer_count == ~0u ? total_layers - range.base_array_layer : range.array_layer_count;
            // A clear is a render pass whose only work is its load action.
            for (u32 mip = 0; mip < mips; ++mip) {
                for (u32 layer = 0; layer < layers; ++layer) {
                    MTLRenderPassDescriptor *pass = [MTLRenderPassDescriptor renderPassDescriptor];
                    pass.colorAttachments[0].texture = texture->texture;
                    pass.colorAttachments[0].level = range.base_mip_level + mip;
                    pass.colorAttachments[0].slice = range.base_array_layer + layer;
                    pass.colorAttachments[0].loadAction = MTLLoadActionClear;
                    pass.colorAttachments[0].storeAction = MTLStoreActionStore;
                    pass.colorAttachments[0].clearColor = MTLClearColorMake(color.r, color.g, color.b, color.a);
                    [[command_buffer_ renderCommandEncoderWithDescriptor:pass] endEncoding];
                }
            }
        }
    }

    void MetalCommandEncoder::clear_depth_stencil_texture(rhi::TextureHandle handle, const rhi::ClearDepthStencil &value,
                                                          const rhi::TextureSubresourceRange &range) {
        @autoreleasepool {
            TextureEntry *texture = device_.texture(handle);
            if (texture == nullptr) {
                return fail("clear_depth_stencil_texture: unknown texture");
            }
            end_blit();
            const u32 mips = range.mip_level_count == ~0u ? texture->mip_levels - range.base_mip_level : range.mip_level_count;
            const u32 total_layers = std::max(texture->extent.depth_or_layers, 1u);
            const u32 layers = range.array_layer_count == ~0u ? total_layers - range.base_array_layer : range.array_layer_count;
            for (u32 mip = 0; mip < mips; ++mip) {
                for (u32 layer = 0; layer < layers; ++layer) {
                    MTLRenderPassDescriptor *pass = [MTLRenderPassDescriptor renderPassDescriptor];
                    if (format_has_depth(texture->format)) {
                        pass.depthAttachment.texture = texture->texture;
                        pass.depthAttachment.level = range.base_mip_level + mip;
                        pass.depthAttachment.slice = range.base_array_layer + layer;
                        pass.depthAttachment.loadAction = MTLLoadActionClear;
                        pass.depthAttachment.storeAction = MTLStoreActionStore;
                        pass.depthAttachment.clearDepth = value.depth;
                    }
                    if (format_has_stencil(texture->format)) {
                        pass.stencilAttachment.texture = texture->texture;
                        pass.stencilAttachment.level = range.base_mip_level + mip;
                        pass.stencilAttachment.slice = range.base_array_layer + layer;
                        pass.stencilAttachment.loadAction = MTLLoadActionClear;
                        pass.stencilAttachment.storeAction = MTLStoreActionStore;
                        pass.stencilAttachment.clearStencil = value.stencil;
                    }
                    [[command_buffer_ renderCommandEncoderWithDescriptor:pass] endEncoding];
                }
            }
        }
    }

    void MetalCommandEncoder::build_acceleration_structures(span<const rhi::AccelerationStructureBuildDesc> builds) {
        @autoreleasepool {
            if (builds.empty()) {
                return;
            }
            end_blit();
            id<MTLAccelerationStructureCommandEncoder> encoder = [command_buffer_ accelerationStructureCommandEncoder];
            // Converted instance buffers must outlive the GPU work: the completion handler's capture holds them.
            NSMutableArray *keep_alive = [NSMutableArray array];
            std::vector<std::shared_ptr<RHI::AllocationTracker::Lease>> keep_alive_leases;
            for (const rhi::AccelerationStructureBuildDesc &build : builds) {
                AccelerationStructureEntry *destination = device_.acceleration_structure(build.dst);
                const BufferEntry *scratch = device_.buffer(build.scratch_buffer);
                if (destination == nullptr || scratch == nullptr) {
                    fail("build_acceleration_structures: unknown destination structure or scratch buffer");
                    continue;
                }
                ConvertedInstances instances;
                auto descriptor = device_.make_acceleration_descriptor(build, &instances, false);
                if (!descriptor) {
                    fail(descriptor.error().message);
                    continue;
                }
                const AccelerationStructureEntry *source = build.src.value != 0 ? device_.acceleration_structure(build.src) : nullptr;
                if (source != nullptr) {
                    [encoder refitAccelerationStructure:source->structure
                                             descriptor:*descriptor
                                            destination:destination->structure
                                          scratchBuffer:scratch->buffer
                                    scratchBufferOffset:build.scratch_offset];
                } else {
                    [encoder buildAccelerationStructure:destination->structure
                                             descriptor:*descriptor
                                          scratchBuffer:scratch->buffer
                                    scratchBufferOffset:build.scratch_offset];
                }
                *destination->children = instances.structures;
                if (instances.buffer != nil) {
                    [keep_alive addObject:instances.buffer];
                    keep_alive_leases.push_back(instances.lease);
                }
            }
            [encoder endEncoding];
            if (keep_alive.count != 0) {
                [command_buffer_ addCompletedHandler:^(id<MTLCommandBuffer>) {
                    (void)keep_alive;
                    (void)keep_alive_leases;
                }];
            }
        }
    }
    void MetalCommandEncoder::build_opacity_micromaps(span<const rhi::OpacityMicromapBuildDesc>) { fail("Opacity micromaps are not provided by the Metal backend"); }
    void MetalCommandEncoder::copy_acceleration_structure(const rhi::AccelerationStructureCopyDesc &copy) {
        @autoreleasepool {
            AccelerationStructureEntry *source = device_.acceleration_structure(copy.src);
            AccelerationStructureEntry *destination = device_.acceleration_structure(copy.dst);
            if (source == nullptr || destination == nullptr) {
                return fail("copy_acceleration_structure: unknown structure");
            }
            if (copy.mode == rhi::AccelerationStructureCopyMode::Serialize || copy.mode == rhi::AccelerationStructureCopyMode::Deserialize) {
                return fail("copy_acceleration_structure: Metal has no serialized form of a structure");
            }
            end_blit();
            id<MTLAccelerationStructureCommandEncoder> encoder = [command_buffer_ accelerationStructureCommandEncoder];
            if (copy.mode == rhi::AccelerationStructureCopyMode::Compact) {
                [encoder copyAndCompactAccelerationStructure:source->structure toAccelerationStructure:destination->structure];
            } else {
                [encoder copyAccelerationStructure:source->structure toAccelerationStructure:destination->structure];
            }
            [encoder endEncoding];
            *destination->children = *source->children;
        }
    }
    void MetalCommandEncoder::set_ray_tracing_pipeline(rhi::RayTracingPipelineHandle) { fail("Ray tracing is not provided by the Metal backend"); }
    void MetalCommandEncoder::trace_rays(const rhi::TraceRaysDesc &) { fail("Ray tracing is not provided by the Metal backend"); }

    void MetalCommandEncoder::barrier(span<const rhi::GlobalBarrier>, span<const rhi::BufferBarrier>, span<const rhi::TextureBarrier>) {
        // Nothing to record: Metal tracks hazards itself for resources created with default tracking, which every resource here is, and
        // serializes dependent dispatches within a compute encoder. Layout transitions do not exist.
    }

    void MetalCommandEncoder::reset_query_set(rhi::QuerySetHandle handle, u32 first, u32 count) {
        // GPU-side reset: occlusion results are cleared with a fill; timestamp slots are rewritten when sampled and need nothing.
        const QuerySetRecord *set = device_.query_set(handle);
        if (set == nullptr) {
            return fail("reset_query_set: unknown query set");
        }
        if (set->type == rhi::QueryType::Occlusion && count != 0) {
            [blit() fillBuffer:device_.visibility_pool() range:NSMakeRange((set->pool_first + first) * 8ull, count * 8ull) value:0];
        }
    }

    void MetalCommandEncoder::write_timestamp(rhi::PipelineStage, rhi::QuerySetHandle handle, u32 index) {
        @autoreleasepool {
            const QuerySetRecord *set = device_.query_set(handle);
            if (set == nullptr || set->type != rhi::QueryType::Timestamp || index >= set->count) {
                return fail("write_timestamp: not a timestamp query set, or the index is out of range");
            }
            end_blit();
            // A timestamp is sampled by an otherwise empty blit encoder: Apple GPUs sample only at encoder boundaries, other GPUs inside a
            // blit encoder. Either way the sample lands between the encoders on either side, in recording order.
            if (device_.counter_stage_sampling()) {
                MTLBlitPassDescriptor *pass = [MTLBlitPassDescriptor blitPassDescriptor];
                pass.sampleBufferAttachments[0].sampleBuffer = set->samples;
                pass.sampleBufferAttachments[0].startOfEncoderSampleIndex = index;
                pass.sampleBufferAttachments[0].endOfEncoderSampleIndex = MTLCounterDontSample;
                id<MTLBlitCommandEncoder> encoder = [command_buffer_ blitCommandEncoderWithDescriptor:pass];
                [encoder endEncoding];
            } else if (device_.counter_blit_sampling()) {
                id<MTLBlitCommandEncoder> encoder = [command_buffer_ blitCommandEncoder];
                [encoder sampleCountersInBuffer:set->samples atSampleIndex:index withBarrier:YES];
                [encoder endEncoding];
            } else {
                fail("write_timestamp: this device cannot sample counters");
            }
        }
    }

    void MetalCommandEncoder::begin_pipeline_statistics_query(rhi::QuerySetHandle, u32) { fail("Pipeline statistics queries are not provided by the Metal backend"); }
    void MetalCommandEncoder::end_pipeline_statistics_query() { fail("Pipeline statistics queries are not provided by the Metal backend"); }

    void MetalCommandEncoder::resolve_query_set(rhi::QuerySetHandle handle, u32 first, u32 count, rhi::BufferHandle dst, u64 dst_offset, u64 stride,
                                                rhi::QueryResultFlags flags) {
        const QuerySetRecord *set = device_.query_set(handle);
        const BufferEntry *buffer = device_.buffer(dst);
        if (set == nullptr || buffer == nullptr || first + count > set->count) {
            return fail("resolve_query_set: unknown query set or buffer, or the range is past the end");
        }
        if ((flags & rhi::QueryResultFlags::Result64Bit) == rhi::QueryResultFlags::None ||
            (flags & rhi::QueryResultFlags::WithAvailability) != rhi::QueryResultFlags::None || (stride != 0 && stride != 8)) {
            return fail("resolve_query_set: Metal resolves packed 64-bit results only");
        }
        if (count == 0) {
            return;
        }
        if (set->type == rhi::QueryType::Occlusion) {
            [blit() copyFromBuffer:device_.visibility_pool()
                      sourceOffset:(set->pool_first + first) * 8ull
                          toBuffer:buffer->buffer
                 destinationOffset:dst_offset
                              size:count * 8ull];
        } else {
            // GPU ticks, as the counter hardware reports them; the CPU readback path converts to nanoseconds.
            [blit() resolveCounters:set->samples inRange:NSMakeRange(first, count) destinationBuffer:buffer->buffer destinationOffset:dst_offset];
        }
    }

    void MetalCommandEncoder::push_debug_group(const char *label) {
        if (label != nullptr) {
            [command_buffer_ pushDebugGroup:[NSString stringWithUTF8String:label]];
        }
    }

    void MetalCommandEncoder::pop_debug_group() { [command_buffer_ popDebugGroup]; }

    rhi::RhiExpected<rhi::CommandBufferHandle> MetalCommandEncoder::finish() {
        if (finished_) {
            return std::unexpected(metal_error("finish", "already finished"));
        }
        if (pass_open_) {
            return std::unexpected(metal_error("finish", "a render or compute pass is still open"));
        }
        end_blit();
        finished_ = true;
        if (!error_.empty()) {
            return std::unexpected(metal_error("recording commands", error_));
        }
        return device_.store_command_buffer(command_buffer_);
    }

    // ---- Render pass ---------------------------------------------------------------------------------------------------------------

    MetalRenderPassEncoder::MetalRenderPassEncoder(MetalCommandEncoder &parent, id<MTLRenderCommandEncoder> encoder, rhi::Extent2D extent)
        : parent_(parent), encoder_(encoder), extent_(extent) {}

    MetalRenderPassEncoder::~MetalRenderPassEncoder() {
        if (!ended_) {
            end();
        }
    }

    void MetalRenderPassEncoder::set_pipeline(rhi::RenderPipelineHandle handle) {
        const RenderPipelineRecord *pipeline = parent_.device().render_pipeline(handle);
        if (pipeline == nullptr) {
            return parent_.fail("set_pipeline: unknown render pipeline");
        }
        [encoder_ setRenderPipelineState:pipeline->state];
        if (pipeline->depth_stencil != nil) {
            [encoder_ setDepthStencilState:pipeline->depth_stencil];
        }
        [encoder_ setCullMode:pipeline->cull];
        [encoder_ setFrontFacingWinding:pipeline->winding];
        [encoder_ setTriangleFillMode:pipeline->fill];
        [encoder_ setDepthClipMode:pipeline->depth_clip];
        [encoder_ setDepthBias:pipeline->depth_bias slopeScale:pipeline->depth_slope clamp:pipeline->depth_clamp];
        topology_ = pipeline->topology;
        layout_ = pipeline->layout;
        mesh_pipeline_ = pipeline->mesh;
        object_threads_ = pipeline->object_threads;
        mesh_threads_ = pipeline->mesh_threads;
        push_dirty_ = true;
    }

    void MetalRenderPassEncoder::set_bind_group(u32, rhi::BindGroupHandle handle, span<const u32> dynamic_offsets) {
        const BindGroupRecord *group = parent_.device().bind_group(handle);
        if (group == nullptr) {
            return parent_.fail("set_bind_group: unknown bind group");
        }
        bind_group_to_render_encoder(encoder_, *group, dynamic_offsets, mesh_pipeline_);
    }

    void MetalRenderPassEncoder::set_vertex_buffer(u32 slot, rhi::BufferHandle handle, u64 offset) {
        const BufferEntry *buffer = parent_.device().buffer(handle);
        if (buffer == nullptr) {
            return parent_.fail("set_vertex_buffer: unknown buffer");
        }
        [encoder_ setVertexBuffer:buffer->buffer offset:offset atIndex:vertex_buffer_table_top - slot];
    }

    void MetalRenderPassEncoder::set_index_buffer(rhi::BufferHandle handle, rhi::IndexFormat format, u64 offset) {
        const BufferEntry *buffer = parent_.device().buffer(handle);
        if (buffer == nullptr) {
            return parent_.fail("set_index_buffer: unknown buffer");
        }
        index_buffer_ = buffer->buffer;
        index_offset_ = offset;
        index_type_ = to_mtl_index(format);
        index_size_ = format == rhi::IndexFormat::Uint16 ? 2 : 4;
    }

    void MetalRenderPassEncoder::set_push_constants(rhi::ShaderStage, u32 offset, span<const std::byte> data) {
        if (push_data_.size() < offset + data.size()) {
            push_data_.resize(offset + data.size());
        }
        std::memcpy(push_data_.data() + offset, data.data(), data.size());
        push_dirty_ = true;
    }

    void MetalRenderPassEncoder::flush_push_constants() {
        if (!push_dirty_) {
            return;
        }
        push_dirty_ = false;
        const PipelineLayoutRecord *layout = parent_.device().pipeline_layout(layout_);
        if (layout == nullptr) {
            return;
        }
        if (push_data_.size() < layout->push_size) {
            push_data_.resize(layout->push_size);
        }
        for (const rhi::PushConstantRange &range : layout->push_constants) {
            const void *bytes = push_data_.data() + range.offset;
            if (!mesh_pipeline_ && bind_to_vertex(range.stages)) [encoder_ setVertexBytes:bytes length:range.size atIndex:range.shader_register];
            if (bind_to_fragment(range.stages)) [encoder_ setFragmentBytes:bytes length:range.size atIndex:range.shader_register];
            if (mesh_pipeline_) {
                if (@available(macOS 13.0, *)) {
                    if (bind_to_object(range.stages)) [encoder_ setObjectBytes:bytes length:range.size atIndex:range.shader_register];
                    if (bind_to_mesh(range.stages)) [encoder_ setMeshBytes:bytes length:range.size atIndex:range.shader_register];
                }
            }
        }
    }

    void MetalRenderPassEncoder::set_viewport(const rhi::Viewport &viewport) {
        // The RHI's convention (+Y-up clip space, top-left origin) is Metal's own, so there is no flip as on Vulkan.
        const MTLViewport value{viewport.x, viewport.y, viewport.width, viewport.height, viewport.min_depth, viewport.max_depth};
        [encoder_ setViewport:value];
    }

    void MetalRenderPassEncoder::set_scissor(const rhi::Rect2D &scissor) {
        // Metal faults on a scissor outside the render target, where other APIs clip.
        const u32 x = static_cast<u32>(std::clamp<i32>(scissor.x, 0, static_cast<i32>(extent_.width)));
        const u32 y = static_cast<u32>(std::clamp<i32>(scissor.y, 0, static_cast<i32>(extent_.height)));
        const MTLScissorRect value{x, y, std::min(scissor.width, extent_.width - x), std::min(scissor.height, extent_.height - y)};
        [encoder_ setScissorRect:value];
    }

    void MetalRenderPassEncoder::set_sample_locations(u32, rhi::Extent2D, span<const rhi::SampleLocation>) {
        // Programmable sample locations are not claimed as a feature; nothing to do.
    }

    void MetalRenderPassEncoder::set_blend_constant(const rhi::ClearColor &color) {
        [encoder_ setBlendColorRed:color.r green:color.g blue:color.b alpha:color.a];
    }

    void MetalRenderPassEncoder::set_stencil_reference(u32 reference) { [encoder_ setStencilReferenceValue:reference]; }

    void MetalRenderPassEncoder::set_depth_bounds(f32, f32) {
        // Metal has no depth bounds test; the feature is not claimed.
    }

    void MetalRenderPassEncoder::set_shading_rate(rhi::ShadingRate, rhi::ShadingRateCombiner, rhi::ShadingRateCombiner) {}

    void MetalRenderPassEncoder::draw(const rhi::DrawArgs &args) {
        flush_push_constants();
        [encoder_ drawPrimitives:topology_
                     vertexStart:args.first_vertex
                     vertexCount:args.vertex_count
                   instanceCount:args.instance_count
                    baseInstance:args.first_instance];
    }

    void MetalRenderPassEncoder::draw_indexed(const rhi::DrawIndexedArgs &args) {
        if (index_buffer_ == nil) {
            return parent_.fail("draw_indexed: no index buffer is bound");
        }
        flush_push_constants();
        [encoder_ drawIndexedPrimitives:topology_
                             indexCount:args.index_count
                              indexType:index_type_
                            indexBuffer:index_buffer_
                      indexBufferOffset:index_offset_ + static_cast<u64>(args.first_index) * index_size_
                          instanceCount:args.instance_count
                             baseVertex:args.base_vertex
                           baseInstance:args.first_instance];
    }

    void MetalRenderPassEncoder::draw_mesh_tasks(const rhi::DrawMeshTasksArgs &args) {
        if (!mesh_pipeline_) {
            return parent_.fail("draw_mesh_tasks: the bound pipeline is not a mesh pipeline");
        }
        flush_push_constants();
        if (@available(macOS 13.0, *)) {
            [encoder_ drawMeshThreadgroups:MTLSizeMake(args.group_count_x, args.group_count_y, args.group_count_z)
                threadsPerObjectThreadgroup:object_threads_
                  threadsPerMeshThreadgroup:mesh_threads_];
        }
    }

    void MetalRenderPassEncoder::draw_indirect(rhi::BufferHandle handle, u64 offset) { draw_indirect(handle, offset, 1, 0); }
    void MetalRenderPassEncoder::draw_indexed_indirect(rhi::BufferHandle handle, u64 offset) { draw_indexed_indirect(handle, offset, 1, 0); }

    void MetalRenderPassEncoder::draw_indirect(rhi::BufferHandle handle, u64 offset, u32 draw_count, u32 stride) {
        const BufferEntry *buffer = parent_.device().buffer(handle);
        if (buffer == nullptr) {
            return parent_.fail("draw_indirect: unknown buffer");
        }
        flush_push_constants();
        // MTLDrawPrimitivesIndirectArguments is {vertexCount, instanceCount, vertexStart, baseInstance}, the same 16 bytes as Vulkan's.
        const u32 step = stride != 0 ? stride : 16;
        // Metal has no multi-draw-indirect: one call per draw.
        for (u32 i = 0; i < draw_count; ++i) {
            [encoder_ drawPrimitives:topology_ indirectBuffer:buffer->buffer indirectBufferOffset:offset + static_cast<u64>(i) * step];
        }
    }

    void MetalRenderPassEncoder::draw_indexed_indirect(rhi::BufferHandle handle, u64 offset, u32 draw_count, u32 stride) {
        const BufferEntry *buffer = parent_.device().buffer(handle);
        if (buffer == nullptr || index_buffer_ == nil) {
            return parent_.fail("draw_indexed_indirect: unknown buffer or no index buffer bound");
        }
        flush_push_constants();
        // {indexCount, instanceCount, indexStart, baseVertex, baseInstance}: Vulkan's 20-byte command.
        const u32 step = stride != 0 ? stride : 20;
        for (u32 i = 0; i < draw_count; ++i) {
            [encoder_ drawIndexedPrimitives:topology_
                                  indexType:index_type_
                                indexBuffer:index_buffer_
                          indexBufferOffset:index_offset_
                             indirectBuffer:buffer->buffer
                       indirectBufferOffset:offset + static_cast<u64>(i) * step];
        }
    }

    void MetalRenderPassEncoder::draw_indirect_count(rhi::BufferHandle, u64, rhi::BufferHandle, u64, u32, u32) {
        parent_.fail("GPU-supplied draw counts are not provided by the Metal backend (it needs indirect command buffers)");
    }
    void MetalRenderPassEncoder::draw_indexed_indirect_count(rhi::BufferHandle, u64, rhi::BufferHandle, u64, u32, u32) {
        parent_.fail("GPU-supplied draw counts are not provided by the Metal backend (it needs indirect command buffers)");
    }
    void MetalRenderPassEncoder::draw_mesh_tasks_indirect(rhi::BufferHandle handle, u64 offset) {
        const BufferEntry *buffer = parent_.device().buffer(handle);
        if (buffer == nullptr || !mesh_pipeline_) {
            return parent_.fail("draw_mesh_tasks_indirect: unknown buffer or the bound pipeline is not a mesh pipeline");
        }
        flush_push_constants();
        // MTLDispatchThreadgroupsIndirectArguments is three u32 group counts, as Vulkan's mesh-task indirect command is.
        if (@available(macOS 13.0, *)) {
            [encoder_ drawMeshThreadgroupsWithIndirectBuffer:buffer->buffer
                                        indirectBufferOffset:offset
                                 threadsPerObjectThreadgroup:object_threads_
                                   threadsPerMeshThreadgroup:mesh_threads_];
        }
    }
    void MetalRenderPassEncoder::draw_mesh_tasks_indirect_count(rhi::BufferHandle, u64, rhi::BufferHandle, u64, u32, u32) {
        parent_.fail("GPU-supplied draw counts are not provided by the Metal backend (it needs indirect command buffers)");
    }

    void MetalRenderPassEncoder::execute_bundles(span<const rhi::RenderBundleHandle> bundles) {
        for (const rhi::RenderBundleHandle handle : bundles) {
            const RenderBundleRecord *bundle = parent_.device().render_bundle(handle);
            if (bundle == nullptr) {
                return parent_.fail("execute_bundles: unknown render bundle");
            }
            // A bundle leaves the encoder's state undefined afterwards, as in Vulkan and WebGPU; replaying through the same encoder calls
            // keeps the shadowed state (pipeline, index buffer, push constants) consistent with what Metal holds.
            for (const auto &command : bundle->commands) {
                command(*this);
            }
        }
    }

    void MetalRenderPassEncoder::begin_occlusion_query(rhi::QuerySetHandle handle, u32 index) {
        const QuerySetRecord *set = parent_.device().query_set(handle);
        if (set == nullptr || set->type != rhi::QueryType::Occlusion || index >= set->count) {
            return parent_.fail("begin_occlusion_query: not an occlusion query set, or the index is out of range");
        }
        [encoder_ setVisibilityResultMode:MTLVisibilityResultModeCounting offset:static_cast<NSUInteger>(set->pool_first + index) * 8];
    }

    void MetalRenderPassEncoder::end_occlusion_query() { [encoder_ setVisibilityResultMode:MTLVisibilityResultModeDisabled offset:0]; }

    void MetalRenderPassEncoder::end() {
        if (ended_) {
            return;
        }
        ended_ = true;
        [encoder_ endEncoding];
        encoder_ = nil;
        parent_.pass_ended();
    }

    // ---- Compute pass --------------------------------------------------------------------------------------------------------------

    MetalComputePassEncoder::MetalComputePassEncoder(MetalCommandEncoder &parent, id<MTLComputeCommandEncoder> encoder)
        : parent_(parent), encoder_(encoder) {}

    MetalComputePassEncoder::~MetalComputePassEncoder() {
        if (!ended_) {
            end();
        }
    }

    void MetalComputePassEncoder::set_pipeline(rhi::ComputePipelineHandle handle) {
        const ComputePipelineRecord *pipeline = parent_.device().compute_pipeline(handle);
        if (pipeline == nullptr) {
            return parent_.fail("set_pipeline: unknown compute pipeline");
        }
        [encoder_ setComputePipelineState:pipeline->state];
        threads_ = pipeline->threads;
        layout_ = pipeline->layout;
        push_dirty_ = true;
    }

    void MetalComputePassEncoder::set_bind_group(u32, rhi::BindGroupHandle handle, span<const u32> dynamic_offsets) {
        const BindGroupRecord *group = parent_.device().bind_group(handle);
        if (group == nullptr) {
            return parent_.fail("set_bind_group: unknown bind group");
        }
        bind_group_to_compute_encoder(encoder_, *group, dynamic_offsets);
    }

    void MetalComputePassEncoder::set_push_constants(rhi::ShaderStage, u32 offset, span<const std::byte> data) {
        if (push_data_.size() < offset + data.size()) {
            push_data_.resize(offset + data.size());
        }
        std::memcpy(push_data_.data() + offset, data.data(), data.size());
        push_dirty_ = true;
    }

    void MetalComputePassEncoder::flush_push_constants() {
        if (!push_dirty_) {
            return;
        }
        push_dirty_ = false;
        const PipelineLayoutRecord *layout = parent_.device().pipeline_layout(layout_);
        if (layout == nullptr) {
            return;
        }
        if (push_data_.size() < layout->push_size) {
            push_data_.resize(layout->push_size);
        }
        for (const rhi::PushConstantRange &range : layout->push_constants) {
            if (bind_to_compute(range.stages)) {
                [encoder_ setBytes:push_data_.data() + range.offset length:range.size atIndex:range.shader_register];
            }
        }
    }

    void MetalComputePassEncoder::dispatch(u32 group_count_x, u32 group_count_y, u32 group_count_z) {
        flush_push_constants();
        [encoder_ dispatchThreadgroups:MTLSizeMake(group_count_x, group_count_y, group_count_z) threadsPerThreadgroup:threads_];
    }

    void MetalComputePassEncoder::dispatch_indirect(rhi::BufferHandle handle, u64 offset) {
        const BufferEntry *buffer = parent_.device().buffer(handle);
        if (buffer == nullptr) {
            return parent_.fail("dispatch_indirect: unknown buffer");
        }
        flush_push_constants();
        [encoder_ dispatchThreadgroupsWithIndirectBuffer:buffer->buffer indirectBufferOffset:offset threadsPerThreadgroup:threads_];
    }

    void MetalComputePassEncoder::end() {
        if (ended_) {
            return;
        }
        ended_ = true;
        [encoder_ endEncoding];
        encoder_ = nil;
        parent_.pass_ended();
    }

    // ---- Render bundles ------------------------------------------------------------------------------------------------------------

    namespace {

        /// Records render-pass calls so a pass can replay them with `execute_bundles`. Everything is captured by value (spans are copied), so
        /// the bundle is independent of the arguments' lifetime and can be recorded on any thread.
        class MetalRenderBundleEncoder final : public rhi::RenderBundleEncoder {
          public:
            MetalRenderBundleEncoder(MetalDevice &device, u32 view_mask) : device_(device) { record_.view_mask = view_mask; }

            void set_pipeline(rhi::RenderPipelineHandle pipeline) override {
                add([pipeline](MetalRenderPassEncoder &pass) { pass.set_pipeline(pipeline); });
            }
            void set_bind_group(u32 index, rhi::BindGroupHandle group, span<const u32> dynamic_offsets = {}) override {
                add([index, group, offsets = vector<u32>(dynamic_offsets.begin(), dynamic_offsets.end())](MetalRenderPassEncoder &pass) {
                    pass.set_bind_group(index, group, offsets);
                });
            }
            void set_vertex_buffer(u32 slot, rhi::BufferHandle buffer, u64 offset = 0) override {
                add([slot, buffer, offset](MetalRenderPassEncoder &pass) { pass.set_vertex_buffer(slot, buffer, offset); });
            }
            void set_index_buffer(rhi::BufferHandle buffer, rhi::IndexFormat format, u64 offset = 0) override {
                add([buffer, format, offset](MetalRenderPassEncoder &pass) { pass.set_index_buffer(buffer, format, offset); });
            }
            void set_push_constants(rhi::ShaderStage stages, u32 offset, span<const std::byte> data) override {
                add([stages, offset, bytes = vector<std::byte>(data.begin(), data.end())](MetalRenderPassEncoder &pass) {
                    pass.set_push_constants(stages, offset, bytes);
                });
            }
            void set_viewport(const rhi::Viewport &viewport) override {
                add([viewport](MetalRenderPassEncoder &pass) { pass.set_viewport(viewport); });
            }
            void set_scissor(const rhi::Rect2D &scissor) override {
                add([scissor](MetalRenderPassEncoder &pass) { pass.set_scissor(scissor); });
            }
            void set_sample_locations(u32 samples, rhi::Extent2D grid, span<const rhi::SampleLocation> locations) override {
                add([samples, grid, copy = vector<rhi::SampleLocation>(locations.begin(), locations.end())](MetalRenderPassEncoder &pass) {
                    pass.set_sample_locations(samples, grid, copy);
                });
            }
            void set_blend_constant(const rhi::ClearColor &color) override {
                add([color](MetalRenderPassEncoder &pass) { pass.set_blend_constant(color); });
            }
            void set_stencil_reference(u32 reference) override {
                add([reference](MetalRenderPassEncoder &pass) { pass.set_stencil_reference(reference); });
            }
            void set_depth_bounds(f32 min_depth, f32 max_depth) override {
                add([min_depth, max_depth](MetalRenderPassEncoder &pass) { pass.set_depth_bounds(min_depth, max_depth); });
            }
            void draw(const rhi::DrawArgs &args) override {
                add([args](MetalRenderPassEncoder &pass) { pass.draw(args); });
            }
            void draw_indexed(const rhi::DrawIndexedArgs &args) override {
                add([args](MetalRenderPassEncoder &pass) { pass.draw_indexed(args); });
            }
            void draw_mesh_tasks(const rhi::DrawMeshTasksArgs &args) override {
                add([args](MetalRenderPassEncoder &pass) { pass.draw_mesh_tasks(args); });
            }
            void draw_indirect(rhi::BufferHandle buffer, u64 offset) override {
                add([buffer, offset](MetalRenderPassEncoder &pass) { pass.draw_indirect(buffer, offset); });
            }
            void draw_indexed_indirect(rhi::BufferHandle buffer, u64 offset) override {
                add([buffer, offset](MetalRenderPassEncoder &pass) { pass.draw_indexed_indirect(buffer, offset); });
            }
            void draw_indirect(rhi::BufferHandle buffer, u64 offset, u32 draw_count, u32 stride) override {
                add([buffer, offset, draw_count, stride](MetalRenderPassEncoder &pass) { pass.draw_indirect(buffer, offset, draw_count, stride); });
            }
            void draw_indexed_indirect(rhi::BufferHandle buffer, u64 offset, u32 draw_count, u32 stride) override {
                add([buffer, offset, draw_count, stride](MetalRenderPassEncoder &pass) { pass.draw_indexed_indirect(buffer, offset, draw_count, stride); });
            }
            void draw_indirect_count(rhi::BufferHandle buffer, u64 offset, rhi::BufferHandle count, u64 count_offset, u32 max_draws, u32 stride) override {
                add([=](MetalRenderPassEncoder &pass) { pass.draw_indirect_count(buffer, offset, count, count_offset, max_draws, stride); });
            }
            void draw_indexed_indirect_count(rhi::BufferHandle buffer, u64 offset, rhi::BufferHandle count, u64 count_offset, u32 max_draws, u32 stride) override {
                add([=](MetalRenderPassEncoder &pass) { pass.draw_indexed_indirect_count(buffer, offset, count, count_offset, max_draws, stride); });
            }
            void draw_mesh_tasks_indirect(rhi::BufferHandle buffer, u64 offset) override {
                add([buffer, offset](MetalRenderPassEncoder &pass) { pass.draw_mesh_tasks_indirect(buffer, offset); });
            }
            void draw_mesh_tasks_indirect_count(rhi::BufferHandle buffer, u64 offset, rhi::BufferHandle count, u64 count_offset, u32 max_draws, u32 stride) override {
                add([=](MetalRenderPassEncoder &pass) { pass.draw_mesh_tasks_indirect_count(buffer, offset, count, count_offset, max_draws, stride); });
            }
            [[nodiscard]] rhi::RhiExpected<rhi::RenderBundleHandle> finish() override {
                if (finished_) {
                    return std::unexpected(metal_error("render bundle finish", "already finished"));
                }
                finished_ = true;
                return device_.store_render_bundle(std::move(record_));
            }

          private:
            void add(std::function<void(MetalRenderPassEncoder &)> command) { record_.commands.push_back(std::move(command)); }

            MetalDevice &device_;
            RenderBundleRecord record_;
            bool finished_ = false;
        };

    } // namespace

    rhi::RhiExpected<unique_ptr<rhi::RenderBundleEncoder>> MetalDevice::create_render_bundle_encoder(const rhi::RenderBundleDesc &desc) {
        return unique_ptr<rhi::RenderBundleEncoder>{std::make_unique<MetalRenderBundleEncoder>(*this, desc.view_mask)};
    }


} // namespace SFT::Core::Metal
