#pragma once

// Ray-tracing acceleration structures as graph resources: `rt.blas_build` and `rt.tlas_build` nodes (plans/render-graph-v2.md section 7).
//
// An acceleration structure is an ordinary output pin of type "acceleration_structure"; the lowering allocates it through the pool (it is created
// once per execution here, persistent/exported like any other resource when the pin says so) and the builds are recorded as raw-encoder passes
// (outside a pass, as the API requires) ordered by the RenderGraph through a small token buffer that accompanies the structure. A consumer node
// (a ray-query compute pass, a ray-tracing pipeline) reads the structure through `LoweringContext::acceleration_structure` and declares a read of
// the pin's token buffer so the build finishes first.
//
//  * `rt.blas_build`: triangles from the `vertices` (and optional `indices`) input buffers -> output `blas`.
//    Config: `vertex_count`, `triangle_count`, `vertex_stride` (12), `vertex_offset` (0), `indexed` (true), `size` (bytes: from `blas_size`).
//    The input buffers need `RHI::BufferUsage::AccelerationStructureInput` (and device-address support).
//  * `rt.tlas_build`: one instance per connected `blas` input -> output `tlas`.
//    Config: `size` (bytes: from `tlas_size`), `transforms` (12 numbers per instance, a row-major 3x4; identity when absent).
//  * `rt.ray_query`: runs your ray-query compute kernel over a `tlas` input and writes a `result` texture (RGBA32F, `width` x `height`).
//    Config: `shader_path`, `module_name`, `entry_point`, optional inline `source`; `structure_binding` (the kernel's
//    `RaytracingAccelerationStructure`, default "scene"), `output_binding` (its `WTexture2D`, default "result"), `group_size` (its
//    `numthreads`, default 8), `exported` (the application reads `result`). Needs a renderer (`RenderGraphBackendConfig::renderer`, or a frame
//    host) and a pipeline service; until the kernel compiles the node is skipped.

#include <Renderer/Graph/Lowering.hpp>

namespace SFT::Renderer::Graph {

    /// Storage size a bottom-level structure over `triangle_count` triangles of `vertex_count` float3 positions needs (put it in the node's `size`).
    [[nodiscard]] std::expected<u64, std::string> blas_size(RHI::RhiDevice &device, u32 vertex_count, u32 triangle_count, u32 vertex_stride = 12, bool indexed = true);
    /// Storage size a top-level structure over `instance_count` instances needs.
    [[nodiscard]] std::expected<u64, std::string> tlas_size(RHI::RhiDevice &device, u32 instance_count);

    /// Registers `rt.blas_build` and `rt.tlas_build`.
    void register_ray_tracing_nodes(NodeRegistry &registry);

} // namespace SFT::Renderer::Graph
