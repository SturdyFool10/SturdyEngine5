#include <Foundation/Foundation.hpp>

#pragma region Imports
#if defined(__clang__)
#pragma clang diagnostic ignored "-Wmissing-designated-field-initializers"
#endif
#include <algorithm>
#include <cstring>
#include <limits>
#include <string>
#include <string_view>
#pragma endregion

#include <Renderer/UI/UiInstancedPipeline.hpp>

#include <Renderer/ReflectionBinding.hpp>
#include <Renderer/RendererModule.hpp>
#include <Renderer/ShaderTarget.hpp>

using std::string;
using std::string_view;
using std::unexpected;

namespace SFT::UI {

    namespace {
        /// Destroys every bind group in `groups` and empties it.
        void destroy_bound_groups(RHI::RhiDevice &device, vector<UiInstancedDrawBatch::BoundGroup> &groups) noexcept {
            for (const UiInstancedDrawBatch::BoundGroup &group : groups) {
                if (group.handle) {
                    device.destroy_bind_group(group.handle);
                }
            }
            groups.clear();
        }
    } // namespace

    void UiInstancedFrameResources::destroy(RHI::RhiDevice &device) noexcept {
        destroy_bound_groups(device, bind_groups);
        if (instance_buffer) {
            device.destroy_buffer(instance_buffer);
        }
        *this = {};
    }

    namespace {
        namespace slang = Core::Slang;

        struct UiViewConstantsGpu {
            glm::vec2 viewport_size{0.0f};
            u32 instance_index_base = 0;
            u32 padding = 0;
        };

        [[nodiscard]] Core::GraphicsBackendError pipeline_error(UString message) {
            return Core::GraphicsBackendError{Core::GraphicsBackendErrorCode::OperationFailed, std::move(message)};
        }
    } // namespace

    Core::RendererExpected<UiInstancedPipelineCore> UiInstancedPipelineCore::create(
        RHI::RhiDevice &device, RHI::Format color_format, bool enable_shader_disk_cache, const UiInstancedPipelineSpec &spec) {
        const auto shader_target = Renderer::shader_target_for_device(device);
        if (!shader_target) {
            return unexpected(shader_target.error());
        }
        UiInstancedPipelineCore pipeline;
        pipeline.instance_size_ = spec.instance_size;
        pipeline.name_ = string(spec.module_name);
        pipeline.label_ = pipeline.name_;
        std::ranges::replace(pipeline.label_, '_', ' ');
        const string &name = pipeline.name_;
        const string &label = pipeline.label_;

        const slang::ShaderCompileOptions options{
            .targets = Renderer::shader_compile_targets_for_device(device),
            .entry_points = {
                slang::ShaderEntryPointRequest{.name = "vertexMain", .stage = slang::ShaderStage::Vertex},
                slang::ShaderEntryPointRequest{.name = "fragmentMain", .stage = slang::ShaderStage::Fragment},
            },
        };
        slang::ShaderVariantCache shader_cache{
            slang::ShaderSource::from_file(string(spec.shader_path), string(spec.module_name)),
            options,
            slang::ShaderCompiler{},
            enable_shader_disk_cache};
        auto shader = shader_cache.get_or_compile_base();
        if (!shader) {
            return unexpected(pipeline_error("compile " + name + " shader failed: " + shader.error().message + "\n" + shader.error().diagnostics));
        }

        const string vertex_label = label + " vertex module";
        auto vertex_module = Renderer::create_entry_point_module(device, *shader, *shader_target, "vertexMain", vertex_label.c_str());
        if (!vertex_module) {
            return unexpected(vertex_module.error());
        }
        pipeline.vertex_module_ = *vertex_module;

        const string fragment_label = label + " fragment module";
        auto fragment_module = Renderer::create_entry_point_module(device, *shader, *shader_target, "fragmentMain", fragment_label.c_str());
        if (!fragment_module) {
            pipeline.destroy(device);
            return unexpected(fragment_module.error());
        }
        pipeline.fragment_module_ = *fragment_module;

        const slang::ShaderReflection &reflection = shader->reflection();
        const RHI::ShaderStage stage_mask = Renderer::reflected_stage_mask(reflection);
        const vector<Renderer::GeneratedBindGroupLayout> generated = Renderer::generate_bind_group_layouts(reflection, stage_mask);
        if (generated.empty()) {
            pipeline.destroy(device);
            return unexpected(pipeline_error(name + " shader produced no bind-group layout."));
        }
        const string layout_label = label + " bind group layout";
        for (const Renderer::GeneratedBindGroupLayout &layout : generated) {
            auto handle = device.create_bind_group_layout(RHI::BindGroupLayoutDesc{
                .entries = span<const RHI::BindGroupLayoutEntry>{layout.entries.data(), layout.entries.size()},
                .label = layout_label.c_str(),
            });
            if (!handle) {
                pipeline.destroy(device);
                return unexpected(Renderer::graphics_error_from_rhi(handle.error(), ("create " + layout_label).c_str()));
            }
            pipeline.bind_group_layouts_.push_back(*handle);
            pipeline.bind_group_layout_sets_.push_back(layout.set);
        }

        const vector<Renderer::ReflectedResource> resources = Renderer::collect_resource_bindings(reflection);
        for (const Renderer::ReflectedResource &resource : resources) {
            if (resource.name != "instances") {
                continue;
            }
            const usize index = Renderer::bind_group_layout_index_for_set(pipeline.bind_group_layout_sets_, resource.set);
            if (index < pipeline.bind_group_layouts_.size()) {
                pipeline.instances_binding_ = ResourceBinding{.layout_index = index, .binding = resource.binding, .found = true};
                break;
            }
        }
        if (!pipeline.instances_binding_.found) {
            pipeline.destroy(device);
            return unexpected(pipeline_error(name + " shader reflection did not produce the expected instances binding."));
        }

        const vector<RHI::PushConstantRange> push_constant_ranges = Renderer::generate_push_constant_ranges(reflection, RHI::ShaderStage::Vertex);
        if (push_constant_ranges.empty()) {
            pipeline.destroy(device);
            return unexpected(pipeline_error(name + " shader reflection did not produce the expected viewConstants push-constant range."));
        }
        const string pipeline_layout_label = label + " pipeline layout";
        auto pipeline_layout = device.create_pipeline_layout(RHI::PipelineLayoutDesc{
            .bind_group_layouts = span<const RHI::BindGroupLayoutHandle>{pipeline.bind_group_layouts_.data(), pipeline.bind_group_layouts_.size()},
            .push_constant_ranges = span<const RHI::PushConstantRange>{push_constant_ranges.data(), push_constant_ranges.size()},
            .label = pipeline_layout_label.c_str(),
        });
        if (!pipeline_layout) {
            pipeline.destroy(device);
            return unexpected(Renderer::graphics_error_from_rhi(pipeline_layout.error(), ("create " + pipeline_layout_label).c_str()));
        }
        pipeline.pipeline_layout_ = *pipeline_layout;

        const RHI::ColorTargetState color_target{
            .format = color_format,
            .blend_enable = true,
            .color = RHI::BlendComponent{.src_factor = RHI::BlendFactor::SrcAlpha, .dst_factor = RHI::BlendFactor::OneMinusSrcAlpha, .op = RHI::BlendOp::Add},
            .alpha = RHI::BlendComponent{.src_factor = RHI::BlendFactor::One, .dst_factor = RHI::BlendFactor::OneMinusSrcAlpha, .op = RHI::BlendOp::Add},
            .write_mask = RHI::ColorWriteMask::All,
        };
        const string pipeline_label = label + " pipeline";
        const RHI::RenderPipelineDesc desc{
            .layout = pipeline.pipeline_layout_,
            .vertex = RHI::ShaderEntry{.module = pipeline.vertex_module_, .entry_point = "vertexMain", .stage = RHI::ShaderStage::Vertex},
            .fragment = RHI::ShaderEntry{.module = pipeline.fragment_module_, .entry_point = "fragmentMain", .stage = RHI::ShaderStage::Fragment},
            .vertex_buffers = {},
            .topology = RHI::PrimitiveTopology::TriangleList,
            .rasterization = RHI::RasterizationState{.cull_mode = RHI::CullMode::None},
            .depth_stencil = RHI::DepthStencilState{},
            .color_targets = span<const RHI::ColorTargetState>{&color_target, 1},
            .label = pipeline_label.c_str(),
        };
        auto rhi_pipeline = device.create_render_pipeline(desc);
        if (!rhi_pipeline) {
            pipeline.destroy(device);
            return unexpected(Renderer::graphics_error_from_rhi(rhi_pipeline.error(), ("create " + pipeline_label).c_str()));
        }
        pipeline.pipeline_ = *rhi_pipeline;

        return pipeline;
    }

    Core::RendererResult UiInstancedPipelineCore::prepare(RHI::RhiDevice &device, span<const std::byte> instance_bytes,
                                                          span<const RHI::Rect2D> instance_scissors,
                                                          span<const u32> instance_paint_groups, UiInstancedFrameResources &resources,
                                                          vector<UiInstancedDrawBatch> &out_batches) {
        out_batches.clear();
        const usize instance_count = instance_size_ == 0 ? 0 : instance_bytes.size() / instance_size_;
        if (instance_count != instance_scissors.size() || instance_count != instance_paint_groups.size()) {
            return Core::graphics_backend_error(Core::GraphicsBackendErrorCode::OperationFailed,
                                                "UiInstancedPipeline::prepare (" + name_ + "): instance/scissor/paint-group counts must match.");
        }
        if (instance_count == 0) {
            return {};
        }

        usize i = 0;
        while (i < instance_count) {
            usize j = i + 1;
            while (j < instance_count && Renderer::same_rect(instance_scissors[j], instance_scissors[i]) &&
                   instance_paint_groups[j] == instance_paint_groups[i]) {
                ++j;
            }
            out_batches.push_back(UiInstancedDrawBatch{
                .scissor = instance_scissors[i],
                .first_instance = static_cast<u32>(i),
                .instance_count = static_cast<u32>(j - i),
                .paint_group = instance_paint_groups[i],
            });
            i = j;
        }

        const u64 required_bytes = instance_bytes.size();
        bool buffer_replaced = false;
        if (!resources.instance_buffer || resources.instance_capacity_bytes < required_bytes) {
            u64 new_capacity = std::max<u64>(instance_size_ * 64u, resources.instance_capacity_bytes);
            while (new_capacity < required_bytes) {
                new_capacity = new_capacity > std::numeric_limits<u64>::max() / 2u ? required_bytes : new_capacity * 2u;
            }
            const string buffer_label = "persistent " + label_ + " instance buffer";
            auto replacement = device.create_buffer(RHI::BufferDesc{
                .size = new_capacity,
                .usage = RHI::BufferUsage::Storage,
                .memory = RHI::MemoryLocation::HostUpload,
                .label = buffer_label.c_str(),
            });
            if (!replacement) {
                out_batches.clear();
                return unexpected(Renderer::graphics_error_from_rhi(replacement.error(), ("create " + buffer_label).c_str()));
            }
            resources.destroy(device);
            resources.instance_buffer = *replacement;
            resources.instance_capacity_bytes = new_capacity;
            buffer_replaced = true;
        }

        const bool instances_unchanged = resources.uploaded_bytes.size() == instance_bytes.size() &&
            std::memcmp(resources.uploaded_bytes.data(), instance_bytes.data(), instance_bytes.size()) == 0;
        if (!instances_unchanged) {
            if (auto written = device.write_buffer(resources.instance_buffer, 0, instance_bytes); !written) {
                out_batches.clear();
                return unexpected(Renderer::graphics_error_from_rhi(written.error(), ("write " + label_ + " instance buffer").c_str()));
            }
            resources.uploaded_bytes.assign(instance_bytes.begin(), instance_bytes.end());
        }

        if (buffer_replaced || !resources.bind_groups_valid) {
            destroy_bound_groups(device, resources.bind_groups);

            // The shader declares a single resource, so one group over the layout the `instances` binding lives in suffices.
            const RHI::BindGroupEntry entry{
                .binding = instances_binding_.binding,
                .buffer = resources.instance_buffer,
                .offset = 0,
                .size = 0,
                .structure_stride = static_cast<u32>(instance_size_),
            };
            const string group_label = "persistent " + label_ + " bind group";
            auto bind_group = device.create_bind_group(RHI::BindGroupDesc{
                .layout = bind_group_layouts_[instances_binding_.layout_index],
                .entries = span<const RHI::BindGroupEntry>{&entry, 1},
                .label = group_label.c_str(),
            });
            if (!bind_group) {
                out_batches.clear();
                return unexpected(Renderer::graphics_error_from_rhi(bind_group.error(), ("create " + group_label).c_str()));
            }
            resources.bind_groups.push_back(UiInstancedDrawBatch::BoundGroup{
                .set = bind_group_layout_sets_[instances_binding_.layout_index],
                .handle = *bind_group,
            });
            resources.bind_groups_valid = true;
        }

        for (UiInstancedDrawBatch &batch : out_batches) {
            batch.instance_buffer = resources.instance_buffer;
            batch.bind_groups = resources.bind_groups;
        }
        return {};
    }

    Core::RendererResult UiInstancedPipelineCore::draw(RHI::RenderPassEncoder &pass, span<const UiInstancedDrawBatch> batches,
                                                       glm::vec2 viewport_size) {
        if (batches.empty()) {
            return {};
        }
        if (!pipeline_) {
            return Core::graphics_backend_error(Core::GraphicsBackendErrorCode::OperationFailed, "UI " + label_ + " pipeline was not created.");
        }

        pass.set_pipeline(pipeline_);

        for (const UiInstancedDrawBatch &batch : batches) {
            if (!batch.instance_buffer) {
                return Core::graphics_backend_error(Core::GraphicsBackendErrorCode::OperationFailed,
                                                    "UI " + label_ + " draw batch has no prepared instance buffer.");
            }
            pass.set_scissor(batch.scissor);
            for (const UiInstancedDrawBatch::BoundGroup &group : batch.bind_groups) {
                if (!group.handle) {
                    return Core::graphics_backend_error(Core::GraphicsBackendErrorCode::OperationFailed,
                                                        "UI " + label_ + " draw batch has an invalid persistent bind group.");
                }
                pass.set_bind_group(group.set, group.handle);
            }

            const UiViewConstantsGpu constants{
                .viewport_size = viewport_size,
                .instance_index_base = batch.first_instance,
            };
            pass.set_push_constants(RHI::ShaderStage::Vertex, 0,
                                    span<const std::byte>{reinterpret_cast<const std::byte *>(&constants), sizeof(constants)});

            pass.draw(RHI::DrawArgs{
                .vertex_count = 6,
                .instance_count = batch.instance_count,
                .first_vertex = 0,
                .first_instance = 0,
            });
        }
        return {};
    }

    void UiInstancedPipelineCore::destroy(RHI::RhiDevice &device) noexcept {
        if (pipeline_) {
            device.destroy_render_pipeline(pipeline_);
        }
        if (pipeline_layout_) {
            device.destroy_pipeline_layout(pipeline_layout_);
        }
        for (RHI::BindGroupLayoutHandle layout : bind_group_layouts_) {
            device.destroy_bind_group_layout(layout);
        }
        if (fragment_module_) {
            device.destroy_shader_module(fragment_module_);
        }
        if (vertex_module_) {
            device.destroy_shader_module(vertex_module_);
        }
        *this = UiInstancedPipelineCore{};
    }

} // namespace SFT::UI
