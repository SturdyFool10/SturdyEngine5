#include <Foundation/Foundation.hpp>

#pragma region Imports
#include <expected>
#include <string>
#include <vector>
#pragma endregion

#include <Core/Core.hpp>
#include <WindowManager/WindowManager.hpp>
#include <RHI/RHI.hpp>
#include <Renderer/RendererModule.hpp>
#include <Renderer/ShaderTarget.hpp>

#include <tracy/Tracy.hpp>

using std::string;
using std::unexpected;
using std::vector;

namespace SFT::Renderer {

    /// Returns the current or globally available recover from device loss value.
    ///
    /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
    /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
    /// @note Error/status alternatives explicitly produced by this implementation include `GraphicsBackendErrorCode::DeviceLost`.
    Core::RendererResult Renderer::recover_from_device_loss() {
        ZoneScopedN("Renderer::recover_from_device_loss");
        if (recovering_from_device_loss_) {
            return Core::graphics_backend_error(Core::GraphicsBackendErrorCode::DeviceLost,
                                                "Renderer is already recovering from GPU device loss.");
        }
        return rebuild_backend_from_create_info(recovery_create_info_, "GPU device loss");
    }

    /// Performs the reconfigure backend operation for `Renderer` using the supplied arguments.
    ///
    /// @param create_info Description of the resource or operation to perform.
    ///
    /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
    /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
    /// @note Error/status alternatives explicitly produced by this implementation include `GraphicsBackendErrorCode::OperationFailed`.
    Core::RendererResult Renderer::reconfigure_backend(const Core::RendererCreateInfo &create_info) {
        ZoneScopedN("Renderer::reconfigure_backend");
        if (recovering_from_device_loss_) {
            return Core::graphics_backend_error(Core::GraphicsBackendErrorCode::OperationFailed,
                                                "Renderer is already rebuilding its graphics backend.");
        }
        return rebuild_backend_from_create_info(create_info, "runtime settings change");
    }

    /// Performs the rebuild backend from create info operation for `Renderer` using the supplied arguments.
    ///
    /// @param create_info Description of the resource or operation to perform.
    /// @param reason `reason` value used by the operation.
    ///
    /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
    /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
    /// @note Error/status alternatives explicitly produced by this implementation include `GraphicsBackendErrorCode::DeviceLost`, `GraphicsBackendErrorCode::InitializationFailed`.
    Core::RendererResult Renderer::rebuild_backend_from_create_info(const Core::RendererCreateInfo &create_info,
                                                                    const char *reason) {
        ZoneScopedN("Renderer::rebuild_backend_from_create_info");
        auto backend_operation = backend_operation_mutex_.lock();
        const auto notify = [this](Core::DeviceChangePhase phase, const char *why, bool rolled_back, UString message) {
            if (device_change_callback_) {
                device_change_callback_(Core::DeviceChangeNotice{.phase = phase,
                                                                 .reason = why,
                                                                 .generation = device_generation_,
                                                                 .rolled_back = rolled_back,
                                                                 .message = std::move(message)});
            }
        };
        // The device being replaced is still alive here: observers destroy whatever they built against it.
        notify(Core::DeviceChangePhase::Before, reason, false, {});

        // A failed replacement used to leave the renderer uninitialized (every later frame errored). Remember what
        // was running so a failure can put it back; this is what makes a live device switch safe to attempt.
        const Core::RendererCreateInfo previous = recovery_create_info_;
        const bool was_initialized = initialized_;
        Core::RendererResult attempted = rebuild_backend_attempt(create_info, reason, false);
        if (attempted.has_value()) {
            ++device_generation_;
            notify(Core::DeviceChangePhase::After, reason, false, {});
            return attempted;
        }

        // Every failure that tore the old device down leaves `initialized_` false; a refusal before any teardown
        // (nothing initialized, no window) leaves the old device running and needs no rollback.
        const bool can_roll_back = was_initialized && !initialized_ && previous.window != nullptr &&
                                   !window_surfaces_.lock()->empty();
        if (can_roll_back) {
            Foundation::log_warn("Graphics backend rebuild for {} failed ({}); restoring the previous device.", reason,
                                 attempted.error().message);
            Core::RendererResult restored = rebuild_backend_attempt(previous, "rollback after failed switch", true);
            if (restored.has_value()) {
                ++device_generation_;
                notify(Core::DeviceChangePhase::After, "rollback after failed switch", true, attempted.error().message);
                return unexpected(Core::GraphicsBackendError{
                    .code = attempted.error().code,
                    .message = attempted.error().message + " (the previous device was restored)",
                });
            }
            attempted = unexpected(Core::GraphicsBackendError{
                .code = attempted.error().code,
                .message = attempted.error().message + " (restoring the previous device also failed: " +
                           restored.error().message + ")",
            });
        }
        notify(Core::DeviceChangePhase::Failed, reason, false, attempted.error().message);
        return attempted;
    }

    /// One rebuild attempt; `rebuild_backend_from_create_info` wraps it with notification and rollback.
    Core::RendererResult Renderer::rebuild_backend_attempt(const Core::RendererCreateInfo &create_info,
                                                           const char *reason, bool allow_uninitialized) {
        ZoneScopedN("Renderer::rebuild_backend_attempt");
        if ((!initialized_ && !allow_uninitialized) || create_info.window == nullptr || window_surfaces_.lock()->empty()) {
            return Core::graphics_backend_error(Core::GraphicsBackendErrorCode::DeviceLost,
                                                "Cannot rebuild graphics backend before renderer initialization state is available.");
        }

        recovering_from_device_loss_ = true;

        // Every presentation-related handle a record holds -- the swapchain, its surface, any
        // outstanding presentation-completion fences, and anything queued in
        // retired_presentation_resources -- names an object on the *old* device. That device is
        // about to be replaced wholesale below, and while its own destructor will eventually free
        // everything it still owns, this destroys them explicitly first and while the old device
        // and window are both still alive, matching how a window's surface is torn down on close
        // (see WebGpuBackend::destroy_window_surface's own reasoning about Wayland ordering).
        //
        // What this replaces was narrower -- it only drained pending presents and destroyed each
        // record's swapchain -- and left `active_presentation_completion_fences` and
        // `retired_presentation_resources` untouched. Those are exactly the vectors
        // `invalidate_gpu_resource_handles_no_destroy` below does *not* clear (its own scope is
        // resources the new device's own construction implicitly discards), so their old handle
        // values survived into the new device with nothing there to interpret them: later polling
        // fed them to the new device's `wait_fences`, which correctly reported them unknown, on
        // every single frame forever because the poll loop that logs the warning never removes an
        // entry it failed to resolve.
        {
            auto guard = window_surfaces_.lock();
            for (auto &record_ptr : *guard) {
                destroy_rhi_presentation_resources(*record_ptr);
            }
        }
        invalidate_gpu_resource_handles_no_destroy();
        graphics_backend_.reset();
        graphics_backend_ = Core::create_engine_backend(create_info.backend);
        if (!graphics_backend_) {
            recovering_from_device_loss_ = false;
            initialized_ = false;
            return Core::graphics_backend_error(Core::GraphicsBackendErrorCode::InitializationFailed,
                                                string("Failed to create a replacement graphics backend for ") + reason + ".");
        }

        recovery_create_info_ = create_info;
        Core::RendererExpected<Core::RenderSurfaceHandle> primary = graphics_backend_->initialize(recovery_create_info_);
        if (!primary) {
            recovering_from_device_loss_ = false;
            initialized_ = false;
            return unexpected(Core::GraphicsBackendError{
                .code = primary.error().code,
                .message = UString{"Failed to reinitialize graphics backend for "} + reason + ": " + primary.error().message,
            });
        }

        {
            auto guard = window_surfaces_.lock();
            for (auto &record_ptr : *guard) {
                WindowSurfaceRecord &record = *record_ptr;
                record.rhi_surface = {};
                record.rhi_swapchain = {};
                record.async_queue_sync = {};
                record.depth_texture = {};
                record.depth_view = {};
                record.swapchain_extent = {};
                record.rhi_swapchain_dirty = true;
                if (record.primary) {
                    record.surface = *primary;
                    continue;
                }
                if (record.window == nullptr) {
                    continue;
                }

                Core::RendererExpected<Core::RenderSurfaceHandle> recreated =
                    graphics_backend_->create_window_surface(*record.window, record.desired_frames_in_flight);
                if (!recreated) {
                    recovering_from_device_loss_ = false;
                    initialized_ = false;
                    return unexpected(Core::GraphicsBackendError{
                        .code = recreated.error().code,
                        .message = UString{"Failed to recreate renderer window surface for "} + reason + ": " + recreated.error().message,
                    });
                }
                record.surface = *recreated;
            }
        }

        capabilities_ = graphics_backend_->capabilities();
        Core::RendererResult restored = restore_gpu_resources_after_recovery();
        recovering_from_device_loss_ = false;
        if (!restored.has_value()) {
            initialized_ = false;
            return restored;
        }

        initialized_ = true;
        return {};
    }

    /// Returns the current or globally available invalidate GPU resource handles no destroy value.
    ///
    /// @return Returns the current invalidate GPU resource handles no destroy value.
    /// @note This function does not throw exceptions.
    void Renderer::invalidate_gpu_resource_handles_no_destroy() noexcept {
        ZoneScopedN("Renderer::invalidate_gpu_resource_handles_no_destroy");


        vertex_arena_ = GeometryArena{.usage = vertex_arena_.usage};
        index_arena_ = GeometryArena{.usage = index_arena_.usage};
        reset_geometry_allocator();
        for (MeshResource &mesh : meshes_) {
            mesh.vertex_offset = 0;
            mesh.index_offset = 0;
            mesh.bottom_level_acceleration_structure = {};
            mesh.gpu_resident = false;
        }

        // Retired GPU objects belong to the device that is gone; there is nothing left to destroy.
        *retired_texture_gpu_.lock() = {};
        for (TextureResource &texture : textures_) {
            texture.texture = {};
            texture.view = {};
            texture.sampler = {};
        }


        invalidate_offscreen_render_targets_after_device_loss();

        for (MaterialTemplateResource &material_template : material_templates_) {
            material_template.vertex_module = {};
            material_template.fragment_module = {};
            material_template.depth_only_fragment_module = {};
            material_template.depth_only_fragment_entry_point.clear();
            material_template.has_depth_only_fragment = false;
            material_template.bind_group_layouts.clear();
            material_template.bind_group_layout_sets.clear();
            material_template.pipeline_layout = {};
        }


        material_pipeline_variants_.lock()->clear();
        depth_only_pipeline_variants_.lock()->clear();
        for (MaterialInstanceResource &material_instance : material_instances_) {
            for (MaterialInstanceFrame &frame : material_instance.frames) {
                frame.uniform_buffer = {};
                frame.bind_groups.clear();
                frame.uniform_dirty = true;
                frame.bind_groups_dirty = true;
            }
        }


        {
            auto guard = window_surfaces_.lock();
            for (auto &record : *guard) {
                record->frames_in_flight.clear();
                record->spectral_accumulation = {};
                record->scene_frame_resources.clear();
                record->hiz_pyramid = {};
            }
        }


        *shadow_lighting_.lock() = {};
        *gtao_.lock() = {};
        *deferred_msaa_.lock() = {};
        custom_post_process_resources_.lock()->clear();
        // The buffers the UI effects' data lives in (a gradient's stops, ...) belong to the old device too. Left in the cache, their handles were
        // handed out again by the new device, which did not know them: every frame with such an effect failed with "unknown buffer handle".
        {
            auto effect_storage = effect_storage_cache_.lock();
            effect_storage->entries.clear();
            effect_storage->tick = 0;
        }
        custom_compute_effect_resources_.lock()->clear();
        compute_kernels_.lock()->clear();
        *spectral_path_tracing_.lock() = {};
        *instance_cull_.lock() = {};
        instanced_pipeline_variants_.lock()->clear();
        reset_displacement_mesh_gpu_after_device_loss();
        {
            // Skinning buffers (including the previous-positions buffer every object-history bind group reads) name
            // objects on the old device; forget them without destroying and re-pose once the new device is up.
            auto skinning = skinning_.lock();
            for (auto &[_, skin] : skinning->skins) {
                skin.bind_buffer = {};
                skin.influence_buffer = {};
                skin.morph_offset_buffer = {};
                skin.morph_entry_buffer = {};
                skin.dirty = !skin.pending.empty();
            }
            for (RHI::BufferHandle &slot : skinning->joint_ring) slot = {};
            for (RHI::BufferHandle &slot : skinning->weight_ring) slot = {};
            skinning->dummy_buffer = {};
            skinning->previous_positions = {};
            skinning->previous_capacity_vertices = 0;
        }
        *object_history_.lock() = {};
        object_history_pipeline_variants_.lock()->clear();
        *hiz_build_.lock() = {};
        *atmosphere_lut_.lock() = {};

        frame_draws_.clear();
    }

    /// Returns the current or globally available restore GPU resources after recovery value.
    ///
    /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
    /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
    /// @note Error/status alternatives explicitly produced by this implementation include `GraphicsBackendErrorCode::OperationFailed`.
    Core::RendererResult Renderer::restore_gpu_resources_after_recovery() {
        ZoneScopedN("Renderer::restore_gpu_resources_after_recovery");
        for (MeshResource &mesh : meshes_) {
            if (!mesh.alive) {
                continue;
            }
            Core::RendererResult uploaded = try_upload_mesh(mesh);
            if (!uploaded.has_value()) {
                return uploaded;
            }
        }


        for (TextureResource &texture : textures_) {
            if (!texture.alive || !texture.owns_gpu_resources) {
                continue;
            }
            if (Core::RendererResult restored = create_owned_texture_gpu(texture); !restored.has_value()) {
                return restored;
            }
        }


        if (Core::RendererResult targets = restore_offscreen_render_targets_after_recovery();
            !targets.has_value()) {
            return targets;
        }


        material_pipeline_variants_.lock()->clear();
        for (MaterialTemplateResource &material_template : material_templates_) {
            if (!material_template.alive) {
                continue;
            }
            material_template.vertex_entry_point.clear();
            material_template.fragment_entry_point.clear();
            material_template.has_fragment = false;
            material_template.bind_group_layouts.clear();
            material_template.bind_group_layout_sets.clear();
            material_template.uniform_block_size = 0;
            material_template.uniform_set = 0;
            material_template.uniform_binding = 0;
            material_template.has_uniform_block = false;
            material_template.parameters.clear();
            material_template.texture_slots.clear();
            // Templates made from source dropped their compiler state after the first build, and the bytecode they
            // hold was generated for the *old* device's shader target (SPIR-V vs WGSL vs DXIL). Recompile from the
            // retained source against the new device before building.
            const Core::Slang::ShaderSource &retained_source = material_template.variant_cache.source();
            const bool from_source = !retained_source.path.empty() || !retained_source.source.empty();
            if (from_source) {
                Core::Slang::ShaderCompileOptions options = material_template.variant_cache.base_options();
                options.targets = shader_compile_targets_for_device(*rhi_device());
                Core::Slang::ShaderVariantCache rebuilt_cache{retained_source, std::move(options), {},
                                                              recovery_create_info_.enable_shader_disk_cache};
                auto base = rebuilt_cache.get_or_compile_base();
                if (!base) {
                    return Core::graphics_backend_error(Core::GraphicsBackendErrorCode::OperationFailed,
                                                        "Cannot recompile material template after backend rebuild: " +
                                                            base.error().message +
                                                            (base.error().diagnostics.empty() ? string{} : "\n" + base.error().diagnostics));
                }
                material_template.shader = *base;
                material_template.variant_cache = std::move(rebuilt_cache);
            }
            Core::RendererResult built = build_material_template_gpu(material_template, material_template.shader);
            if (!built.has_value()) {
                return built;
            }
            if (from_source) {
                material_template.shader.release_compiler_state();
                material_template.variant_cache.release_compiler_memory();
            }
        }

        for (MaterialInstanceResource &instance : material_instances_) {
            if (!instance.alive) {
                continue;
            }
            MaterialTemplateResource *tmpl = material_template(instance.material_template);
            if (tmpl == nullptr) {
                return Core::graphics_backend_error(Core::GraphicsBackendErrorCode::OperationFailed,
                                                    "Cannot restore material instance after backend rebuild: template is missing.");
            }
            const vector<byte> previous_uniforms = instance.uniform_values;
            const vector<MaterialTextureBinding> previous_textures = instance.textures;
            instance.frames.clear();
            Core::RendererResult initialized = initialize_material_instance_state(instance, *tmpl);
            if (!initialized.has_value()) {
                return initialized;
            }
            if (previous_uniforms.size() == instance.uniform_values.size()) {
                instance.uniform_values = previous_uniforms;
            }
            if (previous_textures.size() == instance.textures.size()) {
                instance.textures = previous_textures;
            }
            for (MaterialInstanceFrame &frame : instance.frames) {
                frame.uniform_dirty = true;
                frame.bind_groups_dirty = true;
            }
        }
        return {};
    }

} // namespace SFT::Renderer
