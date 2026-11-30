#include <Foundation/Foundation.hpp>

#include <Renderer/ShaderTarget.hpp>

#include <algorithm>
#include <array>
#include <charconv>
#include <cstddef>
#include <expected>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include <Core/Core.hpp>
#include <RHI/RHI.hpp>
#include <Renderer/ReflectionBinding.hpp>
#include <Renderer/RendererModule.hpp>

#include <tracy/Tracy.hpp>

using std::array;
using std::span;
using std::string;
using std::unexpected;
using std::vector;

namespace SFT::Renderer {
    namespace {
        /// Creates an error result describing the supplied custom effect failure.
        ///
        /// @param message Text consumed by the operation.
        ///
        /// @return Returns the value produced by the operation.
        /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
        [[nodiscard]] Core::GraphicsBackendError custom_effect_error(string message) {
            return Core::GraphicsBackendError{Core::GraphicsBackendErrorCode::OperationFailed, std::move(message)};
        }
    } // namespace

    /// Finds or creates the custom post process required by the operation.
    ///
    /// @param effect `effect` value used by the operation.
    /// @param color_format Format used for the resource, render target, or conversion.
    ///
    /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
    /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
    Core::RendererResult Renderer::ensure_custom_post_process(const CustomPostProcessEffect &effect,
                                                               RHI::Format color_format) {
        ZoneScopedN("Renderer::ensure_custom_post_process");
        if (effect.shader_path.empty() || effect.module_name.empty() || effect.fragment_entry_point.empty()) {
            return unexpected(custom_effect_error("Custom post-process requires shader_path, module_name, and fragment_entry_point."));
        }
        auto resources = custom_post_process_resources_.lock();
        for (const CustomPostProcessResources &resource : *resources) {
            if (resource.shader_path == effect.shader_path && resource.module_name == effect.module_name &&
                resource.fragment_entry_point == effect.fragment_entry_point && resource.color_format == color_format &&
                resource.blend == effect.blend && resource.sampler_desc == effect.sampler) {
                if (effect.push_constants.size() != resource.push_constant_size) {
                    return unexpected(custom_effect_error(
                        "Custom post-process push-constant payload size does not match the shader's reflected range."));
                }
                if (effect.extra_input_count != resource.extra_bindings.size()) {
                    return unexpected(custom_effect_error(
                        "Custom post-process extra input count does not match the shader's extraTexture declarations."));
                }
                if (effect.storage_data.empty() == resource.has_storage) {
                    return unexpected(custom_effect_error(
                        resource.has_storage ? "Custom post-process shader declares effectData but the effect supplied no storage_data."
                                             : "Custom post-process supplied storage_data but its shader declares no effectData."));
                }
                if (effect.storage_data.size() % 16 != 0) {
                    return unexpected(custom_effect_error("Custom post-process storage_data must be a multiple of 16 bytes."));
                }
                return {};
            }
        }

        RHI::RhiDevice *device = rhi_device();
        if (device == nullptr) return unexpected(custom_effect_error("Cannot build custom post-process without an RHI device."));

        CustomPostProcessResources resource{
            .shader_path = effect.shader_path,
            .module_name = effect.module_name,
            .fragment_entry_point = effect.fragment_entry_point,
            .color_format = color_format,
            .blend = effect.blend,
            .sampler_desc = effect.sampler,
        };
        auto cleanup = [&]() noexcept {
            if (resource.pipeline) device->destroy_render_pipeline(resource.pipeline);
            if (resource.sampler) device->destroy_sampler(resource.sampler);
            if (resource.pipeline_layout) device->destroy_pipeline_layout(resource.pipeline_layout);
            if (resource.bind_group_layout) device->destroy_bind_group_layout(resource.bind_group_layout);
            if (resource.fragment_module) device->destroy_shader_module(resource.fragment_module);
            if (resource.vertex_module) device->destroy_shader_module(resource.vertex_module);
        };

        const auto shader_target = shader_target_for_device(*device);
        if (!shader_target) return unexpected(shader_target.error());

        const slang::ShaderCompileOptions options{
            .targets = shader_compile_targets_for_device(device),
            .entry_points = {
                slang::ShaderEntryPointRequest{.name = "vertexMain", .stage = slang::ShaderStage::Vertex},
                slang::ShaderEntryPointRequest{.name = effect.fragment_entry_point, .stage = slang::ShaderStage::Fragment},
            },
        };
        slang::ShaderVariantCache shader_cache{
            slang::ShaderSource::from_file(effect.shader_path, effect.module_name),
            options,
            slang::ShaderCompiler{},
            recovery_create_info_.enable_shader_disk_cache};
        auto shader = shader_cache.get_or_compile_base();
        if (!shader) return unexpected(custom_effect_error("compile custom post-process failed: " + shader.error().message + "\n" + shader.error().diagnostics));
        resource.shader = *shader;

        auto create_module = [&](string_view entry, const char *label) -> Core::RendererExpected<RHI::ShaderModuleHandle> {
            auto code = resource.shader.entry_point_code(entry, shader_target->slang_target.format);
            if (!code) return unexpected(custom_effect_error("generate custom post-process bytecode failed: " + code.error().message));
            auto module = device->create_shader_module(RHI::ShaderModuleDesc{
                .language = shader_target->module_language,
                .code = span<const std::byte>{code->bytes.data(), code->bytes.size()},
                .label = label,
            });
            if (!module) return unexpected(graphics_error_from_rhi(module.error(), label));
            return *module;
        };
        auto vertex = create_module("vertexMain", "custom post-process vertex module");
        if (!vertex) return unexpected(vertex.error());
        resource.vertex_module = *vertex;
        auto fragment = create_module(effect.fragment_entry_point, "custom post-process fragment module");
        if (!fragment) { cleanup(); return unexpected(fragment.error()); }
        resource.fragment_module = *fragment;

        const slang::ShaderReflection &reflection = resource.shader.reflection();
        const vector<GeneratedBindGroupLayout> generated = generate_bind_group_layouts(reflection, reflected_stage_mask(reflection));
        // On targets without push constants (WGSL) the push-constant block is compiled as a uniform
        // buffer in the reserved set; it is carried by the backend's emulation, not a user resource.
        vector<ReflectedResource> reflected_resources = collect_resource_bindings(reflection);
        std::erase_if(reflected_resources, [](const ReflectedResource &binding) {
            return binding.set == emulated_push_constant_set;
        });
        const bool shader_has_storage = std::ranges::any_of(reflected_resources, [](const ReflectedResource &binding) {
            return binding.name == "effectData";
        });
        if (shader_has_storage == effect.storage_data.empty()) {
            cleanup();
            return unexpected(custom_effect_error(
                shader_has_storage ? "Custom post-process shader declares effectData but the effect supplied no storage_data."
                                   : "Custom post-process supplied storage_data but its shader declares no effectData."));
        }
        if (effect.storage_data.size() % 16 != 0) {
            cleanup();
            return unexpected(custom_effect_error("Custom post-process storage_data must be a multiple of 16 bytes."));
        }
        const usize expected_resources = 2 + static_cast<usize>(effect.extra_input_count) + (shader_has_storage ? 1u : 0u);
        if (generated.size() != 1 || generated.front().set != 0 || generated.front().entries.size() != expected_resources ||
            reflected_resources.size() != expected_resources) {
            cleanup();
            return unexpected(custom_effect_error(
                "Custom post-process shader must expose only set 0 with sourceTexture, sourceSampler and one "
                "extraTexture<N> per extra input."));
        }
        resource.extra_bindings.assign(effect.extra_input_count, 0);
        vector<bool> has_extra(effect.extra_input_count, false);
        const GeneratedBindGroupLayout &layout = generated.front();
        for (const RHI::BindGroupLayoutEntry &entry : layout.entries) {
            if (entry.count != 1) {
                cleanup();
                return unexpected(custom_effect_error(
                    "Custom post-process resources must be singular descriptors, not descriptor arrays."));
            }
        }
        bool has_image = false;
        bool has_sampler = false;
        for (const ReflectedResource &binding : reflected_resources) {
            if (binding.set != 0) {
                cleanup();
                return unexpected(custom_effect_error("Custom post-process resources must all use descriptor set 0."));
            }
            if (binding.name == "sourceTexture" && binding.type == RHI::BindingType::SampledTexture) {
                resource.image_binding = binding.binding;
                has_image = true;
            } else if (binding.name == "sourceSampler" && binding.type == RHI::BindingType::Sampler) {
                resource.sampler_binding = binding.binding;
                has_sampler = true;
            } else if (binding.name == "effectData" && binding.type == RHI::BindingType::ReadOnlyStorageBuffer) {
                resource.storage_binding = binding.binding;
                resource.has_storage = true;
            } else if (binding.type == RHI::BindingType::SampledTexture && binding.name.starts_with("extraTexture")) {
                const std::string_view index_text = std::string_view{binding.name}.substr(std::string_view{"extraTexture"}.size());
                usize extra_index = 0;
                const auto parsed = std::from_chars(index_text.data(), index_text.data() + index_text.size(), extra_index);
                if (parsed.ec != std::errc{} || parsed.ptr != index_text.data() + index_text.size() ||
                    extra_index >= effect.extra_input_count || has_extra[extra_index]) {
                    cleanup();
                    return unexpected(custom_effect_error(
                        "Custom post-process extraTexture<N> resources must be numbered 0.. matching the extra inputs supplied."));
                }
                resource.extra_bindings[extra_index] = binding.binding;
                has_extra[extra_index] = true;
            } else {
                cleanup();
                return unexpected(custom_effect_error(
                    "Custom post-process shader resources must be Texture2D sourceTexture, SamplerState sourceSampler, optional Texture2D extraTexture<N> and an optional StructuredBuffer<float4> effectData."));
            }
        }
        if (!has_image || !has_sampler || std::ranges::find(has_extra, false) != has_extra.end()) {
            cleanup();
            return unexpected(custom_effect_error(
                "Custom post-process shader resources must be Texture2D sourceTexture, SamplerState sourceSampler and one Texture2D extraTexture<N> per extra input."));
        }
        auto bind_layout = device->create_bind_group_layout(RHI::BindGroupLayoutDesc{
            .entries = span<const RHI::BindGroupLayoutEntry>{layout.entries.data(), layout.entries.size()},
            .label = "custom post-process bind group layout",
        });
        if (!bind_layout) { cleanup(); return unexpected(graphics_error_from_rhi(bind_layout.error(), "create custom post-process bind group layout")); }
        resource.bind_group_layout = *bind_layout;

        const vector<RHI::PushConstantRange> push_ranges = generate_push_constant_ranges(reflection, RHI::ShaderStage::Fragment);
        if (push_ranges.size() > 1 || (!push_ranges.empty() && push_ranges.front().offset != 0)) {
            cleanup();
            return unexpected(custom_effect_error(
                "Custom post-process supports at most one push-constant range beginning at byte zero."));
        }
        resource.push_constant_size = push_ranges.empty() ? 0u : push_ranges.front().size;
        if (effect.push_constants.size() != resource.push_constant_size) {
            cleanup();
            return unexpected(custom_effect_error(
                "Custom post-process push-constant payload size does not match the shader's reflected range."));
        }
        auto pipeline_layout = device->create_pipeline_layout(RHI::PipelineLayoutDesc{
            .bind_group_layouts = span<const RHI::BindGroupLayoutHandle>{&resource.bind_group_layout, 1},
            .push_constant_ranges = span<const RHI::PushConstantRange>{push_ranges.data(), push_ranges.size()},
            .label = "custom post-process pipeline layout",
        });
        if (!pipeline_layout) { cleanup(); return unexpected(graphics_error_from_rhi(pipeline_layout.error(), "create custom post-process pipeline layout")); }
        resource.pipeline_layout = *pipeline_layout;

        auto sampler = device->create_sampler(RHI::SamplerDesc{
            .min_filter = effect.sampler.min_filter, .mag_filter = effect.sampler.mag_filter,
            .mipmap_mode = effect.sampler.mipmap_mode,
            .address_u = effect.sampler.address_u, .address_v = effect.sampler.address_v,
            .address_w = RHI::AddressMode::ClampToEdge, .mip_lod_bias = effect.sampler.mip_lod_bias,
            .min_lod = effect.sampler.min_lod, .max_lod = effect.sampler.max_lod,
            .max_anisotropy = effect.sampler.max_anisotropy,
            .label = "custom post-process sampler",
        });
        if (!sampler) { cleanup(); return unexpected(graphics_error_from_rhi(sampler.error(), "create custom post-process sampler")); }
        resource.sampler = *sampler;

        RHI::ColorTargetState target{.format = color_format, .blend_enable = false, .write_mask = RHI::ColorWriteMask::All};
        if (effect.blend == FullscreenBlend::PremultipliedOver) {
            target.blend_enable = true;
            target.color = RHI::BlendComponent{
                .src_factor = RHI::BlendFactor::One,
                .dst_factor = RHI::BlendFactor::OneMinusSrcAlpha,
                .op = RHI::BlendOp::Add,
            };
            target.alpha = RHI::BlendComponent{
                .src_factor = RHI::BlendFactor::One,
                .dst_factor = RHI::BlendFactor::OneMinusSrcAlpha,
                .op = RHI::BlendOp::Add,
            };
        }
        if (effect.blend == FullscreenBlend::ConstantMix) {
            target.blend_enable = true;
            target.color = RHI::BlendComponent{
                .src_factor = RHI::BlendFactor::ConstantColor,
                .dst_factor = RHI::BlendFactor::OneMinusConstantColor,
                .op = RHI::BlendOp::Add,
            };
            target.alpha = RHI::BlendComponent{
                .src_factor = RHI::BlendFactor::Zero,
                .dst_factor = RHI::BlendFactor::One,
                .op = RHI::BlendOp::Add,
            };
        }
        auto pipeline = device->create_render_pipeline(RHI::RenderPipelineDesc{
            .layout = resource.pipeline_layout,
            .vertex = RHI::ShaderEntry{.module = resource.vertex_module, .entry_point = "vertexMain", .stage = RHI::ShaderStage::Vertex},
            .fragment = RHI::ShaderEntry{.module = resource.fragment_module, .entry_point = resource.fragment_entry_point.c_str(), .stage = RHI::ShaderStage::Fragment},
            .vertex_buffers = {}, .topology = RHI::PrimitiveTopology::TriangleList,
            .rasterization = RHI::RasterizationState{.cull_mode = RHI::CullMode::None},
            .depth_stencil = RHI::DepthStencilState{},
            .color_targets = span<const RHI::ColorTargetState>{&target, 1},
            .label = "custom post-process pipeline",
        });
        if (!pipeline) { cleanup(); return unexpected(graphics_error_from_rhi(pipeline.error(), "create custom post-process pipeline")); }
        resource.pipeline = *pipeline;
        resource.shader.release_compiler_state();
        resources->push_back(std::move(resource));
        return {};
    }

    /// Returns a device buffer holding `bytes`, uploading it only when no live buffer already has exactly this content.
    ///
    /// Buffers unused for `kRetireAfterRequests` requests are destroyed; the margin is far beyond what the frames in flight can still be
    /// reading, so no extra GPU synchronization is needed.
    ///
    /// @param device Device that owns the buffers.
    /// @param bytes The data (a multiple of 16 bytes).
    ///
    /// @return The buffer, or the creation/upload failure.
    Core::RendererExpected<RHI::BufferHandle> Renderer::acquire_effect_storage_buffer(RHI::RhiDevice &device,
                                                                                      std::span<const std::byte> bytes) {
        constexpr u64 kRetireAfterRequests = 8192;
        u64 hash = 14695981039346656037ull;
        for (const std::byte value : bytes) {
            hash = (hash ^ static_cast<u64>(value)) * 1099511628211ull;
        }
        auto cache = effect_storage_cache_.lock();
        ++cache->tick;
        for (usize i = 0; i < cache->entries.size();) {
            EffectStorageBuffer &entry = cache->entries[i];
            if (entry.hash == hash && entry.bytes.size() == bytes.size() &&
                std::equal(bytes.begin(), bytes.end(), entry.bytes.begin())) {
                entry.last_used = cache->tick;
                return entry.buffer;
            }
            if (cache->tick - entry.last_used > kRetireAfterRequests) {
                device.destroy_buffer(entry.buffer);
                cache->entries.erase(cache->entries.begin() + static_cast<std::ptrdiff_t>(i));
                continue;
            }
            ++i;
        }
        auto created = device.create_buffer(RHI::BufferDesc{.size = std::max<u64>(bytes.size(), 256u),
                                                            .usage = RHI::BufferUsage::Storage,
                                                            .memory = RHI::MemoryLocation::HostUpload,
                                                            .label = "ui effect storage buffer"});
        if (!created) return unexpected(graphics_error_from_rhi(created.error(), "create effect storage buffer"));
        if (auto written = device.write_buffer(*created, 0, bytes); !written) {
            device.destroy_buffer(*created);
            return unexpected(graphics_error_from_rhi(written.error(), "write effect storage buffer"));
        }
        cache->entries.push_back(EffectStorageBuffer{.hash = hash,
                                                     .bytes = std::vector<std::byte>{bytes.begin(), bytes.end()},
                                                     .buffer = *created,
                                                     .last_used = cache->tick});
        return *created;
    }

    /// Records custom post process using the supplied arguments and current state.
    ///
    /// @param pass Render-pass encoder that receives the draw commands.
    /// @param source_view `source_view` value used by the operation.
    /// @param color_format Format used for the resource, render target, or conversion.
    /// @param effect `effect` value used by the operation.
    /// @param transient_bind_groups `transient_bind_groups` value used by the operation.
    ///
    /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
    /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
    Core::RendererResult Renderer::record_custom_post_process(RHI::RenderPassEncoder &pass,
                                                               RHI::TextureViewHandle source_view,
                                                               RHI::Format color_format,
                                                               const CustomPostProcessEffect &effect,
                                                               vector<RHI::BindGroupHandle> &transient_bind_groups,
                                                               span<const RHI::TextureViewHandle> extra_views) {
        ZoneScopedN("Renderer::record_custom_post_process");
        if (Core::RendererResult ready = ensure_custom_post_process(effect, color_format); !ready) return ready;
        RHI::BindGroupLayoutHandle bind_group_layout{};
        RHI::SamplerHandle sampler{};
        RHI::RenderPipelineHandle pipeline{};
        u32 image_binding = 0;
        u32 sampler_binding = 0;
        vector<u32> extra_bindings;
        bool has_storage = false;
        u32 storage_binding = 0;
        {
            auto resources = custom_post_process_resources_.lock();
            const CustomPostProcessResources *resource = nullptr;
            for (const CustomPostProcessResources &candidate : *resources) {
                if (candidate.shader_path == effect.shader_path && candidate.module_name == effect.module_name &&
                    candidate.fragment_entry_point == effect.fragment_entry_point && candidate.color_format == color_format &&
                    candidate.blend == effect.blend && candidate.sampler_desc == effect.sampler) {
                    resource = &candidate;
                    break;
                }
            }
            if (resource == nullptr) return unexpected(custom_effect_error("Custom post-process cache lookup failed."));
            bind_group_layout = resource->bind_group_layout;
            sampler = resource->sampler;
            pipeline = resource->pipeline;
            image_binding = resource->image_binding;
            sampler_binding = resource->sampler_binding;
            extra_bindings = resource->extra_bindings;
            has_storage = resource->has_storage;
            storage_binding = resource->storage_binding;
        }
        if (extra_views.size() != extra_bindings.size()) {
            return unexpected(custom_effect_error("Custom post-process was given a different number of extra textures than its shader declares."));
        }
        RHI::RhiDevice *device = rhi_device();
        if (device == nullptr || !source_view) return unexpected(custom_effect_error("Cannot record custom post-process without device/source view."));

        vector<RHI::BindGroupEntry> entries{
            RHI::BindGroupEntry{.binding = image_binding, .texture_view = source_view},
            RHI::BindGroupEntry{.binding = sampler_binding, .sampler = sampler},
        };
        for (usize extra = 0; extra < extra_views.size(); ++extra) {
            entries.push_back(RHI::BindGroupEntry{.binding = extra_bindings[extra], .texture_view = extra_views[extra]});
        }
        if (has_storage) {
            auto storage = acquire_effect_storage_buffer(*device, effect.storage_data);
            if (!storage) return unexpected(storage.error());
            entries.push_back(RHI::BindGroupEntry{.binding = storage_binding,
                                                  .buffer = *storage,
                                                  .offset = 0,
                                                  .size = effect.storage_data.size(),
                                                  .structure_stride = 16});
        }
        auto group = device->create_bind_group(RHI::BindGroupDesc{
            .layout = bind_group_layout,
            .entries = span<const RHI::BindGroupEntry>{entries.data(), entries.size()},
            .lifetime = RHI::BindGroupLifetime::FrameTransient,
            .label = "custom post-process bind group",
        });
        if (!group) return unexpected(graphics_error_from_rhi(group.error(), "create custom post-process bind group"));


        { auto tbg_guard = transient_bind_groups_lock_.lock(); transient_bind_groups.push_back(*group); }

        pass.set_pipeline(pipeline);
        if (effect.blend == FullscreenBlend::ConstantMix) {
            const f32 factor = std::clamp(effect.blend_constant, 0.0f, 1.0f);
            pass.set_blend_constant(RHI::ClearColor{factor, factor, factor, factor});
        }
        pass.set_bind_group(0, *group);
        if (!effect.push_constants.empty()) {
            pass.set_push_constants(RHI::ShaderStage::Fragment, 0,
                                    span<const std::byte>{effect.push_constants.data(), effect.push_constants.size()});
        }
        pass.draw(RHI::DrawArgs{.vertex_count = 3});
        return {};
    }

    /// Destroys the custom post process resources identified by the supplied parameters.
    ///
    /// @return Returns the current destroy custom post process resources value.
    /// @note This function does not throw exceptions.
    void Renderer::destroy_custom_post_process_resources() noexcept {
        ZoneScopedN("Renderer::destroy_custom_post_process_resources");
        auto resources = custom_post_process_resources_.lock();
        RHI::RhiDevice *device = rhi_device();
        if (device != nullptr) {
            for (CustomPostProcessResources &resource : *resources) {
                if (resource.pipeline) device->destroy_render_pipeline(resource.pipeline);
                if (resource.sampler) device->destroy_sampler(resource.sampler);
                if (resource.pipeline_layout) device->destroy_pipeline_layout(resource.pipeline_layout);
                if (resource.bind_group_layout) device->destroy_bind_group_layout(resource.bind_group_layout);
                if (resource.fragment_module) device->destroy_shader_module(resource.fragment_module);
                if (resource.vertex_module) device->destroy_shader_module(resource.vertex_module);
            }
        }
        resources->clear();
        {
            auto cache = effect_storage_cache_.lock();
            if (device != nullptr) {
                for (EffectStorageBuffer &entry : cache->entries) {
                    device->destroy_buffer(entry.buffer);
                }
            }
            cache->entries.clear();
        }
    }
} // namespace SFT::Renderer
