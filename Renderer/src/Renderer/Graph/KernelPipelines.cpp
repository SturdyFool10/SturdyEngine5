#include <Renderer/Graph/KernelPipelines.hpp>

#include <Core/Slang/ShaderLibrary.hpp>
#include <Renderer/ShaderTarget.hpp>

namespace SFT::Renderer::Graph {

    PipelineRequest make_compute_kernel_request(const std::string &logical_name, ComputeKernelPayload payload, u64 source_hash, u64 specialization_hash) {
        PipelineRequest request;
        PipelineIdentity &id = request.identity;
        id.logical_name = logical_name;
        id.source_hash = source_hash != 0 ? source_hash : hash_string(payload.source ? *payload.source : payload.shader_path);
        id.options_hash = hash_combine(hash_string(payload.module_name), hash_string(payload.entry_point));
        id.specialization_hash = specialization_hash;
        id.compiler_version = 1;
        id.backend_id = 1;
        id.label = payload.label.empty() ? logical_name : payload.label;
        request.payload = std::make_shared<ComputeKernelPayload>(std::move(payload));
        return request;
    }

    PipelineRequest make_ray_tracing_kernel_request(const std::string &logical_name, RayTracingKernelPayload payload, u64 source_hash, u64 specialization_hash) {
        PipelineRequest request;
        PipelineIdentity &id = request.identity;
        id.logical_name = logical_name;
        id.source_hash = source_hash != 0 ? source_hash : hash_string(payload.source ? *payload.source : payload.shader_path);
        id.options_hash = hash_combine(hash_combine(hash_string(payload.module_name), hash_string(payload.raygen)), hash_combine(hash_string(payload.miss), hash_string(payload.closest_hit)));
        id.specialization_hash = specialization_hash;
        id.compiler_version = 1;
        id.backend_id = 2; // 1 = compute kernel, 2 = ray-tracing kernel (the service builds a different object for each)
        id.label = payload.label.empty() ? logical_name : payload.label;
        request.payload = std::make_shared<RayTracingKernelPayload>(std::move(payload));
        return request;
    }

    const RayTracingKernelId *ray_tracing_kernel_of(const std::shared_ptr<const void> &pipeline) noexcept { return static_cast<const RayTracingKernelId *>(pipeline.get()); }

    std::shared_ptr<PipelineService> make_compute_kernel_service(Renderer &renderer, std::shared_ptr<PersistentCache> cache, u32 jobs) {
        PipelineServiceConfig config;
        config.cache = std::move(cache);
        config.max_concurrent_jobs = jobs;
        Renderer *renderer_ptr = &renderer;
        config.compile = [renderer_ptr](const PipelineRequest &request, const Async::CancellationToken &token) -> std::expected<CompiledShader, std::string> {
            if (request.identity.backend_id == 2) {
                // A ray-tracing kernel compiles all its entry points while it is built below; here only the module override is applied.
                const auto *rt = static_cast<const RayTracingKernelPayload *>(request.payload.get());
                if (rt == nullptr) return std::unexpected(std::string("the request carries no ray-tracing kernel description"));
                if (rt->source) Core::Slang::override_shader_module(rt->module_name, *rt->source);
                if (token.is_cancelled()) return std::unexpected(std::string("cancelled"));
                return CompiledShader{};
            }
            const auto *payload = static_cast<const ComputeKernelPayload *>(request.payload.get());
            if (payload == nullptr) return std::unexpected(std::string("the request carries no compute kernel description"));
            if (payload->source) Core::Slang::override_shader_module(payload->module_name, *payload->source);
            if (token.is_cancelled()) return std::unexpected(std::string("cancelled"));
            const RHI::RhiDevice *device = renderer_ptr->rhi_device();
            if (device == nullptr) return std::unexpected(std::string("no RHI device"));
            // Compile through the variant cache (which also feeds the shader disk cache) so the kernel build below only has to load it.
            const Core::Slang::ShaderCompileOptions options{
                .targets = shader_compile_targets_for_device(*device),
                .entry_points = {Core::Slang::ShaderEntryPointRequest{.name = payload->entry_point, .stage = Core::Slang::ShaderStage::Compute}},
            };
            Core::Slang::ShaderVariantCache cache_entry{Core::Slang::ShaderSource::from_file(payload->shader_path, payload->module_name), options, Core::Slang::ShaderCompiler{}, true};
            auto shader = cache_entry.get_or_compile_base();
            if (!shader) return std::unexpected("compile '" + payload->module_name + "' failed: " + shader.error().message + "\n" + shader.error().diagnostics);
            return CompiledShader{};
        };
        config.create = [renderer_ptr](const PipelineRequest &request, const CompiledShader &, const Async::CancellationToken &) -> std::expected<std::shared_ptr<const void>, std::string> {
            if (request.identity.backend_id == 2) {
                const auto *rt = static_cast<const RayTracingKernelPayload *>(request.payload.get());
                if (rt == nullptr) return std::unexpected(std::string("the request carries no ray-tracing kernel description"));
                auto kernel = renderer_ptr->prepare_ray_tracing_kernel(RayTracingKernelDescription{.shader_path = rt->shader_path, .module_name = rt->module_name, .raygen = rt->raygen,
                                                                                                    .miss = rt->miss, .closest_hit = rt->closest_hit,
                                                                                                    .max_recursion_depth = rt->max_recursion_depth, .label = rt->label});
                if (!kernel) return std::unexpected(kernel.error().message);
                return std::shared_ptr<const void>(std::make_shared<RayTracingKernelId>(*kernel));
            }
            const auto *payload = static_cast<const ComputeKernelPayload *>(request.payload.get());
            if (payload == nullptr) return std::unexpected(std::string("the request carries no compute kernel description"));
            auto kernel = renderer_ptr->prepare_compute_kernel(ComputeKernelDescription{
                .shader_path = payload->shader_path, .module_name = payload->module_name, .entry_point = payload->entry_point, .label = payload->label});
            if (!kernel) return std::unexpected(kernel.error().message);
            return std::shared_ptr<const void>(std::make_shared<ComputeKernelId>(*kernel));
        };
        return std::make_shared<PipelineService>(std::move(config));
    }

    const ComputeKernelId *compute_kernel_of(const std::shared_ptr<const void> &pipeline) noexcept { return static_cast<const ComputeKernelId *>(pipeline.get()); }

} // namespace SFT::Renderer::Graph
