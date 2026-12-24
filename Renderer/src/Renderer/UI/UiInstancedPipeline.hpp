#pragma once

#include <Foundation/Foundation.hpp>

#pragma region Imports
#include <expected>
#include <glm/vec2.hpp>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>
#pragma endregion

#include <Core/Core.hpp>
#include <RHI/RHI.hpp>

using std::span;
using std::vector;

namespace SFT::UI {

    /// One run of consecutive instances that share a scissor rect and paint group.
    struct UiInstancedDrawBatch {
        RHI::Rect2D scissor{};
        RHI::BufferHandle instance_buffer{};
        u32 first_instance = 0;
        u32 instance_count = 0;

        u32 paint_group = 0;
        struct BoundGroup {
            u32 set = 0;
            RHI::BindGroupHandle handle{};
        };
        vector<BoundGroup> bind_groups;
    };

    /// Per-frame GPU state of an untextured instanced UI pipeline: the persistent instance buffer, the bytes last uploaded to it
    /// (so an unchanged frame skips the upload), and the bind groups built over that buffer.
    struct UiInstancedFrameResources {
        RHI::BufferHandle instance_buffer{};
        u64 instance_capacity_bytes = 0;
        vector<std::byte> uploaded_bytes;

        vector<UiInstancedDrawBatch::BoundGroup> bind_groups;
        bool bind_groups_valid = false;

        /// Releases the buffer and bind groups and resets this to its default state.
        ///
        /// @param device Device that owns the resources.
        ///
        /// @note This function does not throw exceptions.
        void destroy(RHI::RhiDevice &device) noexcept;
    };

    /// Everything that distinguishes one untextured instanced UI pipeline (strokes, sectors, ...) from another.
    struct UiInstancedPipelineSpec {
        std::string_view shader_path;  ///< e.g. "Shaders/ui_sector.slang"
        std::string_view module_name;  ///< e.g. "ui_sector"; also names every GPU object (underscores become spaces in labels)
        usize instance_size = 0;       ///< sizeof the instance record the shader's `instances` buffer holds
    };

    /// Type-erased implementation behind `UiInstancedPipeline<Instance>`. Draws six vertices per instance with a vertexMain/
    /// fragmentMain shader pair reading an `instances` structured buffer and a `viewConstants` push-constant block.
    class UiInstancedPipelineCore {
      public:
        UiInstancedPipelineCore() noexcept = default;

        /// Compiles the shader and creates the pipeline described by `spec`.
        ///
        /// @return Returns the pipeline on success; the error alternative describes why creation failed.
        [[nodiscard]] static Core::RendererExpected<UiInstancedPipelineCore> create(
            RHI::RhiDevice &device, RHI::Format color_format, bool enable_shader_disk_cache, const UiInstancedPipelineSpec &spec);

        /// Splits `instance_bytes` into scissor/paint-group batches, uploads them, and (re)builds the bind groups.
        ///
        /// @param instance_bytes `spec.instance_size`-strided instance records.
        /// @param instance_scissors One scissor per instance.
        /// @param instance_paint_groups One paint group per instance.
        [[nodiscard]] Core::RendererResult prepare(RHI::RhiDevice &device, span<const std::byte> instance_bytes,
                                                   span<const RHI::Rect2D> instance_scissors,
                                                   span<const u32> instance_paint_groups, UiInstancedFrameResources &resources,
                                                   vector<UiInstancedDrawBatch> &out_batches);

        /// Draws batches `prepare()` built, in order. Sets each batch's own scissor, so callers must not.
        [[nodiscard]] Core::RendererResult draw(RHI::RenderPassEncoder &pass, span<const UiInstancedDrawBatch> batches,
                                                glm::vec2 viewport_size);

        /// Releases every GPU object this pipeline owns.
        void destroy(RHI::RhiDevice &device) noexcept;

      private:
        struct ResourceBinding {
            usize layout_index = 0;
            u32 binding = 0;
            bool found = false;
        };

        RHI::ShaderModuleHandle vertex_module_{};
        RHI::ShaderModuleHandle fragment_module_{};
        RHI::PipelineLayoutHandle pipeline_layout_{};
        RHI::RenderPipelineHandle pipeline_{};
        vector<RHI::BindGroupLayoutHandle> bind_group_layouts_;
        vector<u32> bind_group_layout_sets_;
        ResourceBinding instances_binding_{};
        usize instance_size_ = 0;
        std::string name_;   ///< module name with underscores ("ui_sector")
        std::string label_;  ///< same with spaces ("ui sector")
    };

    /// Typed face of `UiInstancedPipelineCore`. `Instance` must be trivially copyable and match the shader's instance layout.
    template <typename Instance>
    class UiInstancedPipeline {
        static_assert(std::is_trivially_copyable_v<Instance>);

      public:
        using InstanceType = Instance;

        UiInstancedPipeline() noexcept = default;

        /// Creates the pipeline for `spec` (whose `instance_size` is filled in from `Instance`).
        [[nodiscard]] static Core::RendererExpected<UiInstancedPipeline> create(
            RHI::RhiDevice &device, RHI::Format color_format, bool enable_shader_disk_cache, UiInstancedPipelineSpec spec) {
            spec.instance_size = sizeof(Instance);
            auto core = UiInstancedPipelineCore::create(device, color_format, enable_shader_disk_cache, spec);
            if (!core) {
                return std::unexpected(core.error());
            }
            UiInstancedPipeline pipeline;
            pipeline.core_ = std::move(*core);
            return pipeline;
        }

        [[nodiscard]] Core::RendererResult prepare(RHI::RhiDevice &device, span<const Instance> instances,
                                                   span<const RHI::Rect2D> instance_scissors,
                                                   span<const u32> instance_paint_groups, UiInstancedFrameResources &resources,
                                                   vector<UiInstancedDrawBatch> &out_batches) {
            return core_.prepare(device, std::as_bytes(instances), instance_scissors, instance_paint_groups, resources, out_batches);
        }

        [[nodiscard]] Core::RendererResult draw(RHI::RenderPassEncoder &pass, span<const UiInstancedDrawBatch> batches,
                                                glm::vec2 viewport_size) {
            return core_.draw(pass, batches, viewport_size);
        }

        void destroy(RHI::RhiDevice &device) noexcept { core_.destroy(device); }

      private:
        UiInstancedPipelineCore core_;
    };

} // namespace SFT::UI
