#include <Foundation/Foundation.hpp>

#pragma region Imports
#include <algorithm>
#include <limits>
#include <array>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <expected>
#include <format>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>
#include <glm/geometric.hpp>
#include <glm/mat4x4.hpp>
#include <glm/vec2.hpp>
#include <glm/vec3.hpp>
#include <glm/vec4.hpp>
#pragma endregion

#include <Renderer/RendererModule.hpp>
#include <Renderer/ToneMapping.hpp>
#include <Renderer/Scene.hpp>
#include <Renderer/RenderGraph.hpp>
#include <Core/Core.hpp>
#include <RHI/RHI.hpp>
#include <WindowManager/WindowManager.hpp>

#include <tracy/Tracy.hpp>

using std::array;
using std::chrono::duration;
using std::chrono::steady_clock;
using std::optional;
using std::pair;
using std::span;
using std::string;
using std::unexpected;
using std::unordered_map;
using std::vector;

namespace SFT::Renderer {

    namespace {

        constexpr f64 renderer_stage_hitch_threshold_seconds = 0.050;


        constexpr usize retired_swapchain_flush_threshold = 6;


        constexpr u32 kPregraphGpuTimingQueryCount = 4u;

        /// Resolves the front-face convention after applying a model transform.
        ///
        /// @param authored_front_face Front-face winding authored for the untransformed mesh.
        /// @param world_transform Transform applied to the mesh.
        ///
        /// @return Returns the winding that remains front-facing after the transform.
        /// @note A transform with a negative determinant mirrors geometry and therefore reverses winding.
        [[nodiscard]] RHI::FrontFace transformed_front_face(
            RHI::FrontFace authored_front_face, const glm::mat4 &world_transform) noexcept {
            const glm::vec3 x{world_transform[0]};
            const glm::vec3 y{world_transform[1]};
            const glm::vec3 z{world_transform[2]};
            const bool reverses_winding = glm::dot(glm::cross(x, y), z) < 0.0f;
            if (!reverses_winding) {
                return authored_front_face;
            }
            return authored_front_face == RHI::FrontFace::CounterClockwise
                       ? RHI::FrontFace::Clockwise
                       : RHI::FrontFace::CounterClockwise;
        }

        class ScopedRendererStageTimer {
          public:
            /// Constructs a `ScopedRendererStageTimer` from the supplied initialization values.
            ///
            /// @param stage `stage` value used by the operation.
            ///
            /// @note This function does not throw exceptions.
            explicit ScopedRendererStageTimer(const char *stage) noexcept
                : stage_(stage), start_(steady_clock::now()) {}


            /// Constructs a `ScopedRendererStageTimer` from the supplied initialization values.
            ///
            /// @param stage `stage` value used by the operation.
            /// @param accumulate_into `accumulate_into` value used by the operation.
            ///
            /// @note This function does not throw exceptions.
            ScopedRendererStageTimer(const char *stage, vector<pair<string, f64>> *accumulate_into) noexcept
                : stage_(stage), start_(steady_clock::now()), accumulate_into_(accumulate_into) {}

            /// Destroys the `ScopedRendererStageTimer` and releases resources owned by it.
            ///
            /// @note This function does not throw exceptions.
            ~ScopedRendererStageTimer() noexcept {
                const f64 seconds = duration<f64>(steady_clock::now() - start_).count();
                if (seconds >= renderer_stage_hitch_threshold_seconds) {
                    Foundation::log_warn("Renderer stage '{}' took {}", stage_, Foundation::human_readable_time(seconds));
                }
                if (accumulate_into_ != nullptr) {
                    accumulate_into_->emplace_back(string{stage_}, seconds * 1000.0);
                }
            }

          private:
            const char *stage_;
            steady_clock::time_point start_;
            vector<pair<string, f64>> *accumulate_into_ = nullptr;
        };


        /// Renders graph pass timing category using the current rendering state.
        ///
        /// @param label `label` value used by the operation.
        ///
        /// @return Returns the value produced by the operation.
        /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
        [[nodiscard]] UString render_graph_pass_timing_category(const ustr &label) {
            UString category{label};
            const usize digit = category.find_first_of(UString{"0123456789"_ustr});
            if (digit != UString::npos) {
                category.erase(digit);
            }
            while (!category.empty() && category.back() == U' ') {
                category.pop_back();
            }
            return category;
        }

        /// Performs the snapshot timings operation for `Renderer` using the supplied arguments.
        ///
        /// @param timings `timings` value used by the operation.
        ///
        /// @return Returns the value produced by the operation.
        /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
        [[nodiscard]] vector<pair<string, f64>> snapshot_timings(const vector<pair<UString, f64>> &timings) {
            vector<pair<string, f64>> snapshot;
            snapshot.reserve(timings.size());
            for (const auto &[label, milliseconds] : timings) {
                snapshot.emplace_back(label.cpp_string(), milliseconds);
            }
            return snapshot;
        }

        /// Performs the framebuffer extent operation for `Renderer` using the supplied arguments.
        ///
        /// @param window Window used or affected by the operation.
        ///
        /// @return Returns the value produced by the operation.
        /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
        [[nodiscard]] Core::Extent2D framebuffer_extent(WindowManager::Window &window) {
            if (auto size = window.framebuffer_size()) {
                return *size;
            }
            return {};
        }


        /// Performs the HDR presentation format operation for `Renderer` using the supplied arguments.
        ///
        /// @param presentation `presentation` value used by the operation.
        ///
        /// @return Returns the value produced by the operation.
        /// @note This function does not throw exceptions.
        [[nodiscard]] RHI::Format hdr_presentation_format(const Core::PresentationSettings &presentation, bool webgpu_backend) noexcept {
            // Dawn's native surfaces take 8-bit formats only unless color management is chained at surface creation, which
            // this backend does not do yet: asking for RGB10A2/RGBA16F here would give a swapchain the display path cannot
            // encode for, so HDR is unavailable on WebGPU and the frame stays SDR.
            if (webgpu_backend || !static_cast<bool>(presentation.hdr_enabled)) {
                return RHI::Format::BGRA8UnormSrgb;
            }
#if defined(STURDY_PLATFORM_WEB)
            // GPUCanvasContext.configure() only accepts "bgra8unorm"/"rgba8unorm"/"rgba16float" as
            // a canvas's base format -- there is no browser equivalent of a 10-bit HDR10/PQ/HLG
            // swapchain format at all (unlike Vulkan/D3D12, which accept RGB10A2Unorm directly).
            // scRGB linear (RGBA16Float) is the only HDR path the web platform actually exposes, so
            // every HDR mode maps to it here regardless of what was requested; requesting
            // RGB10A2Unorm throws "is not a supported context format" and aborts the module.
            return RHI::Format::RGBA16Float;
#else
            switch (presentation.effective_hdr_color_space()) {

                case Core::HdrColorSpaceMode::ScrgbLinear: return RHI::Format::RGBA16Float;


                case Core::HdrColorSpaceMode::Hdr10St2084:
                case Core::HdrColorSpaceMode::Hdr10Hlg:
                case Core::HdrColorSpaceMode::DolbyVision:
                default: return RHI::Format::RGB10A2Unorm;
            }
#endif
        }

        /// Performs the HDR presentation color space operation for `Renderer` using the supplied arguments.
        ///
        /// @param presentation `presentation` value used by the operation.
        ///
        /// @return Returns the value produced by the operation.
        /// @note This function does not throw exceptions.
        [[nodiscard]] RHI::ColorSpace hdr_presentation_color_space(const Core::PresentationSettings &presentation, bool webgpu_backend) noexcept {
            if (webgpu_backend || !static_cast<bool>(presentation.hdr_enabled)) {
                return RHI::ColorSpace::SrgbNonlinear;
            }
#if defined(STURDY_PLATFORM_WEB)
            // Mirrors hdr_presentation_format() above: the web platform only ever gets scRGB linear.
            return RHI::ColorSpace::ScrgbLinear;
#else
            switch (presentation.effective_hdr_color_space()) {
                case Core::HdrColorSpaceMode::ScrgbLinear: return RHI::ColorSpace::ScrgbLinear;
                case Core::HdrColorSpaceMode::Hdr10Hlg: return RHI::ColorSpace::Hdr10Hlg;
                case Core::HdrColorSpaceMode::DolbyVision: return RHI::ColorSpace::DolbyVision;
                case Core::HdrColorSpaceMode::Hdr10St2084:
                default: return RHI::ColorSpace::Hdr10St2084;
            }
#endif
        }

        /// Returns a human-readable name for the supplied HDR color space value.
        ///
        /// @param mode Mode controlling how the operation is performed.
        ///
        /// @return Returns a pointer to a static null-terminated label; the returned pointer is not owned by the caller.
        /// @note This function does not throw exceptions.
        [[nodiscard]] const char *hdr_color_space_name(Core::HdrColorSpaceMode mode) noexcept {
            switch (mode) {
                case Core::HdrColorSpaceMode::Hdr10St2084: return "HDR10 (ST2084/PQ)";
                case Core::HdrColorSpaceMode::ScrgbLinear: return "scRGB linear";
                case Core::HdrColorSpaceMode::Hdr10Hlg: return "HLG";
                case Core::HdrColorSpaceMode::DolbyVision: return "Dolby Vision (best-effort)";
            }
            return "unknown";
        }

        /// Performs the graphics error from shader operation for `Renderer` using the supplied arguments.
        ///
        /// @param error Error value describing the failure.
        /// @param operation `operation` value used by the operation.
        ///
        /// @return Returns the value produced by the operation.
        /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
        [[maybe_unused]] [[nodiscard]] Core::GraphicsBackendError graphics_error_from_shader(const Core::Slang::ShaderError &error,
                                                                                            const char *operation) {
            UString message = UString{operation} + " failed: " + error.message;
            if (!error.diagnostics.empty()) {
                message += "\n";
                message += error.diagnostics;
            }
            return Core::GraphicsBackendError{Core::GraphicsBackendErrorCode::OperationFailed, std::move(message)};
        }

    } // namespace

    /// Constructs a `Renderer` in its default state.
    ///
    /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
    Renderer::Renderer() { register_builtin_frame_features(); }

    /// Destroys the `Renderer` and releases resources owned by it.
    ///
    /// @note Destruction does not return a failure status; resource-release failures are handled by the operations performed during teardown.
    Renderer::~Renderer() {
        ZoneScopedN("Renderer::~Renderer");
        wait_idle();
        destroy_all_resources();
    }

    /// Initializes the `Renderer` for use.
    ///
    /// @param create_info Description of the resource or operation to perform.
    ///
    /// @return Returns the value alternative on success; the error alternative describes why the operation failed.
    /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
    /// @note Error/status alternatives explicitly produced by this implementation include `GraphicsBackendErrorCode::OperationFailed`, `GraphicsBackendErrorCode::InitializationFailed`.
    Core::RendererExpected<Core::RenderSurfaceHandle> Renderer::initialize(
        const Core::RendererCreateInfo &create_info) {
        ZoneScopedN("Renderer::initialize");
        SFT_TRACE_SCOPE("Renderer::initialize");
        if (initialized_) {
            return unexpected(Core::GraphicsBackendError{Core::GraphicsBackendErrorCode::OperationFailed,
                                                        "Renderer is already initialized."});
        }
        if (!graphics_backend_) {
            graphics_backend_ = Core::create_engine_backend(create_info.backend);
        }
        if (!graphics_backend_) {
            return unexpected(Core::GraphicsBackendError{Core::GraphicsBackendErrorCode::InitializationFailed,
                                                        "No graphics backend is available."});
        }

        auto surface = graphics_backend_->initialize(create_info);
        if (!surface) {
            return unexpected(surface.error());
        }

        initialized_ = true;
        recovery_create_info_ = create_info;
        {
            auto guard = window_surfaces_.lock();
            guard->clear();
            guard->push_back(std::make_unique<WindowSurfaceRecord>(WindowSurfaceRecord{
                .window = create_info.window,
                .surface = *surface,
                .desired_frames_in_flight = create_info.features.desired_frames_in_flight,
                .presentation = create_info.features.presentation,
                .primary = true,
                .frames_in_flight = {},
            }));
        }
        capabilities_ = graphics_backend_->capabilities();

        if (create_info.window != nullptr) {
            WindowSurfaceRecord *record = window_surface(*surface);
            Core::RendererResult rhi_resources = record != nullptr
                ? ensure_rhi_presentation_resources(*record)
                : Core::graphics_backend_error(Core::GraphicsBackendErrorCode::OperationFailed,
                                               "Primary window surface vanished immediately after registration.");
            if (!rhi_resources.has_value()) {
                destroy_window_surface(*surface);
                initialized_ = false;
                return unexpected(rhi_resources.error());
            }
        }
        return *surface;
    }


    /// Submits draw.
    ///
    /// @param mesh_handle Handle identifying the target object or resource.
    /// @param material_handle Handle identifying the target object or resource.
    ///
    /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
    /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
    /// @note Error/status alternatives explicitly produced by this implementation include `GraphicsBackendErrorCode::OperationFailed`.
    Core::RendererResult Renderer::submit_draw(MeshHandle mesh_handle, MaterialInstanceHandle material_handle) {
        ZoneScopedN("Renderer::submit_draw");
        const MeshResource *mesh_resource = mesh(mesh_handle);
        if (mesh_resource == nullptr) {
            return Core::graphics_backend_error(Core::GraphicsBackendErrorCode::OperationFailed,
                                                "Cannot submit a draw for an unknown mesh.");
        }
        if (material_instance(material_handle) == nullptr) {
            return Core::graphics_backend_error(Core::GraphicsBackendErrorCode::OperationFailed,
                                                "Cannot submit a draw for an unknown material instance.");
        }
        frame_draws_.push_back(RenderItem{
            .mesh = mesh_handle,
            .material = material_handle,
            .world_bounds_center = mesh_resource->bounds_center,
            .world_bounds_radius = mesh_resource->bounds_radius,
        });
        return {};
    }

    /// Renders frame using the current rendering state.
    ///
    /// @param desc Description of the resource or operation to perform.
    ///
    /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
    /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
    /// @note Error/status alternatives explicitly produced by this implementation include `GraphicsBackendErrorCode::OperationFailed`.
    void Renderer::queue_view(RenderFrameDesc desc) { queued_views_.lock()->push_back(std::move(desc)); }

    usize Renderer::queued_view_count() const { return queued_views_.lock()->size(); }

    Core::RendererResult Renderer::render_queued_views() {
        // A queued view is itself a frame; it must not drain the queue again (views queued while one renders wait for the next call).
        thread_local bool draining = false;
        if (draining) {
            return {};
        }
        std::vector<RenderFrameDesc> views;
        {
            auto queue = queued_views_.lock();
            views.swap(*queue);
        }
        if (views.empty()) {
            return {};
        }
        draining = true;
        struct Reset {
            ~Reset() { draining = false; }
        } reset;
        for (const RenderFrameDesc &view : views) {
            // A queued view is an embedded picture (a model viewer) riding in someone else's frame. When it cannot be drawn (its
            // model was unloaded after it was queued, say) it is skipped and reported, so the frame that drained it still renders.
            if (Core::RendererResult rendered = render_frame(view); !rendered.has_value()) {
                SFT_LOG_WARN_THROTTLED(2000, "Queued view '{}' was skipped: {}", view.view.debug_label.cpp_string(),
                                       rendered.error().message);
            }
        }
        return {};
    }

    Core::RendererResult Renderer::render_frame(const RenderFrameDesc &desc) {
        ZoneScopedN("Renderer::render_frame");
        SFT_TRACE_SCOPE("Renderer::render_frame");

        if (Core::RendererResult queued = render_queued_views(); !queued.has_value()) {
            return queued;
        }

        poll_shader_hot_reload();

        FrameSubmission submission{};
        submission.frame_index = desc.frame.frame_index;
        submission.camera = desc.view.camera;
        submission.lighting = desc.view.lighting;
        submission.deferred_formats = desc.view.deferred_formats;
        submission.render_graph = desc.view.render_graph;
        if (!submission.render_graph.render_scene) {
            submission.render_graph.spectral_path_tracing.mode = SpectralRenderMode::RasterDeferred;
        }
        submission.offscreen_target = desc.offscreen_target;
        refresh_displaced_materials(desc.view.camera.world_position);
        {
            const std::shared_ptr<const SpaceModel> space = *space_model_.lock();
            if (space->camera_payload) {
                const CameraPayload payload = space->camera_payload(desc.view.camera);
                submission.view_projection = payload.view_projection;
                submission.inverse_view_projection = payload.inverse_view_projection;
            } else {
                submission.view_projection = desc.view.camera.projection * desc.view.camera.view;
                submission.inverse_view_projection = glm::inverse(submission.view_projection);
            }
        }
        submission.debug_label = desc.view.debug_label;

        {
            ScopedRendererStageTimer timer{"extract render items",
                                           desc.view.render_graph.frame.frame_timings ? &submission.pre_dispatch_stage_timings_ms : nullptr};
            submission.draws.reserve(desc.view.renderables.size());
            for (const SceneRenderable &renderable : desc.view.renderables) {
                if ((renderable.visibility_mask & desc.view.visibility_mask) == 0) {
                    continue;
                }
                const MeshResource *mesh_resource = mesh(renderable.mesh);
                if (mesh_resource == nullptr) {
                    return Core::graphics_backend_error(
                        Core::GraphicsBackendErrorCode::OperationFailed,
                        std::format("Scene renderable references an unknown mesh (mesh {}, view '{}').", renderable.mesh.value,
                                    desc.view.debug_label.cpp_string()));
                }
                if (material_instance(renderable.material) == nullptr) {
                    return Core::graphics_backend_error(Core::GraphicsBackendErrorCode::OperationFailed,
                                                        "Scene renderable references an unknown material instance.");
                }
                const f32 scale_x = glm::length(glm::vec3{renderable.world_transform[0]});
                const f32 scale_y = glm::length(glm::vec3{renderable.world_transform[1]});
                const f32 scale_z = glm::length(glm::vec3{renderable.world_transform[2]});
                const f32 maximum_scale = std::max({scale_x, scale_y, scale_z});
                const glm::vec3 world_bounds_center =
                    glm::vec3{renderable.world_transform * glm::vec4{mesh_resource->bounds_center, 1.0f}};
                submission.draws.push_back(RenderItem{
                    .mesh = renderable.mesh,
                    .material = renderable.material,
                    .world_transform = renderable.world_transform,
                    .stable_id = renderable.stable_id,
                    .sort_key = renderable.sort_key,
                    .casts_shadows = renderable.casts_shadows,
                    .cull_mode = renderable.cull_mode,
                    .front_face = transformed_front_face(renderable.front_face, renderable.world_transform),
                    .world_bounds_center = world_bounds_center,
                    .world_bounds_radius = mesh_resource->bounds_radius * maximum_scale,
                });
            }


            submission.gizmo_draws.reserve(desc.view.gizmo_renderables.size());
            for (const SceneRenderable &renderable : desc.view.gizmo_renderables) {
                const MeshResource *mesh_resource = mesh(renderable.mesh);
                if (mesh_resource == nullptr) {
                    return Core::graphics_backend_error(Core::GraphicsBackendErrorCode::OperationFailed,
                                                        "Gizmo renderable references an unknown mesh.");
                }
                if (material_instance(renderable.material) == nullptr) {
                    return Core::graphics_backend_error(Core::GraphicsBackendErrorCode::OperationFailed,
                                                        "Gizmo renderable references an unknown material instance.");
                }
                const f32 scale_x = glm::length(glm::vec3{renderable.world_transform[0]});
                const f32 scale_y = glm::length(glm::vec3{renderable.world_transform[1]});
                const f32 scale_z = glm::length(glm::vec3{renderable.world_transform[2]});
                const f32 maximum_scale = std::max({scale_x, scale_y, scale_z});
                const glm::vec3 world_bounds_center =
                    glm::vec3{renderable.world_transform * glm::vec4{mesh_resource->bounds_center, 1.0f}};
                submission.gizmo_draws.push_back(RenderItem{
                    .mesh = renderable.mesh,
                    .material = renderable.material,
                    .world_transform = renderable.world_transform,
                    .stable_id = renderable.stable_id,
                    .sort_key = renderable.sort_key,
                    .casts_shadows = renderable.casts_shadows,
                    .cull_mode = renderable.cull_mode,
                    .front_face = transformed_front_face(renderable.front_face, renderable.world_transform),
                    .world_bounds_center = world_bounds_center,
                    .world_bounds_radius = mesh_resource->bounds_radius * maximum_scale,
                });
            }
        }

        return render_frame_dispatch(desc.surface, desc.frame, submission);
    }

    /// Renders frame using the current rendering state.
    ///
    /// @param surface Surface used or affected by the operation.
    /// @param frame `frame` value used by the operation.
    ///
    /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
    /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
    Core::RendererResult Renderer::render_frame(Core::RenderSurfaceHandle surface,
                                                const Core::FrameInput &frame) {
        ZoneScopedN("Renderer::render_frame");
        SFT_TRACE_SCOPE("Renderer::render_frame(surface)");

        if (Core::RendererResult queued = render_queued_views(); !queued.has_value()) {
            return queued;
        }

        poll_shader_hot_reload();


        FrameSubmission submission{};
        submission.draws = std::move(frame_draws_);
        frame_draws_.clear();

        return render_frame_dispatch(surface, frame, submission);
    }

    /// Renders frame dispatch using the current rendering state.
    ///
    /// @param surface Surface used or affected by the operation.
    /// @param frame `frame` value used by the operation.
    /// @param submission `submission` value used by the operation.
    ///
    /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
    /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
    /// @note Error/status alternatives explicitly produced by this implementation include `GraphicsBackendErrorCode::OperationFailed`, `GraphicsBackendErrorCode::DeviceLost`.
    Core::RendererResult Renderer::render_frame_dispatch(Core::RenderSurfaceHandle surface,
                                                          const Core::FrameInput &frame,
                                                          FrameSubmission &submission) {
        ZoneScopedN("Renderer::render_frame_dispatch");
        WindowSurfaceRecord *record = window_surface(surface);
        if (record == nullptr) {
            return Core::graphics_backend_error(Core::GraphicsBackendErrorCode::OperationFailed,
                                                "Renderer surface is not registered.");
        }

        // Under the vertex-warp lens, camera passes draw each mesh's tessellated variant; make the ones still missing now, before
        // any pass is open (making one writes to the geometry arenas, and may grow them).
        if (submission.render_graph.frame.camera_emulation.lens_strength > 0.0f) {
            ensure_lens_variants(submission.draws);
        }

        {
            ScopedRendererStageTimer timer{"sort render items",
                                           submission.render_graph.frame.frame_timings ? &submission.pre_dispatch_stage_timings_ms : nullptr};
            std::sort(submission.draws.begin(), submission.draws.end(), [](const RenderItem &a, const RenderItem &b) {
                if (!(a.material == b.material)) {
                    return a.material.value < b.material.value;
                }
                if (!(a.mesh == b.mesh)) {
                    return a.mesh.value < b.mesh.value;
                }
                if (a.cull_mode != b.cull_mode) {
                    return static_cast<u32>(a.cull_mode) < static_cast<u32>(b.cull_mode);
                }
                return static_cast<u32>(a.front_face) < static_cast<u32>(b.front_face);
            });


            auto transform_history = previous_world_transforms_.lock();
            for (usize i = 0; i < submission.draws.size(); ++i) {
                RenderItem &item = submission.draws[i];
                item.object_index = static_cast<u32>(i);
                const auto previous = item.stable_id != 0 ? transform_history->find(item.stable_id)
                                                          : transform_history->end();
                item.previous_world_transform = previous != transform_history->end()
                                                    ? previous->second : item.world_transform;
            }
        }

        Core::RendererResult result = render_frame_rhi(*record, frame, submission);
        if (result.has_value() || result.error().code != Core::GraphicsBackendErrorCode::DeviceLost) {
            return result;
        }

        Core::RendererResult recovery = recover_from_device_loss();
        if (!recovery.has_value()) {
            return recovery;
        }

        record = window_surface(surface);
        if (record == nullptr) {
            return Core::graphics_backend_error(Core::GraphicsBackendErrorCode::OperationFailed,
                                                "Renderer surface is unavailable after device-loss recovery.");
        }
        return render_frame_rhi(*record, frame, submission);
    }


    /// Finds or creates the RHI presentation resources required by the operation.
    ///
    /// @param record `record` value used by the operation.
    ///
    /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
    /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
    /// @note Error/status alternatives explicitly produced by this implementation include `GraphicsBackendErrorCode::OperationFailed`.
    Core::RendererResult Renderer::ensure_rhi_presentation_resources(WindowSurfaceRecord &record) {
        ZoneScopedN("Renderer::ensure_rhi_presentation_resources");
        if (record.rhi_surface && record.rhi_swapchain) {
            return {};
        }

        RHI::RhiDevice *device = rhi_device();
        if (device == nullptr) {
            return Core::graphics_backend_error(Core::GraphicsBackendErrorCode::OperationFailed,
                                                "Renderer RHI device is unavailable.");
        }
        if (record.window == nullptr) {
            return Core::graphics_backend_error(Core::GraphicsBackendErrorCode::OperationFailed,
                                                "Renderer RHI presentation requires a live window.");
        }

        if (!record.rhi_surface) {
            if (!graphics_backend_) {
                return Core::graphics_backend_error(Core::GraphicsBackendErrorCode::OperationFailed,
                                                    "Renderer graphics backend is unavailable.");
            }
            auto surface = graphics_backend_->rhi_surface_for(record.surface);
            if (!surface) {
                return unexpected(surface.error());
            }
            record.rhi_surface = *surface;
        }

        return recreate_rhi_swapchain(record);
    }

    /// Renders item visible using the current rendering state.
    ///
    /// @param item `item` value used by the operation.
    /// @param frustum `frustum` value used by the operation.
    ///
    /// @return Returns the value produced by the operation.
    /// @note This function does not throw exceptions.

    /// Records render item using the supplied arguments and current state.
    ///
    /// @param pass Render-pass encoder that receives the draw commands.
    /// @param item `item` value used by the operation.
    /// @param color_formats Format used for the resource, render target, or conversion.
    /// @param depth_format Format used for the resource, render target, or conversion.
    /// @param frame_index Zero-based index of the target element or entry.
    /// @param view_projection `view_projection` value used by the operation.
    /// @param depth_only `depth_only` value used by the operation.
    /// @param binding_state `binding_state` value used by the operation.
    /// @param standard_depth_test `standard_depth_test` value used by the operation.
    /// @param shadow_map `shadow_map` value used by the operation.
    /// @param shadow_depth_bias `shadow_depth_bias` value used by the operation.
    /// @param shadow_slope_bias `shadow_slope_bias` value used by the operation.
    /// @param samples `samples` value used by the operation.
    /// @param with_object_history `with_object_history` value used by the operation.
    /// @param object_history_group `object_history_group` value used by the operation.
    ///
    /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
    /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
    /// @note Error/status alternatives explicitly produced by this implementation include `GraphicsBackendErrorCode::OperationFailed`.
    template <typename Encoder>
    Core::RendererResult Renderer::record_render_item(Encoder &pass,
                                                      const RenderItem &item,
                                                      span<const RHI::Format> color_formats,
                                                      RHI::Format depth_format,
                                                      u64 frame_index,
                                                      const glm::mat4 &view_projection,
                                                      bool depth_only,
                                                      RenderItemBindingState &binding_state,
                                                      bool standard_depth_test,
                                                      bool shadow_map,
                                                      f32 shadow_depth_bias,
                                                      f32 shadow_slope_bias,
                                                      RHI::SampleCount samples,
                                                      bool with_object_history,
                                                      RHI::BindGroupHandle object_history_group) {
        ZoneScopedN("Renderer::record_render_item");
        MeshResource *mesh_resource = mesh(item.mesh);
        if (mesh_resource == nullptr || !mesh_resource->gpu_resident || !vertex_arena_.buffer) {
            return Core::graphics_backend_error(Core::GraphicsBackendErrorCode::OperationFailed,
                                                "Render item references a mesh that is not GPU-resident.");
        }

        MaterialInstanceResource *material_resource = material_instance(item.material);
        if (material_resource == nullptr) {
            return Core::graphics_backend_error(Core::GraphicsBackendErrorCode::OperationFailed,
                                                "Render item references an unknown material instance.");
        }
        MaterialTemplateResource *material_template_resource = material_template(material_resource->material_template);
        if (material_template_resource == nullptr) {
            return Core::graphics_backend_error(Core::GraphicsBackendErrorCode::OperationFailed,
                                                "Render item material references an unknown material template.");
        }

        // Mesh-shader displacement: task + mesh + fragment stages replace the vertex path entirely (prepass
        // skipped, shadows drawn displaced, G-buffer with a standard depth test). See RendererDisplacementMesh.cpp.
        if (displacement_mesh_template_count_.load(std::memory_order_relaxed) != 0 &&
            displacement_mesh_geometry_active(material_resource->material_template)) {
            return record_displacement_mesh_item(pass, item, *material_template_resource, *material_resource,
                                                 color_formats, depth_format, frame_index, view_projection, depth_only,
                                                 binding_state, shadow_map, shadow_depth_bias, shadow_slope_bias, samples);
        }

        // Displaced-depth materials write SV_Depth from the fragment stage, which the prepass's depthOnlyMain
        // cannot reproduce (it only knows the base surface): keep them out of the prepass and let the
        // G-buffer pass do a standard, depth-writing test instead of the prepass's "equal". They are also kept
        // out of the shadow maps: deferred lighting reconstructs the *displaced* position from depth, which for
        // a depth map lies below the base plane, so a base-surface caster would put the whole surface in its
        // own shadow (verified in DisplacementRenderTest). The cost is that such a material casts no shadow;
        // a displaced shadow caster needs the heightfield trace along the light direction (follow-up).
        // Displaced shaders also carry their own vertex stage, so the generic object-history vertex shader
        // must not replace it.
        if (depth_only && material_template_resource->displaced_depth) {
            return {};
        }
        standard_depth_test = standard_depth_test || material_template_resource->displaced_depth;
        const bool use_object_history =
            with_object_history && !depth_only && !material_template_resource->displaced_surface;
        auto pipeline = depth_only
                            ? depth_only_pipeline_for(*material_template_resource, depth_format, shadow_map,
                                                      shadow_depth_bias, shadow_slope_bias, item.cull_mode,
                                                      item.front_face, samples)
                            : (use_object_history
                                   ? history_pipeline_for(*material_template_resource, color_formats, depth_format,
                                                          standard_depth_test, item.cull_mode, item.front_face, samples)
                                   : material_pipeline_for(*material_template_resource, color_formats, depth_format,
                                                           standard_depth_test, item.cull_mode, item.front_face, samples));
        if (!pipeline) {
            return unexpected(pipeline.error());
        }


        if (!(binding_state.pipeline == *pipeline)) {
            pass.set_pipeline(*pipeline);
            binding_state.pipeline = *pipeline;
            binding_state.cull.pipeline_changed();
        }
        bind_cull_state(pass, binding_state.cull, cull_state_is_dynamic(rhi_device()), CullState{item.cull_mode, item.front_face});

        if (use_object_history) {


            if (!(binding_state.bound_object_history_group == object_history_group)) {
                pass.set_bind_group(1, object_history_group);
                binding_state.bound_object_history_group = object_history_group;
            }
            const ObjectHistoryDrawConstants draw_constants{.object_index = item.object_index,
                                                            .skinned = mesh_resource->skinned ? 1u : 0u};
            pass.set_push_constants(RHI::ShaderStage::Vertex, 0,
                                    std::as_bytes(span<const ObjectHistoryDrawConstants>{&draw_constants, 1}));
        } else {
            // The camera lens rides in the model matrix's otherwise-unused w column (see sturdy_space.slang);
            // shadow views never carry it.
            glm::mat4 draw_model = item.world_transform;
            if (!shadow_map && binding_state.camera_lens > 0.0f) {
                draw_model[0][3] = binding_state.camera_lens;
            }
            const SceneDrawConstants draw_constants{
                .view_projection = view_projection,
                .model = draw_model,
            };
            pass.set_push_constants(RHI::ShaderStage::Vertex, 0,
                                    std::as_bytes(span<const SceneDrawConstants>{&draw_constants, 1}));
        }

        const u32 frame_slot = material_resource->frames.empty()
                                    ? 0u
                                    : static_cast<u32>(frame_index % material_resource->frames.size());
        if (!material_resource->frames.empty() &&
            (!(binding_state.material == item.material) || binding_state.material_frame_slot != frame_slot)) {
            auto bind_groups = prepare_material_frame(*material_resource, frame_slot);
            if (!bind_groups) {
                return unexpected(bind_groups.error());
            }
            for (usize i = 0; i < bind_groups->size() && i < material_template_resource->bind_group_layout_sets.size(); ++i) {
                pass.set_bind_group(material_template_resource->bind_group_layout_sets[i], (*bind_groups)[i]);
            }
            binding_state.material = item.material;
            binding_state.material_frame_slot = frame_slot;
        }


        if (!binding_state.arena_bound) {
            pass.set_vertex_buffer(0, vertex_arena_.buffer);
            if (index_arena_.buffer) {
                pass.set_index_buffer(index_arena_.buffer, RHI::IndexFormat::Uint32);
            }
            binding_state.arena_bound = true;
        }
        // Camera passes under the vertex-warp lens draw the mesh's tessellated variant (shadow views never do).
        const bool lens_variant = !shadow_map && binding_state.camera_lens > 0.0f && mesh_resource->has_lens_variant;
        if (index_arena_.buffer && mesh_resource->index_count > 0) {
            pass.draw_indexed(RHI::DrawIndexedArgs{
                .index_count = lens_variant ? mesh_resource->lens_index_count : mesh_resource->index_count,
                .first_index = lens_variant ? mesh_resource->lens_index_offset : mesh_resource->index_offset,
                .base_vertex = static_cast<i32>(lens_variant ? mesh_resource->lens_vertex_offset : mesh_resource->vertex_offset),
            });
        } else {
            pass.draw(RHI::DrawArgs{
                .vertex_count = mesh_resource->vertex_count,
                .first_vertex = mesh_resource->vertex_offset,
            });
        }
        return {};
    }

    namespace {


        constexpr usize kParallelRecordThreshold = 128;
    } // namespace

    /// Records render items culled using the supplied arguments and current state.
    ///
    /// @param pass Render-pass encoder that receives the draw commands.
    /// @param items `items` value used by the operation.
    /// @param frustum `frustum` value used by the operation.
    /// @param color_formats Format used for the resource, render target, or conversion.
    /// @param depth_format Format used for the resource, render target, or conversion.
    /// @param frame_index Zero-based index of the target element or entry.
    /// @param view_projection `view_projection` value used by the operation.
    /// @param depth_only `depth_only` value used by the operation.
    /// @param standard_depth_test `standard_depth_test` value used by the operation.
    /// @param bundle_label `bundle_label` value used by the operation.
    /// @param use_bundles `use_bundles` value used by the operation.
    /// @param retired_bundles `retired_bundles` value used by the operation.
    /// @param shadow_map `shadow_map` value used by the operation.
    /// @param shadow_depth_bias `shadow_depth_bias` value used by the operation.
    /// @param shadow_slope_bias `shadow_slope_bias` value used by the operation.
    /// @param samples `samples` value used by the operation.
    /// @param with_object_history `with_object_history` value used by the operation.
    /// @param object_history_group `object_history_group` value used by the operation.
    ///
    /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
    /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
    /// @note Error/status alternatives explicitly produced by this implementation include `GraphicsBackendErrorCode::OperationFailed`.
    Core::RendererResult Renderer::record_render_items_culled(RHI::RenderPassEncoder &pass,
                                                               span<const RenderItem> items,
                                                               const ItemCuller &culler,
                                                               span<const RHI::Format> color_formats,
                                                               RHI::Format depth_format,
                                                               u64 frame_index,
                                                               const glm::mat4 &view_projection,
                                                               bool depth_only,
                                                               bool standard_depth_test,
                                                               const char *bundle_label,
                                                               bool use_bundles,
                                                               vector<RHI::RenderBundleHandle> &retired_bundles,
                                                               bool shadow_map,
                                                               f32 shadow_depth_bias,
                                                               f32 shadow_slope_bias,
                                                               RHI::SampleCount samples,
                                                               bool with_object_history,
                                                               RHI::BindGroupHandle object_history_group,
                                                               optional<RHI::Viewport> bundle_viewport,
                                                               optional<RHI::Rect2D> bundle_scissor,
                                                               f32 camera_lens) {
        ZoneScopedN("Renderer::record_render_items_culled");
        vector<const RenderItem *> visible;
        visible.reserve(items.size());
        for (const RenderItem &item : items) {
            if (culler(item)) {
                visible.push_back(&item);
            }
        }

        const u32 worker_count = Async::Scheduler::worker_count();


        if (shadow_map || !use_bundles) {
            RenderItemBindingState binding_state{};
            binding_state.camera_lens = camera_lens;
            for (const RenderItem *item : visible) {
                if (Core::RendererResult recorded = record_render_item(
                        pass, *item, color_formats, depth_format, frame_index, view_projection,
                        depth_only, binding_state, standard_depth_test, shadow_map,
                        shadow_depth_bias, shadow_slope_bias, samples, with_object_history, object_history_group);
                    !recorded.has_value()) {
                    return recorded;
                }
            }
            return {};
        }

        RHI::RhiDevice *device = rhi_device();
        if (device == nullptr) {
            return Core::graphics_backend_error(Core::GraphicsBackendErrorCode::OperationFailed,
                                                "Renderer RHI device is unavailable.");
        }


        {
            unordered_map<u64, bool> warmed;
            for (const RenderItem *item : visible) {
                if (!warmed.try_emplace(item->material.value, true).second) {
                    continue;
                }
                MaterialInstanceResource *material_resource = material_instance(item->material);
                if (material_resource == nullptr || material_resource->frames.empty()) {
                    continue;
                }
                const u32 frame_slot = static_cast<u32>(frame_index % material_resource->frames.size());
                if (auto prepared = prepare_material_frame(*material_resource, frame_slot); !prepared) {
                    return unexpected(prepared.error());
                }
            }
        }

        const RHI::RenderBundleDesc bundle_desc{
            .color_formats = color_formats,
            .depth_stencil_format = depth_format,
            .samples = samples,
            .view_mask = 0,
            .label = bundle_label,
        };

        const usize chunk_count = std::min<usize>(worker_count, visible.size());
        const usize chunk_size = (visible.size() + chunk_count - 1) / chunk_count;

        struct ChunkResult {
            Core::RendererResult status{};
            RHI::RenderBundleHandle bundle{};
            unique_ptr<RHI::RenderBundleEncoder> encoder;
        };
        vector<ChunkResult> results(chunk_count);


        for (usize chunk = 0; chunk < chunk_count; ++chunk) {
            const usize begin = chunk * chunk_size;
            const usize end = std::min(visible.size(), begin + chunk_size);
            if (begin >= end) {
                continue;
            }
            auto encoder = device->create_render_bundle_encoder(bundle_desc);
            if (!encoder) {
                return unexpected(graphics_error_from_rhi(encoder.error(), "create render bundle encoder"));
            }
            results[chunk].encoder = std::move(*encoder);
        }

        vector<Async::TaskHandle<void>> tasks;
        tasks.reserve(chunk_count);
        for (usize chunk = 0; chunk < chunk_count; ++chunk) {
            const usize begin = chunk * chunk_size;
            const usize end = std::min(visible.size(), begin + chunk_size);
            if (begin >= end) {
                continue;
            }
            tasks.push_back(Async::Scheduler::spawn([this, &visible, &results, chunk, begin, end,
                                                      color_formats, depth_format, frame_index, view_projection,
                                                      depth_only, standard_depth_test, shadow_map,
                                                      shadow_depth_bias, shadow_slope_bias, samples,
                                                      with_object_history, object_history_group,
                                                      bundle_viewport, bundle_scissor, camera_lens]() {
                RHI::RenderBundleEncoder &encoder = *results[chunk].encoder;
                if (bundle_viewport) {
                    encoder.set_viewport(*bundle_viewport);
                }
                if (bundle_scissor) {
                    encoder.set_scissor(*bundle_scissor);
                }
                RenderItemBindingState binding_state{};
                binding_state.camera_lens = camera_lens;
                for (usize i = begin; i < end; ++i) {
                    if (Core::RendererResult recorded = record_render_item(
                            encoder, *visible[i], color_formats, depth_format, frame_index, view_projection,
                            depth_only, binding_state, standard_depth_test, shadow_map,
                            shadow_depth_bias, shadow_slope_bias, samples, with_object_history, object_history_group);
                        !recorded.has_value()) {
                        results[chunk].status = recorded;
                        return;
                    }
                }
                auto finished = encoder.finish();
                if (!finished) {
                    results[chunk].status = unexpected(graphics_error_from_rhi(finished.error(), "finish render bundle"));
                    return;
                }
                results[chunk].bundle = *finished;
            }));
        }
        for (const Async::TaskHandle<void> &task : tasks) {
            task.wait();
        }

        vector<RHI::RenderBundleHandle> bundles;
        bundles.reserve(chunk_count);
        Core::RendererResult first_error{};
        bool has_error = false;
        for (ChunkResult &result : results) {
            if (!result.status.has_value() && !has_error) {
                first_error = result.status;
                has_error = true;
            }
            if (result.bundle) {
                bundles.push_back(result.bundle);
            }
        }
        if (!bundles.empty()) {
            pass.execute_bundles(span<const RHI::RenderBundleHandle>{bundles.data(), bundles.size()});
        }


        retired_bundles.insert(retired_bundles.end(), bundles.begin(), bundles.end());
        if (has_error) {
            return first_error;
        }
        return {};
    }

    /// Records shadow view chunk using the supplied arguments and current state.
    ///
    /// @param encoder `encoder` value used by the operation.
    /// @param views `views` value used by the operation.
    /// @param draws Draw descriptions processed in submission order.
    /// @param depth_format Format used for the resource, render target, or conversion.
    /// @param frame_index Zero-based index of the target element or entry.
    /// @param shadow_depth_bias `shadow_depth_bias` value used by the operation.
    /// @param shadow_slope_bias `shadow_slope_bias` value used by the operation.
    ///
    /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
    /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
    template <typename Encoder>
    Core::RendererResult Renderer::record_shadow_view_chunk(Encoder &encoder,
                                                             span<const ShadowRenderView> views,
                                                             span<const RenderItem> draws,
                                                             RHI::Format depth_format,
                                                             u64 frame_index,
                                                             f32 shadow_depth_bias,
                                                             f32 shadow_slope_bias) {
        ZoneScopedN("Renderer::record_shadow_view_chunk");
        RenderItemBindingState binding_state{};
        for (const ShadowRenderView &view : views) {
            encoder.set_viewport(RHI::Viewport{
                .x = static_cast<f32>(view.viewport.x),
                .y = static_cast<f32>(view.viewport.y),
                .width = static_cast<f32>(view.viewport.width),
                .height = static_cast<f32>(view.viewport.height),
                .min_depth = 0.0f,
                .max_depth = 1.0f,
            });
            encoder.set_scissor(view.viewport);
            const auto record_one = [&](const RenderItem &item) -> Core::RendererResult {
                return record_render_item(
                    encoder, item, span<const RHI::Format>{}, depth_format, frame_index,
                    view.view_projection,                true, binding_state,
                                            false,                true, shadow_depth_bias,
                    shadow_slope_bias, RHI::SampleCount::X1, false, RHI::BindGroupHandle{});
            };
            const std::shared_ptr<const SpaceModel> space = *space_model_.lock();
            const ItemVisibilityFn *custom_rule = space->item_visible ? &space->item_visible : nullptr;
            const ItemCuller shadow_culler{.frustum = view.frustum,
                                           .view_projection = view.view_projection,
                                           .shadow_view = true,
                                           .custom = custom_rule};
            if (view.has_caster_list) {
                // Directional cascades already determined their caster set while fitting the
                // cascade depth range; re-scanning every submitted draw here would repeat that
                // work once per cascade for no gain.
                for (const u32 index : view.caster_indices) {
                    if (index >= draws.size() || (custom_rule != nullptr && !shadow_culler(draws[index]))) {
                        continue;
                    }
                    if (Core::RendererResult recorded = record_one(draws[index]); !recorded.has_value()) {
                        return recorded;
                    }
                }
                continue;
            }
            for (const RenderItem &item : draws) {
                if (!item.casts_shadows || !shadow_culler(item)) {
                    continue;
                }
                if (Core::RendererResult recorded = record_one(item); !recorded.has_value()) {
                    return recorded;
                }
            }
        }
        return {};
    }

    /// Finds or creates the RHI depth resources required by the operation.
    ///
    /// @param record `record` value used by the operation.
    ///
    /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
    /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
    /// @note Error/status alternatives explicitly produced by this implementation include `GraphicsBackendErrorCode::OperationFailed`.
    Core::RendererResult Renderer::ensure_rhi_depth_resources(WindowSurfaceRecord &record) {
        ZoneScopedN("Renderer::ensure_rhi_depth_resources");
        RHI::RhiDevice *device = rhi_device();
        if (device == nullptr) {
            return Core::graphics_backend_error(Core::GraphicsBackendErrorCode::OperationFailed,
                                                "Renderer RHI device is unavailable.");
        }
        if (Core::is_zero(record.swapchain_extent)) {
            return {};
        }
        if (record.depth_texture && record.depth_view) {
            return {};
        }

        auto depth_texture = device->create_texture(RHI::TextureDesc{
            .dimension = RHI::TextureDimension::Dim2D,
            .format = record.depth_format,
            .extent = RHI::Extent3D{.width = record.swapchain_extent.x,
                                    .height = record.swapchain_extent.y,
                                    .depth_or_layers = 1},
            .mip_levels = 1,
            .samples = RHI::SampleCount::X1,
            // Sampled, not just DepthStencilAttachment: GTAO and the shadow lighting pass both read
            // this depth buffer directly in a later pass (see RendererGtao.cpp/deferred_shadow_lighting).
            // Vulkan doesn't gate view creation on declared usage the way D3D12 does, so omitting this
            // silently worked there and broke only on D3D12, whose create_texture_view refuses to mint
            // an SRV for a texture that never declared Sampled usage — the first depth-sampling pass to
            // run failed PSO/bind-group creation, and this is the first time this path has been
            // exercised on D3D12 at all (the built-in demo only ever runs on Vulkan).
            .usage = RHI::TextureUsage::DepthStencilAttachment | RHI::TextureUsage::Sampled,
            .label = "renderer depth texture",
        });
        if (!depth_texture) {
            return unexpected(graphics_error_from_rhi(depth_texture.error(), "create renderer depth texture"));
        }

        auto depth_view = device->create_texture_view(RHI::TextureViewDesc{
            .texture = *depth_texture,
            .view_type = RHI::TextureViewType::View2D,
            .label = "renderer depth view",
        });
        if (!depth_view) {
            device->destroy_texture(*depth_texture);
            return unexpected(graphics_error_from_rhi(depth_view.error(), "create renderer depth view"));
        }

        record.depth_texture = *depth_texture;
        record.depth_view = *depth_view;
        return {};
    }

    /// Drains pending present using the supplied arguments and current state.
    ///
    /// @param record `record` value used by the operation.
    /// @param stage_timings_ms `stage_timings_ms` value used by the operation.
    ///
    /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
    /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
    /// @note Error/status alternatives explicitly produced by this implementation include `RhiErrorCode::SurfaceLost`, `RhiErrorCode::FullScreenExclusiveLost`.
    Core::RendererResult Renderer::drain_pending_present(WindowSurfaceRecord &record,
                                                         vector<pair<string, f64>> *stage_timings_ms) {
        ZoneScopedN("Renderer::drain_pending_present");
        if (!record.pending_present && !record.pending_present_inline) {
            return {};
        }
        RHI::RhiExpected<RHI::PresentOutcome> presented = [&]() {
            if (record.pending_present_inline) {
                // Already presented on this thread; nothing to wait for.
                return *record.pending_present_inline;
            }
            ScopedRendererStageTimer timer{"wait pending present", stage_timings_ms};
            return record.pending_present->wait();
        }();
        record.pending_present.reset();
        record.pending_present_inline.reset();
        const optional<RHI::FenceHandle> completion_fence = record.pending_present_completion_fence;
        record.pending_present_completion_fence.reset();
        if (stage_timings_ms != nullptr) {
            stage_timings_ms->emplace_back("present queue lock wait", record.last_present_lock_wait_ms);
        }
        if (!presented) {


            if (completion_fence) {
                std::erase(record.active_presentation_completion_fences, *completion_fence);
                if (RHI::RhiDevice *device = rhi_device()) {
                    device->destroy_fence(*completion_fence);
                }
            }


            if (presented.error().code == RHI::RhiErrorCode::SurfaceLost ||
                presented.error().code == RHI::RhiErrorCode::FullScreenExclusiveLost) {
                record.rhi_swapchain_dirty = true;
            }
            return unexpected(graphics_error_from_rhi(presented.error(), "present RHI frame"));
        }
        switch (*presented) {
            case RHI::PresentOutcome::Success:
                break;
            case RHI::PresentOutcome::Suboptimal:
            case RHI::PresentOutcome::OutOfDate:
                record.rhi_swapchain_dirty = true;
                break;
        }
        return {};
    }

    void Renderer::reset_present_feedback(WindowSurfaceRecord &record) {
        RHI::RhiDevice *device = rhi_device();
        record.present_timing_caps = device != nullptr ? device->present_timing_capabilities(record.rhi_swapchain)
                                                        : RHI::PresentTimingCapabilities{};
        record.next_present_id = 1;
        if (!record.present_feedback) {
            return;
        }
        auto state = record.present_feedback->lock();
        *state = PresentFeedbackState{};
        state->swapchain = record.rhi_swapchain;
        state->feedback.available = record.present_timing_caps.display_timing_feedback;
        if (device != nullptr) {
            state->feedback.effective_present_mode = device->presentation_resolution(record.rhi_swapchain).effective_mode;
        }
    }

    void Renderer::update_present_feedback(WindowSurfaceRecord &record) {
        ZoneScopedN("Renderer::update_present_feedback");
        RHI::RhiDevice *device = rhi_device();
        if (device == nullptr || !record.rhi_swapchain || !record.present_feedback ||
            !record.present_timing_caps.display_timing_feedback) {
            return;
        }
        auto guard = record.present_feedback->lock();
        PresentFeedbackState &state = *guard;
        Core::PresentTimingFeedback &feedback = state.feedback;

        // The refresh cycle / fixed-vs-variable report can arrive late (some platforms learn it after the first
        // present), so poll while unknown and then only occasionally to follow display changes.
        if (!feedback.refresh_duration_seconds || ++state.frames_since_timing_query >= 120) {
            state.frames_since_timing_query = 0;
            if (auto timing = device->swapchain_timing(record.rhi_swapchain); timing) {
                if (timing->refresh_duration_ns != 0 &&
                    timing->refresh_duration_ns != std::numeric_limits<u64>::max()) {
                    feedback.refresh_duration_seconds = static_cast<f64>(timing->refresh_duration_ns) * 1.0e-9;
                }
                if (timing->variable_refresh_known) {
                    state.variable_refresh_reported = true;
                    feedback.variable_refresh_active = timing->variable_refresh;
                }
            }
        }

        thread_local std::vector<RHI::PastPresentTiming> drained;
        drained.clear();
        if (!device->drain_past_presentation_timings(record.rhi_swapchain, drained)) {
            return;
        }
        const f64 refresh = feedback.refresh_duration_seconds.value_or(0.0);
        const bool fixed_refresh = feedback.variable_refresh_active.has_value() && !*feedback.variable_refresh_active;
        for (const RHI::PastPresentTiming &entry : drained) {
            ++feedback.presents_reported;
            if (entry.display_time_ns == 0) {
                continue;
            }
            if (state.last_display_time_ns != 0 && entry.display_time_ns > state.last_display_time_ns) {
                const f64 interval = static_cast<f64>(entry.display_time_ns - state.last_display_time_ns) * 1.0e-9;
                if (state.intervals.size() < PresentFeedbackState::interval_window) {
                    state.intervals.push_back(interval);
                } else {
                    state.intervals[state.interval_cursor] = interval;
                    state.interval_cursor = (state.interval_cursor + 1) % PresentFeedbackState::interval_window;
                }
                if (fixed_refresh && refresh > 0.0) {
                    // Refresh cycles this frame stayed up beyond the one an unpaced frame would take.
                    const f64 cycles = interval / refresh;
                    if (cycles > 1.5 && entry.present_id > state.last_displayed_present_id + 1) {
                        feedback.missed_refreshes += static_cast<u64>(std::llround(cycles)) - 1;
                    }
                }
            }
            state.last_display_time_ns = entry.display_time_ns;
            state.last_displayed_present_id = entry.present_id;
            feedback.last_display_time_ns = entry.display_time_ns;
            for (usize i = 0; i < state.pending_starts.size(); ++i) {
                if (state.pending_starts[i].first != entry.present_id) {
                    continue;
                }
                const u64 start = state.pending_starts[i].second;
                if (entry.display_time_ns > start) {
                    const f64 latency = static_cast<f64>(entry.display_time_ns - start) * 1.0e-9;
                    if (state.frame_to_display.size() < PresentFeedbackState::interval_window) {
                        state.frame_to_display.push_back(latency);
                    } else {
                        state.frame_to_display[state.frame_to_display_cursor] = latency;
                        state.frame_to_display_cursor =
                            (state.frame_to_display_cursor + 1) % PresentFeedbackState::interval_window;
                    }
                }
                state.pending_starts.erase(state.pending_starts.begin(), state.pending_starts.begin() + i + 1);
                break;
            }
        }
        // A presentation engine that cannot say fixed-vs-variable refresh (Mesa's Wayland WSI reports "unknown")
        // is still recognizable from its results: on a fixed-refresh display every frame stays up a whole number
        // of refresh cycles, so intervals cluster on multiples of the cycle; under VRR they follow the app's cadence.
        if (!state.variable_refresh_reported && refresh > 0.0 && state.intervals.size() >= 120) {
            usize on_grid = 0;
            for (const f64 v : state.intervals) {
                const f64 cycles = v / refresh;
                if (std::abs(cycles - std::round(cycles)) < 0.04 && std::round(cycles) >= 1.0) {
                    ++on_grid;
                }
            }
            feedback.variable_refresh_active = on_grid * 100 < state.intervals.size() * 92;
        }
        if (state.frame_to_display.size() >= 8) {
            f64 sum = 0.0;
            for (const f64 v : state.frame_to_display) {
                sum += v;
            }
            const f64 mean = sum / static_cast<f64>(state.frame_to_display.size());
            f64 variance = 0.0;
            for (const f64 v : state.frame_to_display) {
                variance += (v - mean) * (v - mean);
            }
            feedback.frame_to_display_estimate =
                mean + 2.0 * std::sqrt(variance / static_cast<f64>(state.frame_to_display.size()));
        }
        if (!state.intervals.empty()) {
            f64 sum = 0.0;
            f64 max_interval = 0.0;
            for (const f64 v : state.intervals) {
                sum += v;
                max_interval = std::max(max_interval, v);
            }
            const f64 mean = sum / static_cast<f64>(state.intervals.size());
            f64 variance = 0.0;
            for (const f64 v : state.intervals) {
                variance += (v - mean) * (v - mean);
            }
            feedback.sample_count = static_cast<u32>(state.intervals.size());
            feedback.mean_display_interval = mean;
            feedback.display_interval_jitter = std::sqrt(variance / static_cast<f64>(state.intervals.size()));
            feedback.max_display_interval = max_interval;
        }
    }

    void Renderer::bound_present_queue(WindowSurfaceRecord &record, vector<pair<string, f64>> *stage_timings_ms) {
        const u32 max_queued = record.presentation.latency == Core::LatencyMode::Normal ? 0u : 1u;
        if (max_queued == 0 || !record.present_timing_caps.present_wait || record.next_present_id <= max_queued + 1) {
            return;
        }
        RHI::RhiDevice *device = rhi_device();
        if (device == nullptr) {
            return;
        }
        // Only a vblank-blocking mode builds a queue of frames ahead of the display. Mailbox, FifoLatestReady
        // and Immediate replace or skip queued images, so there is nothing to bound; waiting on present
        // there would just tie the loop to the display (an `Unsynchronized` UI that ran at thousands of FPS
        // dropped to ~2x refresh before this check).
        const RHI::PresentMode effective_mode = device->presentation_resolution(record.rhi_swapchain).effective_mode;
        if (effective_mode != RHI::PresentMode::Fifo && effective_mode != RHI::PresentMode::FifoRelaxed) {
            return;
        }
        // Ids handed out so far are 1..next_present_id-1; keep at most `max_queued` of the newest undisplayed.
        const u64 wait_id = record.next_present_id - 1 - max_queued;
        ScopedRendererStageTimer timer{"wait present queue", stage_timings_ms};
        // A bounded wait: a compositor that stops presenting (occluded window) must not stall the render thread.
        constexpr u64 timeout_ns = 100'000'000;
        (void)device->wait_for_present(record.rhi_swapchain, wait_id, timeout_ns);
    }

    /// Recreates RHI swapchain using the supplied arguments and current state.
    ///
    /// @param record `record` value used by the operation.
    /// @param frame_index Zero-based index of the target element or entry.
    /// @param known_extent `known_extent` value used by the operation.
    ///
    /// @return Returns an engaged optional containing the result on success; returns `std::nullopt` when no result can be produced.
    /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
    /// @note Error/status alternatives explicitly produced by this implementation include `GraphicsBackendErrorCode::OperationFailed`.
    Core::RendererResult Renderer::recreate_rhi_swapchain(WindowSurfaceRecord &record, u64 frame_index,
                                                          optional<Core::Extent2D> known_extent) {
        ZoneScopedN("Renderer::recreate_rhi_swapchain");
        RHI::RhiDevice *device = rhi_device();
        if (device == nullptr) {
            return Core::graphics_backend_error(Core::GraphicsBackendErrorCode::OperationFailed,
                                                "Renderer RHI device is unavailable.");
        }
        if (!record.rhi_surface) {
            return Core::graphics_backend_error(Core::GraphicsBackendErrorCode::OperationFailed,
                                                "Cannot create an RHI swapchain without an RHI surface.");
        }
        if (!known_extent && record.window == nullptr) {
            return Core::graphics_backend_error(Core::GraphicsBackendErrorCode::OperationFailed,
                                                "Cannot create an RHI swapchain without a live window.");
        }

        const Core::Extent2D extent = known_extent ? *known_extent : framebuffer_extent(*record.window);
        if (Core::is_zero(extent)) {
            record.rhi_swapchain_dirty = true;
            return {};
        }

        const RHI::SwapchainHandle old_swapchain = record.rhi_swapchain;
        const RHI::TextureHandle old_depth_texture = record.depth_texture;
        const RHI::TextureViewHandle old_depth_view = record.depth_view;
        const bool explicit_presentation_change = record.explicit_presentation_change_pending;


        const RHI::PresentationResolution old_presentation =
            old_swapchain ? device->presentation_resolution(old_swapchain) : RHI::PresentationResolution{};
        const bool old_swapchain_supports_completion_fence = old_presentation.supports_completion_fence;
        bool old_presentation_destroyed_before_create = false;

        const auto destroy_old_presentation_resources = [&]() noexcept {
            for (const RHI::FenceHandle fence : record.active_presentation_completion_fences) {
                device->destroy_fence(fence);
            }
            record.active_presentation_completion_fences.clear();
            if (old_depth_view) {
                device->destroy_texture_view(old_depth_view);
            }
            if (old_depth_texture) {
                device->destroy_texture(old_depth_texture);
            }
            if (old_swapchain) {
                device->destroy_swapchain(old_swapchain);
            }
        };

        if (explicit_presentation_change && (old_swapchain || old_depth_texture || old_depth_view)) {
            drain_frames_in_flight(record);
            if (old_swapchain_supports_completion_fence) {
                const auto wait_completion_fences = [&](span<const RHI::FenceHandle> fences) -> Core::RendererResult {
                    if (fences.empty()) {
                        return {};
                    }
                    const auto waited = device->wait_fences(fences, true);
                    if (!waited) {
                        return unexpected(graphics_error_from_rhi(
                            waited.error(), "wait for presentation completion before swapchain mode change"));
                    }
                    if (!*waited) {
                        return Core::graphics_backend_error(
                            Core::GraphicsBackendErrorCode::OperationFailed,
                            "Presentation completion wait did not finish before swapchain mode change.");
                    }
                    return {};
                };
                for (const RetiredPresentationResources &retired : record.retired_presentation_resources) {
                    if (Core::RendererResult waited = wait_completion_fences(retired.completion_fences); !waited) {
                        return waited;
                    }
                }
                if (Core::RendererResult waited = wait_completion_fences(record.active_presentation_completion_fences);
                    !waited) {
                    return waited;
                }
            }
            destroy_retired_presentations(record);
            destroy_old_presentation_resources();
            record.rhi_swapchain = {};
            record.depth_texture = {};
            record.depth_view = {};
            old_presentation_destroyed_before_create = true;
        }

        RHI::SwapchainDesc swapchain_desc{
            .surface = record.rhi_surface,
            .width = extent.x,
            .height = extent.y,
            .format = hdr_presentation_format(record.presentation, device->backend_type() == RHI::BackendType::WebGpu),
            .color_space = hdr_presentation_color_space(record.presentation, device->backend_type() == RHI::BackendType::WebGpu),


            .present_strategy = Core::resolve_present_strategy(record.presentation),
            .usage = RHI::TextureUsage::ColorAttachment | RHI::TextureUsage::TransferDst,
            .composite_alpha = static_cast<bool>(record.presentation.transparent_composition)
                                   ? RHI::CompositeAlphaMode::Premultiplied
                                   : RHI::CompositeAlphaMode::Opaque,
            .clipped = true,
            .image_count = record.presentation.swapchain_image_count != 0
                               ? record.presentation.swapchain_image_count
                               : record.desired_frames_in_flight + 1,


            .frames_in_flight = capabilities_.max_frames_in_flight,
            .old_swapchain = old_presentation_destroyed_before_create ? RHI::SwapchainHandle{} : old_swapchain,
            .allow_present_from_compute = static_cast<bool>(record.presentation.allow_present_from_compute),


            .request_full_screen_exclusive =
                record.window != nullptr &&
                record.window->fullscreen_mode() == WindowManager::WindowMode::ExclusiveFullscreen,
            .label = "renderer swapchain",
        };
        auto swapchain = device->create_swapchain(swapchain_desc);
        if (!swapchain) {
            return unexpected(graphics_error_from_rhi(swapchain.error(), "create RHI swapchain"));
        }

        record.rhi_swapchain = *swapchain;
        record.depth_texture = {};
        record.depth_view = {};
        record.swapchain_extent = extent;
        reset_present_feedback(record);
        record.rhi_swapchain_dirty = false;
        record.explicit_presentation_change_pending = false;


        const RHI::PresentationResolution new_presentation = device->presentation_resolution(record.rhi_swapchain);
        const bool must_retire_native_before_composition = old_swapchain &&
            !old_presentation.via_composition_present && new_presentation.via_composition_present;


        const bool can_retire_composition_immediately = old_swapchain &&
            old_presentation.via_composition_present && new_presentation.via_composition_present;
        if (!old_presentation_destroyed_before_create &&
            (old_swapchain || old_depth_texture || old_depth_view)) {
            if (must_retire_native_before_composition) {
                device->wait_idle();
                destroy_old_presentation_resources();
            } else if (can_retire_composition_immediately) {
                destroy_old_presentation_resources();
            } else if (old_swapchain_supports_completion_fence) {


                record.retired_presentation_resources.push_back(RetiredPresentationResources{
                    .swapchain = old_swapchain,
                    .depth_texture = old_depth_texture,
                    .depth_view = old_depth_view,
                    .completion_fences = std::move(record.active_presentation_completion_fences),
                });
            } else {
                FrameInFlight *retire_after = nullptr;
                if (!record.frames_in_flight.empty()) {
                    const u64 retire_index = frame_index > 0 ? frame_index - 1 : frame_index;
                    retire_after = &record.frames_in_flight[retire_index % record.frames_in_flight.size()];
                }

                if (retire_after != nullptr) {
                    if (old_swapchain) {
                        retire_after->retired_swapchains.push_back(old_swapchain);
                    }
                    if (old_depth_view) {
                        retire_after->retired_presentation_texture_views.push_back(old_depth_view);
                    }
                    if (old_depth_texture) {
                        retire_after->retired_presentation_textures.push_back(old_depth_texture);
                    }
                } else {

                    destroy_old_presentation_resources();
                }
            }
        }
        return ensure_rhi_depth_resources(record);
    }

    /// Renders frame RHI using the current rendering state.
    ///
    /// @param record `record` value used by the operation.
    /// @param frame `frame` value used by the operation.
    /// @param submission `submission` value used by the operation.
    ///
    /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
    /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
    /// @note Error/status alternatives explicitly produced by this implementation include `GraphicsBackendErrorCode::OperationFailed`, `RhiErrorCode::NotReady`, `RhiErrorCode::SurfaceLost`.
    Core::RendererResult Renderer::render_frame_rhi(WindowSurfaceRecord &record,
                                                    const Core::FrameInput &frame,
                                                    FrameSubmission &submission) {
        ZoneScopedN("Renderer::render_frame_rhi");
        record.frame_start_steady_ns = static_cast<u64>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch())
                .count());
        auto backend_operation = backend_operation_mutex_.lock();
        RHI::RhiDevice *device = rhi_device();
        if (device == nullptr) {
            return Core::graphics_backend_error(Core::GraphicsBackendErrorCode::OperationFailed,
                                                "Renderer RHI device is unavailable.");
        }
        if (Core::RendererResult spectral_ready = ensure_spectral_path_tracing_resources(
                submission.render_graph.spectral_path_tracing.mode, submission.render_graph.frame.restir_gi.enabled);
            !spectral_ready.has_value()) {
            return spectral_ready;
        }
        if (submission.render_graph.spectral_path_tracing.mode != SpectralRenderMode::RasterDeferred ||
            submission.render_graph.frame.restir_gi.enabled) {
            if (Core::RendererResult acceleration_ready =
                    ensure_spectral_mesh_acceleration_structures(submission.draws);
                !acceleration_ready.has_value()) {
                return acceleration_ready;
            }
        }


        const u32 frame_count = capabilities_.max_frames_in_flight;
        if (record.frames_in_flight.size() != frame_count) {
            for (FrameInFlight &old_slot : record.frames_in_flight) {
                if (RHI::RhiDevice *cache_device = rhi_device()) {
                    auto &cache = old_slot.spectral_scene_cache;
                    if (cache.tlas) cache_device->destroy_acceleration_structure(cache.tlas);
                    for (RHI::BufferHandle buffer : {cache.scratch, cache.instance_buffer,
                                                     cache.scene_instance_buffer, cache.material_buffer}) {
                        if (buffer) cache_device->destroy_buffer(buffer);
                    }
                    if (old_slot.restir_gi_constants) cache_device->destroy_buffer(old_slot.restir_gi_constants);
                    old_slot.restir_gi_constants = {};
                    old_slot.spectral_scene_cache = {};
                }
                destroy_frame_gpu_timing_target(old_slot);
                destroy_frame_pregraph_gpu_timing_target(old_slot);
                destroy_frame_shadow_targets(old_slot);
                destroy_frame_atmosphere_targets(old_slot);
                destroy_frame_spectral_photon_targets(old_slot);
                destroy_frame_deferred_targets(old_slot);
                destroy_gtao_depth_pyramid(old_slot.gtao_depth_pyramid);
            }
            record.frames_in_flight.assign(frame_count, FrameInFlight{});
        }
        const u32 frame_slot_index = static_cast<u32>(frame.frame_index % frame_count);
        FrameInFlight &slot = record.frames_in_flight[frame_slot_index];
        if (!slot.submitted && (!slot.transient_buffers.empty() || !slot.transient_bind_groups.empty() ||
                                !slot.transient_acceleration_structures.empty())) {


            reclaim_frame_slot(slot, false);
        }


        vector<pair<string, f64>> current_frame_cpu_stage_timings_ms;
        const auto perf_frame_started = steady_clock::now();
        auto perf_last_mark = perf_frame_started;
        // STURDY_PERF_LOG helper: records the time since the previous mark (or the frame function's start) under `name`.
        const auto perf_mark = [&](const char *name) {
            const auto now = steady_clock::now();
            current_frame_cpu_stage_timings_ms.emplace_back(name, duration<f64>(now - perf_last_mark).count() * 1000.0);
            perf_last_mark = now;
        };


        if (slot.submitted) {
#if defined(STURDY_PLATFORM_WEB)
            // A blocking wait here suspends via Asyncify, and that suspension is driven once per
            // requestAnimationFrame callback -- it does not fully unwind before the next tick fires,
            // so an unconditional block nests one level deeper every single frame until the WASM
            // stack traps. Poll instead (timeout_ns = 0 is a real, non-suspending check on this
            // backend, see WebGpuDevice::wait_fences): if the GPU hasn't caught up yet, skip reusing
            // this slot for this tick rather than ever blocking in the steady-state per-frame path.
            // The dropped tick costs one frame's presentation, not a stall.
            ScopedRendererStageTimer timer{"poll in-flight frame fence", &current_frame_cpu_stage_timings_ms};
            auto polled = device->wait_fences(span<const RHI::FenceHandle>{&slot.fence, 1}, true, 0);
            if (!polled) {
                return unexpected(graphics_error_from_rhi(polled.error(), "poll in-flight frame fence"));
            }
            if (!*polled) {
                return {};
            }
#else
            {
                ScopedRendererStageTimer timer{"wait in-flight frame fence", &current_frame_cpu_stage_timings_ms};
                auto waited = device->wait_fences(span<const RHI::FenceHandle>{&slot.fence, 1}, true);
                if (!waited) {
                    return unexpected(graphics_error_from_rhi(waited.error(), "wait in-flight frame fence"));
                }
                if (!*waited) {


                    return Core::graphics_backend_error(Core::GraphicsBackendErrorCode::OperationFailed,
                                                        "wait in-flight frame fence: vkWaitForFences timed out.");
                }
            }
#endif
            if (auto reset = device->reset_fences(span<const RHI::FenceHandle>{&slot.fence, 1}); !reset) {
                return unexpected(graphics_error_from_rhi(reset.error(), "reset in-flight frame fence"));
            }
            {
                ScopedRendererStageTimer timer{"x reclaim frame slot", &current_frame_cpu_stage_timings_ms};
                reclaim_frame_slot(slot, false);
            }
            slot.submitted = false;
        }


        vector<pair<UString, f64>> gpu_pass_timings_ms;
        if (slot.gpu_timing.has_pending_results) {
            const f32 period_ns = device->limits().timestamp_period_ns;
            unordered_map<UString, f64> totals_ms;
            bool any_read = false;


            const auto accumulate_query_set = [&](RHI::QuerySetHandle query_set,
                                                   const vector<RenderGraph::GpuPassTiming> &timings) {
                if (!query_set || timings.empty()) {
                    return;
                }


                u32 used_query_count = 0;
                for (const RenderGraph::GpuPassTiming &timing : timings) {
                    used_query_count = std::max(used_query_count, timing.begin_query_index + 1);
                    used_query_count = std::max(used_query_count, timing.end_query_index + 1);
                }
                vector<u64> raw_ticks(used_query_count, 0);
                auto read = device->get_query_set_results(
                    query_set, 0, used_query_count,
                    std::as_writable_bytes(span<u64>{raw_ticks.data(), raw_ticks.size()}), sizeof(u64),
                    RHI::QueryResultFlags::Result64Bit | RHI::QueryResultFlags::Wait);
                if (!read.has_value()) {
                    return;
                }
                any_read = true;
                for (const RenderGraph::GpuPassTiming &timing : timings) {
                    if (timing.begin_query_index >= raw_ticks.size() || timing.end_query_index >= raw_ticks.size()) {
                        continue;
                    }
                    const u64 begin_ticks = raw_ticks[timing.begin_query_index];
                    const u64 end_ticks = raw_ticks[timing.end_query_index];
                    if (end_ticks <= begin_ticks) {
                        continue;
                    }
                    const f64 ms = static_cast<f64>(end_ticks - begin_ticks) * static_cast<f64>(period_ns) / 1.0e6;
                    totals_ms[render_graph_pass_timing_category(timing.label.as_ustr())] += ms;
                }
            };
            if (period_ns > 0.0f) {
                accumulate_query_set(slot.gpu_timing.query_set, slot.gpu_timing.pending);
                accumulate_query_set(slot.pregraph_gpu_timing_query_set, slot.pregraph_gpu_timing_pending);
            }
            if (any_read) {
                gpu_pass_timings_ms.assign(totals_ms.begin(), totals_ms.end());
                std::sort(gpu_pass_timings_ms.begin(), gpu_pass_timings_ms.end(),
                         [](const auto &a, const auto &b) { return a.second > b.second; });


                auto published_timings = record.last_frame_timings->lock();
                published_timings->gpu_pass_timings_ms = snapshot_timings(gpu_pass_timings_ms);
                published_timings->has_data = true;
            }
            slot.gpu_timing.has_pending_results = false;
        }


        vector<pair<UString, f64>> cpu_pass_timings_ms;
        vector<pair<string, f64>> cpu_stage_timings_ms;
        if (slot.cpu_timing.has_pending_results) {
            unordered_map<UString, f64> totals_ms;
            for (const RenderGraph::CpuPassTiming &timing : slot.cpu_timing.pass_timings) {
                totals_ms[render_graph_pass_timing_category(timing.label.as_ustr())] += timing.duration_ms;
            }
            cpu_pass_timings_ms.assign(totals_ms.begin(), totals_ms.end());
            std::sort(cpu_pass_timings_ms.begin(), cpu_pass_timings_ms.end(),
                     [](const auto &a, const auto &b) { return a.second > b.second; });
            cpu_stage_timings_ms = slot.cpu_timing.stage_timings;

            // STURDY_PERF_LOG: per-stage CPU and per-pass GPU averages over ~1 s, so a regression names its stage instead of only moving the frame time.
            if (std::getenv("STURDY_PERF_LOG") != nullptr) {
                thread_local bool adapter_logged = false;
                if (!adapter_logged) {
                    adapter_logged = true;
                    const RHI::AdapterInfo &adapter = device->adapter_info();
                    Foundation::log_warn("PERFADAPTER name='{}' type={} backend={} vendor_id=0x{:04X} device_id=0x{:04X} driver='{}'", adapter.name,
                                         RHI::device_type_name(adapter.device_type), RHI::backend_type_name(adapter.backend), adapter.vendor_id,
                                         adapter.device_id, adapter.driver_version);
                }
                thread_local std::map<std::string, f64> sums;
                thread_local u32 samples = 0;
                for (const auto &[name, ms] : cpu_stage_timings_ms) {
                    sums["cpu:" + name] += ms;
                }
                for (const auto &[name, ms] : gpu_pass_timings_ms) {
                    sums[std::string{"gpu:"} + name.c_str()] += ms;
                }
                if (++samples >= 2000) {
                    std::string line;
                    for (const auto &[name, total] : sums) {
                        line += std::format(" {}={:.4f}", name, total / static_cast<f64>(samples));
                    }
                    Foundation::log_warn("PERFSTAGE{}", line);
                    sums.clear();
                    samples = 0;
                }
            }

            auto published_timings = record.last_frame_timings->lock();
            published_timings->cpu_pass_timings_ms = snapshot_timings(cpu_pass_timings_ms);
            published_timings->cpu_stage_timings_ms = cpu_stage_timings_ms;
            published_timings->has_data = true;
            slot.cpu_timing.has_pending_results = false;
        }

        if (!slot.fence) {
            auto fence = device->create_fence(RHI::FenceDesc{.label = "renderer frame fence"});
            if (!fence) {
                return unexpected(graphics_error_from_rhi(fence.error(), "create RHI frame fence"));
            }
            slot.fence = *fence;
        }

        const bool offscreen_output = static_cast<bool>(submission.offscreen_target);
        optional<ResolvedOffscreenRenderTarget> resolved_offscreen;
        Core::Extent2D presentation_extent{};
        if (offscreen_output) {
            resolved_offscreen = resolve_offscreen_render_target(submission.offscreen_target);
            if (!resolved_offscreen) {
                return Core::graphics_backend_error(
                    Core::GraphicsBackendErrorCode::OperationFailed,
                    "Render graph selected an unknown or destroyed off-screen target.");
            }
            presentation_extent = resolved_offscreen->extent;
        } else {
            if (Core::RendererResult resources = ensure_rhi_presentation_resources(record); !resources.has_value()) {
                return resources;
            }


            if (frame.live_resize && record.pending_present && !record.pending_present->is_done()) {
                return {};
            }
            if (Core::RendererResult drained = drain_pending_present(record, &current_frame_cpu_stage_timings_ms);
                !drained.has_value()) {
                return drained;
            }
            {
                ScopedRendererStageTimer timer{"x present housekeeping", &current_frame_cpu_stage_timings_ms};
                reclaim_completed_presentation_fences(record);
                update_present_feedback(record);
            }
            bound_present_queue(record, &current_frame_cpu_stage_timings_ms);


            const Core::Extent2D surface_extent{frame.framebuffer_width, frame.framebuffer_height};
            if (Core::is_zero(surface_extent)) {
                return {};
            }
            const bool size_changed = surface_extent != record.swapchain_extent;
            const bool should_recreate = record.rhi_swapchain_dirty || size_changed;
            if (should_recreate) {
                {
                    ScopedRendererStageTimer timer{"recreate swapchain", &current_frame_cpu_stage_timings_ms};
                    if (Core::RendererResult recreated = recreate_rhi_swapchain(
                            record, frame.frame_index, surface_extent);
                        !recreated.has_value()) {
                        return recreated;
                    }
                }
                maybe_flush_retired_swapchains(record, false);
            } else {
                maybe_flush_retired_swapchains(record, true);
            }
            if (!record.rhi_swapchain) {
                return {};
            }
            presentation_extent = record.swapchain_extent;
        }

        const RHI::PresentationResolution active_presentation =
            !offscreen_output && record.rhi_swapchain
                ? device->presentation_resolution(record.rhi_swapchain)
                : RHI::PresentationResolution{};
        const bool hdr_output = !offscreen_output &&
                                static_cast<bool>(record.presentation.hdr_enabled) &&
                                active_presentation.effective_color_space != RHI::ColorSpace::SrgbNonlinear;
        // A target whose format the shaders cannot write directly (one encoded by a finishing pass) is drawn as linear half-float into an
        // intermediate; `output_format` is what the frame's passes draw into.
        const bool offscreen_shader_encode =
            offscreen_output && offscreen_render_target_format_needs_shader_encode(resolved_offscreen->format);
        const RHI::Format output_format = offscreen_output
            ? (offscreen_shader_encode ? RHI::Format::RGBA16Float : resolved_offscreen->format)
            : active_presentation.effective_format;
        // A float off-screen target takes linear, unclamped values; an 8-bit one the same display-encoded SDR a window gets.
        const bool linear_output = offscreen_output && offscreen_render_target_format_is_linear(output_format);
        const f32 resolution_scale = std::clamp(submission.render_graph.frame.resolution_scale, 0.1f, 2.0f);
        const Core::Extent2D render_extent = glm::max(
            Core::Extent2D{std::lround(static_cast<f64>(presentation_extent.x) * resolution_scale),
                           std::lround(static_cast<f64>(presentation_extent.y) * resolution_scale)},
            Core::Extent2D{1u, 1u});
        {
            ScopedRendererStageTimer timer{"prepare scene GPU data", &current_frame_cpu_stage_timings_ms};
            if (Core::RendererResult scene_gpu_data = prepare_scene_gpu_data(record, frame.frame_index, submission); !scene_gpu_data.has_value()) {
                return scene_gpu_data;
            }
        }


        if (Core::RendererResult mesh_frame = prepare_displacement_mesh_frame(record, frame.frame_index, submission, render_extent);
            !mesh_frame.has_value()) {
            return mesh_frame;
        }

        const std::shared_ptr<const SpaceModel> space_model_snapshot = *space_model_.lock();
        // A custom visibility rule bypasses the frustum-based GPU instance culling unless the model says it is compatible.
        // The instanced path draws the original meshes and its HiZ test does not know the lens, so it is off under the lens.
        const bool gpu_instance_culling = space_model_snapshot->gpu_culling && !space_model_snapshot->item_visible &&
                                          !(submission.render_graph.frame.camera_emulation.lens_strength > 0.0f);
        const vector<InstancedBatch> instanced_batches =
            submission.render_graph.render_scene && gpu_instance_culling ? detect_instanced_batches(submission.draws) : vector<InstancedBatch>{};


        const u32 scene_frame_count = capabilities_.max_frames_in_flight;
        SceneFrameGpuResources &instance_cull_resources = record.scene_frame_resources[frame.frame_index % scene_frame_count];


        RHI::BindGroupHandle object_history_group{};
        if (submission.render_graph.render_scene && !submission.draws.empty()) {
            auto history_group = ensure_object_history_bind_group(instance_cull_resources, submission.transient_bind_groups);
            if (!history_group) {
                return unexpected(history_group.error());
            }
            object_history_group = *history_group;
        }
        if (!instanced_batches.empty()) {
            ScopedRendererStageTimer timer{"prepare instance cull GPU data", &current_frame_cpu_stage_timings_ms};
            if (Core::RendererResult prepared = prepare_instance_cull_gpu_data(instanced_batches, instance_cull_resources);
                !prepared.has_value()) {
                return prepared;
            }
        }


        vector<RenderItem> gbuffer_individual_draws_storage;
        span<const RenderItem> gbuffer_draws = submission.draws;
        if (!instanced_batches.empty()) {
            gbuffer_individual_draws_storage.reserve(submission.draws.size());
            usize batch_cursor = 0;
            for (usize i = 0; i < submission.draws.size(); ++i) {
                if (batch_cursor < instanced_batches.size() &&
                    i >= instanced_batches[batch_cursor].first_object_index &&
                    i < static_cast<usize>(instanced_batches[batch_cursor].first_object_index) + instanced_batches[batch_cursor].instance_count) {
                    if (i + 1 == static_cast<usize>(instanced_batches[batch_cursor].first_object_index) + instanced_batches[batch_cursor].instance_count) {
                        ++batch_cursor;
                    }
                    continue;
                }
                gbuffer_individual_draws_storage.push_back(submission.draws[i]);
            }
            gbuffer_draws = gbuffer_individual_draws_storage;
        }

        const bool full_path_tracing = submission.render_graph.spectral_path_tracing.mode ==
                                       SpectralRenderMode::FullPathTracing;
        // An off-screen target can carry its own multisampling (already fitted to the device); otherwise the frame's setting applies.
        const u32 frame_msaa = offscreen_output && resolved_offscreen->msaa_samples != 0
            ? resolved_offscreen->msaa_samples
            : submission.render_graph.frame.anti_aliasing.msaa_samples;
        const u32 requested_msaa = full_path_tracing ? 1u : std::min(std::max(frame_msaa, 1u), 8u);
        const u32 supported_msaa = device->limits().framebuffer_sample_counts;
        const RHI::SampleCount framebuffer_samples =
            requested_msaa >= 8u && (supported_msaa & 8u) != 0 ? RHI::SampleCount::X8 :
            requested_msaa >= 4u && (supported_msaa & 4u) != 0 ? RHI::SampleCount::X4 :
            requested_msaa >= 2u && (supported_msaa & 2u) != 0 ? RHI::SampleCount::X2 :
            RHI::SampleCount::X1;
        if (Core::RendererResult deferred_targets = ensure_frame_deferred_targets(
                slot, render_extent, submission.deferred_formats, framebuffer_samples);
            !deferred_targets.has_value()) {
            return deferred_targets;
        }

        u64 spectral_accumulation_signature = 1469598103934665603ull;


        u64 spectral_photon_signature = 1469598103934665603ull;
        bool spectral_accumulation_reset = false;
        if (full_path_tracing) {
            if (Core::RendererResult accumulation_target = ensure_spectral_accumulation_target(record, render_extent);
                !accumulation_target.has_value()) {
                return accumulation_target;
            }

            const auto hash_u64 = [&](u64 value) {
                spectral_accumulation_signature ^= value;
                spectral_accumulation_signature *= 1099511628211ull;
            };
            const auto hash_u64_both = [&](u64 value) {
                hash_u64(value);
                spectral_photon_signature ^= value;
                spectral_photon_signature *= 1099511628211ull;
            };
            const auto hash_float = [&](f32 value) { hash_u64(std::bit_cast<u32>(value)); };
            const auto hash_float_both = [&](f32 value) { hash_u64_both(std::bit_cast<u32>(value)); };
            const auto hash_matrix = [&](const glm::mat4 &matrix) {
                for (u32 column = 0; column < 4u; ++column) {
                    for (u32 row = 0; row < 4u; ++row) {
                        hash_float(matrix[column][row]);
                    }
                }
            };
            const auto hash_matrix_both = [&](const glm::mat4 &matrix) {
                for (u32 column = 0; column < 4u; ++column) {
                    for (u32 row = 0; row < 4u; ++row) {
                        hash_float_both(matrix[column][row]);
                    }
                }
            };


            hash_matrix(submission.view_projection);
            hash_u64_both(render_extent.x);
            hash_u64_both(render_extent.y);
            hash_float_both(submission.lighting.sun.direction.x);
            hash_float_both(submission.lighting.sun.direction.y);
            hash_float_both(submission.lighting.sun.direction.z);
            hash_float_both(submission.lighting.sun.radiance.x);
            hash_float_both(submission.lighting.sun.radiance.y);
            hash_float_both(submission.lighting.sun.radiance.z);
            hash_float(submission.render_graph.frame.scene.background_intensity);
            const SpectralPathTracingSettings &spectral = submission.render_graph.spectral_path_tracing;
            hash_u64_both(spectral.samples_per_pixel);
            hash_u64_both(spectral.max_bounces);
            hash_u64_both(spectral.russian_roulette_start_bounce);
            hash_u64_both(spectral.photon_count);
            hash_float_both(spectral.caustic_gather_radius);
            hash_float_both(spectral.wavelength_min_nm);
            hash_float_both(spectral.wavelength_max_nm);
            hash_u64_both(submission.draws.size());
            for (const RenderItem &item : submission.draws) {
                hash_u64_both(item.stable_id);
                hash_u64_both(item.mesh.value);
                hash_u64_both(item.material.value);
                if (const MaterialInstanceResource *material = material_instance(item.material)) {
                    hash_u64_both(material->content_revision);
                }
                hash_matrix_both(item.world_transform);
            }
            const SpectralAccumulationTarget &history = record.spectral_accumulation;
            spectral_accumulation_reset = !history.initialized ||
                history.state_signature != spectral_accumulation_signature ||
                history.last_frame_index + 1u != frame.frame_index;
        }


        HiZCullInput hiz_cull_input{};
        // The Hi-Z pyramid (and its two shaders) only serve scene culling. A frame with no scene -- a UI-only application
        // such as a launcher -- skips it entirely, so it never compiles those shaders nor allocates a pyramid the size of
        // the window: an application only pays for the shaders the frames it actually draws use.
        if (submission.render_graph.render_scene) {
        if (Core::RendererResult hiz_build_ready = ensure_hiz_build_resources(); !hiz_build_ready.has_value()) {
            return hiz_build_ready;
        }
        {
            if (Core::RendererResult pyramid_ready = ensure_hiz_pyramid(record.hiz_pyramid, render_extent);
                !pyramid_ready.has_value()) {
                return pyramid_ready;
            }
            hiz_cull_input = HiZCullInput{
                .pyramid_view = record.hiz_pyramid.full_view,
                .extent_width = record.hiz_pyramid.extent.x,
                .extent_height = record.hiz_pyramid.extent.y,
                .mip_count = record.hiz_pyramid.mip_levels,
                // The pyramid holds lens-warped depth; the culling shader projects bounds without the lens.
                .valid = record.hiz_pyramid.has_valid_data && !(submission.render_graph.frame.camera_emulation.lens_strength > 0.0f),
            };
        }
        }
        PreparedShadowFrame shadow_frame{};
        if (submission.render_graph.render_scene) {
            const SpectralIntegratorPolicy integrator_policy = spectral_integrator_policy(
                submission.render_graph.spectral_path_tracing.mode);
            const u32 requested_shadow_atlas = submission.render_graph.frame.shadows.enabled &&
                                                       integrator_policy.raster_shadow_atlas
                                                   ? submission.render_graph.frame.shadows.atlas_size
                                                   : 0u;
            const DirectionalAtlasLayout directional_layout =
                requested_shadow_atlas == 0
                    ? DirectionalAtlasLayout{}
                    : build_directional_atlas_layout(
                          span<const u32>{submission.render_graph.frame.shadows.cascade_resolutions,
                                          std::size(submission.render_graph.frame.shadows.cascade_resolutions)},
                          submission.render_graph.frame.shadows.cascade_count,
                          device->limits().max_texture_dimension_2d);
            if (Core::RendererResult shadow_targets =
                    ensure_frame_shadow_targets(slot, requested_shadow_atlas, directional_layout);
                !shadow_targets.has_value()) {
                return shadow_targets;
            }
            if (Core::RendererResult shadow_resources = ensure_shadow_lighting_resources();
                !shadow_resources.has_value()) {
                return shadow_resources;
            }
            if (auto lighting_pipeline = shadow_lighting_pipeline_for(submission.deferred_formats.scene_color);
                !lighting_pipeline) {
                return unexpected(lighting_pipeline.error());
            }
            if (Core::RendererResult shadow_prepared = prepare_shadow_frame(submission, slot.shadow_targets,
                                                                            record.directional_shadow,
                                                                            shadow_frame, render_extent);
                !shadow_prepared.has_value()) {
                return shadow_prepared;
            }
            if (Core::RendererResult atmosphere_targets = ensure_frame_atmosphere_targets(slot);
                !atmosphere_targets.has_value()) {
                return atmosphere_targets;
            }
            if (Core::RendererResult atmosphere_prepared =
                    prepare_atmosphere_frame(submission, slot.atmosphere_targets.constants_buffer);
                !atmosphere_prepared.has_value()) {
                return atmosphere_prepared;
            }
            if (Core::RendererResult atmosphere_resources = ensure_atmosphere_lut_resources();
                !atmosphere_resources.has_value()) {
                return atmosphere_resources;
            }
        }


        for (const CustomPostProcessEffect &effect : submission.render_graph.custom_post_processes) {
            if (Core::RendererResult custom_ready = ensure_custom_post_process(effect, submission.deferred_formats.scene_color); !custom_ready.has_value()) {
                return custom_ready;
            }
        }
        for (const CustomGraphPass &pass : submission.render_graph.custom_graph.passes) {
            if (pass.kind == CustomGraphPassKind::RasterEffect) {
                // A display-space effect renders in the presentation format, not the HDR scene format.
                if (Core::RendererResult ready = ensure_custom_post_process(
                        pass.raster, pass.stage == PostProcessStage::AfterToneMap
                                         ? output_format
                                         : submission.deferred_formats.scene_color);
                    !ready.has_value()) {
                    return ready;
                }
            } else if (pass.kind == CustomGraphPassKind::ComputeEffect) {
                if (Core::RendererResult ready = ensure_custom_compute_effect(pass.compute); !ready.has_value()) {
                    return ready;
                }
            }
        }
        const bool direct_overlay_presentation =
            !submission.render_graph.render_scene && !submission.render_graph.frame.tone_mapping.enabled &&
            !submission.render_graph.frame.bloom.enabled && submission.render_graph.frame.anti_aliasing.post_process == RenderSettings::PostProcessAntiAliasing::None &&
            submission.render_graph.custom_post_processes.empty() &&
            submission.render_graph.custom_graph.passes.empty() && submission.gizmo_draws.empty() &&
            std::ranges::any_of(submission.render_graph.overlay_passes,
                                [](const OverlayPass &overlay) { return static_cast<bool>(overlay.draw); });
        // HDR displays need overlays authored in sRGB scaled to the reference white and encoded for the display, over a
        // scene as much as over nothing; a transparent SDR window needs it only when there is no scene beneath.
        const bool has_overlay = std::ranges::any_of(submission.render_graph.overlay_passes,
                                                     [](const OverlayPass &overlay) { return static_cast<bool>(overlay.draw); });
        const bool direct_overlay_display_transform =
            has_overlay && (hdr_output || (direct_overlay_presentation && static_cast<bool>(record.presentation.transparent_composition)));
        f32 ui_reference_white_nits = submission.render_graph.frame.tone_mapping.hdr_paper_white_nits;
        bool platform_reference_white = false;
        if (hdr_output && record.window != nullptr) {
            if (const optional<WindowManager::WindowHdrProperties> properties =
                    record.window->hdr_properties();
                properties && properties->hdr_enabled && properties->sdr_white_level > 0.0f) {


                ui_reference_white_nits = properties->sdr_white_level * 80.0f;
                platform_reference_white = true;
            }
        }
        if (hdr_output && !submission.render_graph.overlay_passes.empty()) {
            const OverlayPass &first_overlay = submission.render_graph.overlay_passes.front();
            if (first_overlay.hdr_paper_white_nits > 0.0f) {
                ui_reference_white_nits = std::clamp(first_overlay.hdr_paper_white_nits, 10.0f, 10000.0f);
                platform_reference_white = false;
            }
            ui_reference_white_nits *= std::clamp(first_overlay.hdr_reference_white_scale, 0.05f, 8.0f);
        }
        if (hdr_output &&
            (record.ui_reference_white_nits == 0.0f ||
             std::abs(record.ui_reference_white_nits - ui_reference_white_nits) >= 0.5f)) {
            Foundation::log_info(
                "UI HDR reference white: {:.1f} nits ({}).",
                ui_reference_white_nits,
                platform_reference_white ? "window compositor SDR white" : "render-graph fallback or launcher setting");
            record.ui_reference_white_nits = ui_reference_white_nits;
        }
        if (!direct_overlay_presentation || direct_overlay_display_transform) {
            // Compile the tone-mapping shader before the graph is declared (it is an ordinary fullscreen effect).
            if (Core::RendererResult tonemap_ready = prepare_fullscreen_effect(
                    tone_mapping_effect(submission.render_graph, false), output_format);
                !tonemap_ready.has_value()) {
                return tonemap_ready;
            }
        }


        struct AcquiredImageGuard {
            WindowSurfaceRecord *record = nullptr;
            bool resolved = false;
            ~AcquiredImageGuard() noexcept {
                if (record != nullptr && !resolved) {
                    record->rhi_swapchain_dirty = true;
                }
            }
        } acquired_image_guard;


        perf_mark("m1 start to encoder");
        auto encoder = device->create_command_encoder(RHI::CommandEncoderDesc{.label = "renderer frame"});
        perf_mark("m2 create encoder");
        if (!encoder) {
            return unexpected(graphics_error_from_rhi(encoder.error(), "create RHI command encoder"));
        }


        // GPU timing needs real timestamp-query support: on WebGPU this feature isn't reliably
        // available (see WebGpuAdapter.cpp's populate_features() -- the standalone
        // wgpuCommandEncoderWriteTimestamp() call this needs was removed from the spec and isn't
        // implemented in Emscripten's JS binding even where the adapter still reports the capability
        // bit), and unconditionally trying it here regardless of debug_overlay's request threw
        // "commandEncoder.writeTimestamp is not a function" the moment any frame with the debug
        // overlay visible tried to record a timing query -- this was never checked at all before.
        const bool gpu_timing_enabled =
            submission.render_graph.frame.frame_timings && device->is_enabled(RHI::Feature::TimestampQueries);
        if (gpu_timing_enabled) {
            if (Core::RendererResult pregraph_timing = ensure_frame_pregraph_gpu_timing_target(slot);
                !pregraph_timing.has_value()) {
                return pregraph_timing;
            }
            slot.pregraph_gpu_timing_pending.clear();
            (**encoder).reset_query_set(slot.pregraph_gpu_timing_query_set, 0, kPregraphGpuTimingQueryCount);
        }
        const bool spectral_scene_active = submission.render_graph.spectral_path_tracing.mode !=
                                               SpectralRenderMode::RasterDeferred ||
                                           submission.render_graph.frame.restir_gi.enabled;
        if (spectral_scene_active) {
            if (gpu_timing_enabled) {
                (**encoder).write_timestamp(RHI::PipelineStage::AllCommands, slot.pregraph_gpu_timing_query_set, 0);
            }
            if (Core::RendererResult spectral_scene = prepare_spectral_scene_acceleration_structure(
                    **encoder, slot, submission);
                !spectral_scene.has_value()) {
                return spectral_scene;
            }
            if (gpu_timing_enabled) {
                (**encoder).write_timestamp(RHI::PipelineStage::AllCommands, slot.pregraph_gpu_timing_query_set, 1);
                slot.pregraph_gpu_timing_pending.push_back(RenderGraph::GpuPassTiming{
                    .label = UString{"pre-graph: TLAS build"_ustr},
                    .begin_query_index = 0,
                    .end_query_index = 1,
                });
            }
        }


        const bool spectral_photon_mapping = full_path_tracing &&
            submission.render_graph.spectral_path_tracing.photon_count > 0u;
        const bool spectral_photon_emission_needed = spectral_photon_mapping &&
            (!slot.spectral_photon_targets.populated ||
             slot.spectral_photon_targets.state_signature != spectral_photon_signature);


        optional<RHI::SurfaceTexture> acquired_surface;
        if (!offscreen_output) {
            auto acquired = [&]() {
                ScopedRendererStageTimer timer{"acquire swapchain texture", &current_frame_cpu_stage_timings_ms};
                return device->acquire_next_texture(record.rhi_swapchain, frame_slot_index);
            }();
            if (!acquired) {
                if (acquired.error().code == RHI::RhiErrorCode::NotReady) {
                    return {};
                }
                if (acquired.error().code == RHI::RhiErrorCode::SurfaceLost) {
                    record.rhi_swapchain_dirty = true;
                }
                return unexpected(graphics_error_from_rhi(acquired.error(), "acquire RHI swapchain texture"));
            }
            acquired_surface = *acquired;
            acquired_image_guard.record = &record;
            if (acquired_surface->suboptimal) {
                record.rhi_swapchain_dirty = true;
            }
        }

        perf_mark("m3 acquire to graph");
        RenderGraph &graph = record.graph;
        graph.reset();
        // Compute passes that asked for the async compute queue may leave the graphics queue (the graph decides which, and whether any gain from it).
        // Off with GPU pass timing (the timestamp pool is reset and read on one queue), and when the device has no second queue or no timeline semaphores.
        // `STURDY_ASYNC_COMPUTE=0|1` overrides the setting for a run.
        static const int async_compute_override = [] {
            const char *value = std::getenv("STURDY_ASYNC_COMPUTE");
            return value == nullptr || value[0] == '\0' ? -1 : (value[0] != '0' ? 1 : 0);
        }();
        const bool async_compute_frame =
            !gpu_timing_enabled &&
            (async_compute_override >= 0 ? async_compute_override != 0 : static_cast<bool>(recovery_create_info_.features.prefer_async_compute)) &&
            // Any backend with a second queue, fences that order two queues, and barriers that name stages (Vulkan's synchronization2, D3D12's
            // enhanced barriers) takes the split. Metal and WebGPU report one queue and stay on the single-queue path.
            device->is_enabled(RHI::Feature::AsyncCompute) && device->is_enabled(RHI::Feature::TimelineSynchronization) &&
            device->is_enabled(RHI::Feature::Synchronization2);
        graph.set_async_compute(async_compute_frame);
        // D3D12 keeps render-target and depth layouts to the direct queue; Vulkan has no such rule.
        graph.set_async_compute_needs_universal_layouts(recovery_create_info_.backend != RHI::BackendType::Vulkan);
        RenderGraphBlackboard &graph_resources = record.graph_resources;
        graph_resources.reset();

        const RHI::TextureHandle output_texture = offscreen_output
            ? resolved_offscreen->texture
            : acquired_surface->texture;
        const RHI::TextureViewHandle output_view = offscreen_output
            ? resolved_offscreen->view
            : acquired_surface->view;


        const bool output_uses_composition_present =
            !offscreen_output && acquired_surface->composition_present;


        if (spectral_photon_mapping) {
            if (gpu_timing_enabled) {
                (**encoder).write_timestamp(RHI::PipelineStage::AllCommands, slot.pregraph_gpu_timing_query_set, 2);
            }
            if (Core::RendererResult photon_mapping = prepare_spectral_photon_mapping(
                    **encoder, slot, submission, spectral_photon_emission_needed, spectral_photon_signature);
                !photon_mapping.has_value()) {
                return photon_mapping;
            }
            if (gpu_timing_enabled) {
                (**encoder).write_timestamp(RHI::PipelineStage::AllCommands, slot.pregraph_gpu_timing_query_set, 3);
                slot.pregraph_gpu_timing_pending.push_back(RenderGraph::GpuPassTiming{
                    .label = UString{"pre-graph: photon hash clear"_ustr},
                    .begin_query_index = 2,
                    .end_query_index = 3,
                });
            }
        }


        const steady_clock::time_point declare_graph_start = steady_clock::now();
        const RenderSettings::SceneSettings &scene_settings = submission.render_graph.frame.scene;
        const glm::vec4 background{
            scene_settings.background_color[0] * scene_settings.background_intensity,
            scene_settings.background_color[1] * scene_settings.background_intensity,
            scene_settings.background_color[2] * scene_settings.background_intensity,
            scene_settings.background_color[3],
        };
        const RenderGraphTextureHandle target_output = graph.import_texture(RenderGraphImportedTextureDesc{
            .texture = output_texture,
            .default_view = output_view,
            .format = offscreen_output ? resolved_offscreen->format : output_format,
            .extent = RHI::Extent3D{
                .width = presentation_extent.x,
                .height = presentation_extent.y,
                .depth_or_layers = 1,
            },
            .mip_levels = offscreen_output ? static_cast<u32>(resolved_offscreen->mip_views.size()) : 1u,
            .usage = offscreen_output
                ? RHI::TextureUsage::ColorAttachment | RHI::TextureUsage::Sampled |
                      RHI::TextureUsage::TransferSrc
                : RHI::TextureUsage::ColorAttachment,
            .initial_layout = offscreen_output && resolved_offscreen->initialized
                ? RHI::TextureLayout::ShaderReadOnly
                : RHI::TextureLayout::Undefined,
            .initial_stage = offscreen_output && resolved_offscreen->initialized
                ? RHI::PipelineStage::AllGraphics | RHI::PipelineStage::ComputeShader
                : RHI::PipelineStage::None,
            .initial_access = offscreen_output && resolved_offscreen->initialized
                ? RHI::AccessFlags::ShaderRead
                : RHI::AccessFlags::None,
            .final_layout = offscreen_output
                ? RHI::TextureLayout::ShaderReadOnly
                : output_uses_composition_present ? RHI::TextureLayout::General : RHI::TextureLayout::Present,
            .final_stage = offscreen_output
                ? RHI::PipelineStage::AllGraphics | RHI::PipelineStage::ComputeShader
                : output_uses_composition_present ? RHI::PipelineStage::AllCommands : RHI::PipelineStage::None,
            .final_access = offscreen_output
                ? RHI::AccessFlags::ShaderRead
                : output_uses_composition_present ? RHI::AccessFlags::MemoryRead : RHI::AccessFlags::None,
            .label = offscreen_output ? "off-screen final color"
                                      : output_uses_composition_present ? "composition color" : "swapchain color",
        });
        graph.mark_output(target_output);
        // What the frame's passes draw into: the target itself, or for a shader-encoded target a linear half-float intermediate the
        // finishing passes encode into it (see `add_offscreen_target_finalize_passes`).
        const RenderGraphTextureHandle final_output = offscreen_shader_encode
            ? graph.create_texture(RenderGraphTextureDesc{
                  .format = output_format,
                  .extent = RHI::Extent3D{.width = presentation_extent.x, .height = presentation_extent.y, .depth_or_layers = 1},
                  .usage = RHI::TextureUsage::ColorAttachment | RHI::TextureUsage::Sampled,
                  .label = "off-screen linear color (before encode)",
              })
            : target_output;
        const RHI::Extent3D frame_extent{.width = render_extent.x, .height = render_extent.y, .depth_or_layers = 1};
        RenderGraphTextureHandle gbuffer_albedo = graph.import_texture(RenderGraphImportedTextureDesc{
            .texture = slot.deferred_targets.gbuffer_albedo,
            .default_view = slot.deferred_targets.gbuffer_albedo_view,
            .format = submission.deferred_formats.albedo,
            .extent = frame_extent,
            .usage = RHI::TextureUsage::ColorAttachment | RHI::TextureUsage::Sampled |
                     RHI::TextureUsage::Storage | RHI::TextureUsage::TransferSrc,
            .initial_layout = RHI::TextureLayout::Undefined,
            .initial_stage = RHI::PipelineStage::None,
            .initial_access = RHI::AccessFlags::None,
            .label = "deferred gbuffer albedo",
        });
        RenderGraphTextureHandle gbuffer_normal = graph.import_texture(RenderGraphImportedTextureDesc{
            .texture = slot.deferred_targets.gbuffer_normal,
            .default_view = slot.deferred_targets.gbuffer_normal_view,
            .format = submission.deferred_formats.normal,
            .extent = frame_extent,
            .usage = RHI::TextureUsage::ColorAttachment | RHI::TextureUsage::Sampled |
                     RHI::TextureUsage::Storage | RHI::TextureUsage::TransferSrc,
            .initial_layout = RHI::TextureLayout::Undefined,
            .initial_stage = RHI::PipelineStage::None,
            .initial_access = RHI::AccessFlags::None,
            .label = "deferred gbuffer normal",
        });
        RenderGraphTextureHandle gbuffer_material = graph.import_texture(RenderGraphImportedTextureDesc{
            .texture = slot.deferred_targets.gbuffer_material,
            .default_view = slot.deferred_targets.gbuffer_material_view,
            .format = submission.deferred_formats.material,
            .extent = frame_extent,
            .usage = RHI::TextureUsage::ColorAttachment | RHI::TextureUsage::Sampled |
                     RHI::TextureUsage::Storage | RHI::TextureUsage::TransferSrc,
            .initial_layout = RHI::TextureLayout::Undefined,
            .initial_stage = RHI::PipelineStage::None,
            .initial_access = RHI::AccessFlags::None,
            .label = "deferred gbuffer material",
        });
        RenderGraphTextureHandle gbuffer_emissive = graph.import_texture(RenderGraphImportedTextureDesc{
            .texture = slot.deferred_targets.gbuffer_emissive,
            .default_view = slot.deferred_targets.gbuffer_emissive_view,
            .format = submission.deferred_formats.emissive,
            .extent = frame_extent,
            .usage = RHI::TextureUsage::ColorAttachment | RHI::TextureUsage::Sampled |
                     RHI::TextureUsage::Storage | RHI::TextureUsage::TransferSrc,
            .initial_layout = RHI::TextureLayout::Undefined,
            .initial_stage = RHI::PipelineStage::None,
            .initial_access = RHI::AccessFlags::None,
            .label = "deferred gbuffer emissive",
        });
        RenderGraphTextureHandle gbuffer_motion = graph.import_texture(RenderGraphImportedTextureDesc{
            .texture = slot.deferred_targets.motion,
            .default_view = slot.deferred_targets.motion_view,
            .format = submission.deferred_formats.motion,
            .extent = frame_extent,
            .usage = RHI::TextureUsage::ColorAttachment | RHI::TextureUsage::Sampled |
                     RHI::TextureUsage::Storage | RHI::TextureUsage::TransferSrc,
            .initial_layout = RHI::TextureLayout::Undefined,
            .initial_stage = RHI::PipelineStage::None,
            .initial_access = RHI::AccessFlags::None,
            .label = "deferred gbuffer motion",
        });

        const RenderGraphTextureHandle scene_color = graph.import_texture(RenderGraphImportedTextureDesc{
            .texture = slot.deferred_targets.scene_color,
            .default_view = slot.deferred_targets.scene_color_view,
            .format = submission.deferred_formats.scene_color,
            .extent = frame_extent,
            .usage = RHI::TextureUsage::ColorAttachment | RHI::TextureUsage::Sampled |
                     RHI::TextureUsage::Storage | RHI::TextureUsage::TransferSrc,
            .initial_layout = RHI::TextureLayout::Undefined,
            .initial_stage = RHI::PipelineStage::None,
            .initial_access = RHI::AccessFlags::None,
            .label = "scene color (HDR)",
        });
        const RenderGraphTextureHandle depth_texture = graph.import_texture(RenderGraphImportedTextureDesc{
            .texture = slot.deferred_targets.depth,
            .default_view = slot.deferred_targets.depth_view,
            .format = submission.deferred_formats.depth,
            .extent = frame_extent,
            .initial_layout = RHI::TextureLayout::Undefined,
            .initial_stage = RHI::PipelineStage::None,
            .initial_access = RHI::AccessFlags::None,
            .final_layout = RHI::TextureLayout::DepthStencilAttachment,
            .final_stage = RHI::PipelineStage::LateFragmentTests,
            .final_access = RHI::AccessFlags::DepthStencilAttachmentWrite,
            .label = "deferred depth",
        });
        const RenderGraphTextureHandle spectral_effect = graph.create_texture(RenderGraphTextureDesc{
            .format = RHI::Format::RGBA16Float,
            .extent = frame_extent,
            .usage = RHI::TextureUsage::Sampled | RHI::TextureUsage::Storage,
            .label = "spectral hybrid effect",
        });
        const RenderGraphTextureHandle spectral_primary_depth = graph.create_texture(RenderGraphTextureDesc{
            .format = RHI::Format::R32Float,
            .extent = frame_extent,
            .usage = RHI::TextureUsage::Sampled | RHI::TextureUsage::Storage,
            .label = "spectral primary depth",
        });
        RenderGraphTextureHandle spectral_accumulation{};
        if (full_path_tracing) {
            const bool history_initialized = record.spectral_accumulation.initialized;
            spectral_accumulation = graph.import_texture(RenderGraphImportedTextureDesc{
                .texture = record.spectral_accumulation.texture,
                .default_view = record.spectral_accumulation.view,
                .format = RHI::Format::RGBA32Float,
                .extent = frame_extent,
                .usage = RHI::TextureUsage::Storage,
                .initial_layout = history_initialized
                    ? RHI::TextureLayout::General : RHI::TextureLayout::Undefined,
                .initial_stage = history_initialized
                    ? RHI::PipelineStage::ComputeShader : RHI::PipelineStage::None,
                .initial_access = history_initialized
                    ? RHI::AccessFlags::ShaderRead | RHI::AccessFlags::ShaderWrite : RHI::AccessFlags::None,
                .final_layout = RHI::TextureLayout::General,
                .final_stage = RHI::PipelineStage::ComputeShader,
                .final_access = RHI::AccessFlags::ShaderRead | RHI::AccessFlags::ShaderWrite,
                .label = "spectral temporal accumulation",
            });
        }
        RenderGraphBufferHandle spectral_photons{};
        RenderGraphBufferHandle spectral_photon_count{};
        RenderGraphBufferHandle spectral_photon_hash_heads{};
        if (spectral_photon_mapping) {
            spectral_photons = graph.import_buffer(RenderGraphImportedBufferDesc{
                .buffer = slot.spectral_photon_targets.photons,
                .size = static_cast<u64>(slot.spectral_photon_targets.photon_capacity) * 48u,
                .label = "spectral caustic photons",
            });


            spectral_photon_count = graph.import_buffer(RenderGraphImportedBufferDesc{
                .buffer = slot.spectral_photon_targets.valid_count,
                .size = sizeof(u32),
                .initial_stage = spectral_photon_emission_needed
                    ? RHI::PipelineStage::Transfer : RHI::PipelineStage::None,
                .initial_access = spectral_photon_emission_needed
                    ? RHI::AccessFlags::TransferWrite : RHI::AccessFlags::None,
                .label = "spectral caustic photon count",
            });
            spectral_photon_hash_heads = graph.import_buffer(RenderGraphImportedBufferDesc{
                .buffer = slot.spectral_photon_targets.hash_heads,
                .size = static_cast<u64>(slot.spectral_photon_targets.hash_capacity) * sizeof(u32),
                .initial_stage = spectral_photon_emission_needed
                    ? RHI::PipelineStage::Transfer : RHI::PipelineStage::None,
                .initial_access = spectral_photon_emission_needed
                    ? RHI::AccessFlags::TransferWrite : RHI::AccessFlags::None,
                .label = "spectral caustic photon hash heads",
            });
        }
        const RHI::TextureHandle hiz_pyramid_gpu_texture = record.hiz_pyramid.texture;
        const RHI::TextureViewHandle hiz_pyramid_full_view = record.hiz_pyramid.full_view;
        const Core::Extent2D hiz_pyramid_extent = record.hiz_pyramid.extent;
        const u32 hiz_pyramid_mip_levels = record.hiz_pyramid.mip_levels;


        // No pyramid exists until a frame has rendered a scene (see the Hi-Z setup above); nothing to import before that.
        if (hiz_pyramid_gpu_texture) {
        const RenderGraphTextureHandle hiz_pyramid_texture = graph.import_texture(RenderGraphImportedTextureDesc{
            .texture = hiz_pyramid_gpu_texture,
            .default_view = hiz_pyramid_full_view,
            .format = RHI::Format::R32Float,
            .extent = RHI::Extent3D{.width = hiz_pyramid_extent.x, .height = hiz_pyramid_extent.y, .depth_or_layers = 1},
            .mip_levels = hiz_pyramid_mip_levels,
            .initial_layout = hiz_cull_input.valid ? RHI::TextureLayout::ShaderReadOnly : RHI::TextureLayout::Undefined,
            .initial_stage = hiz_cull_input.valid ? RHI::PipelineStage::ComputeShader : RHI::PipelineStage::None,
            .initial_access = hiz_cull_input.valid ? RHI::AccessFlags::ShaderRead : RHI::AccessFlags::None,
            .final_layout = RHI::TextureLayout::ShaderReadOnly,
            .final_stage = RHI::PipelineStage::ComputeShader,
            .final_access = RHI::AccessFlags::ShaderRead,
            .label = "hi-z pyramid",
        });

        graph.mark_output(hiz_pyramid_texture);
        graph_resources.publish_texture<RenderGraphSemantics::HiZPyramid>(hiz_pyramid_texture);
        }


        RenderGraphTextureHandle raster_depth = depth_texture;
        const bool multisampled = framebuffer_samples != RHI::SampleCount::X1;
        if (multisampled) {
            raster_depth = graph.import_texture(RenderGraphImportedTextureDesc{
                .texture = slot.deferred_targets.msaa_depth,
                .default_view = slot.deferred_targets.msaa_depth_view,
                .format = submission.deferred_formats.depth,
                .extent = frame_extent,
                .samples = framebuffer_samples,
                .initial_layout = RHI::TextureLayout::Undefined,
                .label = "multisampled deferred visibility depth",
            });
        }

        RenderGraphModuleBuildContext module_context{
            .graph = graph,
            .resources = graph_resources,
            .render_extent = render_extent,
            .presentation_extent = presentation_extent,
        };
        vector<RenderGraphTextureHandle> logical_graph_textures(
            submission.render_graph.custom_graph.texture_count);
        const auto map_logical_texture = [&logical_graph_textures](
                                             LogicalRenderGraphTexture logical,
                                             RenderGraphTextureHandle concrete) {
            if (logical && logical.index < logical_graph_textures.size()) {
                logical_graph_textures[logical.index] = concrete;
            }
        };
        map_logical_texture(submission.render_graph.custom_graph.deferred_scene_output, scene_color);
        graph_resources.publish_texture<RenderGraphSemantics::SceneHdrColor>(scene_color);
        graph_resources.publish_texture<RenderGraphSemantics::ResolvedSceneDepth>(depth_texture);
        graph_resources.publish_texture<RenderGraphSemantics::GBufferAlbedo>(gbuffer_albedo);
        graph_resources.publish_texture<RenderGraphSemantics::GBufferNormal>(gbuffer_normal);
        graph_resources.publish_texture<RenderGraphSemantics::GBufferMaterial>(gbuffer_material);
        graph_resources.publish_texture<RenderGraphSemantics::GBufferEmissive>(gbuffer_emissive);
        graph_resources.publish_texture<RenderGraphSemantics::GBufferMotion>(gbuffer_motion);
        graph_resources.publish_texture<RenderGraphSemantics::RasterVisibilityDepth>(raster_depth);
        graph_resources.publish_texture<RenderGraphSemantics::PresentationTarget>(final_output);
        if (submission.deferred_formats.emissive == submission.deferred_formats.scene_color) {


            graph_resources.publish_texture<RenderGraphSemantics::ReusableSceneHdrScratch>(gbuffer_emissive);
        }

        const ItemVisibilityFn *custom_visibility = space_model_snapshot->item_visible ? &space_model_snapshot->item_visible : nullptr;
        const ItemCuller camera_culler = ItemCuller::from_view_projection(
            submission.view_projection, submission.camera.world_position, custom_visibility);
        SceneFrameState scene_state{
            .instanced_batches = &instanced_batches,
            .instance_cull_resources = &instance_cull_resources,
            .hiz_cull_input = &hiz_cull_input,
            .shadow_frame = &shadow_frame,
            .object_history_group = object_history_group,
            .gbuffer_draws = gbuffer_draws,
            .culler = camera_culler,
            .full_path_tracing = full_path_tracing,
            .multisampled = multisampled,
            .hybrid_spectral = submission.render_graph.render_scene &&
                               submission.render_graph.spectral_path_tracing.mode != SpectralRenderMode::RasterDeferred &&
                               submission.render_graph.spectral_path_tracing.mode != SpectralRenderMode::FullPathTracing,
            .spectral_photon_emission_needed = spectral_photon_emission_needed,
            .spectral_photon_mapping = spectral_photon_mapping,
            .spectral_accumulation_reset = spectral_accumulation_reset,
            .spectral_effect = spectral_effect,
            .spectral_primary_depth = spectral_primary_depth,
            .spectral_accumulation = spectral_accumulation,
            .spectral_photons = spectral_photons,
            .spectral_photon_count = spectral_photon_count,
            .spectral_photon_hash_heads = spectral_photon_hash_heads,
        };
        BuiltinFrameState builtin_state{
            .submission = &submission,
            .record = &record,
            .slot = &slot,
            .gbuffer_motion = gbuffer_motion,
            .depth_texture = depth_texture,
            .logical_graph_textures = &logical_graph_textures,
            .map_logical_texture = map_logical_texture,
            .frame_slot_index = frame_slot_index,
            .framebuffer_samples = framebuffer_samples,
            .background = background,
            .scene = &scene_state,
        };
        // Command buffers features add through `FrameBuildContext::extra_command_buffers`; freed here if the frame fails before they are submitted.
        struct PrepareCommandBuffers {
            RHI::RhiDevice *device = nullptr;
            vector<RHI::CommandBufferHandle> handles;
            ~PrepareCommandBuffers() {
                for (RHI::CommandBufferHandle handle : handles) {
                    if (handle && device != nullptr) {
                        device->destroy_command_buffer(handle);
                    }
                }
            }
        } prepare_command_buffers{.device = device};

        // Per-frame constant buffers come from (and go back to) the renderer's pool.
        submission.transient_buffers.pool = &transient_buffer_pool_;
        submission.transient_buffers.device_generation = device_generation_;
        perf_mark("m4 graph setup");
        FrameBuildContext frame_context{
            .renderer = *this,
            .graph = graph,
            .resources = graph_resources,
            .module = module_context,
            .settings = submission.render_graph,
            .device = *device,
            .transient_bind_groups = submission.transient_bind_groups,
            .output_format = output_format,
            .hdr_output = hdr_output,
            .hdr_color_space = record.presentation.effective_hdr_color_space(),
            .linear_output = linear_output,
            .direct_overlay_presentation = direct_overlay_presentation,
            .final_output = final_output,
            .encoder = &**encoder,
            .surface = record.surface,
            .frame_slot_index = frame_slot_index,
            .frame_index = frame.frame_index,
            .transient_buffers = &submission.transient_buffers,
            .extra_command_buffers = &prepare_command_buffers.handles,
            .deferred_formats = submission.deferred_formats,
            .camera = submission.camera,
            .exposure = submission.lighting.exposure,
            .view_projection = submission.view_projection,
            .framebuffer_samples = framebuffer_samples,
            .transient_render_bundles = &submission.transient_render_bundles,
            .retired_text_atlas_resources = &submission.retired_text_atlas_resources,
            .overlay_display_transform = direct_overlay_display_transform,
            .overlay_reference_white_nits = ui_reference_white_nits,
            .overlay_clear_color = static_cast<bool>(record.presentation.transparent_composition)
                                       ? RHI::ClearColor{0.0f, 0.0f, 0.0f, 0.0f}
                                       : RHI::ClearColor{background.r, background.g, background.b, 1.0f},
            .builtin = &builtin_state,
        };
        if (offscreen_output) {
            // Run by the `offscreen_finalize` pipeline feature, last in the Post stage.
            builtin_state.offscreen_finalize = [&]() -> Core::RendererResult {
                return add_offscreen_target_finalize_passes(graph, target_output, offscreen_shader_encode ? final_output : RenderGraphTextureHandle{},
                                                            *resolved_offscreen, submission.transient_bind_groups);
            };
        }
        // A snapshot, so features can be rearranged from any thread without racing this frame.
        const FramePipeline frame_pipeline = *frame_pipeline_.lock();
        const std::array<FrameFeatureFn, 2> stage_drivers = *frame_stage_drivers_.lock();
        // A stage runs through its driver (the node graph) when one is installed, otherwise through the pipeline's features.
        const auto build_stage = [&](FrameStage stage) -> Core::RendererResult {
            const FrameFeatureFn &driver = stage_drivers[stage == FrameStage::Scene ? 0 : 1];
            return driver ? driver(frame_context) : frame_pipeline.build(frame_context, stage);
        };


        RenderGraphTextureHandle directional_shadow_atlas{};
        if (shadow_frame.directional_atlas_used) {
            directional_shadow_atlas = graph.import_texture(RenderGraphImportedTextureDesc{
                .texture = slot.shadow_targets.directional_atlas,
                .default_view = slot.shadow_targets.directional_atlas_view,
                .format = slot.shadow_targets.format,
                .extent = RHI::Extent3D{.width = slot.shadow_targets.directional_layout.width,
                                        .height = slot.shadow_targets.directional_layout.height,
                                        .depth_or_layers = 1},
                .initial_layout = RHI::TextureLayout::Undefined,
                .initial_stage = RHI::PipelineStage::None,
                .initial_access = RHI::AccessFlags::None,
                .final_layout = RHI::TextureLayout::ShaderReadOnly,
                .final_stage = RHI::PipelineStage::FragmentShader,
                .final_access = RHI::AccessFlags::ShaderRead,
                .label = "directional shadow atlas",
            });
        }

        RenderGraphTextureHandle shadow_atlas{};
        if (shadow_frame.atlas_used) {
            shadow_atlas = graph.import_texture(RenderGraphImportedTextureDesc{
                .texture = slot.shadow_targets.atlas,
                .default_view = slot.shadow_targets.atlas_view,
                .format = slot.shadow_targets.format,
                .extent = RHI::Extent3D{.width = slot.shadow_targets.atlas_size,
                                        .height = slot.shadow_targets.atlas_size,
                                        .depth_or_layers = 1},
                .initial_layout = RHI::TextureLayout::Undefined,
                .initial_stage = RHI::PipelineStage::None,
                .initial_access = RHI::AccessFlags::None,
                .final_layout = RHI::TextureLayout::ShaderReadOnly,
                .final_stage = RHI::PipelineStage::FragmentShader,
                .final_access = RHI::AccessFlags::ShaderRead,
                .label = "raster shadow atlas",
            });
        }


        if (directional_shadow_atlas) {
            graph_resources.publish_texture<RenderGraphSemantics::DirectionalShadowAtlas>(directional_shadow_atlas);
        }
        if (shadow_atlas) {
            graph_resources.publish_texture<RenderGraphSemantics::PunctualShadowAtlas>(shadow_atlas);
        }


        RenderGraphTextureHandle transmittance_lut{};
        RenderGraphTextureHandle multi_scattering_lut{};
        RenderGraphTextureHandle sky_view_lut{};
        // The scene-half features (instance culling, shadow maps, z prepass, G-buffer, HiZ build) run here. Whatever they
        // publish on the blackboard is what the passes below consume, so a replaced feature's textures are picked up.
        if (Core::RendererResult scene_features = build_stage(FrameStage::Scene);
            !scene_features.has_value()) {
            return scene_features;
        }
        gbuffer_albedo = graph_resources.texture<RenderGraphSemantics::GBufferAlbedo>();
        gbuffer_normal = graph_resources.texture<RenderGraphSemantics::GBufferNormal>();
        gbuffer_material = graph_resources.texture<RenderGraphSemantics::GBufferMaterial>();
        gbuffer_emissive = graph_resources.texture<RenderGraphSemantics::GBufferEmissive>();
        gbuffer_motion = graph_resources.texture<RenderGraphSemantics::GBufferMotion>();
        directional_shadow_atlas = graph_resources.texture<RenderGraphSemantics::DirectionalShadowAtlas>();
        shadow_atlas = graph_resources.texture<RenderGraphSemantics::PunctualShadowAtlas>();
        transmittance_lut = graph_resources.texture<RenderGraphSemantics::TransmittanceLut>();
        multi_scattering_lut = graph_resources.texture<RenderGraphSemantics::MultiScatteringLut>();
        sky_view_lut = graph_resources.texture<RenderGraphSemantics::SkyViewLut>();

        const RenderGraphTextureHandle scene_before_bloom =
            graph_resources.texture<RenderGraphSemantics::SceneHdrColor>();


        if (Core::RendererResult built = build_stage(FrameStage::Post); !built.has_value()) {
            return built;
        }

        if (submission.render_graph.frame.frame_timings) {
            const f64 seconds = duration<f64>(steady_clock::now() - declare_graph_start).count();
            current_frame_cpu_stage_timings_ms.emplace_back("declare render graph", seconds * 1000.0);
        }
        if (gpu_timing_enabled) {


            const RenderGraph::CompileResult precompiled = graph.compile();
            const u32 pass_count = precompiled.has_value() ? static_cast<u32>(precompiled->order.size()) : 0;
            if (Core::RendererResult timing_target = ensure_frame_gpu_timing_target(slot, pass_count);
                !timing_target.has_value()) {
                return timing_target;
            }
        }
        // Uploads other features recorded on encoders of their own go first, ahead of the graph's command buffers.
        RenderGraphMultiQueue multi_queue;
        vector<RHI::CommandBufferHandle> frame_command_buffers = std::move(prepare_command_buffers.handles);
        prepare_command_buffers.handles.clear();
        {
            perf_mark("m5 after declare to execute");
            ScopedRendererStageTimer timer{"execute render graph", &current_frame_cpu_stage_timings_ms};


            if (async_compute_frame) {
                RenderGraphQueueSync &sync = record.async_queue_sync;
                if (!sync.graphics) {
                    if (auto created = device->create_semaphore(RHI::SemaphoreDesc{.initial_value = 0, .label = "frame graphics timeline"})) {
                        sync.graphics = *created;
                    }
                }
                if (!sync.compute) {
                    if (auto created = device->create_semaphore(RHI::SemaphoreDesc{.initial_value = 0, .label = "frame async compute timeline"})) {
                        sync.compute = *created;
                    }
                }
                if (sync.graphics && sync.compute) {
                    multi_queue.sync = &sync;
                }
            }
            Core::RendererResult graph_result = gpu_timing_enabled
                ? graph.execute_parallel(*device, std::move(*encoder), RHI::QueueLane{}, frame_command_buffers,
                                         slot.gpu_timing.query_set, &slot.gpu_timing.pending,
                                         &slot.cpu_timing.pass_timings)
                : graph.execute_parallel(*device, std::move(*encoder), RHI::QueueLane{}, frame_command_buffers, {}, nullptr, nullptr,
                                         multi_queue.sync != nullptr ? &multi_queue : nullptr);
            if (!graph_result.has_value()) {
                // A failed frame still creates real GPU objects before hitting the error — render
                // bundles, bind groups, buffers, and transient graph textures from whichever passes
                // ran before the one that failed. The success path below hands these to `slot` for
                // deferred destruction once the GPU is done with them; skipping that here (as this
                // used to) leaked every one of them on every failed frame. That went unnoticed
                // because failures were rare, but a bug that fails every frame turns it into a fast
                // leak: the render-bundle descriptor heap is a small fixed allocation, and it was
                // exhausted (and reporting an unrelated, more confusing error) within about two
                // seconds of a bug that fails 100% of frames.
                graph.destroy_transient_resources(*device);
                for (RHI::CommandBufferHandle command_buffer : frame_command_buffers) {
                    if (command_buffer) {
                        device->destroy_command_buffer(command_buffer);
                    }
                }
                for (RHI::BindGroupHandle group : submission.transient_bind_groups) {
                    if (group) {
                        device->destroy_bind_group(group);
                    }
                }
                for (RHI::BufferHandle buffer : submission.transient_buffers) {
                    release_transient_buffer(*device, &transient_buffer_pool_, buffer);
                }
                for (RHI::RenderBundleHandle bundle : submission.transient_render_bundles) {
                    if (bundle) {
                        device->destroy_render_bundle(bundle);
                    }
                }
                return graph_result;
            }
            if (gpu_timing_enabled) {
                slot.gpu_timing.has_pending_results = true;
                slot.cpu_timing.has_pending_results = true;
            }
            last_async_compute_passes_.store(multi_queue.async_compute_passes, std::memory_order_relaxed);
        }

        const span<const RHI::SurfaceTexture> presented_textures = acquired_surface
            ? span<const RHI::SurfaceTexture>{&*acquired_surface, 1}
            : span<const RHI::SurfaceTexture>{};
        {
            ScopedRendererStageTimer timer{"submit RHI frame", &current_frame_cpu_stage_timings_ms};
            std::optional<RHI::RhiError> submit_error;
            if (multi_queue.submissions.empty()) {
                const RHI::SubmitDesc submit_desc{
                    .command_buffers = span<const RHI::CommandBufferHandle>{frame_command_buffers.data(), frame_command_buffers.size()},
                    .waits = {},
                    .signals = {},
                    .presented_textures = presented_textures,
                    .fence = slot.fence,
                    .flags = RHI::SubmitFlags::OneShot,
                    .label = "renderer frame submit",
                };
                if (auto submitted = device->submit(submit_desc); !submitted) {
                    submit_error = submitted.error();
                }
            } else {
                // The frame was split between the graphics and the compute queue: one submission per chunk, in order. The acquire wait goes on the
                // first graphics submission and the render-finished signal and the fence on the last, which also waits for the last compute chunk.
                usize first_graphics = multi_queue.submissions.size();
                usize last_graphics = 0;
                for (usize i = 0; i < multi_queue.submissions.size(); ++i) {
                    if (multi_queue.submissions[i].queue == RHI::QueueClass::Graphics) {
                        first_graphics = std::min(first_graphics, i);
                        last_graphics = i;
                    }
                }
                for (usize i = 0; i < multi_queue.submissions.size() && !submit_error; ++i) {
                    const RenderGraphQueueSubmission &part = multi_queue.submissions[i];
                    const bool graphics = part.queue == RHI::QueueClass::Graphics;
                    RHI::SubmitFlags flags = RHI::SubmitFlags::OneShot;
                    span<const RHI::SurfaceTexture> presented{};
                    if (graphics && i == first_graphics) {
                        presented = presented_textures;
                        if (first_graphics != last_graphics) {
                            flags = flags | RHI::SubmitFlags::PresentWaitOnly;
                        }
                    }
                    if (graphics && i == last_graphics) {
                        presented = presented_textures;
                        if (first_graphics != last_graphics) {
                            flags = flags | RHI::SubmitFlags::PresentSignalOnly;
                        }
                    }
                    const RHI::SubmitDesc submit_desc{
                        .queue = RHI::QueueLane{part.queue, 0},
                        .command_buffers = span<const RHI::CommandBufferHandle>{part.command_buffers},
                        .waits = span<const RHI::QueueSemaphoreWait>{part.waits},
                        .signals = span<const RHI::QueueSemaphoreSignal>{part.signals},
                        .presented_textures = presented,
                        .fence = graphics && i == last_graphics ? slot.fence : RHI::FenceHandle{},
                        .flags = flags,
                        .label = graphics ? "renderer frame graphics" : "renderer frame async compute",
                    };
                    if (auto submitted = device->submit(submit_desc); !submitted) {
                        submit_error = submitted.error();
                    }
                }
                if (submit_error && multi_queue.advanced_sync && multi_queue.sync != nullptr) {
                    // Chunks that were never submitted would leave later frames waiting for values nobody signals: bring both timelines to the end.
                    (void)device->signal_semaphore(multi_queue.sync->graphics, multi_queue.sync->graphics_value);
                    (void)device->signal_semaphore(multi_queue.sync->compute, multi_queue.sync->compute_value);
                }
            }
            if (submit_error) {
                if (!multi_queue.submissions.empty()) {
                    (void)device->wait_idle(); // some of the chunks may already be running on the command buffers about to be freed
                }
                graph.destroy_transient_resources(*device);
                for (RHI::CommandBufferHandle command_buffer : frame_command_buffers) {
                    device->destroy_command_buffer(command_buffer);
                }
                return unexpected(graphics_error_from_rhi(*submit_error, "submit RHI frame"));
            }
        }


        acquired_image_guard.resolved = true;


        perf_mark("m6 execute end to bookkeeping");
        slot.command_buffers = std::move(frame_command_buffers);
        slot.transient_textures = std::move(submission.retired_text_atlas_resources.textures);
        slot.transient_texture_views = std::move(submission.retired_text_atlas_resources.texture_views);
        graph.take_transient_resources(slot.transient_textures, slot.transient_texture_views);
        // Textures replaced or destroyed since the last submit may still be sampled by frames already in flight; this
        // slot's fence signals after all of them, so it frees them.
        move_retired_texture_gpu_to_slot(slot);
        move_retired_geometry_to_slot(slot);
        slot.transient_bind_groups.insert(slot.transient_bind_groups.end(),
                                          submission.transient_bind_groups.begin(),
                                          submission.transient_bind_groups.end());
        slot.transient_buffers.insert(slot.transient_buffers.end(),
                                      submission.transient_buffers.begin(),
                                      submission.transient_buffers.end());
        slot.transient_render_bundles.insert(slot.transient_render_bundles.end(),
                                             submission.transient_render_bundles.begin(),
                                             submission.transient_render_bundles.end());
        submission.transient_bind_groups.clear();
        submission.transient_buffers.clear();
        submission.transient_render_bundles.clear();
        slot.submitted = true;
        if (full_path_tracing) {
            record.spectral_accumulation.initialized = true;
            record.spectral_accumulation.state_signature = spectral_accumulation_signature;
            record.spectral_accumulation.last_frame_index = frame.frame_index;
        }

        if (offscreen_output) {
            mark_offscreen_render_target_initialized(submission.offscreen_target);
        } else {


            ScopedRendererStageTimer timer{"issue present", &current_frame_cpu_stage_timings_ms};


            const RHI::PresentationResolution presentation = device->presentation_resolution(record.rhi_swapchain);
            RHI::FenceHandle completion_fence{};
            if (presentation.supports_completion_fence) {
                auto created_fence = device->create_fence(RHI::FenceDesc{.label = "renderer present completion fence"});
                if (!created_fence) {
                    return unexpected(graphics_error_from_rhi(created_fence.error(), "create present completion fence"));
                }
                completion_fence = *created_fence;
                record.active_presentation_completion_fences.push_back(completion_fence);
                record.pending_present_completion_fence = completion_fence;
            }
            RHI::PresentDesc present_desc{
                .texture = *acquired_surface,
                .completion_fence = completion_fence,
                .label = "renderer present",
            };
            if (record.present_timing_caps.present_id) {
                present_desc.present_id = record.next_present_id++;
                if (record.present_feedback) {
                    auto state = record.present_feedback->lock();
                    state->feedback.last_present_id = present_desc.present_id;
                    state->pending_starts.emplace_back(present_desc.present_id, record.frame_start_steady_ns);
                    // Results that never arrive (dropped frames) must not grow this without bound.
                    if (state->pending_starts.size() > 128) {
                        state->pending_starts.erase(state->pending_starts.begin(), state->pending_starts.begin() + 64);
                    }
                }
            }
            // A backend whose presentation shares queue state with ordinary submission cannot have
            // present running while this thread carries on into the next frame -- on WebGPU the two
            // would record into the same queue at once. Such a backend presents inline here.
            if (backend_allows_async_presentation()) {
                record.pending_present = presentation_coordinator_for(presentation.present_queue_is_compute).enqueue(
                    device, present_desc, &record.last_present_lock_wait_ms);
            } else {
                record.pending_present_inline =
                    device->present(present_desc, &record.last_present_lock_wait_ms);
            }
        }

        if (submission.render_graph.frame.execution_mode == RenderSettings::ExecutionMode::WaitForCompletion) {
            ScopedRendererStageTimer timer{"wait explicitly requested frame completion", &current_frame_cpu_stage_timings_ms};
            auto waited = device->wait_fences(span<const RHI::FenceHandle>{&slot.fence, 1}, true);
            if (!waited) {
                return unexpected(graphics_error_from_rhi(waited.error(), "wait explicitly requested frame completion"));
            }
            if (!*waited) {
                return Core::graphics_backend_error(Core::GraphicsBackendErrorCode::OperationFailed,
                                                    "wait explicitly requested frame completion: vkWaitForFences timed out.");
            }


            if (Core::RendererResult drained = drain_pending_present(record, &current_frame_cpu_stage_timings_ms);
                !drained.has_value()) {
                return drained;
            }
        }


        current_frame_cpu_stage_timings_ms.emplace_back(
            "x total in frame function", duration<f64>(steady_clock::now() - perf_frame_started).count() * 1000.0);
        if (gpu_timing_enabled) {
            slot.cpu_timing.stage_timings = std::move(current_frame_cpu_stage_timings_ms);
            slot.cpu_timing.stage_timings.insert(slot.cpu_timing.stage_timings.end(),
                                                 submission.pre_dispatch_stage_timings_ms.begin(),
                                                 submission.pre_dispatch_stage_timings_ms.end());
        }
        return {};
    }

    /// Finds or creates the frame deferred targets required by the operation.
    ///
    /// @param slot Binding or storage slot addressed by the operation.
    /// @param extent `extent` value used by the operation.
    /// @param formats Format used for the resource, render target, or conversion.
    /// @param samples `samples` value used by the operation.
    ///
    /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
    /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
    /// @note Error/status alternatives explicitly produced by this implementation include `GraphicsBackendErrorCode::OperationFailed`.
    Core::RendererResult Renderer::ensure_frame_deferred_targets(FrameInFlight &slot,
                                                                  Core::Extent2D extent,
                                                                  const DeferredTargetFormats &formats,
                                                                  RHI::SampleCount samples) {
        ZoneScopedN("Renderer::ensure_frame_deferred_targets");
        RHI::RhiDevice *device = rhi_device();
        if (device == nullptr) {
            return Core::graphics_backend_error(Core::GraphicsBackendErrorCode::OperationFailed,
                                                "Renderer RHI device is unavailable.");
        }
        const auto fits = [&](const FrameDeferredTargets &targets) noexcept {
            return targets.gbuffer_albedo &&
                targets.depth &&
                targets.extent.x == extent.x &&
                targets.extent.y == extent.y &&
                targets.formats.albedo == formats.albedo &&
                targets.formats.normal == formats.normal &&
                targets.formats.material == formats.material &&
                targets.formats.emissive == formats.emissive &&
                targets.formats.scene_color == formats.scene_color &&
                targets.formats.motion == formats.motion &&
                targets.formats.depth == formats.depth &&
                targets.samples == samples;
        };
        if (fits(slot.deferred_targets)) {
            return {};
        }
        // A set parked by an earlier view of another size or sample count may fit: swap it in rather than rebuilding it.
        // (Rebuilding every frame is what happens when the window and an off-screen view share a slot and alternate.)
        for (FrameDeferredTargets &parked : slot.parked_deferred_targets) {
            if (fits(parked)) {
                std::swap(slot.deferred_targets, parked);
                if (!parked.gbuffer_albedo) {
                    // The set swapped out was empty: nothing to keep.
                    slot.parked_deferred_targets.erase(slot.parked_deferred_targets.begin() +
                                                       (&parked - slot.parked_deferred_targets.data()));
                }
                return {};
            }
        }
        // No set fits: park the current one (if it holds anything) and build a new one. The cache is small; the oldest
        // parked set is destroyed when it is full.
        constexpr usize max_parked_deferred_target_sets = 3;
        if (slot.deferred_targets.gbuffer_albedo) {
            slot.parked_deferred_targets.push_back(std::move(slot.deferred_targets));
            if (slot.parked_deferred_targets.size() > max_parked_deferred_target_sets) {
                destroy_deferred_target_set(slot.parked_deferred_targets.front());
                slot.parked_deferred_targets.erase(slot.parked_deferred_targets.begin());
            }
        }
        slot.deferred_targets = {};
        // Building a set is costly at large sizes; a view that does it every frame (several views sharing a slot, or a size that keeps
        // changing) shows up here, with the log's call-site location, in the trace log.
        Foundation::log_trace("Deferred targets built: {}x{} at {}x multisampling (slot {} keeps {} parked set(s))", extent.x, extent.y,
                              static_cast<unsigned>(samples), static_cast<const void *>(&slot), slot.parked_deferred_targets.size());

        auto create_target = [&](RHI::Format format, RHI::TextureUsage usage, const char *label,
                                 RHI::SampleCount target_samples = RHI::SampleCount::X1)
            -> Core::RendererExpected<pair<RHI::TextureHandle, RHI::TextureViewHandle>> {
            auto texture = device->create_texture(RHI::TextureDesc{
                .dimension = RHI::TextureDimension::Dim2D,
                .format = format,
                .extent = RHI::Extent3D{.width = extent.x, .height = extent.y, .depth_or_layers = 1},
                .mip_levels = 1,
                .samples = target_samples,
                .usage = usage,
                .label = label,
            });
            if (!texture) {
                return unexpected(graphics_error_from_rhi(texture.error(), label));
            }
            auto view = device->create_texture_view(RHI::TextureViewDesc{
                .texture = *texture,
                .view_type = RHI::TextureViewType::View2D,
                .label = label,
            });
            if (!view) {
                device->destroy_texture(*texture);
                return unexpected(graphics_error_from_rhi(view.error(), label));
            }
            return pair<RHI::TextureHandle, RHI::TextureViewHandle>{*texture, *view};
        };

        constexpr RHI::TextureUsage color_usage = RHI::TextureUsage::ColorAttachment |
                                                  RHI::TextureUsage::Sampled |
                                                  RHI::TextureUsage::Storage |
                                                  RHI::TextureUsage::TransferSrc;
        auto albedo = create_target(formats.albedo, color_usage, "persistent deferred gbuffer albedo");
        if (!albedo) return unexpected(albedo.error());
        auto normal = create_target(formats.normal, color_usage, "persistent deferred gbuffer normal");
        if (!normal) {
            device->destroy_texture_view(albedo->second);
            device->destroy_texture(albedo->first);
            return unexpected(normal.error());
        }
        auto material = create_target(formats.material, color_usage, "persistent deferred gbuffer material");
        if (!material) {
            device->destroy_texture_view(normal->second);
            device->destroy_texture(normal->first);
            device->destroy_texture_view(albedo->second);
            device->destroy_texture(albedo->first);
            return unexpected(material.error());
        }
        auto emissive = create_target(formats.emissive, color_usage, "persistent deferred gbuffer emissive");
        if (!emissive) {
            device->destroy_texture_view(material->second);
            device->destroy_texture(material->first);
            device->destroy_texture_view(normal->second);
            device->destroy_texture(normal->first);
            device->destroy_texture_view(albedo->second);
            device->destroy_texture(albedo->first);
            return unexpected(emissive.error());
        }
        auto scene_color = create_target(formats.scene_color, color_usage, "persistent scene color");
        if (!scene_color) {
            device->destroy_texture_view(emissive->second);
            device->destroy_texture(emissive->first);
            device->destroy_texture_view(material->second);
            device->destroy_texture(material->first);
            device->destroy_texture_view(normal->second);
            device->destroy_texture(normal->first);
            device->destroy_texture_view(albedo->second);
            device->destroy_texture(albedo->first);
            return unexpected(scene_color.error());
        }
        auto motion = create_target(formats.motion, color_usage, "persistent deferred motion");
        if (!motion) {
            device->destroy_texture_view(scene_color->second);
            device->destroy_texture(scene_color->first);
            device->destroy_texture_view(emissive->second);
            device->destroy_texture(emissive->first);
            device->destroy_texture_view(material->second);
            device->destroy_texture(material->first);
            device->destroy_texture_view(normal->second);
            device->destroy_texture(normal->first);
            device->destroy_texture_view(albedo->second);
            device->destroy_texture(albedo->first);
            return unexpected(motion.error());
        }
        auto depth = create_target(formats.depth,
                                   RHI::TextureUsage::DepthStencilAttachment | RHI::TextureUsage::Sampled,
                                   "persistent deferred depth");
        if (!depth) {
            device->destroy_texture_view(motion->second);
            device->destroy_texture(motion->first);
            device->destroy_texture_view(scene_color->second);
            device->destroy_texture(scene_color->first);
            device->destroy_texture_view(emissive->second);
            device->destroy_texture(emissive->first);
            device->destroy_texture_view(material->second);
            device->destroy_texture(material->first);
            device->destroy_texture_view(normal->second);
            device->destroy_texture(normal->first);
            device->destroy_texture_view(albedo->second);
            device->destroy_texture(albedo->first);
            return unexpected(depth.error());
        }

        slot.deferred_targets = FrameDeferredTargets{
            .extent = extent,
            .formats = formats,
            .samples = samples,
            .gbuffer_albedo = albedo->first,
            .gbuffer_albedo_view = albedo->second,
            .gbuffer_normal = normal->first,
            .gbuffer_normal_view = normal->second,
            .gbuffer_material = material->first,
            .gbuffer_material_view = material->second,
            .gbuffer_emissive = emissive->first,
            .gbuffer_emissive_view = emissive->second,
            .motion = motion->first,
            .motion_view = motion->second,
            .scene_color = scene_color->first,
            .scene_color_view = scene_color->second,
            .depth = depth->first,
            .depth_view = depth->second,
        };
        if (samples != RHI::SampleCount::X1) {


            auto msaa_depth = create_target(
                formats.depth,
                RHI::TextureUsage::DepthStencilAttachment | RHI::TextureUsage::Sampled,
                "multisampled deferred visibility depth",
                samples);
            if (!msaa_depth) {
                destroy_deferred_target_set(slot.deferred_targets);
                return unexpected(msaa_depth.error());
            }
            slot.deferred_targets.msaa_depth = msaa_depth->first;
            slot.deferred_targets.msaa_depth_view = msaa_depth->second;
        }
        return {};
    }

    /// Destroys the frame deferred targets identified by the supplied parameters.
    ///
    /// @param slot Binding or storage slot addressed by the operation.
    ///
    /// @return Returns the value produced by the operation.
    /// @note This function does not throw exceptions.
    void Renderer::destroy_frame_deferred_targets(FrameInFlight &slot) noexcept {
        ZoneScopedN("Renderer::destroy_frame_deferred_targets");
        destroy_deferred_target_set(slot.deferred_targets);
        for (FrameDeferredTargets &parked : slot.parked_deferred_targets) {
            destroy_deferred_target_set(parked);
        }
        slot.parked_deferred_targets.clear();
    }

    void Renderer::destroy_deferred_target_set(FrameDeferredTargets &targets) noexcept {
        RHI::RhiDevice *device = rhi_device();
        if (device != nullptr) {
            auto destroy_target = [device](RHI::TextureHandle texture, RHI::TextureViewHandle view) noexcept {
                if (view) {
                    device->destroy_texture_view(view);
                }
                if (texture) {
                    device->destroy_texture(texture);
                }
            };
            destroy_target(targets.gbuffer_albedo, targets.gbuffer_albedo_view);
            destroy_target(targets.gbuffer_normal, targets.gbuffer_normal_view);
            destroy_target(targets.gbuffer_material, targets.gbuffer_material_view);
            destroy_target(targets.gbuffer_emissive, targets.gbuffer_emissive_view);
            destroy_target(targets.scene_color, targets.scene_color_view);
            destroy_target(targets.motion, targets.motion_view);
            destroy_target(targets.depth, targets.depth_view);
            destroy_target(targets.msaa_depth, targets.msaa_depth_view);
        }
        targets = {};
    }

    /// Finds or creates the frame GPU timing target required by the operation.
    ///
    /// @param slot Binding or storage slot addressed by the operation.
    /// @param required_pass_count Number of elements or operations to process.
    ///
    /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
    /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
    /// @note Error/status alternatives explicitly produced by this implementation include `GraphicsBackendErrorCode::OperationFailed`.
    Core::RendererResult Renderer::ensure_frame_gpu_timing_target(FrameInFlight &slot, u32 required_pass_count) {
        ZoneScopedN("Renderer::ensure_frame_gpu_timing_target");
        const u32 required_capacity = required_pass_count * 2;
        if (required_capacity == 0 || slot.gpu_timing.capacity >= required_capacity) {
            return {};
        }
        RHI::RhiDevice *device = rhi_device();
        if (device == nullptr) {
            return Core::graphics_backend_error(Core::GraphicsBackendErrorCode::OperationFailed,
                                                "Renderer RHI device is unavailable.");
        }


        destroy_frame_gpu_timing_target(slot);


        const u32 capacity = required_capacity + 16;
        auto query_set = device->create_query_set(RHI::QuerySetDesc{
            .type = RHI::QueryType::Timestamp,
            .count = capacity,
            .label = "renderer gpu pass timing",
        });
        if (!query_set) {
            return unexpected(graphics_error_from_rhi(query_set.error(), "create GPU pass timing query set"));
        }
        slot.gpu_timing.query_set = *query_set;
        slot.gpu_timing.capacity = capacity;
        return {};
    }

    /// Destroys the frame GPU timing target identified by the supplied parameters.
    ///
    /// @param slot Binding or storage slot addressed by the operation.
    ///
    /// @return Returns the value produced by the operation.
    /// @note This function does not throw exceptions.
    void Renderer::destroy_frame_gpu_timing_target(FrameInFlight &slot) noexcept {
        ZoneScopedN("Renderer::destroy_frame_gpu_timing_target");
        if (RHI::RhiDevice *device = rhi_device(); device != nullptr && slot.gpu_timing.query_set) {
            device->destroy_query_set(slot.gpu_timing.query_set);
        }
        slot.gpu_timing = {};
    }

    /// Finds or creates the frame pregraph GPU timing target required by the operation.
    ///
    /// @param slot Binding or storage slot addressed by the operation.
    ///
    /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
    /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
    /// @note Error/status alternatives explicitly produced by this implementation include `GraphicsBackendErrorCode::OperationFailed`.
    Core::RendererResult Renderer::ensure_frame_pregraph_gpu_timing_target(FrameInFlight &slot) {
        ZoneScopedN("Renderer::ensure_frame_pregraph_gpu_timing_target");
        if (slot.pregraph_gpu_timing_query_set) {
            return {};
        }
        RHI::RhiDevice *device = rhi_device();
        if (device == nullptr) {
            return Core::graphics_backend_error(Core::GraphicsBackendErrorCode::OperationFailed,
                                                "Renderer RHI device is unavailable.");
        }
        auto query_set = device->create_query_set(RHI::QuerySetDesc{
            .type = RHI::QueryType::Timestamp,
            .count = kPregraphGpuTimingQueryCount,
            .label = "renderer pre-graph gpu pass timing",
        });
        if (!query_set) {
            return unexpected(graphics_error_from_rhi(query_set.error(), "create pre-graph GPU pass timing query set"));
        }
        slot.pregraph_gpu_timing_query_set = *query_set;
        return {};
    }

    /// Destroys the frame pregraph GPU timing target identified by the supplied parameters.
    ///
    /// @param slot Binding or storage slot addressed by the operation.
    ///
    /// @return Returns the value produced by the operation.
    /// @note This function does not throw exceptions.
    void Renderer::destroy_frame_pregraph_gpu_timing_target(FrameInFlight &slot) noexcept {
        ZoneScopedN("Renderer::destroy_frame_pregraph_gpu_timing_target");
        if (RHI::RhiDevice *device = rhi_device(); device != nullptr && slot.pregraph_gpu_timing_query_set) {
            device->destroy_query_set(slot.pregraph_gpu_timing_query_set);
        }
        slot.pregraph_gpu_timing_query_set = {};
        slot.pregraph_gpu_timing_pending.clear();
    }

    /// Reclaims frame slot using the supplied arguments and current state.
    ///
    /// @param slot Binding or storage slot addressed by the operation.
    /// @param destroy_retired_presentation `destroy_retired_presentation` value used by the operation.
    ///
    /// @return Returns the value produced by the operation.
    /// @note This function does not throw exceptions.
    void Renderer::reclaim_frame_slot(FrameInFlight &slot, bool destroy_retired_presentation) noexcept {
        ZoneScopedN("Renderer::reclaim_frame_slot");
        RHI::RhiDevice *device = rhi_device();
        if (device != nullptr) {
            for (RHI::BindGroupHandle group : slot.transient_bind_groups) {
                if (group) {
                    device->destroy_bind_group(group);
                }
            }
            for (RHI::AccelerationStructureHandle acceleration_structure : slot.transient_acceleration_structures) {
                if (acceleration_structure) {
                    device->destroy_acceleration_structure(acceleration_structure);
                }
            }
            if (destroy_retired_presentation) {
                // Full slot teardown: also release the persistent scene TLAS cache.
                auto &cache = slot.spectral_scene_cache;
                if (cache.tlas) device->destroy_acceleration_structure(cache.tlas);
                if (slot.restir_gi_constants) device->destroy_buffer(slot.restir_gi_constants);
                for (RHI::BufferHandle buffer : {cache.scratch, cache.instance_buffer, cache.scene_instance_buffer,
                                                 cache.material_buffer}) {
                    if (buffer) device->destroy_buffer(buffer);
                }
            }
            for (RHI::BufferHandle buffer : slot.transient_buffers) {
                release_transient_buffer(*device, &transient_buffer_pool_, buffer);
            }
            for (RHI::RenderBundleHandle bundle : slot.transient_render_bundles) {
                if (bundle) {
                    device->destroy_render_bundle(bundle);
                }
            }

            for (RHI::SamplerHandle sampler : slot.transient_samplers) {
                if (sampler) {
                    device->destroy_sampler(sampler);
                }
            }
            for (RHI::TextureViewHandle view : slot.transient_texture_views) {
                if (view) {
                    device->destroy_texture_view(view);
                }
            }
            for (RHI::TextureHandle texture : slot.transient_textures) {
                if (texture) {
                    device->destroy_texture(texture);
                }
            }


            if (destroy_retired_presentation) {
                for (RHI::TextureViewHandle view : slot.retired_presentation_texture_views) {
                    if (view) {
                        device->destroy_texture_view(view);
                    }
                }
                for (RHI::TextureHandle texture : slot.retired_presentation_textures) {
                    if (texture) {
                        device->destroy_texture(texture);
                    }
                }
                for (RHI::SwapchainHandle swapchain : slot.retired_swapchains) {
                    if (swapchain) {
                        device->destroy_swapchain(swapchain);
                    }
                }
            }
            for (RHI::CommandBufferHandle command_buffer : slot.command_buffers) {
                if (command_buffer) {
                    device->destroy_command_buffer(command_buffer);
                }
            }
        }
        slot.transient_bind_groups.clear();
        slot.transient_acceleration_structures.clear();
        slot.transient_buffers.clear();
        slot.transient_render_bundles.clear();
        slot.transient_samplers.clear();
        slot.transient_texture_views.clear();
        slot.transient_textures.clear();
        // The frame's fence has signalled: the mesh space it may have read is free to be written again.
        release_geometry_ranges(slot.retired_geometry);
        slot.retired_geometry.clear();
        if (destroy_retired_presentation) {
            slot.retired_presentation_texture_views.clear();
            slot.retired_presentation_textures.clear();
            slot.retired_swapchains.clear();
        }
        slot.command_buffers.clear();
        if (destroy_retired_presentation) {
            slot.spectral_scene_cache = {};
            slot.restir_gi_constants = {};
        }
        slot.scene_tlas = {};
        slot.spectral_scene_instances = {};
        slot.spectral_materials = {};
        slot.spectral_material_textures.clear();
        slot.spectral_frame_constants = {};
        slot.spectral_photon_constants = {};
        slot.spectral_scene_bounds = glm::vec4{0.0f, 0.0f, 0.0f, 1.0f};
    }

    /// Drains frames in flight using the supplied arguments and current state.
    ///
    /// @param record `record` value used by the operation.
    ///
    /// @return Returns the value produced by the operation.
    /// @note This function does not throw exceptions.
    void Renderer::drain_frames_in_flight(WindowSurfaceRecord &record) noexcept {
        ZoneScopedN("Renderer::drain_frames_in_flight");
        RHI::RhiDevice *device = rhi_device();
        if (device == nullptr) {
            return;
        }

#if defined(STURDY_PLATFORM_WEB)
        // This is reachable from the ordinary per-frame retired-swapchain flush
        // (maybe_flush_retired_swapchains' "opportunistic" threshold of 1 fires as soon as anything
        // is retired, not just at shutdown), so an unconditional device->wait_idle() here suspends
        // via Asyncify on almost any frame that resizes or reconfigures -- the same per-frame
        // suspend/resume nesting problem as the steady-state fence wait this backend already works
        // around, just reached through a different call site. Poll each slot's own fence instead of
        // blocking the whole device: a slot with live submitted work that isn't confirmed done yet is
        // left alone (and its retired resources stay attached to it) to retry on a later call, rather
        // than ever suspending here.
        for (FrameInFlight &slot : record.frames_in_flight) {
            if (slot.submitted) {
                auto polled = device->wait_fences(span<const RHI::FenceHandle>{&slot.fence, 1}, true, 0);
                if (!polled || !*polled) {
                    continue;
                }
            }
            reclaim_frame_slot(slot, true);
            slot.submitted = false;
            if (slot.fence) {
                if (auto reset = device->reset_fences(span<const RHI::FenceHandle>{&slot.fence, 1}); !reset) {
                    Foundation::log_warn("Failed to reset drained frame fence: {}", reset.error().message);
                }
            }
        }
#else
        device->wait_idle();
        for (FrameInFlight &slot : record.frames_in_flight) {
            reclaim_frame_slot(slot, true);
            slot.submitted = false;


            if (slot.fence) {
                if (auto reset = device->reset_fences(span<const RHI::FenceHandle>{&slot.fence, 1}); !reset) {
                    Foundation::log_warn("Failed to reset drained frame fence: {}", reset.error().message);
                }
            }
        }
#endif
    }

    /// Reclaims completed presentation fences using the supplied arguments and current state.
    ///
    /// @param record `record` value used by the operation.
    ///
    /// @return Returns the value produced by the operation.
    /// @note This function does not throw exceptions.
    void Renderer::reclaim_completed_presentation_fences(WindowSurfaceRecord &record) noexcept {
        ZoneScopedN("Renderer::reclaim_completed_presentation_fences");
        RHI::RhiDevice *device = rhi_device();
        if (device == nullptr || !device->is_enabled(RHI::Feature::SwapchainMaintenance)) {
            return;
        }
        for (auto it = record.active_presentation_completion_fences.begin();
             it != record.active_presentation_completion_fences.end();) {
            const RHI::FenceHandle fence = *it;
            const auto waited = device->wait_fences(span<const RHI::FenceHandle>{&fence, 1}, true, 0);
            if (!waited) {
                Foundation::log_warn("Could not poll presentation-completion fence: {}", waited.error().message);
                ++it;
            } else if (*waited) {
                device->destroy_fence(fence);
                it = record.active_presentation_completion_fences.erase(it);
            } else {
                ++it;
            }
        }
    }

    /// Reclaims completed retired presentations using the supplied arguments and current state.
    ///
    /// @param record `record` value used by the operation.
    ///
    /// @return Returns the value produced by the operation.
    /// @note This function does not throw exceptions.
    void Renderer::reclaim_completed_retired_presentations(WindowSurfaceRecord &record) noexcept {
        ZoneScopedN("Renderer::reclaim_completed_retired_presentations");
        RHI::RhiDevice *device = rhi_device();
        if (device == nullptr || !device->is_enabled(RHI::Feature::SwapchainMaintenance)) {
            return;
        }
        for (auto it = record.retired_presentation_resources.begin();
             it != record.retired_presentation_resources.end();) {
            bool complete = true;
            for (const RHI::FenceHandle fence : it->completion_fences) {
                const auto waited = device->wait_fences(span<const RHI::FenceHandle>{&fence, 1}, true, 0);
                if (!waited) {
                    Foundation::log_warn("Could not poll retired presentation fence: {}", waited.error().message);
                    complete = false;
                    break;
                }
                if (!*waited) {
                    complete = false;
                    break;
                }
            }
            if (!complete) {
                ++it;
                continue;
            }

            for (const RHI::FenceHandle fence : it->completion_fences) {
                device->destroy_fence(fence);
            }
            if (it->depth_view) {
                device->destroy_texture_view(it->depth_view);
            }
            if (it->depth_texture) {
                device->destroy_texture(it->depth_texture);
            }
            if (it->swapchain) {
                device->destroy_swapchain(it->swapchain);
            }
            it = record.retired_presentation_resources.erase(it);
        }
    }

    /// Destroys the retired presentations identified by the supplied parameters.
    ///
    /// @param record `record` value used by the operation.
    ///
    /// @return Returns the value produced by the operation.
    /// @note This function does not throw exceptions.
    void Renderer::destroy_retired_presentations(WindowSurfaceRecord &record) noexcept {
        ZoneScopedN("Renderer::destroy_retired_presentations");
        RHI::RhiDevice *device = rhi_device();
        if (device != nullptr) {
            for (RetiredPresentationResources &retired : record.retired_presentation_resources) {
                for (const RHI::FenceHandle fence : retired.completion_fences) {
                    device->destroy_fence(fence);
                }
                if (retired.depth_view) {
                    device->destroy_texture_view(retired.depth_view);
                }
                if (retired.depth_texture) {
                    device->destroy_texture(retired.depth_texture);
                }
                if (retired.swapchain) {
                    device->destroy_swapchain(retired.swapchain);
                }
            }
        }
        record.retired_presentation_resources.clear();
    }

    /// Performs the maybe flush retired swapchains operation for `Renderer` using the supplied arguments.
    ///
    /// @param record `record` value used by the operation.
    /// @param opportunistic `opportunistic` value used by the operation.
    ///
    /// @return Returns the value produced by the operation.
    /// @note This function does not throw exceptions.
    void Renderer::maybe_flush_retired_swapchains(WindowSurfaceRecord &record, bool opportunistic) noexcept {
        ZoneScopedN("Renderer::maybe_flush_retired_swapchains");
        RHI::RhiDevice *device = rhi_device();
        if (device != nullptr && device->is_enabled(RHI::Feature::SwapchainMaintenance)) {


            reclaim_completed_retired_presentations(record);
            bool has_fence_less_retirement = false;
            for (const FrameInFlight &slot : record.frames_in_flight) {
                if (!slot.retired_swapchains.empty()) {
                    has_fence_less_retirement = true;
                    break;
                }
            }
            if (!has_fence_less_retirement) {
                return;
            }
        }

        usize retired_count = 0;
        for (const FrameInFlight &slot : record.frames_in_flight) {
            retired_count += slot.retired_swapchains.size();
        }


        const usize threshold = opportunistic ? 1 : retired_swapchain_flush_threshold;
        if (retired_count < threshold) {
            return;
        }
        ScopedRendererStageTimer timer{"flush retired swapchains"};
        drain_frames_in_flight(record);
    }

    /// Destroys the RHI presentation resources identified by the supplied parameters.
    ///
    /// @param record `record` value used by the operation.
    ///
    /// @return Returns the value produced by the operation.
    /// @note This function does not throw exceptions.
    void Renderer::destroy_rhi_presentation_resources(WindowSurfaceRecord &record) noexcept {
        ZoneScopedN("Renderer::destroy_rhi_presentation_resources");
        if (RHI::RhiDevice *device = rhi_device()) {


            (void)drain_pending_present(record, nullptr);


            drain_frames_in_flight(record);


            destroy_retired_presentations(record);
            for (const RHI::FenceHandle fence : record.active_presentation_completion_fences) {
                device->destroy_fence(fence);
            }
            record.active_presentation_completion_fences.clear();
            record.pending_present_completion_fence.reset();
            for (FrameInFlight &slot : record.frames_in_flight) {
                reclaim_frame_slot(slot, true);
                destroy_frame_shadow_targets(slot);
                destroy_frame_atmosphere_targets(slot);
                destroy_frame_gpu_timing_target(slot);
                destroy_frame_pregraph_gpu_timing_target(slot);
                destroy_frame_spectral_photon_targets(slot);
                destroy_frame_deferred_targets(slot);
                destroy_gtao_depth_pyramid(slot.gtao_depth_pyramid);
                if (slot.fence) {
                    device->destroy_fence(slot.fence);
                    slot.fence = {};
                }
                slot.submitted = false;
            }
            record.frames_in_flight.clear();
            destroy_spectral_accumulation_target(record);
            if (record.depth_view) {
                device->destroy_texture_view(record.depth_view);
            }
            if (record.depth_texture) {
                device->destroy_texture(record.depth_texture);
            }
            if (record.rhi_swapchain) {
                device->destroy_swapchain(record.rhi_swapchain);
            }
            if (record.rhi_surface) {
                device->destroy_surface(record.rhi_surface);
            }
            if (record.async_queue_sync.graphics) {
                device->destroy_semaphore(record.async_queue_sync.graphics);
            }
            if (record.async_queue_sync.compute) {
                device->destroy_semaphore(record.async_queue_sync.compute);
            }
        }
        record.async_queue_sync = {};
        record.depth_view = {};
        record.depth_texture = {};
        record.rhi_swapchain = {};
        record.rhi_surface = {};
        record.swapchain_extent = {};
        record.rhi_swapchain_dirty = true;
    }

    /// Waits for idle to complete.
    ///
    /// @return Returns the current wait idle value.
    /// @note This function does not throw exceptions.
    void Renderer::wait_idle() noexcept {
        ZoneScopedN("Renderer::wait_idle");
        if (graphics_backend_) {
            graphics_backend_->wait_idle();
            destroy_retired_texture_gpu_now();
            release_retired_geometry_now();
        }
    }

    /// Returns the current or globally available feature negotiation report value.
    ///
    /// @return Returns a pointer to the requested object/resource, or `nullptr` when it is unavailable.
    /// @note This function does not throw exceptions.
    const RHI::FeatureNegotiationReport *Renderer::feature_negotiation_report() const noexcept {
        ZoneScopedN("Renderer::feature_negotiation_report");
        const RHI::RhiDevice *device = rhi_device();
        return device != nullptr ? &device->feature_negotiation_report() : nullptr;
    }

    /// Returns the current GPU info.
    ///
    /// @return Returns an engaged optional containing the result on success; returns `std::nullopt` when no result can be produced.
    /// @note Normal inability to produce a value is represented by an empty optional.
    optional<Core::GpuInfo> Renderer::gpu_info() const {
        ZoneScopedN("Renderer::gpu_info");
        if (!graphics_backend_) {
            return std::nullopt;
        }
        return graphics_backend_->gpu_info();
    }

    /// Returns the current or globally available RHI device value.
    ///
    /// @return Returns a pointer to the requested object/resource, or `nullptr` when it is unavailable.
    /// @note This function does not throw exceptions.
    RHI::RhiDevice *Renderer::rhi_device() noexcept {
        ZoneScopedN("Renderer::rhi_device");
        return graphics_backend_ ? graphics_backend_->rhi_device() : nullptr;
    }

    /// Returns the current or globally available RHI device value.
    ///
    /// @return Returns a pointer to the requested object/resource, or `nullptr` when it is unavailable.
    /// @note This function does not throw exceptions.
    const RHI::RhiDevice *Renderer::rhi_device() const noexcept {
        ZoneScopedN("Renderer::rhi_device");
        return graphics_backend_ ? graphics_backend_->rhi_device() : nullptr;
    }

    // Instantiated here for the shadow_maps feature (RendererFrameFeatures.cpp), which records the same chunks.
    template Core::RendererResult Renderer::record_shadow_view_chunk<RHI::RenderPassEncoder>(
        RHI::RenderPassEncoder &, span<const ShadowRenderView>, span<const RenderItem>, RHI::Format, u64, f32, f32);
    template Core::RendererResult Renderer::record_shadow_view_chunk<RHI::RenderBundleEncoder>(
        RHI::RenderBundleEncoder &, span<const ShadowRenderView>, span<const RenderItem>, RHI::Format, u64, f32, f32);

} // namespace SFT::Renderer
