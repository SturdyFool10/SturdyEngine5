#include <Foundation/Foundation.hpp>
#include <Renderer/CullState.hpp>

#pragma region Imports
#if defined(__clang__)
#pragma clang diagnostic ignored "-Wmissing-designated-field-initializers"
#endif
#include <array>
#include <chrono>
#include <cstddef>
#include <cstring>
#include <expected>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>
#include <Async/Async.hpp>
#pragma endregion

#include <Renderer/RendererModule.hpp>
#include <Renderer/Scene.hpp>
#include <Renderer/ShaderTarget.hpp>
#include <Core/Core.hpp>
#include <RHI/RHI.hpp>

#include <tracy/Tracy.hpp>

using std::array;
using std::chrono::steady_clock;
using std::optional;
using std::span;
using std::string;
using std::string_view;
using std::unexpected;
using std::vector;

namespace SFT::Renderer {

    namespace {

        namespace slang = Core::Slang;

        /// Creates an error result describing the supplied material failure.
        ///
        /// @param message Text consumed by the operation.
        ///
        /// @return Returns the value produced by the operation.
        /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
        [[nodiscard]] Core::GraphicsBackendError material_error(string message) {
            return Core::GraphicsBackendError{Core::GraphicsBackendErrorCode::OperationFailed, std::move(message)};
        }


        /// Creates an error result describing the supplied material shader failure.
        ///
        /// @param error Error value describing the failure.
        /// @param operation `operation` value used by the operation.
        ///
        /// @return Returns the value produced by the operation.
        /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
        [[nodiscard]] Core::GraphicsBackendError material_shader_error(const slang::ShaderError &error, const char *operation) {
            string message = string(operation) + " failed: " + error.message;
            if (!error.diagnostics.empty()) {
                message += "\n";
                message += error.diagnostics;
            }
            return Core::GraphicsBackendError{Core::GraphicsBackendErrorCode::OperationFailed, std::move(message)};
        }


        /// Performs the material template layout compatible operation for `Renderer` using the supplied arguments.
        ///
        /// @param a `a` value used by the operation.
        /// @param b `b` value used by the operation.
        ///
        /// @return Returns the boolean result of the operation.
        /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
        [[nodiscard]] bool material_template_layout_compatible(const MaterialTemplateResource &a, const MaterialTemplateResource &b) {
            if (a.has_uniform_block != b.has_uniform_block || a.uniform_block_size != b.uniform_block_size ||
                a.uniform_set != b.uniform_set || a.uniform_binding != b.uniform_binding ||
                a.bind_group_layout_sets != b.bind_group_layout_sets ||
                a.parameters.size() != b.parameters.size() || a.texture_slots.size() != b.texture_slots.size()) {
                return false;
            }
            for (usize i = 0; i < a.parameters.size(); ++i) {
                if (a.parameters[i].name != b.parameters[i].name || a.parameters[i].offset != b.parameters[i].offset ||
                    a.parameters[i].size != b.parameters[i].size) {
                    return false;
                }
            }
            for (usize i = 0; i < a.texture_slots.size(); ++i) {
                if (a.texture_slots[i].name != b.texture_slots[i].name || a.texture_slots[i].set != b.texture_slots[i].set ||
                    a.texture_slots[i].binding != b.texture_slots[i].binding) {
                    return false;
                }
            }
            return true;
        }


        /// Performs the same shader file operation for `Renderer` using the supplied arguments.
        ///
        /// @param a `a` value used by the operation.
        /// @param b `b` value used by the operation.
        ///
        /// @return Returns the boolean result of the operation.
        /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
        [[nodiscard]] bool same_shader_file(std::string_view a, std::string_view b) {
            namespace fs = std::filesystem;
            std::error_code ec;
            if (!a.empty() && !b.empty() && fs::equivalent(fs::path{a}, fs::path{b}, ec) && !ec) {
                return true;
            }
            return !a.empty() && fs::path{a}.filename() == fs::path{b}.filename();
        }


        /// Performs the entry point names operation for `Renderer` using the supplied arguments.
        ///
        /// @param reflection `reflection` value used by the operation.
        /// @param stage `stage` value used by the operation.
        ///
        /// @return Returns the value produced by the operation.
        /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
        [[nodiscard]] vector<string> entry_point_names(const slang::ShaderReflection &reflection, slang::ShaderStage stage) {
            vector<string> names;
            for (const slang::ShaderEntryPointReflection &entry : reflection.entry_points) {
                if (entry.stage == stage) {
                    names.push_back(entry.name);
                }
            }
            return names;
        }


        /// Returns a human-readable name for the supplied entry point value.
        ///
        /// @param reflection `reflection` value used by the operation.
        /// @param stage `stage` value used by the operation.
        ///
        /// @return Returns an engaged optional containing the result on success; returns `std::nullopt` when no result can be produced.
        /// @note Normal inability to produce a value is represented by an empty optional.
        [[nodiscard]] optional<string> entry_point_name(const slang::ShaderReflection &reflection, slang::ShaderStage stage) {
            vector<string> names = entry_point_names(reflection, stage);
            if (names.empty()) {
                return std::nullopt;
            }
            return std::move(names.front());
        }


        struct UniformLocation {
            bool present = false;
            u32 set = 0;
            u32 binding = 0;
        };
        /// Finds uniform location in the available state.
        ///
        /// @param reflection `reflection` value used by the operation.
        ///
        /// @return Returns the located entry/position; the type-specific sentinel or empty state indicates that no match was found.
        /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
        [[nodiscard]] UniformLocation find_uniform_location(const slang::ShaderReflection &reflection) {
            if (reflection.global_constant_buffer_size == 0 ||
                reflection.global_constant_buffer_size == slang::shader_unbounded_size ||
                reflection.global_constant_buffer_size == slang::shader_unknown_size) {
                return {};
            }
            const u32 binding = reflection.global_constant_buffer_binding;
            for (const slang::ShaderDescriptorSetReflection &set : reflection.descriptor_sets) {
                for (const slang::ShaderDescriptorRangeReflection &range : set.ranges) {
                    if (range.type == slang::ShaderBindingType::ConstantBuffer && range.binding == binding) {
                        return UniformLocation{.present = true, .set = set.space, .binding = binding};
                    }
                }
            }
            return UniformLocation{.present = true, .set = 0, .binding = binding};
        }


        /// Returns the current or globally available geometry vertex attributes value.
        ///
        /// @return Returns the current geometry vertex attributes value.
        /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
        constexpr array<RHI::VertexAttribute, 5> geometry_vertex_attributes() {
            return {
                // Semantic name/index must match Shaders/gbuffer_geometry*.slang's VertexInput exactly;
                // Vulkan only reads shader_location, but D3D12's input layout is matched by name.
                RHI::VertexAttribute{.format = RHI::VertexFormat::Float32x3, .offset = offsetof(GeometryVertex, position), .shader_location = 0, .semantic_name = "POSITION", .semantic_index = 0},
                RHI::VertexAttribute{.format = RHI::VertexFormat::Float32x3, .offset = offsetof(GeometryVertex, normal), .shader_location = 1, .semantic_name = "NORMAL", .semantic_index = 0},
                RHI::VertexAttribute{.format = RHI::VertexFormat::Float32x2, .offset = offsetof(GeometryVertex, uv), .shader_location = 2, .semantic_name = "TEXCOORD", .semantic_index = 0},
                RHI::VertexAttribute{.format = RHI::VertexFormat::Float32x4, .offset = offsetof(GeometryVertex, color), .shader_location = 3, .semantic_name = "COLOR", .semantic_index = 0},
                RHI::VertexAttribute{.format = RHI::VertexFormat::Float32x4, .offset = offsetof(GeometryVertex, tangent), .shader_location = 4, .semantic_name = "TANGENT", .semantic_index = 0},
            };
        }

    } // namespace

    /// Builds material template GPU.
    ///
    /// @param resource `resource` value used by the operation.
    /// @param shader Shader used or affected by the operation.
    ///
    /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
    /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
    /// @note Error/status alternatives explicitly produced by this implementation include `GraphicsBackendErrorCode::OperationFailed`.
    Core::RendererResult Renderer::build_material_template_gpu(MaterialTemplateResource &resource,
                                                               const Core::Slang::Shader &shader) {
        ZoneScopedN("Renderer::build_material_template_gpu");
        RHI::RhiDevice *device = rhi_device();
        if (device == nullptr) {
            return unexpected(material_error("Cannot build a material template without an RHI device."));
        }
        if (!shader) {
            return unexpected(material_error("Cannot build a material template from an empty shader."));
        }
        const auto shader_target = shader_target_for_device(*device);
        if (!shader_target) return unexpected(shader_target.error());

        const slang::ShaderReflection &reflection = shader.reflection();


        const optional<string> vertex_name = entry_point_name(reflection, slang::ShaderStage::Vertex);
        if (!vertex_name) {
            return unexpected(material_error("Material shader has no vertex entry point."));
        }
        resource.vertex_entry_point = *vertex_name;
        auto vertex_code = shader.entry_point_code(resource.vertex_entry_point, shader_target->slang_target.format);
        if (!vertex_code) {
            return unexpected(material_error("Failed to generate material vertex bytecode: " + vertex_code.error().message));
        }
        auto vertex_module = device->create_shader_module(RHI::ShaderModuleDesc{
            .language = shader_target->module_language,
            .code = span<const std::byte>{vertex_code->bytes.data(), vertex_code->bytes.size()},
            .label = "material vertex module",
        });
        if (!vertex_module) {
            return unexpected(graphics_error_from_rhi(vertex_module.error(), "create material vertex module"));
        }
        resource.vertex_module = *vertex_module;

        if (const optional<string> fragment_name = entry_point_name(reflection, slang::ShaderStage::Fragment)) {
            resource.fragment_entry_point = *fragment_name;
            auto fragment_code = shader.entry_point_code(resource.fragment_entry_point, shader_target->slang_target.format);
            if (!fragment_code) {
                destroy_material_template_gpu(resource);
                return unexpected(material_error("Failed to generate material fragment bytecode: " + fragment_code.error().message));
            }
            auto fragment_module = device->create_shader_module(RHI::ShaderModuleDesc{
                .language = shader_target->module_language,
                .code = span<const std::byte>{fragment_code->bytes.data(), fragment_code->bytes.size()},
                .label = "material fragment module",
            });
            if (!fragment_module) {
                destroy_material_template_gpu(resource);
                return unexpected(graphics_error_from_rhi(fragment_module.error(), "create material fragment module"));
            }
            resource.fragment_module = *fragment_module;
            resource.has_fragment = true;

            const vector<string> fragment_names = entry_point_names(reflection, slang::ShaderStage::Fragment);
            if (fragment_names.size() > 1) {
                resource.depth_only_fragment_entry_point = fragment_names[1];
                auto depth_only_code = shader.entry_point_code(resource.depth_only_fragment_entry_point, shader_target->slang_target.format);
                if (!depth_only_code) {
                    destroy_material_template_gpu(resource);
                    return unexpected(material_error(
                        "Failed to generate material depth-only fragment bytecode: " + depth_only_code.error().message));
                }
                auto depth_only_module = device->create_shader_module(RHI::ShaderModuleDesc{
                    .language = shader_target->module_language,
                    .code = span<const std::byte>{depth_only_code->bytes.data(), depth_only_code->bytes.size()},
                    .label = "material depth-only fragment module",
                });
                if (!depth_only_module) {
                    destroy_material_template_gpu(resource);
                    return unexpected(graphics_error_from_rhi(depth_only_module.error(), "create material depth-only fragment module"));
                }
                resource.depth_only_fragment_module = *depth_only_module;
                resource.has_depth_only_fragment = true;
            }
        }


        RHI::ShaderStage visibility = reflected_stage_mask(reflection);
        // A displaced material may be drawn by the mesh-shader geometry path (displacement_mesh.slang), whose
        // task/mesh stages read the very same material bind group as the vertex path. Vulkan requires the
        // layout's stage flags to cover every stage that touches a binding, and the pipeline layout must be
        // the same for both paths, so grant the mesh stages up front when the device has them.
        if (displacement_mesh_geometry_supported()) {
            for (const ReflectedUniform &field : collect_uniform_fields(reflection)) {
                if (field.name == "displacement_height_scale") {
                    visibility |= RHI::ShaderStage::Task | RHI::ShaderStage::Mesh;
                    break;
                }
            }
        }
        vector<GeneratedBindGroupLayout> generated = generate_bind_group_layouts(reflection, visibility);
        for (const GeneratedBindGroupLayout &layout : generated) {
            auto handle = device->create_bind_group_layout(RHI::BindGroupLayoutDesc{
                .entries = span<const RHI::BindGroupLayoutEntry>{layout.entries.data(), layout.entries.size()},
                .label = "material bind group layout",
            });
            if (!handle) {
                destroy_material_template_gpu(resource);
                return unexpected(graphics_error_from_rhi(handle.error(), "create material bind group layout"));
            }
            resource.bind_group_layouts.push_back(*handle);
            resource.bind_group_layout_sets.push_back(layout.set);
        }


        const vector<RHI::PushConstantRange> scene_draw_constants = generate_push_constant_ranges(reflection, RHI::ShaderStage::Vertex);
        if (scene_draw_constants.empty()) {
            destroy_material_template_gpu(resource);
            return unexpected(Core::GraphicsBackendError{
                Core::GraphicsBackendErrorCode::OperationFailed,
                "material shader reflection did not produce the expected scene_draw push-constant range.",
            });
        }
        auto pipeline_layout = device->create_pipeline_layout(RHI::PipelineLayoutDesc{
            .bind_group_layouts = span<const RHI::BindGroupLayoutHandle>{resource.bind_group_layouts.data(), resource.bind_group_layouts.size()},
            .push_constant_ranges = span<const RHI::PushConstantRange>{scene_draw_constants.data(), scene_draw_constants.size()},
            .label = "material pipeline layout",
        });
        if (!pipeline_layout) {
            destroy_material_template_gpu(resource);
            return unexpected(graphics_error_from_rhi(pipeline_layout.error(), "create material pipeline layout"));
        }
        resource.pipeline_layout = *pipeline_layout;


        const UniformLocation uniform = find_uniform_location(reflection);
        if (uniform.present) {
            resource.has_uniform_block = true;
            resource.uniform_set = uniform.set;
            resource.uniform_binding = uniform.binding;
            resource.uniform_block_size = static_cast<u32>(reflection.global_constant_buffer_size);

            // `find_uniform_location` reflects the binding Slang assigned; `generate_bind_group_layouts`
            // may have moved it to a different `.binding` to resolve a collision with a texture (see
            // its comment on the global-constant-buffer block — this happens when a shader's separate
            // per-register-class D3D12 numbering coincidentally reuses a value this RHI's unified
            // binding index also uses for a texture). `prepare_material_frame` writes the uniform
            // buffer's `BindGroupEntry` at `resource.uniform_binding`, so it must match whatever
            // binding the actual layout ended up with, or that write lands in the texture's slot
            // instead and the texture's own entry is never populated.
            for (const GeneratedBindGroupLayout &layout : generated) {
                if (layout.set != uniform.set) {
                    continue;
                }
                for (const RHI::BindGroupLayoutEntry &entry : layout.entries) {
                    if (entry.type == RHI::BindingType::UniformBuffer && entry.shader_register == uniform.binding) {
                        resource.uniform_binding = entry.binding;
                        break;
                    }
                }
            }
        }
        for (const ReflectedUniform &field : collect_uniform_fields(reflection)) {
            MaterialParameter parameter{
                .name = field.name,
                .offset = static_cast<u32>(field.offset),
                .size = static_cast<u32>(field.size),
                .type = material_parameter_type_of(field),
            };
            parameter.default_bytes.assign(static_cast<usize>(field.size), std::byte{0});
            resource.parameters.push_back(std::move(parameter));
        }


        for (const ReflectedResource &binding : collect_resource_bindings(reflection)) {
            const bool is_texture = binding.type == RHI::BindingType::SampledTexture ||
                                    binding.type == RHI::BindingType::CombinedImageSampler ||
                                    binding.type == RHI::BindingType::StorageTexture;
            if (!is_texture) {
                continue;
            }
            resource.texture_slots.push_back(MaterialTextureSlot{
                .name = binding.name,
                .set = binding.set,
                .binding = binding.binding,
                .type = binding.type,
            });
        }

        return {};
    }

    /// Creates a material template from the supplied parameters.
    ///
    /// @param shader Shader used or affected by the operation.
    /// @param label `label` value used by the operation.
    ///
    /// @return Returns the value alternative on success; the error alternative describes why the operation failed.
    /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
    Core::RendererExpected<MaterialTemplateHandle> Renderer::create_material_template(
        const Core::Slang::Shader &shader, const char *label) {
        ZoneScopedN("Renderer::create_material_template");
        MaterialTemplateResource resource{};
        resource.handle = MaterialTemplateHandle{static_cast<u64>(material_templates_.size() + 1)};
        resource.label = label ? label : "";
        resource.shader = shader;

        if (Core::RendererResult built = build_material_template_gpu(resource, shader); !built) {
            destroy_material_template_gpu(resource);
            return unexpected(built.error());
        }

        resource.alive = true;
        Foundation::log_info("Material template '{}': {} set(s), {} parameter(s), {} texture slot(s), uniform block {} bytes.",
                             resource.label, resource.bind_group_layouts.size(), resource.parameters.size(),
                             resource.texture_slots.size(), resource.uniform_block_size);
        material_templates_.push_back(std::move(resource));
        return material_templates_.back().handle;
    }

    /// Creates a material template from source from the supplied parameters.
    ///
    /// @param source Source value or resource.
    /// @param options Configuration values controlling the operation.
    /// @param label `label` value used by the operation.
    ///
    /// @return Returns the value alternative on success; the error alternative describes why the operation failed.
    /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
    Core::RendererExpected<MaterialTemplateHandle> Renderer::create_material_template_from_source(
        const Core::Slang::ShaderSource &source, const Core::Slang::ShaderCompileOptions &options, const char *label) {
        ZoneScopedN("Renderer::create_material_template_from_source");
        if (rhi_device() == nullptr) {
            return unexpected(material_error("Cannot create a material template without an RHI device."));
        }

        RHI::RhiDevice *device = rhi_device();
        const auto shader_target = shader_target_for_device(*device);
        if (!shader_target) return unexpected(shader_target.error());


        slang::ShaderCompileOptions backend_options = options;
        backend_options.targets = shader_compile_targets_for_device(*device);


        slang::ShaderVariantCache variant_cache{source, std::move(backend_options), {}, recovery_create_info_.enable_shader_disk_cache};
        auto base = variant_cache.get_or_compile_base();
        if (!base) {
            return unexpected(material_shader_error(base.error(), "compile material template source"));
        }

        MaterialTemplateResource resource{};
        resource.handle = MaterialTemplateHandle{static_cast<u64>(material_templates_.size() + 1)};
        resource.label = label ? label : "";
        resource.shader = *base;
        resource.hot_reloadable = !source.path.empty();

        if (Core::RendererResult built = build_material_template_gpu(resource, resource.shader); !built) {
            destroy_material_template_gpu(resource);
            return unexpected(built.error());
        }


        resource.shader.release_compiler_state();
        variant_cache.release_compiler_memory();


        resource.variant_cache = std::move(variant_cache);

        resource.alive = true;
        Foundation::log_info("Material template '{}' (from '{}'): {} set(s), {} parameter(s), {} texture slot(s), uniform block {} bytes.",
                             resource.label, source.path.empty() ? source.module_name : source.path,
                             resource.bind_group_layouts.size(), resource.parameters.size(),
                             resource.texture_slots.size(), resource.uniform_block_size);
        material_templates_.push_back(std::move(resource));
        return material_templates_.back().handle;
    }

    /// Performs the reload material template operation for `Renderer` using the supplied arguments.
    ///
    /// @param handle Handle identifying the target object or resource.
    ///
    /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
    /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
    Core::RendererResult Renderer::reload_material_template(MaterialTemplateHandle handle, bool include_in_memory_sources) {
        ZoneScopedN("Renderer::reload_material_template");
        MaterialTemplateResource *tmpl = material_template(handle);
        if (tmpl == nullptr) {
            return unexpected(material_error("Cannot reload an unknown material template."));
        }
        if (!tmpl->hot_reloadable && !include_in_memory_sources) {
            return {};
        }
        if (rhi_device() == nullptr) {
            return unexpected(material_error("Cannot reload a material template without an RHI device."));
        }


        tmpl->variant_cache.invalidate();
        auto recompiled = tmpl->variant_cache.get_or_compile_base();
        if (!recompiled) {


            return unexpected(material_shader_error(recompiled.error(), "recompile material template on hot-reload"));
        }


        MaterialTemplateResource next{};
        next.shader = *recompiled;
        if (Core::RendererResult built = build_material_template_gpu(next, next.shader); !built) {
            destroy_material_template_gpu(next);
            return unexpected(built.error());
        }
        next.shader.release_compiler_state();
        tmpl->variant_cache.release_compiler_memory();


        wait_idle();
        // The mesh-shader path's pipeline layout embeds this template's set-0 layout, which is destroyed below.
        invalidate_displacement_mesh_gpu(tmpl->handle);

        const bool compatible = material_template_layout_compatible(*tmpl, next);


        destroy_material_template_gpu(*tmpl);
        tmpl->shader = std::move(next.shader);
        tmpl->vertex_module = next.vertex_module;
        tmpl->fragment_module = next.fragment_module;
        tmpl->vertex_entry_point = std::move(next.vertex_entry_point);
        tmpl->fragment_entry_point = std::move(next.fragment_entry_point);
        tmpl->has_fragment = next.has_fragment;
        tmpl->depth_only_fragment_module = next.depth_only_fragment_module;
        tmpl->depth_only_fragment_entry_point = std::move(next.depth_only_fragment_entry_point);
        tmpl->has_depth_only_fragment = next.has_depth_only_fragment;
        tmpl->bind_group_layouts = std::move(next.bind_group_layouts);
        tmpl->bind_group_layout_sets = std::move(next.bind_group_layout_sets);
        tmpl->pipeline_layout = next.pipeline_layout;
        tmpl->uniform_block_size = next.uniform_block_size;
        tmpl->uniform_set = next.uniform_set;
        tmpl->uniform_binding = next.uniform_binding;
        tmpl->has_uniform_block = next.has_uniform_block;
        tmpl->parameters = std::move(next.parameters);
        tmpl->texture_slots = std::move(next.texture_slots);


        const MaterialTemplateHandle template_handle = tmpl->handle;
        for (MaterialInstanceResource &instance : material_instances_) {
            if (!instance.alive || instance.material_template != template_handle) {
                continue;
            }
            MaterialTemplateResource *live = material_template(template_handle);
            ++instance.content_revision;
            if (compatible) {
                for (MaterialInstanceFrame &frame : instance.frames) {
                    frame.uniform_dirty = true;
                    frame.bind_groups_dirty = true;
                }
            } else {
                destroy_material_instance_gpu(instance);
                instance.uniform_values.clear();
                instance.textures.clear();
                instance.frames.clear();
                if (Core::RendererResult reseeded = initialize_material_instance_state(instance, *live); !reseeded) {
                    return reseeded;
                }
            }
        }

        Foundation::log_info("Hot-reloaded material template '{}' ({} reload).", tmpl->label,
                             compatible ? "compatible" : "layout-changed");
        return {};
    }

    /// Turns shader hot reload on or off and says where the shader sources are.
    void Renderer::set_shader_hot_reload(bool enabled, std::filesystem::path directory) {
        auto guard = shader_hot_reload_lock_.lock();
        shader_hot_reload_enabled_ = enabled;
        if (shader_hot_reload_directory_ != directory) {
            // A different directory needs a fresh watcher (it is made on the next poll).
            shader_hot_reload_directory_ = std::move(directory);
            shader_watcher_.reset();
        }
    }

    /// Polls shader hot reload for available work or state changes.
    ///
    /// @return Returns the current poll shader hot reload value.
    /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
    usize Renderer::poll_shader_hot_reload() {
        ZoneScopedN("Renderer::poll_shader_hot_reload");
        auto guard = shader_hot_reload_lock_.lock();
        if (!shader_hot_reload_enabled_) {
            return 0;
        }

        usize reloaded = 0;
        if (shader_hot_reload_poll_ && shader_hot_reload_poll_->is_done()) {
            ShaderHotReloadPollResult poll_result = shader_hot_reload_poll_->wait();
            shader_hot_reload_poll_.reset();
            shader_watcher_ = std::move(poll_result.watcher);

            for (const slang::ShaderChange &change : poll_result.changes) {
                for (MaterialTemplateResource &tmpl : material_templates_) {
                    if (!tmpl.alive || !tmpl.hot_reloadable) {
                        continue;
                    }
                    if (!same_shader_file(tmpl.variant_cache.source().path, change.path)) {
                        continue;
                    }
                    if (Core::RendererResult result = reload_material_template(tmpl.handle); result) {
                        ++reloaded;
                    } else {
                        Foundation::log_error("Shader hot-reload of '{}' failed: {}", change.path, result.error().message);
                    }
                }
            }
        }

        const steady_clock::time_point now = steady_clock::now();
        if (!shader_hot_reload_poll_ &&
            (next_shader_hot_reload_poll_ == steady_clock::time_point{} || now >= next_shader_hot_reload_poll_)) {
            next_shader_hot_reload_poll_ = now + std::chrono::milliseconds{250};
            auto watcher = shader_watcher_;
            shader_hot_reload_poll_ = Async::Scheduler::spawn([watcher = std::move(watcher), directory = shader_hot_reload_directory_]() mutable {
                ShaderHotReloadPollResult result{};
                result.watcher = std::move(watcher);
                if (!result.watcher) {

                    result.watcher = std::make_shared<slang::ShaderWatcher>(directory);
                }
                result.changes = result.watcher->poll();
                return result;
            });
        }

        return reloaded;
    }

    /// Resolves the material pipeline associated with the supplied key, handle, or resource.
    ///
    /// @param material_template `material_template` value used by the operation.
    /// @param color_formats Format used for the resource, render target, or conversion.
    /// @param depth_format Format used for the resource, render target, or conversion.
    /// @param standard_depth_test `standard_depth_test` value used by the operation.
    /// @param cull_mode Face-culling mode used for the pipeline variant.
    /// @param front_face Authored front-face winding used for the pipeline variant.
    /// @param samples `samples` value used by the operation.
    ///
    /// @return Returns the value alternative on success; the error alternative describes why the operation failed.
    /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
    Core::RendererExpected<RHI::RenderPipelineHandle> Renderer::material_pipeline_for(
        MaterialTemplateResource &material_template, span<const RHI::Format> color_formats, RHI::Format depth_format,
        bool standard_depth_test, RHI::CullMode cull_mode, RHI::FrontFace front_face,
        RHI::SampleCount samples) {
        ZoneScopedN("Renderer::material_pipeline_for");
        // Cull mode and front face are dynamic state of one pipeline where the device has it, and a variant per combination where not.
        const bool dynamic_cull = cull_state_is_dynamic(rhi_device());
        {
            const CullState baked = pipeline_cull_state(dynamic_cull, CullState{cull_mode, front_face});
            cull_mode = baked.cull_mode;
            front_face = baked.front_face;
        }
        if (color_formats.empty()) {
            return unexpected(material_error("Cannot build a material pipeline without at least one color target."));
        }


        auto variants_by_template = material_pipeline_variants_.lock();
        vector<MaterialPipelineVariant> &pipeline_variants = (*variants_by_template)[material_template.handle.value];
        for (const MaterialPipelineVariant &variant : pipeline_variants) {
            if (variant.depth_format == depth_format && variant.standard_depth_test == standard_depth_test &&
                variant.cull_mode == cull_mode && variant.front_face == front_face && variant.samples == samples &&
                variant.color_formats.size() == color_formats.size() &&
                std::equal(variant.color_formats.begin(), variant.color_formats.end(), color_formats.begin())) {
                return variant.pipeline;
            }
        }

        RHI::RhiDevice *device = rhi_device();
        if (device == nullptr) {
            return unexpected(material_error("Cannot build a material pipeline without an RHI device."));
        }

        const array<RHI::VertexAttribute, 5> attributes = geometry_vertex_attributes();
        const RHI::VertexBufferLayout vertex_layout{
            .stride = sizeof(GeometryVertex),
            .step_mode = RHI::VertexStepMode::Vertex,
            .attributes = span<const RHI::VertexAttribute>{attributes.data(), attributes.size()},
        };
        vector<RHI::ColorTargetState> color_targets;
        color_targets.reserve(color_formats.size());
        for (RHI::Format color_format : color_formats) {
            color_targets.push_back(RHI::ColorTargetState{.format = color_format, .blend_enable = false, .write_mask = RHI::ColorWriteMask::All});
        }
        RHI::DepthStencilState depth_stencil{};
        if (depth_format != RHI::Format::Undefined) {
            depth_stencil = standard_depth_test
                ? RHI::DepthStencilState{


                      .format = depth_format,
                      .depth_test_enable = true,
                      .depth_write_enable = true,
                      .depth_compare = RHI::CompareOp::Less,
                  }
                : RHI::DepthStencilState{
                      .format = depth_format,
                      .depth_test_enable = true,


                      .depth_write_enable = false,
                      .depth_compare = RHI::CompareOp::Equal,
                  };
        }

        RHI::RenderPipelineDesc desc{
            .layout = material_template.pipeline_layout,
            .vertex = RHI::ShaderEntry{.module = material_template.vertex_module, .entry_point = material_template.vertex_entry_point.c_str(), .stage = RHI::ShaderStage::Vertex},
            .fragment = material_template.has_fragment
                            ? RHI::ShaderEntry{.module = material_template.fragment_module, .entry_point = material_template.fragment_entry_point.c_str(), .stage = RHI::ShaderStage::Fragment}
                            : RHI::ShaderEntry{},
            .vertex_buffers = span<const RHI::VertexBufferLayout>{&vertex_layout, 1},
            .topology = RHI::PrimitiveTopology::TriangleList,


            .rasterization = RHI::RasterizationState{.cull_mode = cull_mode, .front_face = front_face, .cull_state_dynamic = dynamic_cull},
            .multisample = RHI::MultisampleState{.samples = samples},
            .depth_stencil = depth_stencil,
            .color_targets = span<const RHI::ColorTargetState>{color_targets.data(), color_targets.size()},
            .label = "material pipeline",
        };
        auto pipeline = device->create_render_pipeline(desc);
        if (!pipeline) {
            return unexpected(graphics_error_from_rhi(pipeline.error(), "create material pipeline"));
        }
        pipeline_variants.push_back(MaterialPipelineVariant{
            .color_formats = vector<RHI::Format>{color_formats.begin(), color_formats.end()},
            .depth_format = depth_format,
            .standard_depth_test = standard_depth_test,
            .cull_mode = cull_mode,
            .front_face = front_face,
            .samples = samples,
            .pipeline = *pipeline,
        });
        return *pipeline;
    }

    /// Resolves the depth only pipeline associated with the supplied key, handle, or resource.
    ///
    /// @param material_template `material_template` value used by the operation.
    /// @param depth_format Format used for the resource, render target, or conversion.
    /// @param shadow_map `shadow_map` value used by the operation.
    /// @param depth_bias `depth_bias` value used by the operation.
    /// @param slope_bias `slope_bias` value used by the operation.
    /// @param cull_mode Face-culling mode used for the pipeline variant.
    /// @param front_face Authored front-face winding used for the pipeline variant.
    /// @param samples `samples` value used by the operation.
    ///
    /// @return Returns the value alternative on success; the error alternative describes why the operation failed.
    /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
    Core::RendererExpected<RHI::RenderPipelineHandle> Renderer::depth_only_pipeline_for(
        MaterialTemplateResource &material_template, RHI::Format depth_format, bool shadow_map,
        f32 depth_bias, f32 slope_bias, RHI::CullMode cull_mode, RHI::FrontFace front_face,
        RHI::SampleCount samples) {
        ZoneScopedN("Renderer::depth_only_pipeline_for");
        // Cull mode and front face are dynamic state of one pipeline where the device has it, and a variant per combination where not.
        const bool dynamic_cull = cull_state_is_dynamic(rhi_device());
        {
            const CullState baked = pipeline_cull_state(dynamic_cull, CullState{cull_mode, front_face});
            cull_mode = baked.cull_mode;
            front_face = baked.front_face;
        }
        if (depth_format == RHI::Format::Undefined) {
            return unexpected(material_error("Cannot build a depth-only pipeline without a depth format."));
        }
        auto variants_by_template = depth_only_pipeline_variants_.lock();
        vector<DepthOnlyPipelineVariant> &pipeline_variants = (*variants_by_template)[material_template.handle.value];
        for (const DepthOnlyPipelineVariant &variant : pipeline_variants) {
            if (variant.depth_format == depth_format && variant.shadow_map == shadow_map &&
                variant.depth_bias == depth_bias && variant.slope_bias == slope_bias &&
                variant.cull_mode == cull_mode && variant.front_face == front_face && variant.samples == samples) {
                return variant.pipeline;
            }
        }

        RHI::RhiDevice *device = rhi_device();
        if (device == nullptr) {
            return unexpected(material_error("Cannot build a depth-only pipeline without an RHI device."));
        }

        const array<RHI::VertexAttribute, 5> attributes = geometry_vertex_attributes();
        const RHI::VertexBufferLayout vertex_layout{
            .stride = sizeof(GeometryVertex),
            .step_mode = RHI::VertexStepMode::Vertex,
            .attributes = span<const RHI::VertexAttribute>{attributes.data(), attributes.size()},
        };

        RHI::RenderPipelineDesc desc{
            .layout = material_template.pipeline_layout,
            .vertex = RHI::ShaderEntry{.module = material_template.vertex_module, .entry_point = material_template.vertex_entry_point.c_str(), .stage = RHI::ShaderStage::Vertex},


            .fragment = material_template.has_depth_only_fragment
                            ? RHI::ShaderEntry{.module = material_template.depth_only_fragment_module, .entry_point = material_template.depth_only_fragment_entry_point.c_str(), .stage = RHI::ShaderStage::Fragment}
                            : RHI::ShaderEntry{},
            .vertex_buffers = span<const RHI::VertexBufferLayout>{&vertex_layout, 1},
            .topology = RHI::PrimitiveTopology::TriangleList,
            .rasterization = shadow_map
                ? RHI::RasterizationState{
                      .cull_mode = cull_mode,
                      .front_face = front_face,
                      .cull_state_dynamic = dynamic_cull,
                      .depth_bias_constant = depth_bias,
                      .depth_bias_slope_scale = slope_bias,
                  }
                : RHI::RasterizationState{.cull_mode = cull_mode, .front_face = front_face, .cull_state_dynamic = dynamic_cull},
            .multisample = RHI::MultisampleState{.samples = samples},
            .depth_stencil = RHI::DepthStencilState{
                .format = depth_format,
                .depth_test_enable = true,
                .depth_write_enable = true,
                .depth_compare = RHI::CompareOp::Less,
            },
            .color_targets = {},
            .label = "material depth-only pipeline",
        };
        auto pipeline = device->create_render_pipeline(desc);
        if (!pipeline) {
            return unexpected(graphics_error_from_rhi(pipeline.error(), "create material depth-only pipeline"));
        }
        pipeline_variants.push_back(DepthOnlyPipelineVariant{
            .depth_format = depth_format,
            .shadow_map = shadow_map,
            .depth_bias = depth_bias,
            .slope_bias = slope_bias,
            .cull_mode = cull_mode,
            .front_face = front_face,
            .samples = samples,
            .pipeline = *pipeline,
        });
        return *pipeline;
    }

    /// Creates a material instance from the supplied parameters.
    ///
    /// @param material_template_handle Handle identifying the target object or resource.
    /// @param label `label` value used by the operation.
    ///
    /// @return Returns the value alternative on success; the error alternative describes why the operation failed.
    /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
    Core::RendererExpected<MaterialInstanceHandle> Renderer::create_material_instance(
        MaterialTemplateHandle material_template_handle, const char *label) {
        ZoneScopedN("Renderer::create_material_instance");
        MaterialTemplateResource *tmpl = material_template(material_template_handle);
        if (tmpl == nullptr) {
            return unexpected(material_error("Cannot create a material instance from an unknown template."));
        }
        if (rhi_device() == nullptr) {
            return unexpected(material_error("Cannot create a material instance without an RHI device."));
        }

        MaterialInstanceResource instance{};
        instance.handle = MaterialInstanceHandle{static_cast<u64>(material_instances_.size() + 1)};
        instance.material_template = material_template_handle;
        instance.label = label ? label : "";

        if (Core::RendererResult seeded = initialize_material_instance_state(instance, *tmpl); !seeded) {
            destroy_material_instance_gpu(instance);
            return unexpected(seeded.error());
        }

        instance.alive = true;
        material_instances_.push_back(std::move(instance));
        return material_instances_.back().handle;
    }

    /// Initializes material instance state for use.
    ///
    /// @param instance Instance used or affected by the operation.
    /// @param tmpl `tmpl` value used by the operation.
    ///
    /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
    /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
    Core::RendererResult Renderer::initialize_material_instance_state(MaterialInstanceResource &instance,
                                                                      MaterialTemplateResource &tmpl) {
        ZoneScopedN("Renderer::initialize_material_instance_state");
        RHI::RhiDevice *device = rhi_device();
        if (device == nullptr) {
            return unexpected(material_error("Cannot initialize a material instance without an RHI device."));
        }
        auto white = ensure_default_white_texture();
        if (!white) {
            return unexpected(white.error());
        }
        auto flat_normal = ensure_default_flat_normal_texture();
        if (!flat_normal) {
            return unexpected(flat_normal.error());
        }

        instance.uniform_values.assign(static_cast<usize>(tmpl.uniform_block_size), std::byte{0});
        for (const MaterialParameter &parameter : tmpl.parameters) {
            if (!parameter.default_bytes.empty() &&
                static_cast<u64>(parameter.offset) + parameter.default_bytes.size() <= instance.uniform_values.size()) {
                std::memcpy(instance.uniform_values.data() + parameter.offset,
                            parameter.default_bytes.data(), parameter.default_bytes.size());
            }
        }
        instance.textures.clear();
        for (const MaterialTextureSlot &slot : tmpl.texture_slots) {
            // A slot the material never binds still gets sampled, so its default has to be the
            // neutral value *for that slot's meaning*. White is neutral for a color or mask, but a
            // normal map is not read as a color: white unpacks to a tangent-plane direction at right
            // angles to the surface, so a material with no normal map — every built-in shape, and any
            // glTF material that omits one — would be lit as though its faces pointed sideways.
            const bool is_normal_map = slot.name.find("normal") != string::npos;
            instance.textures.push_back(
                MaterialTextureBinding{.binding = slot.binding,
                                       .texture = is_normal_map ? *flat_normal : *white});
        }


        const u32 frame_count = capabilities_.max_frames_in_flight;
        instance.frames.assign(frame_count, MaterialInstanceFrame{});
        for (MaterialInstanceFrame &frame : instance.frames) {
            if (tmpl.has_uniform_block && tmpl.uniform_block_size > 0) {
                auto ubo = device->create_buffer(RHI::BufferDesc{
                    .size = tmpl.uniform_block_size,
                    .usage = RHI::BufferUsage::Uniform,
                    .memory = RHI::MemoryLocation::HostUpload,
                    .label = "material instance UBO",
                });
                if (!ubo) {
                    return unexpected(graphics_error_from_rhi(ubo.error(), "create material instance UBO"));
                }
                frame.uniform_buffer = *ubo;
            }
            frame.uniform_dirty = true;
            frame.bind_groups_dirty = true;
        }
        return {};
    }

    /// Prepares material frame for a later operation.
    ///
    /// @param instance Instance used or affected by the operation.
    /// @param frame_slot Binding or storage slot addressed by the operation.
    ///
    /// @return Returns the value alternative on success; the error alternative describes why the operation failed.
    /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
    Core::RendererExpected<span<const RHI::BindGroupHandle>> Renderer::prepare_material_frame(
        MaterialInstanceResource &instance, u32 frame_slot) {
        ZoneScopedN("Renderer::prepare_material_frame");
        MaterialTemplateResource *tmpl = material_template(instance.material_template);
        if (tmpl == nullptr) {
            return unexpected(material_error("Material instance references an unknown template."));
        }
        RHI::RhiDevice *device = rhi_device();
        if (device == nullptr) {
            return unexpected(material_error("Cannot prepare a material frame without an RHI device."));
        }
        if (frame_slot >= instance.frames.size()) {
            return unexpected(material_error("Material frame slot out of range."));
        }


        auto material_frame_guard = material_frame_prepare_lock_.lock();
        MaterialInstanceFrame &frame = instance.frames[frame_slot];


        if (frame.uniform_dirty && frame.uniform_buffer && !instance.uniform_values.empty()) {
            if (auto written = device->write_buffer(frame.uniform_buffer, 0,
                                                    span<const std::byte>{instance.uniform_values.data(), instance.uniform_values.size()});
                !written) {
                return unexpected(graphics_error_from_rhi(written.error(), "upload material instance UBO"));
            }
            frame.uniform_dirty = false;
        }


        if (frame.bind_groups_dirty) {
            for (RHI::BindGroupHandle group : frame.bind_groups) {
                if (group) {
                    device->destroy_bind_group(group);
                }
            }
            frame.bind_groups.clear();

            for (usize set_index = 0; set_index < tmpl->bind_group_layouts.size(); ++set_index) {
                const u32 set = tmpl->bind_group_layout_sets[set_index];
                vector<RHI::BindGroupEntry> entries;

                if (tmpl->has_uniform_block && tmpl->uniform_set == set && frame.uniform_buffer) {
                    entries.push_back(RHI::BindGroupEntry{.binding = tmpl->uniform_binding, .buffer = frame.uniform_buffer});
                }
                for (const MaterialTextureSlot &slot : tmpl->texture_slots) {
                    if (slot.set != set) {
                        continue;
                    }
                    TextureHandle bound{};
                    for (const MaterialTextureBinding &binding : instance.textures) {
                        if (binding.binding == slot.binding) {
                            bound = binding.texture;
                            break;
                        }
                    }
                    const TextureResource *tex = texture(bound);
                    if (tex == nullptr) {
                        return unexpected(material_error("Material texture slot bound to a missing texture."));
                    }
                    entries.push_back(RHI::BindGroupEntry{
                        .binding = slot.binding,
                        .texture_view = tex->view,
                        .sampler = tex->sampler,
                    });
                }

                auto group = device->create_bind_group(RHI::BindGroupDesc{
                    .layout = tmpl->bind_group_layouts[set_index],
                    .entries = span<const RHI::BindGroupEntry>{entries.data(), entries.size()},
                    .label = "material bind group",
                });
                if (!group) {
                    return unexpected(graphics_error_from_rhi(group.error(), "create material bind group"));
                }
                frame.bind_groups.push_back(*group);
            }
            frame.bind_groups_dirty = false;
        }

        return span<const RHI::BindGroupHandle>{frame.bind_groups.data(), frame.bind_groups.size()};
    }

    /// Sets the material parameter for this `Renderer`.
    ///
    /// @param handle Handle identifying the target object or resource.
    /// @param name Name used to identify or label the target.
    /// @param value Value consumed by the operation.
    ///
    /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
    /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
    /// @note Error/status alternatives explicitly produced by this implementation include `GraphicsBackendErrorCode::OperationFailed`.
    Core::RendererResult Renderer::set_material_parameter(MaterialInstanceHandle handle, string_view name,
                                                          span<const std::byte> value) {
        ZoneScopedN("Renderer::set_material_parameter");
        MaterialInstanceResource *instance = material_instance(handle);
        if (instance == nullptr) {
            return Core::graphics_backend_error(Core::GraphicsBackendErrorCode::OperationFailed, "Unknown material instance.");
        }
        MaterialTemplateResource *tmpl = material_template(instance->material_template);
        if (tmpl == nullptr) {
            return Core::graphics_backend_error(Core::GraphicsBackendErrorCode::OperationFailed, "Material instance references an unknown template.");
        }
        for (const MaterialParameter &parameter : tmpl->parameters) {
            if (parameter.name != name) {
                continue;
            }
            if (value.size() != parameter.size) {
                return Core::graphics_backend_error(Core::GraphicsBackendErrorCode::OperationFailed,
                                                    "Material parameter value size does not match the reflected parameter.");
            }
            if (static_cast<u64>(parameter.offset) + value.size() > instance->uniform_values.size()) {
                return Core::graphics_backend_error(Core::GraphicsBackendErrorCode::OperationFailed,
                                                    "Material parameter write is out of the uniform block bounds.");
            }
            std::memcpy(instance->uniform_values.data() + parameter.offset, value.data(), value.size());
            ++instance->content_revision;
            for (MaterialInstanceFrame &frame : instance->frames) {
                frame.uniform_dirty = true;
            }
            return {};
        }
        return Core::graphics_backend_error(Core::GraphicsBackendErrorCode::OperationFailed,
                                            string("Material has no parameter named '") + string(name) + "'.");
    }

    /// Sets the material float for this `Renderer`.
    ///
    /// @param handle Handle identifying the target object or resource.
    /// @param name Name used to identify or label the target.
    /// @param value Value consumed by the operation.
    ///
    /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
    /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
    Core::RendererResult Renderer::set_material_float(MaterialInstanceHandle handle, string_view name, f32 value) {
        ZoneScopedN("Renderer::set_material_float");
        return set_material_parameter(handle, name, std::as_bytes(span<const f32>{&value, 1}));
    }

    /// Sets the material vec4 for this `Renderer`.
    ///
    /// @param handle Handle identifying the target object or resource.
    /// @param name Name used to identify or label the target.
    /// @param x `x` value used by the operation.
    /// @param y `y` value used by the operation.
    /// @param z `z` value used by the operation.
    /// @param w `w` value used by the operation.
    ///
    /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
    /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
    Core::RendererResult Renderer::set_material_vec4(MaterialInstanceHandle handle, string_view name,
                                                     f32 x, f32 y, f32 z, f32 w) {
        ZoneScopedN("Renderer::set_material_vec4");
        const array<f32, 4> v{x, y, z, w};
        return set_material_parameter(handle, name, std::as_bytes(span<const f32>{v.data(), v.size()}));
    }

    /// Sets the material texture for this `Renderer`.
    ///
    /// @param handle Handle identifying the target object or resource.
    /// @param slot Binding or storage slot addressed by the operation.
    /// @param texture_handle Texture used or affected by the operation.
    ///
    /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
    /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
    /// @note Error/status alternatives explicitly produced by this implementation include `GraphicsBackendErrorCode::OperationFailed`.
    Core::RendererResult Renderer::set_material_texture(MaterialInstanceHandle handle, string_view slot,
                                                        TextureHandle texture_handle) {
        ZoneScopedN("Renderer::set_material_texture");
        MaterialInstanceResource *instance = material_instance(handle);
        if (instance == nullptr) {
            return Core::graphics_backend_error(Core::GraphicsBackendErrorCode::OperationFailed, "Unknown material instance.");
        }
        MaterialTemplateResource *tmpl = material_template(instance->material_template);
        if (tmpl == nullptr) {
            return Core::graphics_backend_error(Core::GraphicsBackendErrorCode::OperationFailed, "Material instance references an unknown template.");
        }
        if (texture(texture_handle) == nullptr) {
            return Core::graphics_backend_error(Core::GraphicsBackendErrorCode::OperationFailed, "Material texture bind target does not exist.");
        }
        for (const MaterialTextureSlot &texture_slot : tmpl->texture_slots) {
            if (texture_slot.name != slot) {
                continue;
            }
            for (MaterialTextureBinding &binding : instance->textures) {
                if (binding.binding == texture_slot.binding) {
                    binding.texture = texture_handle;
                    ++instance->content_revision;
                    for (MaterialInstanceFrame &frame : instance->frames) {
                        frame.bind_groups_dirty = true;
                    }
                    return {};
                }
            }
        }
        return Core::graphics_backend_error(Core::GraphicsBackendErrorCode::OperationFailed,
                                            string("Material has no texture slot named '") + string(slot) + "'.");
    }

    /// Performs the material template operation for `Renderer` using the supplied arguments.
    ///
    /// @param handle Handle identifying the target object or resource.
    ///
    /// @return Returns a pointer to the requested object/resource, or `nullptr` when it is unavailable.
    /// @note Absence is represented by a null pointer rather than an exception.
    /// @note This function does not throw exceptions.
    MaterialTemplateResource *Renderer::material_template(MaterialTemplateHandle handle) noexcept {
        ZoneScopedN("Renderer::material_template");
        if (!handle || handle.value > material_templates_.size()) {
            return nullptr;
        }
        MaterialTemplateResource &resource = material_templates_[static_cast<usize>(handle.value - 1)];
        return resource.alive ? &resource : nullptr;
    }

    /// Performs the material template operation for `Renderer` using the supplied arguments.
    ///
    /// @param handle Handle identifying the target object or resource.
    ///
    /// @return Returns a pointer to the requested object/resource, or `nullptr` when it is unavailable.
    /// @note Absence is represented by a null pointer rather than an exception.
    /// @note This function does not throw exceptions.
    const MaterialTemplateResource *Renderer::material_template(MaterialTemplateHandle handle) const noexcept {
        ZoneScopedN("Renderer::material_template");
        if (!handle || handle.value > material_templates_.size()) {
            return nullptr;
        }
        const MaterialTemplateResource &resource = material_templates_[static_cast<usize>(handle.value - 1)];
        return resource.alive ? &resource : nullptr;
    }

    /// Performs the material instance operation for `Renderer` using the supplied arguments.
    ///
    /// @param handle Handle identifying the target object or resource.
    ///
    /// @return Returns a pointer to the requested object/resource, or `nullptr` when it is unavailable.
    /// @note Absence is represented by a null pointer rather than an exception.
    /// @note This function does not throw exceptions.
    MaterialInstanceResource *Renderer::material_instance(MaterialInstanceHandle handle) noexcept {
        ZoneScopedN("Renderer::material_instance");
        if (!handle || handle.value > material_instances_.size()) {
            return nullptr;
        }
        MaterialInstanceResource &resource = material_instances_[static_cast<usize>(handle.value - 1)];
        return resource.alive ? &resource : nullptr;
    }

    /// Performs the material instance operation for `Renderer` using the supplied arguments.
    ///
    /// @param handle Handle identifying the target object or resource.
    ///
    /// @return Returns a pointer to the requested object/resource, or `nullptr` when it is unavailable.
    /// @note Absence is represented by a null pointer rather than an exception.
    /// @note This function does not throw exceptions.
    const MaterialInstanceResource *Renderer::material_instance(MaterialInstanceHandle handle) const noexcept {
        ZoneScopedN("Renderer::material_instance");
        if (!handle || handle.value > material_instances_.size()) {
            return nullptr;
        }
        const MaterialInstanceResource &resource = material_instances_[static_cast<usize>(handle.value - 1)];
        return resource.alive ? &resource : nullptr;
    }

    /// Destroys the material template GPU identified by the supplied parameters.
    ///
    /// @param resource `resource` value used by the operation.
    ///
    /// @return Returns the value produced by the operation.
    /// @note This function does not throw exceptions.
    void Renderer::destroy_material_template_gpu(MaterialTemplateResource &resource) noexcept {
        ZoneScopedN("Renderer::destroy_material_template_gpu");
        RHI::RhiDevice *device = rhi_device();
        if (device == nullptr) {
            return;
        }


        {
            auto variants_by_template = material_pipeline_variants_.lock();
            if (auto entry = variants_by_template->find(resource.handle.value); entry != variants_by_template->end()) {
                for (const MaterialPipelineVariant &variant : entry->second) {
                    if (variant.pipeline) {
                        device->destroy_render_pipeline(variant.pipeline);
                    }
                }
                variants_by_template->erase(entry);
            }
        }
        {
            auto variants_by_template = depth_only_pipeline_variants_.lock();
            if (auto entry = variants_by_template->find(resource.handle.value); entry != variants_by_template->end()) {
                for (const DepthOnlyPipelineVariant &variant : entry->second) {
                    if (variant.pipeline) {
                        device->destroy_render_pipeline(variant.pipeline);
                    }
                }
                variants_by_template->erase(entry);
            }
        }
        if (resource.pipeline_layout) {
            device->destroy_pipeline_layout(resource.pipeline_layout);
        }
        for (RHI::BindGroupLayoutHandle layout : resource.bind_group_layouts) {
            device->destroy_bind_group_layout(layout);
        }
        if (resource.depth_only_fragment_module) {
            device->destroy_shader_module(resource.depth_only_fragment_module);
        }
        if (resource.fragment_module) {
            device->destroy_shader_module(resource.fragment_module);
        }
        if (resource.vertex_module) {
            device->destroy_shader_module(resource.vertex_module);
        }
    }

    /// Destroys the material instance GPU identified by the supplied parameters.
    ///
    /// @param resource `resource` value used by the operation.
    ///
    /// @return Returns the value produced by the operation.
    /// @note This function does not throw exceptions.
    void Renderer::destroy_material_instance_gpu(MaterialInstanceResource &resource) noexcept {
        ZoneScopedN("Renderer::destroy_material_instance_gpu");
        RHI::RhiDevice *device = rhi_device();
        if (device == nullptr) {
            return;
        }
        for (MaterialInstanceFrame &frame : resource.frames) {
            for (RHI::BindGroupHandle group : frame.bind_groups) {
                if (group) {
                    device->destroy_bind_group(group);
                }
            }
            if (frame.uniform_buffer) {
                device->destroy_buffer(frame.uniform_buffer);
            }
        }
    }

    /// Destroys the material template identified by the supplied parameters.
    ///
    /// @param handle Handle identifying the target object or resource.
    ///
    /// @return Returns the value produced by the operation.
    /// @note This function does not throw exceptions.
    void Renderer::destroy_material_template(MaterialTemplateHandle handle) noexcept {
        ZoneScopedN("Renderer::destroy_material_template");
        MaterialTemplateResource *resource = material_template(handle);
        if (resource == nullptr) {
            return;
        }
        // The mesh-shader displacement path's pipeline layout references this template's set-0 layout.
        disable_displacement_mesh_geometry(handle);
        destroy_material_template_gpu(*resource);
        *resource = {};
    }

    /// Destroys the material instance identified by the supplied parameters.
    ///
    /// @param handle Handle identifying the target object or resource.
    ///
    /// @return Returns the value produced by the operation.
    /// @note This function does not throw exceptions.
    void Renderer::destroy_material_instance(MaterialInstanceHandle handle) noexcept {
        ZoneScopedN("Renderer::destroy_material_instance");
        MaterialInstanceResource *resource = material_instance(handle);
        if (resource == nullptr) {
            return;
        }
        destroy_material_instance_gpu(*resource);
        *resource = {};
    }

} // namespace SFT::Renderer
