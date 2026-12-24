#include <Foundation/Foundation.hpp>

#include <Renderer/ShaderTarget.hpp>

#include <algorithm>
#include <cstddef>
#include <cstring>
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

using std::span;
using std::string;
using std::unexpected;
using std::vector;

namespace SFT::Renderer {
    namespace {
        [[nodiscard]] Core::GraphicsBackendError ray_tracing_kernel_error(UString message) {
            return Core::GraphicsBackendError{Core::GraphicsBackendErrorCode::OperationFailed, std::move(message)};
        }

        [[nodiscard]] constexpr u64 align_up(u64 value, u64 alignment) noexcept { return alignment == 0 ? value : (value + alignment - 1) / alignment * alignment; }
    } // namespace

    Core::RendererExpected<RayTracingKernelId> Renderer::prepare_ray_tracing_kernel(const RayTracingKernelDescription &kernel) {
        ZoneScopedN("Renderer::prepare_ray_tracing_kernel");
        if (kernel.shader_path.empty() || kernel.module_name.empty() || kernel.raygen.empty()) {
            return unexpected(ray_tracing_kernel_error("A ray-tracing kernel requires shader_path, module_name and a ray-generation entry point."));
        }
        auto kernels = ray_tracing_kernels_.lock();
        for (usize index = 0; index < kernels->size(); ++index) {
            const RayTracingKernelResource &existing = (*kernels)[index];
            if (existing.shader_path == kernel.shader_path && existing.module_name == kernel.module_name && existing.raygen == kernel.raygen &&
                existing.miss == kernel.miss && existing.closest_hit == kernel.closest_hit) {
                return RayTracingKernelId{static_cast<u32>(index)};
            }
        }
        RHI::RhiDevice *device = rhi_device();
        if (device == nullptr) {
            return unexpected(ray_tracing_kernel_error("Cannot build a ray-tracing kernel without an RHI device."));
        }
        if (!device->is_enabled(RHI::Feature::RayTracingPipeline)) {
            return unexpected(ray_tracing_kernel_error("This device has no ray-tracing pipeline support (request it with features.raytracing)."));
        }
        const string context = "ray-tracing kernel '" + kernel.module_name + "::" + kernel.raygen + "'";

        RayTracingKernelResource resource{
            .shader_path = kernel.shader_path,
            .module_name = kernel.module_name,
            .raygen = kernel.raygen,
            .miss = kernel.miss,
            .closest_hit = kernel.closest_hit,
        };
        auto cleanup = [&]() noexcept {
            if (resource.pipeline) device->destroy_ray_tracing_pipeline(resource.pipeline);
            if (resource.sbt) device->destroy_buffer(resource.sbt);
            if (resource.sampler) device->destroy_sampler(resource.sampler);
            if (resource.pipeline_layout) device->destroy_pipeline_layout(resource.pipeline_layout);
            if (resource.bind_group_layout) device->destroy_bind_group_layout(resource.bind_group_layout);
            for (RHI::ShaderModuleHandle module : resource.modules) device->destroy_shader_module(module);
        };

        const auto shader_target = shader_target_for_device(*device);
        if (!shader_target) return unexpected(shader_target.error());

        slang::ShaderCompileOptions options{.targets = shader_compile_targets_for_device(device)};
        options.entry_points.push_back(slang::ShaderEntryPointRequest{.name = kernel.raygen, .stage = slang::ShaderStage::RayGeneration});
        if (!kernel.miss.empty()) options.entry_points.push_back(slang::ShaderEntryPointRequest{.name = kernel.miss, .stage = slang::ShaderStage::Miss});
        if (!kernel.closest_hit.empty()) options.entry_points.push_back(slang::ShaderEntryPointRequest{.name = kernel.closest_hit, .stage = slang::ShaderStage::ClosestHit});
        slang::ShaderVariantCache shader_cache{slang::ShaderSource::from_file(kernel.shader_path, kernel.module_name), options, slang::ShaderCompiler{},
                                               recovery_create_info_.enable_shader_disk_cache};
        auto shader = shader_cache.get_or_compile_base();
        if (!shader) {
            return unexpected(ray_tracing_kernel_error(UString{"compile "} + context + " failed: " + shader.error().message + "\n" + shader.error().diagnostics));
        }
        resource.shader = *shader;

        // One module per entry point; the pipeline's groups point at them.
        const auto make_module = [&](const string &entry) -> Core::RendererExpected<RHI::ShaderModuleHandle> {
            auto code = resource.shader.entry_point_code(entry, shader_target->slang_target.format);
            if (!code) return unexpected(ray_tracing_kernel_error(UString{"generate bytecode for "} + context + " entry '" + entry + "' failed: " + code.error().message));
            const string label = kernel.label.empty() ? context + " " + entry : kernel.label + " " + entry;
            auto module = device->create_shader_module(RHI::ShaderModuleDesc{
                .language = shader_target->module_language, .code = span<const std::byte>{code->bytes.data(), code->bytes.size()}, .label = label.c_str()});
            if (!module) return unexpected(graphics_error_from_rhi(module.error(), ("create shader module for " + context).c_str()));
            resource.modules.push_back(*module);
            return *module;
        };
        auto raygen_module = make_module(kernel.raygen);
        if (!raygen_module) { cleanup(); return unexpected(raygen_module.error()); }
        RHI::ShaderModuleHandle miss_module{}, hit_module{};
        if (!kernel.miss.empty()) {
            auto made = make_module(kernel.miss);
            if (!made) { cleanup(); return unexpected(made.error()); }
            miss_module = *made;
        }
        if (!kernel.closest_hit.empty()) {
            auto made = make_module(kernel.closest_hit);
            if (!made) { cleanup(); return unexpected(made.error()); }
            hit_module = *made;
        }

        const RHI::ShaderStage stages = RHI::ShaderStage::RayGeneration | RHI::ShaderStage::Miss | RHI::ShaderStage::ClosestHit;
        const slang::ShaderReflection &reflection = resource.shader.reflection();
        const vector<GeneratedBindGroupLayout> generated = generate_bind_group_layouts(reflection, stages);
        if (generated.empty() || generated.front().set != 0) {
            cleanup();
            return unexpected(ray_tracing_kernel_error(context + " must declare its resources in descriptor set 0."));
        }
        for (const RHI::BindGroupLayoutEntry &entry : generated.front().entries) {
            if (entry.count != 1) {
                cleanup();
                return unexpected(ray_tracing_kernel_error(context + " resources must be singular descriptors, not arrays."));
            }
        }
        for (const ReflectedResource &binding : collect_resource_bindings(reflection)) {
            if (binding.set != 0) continue;
            if (binding.type != RHI::BindingType::SampledTexture && binding.type != RHI::BindingType::StorageTexture && binding.type != RHI::BindingType::Sampler &&
                binding.type != RHI::BindingType::StorageBuffer && binding.type != RHI::BindingType::ReadOnlyStorageBuffer && binding.type != RHI::BindingType::UniformBuffer &&
                binding.type != RHI::BindingType::AccelerationStructure) {
                cleanup();
                return unexpected(ray_tracing_kernel_error(context + " may only declare textures, samplers, buffers and acceleration structures in set 0; '" + binding.name + "' is something else."));
            }
            resource.bindings.push_back(ComputeKernelResource::Binding{binding.name, binding.binding, binding.type});
        }
        auto bind_group_layout = device->create_bind_group_layout(RHI::BindGroupLayoutDesc{
            .entries = span<const RHI::BindGroupLayoutEntry>{generated.front().entries.data(), generated.front().entries.size()}, .label = "ray-tracing kernel bind group layout"});
        if (!bind_group_layout) {
            cleanup();
            return unexpected(graphics_error_from_rhi(bind_group_layout.error(), ("create bind group layout for " + context).c_str()));
        }
        resource.bind_group_layout = *bind_group_layout;

        const vector<RHI::PushConstantRange> push_ranges = generate_push_constant_ranges(reflection, stages);
        if (push_ranges.size() > 1 || (!push_ranges.empty() && push_ranges.front().offset != 0)) {
            cleanup();
            return unexpected(ray_tracing_kernel_error(context + " supports at most one push-constant range beginning at byte zero."));
        }
        resource.push_constant_size = push_ranges.empty() ? 0u : push_ranges.front().size;
        auto pipeline_layout = device->create_pipeline_layout(RHI::PipelineLayoutDesc{
            .bind_group_layouts = span<const RHI::BindGroupLayoutHandle>{&resource.bind_group_layout, 1},
            .push_constant_ranges = span<const RHI::PushConstantRange>{push_ranges.data(), push_ranges.size()}, .label = "ray-tracing kernel pipeline layout"});
        if (!pipeline_layout) {
            cleanup();
            return unexpected(graphics_error_from_rhi(pipeline_layout.error(), ("create pipeline layout for " + context).c_str()));
        }
        resource.pipeline_layout = *pipeline_layout;
        auto sampler = device->create_sampler(RHI::SamplerDesc{.min_filter = RHI::Filter::Linear, .mag_filter = RHI::Filter::Linear, .mipmap_mode = RHI::MipmapMode::Nearest,
                                                               .address_u = RHI::AddressMode::ClampToEdge, .address_v = RHI::AddressMode::ClampToEdge,
                                                               .address_w = RHI::AddressMode::ClampToEdge, .max_lod = 0.0f, .label = "ray-tracing kernel sampler"});
        if (!sampler) {
            cleanup();
            return unexpected(graphics_error_from_rhi(sampler.error(), ("create sampler for " + context).c_str()));
        }
        resource.sampler = *sampler;

        // Groups: 0 = ray generation, then miss, then the triangle hit group (the order the table below uses).
        vector<RHI::RayTracingShaderGroupDesc> groups;
        groups.push_back(RHI::RayTracingShaderGroupDesc{.type = RHI::RayTracingShaderGroupType::General,
                                                        .general = RHI::ShaderEntry{.module = *raygen_module, .entry_point = kernel.raygen.c_str(), .stage = RHI::ShaderStage::RayGeneration}});
        const bool has_miss = static_cast<bool>(miss_module), has_hit = static_cast<bool>(hit_module);
        if (has_miss) {
            groups.push_back(RHI::RayTracingShaderGroupDesc{.type = RHI::RayTracingShaderGroupType::General,
                                                            .general = RHI::ShaderEntry{.module = miss_module, .entry_point = kernel.miss.c_str(), .stage = RHI::ShaderStage::Miss}});
        }
        if (has_hit) {
            groups.push_back(RHI::RayTracingShaderGroupDesc{.type = RHI::RayTracingShaderGroupType::TrianglesHitGroup,
                                                            .closest_hit = RHI::ShaderEntry{.module = hit_module, .entry_point = kernel.closest_hit.c_str(), .stage = RHI::ShaderStage::ClosestHit}});
        }
        const string pipeline_label = kernel.label.empty() ? context : kernel.label;
        auto pipeline = device->create_ray_tracing_pipeline(RHI::RayTracingPipelineDesc{
            .layout = resource.pipeline_layout, .groups = span<const RHI::RayTracingShaderGroupDesc>{groups.data(), groups.size()},
            .max_ray_recursion_depth = std::max(kernel.max_recursion_depth, 1u), .label = pipeline_label.c_str()});
        if (!pipeline) {
            cleanup();
            return unexpected(graphics_error_from_rhi(pipeline.error(), ("create pipeline for " + context).c_str()));
        }
        resource.pipeline = *pipeline;

        // The shader binding table: one stride-sized record per group, each region starting on the device's base alignment.
        const RHI::RayTracingProperties &props = device->feature_properties().ray_tracing;
        const u64 handle_size = props.shader_group_handle_size;
        const u64 stride = align_up(handle_size, std::max<u64>(props.shader_group_base_alignment, 1));
        const u64 group_count = groups.size();
        vector<std::byte> handles(handle_size * group_count);
        if (RHI::RhiResult written = device->write_ray_tracing_shader_group_handles(resource.pipeline, 0, static_cast<u32>(group_count), span<std::byte>{handles.data(), handles.size()});
            !written.has_value()) {
            cleanup();
            return unexpected(graphics_error_from_rhi(written.error(), ("read shader group handles for " + context).c_str()));
        }
        auto sbt = device->create_buffer(RHI::BufferDesc{.size = stride * group_count, .usage = RHI::BufferUsage::ShaderBindingTable | RHI::BufferUsage::TransferDst,
                                                         .memory = RHI::MemoryLocation::HostUpload, .label = "ray-tracing shader binding table"});
        if (!sbt) {
            cleanup();
            return unexpected(graphics_error_from_rhi(sbt.error(), ("create shader binding table for " + context).c_str()));
        }
        resource.sbt = *sbt;
        auto mapped = device->map_buffer(resource.sbt);
        if (!mapped) {
            cleanup();
            return unexpected(graphics_error_from_rhi(mapped.error(), ("map shader binding table for " + context).c_str()));
        }
        std::memset(mapped->data(), 0, mapped->size());
        for (u64 group = 0; group < group_count; ++group) {
            std::memcpy(mapped->data() + group * stride, handles.data() + group * handle_size, handle_size);
        }
        device->unmap_buffer(resource.sbt);
        u64 next_group = 0;
        resource.regions.raygen = RHI::ShaderBindingTableRegion{.buffer = resource.sbt, .offset = next_group++ * stride, .size = stride, .stride = stride};
        if (has_miss) resource.regions.miss = RHI::ShaderBindingTableRegion{.buffer = resource.sbt, .offset = next_group++ * stride, .size = stride, .stride = stride};
        if (has_hit) resource.regions.hit = RHI::ShaderBindingTableRegion{.buffer = resource.sbt, .offset = next_group++ * stride, .size = stride, .stride = stride};

        resource.shader.release_compiler_state();
        kernels->push_back(std::move(resource));
        return RayTracingKernelId{static_cast<u32>(kernels->size() - 1)};
    }

    Core::RendererResult Renderer::record_ray_tracing_kernel(RHI::CommandEncoder &encoder, RayTracingKernelId kernel, span<const ComputeBinding> bindings,
                                                             span<const std::byte> push_constants, glm::uvec3 extent, vector<RHI::BindGroupHandle> &transient_bind_groups,
                                                             span<const ComputeBufferBinding> buffers, span<const ComputeAccelerationStructureBinding> structures) {
        ZoneScopedN("Renderer::record_ray_tracing_kernel");
        RHI::RhiDevice *device = rhi_device();
        if (device == nullptr) {
            return unexpected(ray_tracing_kernel_error("Cannot record a ray-tracing kernel without an RHI device."));
        }
        RHI::BindGroupLayoutHandle layout{};
        RHI::RayTracingPipelineHandle pipeline{};
        RHI::SamplerHandle sampler{};
        RHI::TraceRaysDesc regions{};
        u32 push_constant_size = 0;
        vector<ComputeKernelResource::Binding> declared;
        string name;
        {
            auto kernels = ray_tracing_kernels_.lock();
            if (!kernel || kernel.index >= kernels->size()) {
                return unexpected(ray_tracing_kernel_error("Ray-tracing kernel handle is not valid (was it prepared?)."));
            }
            const RayTracingKernelResource &resource = (*kernels)[kernel.index];
            layout = resource.bind_group_layout;
            pipeline = resource.pipeline;
            sampler = resource.sampler;
            regions = resource.regions;
            push_constant_size = resource.push_constant_size;
            declared = resource.bindings;
            name = resource.module_name + "::" + resource.raygen;
        }
        if (push_constants.size() > push_constant_size) {
            return unexpected(ray_tracing_kernel_error("Ray-tracing kernel '" + name + "' has a " + std::to_string(push_constant_size) + "-byte push-constant block but was given " +
                                                       std::to_string(push_constants.size()) + " bytes."));
        }
        vector<std::byte> padded_push_constants;
        if (push_constants.size() < push_constant_size) {
            padded_push_constants.assign(push_constant_size, std::byte{0});
            std::copy(push_constants.begin(), push_constants.end(), padded_push_constants.begin());
            push_constants = span<const std::byte>{padded_push_constants.data(), padded_push_constants.size()};
        }
        vector<RHI::BindGroupEntry> entries;
        entries.reserve(declared.size());
        for (const ComputeKernelResource::Binding &binding : declared) {
            if (binding.type == RHI::BindingType::Sampler) {
                entries.push_back(RHI::BindGroupEntry{.binding = binding.binding, .sampler = sampler});
            } else if (binding.type == RHI::BindingType::AccelerationStructure) {
                RHI::AccelerationStructureHandle structure{};
                for (const ComputeAccelerationStructureBinding &supplied : structures) {
                    if (supplied.name == binding.name) structure = supplied.structure;
                }
                if (!structure) return unexpected(ray_tracing_kernel_error("Ray-tracing kernel '" + name + "' was not given an acceleration structure for '" + binding.name + "'."));
                entries.push_back(RHI::BindGroupEntry{.binding = binding.binding, .acceleration_structure = structure});
            } else if (binding.type == RHI::BindingType::StorageBuffer || binding.type == RHI::BindingType::ReadOnlyStorageBuffer || binding.type == RHI::BindingType::UniformBuffer) {
                const ComputeBufferBinding *found = nullptr;
                for (const ComputeBufferBinding &supplied : buffers) {
                    if (supplied.name == binding.name) {
                        found = &supplied;
                        break;
                    }
                }
                if (found == nullptr || !found->buffer) return unexpected(ray_tracing_kernel_error("Ray-tracing kernel '" + name + "' was not given a buffer for '" + binding.name + "'."));
                entries.push_back(RHI::BindGroupEntry{.binding = binding.binding, .buffer = found->buffer, .offset = found->offset, .size = found->size, .structure_stride = found->structure_stride});
            } else {
                RHI::TextureViewHandle view{};
                for (const ComputeBinding &supplied : bindings) {
                    if (supplied.name == binding.name) {
                        view = supplied.view;
                        break;
                    }
                }
                if (!view) return unexpected(ray_tracing_kernel_error("Ray-tracing kernel '" + name + "' was not given a texture for '" + binding.name + "'."));
                entries.push_back(RHI::BindGroupEntry{.binding = binding.binding, .texture_view = view});
            }
        }
        auto bind_group = device->create_bind_group(RHI::BindGroupDesc{.layout = layout, .entries = span<const RHI::BindGroupEntry>{entries.data(), entries.size()},
                                                                       .lifetime = RHI::BindGroupLifetime::FrameTransient, .label = "ray-tracing kernel bind group"});
        if (!bind_group) {
            return unexpected(graphics_error_from_rhi(bind_group.error(), ("create bind group for ray-tracing kernel '" + name + "'").c_str()));
        }
        {
            auto guard = transient_bind_groups_lock_.lock();
            transient_bind_groups.push_back(*bind_group);
        }
        encoder.set_ray_tracing_pipeline(pipeline);
        encoder.set_ray_tracing_bind_group(0, *bind_group);
        if (push_constant_size != 0) {
            encoder.set_ray_tracing_push_constants(RHI::ShaderStage::AllRayTracing, 0, push_constants);
        }
        regions.width = extent.x;
        regions.height = extent.y;
        regions.depth = extent.z;
        encoder.trace_rays(regions);
        return {};
    }

    void Renderer::destroy_ray_tracing_kernels() noexcept {
        ZoneScopedN("Renderer::destroy_ray_tracing_kernels");
        auto kernels = ray_tracing_kernels_.lock();
        if (RHI::RhiDevice *device = rhi_device()) {
            for (RayTracingKernelResource &resource : *kernels) {
                if (resource.pipeline) device->destroy_ray_tracing_pipeline(resource.pipeline);
                if (resource.sbt) device->destroy_buffer(resource.sbt);
                if (resource.sampler) device->destroy_sampler(resource.sampler);
                if (resource.pipeline_layout) device->destroy_pipeline_layout(resource.pipeline_layout);
                if (resource.bind_group_layout) device->destroy_bind_group_layout(resource.bind_group_layout);
                for (RHI::ShaderModuleHandle module : resource.modules) device->destroy_shader_module(module);
            }
        }
        kernels->clear();
    }

} // namespace SFT::Renderer
