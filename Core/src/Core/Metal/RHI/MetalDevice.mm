// The Metal RHI device: resources, bind groups, pipelines, synchronization and presentation.
//
// EXPERIMENTAL. Written without access to Apple hardware or a macOS SDK: it has never been compiled or run. Expect compile errors
// first, then behavior bugs. See plans/metal-backend.md for what is implemented, what is deliberately unsupported, and how to report.

#import <CoreGraphics/CoreGraphics.h>

#include <Core/Metal/RHI/MetalCocoa.hpp>

#include <Foundation/CacheDirectory.hpp>
#include <Core/Metal/RHI/MetalCommandEncoder.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <format>
#include <thread>
#include <utility>

namespace SFT::Core::Metal {

    namespace {

        [[nodiscard]] NSString *ns_string(const char *text) { return text != nullptr ? [NSString stringWithUTF8String:text] : nil; }

        [[nodiscard]] std::string describe(NSError *error) {
            if (error == nil) {
                return {};
            }
            return std::string{[[error localizedDescription] UTF8String] ?: ""};
        }

        [[nodiscard]] MTLTextureUsage to_mtl_usage(rhi::TextureUsage usage) noexcept {
            MTLTextureUsage out = MTLTextureUsageUnknown;
            if (rhi::has_any(usage, rhi::TextureUsage::Sampled)) out |= MTLTextureUsageShaderRead;
            if (rhi::has_any(usage, rhi::TextureUsage::Storage)) out |= MTLTextureUsageShaderRead | MTLTextureUsageShaderWrite;
            if (rhi::has_any(usage, rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::DepthStencilAttachment)) {
                out |= MTLTextureUsageRenderTarget;
            }
            // Views may reinterpret the format (an sRGB view of a linear texture), which Metal only allows when asked up front.
            out |= MTLTextureUsagePixelFormatView;
            return out;
        }

    } // namespace

    rhi::RhiError metal_error(std::string_view what, std::string_view detail) {
        std::string message = "Metal: " + std::string{what} + " failed";
        message += detail.empty() ? "." : (": " + std::string{detail});
        return rhi::RhiError{.code = rhi::RhiErrorCode::OperationFailed, .message = std::move(message)};
    }

    rhi::RhiError unsupported_by_metal(std::string_view what) {
        return rhi::RhiError{.code = rhi::RhiErrorCode::Unsupported,
                             .message = std::string{what} + " is not provided by the Metal backend."};
    }

    MetalDevice::MetalDevice(id<MTLDevice> device, rhi::AdapterInfo info, rhi::DeviceLimits limits, rhi::FeatureSet features,
                             rhi::FeatureProperties properties)
        : device_(device), adapter_info_(std::move(info)), limits_(limits), features_(features), properties_(properties) {
        queue_ = [device_ newCommandQueue];
        depth24_supported_ = [device_ isDepth24Stencil8PixelFormatSupported];

        // Occlusion queries: one shared buffer of 8-byte results that every render pass attaches (see QuerySetRecord::pool_first).
        constexpr u32 visibility_slots = 32768;
        visibility_pool_ = [device_ newBufferWithLength:visibility_slots * 8 options:MTLResourceStorageModeShared];
        visibility_pool_.label = @"Sturdy occlusion results";
        visibility_pool_lease_ = allocation_tracker_.track(RHI::AllocationKind::Other, [visibility_pool_ allocatedSize], false, "occlusion results");
        visibility_free_.push_back({0u, visibility_slots});

        // Timestamp queries need counter sampling: at stage (encoder) boundaries on Apple GPUs, at blit boundaries on others.
        for (id<MTLCounterSet> set in [device_ counterSets]) {
            if ([set.name isEqualToString:MTLCommonCounterSetTimestamp]) {
                timestamp_counter_set_ = set;
            }
        }
        if (timestamp_counter_set_ != nil) {
            counter_stage_sampling_ = [device_ supportsCounterSampling:MTLCounterSamplingPointAtStageBoundary];
            counter_blit_sampling_ = [device_ supportsCounterSampling:MTLCounterSamplingPointAtBlitBoundary];
        }
        // The pipeline archive for this GPU; the registry id distinguishes identical devices, and Metal itself rejects an archive built by another
        // driver/OS version (the load fails and a fresh one starts).
        binary_archive_path_ = Foundation::cache_subdirectory("pipelines", std::filesystem::path{".cache/pipelines"}) /
                               std::format("metal_{:016x}.archive", static_cast<u64>([device_ registryID]));
        {
            MTLBinaryArchiveDescriptor *archive_descriptor = [[MTLBinaryArchiveDescriptor alloc] init];
            std::error_code archive_ec;
            const bool had_file = std::filesystem::exists(binary_archive_path_, archive_ec);
            if (had_file) {
                archive_descriptor.url = [NSURL fileURLWithPath:ns_string(binary_archive_path_.string().c_str())];
            }
            NSError *archive_error = nil;
            binary_archive_ = [device_ newBinaryArchiveWithDescriptor:archive_descriptor error:&archive_error];
            if (binary_archive_ == nil && had_file) {
                // Stale or incompatible: start an empty one; it replaces the file when saved.
                archive_descriptor.url = nil;
                binary_archive_ = [device_ newBinaryArchiveWithDescriptor:archive_descriptor error:&archive_error];
            }
            Foundation::log_info("Metal: pipeline archive {}.", binary_archive_ == nil ? "unavailable" : (had_file ? "loaded or reset" : "created fresh"));
        }

        // CPU/GPU timestamp pair taken now; a later pair gives the GPU tick length, since counter results are in GPU ticks.
        [device_ sampleTimestamps:&calibration_cpu_ gpuTimestamp:&calibration_gpu_];
        queue_infos_.push_back(rhi::QueueInfo{
            .queue = rhi::QueueClass::Graphics,
            .capabilities = rhi::QueueCapability::Graphics | rhi::QueueCapability::Compute | rhi::QueueCapability::Transfer,
            .lane_count = 1,
        });
        report_.supported_features = features_;
        report_.requested_required_features = features_;
        report_.enabled_required_features = features_;
    }

    MetalDevice::~MetalDevice() {
        wait_idle();
        if (binary_archive_ != nil && binary_archive_dirty_) {
            // Written beside the target and renamed over it, so a crash mid-write never leaves a half archive.
            std::error_code ec;
            std::filesystem::create_directories(binary_archive_path_.parent_path(), ec);
            const std::filesystem::path temp = binary_archive_path_.string() + ".tmp";
            NSError *error = nil;
            if ([binary_archive_ serializeToURL:[NSURL fileURLWithPath:ns_string(temp.string().c_str())] error:&error]) {
                std::filesystem::rename(temp, binary_archive_path_, ec);
            } else {
                Foundation::log_warn("Metal: could not save the pipeline archive: {}", describe(error));
            }
        }
        swapchains_.drain([](SwapchainRecord &) {});
        surfaces_.drain([](SurfaceRecord &) {});
        // The remaining pools hold only ARC references, released as each slot is destroyed.
    }

    rhi::FormatCapabilities MetalDevice::format_capabilities(rhi::Format format) const noexcept {
        rhi::FormatCapabilities caps = rhi::portable_format_capabilities(format);
        u32 counts = 1;
        for (const u32 samples : {2u, 4u, 8u}) {
            if ([device_ supportsTextureSampleCount:samples]) {
                counts |= samples;
            }
        }
        if (caps.color_attachment || format_has_depth(format)) {
            caps.sample_counts = counts;
        }
        return caps;
    }

    // ---- Buffers -------------------------------------------------------------------------------------------------------------------

    rhi::RhiExpected<rhi::BufferHandle> MetalDevice::create_buffer(const rhi::BufferDesc &desc) {
        @autoreleasepool {
            // Shared storage everywhere: on Apple silicon that is the only host-visible mode and as fast as any, and it keeps write_buffer
            // and map_buffer trivially correct on discrete GPUs too, at some cost to them. Upload heaps are write-combined.
            MTLResourceOptions options = MTLResourceStorageModeShared;
            // A GPU with its own VRAM (an Intel Mac's AMD card) reads private storage much faster than system memory; device-local data reaches
            // it through staging copies, as on Vulkan. Unified-memory Apple silicon has one memory and nothing to gain.
            const bool private_storage = desc.memory == rhi::MemoryLocation::DeviceLocal && ![device_ hasUnifiedMemory];
            if (private_storage) {
                options = MTLResourceStorageModePrivate;
            }
            if (desc.memory == rhi::MemoryLocation::HostUpload) {
                options |= MTLResourceCPUCacheModeWriteCombined;
            }
            if (desc.size > [device_ maxBufferLength]) {
                return std::unexpected(rhi::RhiError{.code = rhi::RhiErrorCode::OutOfMemory,
                                                     .message = std::format("Metal: a {} byte buffer exceeds this device's maximum of {}.", desc.size,
                                                                            static_cast<u64>([device_ maxBufferLength]))});
            }
            id<MTLBuffer> buffer = [device_ newBufferWithLength:std::max<u64>(desc.size, 1) options:options];
            if (buffer == nil) {
                return std::unexpected(rhi::RhiError{.code = rhi::RhiErrorCode::OutOfMemory,
                                                     .message = std::format("Metal: could not allocate a {} byte buffer.", desc.size)});
            }
            if (desc.label != nullptr) {
                buffer.label = ns_string(desc.label);
            }
            return buffers_.insert(BufferEntry{.buffer = buffer,
                                               .size = desc.size,
                                               .memory = desc.memory,
                                               .host_visible = !private_storage,
                                               .lease = allocation_tracker_.track(RHI::AllocationKind::Buffer, [buffer allocatedSize],
                                                                                  private_storage || [device_ hasUnifiedMemory],
                                                                                  desc.label != nullptr ? std::string(desc.label) : std::string())});
        }
    }

    std::shared_ptr<RHI::AllocationTracker::Lease> MetalDevice::track_transient_buffer(id<MTLBuffer> buffer, const char *label) {
        return std::make_shared<RHI::AllocationTracker::Lease>(
            allocation_tracker_.track(RHI::AllocationKind::Staging, [buffer allocatedSize], false, label != nullptr ? std::string(label) : std::string()));
    }

    /// Every live allocation of this device. Metal has a total (`currentAllocatedSize`) but it also counts resources the system makes for the
    /// drawable and for command encoding, so it is not a figure the tracked sum is expected to equal: the report is not reconciled.
    rhi::RhiExpected<rhi::MemoryReport> MetalDevice::memory_report() const {
        return allocation_tracker_.report();
    }

    /// Apple silicon has one memory for CPU and GPU, so every buffer is host-visible and device-local at once. A Mac with a discrete GPU (an Intel
    /// Mac's AMD card) keeps device-local data in private VRAM written through staging, and has no CPU-mappable window into it.
    rhi::HostVisibleDeviceMemory MetalDevice::host_visible_device_memory() const noexcept {
        if (device_ != nil && [device_ hasUnifiedMemory]) {
            return {rhi::HostVisibleDeviceMemoryKind::Unified, static_cast<u64>([device_ recommendedMaxWorkingSetSize])};
        }
        return {};
    }

    void MetalDevice::destroy_buffer(rhi::BufferHandle handle) noexcept { buffers_.erase(handle); }

    rhi::RhiResult MetalDevice::write_buffer(rhi::BufferHandle handle, u64 offset, span<const std::byte> data) {
        BufferEntry *entry = buffers_.find(handle);
        if (entry == nullptr) {
            return std::unexpected(metal_error("write_buffer", "unknown buffer"));
        }
        if (offset + data.size() > entry->size) {
            return std::unexpected(rhi::RhiError{.code = rhi::RhiErrorCode::InvalidArgument, .message = "Metal: write_buffer is out of range."});
        }
        if (data.empty()) {
            return {};
        }
        if (!entry->host_visible) {
            // Private storage: copy through a shared staging buffer on the queue, ordered ahead of any later submit.
            @autoreleasepool {
                id<MTLBuffer> staging = [device_ newBufferWithBytes:data.data() length:data.size() options:MTLResourceStorageModeShared];
                const std::shared_ptr<RHI::AllocationTracker::Lease> staging_lease = track_transient_buffer(staging, "write_buffer staging");
                id<MTLCommandBuffer> command_buffer = [queue_ commandBuffer];
                id<MTLBlitCommandEncoder> blit = [command_buffer blitCommandEncoder];
                [blit copyFromBuffer:staging sourceOffset:0 toBuffer:entry->buffer destinationOffset:offset size:data.size()];
                [blit endEncoding];
                [command_buffer addCompletedHandler:^(id<MTLCommandBuffer>) {
                    (void)staging; // keeps the staging buffer alive until the copy has run
                    (void)staging_lease; // and registered until then
                }];
                [command_buffer commit];
            }
            return {};
        }
        std::memcpy(static_cast<std::byte *>([entry->buffer contents]) + offset, data.data(), data.size());
        return {};
    }

    rhi::RhiExpected<span<std::byte>> MetalDevice::map_buffer(rhi::BufferHandle handle) {
        BufferEntry *entry = buffers_.find(handle);
        if (entry == nullptr) {
            return std::unexpected(metal_error("map_buffer", "unknown buffer"));
        }
        if (!entry->host_visible) {
            return std::unexpected(metal_error("map_buffer", "the buffer is in device-local private memory; write it through write_buffer or a copy"));
        }
        return span<std::byte>{static_cast<std::byte *>([entry->buffer contents]), static_cast<usize>(entry->size)};
    }

    void MetalDevice::unmap_buffer(rhi::BufferHandle) noexcept {
        // Shared-storage buffers stay mapped for their whole life; nothing to flush on Apple silicon.
    }

    rhi::RhiExpected<u64> MetalDevice::buffer_device_address(rhi::BufferHandle handle) const {
        // `gpuAddress` needs Metal 3 argument-buffer tier 2 / GPU family Apple 6+ or Mac 2; reported where the OS provides it.
        const BufferEntry *entry = buffers_.find(handle);
        if (entry == nullptr) {
            return std::unexpected(metal_error("buffer_device_address", "unknown buffer"));
        }
        if (@available(macOS 13.0, *)) {
            return static_cast<u64>([entry->buffer gpuAddress]);
        }
        return std::unexpected(unsupported_by_metal("Buffer device addresses before macOS 13"));
    }

    // ---- Textures ------------------------------------------------------------------------------------------------------------------

    rhi::RhiExpected<rhi::TextureHandle> MetalDevice::create_texture(const rhi::TextureDesc &desc) {
        @autoreleasepool {
            const MTLPixelFormat pixel_format = to_mtl_format(desc.format, depth24_supported_);
            if (pixel_format == MTLPixelFormatInvalid) {
                return std::unexpected(rhi::RhiError{.code = rhi::RhiErrorCode::InvalidArgument, .message = "Metal: texture has no pixel format."});
            }
            const bool is_3d = desc.dimension == rhi::TextureDimension::Dim3D;
            const u32 layers = is_3d ? 1u : std::max(desc.extent.depth_or_layers, 1u);
            const u32 samples = static_cast<u32>(desc.samples);

            MTLTextureDescriptor *descriptor = [[MTLTextureDescriptor alloc] init];
            if (is_3d) {
                descriptor.textureType = MTLTextureType3D;
            } else if (desc.dimension == rhi::TextureDimension::Dim1D) {
                descriptor.textureType = layers > 1 ? MTLTextureType1DArray : MTLTextureType1D;
            } else if (samples > 1) {
                descriptor.textureType = layers > 1 ? MTLTextureType2DMultisampleArray : MTLTextureType2DMultisample;
            } else {
                descriptor.textureType = layers > 1 ? MTLTextureType2DArray : MTLTextureType2D;
            }
            descriptor.pixelFormat = pixel_format;
            descriptor.width = desc.extent.width;
            descriptor.height = desc.dimension == rhi::TextureDimension::Dim1D ? 1 : desc.extent.height;
            descriptor.depth = is_3d ? std::max(desc.extent.depth_or_layers, 1u) : 1;
            descriptor.arrayLength = layers;
            descriptor.mipmapLevelCount = std::max(desc.mip_levels, 1u);
            descriptor.sampleCount = samples;
            descriptor.storageMode = MTLStorageModePrivate;
            descriptor.usage = to_mtl_usage(desc.usage);

            id<MTLTexture> texture = [device_ newTextureWithDescriptor:descriptor];
            if (texture == nil) {
                return std::unexpected(metal_error("create_texture", "the device rejected the texture description"));
            }
            if (desc.label != nullptr) {
                texture.label = ns_string(desc.label);
            }
            return textures_.insert(TextureEntry{.texture = texture,
                                                 .format = desc.format,
                                                 .extent = desc.extent,
                                                 .mip_levels = std::max(desc.mip_levels, 1u),
                                                 .samples = samples,
                                                 .dimension = desc.dimension,
                                                 .lease = allocation_tracker_.track(RHI::AllocationKind::Texture, [texture allocatedSize], true,
                                                                                    desc.label != nullptr ? std::string(desc.label) : std::string())});
        }
    }

    void MetalDevice::destroy_texture(rhi::TextureHandle handle) noexcept { textures_.erase(handle); }

    rhi::RhiExpected<rhi::TextureViewHandle> MetalDevice::create_texture_view(const rhi::TextureViewDesc &desc) {
        @autoreleasepool {
            TextureEntry *parent = textures_.find(desc.texture);
            if (parent == nullptr) {
                return std::unexpected(metal_error("create_texture_view", "unknown texture"));
            }
            const rhi::Format format = desc.format == rhi::Format::Undefined ? parent->format : desc.format;
            const u32 mip_count = desc.mip_level_count == rhi::all_remaining ? parent->mip_levels - desc.base_mip_level : desc.mip_level_count;
            const bool is_3d = parent->dimension == rhi::TextureDimension::Dim3D;
            const u32 total_layers = is_3d ? 1u : std::max(parent->extent.depth_or_layers, 1u);
            u32 layer_count = desc.array_layer_count == rhi::all_remaining ? total_layers - desc.base_array_layer : desc.array_layer_count;
            if (desc.view_type == rhi::TextureViewType::ViewCube) {
                layer_count = 6;
            }
            const MTLTextureType type = to_mtl_view_type(desc.view_type, parent->samples > 1);
            const NSRange levels = NSMakeRange(desc.base_mip_level, mip_count);
            const NSRange slices = NSMakeRange(desc.base_array_layer, is_3d ? 1 : layer_count);
            id<MTLTexture> view = [parent->texture newTextureViewWithPixelFormat:to_mtl_format(format, depth24_supported_)
                                                                      textureType:type
                                                                           levels:levels
                                                                           slices:slices];
            if (view == nil) {
                return std::unexpected(metal_error("create_texture_view", "the device rejected the view"));
            }
            if (desc.label != nullptr) {
                view.label = ns_string(desc.label);
            }
            return texture_views_.insert(TextureViewEntry{.view = view, .texture = desc.texture, .format = format});
        }
    }

    void MetalDevice::destroy_texture_view(rhi::TextureViewHandle handle) noexcept { texture_views_.erase(handle); }

    rhi::RhiExpected<rhi::SamplerHandle> MetalDevice::create_sampler(const rhi::SamplerDesc &desc) {
        @autoreleasepool {
            MTLSamplerDescriptor *descriptor = [[MTLSamplerDescriptor alloc] init];
            descriptor.minFilter = to_mtl_filter(desc.min_filter);
            descriptor.magFilter = to_mtl_filter(desc.mag_filter);
            descriptor.mipFilter = desc.mipmap_mode == rhi::MipmapMode::Linear ? MTLSamplerMipFilterLinear : MTLSamplerMipFilterNearest;
            descriptor.sAddressMode = to_mtl_address(desc.address_u);
            descriptor.tAddressMode = to_mtl_address(desc.address_v);
            descriptor.rAddressMode = to_mtl_address(desc.address_w);
            descriptor.lodMinClamp = desc.min_lod;
            descriptor.lodMaxClamp = desc.max_lod;
            // MTLSamplerDescriptor has no LOD bias; `mip_lod_bias` is not honored here (the shader can add it to its own sample call).
            descriptor.maxAnisotropy = static_cast<NSUInteger>(std::clamp(desc.max_anisotropy, 1.0f, 16.0f));
            descriptor.compareFunction = desc.compare_enable ? to_mtl_compare(desc.compare) : MTLCompareFunctionNever;
            switch (desc.border_color) {
                case rhi::BorderColor::TransparentBlack: descriptor.borderColor = MTLSamplerBorderColorTransparentBlack; break;
                case rhi::BorderColor::OpaqueBlack: descriptor.borderColor = MTLSamplerBorderColorOpaqueBlack; break;
                case rhi::BorderColor::OpaqueWhite: descriptor.borderColor = MTLSamplerBorderColorOpaqueWhite; break;
            }
            if (desc.label != nullptr) {
                descriptor.label = ns_string(desc.label);
            }
            id<MTLSamplerState> sampler = [device_ newSamplerStateWithDescriptor:descriptor];
            if (sampler == nil) {
                return std::unexpected(metal_error("create_sampler"));
            }
            return samplers_.insert(SamplerEntry{.sampler = sampler});
        }
    }

    void MetalDevice::destroy_sampler(rhi::SamplerHandle handle) noexcept { samplers_.erase(handle); }

    // ---- Shaders and binding -------------------------------------------------------------------------------------------------------

    rhi::RhiExpected<rhi::ShaderModuleHandle> MetalDevice::create_shader_module(const rhi::ShaderModuleDesc &desc) {
        @autoreleasepool {
            if (desc.language != rhi::ShaderLanguage::Msl) {
                return std::unexpected(rhi::RhiError{.code = rhi::RhiErrorCode::Unsupported,
                                                     .message = "Metal: shader modules must be Metal Shading Language source."});
            }
            NSString *source = [[NSString alloc] initWithBytes:desc.code.data() length:desc.code.size() encoding:NSUTF8StringEncoding];
            if (source == nil) {
                return std::unexpected(rhi::RhiError{.code = rhi::RhiErrorCode::InvalidArgument, .message = "Metal: shader source is not UTF-8."});
            }
            MTLCompileOptions *options = [[MTLCompileOptions alloc] init];
            if (@available(macOS 13.0, *)) {
                options.languageVersion = MTLLanguageVersion3_0;
            }
            // Parity with the Vulkan path, which the shaders were written against:
            //  - A vertex position computed by two different shaders must come out bit-identical, because depth-equal passes (the material pass
            //    after the depth prepass, object history) rely on it. Metal only promises that with preserveInvariance.
            //  - IEEE semantics: the default fast-math assumes no NaN/infinity and relaxes precision, so a shader that tests isnan()/isinf() or
            //    divides by a possible zero would behave differently from SPIR-V. Safe mode keeps the results the Vulkan renderer produces.
            options.preserveInvariance = YES;
            if (@available(macOS 15.0, *)) {
                options.mathMode = MTLMathModeSafe;
            } else {
                options.fastMathEnabled = NO;
            }
            NSError *error = nil;
            id<MTLLibrary> library = [device_ newLibraryWithSource:source options:options error:&error];
            if (library == nil) {
                return std::unexpected(metal_error("compiling Metal Shading Language", describe(error)));
            }

            ShaderModuleEntry entry{.library = library};
            // The threadgroup size trailer the shader compiler appends to compute entry points (see ShaderImpl.cpp).
            const NSRange marker = [source rangeOfString:@"// sturdy:numthreads "];
            if (marker.location != NSNotFound) {
                const char *tail = [[source substringFromIndex:marker.location + marker.length] UTF8String];
                unsigned x = 0, y = 0, z = 0;
                if (tail != nullptr && std::sscanf(tail, "%u %u %u", &x, &y, &z) == 3) {
                    entry.threads[0] = x;
                    entry.threads[1] = y;
                    entry.threads[2] = z;
                }
            }
            return shader_modules_.insert(std::move(entry));
        }
    }

    void MetalDevice::destroy_shader_module(rhi::ShaderModuleHandle handle) noexcept { shader_modules_.erase(handle); }

    rhi::RhiExpected<rhi::BindGroupLayoutHandle> MetalDevice::create_bind_group_layout(const rhi::BindGroupLayoutDesc &desc) {
        BindGroupLayoutEntryRecord record;
        record.entries.assign(desc.entries.begin(), desc.entries.end());
        return bind_group_layouts_.insert(std::move(record));
    }

    void MetalDevice::destroy_bind_group_layout(rhi::BindGroupLayoutHandle handle) noexcept { bind_group_layouts_.erase(handle); }

    rhi::RhiExpected<rhi::BindGroupHandle> MetalDevice::create_bind_group(const rhi::BindGroupDesc &desc) {
        const BindGroupLayoutEntryRecord *layout = bind_group_layouts_.find(desc.layout);
        if (layout == nullptr) {
            return std::unexpected(metal_error("create_bind_group", "unknown layout"));
        }
        BindGroupRecord record;
        record.bindings.reserve(desc.entries.size());
        for (const rhi::BindGroupEntry &entry : desc.entries) {
            const auto declared = std::ranges::find(layout->entries, entry.binding, &rhi::BindGroupLayoutEntry::binding);
            if (declared == layout->entries.end()) {
                return std::unexpected(metal_error("create_bind_group", std::format("binding {} is not in the layout", entry.binding)));
            }
            // Metal's argument tables are shared by every bind group; the reflected register is the slot.
            const u32 base = declared->shader_register != ~0u ? declared->shader_register : declared->binding;
            ResolvedBinding resolved{.type = declared->type,
                                     .slot = base + entry.array_element,
                                     .visibility = declared->visibility,
                                     .dynamic_offset = declared->has_dynamic_offset};
            switch (declared->type) {
                case rhi::BindingType::UniformBuffer:
                case rhi::BindingType::StorageBuffer:
                case rhi::BindingType::ReadOnlyStorageBuffer: {
                    const BufferEntry *buffer = buffers_.find(entry.buffer);
                    if (buffer == nullptr) {
                        return std::unexpected(metal_error("create_bind_group", std::format("binding {} has no buffer", entry.binding)));
                    }
                    resolved.buffer = buffer->buffer;
                    resolved.offset = entry.offset;
                    break;
                }
                case rhi::BindingType::SampledTexture:
                case rhi::BindingType::StorageTexture:
                case rhi::BindingType::InputAttachment: {
                    const TextureViewEntry *view = texture_views_.find(entry.texture_view);
                    if (view == nullptr) {
                        return std::unexpected(metal_error("create_bind_group", std::format("binding {} has no texture view", entry.binding)));
                    }
                    resolved.texture = view->view;
                    break;
                }
                case rhi::BindingType::Sampler: {
                    const SamplerEntry *sampler = samplers_.find(entry.sampler);
                    if (sampler == nullptr) {
                        return std::unexpected(metal_error("create_bind_group", std::format("binding {} has no sampler", entry.binding)));
                    }
                    resolved.sampler = sampler->sampler;
                    break;
                }
                case rhi::BindingType::CombinedImageSampler: {
                    const TextureViewEntry *view = texture_views_.find(entry.texture_view);
                    const SamplerEntry *sampler = samplers_.find(entry.sampler);
                    if (view == nullptr || sampler == nullptr) {
                        return std::unexpected(metal_error("create_bind_group", std::format("binding {} needs a view and a sampler", entry.binding)));
                    }
                    resolved.texture = view->view;
                    resolved.sampler = sampler->sampler;
                    // Slang's Metal output numbers a combined sampler's texture and sampler with the same index.
                    resolved.sampler_slot = resolved.slot;
                    break;
                }
                case rhi::BindingType::AccelerationStructure: {
                    const AccelerationStructureEntry *structure = acceleration_structures_.find(entry.acceleration_structure);
                    if (structure == nullptr) {
                        return std::unexpected(metal_error("create_bind_group", std::format("binding {} has no acceleration structure", entry.binding)));
                    }
                    resolved.accel = structure->structure;
                    resolved.accel_children = structure->children; // shared: a later build of the top level updates what bindings see
                    break;
                }
            }
            record.bindings.push_back(resolved);
        }
        return bind_groups_.insert(std::move(record));
    }

    void MetalDevice::destroy_bind_group(rhi::BindGroupHandle handle) noexcept { bind_groups_.erase(handle); }

    rhi::RhiExpected<rhi::PipelineLayoutHandle> MetalDevice::create_pipeline_layout(const rhi::PipelineLayoutDesc &desc) {
        PipelineLayoutRecord record;
        record.push_constants.assign(desc.push_constant_ranges.begin(), desc.push_constant_ranges.end());
        for (const rhi::PushConstantRange &range : record.push_constants) {
            record.push_size = std::max(record.push_size, range.offset + range.size);
        }
        if (record.push_size > max_inline_bytes) {
            return std::unexpected(rhi::RhiError{.code = rhi::RhiErrorCode::Unsupported,
                                                 .message = std::format("Metal: push constants of {} bytes exceed the {} byte setBytes limit.",
                                                                        record.push_size, max_inline_bytes)});
        }
        return pipeline_layouts_.insert(std::move(record));
    }

    void MetalDevice::destroy_pipeline_layout(rhi::PipelineLayoutHandle handle) noexcept { pipeline_layouts_.erase(handle); }

    // ---- Pipelines -----------------------------------------------------------------------------------------------------------------

    id<MTLRenderPipelineState> MetalDevice::make_render_state(MTLRenderPipelineDescriptor *descriptor, NSError **error) {
        if (binary_archive_ == nil) {
            return [device_ newRenderPipelineStateWithDescriptor:descriptor error:error];
        }
        descriptor.binaryArchives = @[binary_archive_];
        id<MTLRenderPipelineState> state = [device_ newRenderPipelineStateWithDescriptor:descriptor
                                                                                  options:MTLPipelineOptionFailOnBinaryArchiveMiss
                                                                               reflection:nil
                                                                                    error:error];
        if (state != nil) {
            return state; // an archive hit: no compile
        }
        state = [device_ newRenderPipelineStateWithDescriptor:descriptor error:error];
        if (state != nil) {
            std::lock_guard lock{binary_archive_mutex_};
            NSError *archive_error = nil;
            if ([binary_archive_ addRenderPipelineFunctionsWithDescriptor:descriptor error:&archive_error]) {
                binary_archive_dirty_ = true;
            }
        }
        return state;
    }

    id<MTLComputePipelineState> MetalDevice::make_compute_state(MTLComputePipelineDescriptor *descriptor, NSError **error) {
        if (binary_archive_ == nil) {
            return [device_ newComputePipelineStateWithDescriptor:descriptor options:MTLPipelineOptionNone reflection:nil error:error];
        }
        descriptor.binaryArchives = @[binary_archive_];
        id<MTLComputePipelineState> state = [device_ newComputePipelineStateWithDescriptor:descriptor
                                                                                    options:MTLPipelineOptionFailOnBinaryArchiveMiss
                                                                                 reflection:nil
                                                                                      error:error];
        if (state != nil) {
            return state;
        }
        state = [device_ newComputePipelineStateWithDescriptor:descriptor options:MTLPipelineOptionNone reflection:nil error:error];
        if (state != nil) {
            std::lock_guard lock{binary_archive_mutex_};
            NSError *archive_error = nil;
            if ([binary_archive_ addComputePipelineFunctionsWithDescriptor:descriptor error:&archive_error]) {
                binary_archive_dirty_ = true;
            }
        }
        return state;
    }

    rhi::RhiExpected<rhi::RenderPipelineHandle> MetalDevice::create_render_pipeline(const rhi::RenderPipelineDesc &desc) {
        @autoreleasepool {
            if (desc.mesh.module.value != 0) {
                return create_mesh_pipeline(desc);
            }
            const ShaderModuleEntry *vertex_module = shader_modules_.find(desc.vertex.module);
            if (vertex_module == nullptr) {
                return std::unexpected(metal_error("create_render_pipeline", "missing vertex shader module"));
            }
            id<MTLFunction> vertex_function = [vertex_module->library newFunctionWithName:ns_string(desc.vertex.entry_point)];
            if (vertex_function == nil) {
                return std::unexpected(metal_error("create_render_pipeline", std::format("no vertex function '{}'", desc.vertex.entry_point)));
            }
            id<MTLFunction> fragment_function = nil;
            if (desc.fragment.module.value != 0) {
                const ShaderModuleEntry *fragment_module = shader_modules_.find(desc.fragment.module);
                if (fragment_module == nullptr) {
                    return std::unexpected(metal_error("create_render_pipeline", "unknown fragment shader module"));
                }
                fragment_function = [fragment_module->library newFunctionWithName:ns_string(desc.fragment.entry_point)];
                if (fragment_function == nil) {
                    return std::unexpected(metal_error("create_render_pipeline", std::format("no fragment function '{}'", desc.fragment.entry_point)));
                }
            }

            MTLRenderPipelineDescriptor *descriptor = [[MTLRenderPipelineDescriptor alloc] init];
            descriptor.vertexFunction = vertex_function;
            descriptor.fragmentFunction = fragment_function;
            descriptor.rasterSampleCount = static_cast<NSUInteger>(desc.multisample.samples);
            descriptor.alphaToCoverageEnabled = desc.multisample.alpha_to_coverage_enable;
            descriptor.inputPrimitiveTopology = to_mtl_topology_class(desc.topology);
            if (desc.view_mask != 0) {
                descriptor.maxVertexAmplificationCount = static_cast<NSUInteger>(std::popcount(desc.view_mask));
            }
            if (desc.label != nullptr) {
                descriptor.label = ns_string(desc.label);
            }

            MTLVertexDescriptor *vertex_descriptor = [MTLVertexDescriptor vertexDescriptor];
            for (usize buffer_index = 0; buffer_index < desc.vertex_buffers.size(); ++buffer_index) {
                const rhi::VertexBufferLayout &layout = desc.vertex_buffers[buffer_index];
                const NSUInteger table_index = vertex_buffer_table_top - buffer_index;
                if (layout.stride == 0) {
                    vertex_descriptor.layouts[table_index].stepFunction = MTLVertexStepFunctionConstant;
                    vertex_descriptor.layouts[table_index].stepRate = 0;
                    vertex_descriptor.layouts[table_index].stride = 16; // Metal rejects a zero stride even for constant stepping.
                } else {
                    vertex_descriptor.layouts[table_index].stride = layout.stride;
                    vertex_descriptor.layouts[table_index].stepFunction =
                        layout.step_mode == rhi::VertexStepMode::Instance ? MTLVertexStepFunctionPerInstance : MTLVertexStepFunctionPerVertex;
                    vertex_descriptor.layouts[table_index].stepRate = 1;
                }
                for (const rhi::VertexAttribute &attribute : layout.attributes) {
                    vertex_descriptor.attributes[attribute.shader_location].format = to_mtl_vertex_format(attribute.format);
                    vertex_descriptor.attributes[attribute.shader_location].offset = attribute.offset;
                    vertex_descriptor.attributes[attribute.shader_location].bufferIndex = table_index;
                }
            }
            if (!desc.vertex_buffers.empty()) {
                descriptor.vertexDescriptor = vertex_descriptor;
            }

            for (usize i = 0; i < desc.color_targets.size(); ++i) {
                const rhi::ColorTargetState &target = desc.color_targets[i];
                MTLRenderPipelineColorAttachmentDescriptor *attachment = descriptor.colorAttachments[i];
                attachment.pixelFormat = to_mtl_format(target.format, depth24_supported_);
                attachment.writeMask = to_mtl_write_mask(target.write_mask);
                attachment.blendingEnabled = target.blend_enable;
                if (target.blend_enable) {
                    attachment.sourceRGBBlendFactor = to_mtl_blend_factor(target.color.src_factor);
                    attachment.destinationRGBBlendFactor = to_mtl_blend_factor(target.color.dst_factor);
                    attachment.rgbBlendOperation = to_mtl_blend_op(target.color.op);
                    attachment.sourceAlphaBlendFactor = to_mtl_blend_factor(target.alpha.src_factor);
                    attachment.destinationAlphaBlendFactor = to_mtl_blend_factor(target.alpha.dst_factor);
                    attachment.alphaBlendOperation = to_mtl_blend_op(target.alpha.op);
                }
            }
            if (desc.depth_stencil.format != rhi::Format::Undefined) {
                const MTLPixelFormat depth_format = to_mtl_format(desc.depth_stencil.format, depth24_supported_);
                if (format_has_depth(desc.depth_stencil.format)) {
                    descriptor.depthAttachmentPixelFormat = depth_format;
                }
                if (format_has_stencil(desc.depth_stencil.format)) {
                    descriptor.stencilAttachmentPixelFormat = depth_format;
                }
            }

            NSError *error = nil;
            id<MTLRenderPipelineState> state = make_render_state(descriptor, &error);
            if (state == nil) {
                return std::unexpected(metal_error("creating the render pipeline state", describe(error)));
            }

            RenderPipelineRecord record;
            fill_render_record(record, state, desc);
            return render_pipelines_.insert(std::move(record));
        }
    }

    /// The state a render pipeline carries outside its MTLRenderPipelineState: fixed-function mode and the depth/stencil state object.
    void MetalDevice::fill_render_record(RenderPipelineRecord &record, id<MTLRenderPipelineState> state, const rhi::RenderPipelineDesc &desc) {
            record.state = state;
            record.layout = desc.layout;
            record.topology = to_mtl_primitive(desc.topology);
            record.cull = desc.rasterization.cull_mode == rhi::CullMode::None    ? MTLCullModeNone
                          : desc.rasterization.cull_mode == rhi::CullMode::Front ? MTLCullModeFront
                                                                                 : MTLCullModeBack;
            record.winding = desc.rasterization.front_face == rhi::FrontFace::CounterClockwise ? MTLWindingCounterClockwise : MTLWindingClockwise;
            record.fill = desc.rasterization.polygon_mode == rhi::PolygonMode::Line ? MTLTriangleFillModeLines : MTLTriangleFillModeFill;
            record.depth_clip = desc.rasterization.depth_clamp_enable ? MTLDepthClipModeClamp : MTLDepthClipModeClip;
            record.depth_bias = desc.rasterization.depth_bias_constant;
            record.depth_slope = desc.rasterization.depth_bias_slope_scale;
            record.depth_clamp = desc.rasterization.depth_bias_clamp;

            if (desc.depth_stencil.format != rhi::Format::Undefined) {
                MTLDepthStencilDescriptor *depth_descriptor = [[MTLDepthStencilDescriptor alloc] init];
                depth_descriptor.depthCompareFunction =
                    desc.depth_stencil.depth_test_enable ? to_mtl_compare(desc.depth_stencil.depth_compare) : MTLCompareFunctionAlways;
                depth_descriptor.depthWriteEnabled = desc.depth_stencil.depth_write_enable;
                if (desc.depth_stencil.stencil_test_enable) {
                    const auto face = [&](const rhi::StencilFaceState &state_face) {
                        MTLStencilDescriptor *stencil = [[MTLStencilDescriptor alloc] init];
                        stencil.stencilFailureOperation = to_mtl_stencil_op(state_face.fail_op);
                        stencil.depthFailureOperation = to_mtl_stencil_op(state_face.depth_fail_op);
                        stencil.depthStencilPassOperation = to_mtl_stencil_op(state_face.pass_op);
                        stencil.stencilCompareFunction = to_mtl_compare(state_face.compare);
                        stencil.readMask = desc.depth_stencil.stencil_read_mask;
                        stencil.writeMask = desc.depth_stencil.stencil_write_mask;
                        return stencil;
                    };
                    depth_descriptor.frontFaceStencil = face(desc.depth_stencil.stencil_front);
                    depth_descriptor.backFaceStencil = face(desc.depth_stencil.stencil_back);
                }
                record.depth_stencil = [device_ newDepthStencilStateWithDescriptor:depth_descriptor];
            }
    }

    rhi::RhiExpected<rhi::RenderPipelineHandle> MetalDevice::create_mesh_pipeline(const rhi::RenderPipelineDesc &desc) {
        @autoreleasepool {
            if (@available(macOS 13.0, *)) {
                const ShaderModuleEntry *mesh_module = shader_modules_.find(desc.mesh.module);
                if (mesh_module == nullptr) {
                    return std::unexpected(metal_error("create_render_pipeline", "unknown mesh shader module"));
                }
                id<MTLFunction> mesh_function = [mesh_module->library newFunctionWithName:ns_string(desc.mesh.entry_point)];
                if (mesh_function == nil) {
                    return std::unexpected(metal_error("create_render_pipeline", std::format("no mesh function '{}'", desc.mesh.entry_point)));
                }
                const ShaderModuleEntry *task_module = desc.task.module.value != 0 ? shader_modules_.find(desc.task.module) : nullptr;
                id<MTLFunction> object_function = nil;
                if (desc.task.module.value != 0) {
                    if (task_module == nullptr) {
                        return std::unexpected(metal_error("create_render_pipeline", "unknown task shader module"));
                    }
                    object_function = [task_module->library newFunctionWithName:ns_string(desc.task.entry_point)];
                    if (object_function == nil) {
                        return std::unexpected(metal_error("create_render_pipeline", std::format("no task function '{}'", desc.task.entry_point)));
                    }
                }
                id<MTLFunction> fragment_function = nil;
                if (desc.fragment.module.value != 0) {
                    const ShaderModuleEntry *fragment_module = shader_modules_.find(desc.fragment.module);
                    if (fragment_module == nullptr) {
                        return std::unexpected(metal_error("create_render_pipeline", "unknown fragment shader module"));
                    }
                    fragment_function = [fragment_module->library newFunctionWithName:ns_string(desc.fragment.entry_point)];
                    if (fragment_function == nil) {
                        return std::unexpected(metal_error("create_render_pipeline", std::format("no fragment function '{}'", desc.fragment.entry_point)));
                    }
                }

                MTLMeshRenderPipelineDescriptor *descriptor = [[MTLMeshRenderPipelineDescriptor alloc] init];
                descriptor.meshFunction = mesh_function;
                descriptor.objectFunction = object_function;
                descriptor.fragmentFunction = fragment_function;
                descriptor.rasterSampleCount = static_cast<NSUInteger>(desc.multisample.samples);
                descriptor.alphaToCoverageEnabled = desc.multisample.alpha_to_coverage_enable;
                // The threadgroup sizes the shader compiler recorded bound the per-threadgroup thread counts the pipeline must be built for.
                const u32 *mesh_threads = mesh_module->threads;
                const auto product = [](const u32 *threads) { return std::max<u32>(1, threads[0]) * std::max<u32>(1, threads[1]) * std::max<u32>(1, threads[2]); };
                descriptor.maxTotalThreadsPerMeshThreadgroup = product(mesh_threads);
                if (task_module != nullptr) {
                    descriptor.maxTotalThreadsPerObjectThreadgroup = product(task_module->threads);
                }
                if (desc.label != nullptr) {
                    descriptor.label = ns_string(desc.label);
                }
                for (usize i = 0; i < desc.color_targets.size(); ++i) {
                    const rhi::ColorTargetState &target = desc.color_targets[i];
                    MTLRenderPipelineColorAttachmentDescriptor *attachment = descriptor.colorAttachments[i];
                    attachment.pixelFormat = to_mtl_format(target.format, depth24_supported_);
                    attachment.writeMask = to_mtl_write_mask(target.write_mask);
                    attachment.blendingEnabled = target.blend_enable;
                    if (target.blend_enable) {
                        attachment.sourceRGBBlendFactor = to_mtl_blend_factor(target.color.src_factor);
                        attachment.destinationRGBBlendFactor = to_mtl_blend_factor(target.color.dst_factor);
                        attachment.rgbBlendOperation = to_mtl_blend_op(target.color.op);
                        attachment.sourceAlphaBlendFactor = to_mtl_blend_factor(target.alpha.src_factor);
                        attachment.destinationAlphaBlendFactor = to_mtl_blend_factor(target.alpha.dst_factor);
                        attachment.alphaBlendOperation = to_mtl_blend_op(target.alpha.op);
                    }
                }
                if (desc.depth_stencil.format != rhi::Format::Undefined) {
                    const MTLPixelFormat depth_format = to_mtl_format(desc.depth_stencil.format, depth24_supported_);
                    if (format_has_depth(desc.depth_stencil.format)) {
                        descriptor.depthAttachmentPixelFormat = depth_format;
                    }
                    if (format_has_stencil(desc.depth_stencil.format)) {
                        descriptor.stencilAttachmentPixelFormat = depth_format;
                    }
                }
                NSError *error = nil;
                id<MTLRenderPipelineState> state = nil;
                if (binary_archive_ != nil) {
                    descriptor.binaryArchives = @[binary_archive_];
                    state = [device_ newRenderPipelineStateWithMeshDescriptor:descriptor options:MTLPipelineOptionFailOnBinaryArchiveMiss
                                                                   reflection:nil
                                                                        error:&error];
                }
                if (state == nil) {
                    state = [device_ newRenderPipelineStateWithMeshDescriptor:descriptor options:MTLPipelineOptionNone reflection:nil error:&error];
                    if (state != nil && binary_archive_ != nil) {
                        if (@available(macOS 14.0, *)) {
                            std::lock_guard lock{binary_archive_mutex_};
                            NSError *archive_error = nil;
                            if ([binary_archive_ addMeshRenderPipelineFunctionsWithDescriptor:descriptor error:&archive_error]) {
                                binary_archive_dirty_ = true;
                            }
                        }
                    }
                }
                if (state == nil) {
                    return std::unexpected(metal_error("creating the mesh pipeline state", describe(error)));
                }
                RenderPipelineRecord record;
                fill_render_record(record, state, desc);
                record.mesh = true;
                record.mesh_threads = MTLSizeMake(std::max<u32>(1, mesh_module->threads[0]), std::max<u32>(1, mesh_module->threads[1]),
                                                  std::max<u32>(1, mesh_module->threads[2]));
                if (task_module != nullptr) {
                    record.object_threads = MTLSizeMake(std::max<u32>(1, task_module->threads[0]), std::max<u32>(1, task_module->threads[1]),
                                                        std::max<u32>(1, task_module->threads[2]));
                }
                return render_pipelines_.insert(std::move(record));
            }
            return std::unexpected(unsupported_by_metal("Mesh shaders before macOS 13"));
        }
    }

    void MetalDevice::destroy_render_pipeline(rhi::RenderPipelineHandle handle) noexcept { render_pipelines_.erase(handle); }

    rhi::RhiExpected<rhi::ComputePipelineHandle> MetalDevice::create_compute_pipeline(const rhi::ComputePipelineDesc &desc) {
        @autoreleasepool {
            const ShaderModuleEntry *module = shader_modules_.find(desc.compute.module);
            if (module == nullptr) {
                return std::unexpected(metal_error("create_compute_pipeline", "missing compute shader module"));
            }
            id<MTLFunction> function = [module->library newFunctionWithName:ns_string(desc.compute.entry_point)];
            if (function == nil) {
                return std::unexpected(metal_error("create_compute_pipeline", std::format("no function '{}'", desc.compute.entry_point)));
            }
            NSError *error = nil;
            MTLComputePipelineDescriptor *compute_descriptor = [[MTLComputePipelineDescriptor alloc] init];
            compute_descriptor.computeFunction = function;
            if (desc.label != nullptr) {
                compute_descriptor.label = ns_string(desc.label);
            }
            id<MTLComputePipelineState> state = make_compute_state(compute_descriptor, &error);
            if (state == nil) {
                return std::unexpected(metal_error("creating the compute pipeline state", describe(error)));
            }
            ComputePipelineRecord record;
            record.state = state;
            record.layout = desc.layout;
            if (module->threads[0] != 0) {
                record.threads = MTLSizeMake(module->threads[0], module->threads[1], module->threads[2]);
            } else {
                // No size trailer (hand-written MSL): a full SIMD group is the least-wrong guess, and it is a guess.
                Foundation::log_warn("Metal: compute entry '{}' carries no threadgroup size; dispatching {} threads per group.",
                                     desc.compute.entry_point, static_cast<u32>(state.threadExecutionWidth));
                record.threads = MTLSizeMake(state.threadExecutionWidth, 1, 1);
            }
            return compute_pipelines_.insert(std::move(record));
        }
    }

    void MetalDevice::destroy_compute_pipeline(rhi::ComputePipelineHandle handle) noexcept { compute_pipelines_.erase(handle); }

    // ---- Unsupported ---------------------------------------------------------------------------------------------------------------

    rhi::RhiExpected<rhi::RayTracingPipelineHandle> MetalDevice::create_ray_tracing_pipeline(const rhi::RayTracingPipelineDesc &) {
        return std::unexpected(unsupported_by_metal("Ray-tracing pipelines"));
    }
    rhi::RhiResult MetalDevice::write_ray_tracing_shader_group_handles(rhi::RayTracingPipelineHandle, u32, u32, span<std::byte>) {
        return std::unexpected(unsupported_by_metal("Ray-tracing shader group handles"));
    }
    // ---- Acceleration structures ---------------------------------------------------------------------------------------------------
    // Metal's ray tracing is intersection queries from compute (or render) shaders against a MTLAccelerationStructure bound as a buffer
    // argument; there are no ray-tracing pipelines or shader binding tables. This is the host half of that: build sizes, creation,
    // builds, refits, copies. A top-level structure's instances are converted from the Vulkan-style instance records (device addresses of
    // bottom-level structures, a row-major 3x4 transform) into Metal's instance descriptors, which index an array of structures.

    namespace {

        [[nodiscard]] MTLAccelerationStructureUsage to_mtl_usage(rhi::AccelerationStructureBuildFlags flags) noexcept {
            MTLAccelerationStructureUsage usage = MTLAccelerationStructureUsageNone;
            if ((flags & rhi::AccelerationStructureBuildFlags::AllowUpdate) != rhi::AccelerationStructureBuildFlags::None) {
                usage |= MTLAccelerationStructureUsageRefit;
            }
            if ((flags & rhi::AccelerationStructureBuildFlags::PreferFastBuild) != rhi::AccelerationStructureBuildFlags::None) {
                usage |= MTLAccelerationStructureUsagePreferFastBuild;
            }
            return usage;
        }

    } // namespace

    rhi::RhiExpected<MTLAccelerationStructureDescriptor *> MetalDevice::make_acceleration_descriptor(const rhi::AccelerationStructureBuildDesc &desc,
                                                                                                     ConvertedInstances *instances, bool sizing) {
        if (desc.geometries.empty()) {
            return std::unexpected(metal_error("acceleration structure", "a build needs at least one geometry"));
        }
        const MTLAccelerationStructureUsage usage = to_mtl_usage(desc.flags);
        const auto range_of = [&](usize index) {
            return index < desc.ranges.size() ? desc.ranges[index] : rhi::AccelerationStructureBuildRangeInfo{};
        };

        if (desc.type == rhi::AccelerationStructureType::TopLevel) {
            const rhi::AccelerationStructureGeometryDesc &geometry = desc.geometries[0];
            if (geometry.type != rhi::AccelerationStructureGeometryType::Instances) {
                return std::unexpected(metal_error("acceleration structure", "a top-level build takes an instances geometry"));
            }
            if (geometry.instances.array_of_pointers) {
                return std::unexpected(unsupported_by_metal("Acceleration structure instances given as an array of pointers"));
            }
            const u32 count = range_of(0).primitive_count;
            const BufferEntry *source = buffers_.find(geometry.instances.buffer);
            ConvertedInstances local;
            ConvertedInstances &out = instances != nullptr ? *instances : local;
            out.count = count;
            if (source != nullptr && !source->host_visible) {
                return std::unexpected(metal_error("acceleration structure", "the instance buffer must be host-visible (the instances are converted on the CPU)"));
            }
            if (source != nullptr && count != 0) {
                out.buffer = [device_ newBufferWithLength:count * sizeof(MTLAccelerationStructureUserIDInstanceDescriptor) options:MTLResourceStorageModeShared];
                out.lease = track_transient_buffer(out.buffer, "acceleration structure instances");
                auto *target = static_cast<MTLAccelerationStructureUserIDInstanceDescriptor *>([out.buffer contents]);
                const auto *records = reinterpret_cast<const rhi::AccelerationStructureInstance *>(
                    static_cast<const std::byte *>([source->buffer contents]) + geometry.instances.offset + range_of(0).primitive_offset);
                for (u32 i = 0; i < count; ++i) {
                    const rhi::AccelerationStructureInstance &record = records[i];
                    const AccelerationStructureEntry *blas =
                        acceleration_structures_.find(rhi::AccelerationStructureHandle{record.acceleration_structure_device_address});
                    u32 index = 0;
                    if (blas != nullptr) {
                        const auto found = std::ranges::find(out.structures, blas->structure);
                        index = static_cast<u32>(found - out.structures.begin());
                        if (found == out.structures.end()) {
                            out.structures.push_back(blas->structure);
                        }
                    } else if (!sizing) {
                        return std::unexpected(metal_error("acceleration structure", std::format("instance {} names no bottom-level structure", i)));
                    }
                    MTLAccelerationStructureUserIDInstanceDescriptor &instance = target[i];
                    // Vulkan's transform is three row-major rows of four; Metal's is four columns of three.
                    for (u32 column = 0; column < 4; ++column) {
                        instance.transformationMatrix.columns[column] =
                            MTLPackedFloat3Make(record.transform[0 * 4 + column], record.transform[1 * 4 + column], record.transform[2 * 4 + column]);
                    }
                    instance.mask = record.custom_index_and_mask >> 24;
                    instance.userID = record.custom_index_and_mask & 0xffffffu;
                    instance.intersectionFunctionTableOffset = record.shader_binding_table_offset_and_flags & 0xffffffu;
                    instance.accelerationStructureIndex = index;
                    const u32 flags = record.shader_binding_table_offset_and_flags >> 24;
                    MTLAccelerationStructureInstanceOptions options = MTLAccelerationStructureInstanceOptionNone;
                    if ((flags & 1u) != 0) options |= MTLAccelerationStructureInstanceOptionDisableTriangleCulling;   // TRIANGLE_FACING_CULL_DISABLE
                    if ((flags & 2u) != 0) options |= MTLAccelerationStructureInstanceOptionTriangleFrontFacingWindingCounterClockwise; // FLIP_FACING
                    if ((flags & 4u) != 0) options |= MTLAccelerationStructureInstanceOptionOpaque;                    // FORCE_OPAQUE
                    if ((flags & 8u) != 0) options |= MTLAccelerationStructureInstanceOptionNonOpaque;                 // FORCE_NO_OPAQUE
                    instance.options = options;
                }
            } else if (!sizing) {
                return std::unexpected(metal_error("acceleration structure", "the instance buffer is missing"));
            }
            if (out.structures.empty()) {
                // A size query ahead of any instance data: any structure will do for the count-driven size, and an empty list is rejected.
                bool found_any = false;
                acceleration_structures_.for_each([&](AccelerationStructureEntry &entry) {
                    if (!found_any && entry.type == rhi::AccelerationStructureType::BottomLevel) {
                        out.structures.push_back(entry.structure);
                        found_any = true;
                    }
                });
                if (!found_any) {
                    return std::unexpected(metal_error("acceleration structure", "no bottom-level structure exists to size a top-level structure against"));
                }
            }
            MTLInstanceAccelerationStructureDescriptor *tlas = [MTLInstanceAccelerationStructureDescriptor descriptor];
            tlas.usage = usage;
            tlas.instanceCount = std::max<u32>(count, 1);
            tlas.instanceDescriptorType = MTLAccelerationStructureInstanceDescriptorTypeUserID;
            tlas.instanceDescriptorStride = sizeof(MTLAccelerationStructureUserIDInstanceDescriptor);
            tlas.instanceDescriptorBuffer = out.buffer;
            NSMutableArray<id<MTLAccelerationStructure>> *array = [NSMutableArray array];
            for (id<MTLAccelerationStructure> structure : out.structures) {
                [array addObject:structure];
            }
            tlas.instancedAccelerationStructures = array;
            return tlas;
        }

        MTLPrimitiveAccelerationStructureDescriptor *blas = [MTLPrimitiveAccelerationStructureDescriptor descriptor];
        blas.usage = usage;
        NSMutableArray<MTLAccelerationStructureGeometryDescriptor *> *geometries = [NSMutableArray array];
        for (usize i = 0; i < desc.geometries.size(); ++i) {
            const rhi::AccelerationStructureGeometryDesc &geometry = desc.geometries[i];
            const rhi::AccelerationStructureBuildRangeInfo range = range_of(i);
            const bool opaque = (geometry.flags & rhi::AccelerationStructureGeometryFlags::Opaque) != rhi::AccelerationStructureGeometryFlags::None;
            if (geometry.type == rhi::AccelerationStructureGeometryType::Triangles) {
                const rhi::AccelerationStructureTrianglesDesc &triangles = geometry.triangles;
                const BufferEntry *vertices = buffers_.find(triangles.vertex_buffer);
                if (vertices == nullptr) {
                    return std::unexpected(metal_error("acceleration structure", "triangle geometry has no vertex buffer"));
                }
                if (triangles.transform_buffer.value != 0) {
                    // Vulkan's transform is a row-major 3x4; Metal's a column-major 4x3, so the buffer cannot be shared as is.
                    return std::unexpected(unsupported_by_metal("Per-geometry acceleration structure transforms (apply the transform to the vertices)"));
                }
                MTLAccelerationStructureTriangleGeometryDescriptor *triangle_geometry = [MTLAccelerationStructureTriangleGeometryDescriptor descriptor];
                triangle_geometry.vertexBuffer = vertices->buffer;
                triangle_geometry.vertexStride = triangles.vertex_stride != 0 ? triangles.vertex_stride : 12;
                if (@available(macOS 13.0, *)) {
                    triangle_geometry.vertexFormat = static_cast<MTLAttributeFormat>(to_mtl_vertex_format(triangles.vertex_format));
                }
                if (const BufferEntry *indices = buffers_.find(triangles.index_buffer); indices != nullptr) {
                    triangle_geometry.vertexBufferOffset = triangles.vertex_offset + static_cast<u64>(range.first_vertex) * triangle_geometry.vertexStride;
                    triangle_geometry.indexBuffer = indices->buffer;
                    triangle_geometry.indexType = triangles.index_format == rhi::IndexFormat::Uint16 ? MTLIndexTypeUInt16 : MTLIndexTypeUInt32;
                    triangle_geometry.indexBufferOffset = triangles.index_offset + range.primitive_offset;
                } else {
                    triangle_geometry.vertexBufferOffset = triangles.vertex_offset + range.primitive_offset +
                                                           static_cast<u64>(range.first_vertex) * triangle_geometry.vertexStride;
                }
                triangle_geometry.triangleCount = range.primitive_count;
                triangle_geometry.opaque = opaque;
                [geometries addObject:triangle_geometry];
            } else if (geometry.type == rhi::AccelerationStructureGeometryType::Aabbs) {
                const BufferEntry *boxes = buffers_.find(geometry.aabbs.buffer);
                if (boxes == nullptr) {
                    return std::unexpected(metal_error("acceleration structure", "bounding-box geometry has no buffer"));
                }
                MTLAccelerationStructureBoundingBoxGeometryDescriptor *box_geometry = [MTLAccelerationStructureBoundingBoxGeometryDescriptor descriptor];
                box_geometry.boundingBoxBuffer = boxes->buffer;
                box_geometry.boundingBoxBufferOffset = geometry.aabbs.offset + range.primitive_offset;
                box_geometry.boundingBoxStride = geometry.aabbs.stride != 0 ? geometry.aabbs.stride : 24;
                box_geometry.boundingBoxCount = range.primitive_count;
                box_geometry.opaque = opaque;
                [geometries addObject:box_geometry];
            } else {
                return std::unexpected(metal_error("acceleration structure", "a bottom-level build takes triangles or bounding boxes"));
            }
        }
        blas.geometryDescriptors = geometries;
        return blas;
    }

    rhi::RhiExpected<rhi::AccelerationStructureBuildSizes> MetalDevice::acceleration_structure_build_sizes(
        const rhi::AccelerationStructureBuildDesc &desc) const {
        @autoreleasepool {
            auto descriptor = const_cast<MetalDevice *>(this)->make_acceleration_descriptor(desc, nullptr, true);
            if (!descriptor) {
                return std::unexpected(descriptor.error());
            }
            const MTLAccelerationStructureSizes sizes = [device_ accelerationStructureSizesWithDescriptor:*descriptor];
            return rhi::AccelerationStructureBuildSizes{
                .acceleration_structure_size = sizes.accelerationStructureSize,
                .build_scratch_size = sizes.buildScratchBufferSize,
                .update_scratch_size = sizes.refitScratchBufferSize,
            };
        }
    }

    rhi::RhiExpected<rhi::AccelerationStructureHandle> MetalDevice::create_acceleration_structure(const rhi::AccelerationStructureDesc &desc) {
        @autoreleasepool {
            if (![device_ supportsRaytracing]) {
                return std::unexpected(unsupported_by_metal("Acceleration structures on this device"));
            }
            id<MTLAccelerationStructure> structure = [device_ newAccelerationStructureWithSize:desc.size];
            if (structure == nil) {
                return std::unexpected(metal_error("create_acceleration_structure", "the device could not allocate the structure"));
            }
            if (desc.label != nullptr) {
                structure.label = ns_string(desc.label);
            }
            return acceleration_structures_.insert(AccelerationStructureEntry{
                .structure = structure,
                .type = desc.type,
                .lease = allocation_tracker_.track(RHI::AllocationKind::AccelerationStructure, [structure size], true,
                                                   desc.label != nullptr ? std::string(desc.label) : std::string())});
        }
    }

    rhi::RhiExpected<u64> MetalDevice::acceleration_structure_device_address(rhi::AccelerationStructureHandle handle) const {
        // Metal exposes no address for a structure (instances name them by index); the handle's own value stands in as the address a
        // top-level build's instance records carry, and make_acceleration_descriptor maps it back.
        if (acceleration_structures_.find(handle) == nullptr) {
            return std::unexpected(metal_error("acceleration_structure_device_address", "unknown acceleration structure"));
        }
        return handle.value;
    }

    rhi::RhiExpected<rhi::OpacityMicromapBuildSizes> MetalDevice::opacity_micromap_build_sizes(const rhi::OpacityMicromapDesc &) const {
        return std::unexpected(unsupported_by_metal("Opacity micromaps"));
    }
    rhi::RhiExpected<rhi::OpacityMicromapHandle> MetalDevice::create_opacity_micromap(const rhi::OpacityMicromapDesc &, u64) {
        return std::unexpected(unsupported_by_metal("Opacity micromaps"));
    }
    // create_render_bundle_encoder lives in MetalCommandEncoder.mm, next to the pass encoder whose calls it records.

    rhi::RhiExpected<rhi::QuerySetHandle> MetalDevice::create_query_set(const rhi::QuerySetDesc &desc) {
        @autoreleasepool {
            QuerySetRecord record;
            record.type = desc.type;
            record.count = desc.count;
            switch (desc.type) {
                case rhi::QueryType::Occlusion: {
                    // First fit from the shared visibility buffer.
                    for (auto it = visibility_free_.begin(); it != visibility_free_.end(); ++it) {
                        if (it->second >= desc.count) {
                            record.pool_first = it->first;
                            it->first += desc.count;
                            it->second -= desc.count;
                            if (it->second == 0) {
                                visibility_free_.erase(it);
                            }
                            return query_sets_.insert(std::move(record));
                        }
                    }
                    return std::unexpected(metal_error("create_query_set", "the occlusion query pool is exhausted"));
                }
                case rhi::QueryType::Timestamp: {
                    if (timestamp_counter_set_ == nil || (!counter_stage_sampling_ && !counter_blit_sampling_)) {
                        return std::unexpected(unsupported_by_metal("Timestamp queries on this device (no counter sampling)"));
                    }
                    MTLCounterSampleBufferDescriptor *descriptor = [[MTLCounterSampleBufferDescriptor alloc] init];
                    descriptor.counterSet = timestamp_counter_set_;
                    descriptor.storageMode = MTLStorageModeShared;
                    descriptor.sampleCount = desc.count;
                    if (desc.label != nullptr) {
                        descriptor.label = ns_string(desc.label);
                    }
                    NSError *error = nil;
                    record.samples = [device_ newCounterSampleBufferWithDescriptor:descriptor error:&error];
                    if (record.samples == nil) {
                        return std::unexpected(metal_error("create_query_set", error != nil ? [[error localizedDescription] UTF8String] : "counter sample buffer"));
                    }
                    // Metal does not say how big a counter sample buffer is; a timestamp sample is 8 bytes.
                    record.lease = allocation_tracker_.track(RHI::AllocationKind::Other, static_cast<u64>(desc.count) * 8, false, "timestamp samples");
                    return query_sets_.insert(std::move(record));
                }
                case rhi::QueryType::PipelineStatistics:
                    return std::unexpected(unsupported_by_metal("Pipeline statistics queries"));
            }
            return std::unexpected(metal_error("create_query_set", "unknown query type"));
        }
    }

    void MetalDevice::destroy_query_set(rhi::QuerySetHandle handle) noexcept {
        if (QuerySetRecord *record = query_sets_.find(handle); record != nullptr && record->type == rhi::QueryType::Occlusion) {
            visibility_free_.push_back({record->pool_first, record->count});
        }
        query_sets_.erase(handle);
    }

    rhi::RhiResult MetalDevice::get_query_set_results(rhi::QuerySetHandle handle, u32 first, u32 count, span<std::byte> dst, u64 stride,
                                                      rhi::QueryResultFlags flags) {
        @autoreleasepool {
            QuerySetRecord *record = query_sets_.find(handle);
            if (record == nullptr) {
                return std::unexpected(metal_error("get_query_set_results", "unknown query set"));
            }
            if (first + count > record->count) {
                return std::unexpected(metal_error("get_query_set_results", "range past the end of the query set"));
            }
            const bool wide = (flags & rhi::QueryResultFlags::Result64Bit) != rhi::QueryResultFlags::None;
            const bool with_availability = (flags & rhi::QueryResultFlags::WithAvailability) != rhi::QueryResultFlags::None;
            const u64 word = wide ? 8 : 4;
            const u64 step = stride != 0 ? stride : word * (with_availability ? 2 : 1);
            if (count != 0 && dst.size() < step * (count - 1) + word * (with_availability ? 2 : 1)) {
                return std::unexpected(metal_error("get_query_set_results", "destination too small"));
            }

            vector<u64> values(count, 0);
            vector<bool> available(count, true);
            if (record->type == rhi::QueryType::Occlusion) {
                const u64 *pool = static_cast<const u64 *>([visibility_pool_ contents]);
                for (u32 i = 0; i < count; ++i) {
                    values[i] = pool[record->pool_first + first + i];
                }
            } else {
                NSData *data = [record->samples resolveCounterRange:NSMakeRange(first, count)];
                if (data == nil || [data length] < count * sizeof(MTLCounterResultTimestamp)) {
                    return std::unexpected(metal_error("get_query_set_results", "the counter samples are not resolved yet"));
                }
                const auto *samples = static_cast<const MTLCounterResultTimestamp *>([data bytes]);
                // Counter results are GPU ticks: convert to nanoseconds with the tick length measured since the device was created.
                MTLTimestamp cpu = 0;
                MTLTimestamp gpu = 0;
                [device_ sampleTimestamps:&cpu gpuTimestamp:&gpu];
                const f64 ticks = gpu > calibration_gpu_ ? static_cast<f64>(cpu - calibration_cpu_) / static_cast<f64>(gpu - calibration_gpu_) : 1.0;
                for (u32 i = 0; i < count; ++i) {
                    const u64 raw = samples[i].timestamp;
                    available[i] = raw != MTLCounterErrorValue;
                    values[i] = available[i] ? static_cast<u64>(static_cast<f64>(raw) * ticks) : 0;
                }
            }
            for (u32 i = 0; i < count; ++i) {
                std::byte *out = dst.data() + step * i;
                if (wide) {
                    std::memcpy(out, &values[i], 8);
                } else {
                    const u32 narrow = static_cast<u32>(values[i]);
                    std::memcpy(out, &narrow, 4);
                }
                if (with_availability) {
                    const u64 flag = available[i] ? 1 : 0;
                    std::memcpy(out + word, &flag, static_cast<usize>(word));
                }
            }
            return {};
        }
    }

    void MetalDevice::reset_query_set(rhi::QuerySetHandle handle, u32 first, u32 count) noexcept {
        // Occlusion results are rewritten by the next query; timestamp slots are rewritten when sampled. A host reset clears the stale value.
        if (QuerySetRecord *record = query_sets_.find(handle); record != nullptr && record->type == rhi::QueryType::Occlusion) {
            u64 *pool = static_cast<u64 *>([visibility_pool_ contents]);
            for (u32 i = 0; i < count && first + i < record->count; ++i) {
                pool[record->pool_first + first + i] = 0;
            }
        }
    }

    // ---- Command buffers and submission --------------------------------------------------------------------------------------------

    rhi::RhiExpected<unique_ptr<rhi::CommandEncoder>> MetalDevice::create_command_encoder(const rhi::CommandEncoderDesc &desc) {
        return unique_ptr<rhi::CommandEncoder>{std::make_unique<MetalCommandEncoder>(*this, desc)};
    }

    rhi::CommandBufferHandle MetalDevice::store_command_buffer(id<MTLCommandBuffer> command_buffer) {
        return command_buffers_.insert(CommandBufferRecord{.command_buffer = command_buffer});
    }

    void MetalDevice::destroy_command_buffer(rhi::CommandBufferHandle handle) noexcept { command_buffers_.erase(handle); }

    rhi::RhiResult MetalDevice::submit(const rhi::SubmitDesc &desc) {
        @autoreleasepool {
            vector<CommandBufferRecord *> records;
            records.reserve(desc.command_buffers.size());
            for (const rhi::CommandBufferHandle handle : desc.command_buffers) {
                CommandBufferRecord *record = command_buffers_.find(handle);
                if (record == nullptr) {
                    return std::unexpected(metal_error("submit", "unknown command buffer"));
                }
                if (record->committed) {
                    return std::unexpected(unsupported_by_metal("Resubmitting a command buffer (MultiSubmit)"));
                }
                records.push_back(record);
            }

            // Waits, signals, presents and the fence ride on the first/last command buffer; an otherwise empty submit gets its own.
            id<MTLCommandBuffer> carrier = nil;
            if (records.empty()) {
                carrier = [queue_ commandBuffer];
            }
            id<MTLCommandBuffer> last = carrier != nil ? carrier : records.back()->command_buffer;

            // A wait encoded onto the first recorded buffer would land after its commands (the encoders are already closed, and Metal only
            // allows encodeWaitForEvent between encoders), so waits go in their own buffer committed ahead of the work: a queue runs its
            // buffers in commit order.
            id<MTLCommandBuffer> waiter = nil;
            for (const rhi::QueueSemaphoreWait &wait : desc.waits) {
                const SemaphoreRecord *semaphore = semaphores_.find(wait.semaphore);
                if (semaphore == nullptr) {
                    return std::unexpected(metal_error("submit", "unknown wait semaphore"));
                }
                if (waiter == nil) {
                    waiter = [queue_ commandBuffer];
                }
                [waiter encodeWaitForEvent:semaphore->event value:wait.value];
            }
            for (const rhi::QueueSemaphoreSignal &signal : desc.signals) {
                const SemaphoreRecord *semaphore = semaphores_.find(signal.semaphore);
                if (semaphore == nullptr) {
                    return std::unexpected(metal_error("submit", "unknown signal semaphore"));
                }
                [last encodeSignalEvent:semaphore->event value:signal.value];
            }
            for (const rhi::SurfaceTexture &presented : desc.presented_textures) {
                SwapchainRecord *swapchain = swapchains_.find(presented.swapchain);
                if (swapchain == nullptr || presented.image_index >= swapchain->slots.size()) {
                    continue;
                }
                SwapchainSlot &slot = swapchain->slots[presented.image_index];
                if (slot.drawable != nil) {
                    [last presentDrawable:slot.drawable];
                    slot.presented_by_submit = true;
                }
            }
            if (desc.fence.value != 0) {
                std::shared_ptr<FenceRecord> *fence = fences_.find(desc.fence);
                if (fence == nullptr) {
                    return std::unexpected(metal_error("submit", "unknown fence"));
                }
                std::shared_ptr<FenceRecord> shared = *fence;
                [last addCompletedHandler:^(id<MTLCommandBuffer>) {
                    {
                        std::lock_guard lock{shared->mutex};
                        shared->signaled = true;
                    }
                    shared->cv.notify_all();
                }];
            }

            if (waiter != nil) {
                [waiter commit];
            }
            if (carrier != nil) {
                [carrier commit];
            }
            for (CommandBufferRecord *record : records) {
                record->committed = true;
                [record->command_buffer commit];
            }
            return {};
        }
    }

    // ---- Presentation --------------------------------------------------------------------------------------------------------------

    rhi::RhiExpected<rhi::SurfaceHandle> MetalDevice::create_surface(const rhi::SurfaceDesc &desc) {
        if (desc.system != rhi::WindowSystem::Cocoa || desc.window == nullptr) {
            return std::unexpected(rhi::RhiError{.code = rhi::RhiErrorCode::Unsupported, .message = "Metal: surfaces need a Cocoa window."});
        }
        CAMetalLayer *layer = Cocoa::attach_metal_layer(desc.window);
        layer.device = device_;
        return surfaces_.insert(SurfaceRecord{.window = desc.window, .layer = layer, .label = desc.label != nullptr ? desc.label : ""});
    }

    void MetalDevice::destroy_surface(rhi::SurfaceHandle handle) noexcept { surfaces_.erase(handle); }

    rhi::RhiExpected<rhi::SwapchainHandle> MetalDevice::create_swapchain(const rhi::SwapchainDesc &desc) {
        SurfaceRecord *surface = surfaces_.find(desc.surface);
        if (surface == nullptr) {
            return std::unexpected(metal_error("create_swapchain", "unknown surface"));
        }
        CAMetalLayer *layer = surface->layer;
        const bool hdr = desc.color_space == rhi::ColorSpace::ScrgbLinear || desc.color_space == rhi::ColorSpace::Hdr10St2084;

        // CAMetalLayer takes only a few pixel formats: BGRA8 (linear or sRGB), RGBA16Float for extended range, and RGB10A2. Anything else
        // asked for is mapped to the nearest, and the format actually used is reported in the presentation resolution.
        rhi::Format format = desc.format;
        switch (desc.format) {
            case rhi::Format::BGRA8Unorm:
            case rhi::Format::BGRA8UnormSrgb:
            case rhi::Format::RGBA16Float:
            case rhi::Format::RGB10A2Unorm: break;
            case rhi::Format::RGBA8Unorm: format = rhi::Format::BGRA8Unorm; break;
            default: format = rhi::Format::BGRA8UnormSrgb; break;
        }
        if (desc.color_space == rhi::ColorSpace::ScrgbLinear) {
            format = rhi::Format::RGBA16Float;
        } else if (desc.color_space == rhi::ColorSpace::Hdr10St2084) {
            format = rhi::Format::RGB10A2Unorm;
        }
        const MTLPixelFormat pixel_format = to_mtl_format(format);

        layer.pixelFormat = pixel_format;
        layer.drawableSize = CGSizeMake(desc.width, desc.height);
        layer.framebufferOnly = !rhi::has_any(desc.usage, rhi::TextureUsage::Storage | rhi::TextureUsage::Sampled |
                                                              rhi::TextureUsage::TransferSrc | rhi::TextureUsage::TransferDst);
        const u32 image_count = std::clamp(desc.image_count != 0 ? desc.image_count : 3u, 2u, 3u);
        layer.maximumDrawableCount = image_count;
        layer.opaque = desc.composite_alpha == rhi::CompositeAlphaMode::Opaque || desc.composite_alpha == rhi::CompositeAlphaMode::Auto;

        const std::array<rhi::PresentMode, 4> preference = rhi::present_mode_preference(desc.present_strategy);
        // Metal exposes vsync on/off only; any strategy that prefers a non-Fifo mode first maps to "off".
        const bool vsync = preference[0] == rhi::PresentMode::Fifo || preference[0] == rhi::PresentMode::FifoRelaxed ||
                           preference[0] == rhi::PresentMode::FifoLatestReady;
        layer.displaySyncEnabled = vsync;

        if (hdr) {
            layer.wantsExtendedDynamicRangeContent = YES;
            CGColorSpaceRef space = CGColorSpaceCreateWithName(desc.color_space == rhi::ColorSpace::ScrgbLinear ? kCGColorSpaceExtendedLinearSRGB
                                                                                                                  : kCGColorSpaceITUR_2100_PQ);
            layer.colorspace = space;
            CGColorSpaceRelease(space);
            if (desc.color_space == rhi::ColorSpace::Hdr10St2084) {
                if (@available(macOS 10.15, *)) {
                    // Without metadata the system clamps to the display's range instead of tone mapping; 1000 nits is a common mastering
                    // peak, and 100 the nominal SDR white the scale is relative to. update_hdr_content_light_level is not provided.
                    layer.EDRMetadata = [CAEDRMetadata HDR10MetadataWithMinLuminance:0.0f maxLuminance:1000.0f opticalOutputScale:100.0f];
                }
            }
        } else {
            layer.wantsExtendedDynamicRangeContent = NO;
        }

        SwapchainRecord record;
        record.surface = desc.surface;
        record.width = desc.width;
        record.height = desc.height;
        record.slots.resize(std::max(desc.frames_in_flight, image_count));
        record.resolution = rhi::PresentationResolution{
            .strategy = desc.present_strategy,
            .effective_mode = vsync ? rhi::PresentMode::Fifo : rhi::PresentMode::Immediate,
            .degraded = false,
            .effective_composite_alpha = layer.opaque ? rhi::CompositeAlphaMode::Opaque : rhi::CompositeAlphaMode::PostMultiplied,
            .effective_format = format,
            .effective_color_space = desc.color_space,
        };
        return swapchains_.insert(std::move(record));
    }

    void MetalDevice::destroy_swapchain(rhi::SwapchainHandle handle) noexcept {
        if (SwapchainRecord *swapchain = swapchains_.find(handle)) {
            for (SwapchainSlot &slot : swapchain->slots) {
                if (slot.view.value != 0) texture_views_.erase(slot.view);
                if (slot.texture.value != 0) textures_.erase(slot.texture);
                slot.drawable = nil;
            }
        }
        swapchains_.erase(handle);
    }

    rhi::PresentationResolution MetalDevice::presentation_resolution(rhi::SwapchainHandle handle) const noexcept {
        const SwapchainRecord *swapchain = swapchains_.find(handle);
        return swapchain != nullptr ? swapchain->resolution : rhi::PresentationResolution{};
    }

    rhi::RhiExpected<rhi::SurfaceHdrCapabilityQuery> MetalDevice::query_hdr_capabilities(rhi::SurfaceHandle handle) const {
        rhi::SurfaceHdrCapabilityQuery query{};
        const SurfaceRecord *surface = surfaces_.find(handle);
        if (surface == nullptr) {
            return std::unexpected(metal_error("query_hdr_capabilities", "unknown surface"));
        }
        const Cocoa::EdrHeadroom headroom = Cocoa::edr_headroom(surface->window);
        query.capabilities.hdr_supported = headroom.current > 1.0;
        query.capabilities.hdr_enabled_by_os = headroom.current > 1.0;
        query.capabilities.edr_headroom = static_cast<f32>(headroom.current);
        query.capabilities.max_edr_headroom = static_cast<f32>(headroom.maximum);
        return query;
    }

    rhi::RhiResult MetalDevice::update_hdr_content_light_level(rhi::SwapchainHandle, const rhi::HdrContentLightLevelUpdate &) {
        return std::unexpected(unsupported_by_metal("HDR content light level metadata"));
    }

    rhi::RhiExpected<rhi::SurfaceTexture> MetalDevice::acquire_next_texture(rhi::SwapchainHandle handle, u32 frame_slot_index) {
        @autoreleasepool {
            SwapchainRecord *swapchain = swapchains_.find(handle);
            if (swapchain == nullptr) {
                return std::unexpected(metal_error("acquire_next_texture", "unknown swapchain"));
            }
            SurfaceRecord *surface = surfaces_.find(swapchain->surface);
            if (surface == nullptr) {
                return std::unexpected(rhi::RhiError{.code = rhi::RhiErrorCode::SurfaceLost, .message = "Metal: the surface is gone."});
            }
            const u32 index = frame_slot_index % static_cast<u32>(swapchain->slots.size());
            SwapchainSlot &slot = swapchain->slots[index];
            // A drawable acquired earlier and never presented is dropped rather than leaked.
            if (slot.view.value != 0) texture_views_.erase(slot.view);
            if (slot.texture.value != 0) textures_.erase(slot.texture);
            slot = SwapchainSlot{};

            id<CAMetalDrawable> drawable = [surface->layer nextDrawable];
            if (drawable == nil) {
                return std::unexpected(rhi::RhiError{.code = rhi::RhiErrorCode::NotReady, .message = "Metal: no drawable is available."});
            }
            slot.drawable = drawable;
            slot.texture = textures_.insert(TextureEntry{.texture = drawable.texture,
                                                         .format = swapchain->resolution.effective_format,
                                                         .extent = rhi::Extent3D{swapchain->width, swapchain->height, 1},
                                                         .mip_levels = 1,
                                                         .samples = 1,
                                                         .dimension = rhi::TextureDimension::Dim2D});
            slot.view = texture_views_.insert(
                TextureViewEntry{.view = drawable.texture, .texture = slot.texture, .format = swapchain->resolution.effective_format});

            // A window resized since the swapchain was made hands out drawables of the layer's current size: report it for recreation.
            const bool stale = drawable.texture.width != swapchain->width || drawable.texture.height != swapchain->height;
            return rhi::SurfaceTexture{.swapchain = handle, .texture = slot.texture, .view = slot.view, .image_index = index, .suboptimal = stale};
        }
    }

    rhi::RhiExpected<rhi::PresentOutcome> MetalDevice::present(const rhi::PresentDesc &desc, f64 *queue_lock_wait_ms) {
        if (queue_lock_wait_ms != nullptr) {
            *queue_lock_wait_ms = 0.0;
        }
        SwapchainRecord *swapchain = swapchains_.find(desc.texture.swapchain);
        if (swapchain == nullptr || desc.texture.image_index >= swapchain->slots.size()) {
            return std::unexpected(metal_error("present", "unknown swapchain image"));
        }
        SwapchainSlot &slot = swapchain->slots[desc.texture.image_index];
        if (slot.drawable == nil) {
            return std::unexpected(metal_error("present", "the image has no drawable (not acquired, or already presented)"));
        }
        // When the submit named this texture, the command buffer already presents it (presentDrawable: orders the present after the
        // rendering). Otherwise present immediately, which is correct only if the GPU work has already been committed.
        if (!slot.presented_by_submit) {
            [slot.drawable present];
        }
        const bool suboptimal = desc.texture.suboptimal;
        if (slot.view.value != 0) texture_views_.erase(slot.view);
        if (slot.texture.value != 0) textures_.erase(slot.texture);
        slot = SwapchainSlot{};
        return suboptimal ? rhi::PresentOutcome::Suboptimal : rhi::PresentOutcome::Success;
    }

    // ---- Synchronization -----------------------------------------------------------------------------------------------------------

    rhi::RhiExpected<rhi::SemaphoreHandle> MetalDevice::create_semaphore(const rhi::SemaphoreDesc &desc) {
        id<MTLSharedEvent> event = [device_ newSharedEvent];
        if (event == nil) {
            return std::unexpected(metal_error("create_semaphore"));
        }
        event.signaledValue = desc.initial_value;
        return semaphores_.insert(SemaphoreRecord{.event = event});
    }

    void MetalDevice::destroy_semaphore(rhi::SemaphoreHandle handle) noexcept { semaphores_.erase(handle); }

    rhi::RhiExpected<u64> MetalDevice::semaphore_value(rhi::SemaphoreHandle handle) const {
        const SemaphoreRecord *semaphore = semaphores_.find(handle);
        if (semaphore == nullptr) {
            return std::unexpected(metal_error("semaphore_value", "unknown semaphore"));
        }
        return static_cast<u64>(semaphore->event.signaledValue);
    }

    rhi::RhiResult MetalDevice::wait_for_event(id<MTLSharedEvent> event, u64 value, u64 timeout_ns) const {
        const u64 timeout_ms = timeout_ns == rhi::wait_forever ? UINT64_MAX : (timeout_ns + 999'999) / 1'000'000;
        if (@available(macOS 12.0, *)) {
            if ([event waitUntilSignaledValue:value timeoutMS:timeout_ms]) {
                return {};
            }
            return std::unexpected(rhi::RhiError{.code = rhi::RhiErrorCode::NotReady, .message = "Metal: semaphore wait timed out."});
        }
        // Before macOS 12 there is no blocking wait: poll.
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms == UINT64_MAX ? INT64_MAX / 4'000'000 : timeout_ms);
        while (event.signaledValue < value) {
            if (std::chrono::steady_clock::now() >= deadline) {
                return std::unexpected(rhi::RhiError{.code = rhi::RhiErrorCode::NotReady, .message = "Metal: semaphore wait timed out."});
            }
            std::this_thread::sleep_for(std::chrono::microseconds(200));
        }
        return {};
    }

    rhi::RhiResult MetalDevice::wait_semaphore(rhi::SemaphoreHandle handle, u64 value, u64 timeout_ns) {
        const SemaphoreRecord *semaphore = semaphores_.find(handle);
        if (semaphore == nullptr) {
            return std::unexpected(metal_error("wait_semaphore", "unknown semaphore"));
        }
        return wait_for_event(semaphore->event, value, timeout_ns);
    }

    rhi::RhiResult MetalDevice::signal_semaphore(rhi::SemaphoreHandle handle, u64 value) {
        const SemaphoreRecord *semaphore = semaphores_.find(handle);
        if (semaphore == nullptr) {
            return std::unexpected(metal_error("signal_semaphore", "unknown semaphore"));
        }
        semaphore->event.signaledValue = value;
        return {};
    }

    rhi::RhiExpected<rhi::FenceHandle> MetalDevice::create_fence(const rhi::FenceDesc &desc) {
        auto fence = std::make_shared<FenceRecord>();
        fence->signaled = desc.signaled;
        return fences_.insert(std::move(fence));
    }

    void MetalDevice::destroy_fence(rhi::FenceHandle handle) noexcept { fences_.erase(handle); }

    rhi::RhiExpected<bool> MetalDevice::wait_fences(span<const rhi::FenceHandle> handles, bool wait_all, u64 timeout_ns) {
        vector<std::shared_ptr<FenceRecord>> fences;
        for (const rhi::FenceHandle handle : handles) {
            std::shared_ptr<FenceRecord> *fence = fences_.find(handle);
            if (fence == nullptr) {
                return std::unexpected(metal_error("wait_fences", "unknown fence"));
            }
            fences.push_back(*fence);
        }
        if (fences.empty()) {
            return true;
        }
        const bool forever = timeout_ns == rhi::wait_forever;
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::nanoseconds(forever ? 0 : timeout_ns);
        const auto signaled = [](FenceRecord &fence) {
            std::lock_guard lock{fence.mutex};
            return fence.signaled;
        };
        if (wait_all) {
            for (const auto &fence : fences) {
                std::unique_lock lock{fence->mutex};
                if (forever) {
                    fence->cv.wait(lock, [&] { return fence->signaled; });
                } else if (!fence->cv.wait_until(lock, deadline, [&] { return fence->signaled; })) {
                    return false;
                }
            }
            return true;
        }
        // Wait-any: poll the set; completion handlers are the only writers so contention is negligible.
        while (true) {
            for (const auto &fence : fences) {
                if (signaled(*fence)) {
                    return true;
                }
            }
            if (!forever && std::chrono::steady_clock::now() >= deadline) {
                return false;
            }
            std::this_thread::sleep_for(std::chrono::microseconds(100));
        }
    }

    rhi::RhiResult MetalDevice::reset_fences(span<const rhi::FenceHandle> handles) {
        for (const rhi::FenceHandle handle : handles) {
            std::shared_ptr<FenceRecord> *fence = fences_.find(handle);
            if (fence == nullptr) {
                return std::unexpected(metal_error("reset_fences", "unknown fence"));
            }
            std::lock_guard lock{(*fence)->mutex};
            (*fence)->signaled = false;
        }
        return {};
    }

    void MetalDevice::wait_idle() noexcept {
        @autoreleasepool {
            // The queue executes in order, so an empty buffer completes only after everything submitted before it.
            id<MTLCommandBuffer> marker = [queue_ commandBuffer];
            [marker commit];
            [marker waitUntilCompleted];
        }
    }

} // namespace SFT::Core::Metal
