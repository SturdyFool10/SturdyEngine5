#pragma once

// A PipelineService wired to the renderer's compute kernels: the compile stage runs the Slang compiler (through the shader variant cache, so the
// result also lands in the shader disk cache) and the create stage builds the kernel (`Renderer::prepare_compute_kernel`), which then finds the
// compiled shader already cached. Nodes ask for kernels by key and never wait; applications can precompile every kernel a scene or level needs.

#include <Renderer/Graph/PipelineService.hpp>
#include <Renderer/RendererModule.hpp>

namespace SFT::Renderer::Graph {

    /// What a compute-kernel pipeline request carries.
    struct ComputeKernelPayload {
        std::string shader_path;
        std::string module_name;
        std::string entry_point = "computeMain";
        /// When set, the module is overridden with this source first (generated or hot-edited shaders; see `Core::Slang::override_shader_module`).
        std::optional<std::string> source;
        std::string label;
    };

    /// A request whose identity covers the module, entry point, source text and the backend/device, so any edit is a new pipeline.
    [[nodiscard]] PipelineRequest make_compute_kernel_request(const std::string &logical_name, ComputeKernelPayload payload, u64 source_hash = 0, u64 specialization_hash = 0);

    /// What a ray-tracing-pipeline request carries (see `RayTracingKernelDescription`).
    struct RayTracingKernelPayload {
        std::string shader_path;
        std::string module_name;
        std::string raygen = "rayGenMain";
        std::string miss = "missMain";
        std::string closest_hit = "closestHitMain";
        u32 max_recursion_depth = 1;
        std::optional<std::string> source;
        std::string label;
    };
    [[nodiscard]] PipelineRequest make_ray_tracing_kernel_request(const std::string &logical_name, RayTracingKernelPayload payload, u64 source_hash = 0, u64 specialization_hash = 0);
    /// The ray-tracing kernel behind a ready pipeline (null for any other kind).
    [[nodiscard]] const RayTracingKernelId *ray_tracing_kernel_of(const std::shared_ptr<const void> &pipeline) noexcept;

    /// A service that compiles and builds compute kernels (and ray-tracing kernels) on workers. `jobs` 0 uses the scheduler's worker count.
    [[nodiscard]] std::shared_ptr<PipelineService> make_compute_kernel_service(Renderer &renderer, std::shared_ptr<PersistentCache> cache = nullptr, u32 jobs = 0);

    /// The kernel behind a ready pipeline (null if `pipeline` is not one this module produced).
    [[nodiscard]] const ComputeKernelId *compute_kernel_of(const std::shared_ptr<const void> &pipeline) noexcept;

} // namespace SFT::Renderer::Graph
