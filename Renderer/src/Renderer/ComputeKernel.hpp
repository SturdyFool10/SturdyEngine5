#pragma once

#include <Foundation/Foundation.hpp>

#include <string>
#include <string_view>

#include <RHI/RHI.hpp>

namespace SFT::Renderer {

    /// A compute shader entry point the renderer compiles once and caches. Identity is
    /// (`shader_path`, `module_name`, `entry_point`).
    ///
    /// The shader may declare any number of resources in descriptor set 0 (sampled textures, storage
    /// textures, samplers) and one push-constant block. Textures are bound by their declared name at
    /// record time; every sampler is bound to a shared linear/clamp-to-edge sampler automatically.
    struct ComputeKernelDescription {
        std::string shader_path;
        std::string module_name;
        std::string entry_point = "computeMain";
        std::string label;
    };

    /// Handle to a prepared kernel; valid until the renderer's graphics resources are torn down.
    struct ComputeKernelId {
        u32 index = ~0u;
        [[nodiscard]] explicit constexpr operator bool() const noexcept { return index != ~0u; }
    };

    /// A texture supplied for a kernel resource, by the name it has in the shader.
    struct ComputeBinding {
        std::string_view name;
        RHI::TextureViewHandle view;
    };

    /// A buffer bound by name to a storage or constant buffer the kernel declares in set 0. `structure_stride`
    /// is the element size for `StructuredBuffer<T>` (D3D12 needs it); leave 0 for raw/byte-address buffers.
    /// A ray-tracing acceleration structure for a `RaytracingAccelerationStructure` the kernel declares (it traces with ray queries).
    struct ComputeAccelerationStructureBinding {
        std::string_view name;
        RHI::AccelerationStructureHandle structure;
    };

    /// A ray-tracing pipeline the renderer compiles once and caches: one ray-generation, one miss and one closest-hit entry point from the same
    /// Slang module (an empty `closest_hit` or `miss` leaves that group empty). Identity is (`shader_path`, `module_name`, the three entry points).
    /// Resources are declared in descriptor set 0 like a compute kernel's (textures, samplers, buffers and `RaytracingAccelerationStructure`s); one
    /// push-constant block is allowed. The renderer builds the shader binding table.
    struct RayTracingKernelDescription {
        std::string shader_path;
        std::string module_name;
        std::string raygen = "rayGenMain";
        std::string miss = "missMain";
        std::string closest_hit = "closestHitMain";
        u32 max_recursion_depth = 1;
        std::string label;
    };

    struct RayTracingKernelId {
        u32 index = ~0u;
        [[nodiscard]] explicit constexpr operator bool() const noexcept { return index != ~0u; }
    };

    struct ComputeBufferBinding {
        std::string_view name;
        RHI::BufferHandle buffer;
        u32 structure_stride = 0;
        u64 offset = 0;
        u64 size = 0;
    };

} // namespace SFT::Renderer
