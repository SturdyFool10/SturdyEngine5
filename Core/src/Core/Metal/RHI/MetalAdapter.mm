// Metal instance and adapter enumeration.
//
// EXPERIMENTAL. Written without access to Apple hardware or a macOS SDK: it has never been compiled or run. See plans/metal-backend.md.

#include <Core/Metal/RHI/MetalAdapter.hpp>

#include <Core/Metal/RHI/MetalDevice.hpp>

#include <cstdio>
#include <format>

namespace SFT::Core::Metal {

    namespace {

        [[nodiscard]] std::string vendor_from_name(const std::string &name) {
            for (const char *vendor : {"Apple", "AMD", "Radeon", "Intel", "NVIDIA"}) {
                if (name.find(vendor) != std::string::npos) {
                    return std::string{vendor} == "Radeon" ? "AMD" : vendor;
                }
            }
            return "Unknown";
        }

        [[nodiscard]] std::string metal_api_version(id<MTLDevice> device) {
            if (@available(macOS 13.0, *)) {
                if ([device supportsFamily:MTLGPUFamilyMetal3]) {
                    return "Metal 3";
                }
            }
            return "Metal 2";
        }

        class MetalAdapter final : public rhi::RhiAdapter {
          public:
            explicit MetalAdapter(id<MTLDevice> device) : device_(device) {
                info_.name = std::string{[[device_ name] UTF8String] ?: "Metal device"};
                info_.vendor = vendor_from_name(info_.name);
                info_.api_version = metal_api_version(device_);
                info_.backend = rhi::BackendType::Metal;
                // Paravirtual and software devices are only distinguishable by name: Metal has no property for them.
                const bool paravirtual = info_.name.find("Paravirtual") != std::string::npos;
                const bool software = info_.name.find("Software Renderer") != std::string::npos;
                if (software) {
                    info_.device_type = rhi::DeviceType::Software;
                } else if (paravirtual) {
                    info_.device_type = rhi::DeviceType::VirtualGpu;
                } else if ([device_ isRemovable]) {
                    // An eGPU has its own memory whatever else it reports.
                    info_.device_type = rhi::DeviceType::DiscreteGpu;
                } else if ([device_ hasUnifiedMemory]) {
                    info_.device_type = rhi::DeviceType::IntegratedGpu;
                } else if ([device_ isLowPower]) {
                    info_.device_type = rhi::DeviceType::IntegratedGpu;
                } else {
                    info_.device_type = rhi::DeviceType::DiscreteGpu;
                }
                info_.is_discrete = info_.device_type == rhi::DeviceType::DiscreteGpu;
                // The registry id is stable for a device across processes until reboot and distinguishes identical GPUs.
                info_.physical_device_id = std::format("metal-{:016x}", static_cast<u64>([device_ registryID]));

                limits_.max_texture_dimension_2d = 16384;
                limits_.max_texture_array_layers = 2047; // Metal: arrayLength must be less than 2048
                limits_.max_bind_groups = 8;
                limits_.max_push_constants_size = max_inline_bytes;
                limits_.max_vertex_buffers = 16; // slots 0..15 map to argument-table indices 30..15 (see MetalConvert.hpp)
                limits_.max_vertex_attributes = 31;
                limits_.max_color_attachments = 8;
                u32 sample_counts = 1;
                u32 max_samples = 1;
                for (const u32 samples : {2u, 4u, 8u}) {
                    if ([device_ supportsTextureSampleCount:samples]) {
                        sample_counts |= samples;
                        max_samples = samples;
                    }
                }
                limits_.max_framebuffer_sample_count = max_samples;
                limits_.framebuffer_sample_counts = sample_counts;
                limits_.supports_minimum_depth_resolve = true;
                limits_.supports_bc_texture_compression = [device_ supportsBCTextureCompression]; // macOS 11+; Apple silicon Macs report YES
                const MTLSize threads = [device_ maxThreadsPerThreadgroup];
                limits_.max_compute_workgroup_size_x = static_cast<u32>(threads.width);
                limits_.max_compute_workgroup_size_y = static_cast<u32>(threads.height);
                limits_.max_compute_workgroup_size_z = static_cast<u32>(threads.depth);
                limits_.min_uniform_buffer_offset_alignment = 256;
                limits_.min_storage_buffer_offset_alignment = 16;
                // Counter results are converted to nanoseconds by the device when read back, so the period is 1.
                bool has_timestamps = false;
                for (id<MTLCounterSet> set in [device_ counterSets]) {
                    if ([set.name isEqualToString:MTLCommonCounterSetTimestamp]) {
                        has_timestamps = [device_ supportsCounterSampling:MTLCounterSamplingPointAtStageBoundary] ||
                                         [device_ supportsCounterSampling:MTLCounterSamplingPointAtBlitBoundary];
                    }
                }
                limits_.timestamp_period_ns = has_timestamps ? 1.0f : 0.0f;
                limits_.timestamp_valid_bits = has_timestamps ? 64 : 0;
                limits_.max_sampler_anisotropy = 16.0f;

                features_.set(rhi::Feature::TimelineSynchronization);
                if ([device_ supportsBCTextureCompression]) {
                    features_.set(rhi::Feature::TextureCompressionBC);
                }
                features_.set(rhi::Feature::DrawIndirectFirstInstance);
                features_.set(rhi::Feature::DualSourceBlending);
                features_.set(rhi::Feature::DepthClamp);
                features_.set(rhi::Feature::DepthBiasClamp);
                features_.set(rhi::Feature::WireframeFill);
                features_.set(rhi::Feature::IndependentBlend);
                features_.set(rhi::Feature::ImageCubeArray);
                features_.set(rhi::Feature::AnisotropicFiltering);
                features_.set(rhi::Feature::FragmentStoresAndAtomics);
                features_.set(rhi::Feature::VertexPipelineStoresAndAtomics);
                features_.set(rhi::Feature::StorageImageReadWithoutFormat);
                features_.set(rhi::Feature::StorageImageWriteWithoutFormat);
                if (@available(macOS 13.0, *)) {
                    features_.set(rhi::Feature::BufferDeviceAddress);
                }
                // SIMD-group operations: Apple silicon and every Mac GPU family 2 device.
                if ([device_ supportsFamily:MTLGPUFamilyApple4] || [device_ supportsFamily:MTLGPUFamilyMac2]) {
                    features_.set(rhi::Feature::SubgroupOperations);
                    properties_.subgroup.min_subgroup_size = 32;
                    properties_.subgroup.max_subgroup_size = 32;
                }
                // Everything below is something this backend implements end to end, not merely something the hardware could do.
                features_.set(rhi::Feature::DynamicRendering);          // passes are begun with their attachments; there are no render-pass objects
                features_.set(rhi::Feature::Synchronization2);          // barriers are implicit between Metal encoders; barrier() is accepted
                features_.set(rhi::Feature::OcclusionQueries);
                features_.set(rhi::Feature::PreciseOcclusionQueries);   // MTLVisibilityResultModeCounting
                features_.set(rhi::Feature::RenderBundles);             // recorded and replayed (see RenderBundleRecord)
                features_.set(rhi::Feature::MultiDrawIndirect);         // one indirect draw per entry; Metal has no multi-draw
                features_.set(rhi::Feature::FullDrawIndexUint32);
                features_.set(rhi::Feature::ShaderDrawParameters);
                features_.set(rhi::Feature::ShaderFloat16);
                features_.set(rhi::Feature::ShaderInt16);
                features_.set(rhi::Feature::ShaderClipDistance);
                features_.set(rhi::Feature::ShaderViewportIndexLayer);  // [[render_target_array_index]] / [[viewport_array_index]]
                features_.set(rhi::Feature::DepthStencilResolve);
                features_.set(rhi::Feature::SamplerMirrorClampToEdge);
                features_.set(rhi::Feature::HdrOutput);
                features_.set(rhi::Feature::HdrMetadata);
                features_.set(rhi::Feature::SwapchainColorspace);
                if (has_timestamps) {
                    features_.set(rhi::Feature::TimestampQueries);
                }
                if ([device_ supportsVertexAmplificationCount:2]) {
                    features_.set(rhi::Feature::Multiview);
                }
                if (@available(macOS 13.0, *)) {
                    // Mesh shaders need Apple7+ (every M-series) or Mac2 with Metal 3; the stages are dispatched in threadgroups.
                    if ([device_ supportsFamily:MTLGPUFamilyMetal3] &&
                        ([device_ supportsFamily:MTLGPUFamilyApple7] || [device_ supportsFamily:MTLGPUFamilyMac2])) {
                        features_.set(rhi::Feature::MeshShader);
                        features_.set(rhi::Feature::TaskShader);
                    }
                }
                if ([device_ supportsRaytracing]) {
                    // Intersection queries from compute shaders against MTLAccelerationStructure; no ray-tracing pipelines.
                    features_.set(rhi::Feature::AccelerationStructures);
                    features_.set(rhi::Feature::RayQuery);
                }
                if ([device_ supportsShaderBarycentricCoordinates]) {
                    features_.set(rhi::Feature::FragmentShaderBarycentric);
                }
                if ([device_ supportsFamily:MTLGPUFamilyApple1]) {
                    features_.set(rhi::Feature::FramebufferFetch); // programmable blending: [[color(n)]] inputs
                }
                if ([device_ supportsFamily:MTLGPUFamilyApple7] || [device_ supportsFamily:MTLGPUFamilyMac2]) {
                    features_.set(rhi::Feature::ShaderInt64);
                }
                queue_infos_.push_back(rhi::QueueInfo{
                    .queue = rhi::QueueClass::Graphics,
                    .capabilities = rhi::QueueCapability::Graphics | rhi::QueueCapability::Compute | rhi::QueueCapability::Transfer,
                    .lane_count = 1,
                });
            }

            [[nodiscard]] const rhi::AdapterInfo &info() const noexcept override { return info_; }
            [[nodiscard]] const rhi::FeatureSet &supported_features() const noexcept override { return features_; }
            [[nodiscard]] const rhi::FeatureProperties &feature_properties() const noexcept override { return properties_; }
            [[nodiscard]] span<const rhi::ExtensionId> supported_extensions() const noexcept override { return {}; }
            [[nodiscard]] span<const rhi::QueueInfo> queue_infos() const noexcept override { return queue_infos_; }
            [[nodiscard]] const rhi::DeviceLimits &limits() const noexcept override { return limits_; }

            [[nodiscard]] rhi::RhiExpected<unique_ptr<rhi::RhiDevice>> create_device(const rhi::DeviceRequest &request) override {
                // A feature the caller marked required but this adapter lacks is an error rather than a silently missing capability.
                if (!features_.contains_all(request.required_features)) {
                    return std::unexpected(rhi::rhi_error(rhi::RhiErrorCode::Unsupported,
                                                          "create_device: this Metal adapter cannot provide every required feature."));
                }
                return unique_ptr<rhi::RhiDevice>{std::make_unique<MetalDevice>(device_, info_, limits_, features_, properties_)};
            }

          private:
            id<MTLDevice> device_ = nil;
            rhi::AdapterInfo info_{};
            rhi::DeviceLimits limits_{};
            rhi::FeatureSet features_{};
            rhi::FeatureProperties properties_{};
            std::vector<rhi::QueueInfo> queue_infos_{};
        };

        class MetalInstance final : public rhi::RhiInstance {
          public:
            [[nodiscard]] rhi::BackendType backend_type() const noexcept override { return rhi::BackendType::Metal; }

            [[nodiscard]] rhi::RhiExpected<std::vector<unique_ptr<rhi::RhiAdapter>>> enumerate_adapters() override {
                @autoreleasepool {
                    std::vector<unique_ptr<rhi::RhiAdapter>> adapters;
                    NSArray<id<MTLDevice>> *devices = MTLCopyAllDevices();
                    for (id<MTLDevice> device in devices) {
                        adapters.push_back(std::make_unique<MetalAdapter>(device));
                    }
                    if (adapters.empty()) {
                        if (id<MTLDevice> fallback = MTLCreateSystemDefaultDevice()) {
                            adapters.push_back(std::make_unique<MetalAdapter>(fallback));
                        }
                    }
                    return adapters;
                }
            }
        };

        rhi::RhiExpected<unique_ptr<rhi::RhiInstance>> create_metal_instance(const rhi::InstanceDesc &) {
            return unique_ptr<rhi::RhiInstance>{std::make_unique<MetalInstance>()};
        }

    } // namespace

    rhi::BackendRegistration metal_backend_registration() noexcept {
        return {.backend = rhi::BackendType::Metal, .name = "Metal", .create_instance = create_metal_instance};
    }

} // namespace SFT::Core::Metal
