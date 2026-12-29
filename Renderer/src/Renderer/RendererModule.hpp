#pragma once

#include <Foundation/Foundation.hpp>

#pragma region Imports
#include <chrono>
#include <array>
#include <cstddef>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>
#include <glm/mat4x4.hpp>
#include <glm/vec2.hpp>
#include <glm/vec3.hpp>
#include <glm/vec4.hpp>
#include <Async/Async.hpp>
#pragma endregion

#include <Core/Core.hpp>
#include <RHI/RHI.hpp>
#include <WindowManager/WindowManager.hpp>
#include <Renderer/CullState.hpp>
#include <Renderer/FrameUpload.hpp>
#include <Renderer/Text/Text.hpp>
#include <Renderer/AutoExposure.hpp>
#include <Renderer/HistoryTextures.hpp>
#include <Renderer/Culling.hpp>
#include <Renderer/Mesh.hpp>
#include <Renderer/Material.hpp>
#include <Renderer/DisplacementMaterial.hpp>
#include <Renderer/DisplacementMeshPath.hpp>
#include <Renderer/Scene.hpp>
#include <Renderer/ReflectionBinding.hpp>
#include <Renderer/GeometryAllocator.hpp>
#include <Renderer/Resources.hpp>
#include <Renderer/RenderGraph.hpp>
#include <Renderer/RestirGi.hpp>
#include <Renderer/SvgfDenoiser.hpp>
#include <Renderer/RenderGraphModule.hpp>
#include <Renderer/ComputeKernel.hpp>
#include <Renderer/MeshSkinning.hpp>
#include <Renderer/FramePipeline.hpp>
#include <Renderer/SpaceModel.hpp>
#include <Renderer/TileGrid.hpp>
#include <Renderer/TextAtlas.hpp>
#include <Renderer/TextInstance.hpp>
#include <Renderer/PresentationCoordinator.hpp>

using std::chrono::steady_clock;
using std::optional;
using std::span;
using std::string;
using std::string_view;
using std::unique_ptr;
using std::vector;

namespace SFT::Renderer {

    struct RendererShaderTarget; // Renderer/ShaderTarget.hpp

    /// Returns the number of bytes `Renderer::create_texture` expects for a complete mip chain of
    /// `mip_levels` levels in `format` at `width` x `height`, or 0 when the format or level count
    /// is not one it can upload.
    ///
    /// Exposed rather than kept internal because it is the contract between whoever *builds* a mip
    /// chain (`Engine::Detail::generate_rgba8_mip_chain` and its half-float sibling) and the
    /// upload that consumes one: `create_texture` rejects a buffer whose size disagrees, so the two
    /// have to be checkable against each other without a GPU.
    ///
    /// @param format Format used for the resource, render target, or conversion.
    /// @param width Width of the target extent.
    /// @param height Height of the target extent.
    /// @param mip_levels `mip_levels` value used by the operation.
    ///
    /// @return Returns the requested count or size; 0 when the format is unsupported.
    /// @note This function does not throw exceptions.
    [[nodiscard]] u64 texture_mip_chain_byte_size(RHI::Format format, u32 width, u32 height,
                                                  u32 mip_levels) noexcept;


    class Renderer {
      public:
        /// Constructs a `Renderer` in its default state.
        ///
        /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
        Renderer();
        /// Destroys the `Renderer` and releases resources owned by it.
        ///
        /// @note This function does not throw exceptions.
        ~Renderer();

        /// Disables this construction form for `Renderer`.
        ///
        /// @note This overload is deleted; attempting to call it is a compile-time error.
        Renderer(const Renderer &) = delete;
        /// Assigns a new value to this `Renderer`.
        ///
        /// @return Returns `*this` so the operation can be chained.
        /// @note This overload is deleted; attempting to call it is a compile-time error.
        Renderer &operator=(const Renderer &) = delete;
        /// Disables this construction form for `Renderer`.
        ///
        /// @note This overload is deleted; attempting to call it is a compile-time error.
        Renderer(Renderer &&) = delete;
        /// Assigns a new value to this `Renderer`.
        ///
        /// @return Returns `*this` so the operation can be chained.
        /// @note This overload is deleted; attempting to call it is a compile-time error.
        Renderer &operator=(Renderer &&) = delete;

        /// Initializes the `Renderer` for use.
        ///
        /// @param create_info Description of the resource or operation to perform.
        ///
        /// @return Returns the value alternative on success; the error alternative describes why the operation failed.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        [[nodiscard]] Core::RendererExpected<Core::RenderSurfaceHandle> initialize(
            const Core::RendererCreateInfo &create_info);

        /// Creates a window surface from the supplied parameters.
        ///
        /// @param window Window used or affected by the operation.
        /// @param desired_frames_in_flight `desired_frames_in_flight` value used by the operation.
        ///
        /// @return Returns the value alternative on success; the error alternative describes why the operation failed.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        [[nodiscard]] Core::RendererExpected<Core::RenderSurfaceHandle> create_window_surface(
            WindowManager::Window &window,
            u32 desired_frames_in_flight = 2);

        /// Destroys the window surface identified by the supplied parameters.
        ///
        /// @param surface Surface used or affected by the operation.
        ///
        /// @note This function does not throw exceptions.
        void destroy_window_surface(Core::RenderSurfaceHandle surface) noexcept;
        /// Handles the surface resize needed event.
        ///
        /// @param surface Surface used or affected by the operation.
        /// @param extent `extent` value used by the operation.
        ///
        /// @note This function does not throw exceptions.
        void on_surface_resize_needed(Core::RenderSurfaceHandle surface, Core::Extent2D extent) noexcept;
        /// Sets the presentation settings for this `Renderer`.
        ///
        /// @param surface Surface used or affected by the operation.
        /// @param settings Configuration values controlling the operation.
        ///
        /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        [[nodiscard]] Core::RendererResult set_presentation_settings(Core::RenderSurfaceHandle surface,
                                                                     const Core::PresentationSettings &settings);
        /// Returns `surface`'s current presentation policy (vsync/HDR/transparent-composition/...).
        ///
        /// @param surface Surface to query.
        ///
        /// @return The last value set_presentation_settings() accepted for this surface, or the
        ///         app-wide default it was created with if this surface has never had its own
        ///         override (see create_window_surface's own doc comment); default-constructed
        ///         Core::PresentationSettings{} when `surface` isn't registered.
        /// @note Lets a caller that's about to replace a window (e.g.
        ///       Application::recreate_primary_window()) read the outgoing surface's actual current
        ///       policy and carry it forward onto the replacement, rather than the replacement
        ///       silently reverting to whatever a freshly created surface defaults to.
        /// @note This function does not throw exceptions.
        [[nodiscard]] Core::PresentationSettings presentation_settings(Core::RenderSurfaceHandle surface) const noexcept;
        /// Performs the reconfigure backend operation for `Renderer` using the supplied arguments.
        ///
        /// @param create_info Description of the resource or operation to perform.
        ///
        /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        [[nodiscard]] Core::RendererResult reconfigure_backend(const Core::RendererCreateInfo &create_info);

        /// Counts every time the graphics device was replaced (a runtime backend/adapter switch or a device-loss
        /// recovery). Handles the renderer manages itself (meshes, textures, materials, offscreen targets) are
        /// re-created in place across a change; a caller holding raw RHI objects compares this to know when theirs died.
        [[nodiscard]] u64 device_generation() const noexcept { return device_generation_; }

        /// Observer for device replacement; see `Core::DeviceChangePhase`. Called on the thread doing the rebuild,
        /// with the backend-operation lock held, so it must not call back into the renderer's rebuild paths.
        using DeviceChangeCallback = std::function<void(const Core::DeviceChangeNotice &)>;
        void set_device_change_callback(DeviceChangeCallback callback) { device_change_callback_ = std::move(callback); }


        /// Queries HDR capabilities from the active backend or runtime state.
        ///
        /// @param surface Surface used or affected by the operation.
        ///
        /// @return Returns the value alternative on success; the error alternative describes why the operation failed.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        [[nodiscard]] RHI::RhiExpected<RHI::SurfaceHdrCapabilityQuery> query_hdr_capabilities(
            Core::RenderSurfaceHandle surface) const;


        /// Updates HDR content light level from the supplied values.
        ///
        /// @param surface Surface used or affected by the operation.
        /// @param update `update` value used by the operation.
        ///
        /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        [[nodiscard]] RHI::RhiResult update_hdr_content_light_level(
            Core::RenderSurfaceHandle surface, const RHI::HdrContentLightLevelUpdate &update);


        /// Presents the completed frame to the target surface or swapchain.
        ///
        /// @param surface Surface used or affected by the operation.
        ///
        /// @return Returns the value produced by the operation.
        /// @note This function does not throw exceptions.
        [[nodiscard]] RHI::PresentationResolution presentation_resolution(Core::RenderSurfaceHandle surface) const noexcept;


        /// Performs the last frame timings operation for `Renderer` using the supplied arguments.
        ///
        /// @param surface Surface used or affected by the operation.
        ///
        /// @return Returns the value produced by the operation.
        /// @note This function does not throw exceptions.
        [[nodiscard]] FrameTimingSnapshot last_frame_timings(Core::RenderSurfaceHandle surface) const noexcept;

        /// Display-clock feedback for `surface` (refresh cycle, fixed/variable refresh, measured display interval).
        [[nodiscard]] Core::PresentTimingFeedback present_timing_feedback(Core::RenderSurfaceHandle surface) const noexcept;


        /// Renders frame using the current rendering state.
        ///
        /// @param surface Surface used or affected by the operation.
        /// @param frame `frame` value used by the operation.
        ///
        /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        [[nodiscard]] Core::RendererResult render_frame(Core::RenderSurfaceHandle surface,
                                                        const Core::FrameInput &frame);


        /// Renders frame using the current rendering state.
        ///
        /// @param desc Description of the resource or operation to perform.
        ///
        /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        [[nodiscard]] Core::RendererResult render_frame(const RenderFrameDesc &desc);

        /// Queues a view (normally into an off-screen target) to render as part of the next `render_frame` call from the thread that makes it,
        /// ahead of that call's own view and in queue order. This is how a 3D view composes into a frame without the application sequencing two
        /// frames: queue it from anywhere (a UI build, a graph node), and the frame that shows its texture renders it first. Each queued view is
        /// a complete frame of its own (its own graph, settings and renderables); they are submitted one after another, not merged into one
        /// RenderGraph. A queued view that fails stops the call and returns its error.
        void queue_view(RenderFrameDesc desc);
        [[nodiscard]] usize queued_view_count() const;


        /// Submits draw.
        ///
        /// @param mesh `mesh` value used by the operation.
        /// @param material `material` value used by the operation.
        ///
        /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        [[nodiscard]] Core::RendererResult submit_draw(MeshHandle mesh, MaterialInstanceHandle material);

        /// Waits for idle to complete.
        ///
        /// @note This function does not throw exceptions.
        void wait_idle() noexcept;

        /// What the render graph made of the last frame drawn to `surface`: every pass in execution order with its level. Passes sharing a
        /// level were found independent and are recorded in parallel. Call when no frame is being built for the surface (after
        /// `wait_idle`); meant for tests and diagnostics.
        [[nodiscard]] vector<RenderGraph::PassExecutionInfo> last_frame_execution_plan(Core::RenderSurfaceHandle surface) const;

        /// How many passes of the most recently rendered frame ran on the async compute queue (0 when the frame was not split). For tests and diagnostics.
        [[nodiscard]] u32 last_frame_async_compute_passes() const noexcept { return last_async_compute_passes_.load(std::memory_order_relaxed); }

        /// The surface's Hi-Z pyramid as of the last finished frame, for tests: the texture (R32Float, one level per mip, in ShaderReadOnly), its level count and base
        /// extent, and whether its mips were built with the max-reduction sampler. Empty before the first frame. Call when no frame is in flight (after `wait_idle`).
        struct HiZDiagnostics {
            RHI::TextureHandle texture{};
            u32 mip_levels = 0;
            Core::Extent2D base_extent{};
            bool built_with_minmax_sampler = false;
        };
        [[nodiscard]] optional<HiZDiagnostics> hiz_diagnostics(Core::RenderSurfaceHandle surface);

        /// Returns the current or globally available capabilities value.
        ///
        /// @return Returns a read-only reference to the requested state; the reference is tied to the lifetime of its owning object.
        /// @note This function does not throw exceptions.
        [[nodiscard]] const Core::RendererCapabilities &capabilities() const noexcept;
        /// Returns the current or globally available feature negotiation report value.
        ///
        /// @return Returns a pointer to the requested object/resource; ownership is not transferred unless the API explicitly states otherwise.
        /// @note This function does not throw exceptions.
        [[nodiscard]] const RHI::FeatureNegotiationReport *feature_negotiation_report() const noexcept;
        /// Returns the current GPU info.
        ///
        /// @return Returns an engaged optional containing the result on success; returns `std::nullopt` when no result can be produced.
        [[nodiscard]] optional<Core::GpuInfo> gpu_info() const;


        /// Returns the current or globally available graphics backend value.
        ///
        /// @return Returns a pointer to the requested object/resource; ownership is not transferred unless the API explicitly states otherwise.
        /// @note This function does not throw exceptions.
        /// Reports whether the active backend permits `present` to run off the render thread.
        ///
        /// @return Returns the boolean result of the operation.
        /// @note This function does not throw exceptions.
        [[nodiscard]] bool backend_allows_async_presentation() const noexcept;

        [[nodiscard]] Core::EngineBackend *graphics_backend() noexcept;
        /// Returns the current or globally available graphics backend value.
        ///
        /// @return Returns a pointer to the requested object/resource; ownership is not transferred unless the API explicitly states otherwise.
        /// @note This function does not throw exceptions.
        [[nodiscard]] const Core::EngineBackend *graphics_backend() const noexcept;
        /// Returns the current or globally available RHI device value.
        ///
        /// @return Returns a pointer to the requested object/resource; ownership is not transferred unless the API explicitly states otherwise.
        /// @note This function does not throw exceptions.
        [[nodiscard]] RHI::RhiDevice *rhi_device() noexcept;
        /// Returns the current or globally available RHI device value.
        ///
        /// @return Returns a pointer to the requested object/resource; ownership is not transferred unless the API explicitly states otherwise.
        /// @note This function does not throw exceptions.
        [[nodiscard]] const RHI::RhiDevice *rhi_device() const noexcept;


        /// Returns the current or globally available native extension value.
        ///
        /// @return Returns a pointer to the requested object/resource; ownership is not transferred unless the API explicitly states otherwise.
        /// @note This function does not throw exceptions.
        template <typename Extension>
        [[nodiscard]] Extension *native_extension() noexcept {
            RHI::RhiDevice *device = rhi_device();
            if (device == nullptr) {
                return nullptr;
            }
            return dynamic_cast<Extension *>(device->extension_interface(Extension::id()));
        }


        /// Creates a mesh from the supplied parameters.
        ///
        /// @param vertices `vertices` value used by the operation.
        /// @param indices `indices` value used by the operation.
        /// @param label `label` value used by the operation.
        ///
        /// @return Returns the value alternative on success; the error alternative describes why the operation failed.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        [[nodiscard]] Core::RendererExpected<MeshHandle> create_mesh(span<const GeometryVertex> vertices,
                                                                     span<const u32> indices,
                                                                     const char *label = nullptr);


        /// Uploads the supplied or associated value/state using the supplied arguments and current state.
        ///
        /// @param mesh `mesh` value used by the operation.
        ///
        /// @return Returns the value alternative on success; the error alternative describes why the operation failed.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        [[nodiscard]] Core::RendererExpected<MeshHandle> upload(Mesh &mesh);
        /// Destroys the mesh identified by the supplied parameters.
        ///
        /// @param handle Handle identifying the target object or resource.
        ///
        /// @note This function does not throw exceptions.
        void destroy_mesh(MeshHandle handle) noexcept;
        /// Overwrites the vertices of a resident mesh in place (same vertex count), for deformed meshes such as skinned
        /// characters. The camera-lens variant is dropped for such a mesh and its bounds are recomputed. The mesh's
        /// bottom-level acceleration structure is not rebuilt, so ray-traced effects keep seeing the uploaded pose.
        [[nodiscard]] Core::RendererResult update_mesh_vertices(MeshHandle handle, span<const GeometryVertex> vertices);

        /// Makes a resident mesh GPU-skinned: its current vertices become the bind pose and a compute pass poses it
        /// in place every frame `set_skin_pose` changed something. Fails (leaving the mesh untouched) when the device
        /// cannot run the pass, in which case callers can pose on the CPU with `update_mesh_vertices`.
        [[nodiscard]] Core::RendererResult attach_skin(MeshHandle mesh, const SkinAttachDesc &desc);
        /// Sets the skinning matrices (joint model matrix times inverse bind) a GPU-skinned mesh is posed with.
        /// `morph_weights` (one per target) is ignored for a skin attached without morph data.
        [[nodiscard]] Core::RendererResult set_skin_pose(MeshHandle mesh, std::span<const glm::mat4> matrices,
                                                         std::span<const f32> morph_weights = {});
        /// Performs the mesh operation for `Renderer` using the supplied arguments.
        ///
        /// @param handle Handle identifying the target object or resource.
        ///
        /// @return Returns a pointer to the requested object/resource; ownership is not transferred unless the API explicitly states otherwise.
        /// @note This function does not throw exceptions.
        [[nodiscard]] MeshResource *mesh(MeshHandle handle) noexcept;
        /// Performs the mesh operation for `Renderer` using the supplied arguments.
        ///
        /// @param handle Handle identifying the target object or resource.
        ///
        /// @return Returns a pointer to the requested object/resource; ownership is not transferred unless the API explicitly states otherwise.
        /// @note This function does not throw exceptions.
        [[nodiscard]] const MeshResource *mesh(MeshHandle handle) const noexcept;

        /// Creates a material from the supplied parameters.
        ///
        /// @param label `label` value used by the operation.
        ///
        /// @return Returns the value alternative on success; the error alternative describes why the operation failed.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        [[nodiscard]] Core::RendererExpected<MaterialHandle> create_material(const char *label = nullptr);
        /// Destroys the material identified by the supplied parameters.
        ///
        /// @param handle Handle identifying the target object or resource.
        ///
        /// @note This function does not throw exceptions.
        void destroy_material(MaterialHandle handle) noexcept;
        /// Performs the material operation for `Renderer` using the supplied arguments.
        ///
        /// @param handle Handle identifying the target object or resource.
        ///
        /// @return Returns a pointer to the requested object/resource; ownership is not transferred unless the API explicitly states otherwise.
        /// @note This function does not throw exceptions.
        [[nodiscard]] MaterialResource *material(MaterialHandle handle) noexcept;
        /// Performs the material operation for `Renderer` using the supplied arguments.
        ///
        /// @param handle Handle identifying the target object or resource.
        ///
        /// @return Returns a pointer to the requested object/resource; ownership is not transferred unless the API explicitly states otherwise.
        /// @note This function does not throw exceptions.
        [[nodiscard]] const MaterialResource *material(MaterialHandle handle) const noexcept;


        /// Creates a texture from the supplied parameters.
        ///
        /// @param width Width of the target extent.
        /// @param height Height of the target extent.
        /// @param format Format used for the resource, render target, or conversion.
        /// @param data Data consumed or referenced by the operation.
        /// @param label `label` value used by the operation.
        /// @param concurrent_queue_classes Queue used or affected by the operation.
        /// @param mip_levels `mip_levels` value used by the operation.
        ///
        /// @return Returns the value alternative on success; the error alternative describes why the operation failed.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        [[nodiscard]] Core::RendererExpected<TextureHandle> create_texture(u32 width, u32 height,
                                                                           RHI::Format format,
                                                                           span<const std::byte> data,
                                                                           const char *label = nullptr,
                                                                           span<const RHI::QueueClass> concurrent_queue_classes = {},
                                                                           u32 mip_levels = 1,
                                                                           bool nearest_sampling = false);
        /// Destroys the texture identified by the supplied parameters.
        ///
        /// @param handle Handle identifying the target object or resource.
        ///
        /// @note This function does not throw exceptions.
        void destroy_texture(TextureHandle handle) noexcept;

        /// Replaces the pixels of an engine-owned texture in place (a video/animated image frame, a live preview, a
        /// re-rendered thumbnail). `data` must have exactly the layout the texture was created with (same size, format
        /// and mip chain). Synchronous: the copy is submitted and waited for. The texture handle and every UI image
        /// using it stay valid, and the new pixels are what a device switch replays.
        [[nodiscard]] Core::RendererResult update_texture(TextureHandle handle, span<const std::byte> data);
        /// Gives an engine-owned texture new contents of any size, format and mip count while its handle stays the same:
        /// everything that shows it (UI images, materials, the asset behind it) simply draws the new pixels from the next
        /// frame on. The old GPU objects are retired, not destroyed outright, so frames still in flight keep drawing them
        /// until they finish. `data` is a complete mip chain in `format`, laid out as `create_texture` takes it. The new
        /// pixels are what a device switch replays. Fails, leaving the texture as it was, for an adopted texture.
        [[nodiscard]] Core::RendererResult replace_texture(TextureHandle handle, u32 width, u32 height, RHI::Format format,
                                                           span<const std::byte> data, u32 mip_levels = 1);

        /// Reports how large (largest dimension, in pixels) the UI drew each of these textures this frame. The asset manager
        /// reads it (`take_texture_demand`) to give vector-sourced textures a raster that is sharp at the size they are
        /// really shown at, without the application asking.
        void note_texture_demand(span<const std::pair<TextureHandle, f32>> drawn);
        /// The largest size each texture was drawn at since the last call; empties the record.
        [[nodiscard]] vector<std::pair<TextureHandle, f32>> take_texture_demand();

        /// One rectangle of the base level of an uncompressed 8-bit texture.
        struct TextureRegion {
            u32 x = 0;
            u32 y = 0;
            u32 width = 0;
            u32 height = 0;
        };
        /// Overwrites rectangles of the base level of an engine-owned, uncompressed, single-mip texture in place, so a
        /// large image that is still being decoded can show the finished parts while the rest is a lower-detail
        /// stand-in. `pixels` holds each region's rows tightly packed (4 bytes a pixel), region after region, in the
        /// order of `regions`. One submit for all of them. The texture's replay copy is updated too.
        [[nodiscard]] Core::RendererResult update_texture_regions(TextureHandle handle, span<const TextureRegion> regions,
                                                                  span<const std::byte> pixels);

        /// Performs the texture operation for `Renderer` using the supplied arguments.
        ///
        /// @param handle Handle identifying the target object or resource.
        ///
        /// @return Returns a pointer to the requested object/resource; ownership is not transferred unless the API explicitly states otherwise.
        /// @note This function does not throw exceptions.
        [[nodiscard]] TextureResource *texture(TextureHandle handle) noexcept;
        /// Performs the texture operation for `Renderer` using the supplied arguments.
        ///
        /// @param handle Handle identifying the target object or resource.
        ///
        /// @return Returns a pointer to the requested object/resource; ownership is not transferred unless the API explicitly states otherwise.
        /// @note This function does not throw exceptions.
        [[nodiscard]] const TextureResource *texture(TextureHandle handle) const noexcept;


        /// Clears placeholder texture.
        ///
        /// @param handle Handle identifying the target object or resource.
        /// @param color `color` value used by the operation.
        ///
        /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        [[nodiscard]] Core::RendererResult clear_placeholder_texture(TextureHandle handle, RHI::ClearColor color);


        /// Submits texture upload.
        ///
        /// @param resource `resource` value used by the operation.
        /// @param width Width of the target extent.
        /// @param height Height of the target extent.
        /// @param format Format used for the resource, render target, or conversion.
        /// @param staging `staging` value used by the operation.
        /// @param staging_offset Offset from the beginning of the relevant range or buffer.
        /// @param queue Queue used or affected by the operation.
        /// @param padded_rows `padded_rows` value used by the operation.
        ///
        /// @return Returns the value alternative on success; the error alternative describes why the operation failed.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        [[nodiscard]] Core::RendererExpected<TextureUploadSubmission> submit_texture_upload(
            TextureResource &resource, u32 width, u32 height, RHI::Format format,
            RHI::BufferHandle staging, u64 staging_offset = 0, RHI::QueueLane queue = {},
            bool padded_rows = false);

        /// Creates a offscreen render target from the supplied parameters.
        ///
        /// @param description Description of the resource or operation to perform.
        ///
        /// @return Returns the value alternative on success; the error alternative describes why the operation failed.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        [[nodiscard]] Core::RendererExpected<OffscreenRenderTargetHandle> create_offscreen_render_target(
            const OffscreenRenderTargetDescription &description);
        /// Destroys the offscreen render target identified by the supplied parameters.
        ///
        /// @param handle Handle identifying the target object or resource.
        ///
        /// @note This function does not throw exceptions.
        void destroy_offscreen_render_target(OffscreenRenderTargetHandle handle) noexcept;
        /// Gives an off-screen target a new size in place (a UI element showing it was resized). The handle and its
        /// sampling texture stay valid; the contents are cleared (the next frame re-renders into it). Cheap when the
        /// extent is unchanged. Waits for the GPU to finish with the old size first, so resize on a settled size, not on
        /// every pixel of a drag.
        [[nodiscard]] Core::RendererResult resize_offscreen_render_target(OffscreenRenderTargetHandle handle, Core::Extent2D extent);
        /// Changes an off-screen target's size, format and/or sampling in place. The handle and its sampling texture stay valid
        /// (materials and UI images using it keep working). A new size or format makes a new, empty image (the next frame aimed at
        /// it redraws it); a sampling-only change swaps the sampler and keeps the pixels; a label-only change touches no GPU
        /// object. Anything but a label change waits for the GPU first. Fails, leaving the target as it was, for an unsupported
        /// format or a zero extent.
        [[nodiscard]] Core::RendererResult reconfigure_offscreen_render_target(OffscreenRenderTargetHandle handle,
                                                                               const OffscreenRenderTargetDescription &description);
        /// Runs a compute kernel that writes the target (one whose config has `storage`), then rebuilds its mip chain, and waits for the
        /// GPU to finish: the target is ready to sample when this returns. The target is bound as a storage texture to the kernel
        /// resource named `target_binding` (level 0); `bindings` / `buffers` supply the kernel's other resources. Work already
        /// submitted that uses the target (an earlier frame) is ordered before this on the queue. Call between frames from the thread
        /// that submits them, like any synchronous upload.
        [[nodiscard]] Core::RendererResult dispatch_into_offscreen_render_target(OffscreenRenderTargetHandle handle, ComputeKernelId kernel,
                                                                                 std::string_view target_binding, glm::uvec3 groups,
                                                                                 std::span<const ComputeBinding> bindings = {},
                                                                                 std::span<const std::byte> push_constants = {},
                                                                                 std::span<const ComputeBufferBinding> buffers = {});
        /// Performs the offscreen render target description operation for `Renderer` using the supplied arguments.
        ///
        /// @param handle Handle identifying the target object or resource.
        ///
        /// @return Returns an engaged optional containing the result on success; returns `std::nullopt` when no result can be produced.
        [[nodiscard]] optional<OffscreenRenderTargetDescription> offscreen_render_target_description(
            OffscreenRenderTargetHandle handle) const;
        /// What the target's description resolved to on the current device: the format, size, mip count, anisotropy, storage and
        /// MSAA it actually has, and the fallbacks made (`adjustments`). Empty for an unknown or destroyed target.
        [[nodiscard]] optional<ResolvedOffscreenRenderTargetConfig> offscreen_render_target_config(OffscreenRenderTargetHandle handle) const;
        /// Performs the offscreen render target texture operation for `Renderer` using the supplied arguments.
        ///
        /// @param handle Handle identifying the target object or resource.
        ///
        /// @return Returns the value produced by the operation.
        /// @note This function does not throw exceptions.
        [[nodiscard]] TextureHandle offscreen_render_target_texture(OffscreenRenderTargetHandle handle) const noexcept;

        /// A draw into an off-screen target declared on a render graph you own (a UI tree's passes, any overlay `prepare`): see
        /// `add_offscreen_target_draw`.
        struct OffscreenTargetDraw {
            UString label;
            /// The target is cleared to this before `draw` runs.
            RHI::ClearColor clear{};
            /// Graph textures `draw` samples, declared as reads of the pass.
            std::vector<RenderGraphTextureHandle> sampled;
            /// Records the drawing into the pass's render pass; `extent` is the target's size in pixels. It runs when the graph executes.
            std::function<Core::RendererResult(RHI::RenderPassEncoder &pass, Core::Extent2D extent)> draw;
        };
        /// The format `OffscreenTargetDraw::draw` renders into for this target: the target's own format when frames draw straight into it,
        /// half-float for a target that is shader-encoded afterwards (10-bit, plain 8-bit). Pipelines `draw` uses must match it. Empty for
        /// an unknown target.
        [[nodiscard]] optional<RHI::Format> offscreen_target_draw_format(OffscreenRenderTargetHandle handle) const noexcept;
        /// Declares, on `graph`, a pass that clears the target and runs `draw`, plus the passes that finish it (the shader encode for the
        /// formats that need one, then the mip chain), exactly as a frame aimed at the target would. The passes are independent of every
        /// other target's, so a graph holding several of these has them recorded in parallel. `transient_bind_groups` must outlive the
        /// graph's execution (it receives the finishing passes' bind groups).
        [[nodiscard]] Core::RendererResult add_offscreen_target_draw(RenderGraph &graph, OffscreenRenderTargetHandle handle,
                                                                     std::vector<RHI::BindGroupHandle> &transient_bind_groups,
                                                                     OffscreenTargetDraw draw);


        /// Performs the adopt texture operation for `Renderer` using the supplied arguments.
        ///
        /// @param texture Texture used or affected by the operation.
        /// @param view `view` value used by the operation.
        /// @param sampler Sampler used or affected by the operation.
        /// @param label `label` value used by the operation.
        ///
        /// @return Returns the value alternative on success; the error alternative describes why the operation failed.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        [[nodiscard]] Core::RendererExpected<TextureHandle> adopt_texture(RHI::TextureHandle texture,
                                                                           RHI::TextureViewHandle view,
                                                                           RHI::SamplerHandle sampler,
                                                                           const char *label = nullptr);


        /// Adds render-graph nodes that bloom `source` (an already-graph-resident texture — e.g. one
        /// `UI::UiRenderer` just drew a single flagged UI element into) through the same downsample/
        /// upsample pipeline the main scene's own bloom uses (RendererBloom.cpp's private
        /// record_bloom_downsample/record_bloom_upsample/create_bloom_source_bind_group, reused
        /// internally here), generalized to an arbitrary small transient texture rather than only the
        /// persistent main-scene bloom target chain. Uses a small fixed 3-level mip chain (roughly
        /// half/quarter/eighth resolution) — enough for a visible soft glow on a UI-sized element
        /// without the cost of the main scene's full chain.
        ///
        /// `output` is a graph handle for an already-known destination texture — typically imported
        /// via `RenderGraph::import_texture()` from a real, caller-owned `RHI::TextureHandle` — rather
        /// than a texture this call allocates itself. This lets the caller (`UI::UiRenderer`) know the
        /// composite's real `RHI::TextureViewHandle` up front, before the graph has executed, so it can
        /// build the on-screen compositing draw call (a normal textured quad) during its own prepare
        /// phase instead of waiting on `RenderGraphContext` resolution during graph execution.
        ///
        /// @param graph The current frame's render graph — nodes are appended to it, not executed
        ///        immediately.
        /// @param source The element's own already-rendered color texture (with alpha) to bloom.
        /// @param source_extent `source`'s pixel size.
        /// @param output Destination for the final composite (`source` blended with its own bloom),
        ///        same size/format as `source`. Any pass that reads `output` after this call (e.g. by
        ///        sampling its real view directly) must still declare a sampled-texture read dependency
        ///        on it so the graph inserts the correct barrier before that pass runs.
        /// @param format Format to allocate the intermediate bloom levels in, and of `output`.
        /// @param settings Bloom parameters (threshold/soft_knee/scatter/intensity) — the same fields
        ///        the main scene's own bloom reads from `RenderGraphSettings`.
        /// @param out_transient_bind_groups Bind groups this call creates are appended here rather
        ///        than owned by `Renderer` directly — the caller (`UI::UiRenderer`) is responsible for
        ///        destroying them once the frame's GPU work has completed, the same convention every
        ///        other transient-resource out-param in this engine's frame path already uses.
        ///
        /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        [[nodiscard]] Core::RendererResult add_ui_glow_bloom_passes(
            RenderGraph &graph, RenderGraphTextureHandle source, Core::Extent2D source_extent,
            RenderGraphTextureHandle output, RHI::Format format, const RenderGraphSettings &settings,
            vector<RHI::BindGroupHandle> &out_transient_bind_groups);


        /// Creates a material template from the supplied parameters.
        ///
        /// @param shader Shader used or affected by the operation.
        /// @param label `label` value used by the operation.
        ///
        /// @return Returns the value alternative on success; the error alternative describes why the operation failed.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        [[nodiscard]] Core::RendererExpected<MaterialTemplateHandle> create_material_template(
            const Core::Slang::Shader &shader, const char *label = nullptr);


        /// Creates a material template from source from the supplied parameters.
        ///
        /// @param source Source value or resource.
        /// @param options Configuration values controlling the operation.
        /// @param label `label` value used by the operation.
        ///
        /// @return Returns the value alternative on success; the error alternative describes why the operation failed.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        [[nodiscard]] Core::RendererExpected<MaterialTemplateHandle> create_material_template_from_source(
            const Core::Slang::ShaderSource &source,
            const Core::Slang::ShaderCompileOptions &options = {},
            const char *label = nullptr);


        /// Performs the reload material template operation for `Renderer` using the supplied arguments.
        ///
        /// @param handle Handle identifying the target object or resource.
        ///
        /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        [[nodiscard]] Core::RendererResult reload_material_template(MaterialTemplateHandle handle, bool include_in_memory_sources = false);


        /// Polls shader hot reload for available work or state changes.
        ///
        /// @return Returns the current poll shader hot reload value.
        /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
        usize poll_shader_hot_reload();

        /// Turns shader hot reload on or off and says where the shader sources are. Off, nothing is polled: an
        /// application running on the embedded shaders has no files to watch.
        void set_shader_hot_reload(bool enabled, std::filesystem::path directory);

        /// Destroys the material template identified by the supplied parameters.
        ///
        /// @param handle Handle identifying the target object or resource.
        ///
        /// @note This function does not throw exceptions.
        void destroy_material_template(MaterialTemplateHandle handle) noexcept;
        /// Performs the material template operation for `Renderer` using the supplied arguments.
        ///
        /// @param handle Handle identifying the target object or resource.
        ///
        /// @return Returns a pointer to the requested object/resource; ownership is not transferred unless the API explicitly states otherwise.
        /// @note This function does not throw exceptions.
        [[nodiscard]] MaterialTemplateResource *material_template(MaterialTemplateHandle handle) noexcept;
        /// Performs the material template operation for `Renderer` using the supplied arguments.
        ///
        /// @param handle Handle identifying the target object or resource.
        ///
        /// @return Returns a pointer to the requested object/resource; ownership is not transferred unless the API explicitly states otherwise.
        /// @note This function does not throw exceptions.
        [[nodiscard]] const MaterialTemplateResource *material_template(MaterialTemplateHandle handle) const noexcept;


        /// Creates a material instance from the supplied parameters.
        ///
        /// @param material_template `material_template` value used by the operation.
        /// @param label `label` value used by the operation.
        ///
        /// @return Returns the value alternative on success; the error alternative describes why the operation failed.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        [[nodiscard]] Core::RendererExpected<MaterialInstanceHandle> create_material_instance(
            MaterialTemplateHandle material_template, const char *label = nullptr);
        /// Destroys the material instance identified by the supplied parameters.
        ///
        /// @param handle Handle identifying the target object or resource.
        ///
        /// @note This function does not throw exceptions.
        void destroy_material_instance(MaterialInstanceHandle handle) noexcept;
        /// Performs the material instance operation for `Renderer` using the supplied arguments.
        ///
        /// @param handle Handle identifying the target object or resource.
        ///
        /// @return Returns a pointer to the requested object/resource; ownership is not transferred unless the API explicitly states otherwise.
        /// @note This function does not throw exceptions.
        [[nodiscard]] MaterialInstanceResource *material_instance(MaterialInstanceHandle handle) noexcept;
        /// Performs the material instance operation for `Renderer` using the supplied arguments.
        ///
        /// @param handle Handle identifying the target object or resource.
        ///
        /// @return Returns a pointer to the requested object/resource; ownership is not transferred unless the API explicitly states otherwise.
        /// @note This function does not throw exceptions.
        [[nodiscard]] const MaterialInstanceResource *material_instance(MaterialInstanceHandle handle) const noexcept;


        /// Sets the material parameter for this `Renderer`.
        ///
        /// @param handle Handle identifying the target object or resource.
        /// @param name Name used to identify or label the target.
        /// @param value Value consumed by the operation.
        ///
        /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        [[nodiscard]] Core::RendererResult set_material_parameter(MaterialInstanceHandle handle,
                                                                  string_view name, span<const std::byte> value);

        /// Sets the material float for this `Renderer`.
        ///
        /// @param handle Handle identifying the target object or resource.
        /// @param name Name used to identify or label the target.
        /// @param value Value consumed by the operation.
        ///
        /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        [[nodiscard]] Core::RendererResult set_material_float(MaterialInstanceHandle handle, string_view name, f32 value);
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
        [[nodiscard]] Core::RendererResult set_material_vec4(MaterialInstanceHandle handle, string_view name,
                                                             f32 x, f32 y, f32 z, f32 w);

        /// Sets the material texture for this `Renderer`.
        ///
        /// @param handle Handle identifying the target object or resource.
        /// @param slot Binding or storage slot addressed by the operation.
        /// @param texture Texture used or affected by the operation.
        ///
        /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        [[nodiscard]] Core::RendererResult set_material_texture(MaterialInstanceHandle handle,
                                                                string_view slot, TextureHandle texture);

        // ---- Displacement (Renderer/RendererDisplacement.cpp; plans/displacement-system.md) ----------

        /// What the live device can do, reduced to the questions displacement asks. The mesh-shader bits are
        /// reported as the RHI states them; whether the Renderer *uses* them is a separate switch (see
        /// create_displaced_material).
        [[nodiscard]] Displacement::DisplacementCapabilities displacement_capabilities() const;

        /// Resolves the tier + request against the live device, compiles the matching shader variant
        /// (SFT_HF_ALGORITHM / SFT_DISPLACEMENT_WRITE_DEPTH / SFT_DISPLACEMENT_DEPTH_GE), uploads the height
        /// texture and (when the plan needs it) the packed hierarchy, and creates a ready-to-draw instance.
        /// The returned plan records every downgrade. Height/hierarchy are stored as R32Float / RG32Float:
        /// the RHI has no R16Unorm, and float storage keeps GPU heights bit-identical to the CPU reference.
        [[nodiscard]] Core::RendererExpected<DisplacedMaterial> create_displaced_material(
            const DisplacedMaterialDesc &desc);

        /// Destroys the instance, template and textures create_displaced_material made.
        void destroy_displaced_material(MaterialInstanceHandle instance) noexcept;

        /// Creates a mesh suited to `material`: pre-tessellated with Displacement::subdivide_uniform when its
        /// plan says PreTessellatedVertex (legacy geometry path), otherwise identical to create_mesh.
        [[nodiscard]] Core::RendererExpected<MeshHandle> create_displaced_mesh(
            const DisplacedMaterial &material, span<const GeometryVertex> vertices, span<const u32> indices,
            const char *label = nullptr);

        /// Per-object/per-view refinement: re-picks the traversal step budget with select_traversal_steps.
        [[nodiscard]] Core::RendererResult set_displaced_material_view_metrics(
            MaterialInstanceHandle instance, const Displacement::DisplacementViewMetrics &metrics);

        /// Pushes `displacement_camera_position` into every displaced material whose value changed.
        /// render_frame calls this itself with the view's camera; it is public for callers that draw
        /// without render_frame.
        void refresh_displaced_materials(const glm::vec3 &camera_world_position);

        // ---- Displacement mesh-shader geometry path (Renderer/RendererDisplacementMesh.cpp) ------------------

        /// True when the live device can run Shaders/displacement_mesh.slang (Vulkan, mesh + task shaders,
        /// output limits that admit at least level 1).
        [[nodiscard]] bool displacement_mesh_geometry_supported() const;

        /// True when `handle` draws through the mesh path (enabled and not since disabled).
        [[nodiscard]] bool displacement_mesh_geometry_active(MaterialTemplateHandle handle) const;

        /// Switches a displaced material template (one built from Shaders/gbuffer_geometry_displaced.slang,
        /// whose material bind group the mesh shader shares) to task + mesh + fragment geometry. Compiles
        /// the mesh shader and validates that its material set matches the template's; on any error the
        /// template keeps drawing through its vertex path and the error explains why. The meshes drawn with
        /// it must be indexed and NOT pre-tessellated (the mesh path refines the base mesh itself).
        [[nodiscard]] Core::RendererResult enable_displacement_mesh_geometry(MaterialTemplateHandle handle,
                                                                             DisplacementMeshSettings settings = {});

        /// Returns the template to its vertex path.
        void disable_displacement_mesh_geometry(MaterialTemplateHandle handle) noexcept;

        /// Destroys the all resources identified by the supplied parameters.
        ///
        /// @note This function does not throw exceptions.
        void destroy_all_resources() noexcept;

        /// Rearranges the frame's features (see `FramePipeline.hpp`): replace tone mapping, insert your own
        /// stage after bloom, switch motion blur off. `edit` runs under a lock with the live pipeline;
        /// frames already being built keep the arrangement they started with, and later frames see the
        /// change, so it is safe to call from any thread at any time.
        ///
        /// ```cpp
        /// renderer.edit_frame_pipeline([](FramePipeline &pipeline) {
        ///     (void)pipeline.replace("tone_mapping", my_tone_mapper);
        /// });
        /// ```
        /// Installs the space model (see `SpaceModel`). Replaces the `sturdy_space` shader module and the
        /// visibility rule, recompiles every material template (file-based or in-memory) and drops the engine's
        /// own compiled effect shaders that use the module (deferred lighting, ReSTIR GI, spectral integrators) so
        /// they rebuild against it. Call between frames: it waits for the GPU to go idle.
        Core::RendererResult set_space_model(SpaceModel model);
        [[nodiscard]] std::shared_ptr<const SpaceModel> space_model() const;

        template <class Edit>
        decltype(auto) edit_frame_pipeline(Edit &&edit) {
            auto pipeline = frame_pipeline_.lock();
            return std::forward<Edit>(edit)(*pipeline);
        }
        /// Replaces how a stage of the frame is built: `driver` is called instead of running that stage's features from the pipeline (an empty
        /// function restores the pipeline). The node graph (`EngineFrameGraph`) installs itself here, so the same features run as graph nodes.
        void set_frame_stage_driver(FrameStage stage, FrameFeatureFn driver) {
            auto drivers = frame_stage_drivers_.lock();
            (*drivers)[stage == FrameStage::Scene ? 0 : 1] = std::move(driver);
        }
        /// The current implementation of the named feature, whether or not it is enabled (empty if there is none).
        [[nodiscard]] FrameFeatureFn frame_feature(std::string_view name) const {
            auto pipeline = frame_pipeline_.lock();
            return pipeline->feature(name);
        }
        [[nodiscard]] bool frame_feature_enabled(std::string_view name) const {
            auto pipeline = frame_pipeline_.lock();
            return pipeline->enabled(name);
        }
        /// The features in order with their stage and enabled flag.
        [[nodiscard]] std::vector<FramePipeline::FeatureInfo> frame_feature_info() const {
            auto pipeline = frame_pipeline_.lock();
            return pipeline->describe();
        }
        /// Compiles (once, cached per target format) the fullscreen shader an effect names, so a frame
        /// feature can draw it with `record_fullscreen_effect` from inside its own render pass. The shader
        /// follows the custom post-process contract: `vertexMain`, a fragment entry, `Texture2D
        /// sourceTexture`, `SamplerState sourceSampler`, optional `extraTexture<N>`, one optional
        /// push-constant block. This is the same machinery the engine's own effects use.
        /// Draws `items` into the render pass being recorded, the way the engine's own geometry passes do (culling,
        /// materials, pipelines, bundles). Call from a pass's execute callback.
        [[nodiscard]] Core::RendererResult record_draw_items(RHI::RenderPassEncoder &pass,
                                                             const DrawItemPass &desc,
                                                             FrameBuildContext &frame);

        [[nodiscard]] Core::RendererResult prepare_fullscreen_effect(const CustomPostProcessEffect &effect, RHI::Format target_format) {
            return ensure_custom_post_process(effect, target_format);
        }
        /// Records the effect's full-screen draw into `pass` (viewport/scissor are the caller's).
        [[nodiscard]] Core::RendererResult record_fullscreen_effect(RHI::RenderPassEncoder &pass, RHI::TextureViewHandle source,
                                                                    RHI::Format target_format, const CustomPostProcessEffect &effect,
                                                                    std::vector<RHI::BindGroupHandle> &transient_bind_groups,
                                                                    std::span<const RHI::TextureViewHandle> extra_sources = {}) {
            return record_custom_post_process(pass, source, target_format, effect, transient_bind_groups, extra_sources);
        }
        /// Compiles (once) the compute shader a kernel names and returns its handle. Unlike
        /// `CustomComputeEffect`, the shader chooses its own resources: any sampled/storage textures, samplers and
        /// storage/constant buffers in set 0, addressed by name at record time, plus one optional push-constant block.
        [[nodiscard]] Core::RendererExpected<ComputeKernelId> prepare_compute_kernel(const ComputeKernelDescription &kernel);
        /// Compiles (once) a ray-tracing pipeline and builds its shader binding table. Needs `Feature::RayTracingPipeline`.
        [[nodiscard]] Core::RendererExpected<RayTracingKernelId> prepare_ray_tracing_kernel(const RayTracingKernelDescription &kernel);
        /// Records `trace_rays` of `width` x `height` x `depth` rays on `encoder` (no pass open). Resources bind by name as for compute kernels;
        /// the bind groups it makes are appended to `transient_bind_groups` to be freed with the frame.
        [[nodiscard]] Core::RendererResult record_ray_tracing_kernel(RHI::CommandEncoder &encoder, RayTracingKernelId kernel, span<const ComputeBinding> bindings,
                                                                     span<const std::byte> push_constants, glm::uvec3 extent, vector<RHI::BindGroupHandle> &transient_bind_groups,
                                                                     span<const ComputeBufferBinding> buffers = {}, span<const ComputeAccelerationStructureBinding> structures = {});
        /// Binds `bindings` to the kernel's textures by name and dispatches `groups` workgroups.
        /// Every non-sampler resource the shader declares must be supplied; `push_constants` may be at most the
        /// shader's block size (a shorter payload is zero-padded to the block).
        [[nodiscard]] Core::RendererResult record_compute_kernel(RHI::ComputePassEncoder &pass, ComputeKernelId kernel,
                                                                 std::span<const ComputeBinding> bindings,
                                                                 std::span<const std::byte> push_constants, glm::uvec3 groups,
                                                                 std::vector<RHI::BindGroupHandle> &transient_bind_groups,
                                                                 std::span<const ComputeBufferBinding> buffers = {},
                                                                 std::span<const ComputeAccelerationStructureBinding> structures = {});
        /// The persistent exposure state the engine's `auto_exposure` feature adapts; a replacement metering feature can
        /// share it or keep its own `AutoExposureHistory`.
        [[nodiscard]] AutoExposureHistory &auto_exposure_history() noexcept { return auto_exposure_history_; }
        /// Persistent per-window textures the engine's temporal effects (screen-space GI, ...) keep between frames.
        [[nodiscard]] HistoryTextureCache &history_textures() noexcept { return history_textures_; }
        /// A copy of the current arrangement, for inspection (`names()`, `enabled()`).
        [[nodiscard]] FramePipeline frame_pipeline_snapshot() { return *frame_pipeline_.lock(); }

      private:
        friend struct FrameBuildContext;

        /// State the engine's own frame features share while a frame is being declared. Everything here is
        /// also reachable through public means (the render graph, the blackboard, the settings); this only
        /// carries the values the monolithic frame builder had as locals.
        struct BuiltinFrameState;
        mutable Async::Mutex<FramePipeline> frame_pipeline_;
        mutable Async::Mutex<std::vector<RenderFrameDesc>> queued_views_;
        /// Renders (and clears) the queued views; the frame entry points call it first, and a queued view's own frame does not recurse into it.
        [[nodiscard]] Core::RendererResult render_queued_views();
        /// Scene and Post stage replacements (see `set_frame_stage_driver`).
        Async::Mutex<std::array<FrameFeatureFn, 2>> frame_stage_drivers_;
        AutoExposureHistory auto_exposure_history_;
        HistoryTextureCache history_textures_;
        mutable Async::Mutex<std::shared_ptr<const SpaceModel>> space_model_{std::make_shared<const SpaceModel>()};
        void register_builtin_frame_features();
        [[nodiscard]] Core::RendererResult build_frame_feature_mesh_skinning(FrameBuildContext &context);
        void destroy_skinning_gpu_resources() noexcept;
        /// The buffer of previous-frame skinned positions, parallel to the vertex arena (at least `min_vertices`
        /// entries; always valid once a device exists). Recreating it invalidates every skin's history.
        [[nodiscard]] RHI::BufferHandle ensure_previous_positions_buffer(u64 min_vertices);
        struct SkinResource {
            std::vector<GeometryVertex> bind_vertices;
            std::vector<SkinInfluence> influences;
            std::vector<glm::mat4> pending;
            std::vector<u32> morph_offsets;
            std::vector<MorphDelta> morph_entries;
            u32 morph_target_count = 0;
            std::vector<f32> pending_weights;
            bool first_pose = true;      // no earlier pose has been written to the arena
            bool settle_pending = false; // pose just changed; re-run once so previous == current when it stops
            RHI::BufferHandle bind_buffer{};
            RHI::BufferHandle influence_buffer{};
            RHI::BufferHandle morph_offset_buffer{};
            RHI::BufferHandle morph_entry_buffer{};
            bool dirty = false;
        };
        struct SkinningState {
            static constexpr u32 kRingSlots = 8;
            static constexpr u32 kRingMatrices = 16384;
            static constexpr u32 kRingWeights = 65536;
            std::unordered_map<u64, SkinResource> skins;
            RHI::BufferHandle joint_ring[kRingSlots]{};
            RHI::BufferHandle weight_ring[kRingSlots]{};
            RHI::BufferHandle dummy_buffer{};
            RHI::BufferHandle previous_positions{};
            u64 previous_capacity_vertices = 0;
            u64 ring_counter = 0;
        };
        Async::Mutex<SkinningState> skinning_;
        [[nodiscard]] Core::RendererResult build_frame_feature_atmosphere_luts(FrameBuildContext &context);
        [[nodiscard]] Core::RendererResult build_frame_feature_spectral_path_tracing(FrameBuildContext &context);
        [[nodiscard]] Core::RendererResult build_frame_feature_ambient_occlusion(FrameBuildContext &context);
        [[nodiscard]] Core::RendererResult build_frame_feature_global_illumination(FrameBuildContext &context);
        /// Feature `lighting_data` (Scene stage): publishes the frame's lighting constants and clustered light list on the blackboard
        /// (LightingConstants, LocalLights, LightClusterRanges, LightClusterIndices) so any later feature can light with them.
        [[nodiscard]] Core::RendererResult build_frame_feature_lighting_data(FrameBuildContext &context);
        [[nodiscard]] Core::RendererResult build_frame_feature_lighting(FrameBuildContext &context);
        [[nodiscard]] Core::RendererResult build_frame_feature_restir_history_copy(FrameBuildContext &context);
        [[nodiscard]] Core::RendererResult build_frame_feature_msaa_resolve(FrameBuildContext &context);
        [[nodiscard]] Core::RendererResult build_frame_feature_instance_culling(FrameBuildContext &context);
        [[nodiscard]] Core::RendererResult build_frame_feature_shadow_maps(FrameBuildContext &context);
        [[nodiscard]] Core::RendererResult build_frame_feature_z_prepass(FrameBuildContext &context);
        [[nodiscard]] Core::RendererResult build_frame_feature_gbuffer(FrameBuildContext &context);
        [[nodiscard]] Core::RendererResult build_frame_feature_hiz_build(FrameBuildContext &context);
        [[nodiscard]] Core::RendererResult build_frame_feature_scene_background(FrameBuildContext &context);
        [[nodiscard]] Core::RendererResult build_frame_feature_light_indicators(FrameBuildContext &context);
        [[nodiscard]] Core::RendererResult build_frame_feature_motion_blur(FrameBuildContext &context);
        [[nodiscard]] Core::RendererResult build_frame_feature_post_process_aa(FrameBuildContext &context);
        [[nodiscard]] Core::RendererResult build_frame_feature_effects_before_bloom(FrameBuildContext &context);
        [[nodiscard]] Core::RendererResult build_frame_feature_bloom(FrameBuildContext &context);
        [[nodiscard]] Core::RendererResult build_frame_feature_effects_after_bloom(FrameBuildContext &context);
        [[nodiscard]] Core::RendererResult build_frame_feature_tone_mapping(FrameBuildContext &context);



        struct FrameDeferredTargets {
            Core::Extent2D extent{};
            DeferredTargetFormats formats{};
            RHI::SampleCount samples = RHI::SampleCount::X1;
            RHI::TextureHandle gbuffer_albedo{};
            RHI::TextureViewHandle gbuffer_albedo_view{};
            RHI::TextureHandle gbuffer_normal{};
            RHI::TextureViewHandle gbuffer_normal_view{};
            RHI::TextureHandle gbuffer_material{};
            RHI::TextureViewHandle gbuffer_material_view{};
            RHI::TextureHandle gbuffer_emissive{};
            RHI::TextureViewHandle gbuffer_emissive_view{};


            RHI::TextureHandle motion{};
            RHI::TextureViewHandle motion_view{};
            RHI::TextureHandle scene_color{};
            RHI::TextureViewHandle scene_color_view{};
            RHI::TextureHandle depth{};
            RHI::TextureViewHandle depth_view{};


            RHI::TextureHandle msaa_depth{};
            RHI::TextureViewHandle msaa_depth_view{};
        };

        static constexpr u32 max_directional_shadow_cascades = 4;
        static constexpr u32 max_lighting_spot_lights = 8;
        static constexpr u32 max_lighting_point_lights = 8;
        static constexpr u32 max_shadowed_point_lights = 4;
        static constexpr u32 max_shadow_views = max_directional_shadow_cascades +
                                                max_lighting_spot_lights +
                                                max_shadowed_point_lights * 6;


        struct alignas(16) ShadowViewGpuData {
            glm::mat4 view_projection{1.0f};
            glm::vec4 atlas_scale_bias{};
            glm::vec4 depth_params{};


            glm::vec4 filter_params{};
        };

        struct alignas(16) DirectionalLightGpuData {
            glm::vec4 direction_angular_radius{};
            glm::vec4 radiance_shadow{};


            /// View-space distance at which each cascade ends (its far edge).
            glm::vec4 cascade_splits{};


            /// View-space distance at which each cascade starts cross-fading into the next one.
            ///
            /// Stored explicitly rather than derived from a ratio so the fade band can be sized
            /// from the cascade's own extent instead of from an arbitrary percentage.
            glm::vec4 cascade_fade_starts{};
            glm::vec4 cascade_params{};
        };

        struct alignas(16) SpotLightGpuData {
            glm::vec4 position_range{};
            glm::vec4 direction_outer_cos{};
            glm::vec4 radiance_inner_cos{};
            glm::vec4 shadow_params{};
        };

        struct alignas(16) PointLightGpuData {
            glm::vec4 position_range{};
            glm::vec4 radiance_source_radius{};
            glm::vec4 shadow_params{};
        };

        /// One entry of the clustered local-light list (`sturdy_lighting_data.slang` `LocalLightGpuData`).
        struct alignas(16) LocalLightGpuData {
            /// xyz position, w range.
            glm::vec4 position_range{};
            /// Spot: xyz cone axis, w cos(outer half-angle). Point: w = -2.
            glm::vec4 direction_outer_cos{};
            /// rgb radiance, w cos(inner half-angle) for spots.
            glm::vec4 radiance_inner_cos{};
            /// x first shadow view (-1 none), y source radius, z 0 = spot / 1 = point.
            glm::vec4 shadow_radius_kind{};
        };

        struct alignas(16) ShadowLightingGpuData {
            glm::mat4 inverse_view_projection{1.0f};
            glm::mat4 view_projection{1.0f};
            glm::mat4 view{1.0f};
            glm::vec4 camera_position_near{};
            glm::vec4 ambient_radiance_exposure{};
            glm::vec4 background_color{};
            glm::vec4 counts{};
            glm::vec4 shadow_params{};

            glm::vec4 contact_shadow_params{};


            /// Contact-shadow tuning that did not fit `contact_shadow_params`:
            /// `(max intensity, fade-out view distance, unused, unused)`.
            glm::vec4 contact_shadow_params_extra{};
            glm::vec4 viewport_params{};
            glm::vec4 spectral_params{};
            DirectionalLightGpuData sun{};
            std::array<SpotLightGpuData, max_lighting_spot_lights> spot_lights{};
            std::array<PointLightGpuData, max_lighting_point_lights> point_lights{};
            std::array<ShadowViewGpuData, max_shadow_views> shadow_views{};
            /// Clustered lighting: (tiles x, tiles y, depth slices, tile size in pixels).
            glm::vec4 cluster_grid{};
            /// (near, far, slice scale, slice bias): slice = floor(log(view depth) * scale + bias).
            glm::vec4 cluster_depth{};
            /// (1 = clustered lighting on, local light count, max lights per cluster, unused).
            glm::vec4 cluster_flags{};
            /// Indirect specular: (environment intensity, 0 = no environment; screen-space reflection intensity, 0 = none;
            /// 1 = specular occlusion; unused).
            glm::vec4 indirect_specular{};
        };

        struct ShadowRenderView {
            glm::mat4 view_projection{1.0f};
            Frustum frustum{};
            RHI::Rect2D viewport{};


            /// Indices into `FrameSubmission::draws` for the casters that can affect this view.
            ///
            /// Only populated for directional cascades, where the caster set is computed anyway
            /// while fitting the cascade depth range. It is a conservative superset (sphere bounds,
            /// no exact silhouette test): false positives cost a culled draw, false negatives would
            /// drop a shadow and are not permitted. When `has_caster_list` is false the recorder
            /// falls back to scanning every submitted draw against `frustum`.
            vector<u32> caster_indices;
            bool has_caster_list = false;
        };

        /// Placement of one directional cascade inside the dedicated directional depth atlas.
        ///
        /// Coordinates and `resolution` are in texels of that atlas. Cascade tiles never overlap
        /// and are never shared with punctual (spot/point) shadows.
        struct DirectionalCascadeTile {
            u32 x = 0;
            u32 y = 0;
            u32 resolution = 0;
        };

        /// Deliberate, fully predictable directional-cascade allocation.
        ///
        /// Cascade resolutions come from configuration rather than from whatever a generic atlas
        /// packer happens to have left over, so the far cascade cannot silently collapse to a
        /// fraction of the near cascade's resolution.
        struct DirectionalAtlasLayout {
            std::array<DirectionalCascadeTile, max_directional_shadow_cascades> tiles{};
            u32 cascade_count = 0;
            u32 width = 0;
            u32 height = 0;

            /// Reports whether the layout describes at least one usable cascade tile.
            ///
            /// @return Returns true when a directional atlas should be allocated.
            /// @note This function does not throw exceptions.
            [[nodiscard]] explicit operator bool() const noexcept {
                return cascade_count != 0 && width != 0 && height != 0;
            }
        };

        /// Frame-to-frame cascade stabilization state, owned per window surface.
        ///
        /// Holds the last accepted light-space cascade edge length per cascade so the ladder
        /// quantization in `stabilize_cascade_extent` can apply hysteresis and never oscillate
        /// between two rungs while the camera sits on a quantization threshold. Values are in world
        /// units; zero means "no history yet".
        struct DirectionalShadowState {
            std::array<f32, max_directional_shadow_cascades> stable_extent{};
        };

        struct PreparedShadowFrame {
            ShadowLightingGpuData gpu{};


            /// Cascade views, rendered into the dedicated directional atlas.
            vector<ShadowRenderView> directional_views;


            /// Spot/point views, rendered into the shared punctual atlas.
            vector<ShadowRenderView> punctual_views;
            bool atlas_used = false;
            bool directional_atlas_used = false;
            /// Clustered lighting this frame (false: the lighting pass loops the first 8 spot + 8 point lights).
            bool clustered = false;
            u32 local_light_count = 0;
            u32 cluster_count = 0;
            u32 clustered_entries = 0;
            u32 clustered_dropped = 0;
        };

        struct FrameShadowTargets {
            u32 atlas_size = 0;
            RHI::Format format = RHI::Format::D32Float;
            RHI::TextureHandle atlas{};
            RHI::TextureViewHandle atlas_view{};
            RHI::BufferHandle lighting_buffer{};
            /// Clustered lighting storage, grown on demand (bytes): every local light, per-cluster ranges, light indices.
            RHI::BufferHandle local_lights_buffer{};
            RHI::BufferHandle cluster_ranges_buffer{};
            RHI::BufferHandle cluster_indices_buffer{};
            u64 local_lights_capacity = 0;
            u64 cluster_ranges_capacity = 0;
            u64 cluster_indices_capacity = 0;


            DirectionalAtlasLayout directional_layout{};
            RHI::TextureHandle directional_atlas{};
            RHI::TextureViewHandle directional_atlas_view{};
        };


        struct alignas(16) AtmosphereGpuData {
            glm::vec4 rayleigh_scattering_exp_scale{};
            glm::vec4 mie_scattering_exp_scale{};
            glm::vec4 mie_extinction_phase_g{};
            glm::vec4 ozone_absorption_center_altitude{};
            glm::vec4 ozone_width_planet_atmosphere_radius{};
            glm::vec4 ground_albedo{};
            glm::vec4 planet_center_world{};
            glm::vec4 camera_position_planet_space{};
            glm::vec4 sun_direction_angular_radius{};
            glm::vec4 sun_illuminance{};
        };


        struct FrameAtmosphereTargets {
            RHI::BufferHandle constants_buffer{};
        };




        struct HiZPyramidTargets {


            Core::Extent2D extent{};
            u32 mip_levels = 0;
            RHI::TextureHandle texture{};


            vector<RHI::TextureViewHandle> mip_views;

            RHI::TextureViewHandle full_view{};


            bool has_valid_data = false;
        };


        /// Persistent linear view-space depth pyramid consumed by the XeGTAO ambient-occlusion
        /// passes: mip 0 is full-resolution linear depth, mips 1..4 are depth-aware reductions.
        ///
        /// Owned per *frame in flight*, not per window. The pyramid is written and consumed entirely
        /// within one frame, and with `max_frames_in_flight` > 1 two frames' graph submissions can
        /// overlap on the GPU: a single per-window instance would let frame N+1's prefilter overwrite
        /// the depth frame N's horizon search is still reading. Every other intra-frame graph
        /// resource here has per-frame lifetime for the same reason (render-graph transients are
        /// allocated fresh each frame and handed to the slot for delayed destruction) - `hiz_pyramid`
        /// is per window only because it is deliberately cross-frame history.
        ///
        /// Keeping it persistent per slot rather than making it a graph transient avoids recreating
        /// five mip storage views every frame; the slot's fence is already waited before recording,
        /// so reallocating on a resolution change is safe. Sized in `ensure_gtao_depth_pyramid`.
        struct GtaoDepthPyramid {
            Core::Extent2D extent{};
            RHI::TextureHandle texture{};


            /// One single-mip storage view per level, in mip order; always `kGtaoDepthMipLevels`
            /// entries when the pyramid is ready.
            vector<RHI::TextureViewHandle> mip_views;


            /// Full-chain sampled view used by the GTAO main pass's `SampleLevel` taps.
            RHI::TextureViewHandle full_view{};

            /// Created shared between the graphics and compute queue families, so the async compute queue may read it.
            bool concurrent = false;
            /// R16Float or R32Float (see `gtao_pyramid_format`).
            RHI::Format format = RHI::Format::R32Float;
        };




        struct FrameGpuTimingTarget {
            RHI::QuerySetHandle query_set{};
            u32 capacity = 0;
            vector<RenderGraph::GpuPassTiming> pending;
            bool has_pending_results = false;
        };


        struct FrameCpuTimingTarget {
            vector<RenderGraph::CpuPassTiming> pass_timings;
            vector<std::pair<string, f64>> stage_timings;
            bool has_pending_results = false;
        };

        struct FrameSpectralPhotonTargets {
            RHI::BufferHandle photons{};
            RHI::BufferHandle valid_count{};
            RHI::BufferHandle hash_heads{};
            u32 photon_capacity = 0;
            u32 hash_capacity = 0;


            bool populated = false;


            u64 state_signature = 0;
        };


        struct RetiredPresentationResources {
            RHI::SwapchainHandle swapchain{};
            RHI::TextureHandle depth_texture{};
            RHI::TextureViewHandle depth_view{};
            vector<RHI::FenceHandle> completion_fences;
        };

        struct FrameInFlight {
            RHI::FenceHandle fence{};


            GtaoDepthPyramid gtao_depth_pyramid;


            vector<RHI::CommandBufferHandle> command_buffers;
            vector<RHI::TextureHandle> transient_textures;
            vector<RHI::TextureViewHandle> transient_texture_views;
            vector<RHI::SamplerHandle> transient_samplers;
            /// Arena ranges of meshes destroyed before this frame was submitted; freed when its fence signals.
            vector<GeometryRange> retired_geometry;
            vector<RHI::BindGroupHandle> transient_bind_groups;


            vector<RHI::RenderBundleHandle> transient_render_bundles;


            TransientBuffers transient_buffers;
            vector<RHI::AccelerationStructureHandle> transient_acceleration_structures;


            vector<RHI::SwapchainHandle> retired_swapchains;
            vector<RHI::TextureHandle> retired_presentation_textures;
            vector<RHI::TextureViewHandle> retired_presentation_texture_views;
            FrameDeferredTargets deferred_targets{};
            /// Sets of deferred targets this slot used before and may need again: a slot serves several views (the window and
            /// each off-screen target aimed through it) whose sizes or sample counts differ, so a set that does not fit the
            /// current view is parked here and swapped back when its view returns, instead of being destroyed and rebuilt every frame.
            vector<FrameDeferredTargets> parked_deferred_targets;
            FrameShadowTargets shadow_targets{};
            FrameAtmosphereTargets atmosphere_targets{};
            FrameGpuTimingTarget gpu_timing{};
            FrameCpuTimingTarget cpu_timing{};


            RHI::QuerySetHandle pregraph_gpu_timing_query_set{};
            vector<RenderGraph::GpuPassTiming> pregraph_gpu_timing_pending;
            /// Persistent, grow-only scene TLAS + scratch + upload buffers for this frame slot (see
            /// `prepare_spectral_scene_acceleration_structure`); destroyed only on full slot teardown.
            struct SpectralSceneCache {
                RHI::AccelerationStructureHandle tlas{};
                u64 tlas_size = 0;
                RHI::BufferHandle scratch{};
                u64 scratch_size = 0;
                RHI::BufferHandle instance_buffer{};
                u64 instance_capacity = 0;
                RHI::BufferHandle scene_instance_buffer{};
                u64 scene_instance_capacity = 0;
                RHI::BufferHandle material_buffer{};
                u64 material_capacity = 0;
            } spectral_scene_cache;
            /// Persistent ReSTIR GI frame-constants uniform buffer for this frame slot.
            RHI::BufferHandle restir_gi_constants{};
            RHI::AccelerationStructureHandle scene_tlas{};
            RHI::BufferHandle spectral_scene_instances{};
            RHI::BufferHandle spectral_materials{};


            vector<TextureHandle> spectral_material_textures;
            RHI::BufferHandle spectral_frame_constants{};
            RHI::BufferHandle spectral_photon_constants{};
            glm::vec4 spectral_scene_bounds{0.0f, 0.0f, 0.0f, 1.0f};
            FrameSpectralPhotonTargets spectral_photon_targets{};
            bool submitted = false;
        };

        struct OffscreenRenderTargetGpuResources {
            RHI::TextureHandle texture{};
            /// The whole mip chain: what samplers read.
            RHI::TextureViewHandle view{};
            /// One single-level view per mip: attachments (level 0 is what a frame draws into) and the source of each downsample.
            std::vector<RHI::TextureViewHandle> mip_views;
            RHI::SamplerHandle sampler{};
        };

        struct OffscreenRenderTargetRecord {
            /// What the caller asked for (kept so a new device can resolve it again).
            OffscreenRenderTargetDescription description{};
            /// What it resolved to on the current device; the GPU objects follow this.
            ResolvedOffscreenRenderTargetConfig config{};
            RHI::TextureHandle texture{};
            RHI::TextureViewHandle view{};
            std::vector<RHI::TextureViewHandle> mip_views;
            RHI::SamplerHandle sampler{};
            TextureHandle sampled_texture{};
            bool initialized = false;
            bool alive = false;
        };

        struct ResolvedOffscreenRenderTarget {
            RHI::TextureHandle texture{};
            /// Level 0, single-level: the attachment a frame draws into.
            RHI::TextureViewHandle view{};
            std::vector<RHI::TextureViewHandle> mip_views;
            Core::Extent2D extent{};
            RHI::Format format = RHI::Format::BGRA8UnormSrgb;
            /// 0 = the frame's own MSAA setting applies.
            u32 msaa_samples = 0;
            bool storage = false;
            bool initialized = false;
        };

        struct SpectralAccumulationTarget {
            Core::Extent2D extent{};
            RHI::TextureHandle texture{};
            RHI::TextureViewHandle view{};
            u64 state_signature = 0;
            u64 last_frame_index = 0;
            bool initialized = false;
        };

        struct SceneFrameGpuResources {
            RHI::BufferHandle view_buffer{};
            RHI::BufferHandle object_buffer{};
            usize object_capacity = 0;


            RHI::BufferHandle indirect_commands_buffer{};
            usize indirect_commands_capacity = 0;
            RHI::BufferHandle compacted_indices_buffer{};
            usize compacted_indices_capacity = 0;
            // Per-draw constants of the mesh-shader displacement path (dynamic-offset uniform ring).
            RHI::BufferHandle displacement_mesh_buffer{};
            u32 displacement_mesh_capacity = 0;
        };

        /// Rolling display-timing state for one swapchain, updated once per frame from the RHI's past-presentation
        /// results. Reset whenever the swapchain is recreated.
        struct PresentFeedbackState {
            Core::PresentTimingFeedback feedback{};
            RHI::SwapchainHandle swapchain{};
            bool variable_refresh_reported = false;
            u64 last_display_time_ns = 0;
            u64 last_displayed_present_id = 0;
            u32 frames_since_timing_query = 0;
            std::vector<f64> intervals;   // ring of the last `interval_window` display intervals
            usize interval_cursor = 0;
            static constexpr usize interval_window = 240;
            /// Frame-start time (steady ns) per present id, for the frames whose display time is still pending.
            std::vector<std::pair<u64, u64>> pending_starts;
            std::vector<f64> frame_to_display; // ring, same window size
            usize frame_to_display_cursor = 0;
        };

        struct WindowSurfaceRecord {
            WindowManager::Window *window = nullptr;
            Core::RenderSurfaceHandle surface{};
            RHI::SurfaceHandle rhi_surface{};
            RHI::SwapchainHandle rhi_swapchain{};
            RHI::TextureHandle depth_texture{};
            RHI::TextureViewHandle depth_view{};
            RHI::Format depth_format = RHI::Format::D32Float;
            Core::Extent2D swapchain_extent{};
            u32 desired_frames_in_flight = 2;
            Core::PresentationSettings presentation{};


            f32 ui_reference_white_nits = 0.0f;
            bool primary = false;
            bool rhi_swapchain_dirty = true;
            bool explicit_presentation_change_pending = false;


            vector<RHI::FenceHandle> active_presentation_completion_fences;
            optional<RHI::FenceHandle> pending_present_completion_fence;
            vector<RetiredPresentationResources> retired_presentation_resources;


            optional<Async::TaskHandle<RHI::RhiExpected<RHI::PresentOutcome>>> pending_present;
            // Holds the outcome when the backend presents inline rather than on the presentation
            // coordinator's thread (RenderThreadingCapabilities::backend_allows_async_presentation).
            // `drain_pending_present` consumes whichever of the two is engaged.
            optional<RHI::RhiExpected<RHI::PresentOutcome>> pending_present_inline;


            f64 last_present_lock_wait_ms = 0.0;
            SpectralAccumulationTarget spectral_accumulation{};


            vector<FrameInFlight> frames_in_flight;


            vector<SceneFrameGpuResources> scene_frame_resources;


            RenderGraph graph;
            /// Timeline semaphores that order this window's frames between the graphics and the async compute queue (created with the first frame that
            /// splits). Per window: each window's frames are submitted from its own render thread, and a timeline's values must grow in submission order.
            RenderGraphQueueSync async_queue_sync;


            RenderGraphBlackboard graph_resources;


            HiZPyramidTargets hiz_pyramid;


            DirectionalShadowState directional_shadow{};


            unique_ptr<Async::Mutex<FrameTimingSnapshot>> last_frame_timings =
                std::make_unique<Async::Mutex<FrameTimingSnapshot>>();


            RHI::PresentTimingCapabilities present_timing_caps{};
            u64 next_present_id = 1;
            u64 frame_start_steady_ns = 0;
            // Shared with other threads' `present_timing_feedback` / `wait_for_present_queue` readers.
            unique_ptr<Async::Mutex<PresentFeedbackState>> present_feedback =
                std::make_unique<Async::Mutex<PresentFeedbackState>>();
        };



        struct RenderItemBindingState {
            RHI::RenderPipelineHandle pipeline{};
            MaterialInstanceHandle material{};
            u32 material_frame_slot = ~0u;


            bool arena_bound = false;

            /// Camera lens strength carried to the shader in the model matrix (0 = none).
            f32 camera_lens = 0.0f;


            RHI::BindGroupHandle bound_object_history_group{};

            /// The cull state set on the recording when the bound pipeline takes it dynamically (see CullState.hpp).
            CullStateBinding cull{};
        };


        struct FrameSubmission {
            vector<RenderItem> draws;


            vector<RenderItem> gizmo_draws;
            glm::mat4 view_projection{1.0f};
            glm::mat4 inverse_view_projection{1.0f};
            u64 frame_index = 0;
            CameraView camera{};
            SceneLighting lighting{};
            DeferredTargetFormats deferred_formats{};
            RenderGraphSettings render_graph{};
            OffscreenRenderTargetHandle offscreen_target{};
            vector<RHI::BindGroupHandle> transient_bind_groups;
            TransientBuffers transient_buffers;
            std::unique_ptr<DisplacementMeshFrame> displacement_mesh_frame;


            vector<RHI::RenderBundleHandle> transient_render_bundles;
            TextAtlasRetiredResources retired_text_atlas_resources;
            UString debug_label;


            vector<std::pair<string, f64>> pre_dispatch_stage_timings_ms;
        };

        struct SceneFrameState;
        struct BuiltinFrameState {
            FrameSubmission *submission = nullptr;
            WindowSurfaceRecord *record = nullptr;
            FrameInFlight *slot = nullptr;
            RenderGraphTextureHandle gbuffer_motion{};
            RenderGraphTextureHandle depth_texture{};
            vector<RenderGraphTextureHandle> *logical_graph_textures = nullptr;
            std::function<void(LogicalRenderGraphTexture, RenderGraphTextureHandle)> map_logical_texture;
            u32 frame_slot_index = 0;
            RHI::SampleCount framebuffer_samples = RHI::SampleCount::X1;
            glm::vec4 background{0.0f};
            SceneFrameState *scene = nullptr;
            /// Finishes an off-screen target (encode + mip chain); empty when the frame draws to a window.
            std::function<Core::RendererResult()> offscreen_finalize;
        };



        struct GpuDrawIndexedIndirectCommand {
            u32 index_count = 0;
            u32 instance_count = 0;
            u32 first_index = 0;
            i32 vertex_offset = 0;
            u32 first_instance = 0;
        };


        struct InstancedBatch {
            MeshHandle mesh{};
            MaterialInstanceHandle material{};
            RHI::CullMode cull_mode = RHI::CullMode::Back;
            RHI::FrontFace front_face = RHI::FrontFace::CounterClockwise;


            u32 first_object_index = 0;
            u32 instance_count = 0;
        };


        struct HiZCullInput {
            RHI::TextureViewHandle pyramid_view{};
            u32 extent_width = 0;
            u32 extent_height = 0;
            u32 mip_count = 0;
            bool valid = false;
        };

        /// The scene half's per-frame working set, shared by the Scene-stage features (`instance_culling`,
        /// `shadow_maps`, `z_prepass`, `gbuffer`, `hiz_build`). Everything a feature *produces for another feature*
        /// goes through the blackboard instead; this is only the engine's own culling/batching data.
        struct SceneFrameState {
            const vector<InstancedBatch> *instanced_batches = nullptr;
            SceneFrameGpuResources *instance_cull_resources = nullptr;
            HiZCullInput *hiz_cull_input = nullptr;
            const PreparedShadowFrame *shadow_frame = nullptr;
            RHI::BindGroupHandle object_history_group{};
            std::span<const RenderItem> gbuffer_draws;
            ItemCuller culler{};
            bool full_path_tracing = false;
            bool multisampled = false;
            bool hybrid_spectral = false;
            bool spectral_photon_emission_needed = false;
            bool spectral_photon_mapping = false;
            bool spectral_accumulation_reset = false;
            RenderGraphTextureHandle spectral_effect{};
            RenderGraphTextureHandle spectral_primary_depth{};
            RenderGraphTextureHandle spectral_accumulation{};
            RenderGraphBufferHandle spectral_photons{};
            RenderGraphBufferHandle spectral_photon_count{};
            RenderGraphBufferHandle spectral_photon_hash_heads{};
        };


        struct InstanceCullResources {
            Core::Slang::Shader cull_shader;
            RHI::ShaderModuleHandle cull_module{};
            RHI::BindGroupLayoutHandle cull_bind_group_layout{};
            RHI::PipelineLayoutHandle cull_pipeline_layout{};
            RHI::ComputePipelineHandle cull_pipeline{};

            Core::Slang::Shader instanced_vertex_shader;
            RHI::ShaderModuleHandle instanced_vertex_module{};
            RHI::BindGroupLayoutHandle instance_data_bind_group_layout{};

            bool ready = false;
        };


        struct InstancedPipelineVariant {
            vector<RHI::Format> color_formats;
            RHI::Format depth_format = RHI::Format::Undefined;
            RHI::CullMode cull_mode = RHI::CullMode::Back;
            RHI::FrontFace front_face = RHI::FrontFace::CounterClockwise;
            RHI::SampleCount samples = RHI::SampleCount::X1;
            RHI::RenderPipelineHandle pipeline{};
        };
        struct InstancedTemplateResources {
            RHI::PipelineLayoutHandle pipeline_layout{};
            vector<InstancedPipelineVariant> pipeline_variants;
        };


        struct ObjectHistoryResources {
            Core::Slang::Shader vertex_shader;
            RHI::ShaderModuleHandle vertex_module{};
            RHI::BindGroupLayoutHandle bind_group_layout{};
            bool ready = false;
        };



        struct RestirGiComputeVariant {
            Core::Slang::Shader shader;
            RHI::ShaderModuleHandle module{};
            RHI::BindGroupLayoutHandle bind_group_layout{};
            RHI::PipelineLayoutHandle pipeline_layout{};
            RHI::ComputePipelineHandle pipeline{};
            vector<ReflectedResource> resources;
        };

        /// ReSTIR GI compute pipelines plus its persistent, render-extent-sized reservoir buffers.
        /// Unlike surfel GI's scene-dependent capacity pool, these are screen-space and fully
        /// reallocated (not just grown) whenever the render extent changes. `reservoir_buffer_a`/`_b`
        /// are ping-ponged frame to frame by `previous_is_a` — whichever one held this frame's
        /// temporally-combined result becomes next frame's history input. `reservoir_buffer_spatial`
        /// holds each frame's spatially-reused result, read only by the shade-resolve pass.
        struct RestirGiResources {
            RestirGiComputeVariant initial_sample;
            RestirGiComputeVariant temporal_reuse;
            RestirGiComputeVariant spatial_reuse;
            RestirGiComputeVariant shade_resolve;
            RestirGiComputeVariant history_copy;

            RHI::BufferHandle reservoir_buffer_a{};
            RHI::BufferHandle reservoir_buffer_b{};
            RHI::BufferHandle reservoir_buffer_spatial{};
            /// Ray-guiding cache, ping-ponged in lockstep with `previous_is_a` alongside the reservoir
            /// buffers (see `GuideGpuData`).
            RHI::BufferHandle guide_buffer_a{};
            RHI::BufferHandle guide_buffer_b{};
            RHI::TextureHandle previous_scene_color_texture{};
            RHI::TextureViewHandle previous_scene_color_view{};
            RHI::SamplerHandle linear_sampler{};
            RHI::SamplerHandle atmosphere_sampler{};
            /// GI-grid extent (render extent / `grid_scale`, rounded up) the reservoir and guide buffers are sized for.
            u32 reservoir_extent_x = 0;
            u32 reservoir_extent_y = 0;
            u32 grid_scale = 0;
            /// Extent of `previous_scene_color_texture` (half the render extent, rounded up).
            u32 history_extent_x = 0;
            u32 history_extent_y = 0;
            u32 render_extent_x = 0;
            u32 render_extent_y = 0;
            bool previous_is_a = false;
            bool has_history = false;
            /// This is Renderer-level singleton state (not per-`FrameInFlight` slot) deliberately: the
            /// reservoir/history buffers it reprojects against are also singletons, so it must track
            /// strictly the immediately preceding frame regardless of how many frames are in flight.
            glm::mat4 previous_view_projection{1.0f};

            bool ready = false;
        };

        struct SvgfComputeVariant {
            Core::Slang::Shader shader;
            RHI::ShaderModuleHandle module{};
            RHI::BindGroupLayoutHandle bind_group_layout{};
            RHI::PipelineLayoutHandle pipeline_layout{};
            RHI::ComputePipelineHandle pipeline{};
            vector<ReflectedResource> resources;
        };

        /// SVGF denoiser pipelines plus its persistent, render-extent-sized history textures (color,
        /// raw luminance moments, history length), each ping-ponged like `RestirGiResources`' reservoir
        /// buffers via `previous_is_a`. `color_history_a`/`_b` hold the *once-filtered* (first a-trous
        /// iteration) result rather than the raw temporally-accumulated color — see
        /// Shaders/svgf_atrous.slang's header for why.
        struct SvgfResources {
            SvgfComputeVariant temporal_accumulate;
            SvgfComputeVariant atrous;

            RHI::TextureHandle color_history_a{};
            RHI::TextureViewHandle color_history_a_view{};
            RHI::TextureHandle color_history_b{};
            RHI::TextureViewHandle color_history_b_view{};
            RHI::TextureHandle moments_history_a{};
            RHI::TextureViewHandle moments_history_a_view{};
            RHI::TextureHandle moments_history_b{};
            RHI::TextureViewHandle moments_history_b_view{};
            RHI::TextureHandle history_length_a{};
            RHI::TextureViewHandle history_length_a_view{};
            RHI::TextureHandle history_length_b{};
            RHI::TextureViewHandle history_length_b_view{};
            u32 extent_x = 0;
            u32 extent_y = 0;
            bool previous_is_a = false;
            bool has_history = false;

            bool ready = false;
        };


        struct GtaoComputeVariant {
            Core::Slang::Shader shader;
            RHI::ShaderModuleHandle module{};
            RHI::BindGroupLayoutHandle bind_group_layout{};
            RHI::PipelineLayoutHandle pipeline_layout{};
            RHI::ComputePipelineHandle pipeline{};
            vector<ReflectedResource> resources;
        };


        /// Pipelines shared by every window for the three-pass spatial-only XeGTAO implementation.
        struct GtaoResources {
            GtaoComputeVariant prefilter_depth;
            GtaoComputeVariant main_pass;
            GtaoComputeVariant denoise;


            /// Point/clamp sampler for the depth pyramid. Filtering linear depth across a
            /// silhouette would average two unrelated surfaces into a horizon that exists nowhere.
            RHI::SamplerHandle point_sampler{};

            bool ready = false;
        };


        struct ObjectHistoryPipelineVariant {
            vector<RHI::Format> color_formats;
            RHI::Format depth_format = RHI::Format::Undefined;
            bool standard_depth_test = false;
            RHI::CullMode cull_mode = RHI::CullMode::Back;
            RHI::FrontFace front_face = RHI::FrontFace::CounterClockwise;
            RHI::SampleCount samples = RHI::SampleCount::X1;
            RHI::RenderPipelineHandle pipeline{};
        };
        struct ObjectHistoryTemplateResources {
            RHI::PipelineLayoutHandle pipeline_layout{};
            vector<ObjectHistoryPipelineVariant> pipeline_variants;
        };

        struct DeferredMsaaPipelineVariant {
            RHI::Format color_format = RHI::Format::Undefined;
            RHI::RenderPipelineHandle pipeline{};
        };


        struct DeferredMsaaResources {
            Core::Slang::Shader shader;
            RHI::ShaderModuleHandle vertex_module{};
            RHI::ShaderModuleHandle fragment_module{};
            string vertex_entry_point;
            string fragment_entry_point;
            vector<RHI::BindGroupLayoutHandle> bind_group_layouts;
            vector<u32> bind_group_layout_sets;
            RHI::BindGroupLayoutHandle sampled_layout{};
            u32 sampled_set = 0;
            u32 color_binding = 0;
            u32 depth_binding = 0;
            u32 geometry_depth_binding = 0;
            RHI::PipelineLayoutHandle pipeline_layout{};
            vector<DeferredMsaaPipelineVariant> pipeline_variants;
            bool ready = false;
        };

        struct ShadowLightingPipelineVariant {
            RHI::Format color_format = RHI::Format::Undefined;
            RHI::RenderPipelineHandle pipeline{};
        };

        struct ShadowLightingResources {
            Core::Slang::Shader shader;
            RHI::ShaderModuleHandle vertex_module{};
            RHI::ShaderModuleHandle fragment_module{};
            string vertex_entry_point;
            string fragment_entry_point;
            vector<RHI::BindGroupLayoutHandle> bind_group_layouts;
            vector<u32> bind_group_layout_sets;
            RHI::PipelineLayoutHandle pipeline_layout{};
            RHI::SamplerHandle gbuffer_sampler{};
            RHI::SamplerHandle shadow_depth_sampler{};
            RHI::SamplerHandle shadow_compare_sampler{};


            RHI::SamplerHandle atmosphere_sampler{};
            vector<ShadowLightingPipelineVariant> pipeline_variants;
            bool ready = false;
        };



        struct HiZBuildResources {
            Core::Slang::Shader shader;
            RHI::ShaderModuleHandle vertex_module{};
            RHI::ShaderModuleHandle reduce_module{};
            RHI::BindGroupLayoutHandle bind_group_layout{};
            RHI::PipelineLayoutHandle pipeline_layout{};
            RHI::RenderPipelineHandle pipeline{};
            u32 source_binding = 0;
            // Mip 0 reduces the real depth buffer (Depth32Float, sample type Depth) rather than a
            // pyramid mip (R32Float, sample type Float) -- WebGPU strictly matches a bind group's
            // declared sample type against the bound view, so that path needs its own shader
            // entry point/bind-group layout/pipeline (see hiz_build.slang's reduceFromDepthMain).
            Core::Slang::Shader depth_shader;
            RHI::ShaderModuleHandle depth_reduce_module{};
            RHI::BindGroupLayoutHandle depth_bind_group_layout{};
            RHI::PipelineLayoutHandle depth_pipeline_layout{};
            RHI::RenderPipelineHandle depth_pipeline{};
            u32 depth_source_binding = 0;
            // Mips 1..N through a sampler with max reduction (hiz_build_minmax.slang), on devices that have `Feature::SamplerFilterMinMax`: one fetch for
            // the four loads of the portable path. All empty elsewhere (or when creating them failed), and the portable path runs.
            Core::Slang::Shader minmax_shader;
            RHI::ShaderModuleHandle minmax_reduce_module{};
            RHI::BindGroupLayoutHandle minmax_bind_group_layout{};
            RHI::PipelineLayoutHandle minmax_pipeline_layout{};
            RHI::RenderPipelineHandle minmax_pipeline{};
            RHI::SamplerHandle minmax_sampler{};
            u32 minmax_source_binding = 0;
            u32 minmax_sampler_binding = 0;
            RHI::Format color_format = RHI::Format::R32Float;
            bool ready = false;
        };


        struct AtmosphereLutBakePipeline {
            Core::Slang::Shader shader;
            RHI::ShaderModuleHandle module{};
            RHI::BindGroupLayoutHandle bind_group_layout{};
            RHI::PipelineLayoutHandle pipeline_layout{};
            RHI::ComputePipelineHandle pipeline{};
        };


        struct AtmosphereLutResources {
            AtmosphereLutBakePipeline transmittance;
            AtmosphereLutBakePipeline multi_scattering;
            AtmosphereLutBakePipeline sky_view;
            RHI::SamplerHandle lut_sampler{};
            bool ready = false;
        };



        struct CustomPostProcessResources {
            std::string shader_path;
            std::string module_name;
            std::string fragment_entry_point;
            RHI::Format color_format = RHI::Format::Undefined;
            FullscreenBlend blend = FullscreenBlend::None;
            FullscreenSampler sampler_desc{};
            Core::Slang::Shader shader;
            RHI::ShaderModuleHandle vertex_module{};
            RHI::ShaderModuleHandle fragment_module{};
            RHI::BindGroupLayoutHandle bind_group_layout{};
            RHI::PipelineLayoutHandle pipeline_layout{};
            RHI::SamplerHandle sampler{};
            RHI::RenderPipelineHandle pipeline{};
            u32 image_binding = 0;
            u32 sampler_binding = 0;
            u32 push_constant_size = 0;
            /// Bindings of `extraTexture0..N`, in order.
            std::vector<u32> extra_bindings;
            /// Binding of the optional read-only `StructuredBuffer<float4> effectData` (`CustomPostProcessEffect::storage_data`).
            bool has_storage = false;
            u32 storage_binding = 0;
        };

        /// One uploaded `CustomPostProcessEffect::storage_data` block. Identical bytes reuse the same buffer (a static gradient uploads
        /// once); a block nobody asked for in a long while is destroyed, by which time every frame that could read it has finished.
        struct EffectStorageBuffer {
            u64 hash = 0;
            std::vector<std::byte> bytes;
            RHI::BufferHandle buffer{};
            u64 last_used = 0;
        };
        struct EffectStorageCache {
            std::vector<EffectStorageBuffer> entries;
            u64 tick = 0;
        };

        struct SpectralIntegratorViews {
            RHI::TextureViewHandle raster_albedo{};
            RHI::TextureViewHandle raster_normal{};
            RHI::TextureViewHandle raster_material{};
            RHI::TextureViewHandle raster_emissive{};
            RHI::TextureViewHandle raster_motion{};
            RHI::TextureViewHandle raster_depth{};
            RHI::TextureViewHandle effect_output{};
            RHI::TextureViewHandle scene_color_output{};
            RHI::TextureViewHandle gbuffer_motion_output{};
            RHI::TextureViewHandle primary_depth_output{};
            RHI::TextureViewHandle accumulation_output{};


            RHI::TextureViewHandle transmittance_lut{};
            RHI::TextureViewHandle sky_view_lut{};
            RHI::BufferHandle atmosphere_constants{};
        };


        struct SpectralMaterialParameterCacheEntry {
            u64 content_revision = 0;
            glm::vec4 base_color{0.8f, 0.8f, 0.8f, 1.0f};
            glm::vec4 emissive_and_strength{0.0f, 0.0f, 0.0f, 1.0f};

            glm::vec4 surface{0.5f, 0.0f, 1.0f, 0.04f};

            glm::vec4 transmission{0.0f, 1.4878f, 0.0042f, 0.0f};

            glm::vec4 alpha_and_normal{0.0f, 1.0f, 0.0f, 0.0f};
            TextureHandle base_color_texture{};
            TextureHandle metallic_roughness_texture{};
            TextureHandle normal_texture{};
            TextureHandle occlusion_texture{};
            TextureHandle emissive_texture{};
        };

        struct SpectralPathTracingResources {
            Core::Slang::Shader shader;
            array<RHI::ShaderModuleHandle, 5> modules{};
            array<RHI::ComputePipelineHandle, 5> pipelines{};
            vector<RHI::BindGroupLayoutHandle> bind_group_layouts;
            vector<u32> bind_group_layout_sets;
            std::unordered_map<string, ReflectedResource> resource_bindings;
            RHI::PipelineLayoutHandle pipeline_layout{};


            RHI::SamplerHandle atmosphere_sampler{};
            Core::Slang::Shader photon_shader;
            array<RHI::ShaderModuleHandle, 2> photon_modules{};
            array<RHI::ComputePipelineHandle, 2> photon_pipelines{};
            RHI::BindGroupLayoutHandle photon_bind_group_layout{};
            RHI::PipelineLayoutHandle photon_pipeline_layout{};
            std::unordered_map<string, ReflectedResource> photon_resource_bindings;
            Core::Slang::Shader depth_commit_shader;
            RHI::ShaderModuleHandle depth_commit_vertex_module{};
            RHI::ShaderModuleHandle depth_commit_fragment_module{};
            RHI::BindGroupLayoutHandle depth_commit_bind_group_layout{};
            RHI::PipelineLayoutHandle depth_commit_pipeline_layout{};
            RHI::RenderPipelineHandle depth_commit_pipeline{};
            u32 depth_commit_texture_binding = 0;
            u32 material_texture_capacity = 0;
            bool ready = false;
        };

        struct ComputeKernelResource {
            struct Binding {
                std::string name;
                u32 binding = 0;
                RHI::BindingType type = RHI::BindingType::SampledTexture;
            };
            std::string shader_path;
            std::string module_name;
            std::string entry_point;
            Core::Slang::Shader shader;
            RHI::ShaderModuleHandle module{};
            RHI::BindGroupLayoutHandle bind_group_layout{};
            RHI::PipelineLayoutHandle pipeline_layout{};
            RHI::SamplerHandle sampler{};
            RHI::ComputePipelineHandle pipeline{};
            std::vector<Binding> bindings;
            u32 push_constant_size = 0;
            /// Its set 0 is a push-descriptor layout: every dispatch pushes its bindings into the command buffer instead of allocating a bind group.
            bool push_descriptor = false;
        };

        struct RayTracingKernelResource {
            std::string shader_path, module_name, raygen, miss, closest_hit;
            Core::Slang::Shader shader;
            std::vector<RHI::ShaderModuleHandle> modules;
            RHI::BindGroupLayoutHandle bind_group_layout{};
            RHI::PipelineLayoutHandle pipeline_layout{};
            RHI::SamplerHandle sampler{};
            RHI::RayTracingPipelineHandle pipeline{};
            RHI::BufferHandle sbt{};
            RHI::TraceRaysDesc regions{};
            std::vector<ComputeKernelResource::Binding> bindings;
            u32 push_constant_size = 0;
        };

        struct CustomComputeEffectResources {
            std::string shader_path;
            std::string module_name;
            std::string compute_entry_point;
            Core::Slang::Shader shader;
            RHI::ShaderModuleHandle module{};
            RHI::BindGroupLayoutHandle bind_group_layout{};
            RHI::PipelineLayoutHandle pipeline_layout{};
            RHI::SamplerHandle sampler{};
            RHI::ComputePipelineHandle pipeline{};
            u32 source_binding = 0;
            u32 sampler_binding = 0;
            u32 output_binding = 0;
            u32 push_constant_size = 0;
        };



        struct ShaderHotReloadPollResult {
            std::shared_ptr<Core::Slang::ShaderWatcher> watcher;
            vector<Core::Slang::ShaderChange> changes;
        };


        /// Creates a offscreen render target GPU resources from the supplied parameters.
        ///
        /// @param description Description of the resource or operation to perform.
        ///
        /// @return Returns the value alternative on success; the error alternative describes why the operation failed.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        [[nodiscard]] Core::RendererExpected<OffscreenRenderTargetGpuResources>
        create_offscreen_render_target_gpu_resources(const ResolvedOffscreenRenderTargetConfig &config, const UString &label);
        /// The sampler `config` describes.
        [[nodiscard]] Core::RendererExpected<RHI::SamplerHandle> create_offscreen_render_target_sampler(
            const ResolvedOffscreenRenderTargetConfig &config, const UString &label);
        /// Resolves `request` against the current device (`resolve_offscreen_render_target`) and logs any fallback it made.
        [[nodiscard]] Core::RendererExpected<ResolvedOffscreenRenderTargetConfig> resolve_offscreen_render_target_on_device(
            const OffscreenRenderTargetDescription &request);
        /// Copies a target's GPU objects, size, format and filtering onto its sampling wrapper. Caller holds the targets lock.
        void publish_offscreen_render_target(OffscreenRenderTargetRecord &target, TextureResource &sampled) noexcept;
        /// Destroys a target's texture, views and sampler (not its sampling wrapper) and clears the handles.
        void destroy_offscreen_render_target_gpu_objects(OffscreenRenderTargetRecord &target) noexcept;
        void destroy_offscreen_render_target_gpu_resources(const OffscreenRenderTargetGpuResources &gpu) noexcept;
        /// Declares the passes that end a frame (or compute write) aimed at an off-screen target: the shader sRGB encode from
        /// `linear_source` into level 0 (formats that need it; pass an empty handle otherwise), then the mip chain filtered down from
        /// level 0. `target` is the target imported into `graph` with all its levels.
        [[nodiscard]] Core::RendererResult add_offscreen_target_finalize_passes(RenderGraph &graph, RenderGraphTextureHandle target,
                                                                                RenderGraphTextureHandle linear_source,
                                                                                const ResolvedOffscreenRenderTarget &resolved,
                                                                                std::vector<RHI::BindGroupHandle> &transient_bind_groups);
        /// Resolves offscreen render target into the concrete value used by the engine.
        ///
        /// @param handle Handle identifying the target object or resource.
        ///
        /// @return Returns an engaged optional containing the result on success; returns `std::nullopt` when no result can be produced.
        /// @note This function does not throw exceptions.
        [[nodiscard]] optional<ResolvedOffscreenRenderTarget> resolve_offscreen_render_target(
            OffscreenRenderTargetHandle handle) const noexcept;
        /// Marks offscreen render target initialized using the supplied arguments and current state.
        ///
        /// @param handle Handle identifying the target object or resource.
        ///
        /// @note This function does not throw exceptions.
        void mark_offscreen_render_target_initialized(OffscreenRenderTargetHandle handle) noexcept;
        /// Performs the invalidate offscreen render targets after device loss operation for `Renderer` using the supplied arguments.
        ///
        /// @note This function does not throw exceptions.
        void invalidate_offscreen_render_targets_after_device_loss() noexcept;
        /// Returns the current or globally available restore offscreen render targets after recovery value.
        ///
        /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        [[nodiscard]] Core::RendererResult restore_offscreen_render_targets_after_recovery();
        /// Destroys the all offscreen render targets identified by the supplied parameters.
        ///
        /// @note This function does not throw exceptions.
        void destroy_all_offscreen_render_targets() noexcept;

        /// Performs the window surface operation for `Renderer` using the supplied arguments.
        ///
        /// @param surface Surface used or affected by the operation.
        ///
        /// @return Returns a pointer to the requested object/resource; ownership is not transferred unless the API explicitly states otherwise.
        /// @note This function does not throw exceptions.
        [[nodiscard]] WindowSurfaceRecord *window_surface(Core::RenderSurfaceHandle surface) noexcept;
        /// Performs the window surface operation for `Renderer` using the supplied arguments.
        ///
        /// @param surface Surface used or affected by the operation.
        ///
        /// @return Returns a pointer to the requested object/resource; ownership is not transferred unless the API explicitly states otherwise.
        /// @note This function does not throw exceptions.
        [[nodiscard]] const WindowSurfaceRecord *window_surface(Core::RenderSurfaceHandle surface) const noexcept;
        /// Finds or creates the RHI presentation resources required by the operation.
        ///
        /// @param record `record` value used by the operation.
        ///
        /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        [[nodiscard]] Core::RendererResult ensure_rhi_presentation_resources(WindowSurfaceRecord &record);


        /// Recreates RHI swapchain using the supplied arguments and current state.
        ///
        /// @param record `record` value used by the operation.
        /// @param frame_index Zero-based index of the target element or entry.
        /// @param known_extent `known_extent` value used by the operation.
        ///
        /// @return Returns an engaged optional containing the result on success; returns `std::nullopt` when no result can be produced.
        /// @note Normal inability to produce a value is represented by an empty optional.
        [[nodiscard]] Core::RendererResult recreate_rhi_swapchain(WindowSurfaceRecord &record, u64 frame_index = 0,
                                                                   optional<Core::Extent2D> known_extent = std::nullopt);


        /// Drains pending present using the supplied arguments and current state.
        ///
        /// @param record `record` value used by the operation.
        /// @param stage_timings_ms `stage_timings_ms` value used by the operation.
        ///
        /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        [[nodiscard]] Core::RendererResult drain_pending_present(
            WindowSurfaceRecord &record, vector<std::pair<string, f64>> *stage_timings_ms);

        /// Bounds how many presents may wait for the display before the next frame starts (latency modes), using
        /// present wait. A no-op without present-wait support or with `LatencyMode::Normal`.
        void bound_present_queue(WindowSurfaceRecord &record,
                                 vector<std::pair<string, f64>> *stage_timings_ms);

        /// Folds the presentation engine's newly completed display timings into `record`'s feedback state.
        void update_present_feedback(WindowSurfaceRecord &record);

        /// Resets `record`'s present feedback for a freshly created swapchain.
        void reset_present_feedback(WindowSurfaceRecord &record);
        /// Finds or creates the RHI depth resources required by the operation.
        ///
        /// @param record `record` value used by the operation.
        ///
        /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        [[nodiscard]] Core::RendererResult ensure_rhi_depth_resources(WindowSurfaceRecord &record);


        /// Renders frame dispatch using the current rendering state.
        ///
        /// @param surface Surface used or affected by the operation.
        /// @param frame `frame` value used by the operation.
        /// @param submission `submission` value used by the operation.
        ///
        /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        [[nodiscard]] Core::RendererResult render_frame_dispatch(Core::RenderSurfaceHandle surface,
                                                                  const Core::FrameInput &frame,
                                                                  FrameSubmission &submission);
        /// Renders frame RHI using the current rendering state.
        ///
        /// @param record `record` value used by the operation.
        /// @param frame `frame` value used by the operation.
        /// @param submission `submission` value used by the operation.
        ///
        /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        [[nodiscard]] Core::RendererResult render_frame_rhi(WindowSurfaceRecord &record,
                                                            const Core::FrameInput &frame,
                                                            FrameSubmission &submission);


        /// Reclaims frame slot using the supplied arguments and current state.
        ///
        /// @param slot Binding or storage slot addressed by the operation.
        /// @param destroy_retired_presentation `destroy_retired_presentation` value used by the operation.
        ///
        /// @note This function does not throw exceptions.
        void reclaim_frame_slot(FrameInFlight &slot, bool destroy_retired_presentation = false) noexcept;
        /// Finds or creates the frame deferred targets required by the operation.
        ///
        /// @param slot Binding or storage slot addressed by the operation.
        /// @param extent `extent` value used by the operation.
        /// @param formats Format used for the resource, render target, or conversion.
        /// @param samples `samples` value used by the operation.
        ///
        /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        [[nodiscard]] Core::RendererResult ensure_frame_deferred_targets(FrameInFlight &slot,
                                                                         Core::Extent2D extent,
                                                                         const DeferredTargetFormats &formats,
                                                                         RHI::SampleCount samples);
        /// Destroys the frame deferred targets identified by the supplied parameters.
        ///
        /// @param slot Binding or storage slot addressed by the operation.
        ///
        /// @note This function does not throw exceptions.
        void destroy_frame_deferred_targets(FrameInFlight &slot) noexcept;
        /// Destroys one set of deferred targets and resets it.
        void destroy_deferred_target_set(FrameDeferredTargets &targets) noexcept;
        /// Finds or creates the frame shadow targets required by the operation.
        ///
        /// @param slot Binding or storage slot addressed by the operation.
        /// @param atlas_size Requested or available size for the operation.
        ///
        /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        [[nodiscard]] Core::RendererResult ensure_frame_shadow_targets(
            FrameInFlight &slot, u32 atlas_size, const DirectionalAtlasLayout &directional_layout);


        /// Builds the deliberate directional cascade allocation for the supplied settings.
        ///
        /// @param requested_resolutions Per-cascade edge resolutions in texels, near cascade first.
        /// @param cascade_count Number of cascades that will be rendered.
        /// @param device_max_texture_dimension Largest 2D texture edge the device supports.
        ///
        /// @return Returns a packed layout whose atlas fits inside the device limit.
        /// @note Resolutions are sanitized to powers of two, forced non-increasing, and uniformly
        ///       halved until the packed atlas fits; the result is therefore always allocatable.
        /// @note This function does not throw exceptions.
        [[nodiscard]] static DirectionalAtlasLayout build_directional_atlas_layout(
            span<const u32> requested_resolutions, u32 cascade_count,
            u32 device_max_texture_dimension) noexcept;


        /// Finds or creates the dedicated directional cascade atlas for a frame slot.
        ///
        /// @param slot Frame-in-flight slot owning the shadow targets.
        /// @param layout Directional cascade allocation, or an empty layout to release the atlas.
        ///
        /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        [[nodiscard]] Core::RendererResult ensure_directional_shadow_atlas(
            FrameInFlight &slot, const DirectionalAtlasLayout &layout);
        /// Destroys the frame shadow targets identified by the supplied parameters.
        ///
        /// @param slot Binding or storage slot addressed by the operation.
        ///
        /// @note This function does not throw exceptions.
        void destroy_frame_shadow_targets(FrameInFlight &slot) noexcept;


        /// Finds or creates the frame atmosphere targets required by the operation.
        ///
        /// @param slot Binding or storage slot addressed by the operation.
        ///
        /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        [[nodiscard]] Core::RendererResult ensure_frame_atmosphere_targets(FrameInFlight &slot);
        /// Destroys the frame atmosphere targets identified by the supplied parameters.
        ///
        /// @param slot Binding or storage slot addressed by the operation.
        ///
        /// @note This function does not throw exceptions.
        void destroy_frame_atmosphere_targets(FrameInFlight &slot) noexcept;


        /// Prepares atmosphere frame for a later operation.
        ///
        /// @param submission `submission` value used by the operation.
        /// @param constants_buffer Buffer used or affected by the operation.
        ///
        /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        [[nodiscard]] Core::RendererResult prepare_atmosphere_frame(const FrameSubmission &submission,
                                                                    RHI::BufferHandle constants_buffer);
        /// Finds or creates the atmosphere lut resources required by the operation.
        ///
        /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        [[nodiscard]] Core::RendererResult ensure_atmosphere_lut_resources();


        /// Records atmosphere lut bakes using the supplied arguments and current state.
        ///
        /// @param graph `graph` value used by the operation.
        /// @param atmosphere_buffer Buffer used or affected by the operation.
        /// @param out_transmittance_lut `out_transmittance_lut` value used by the operation.
        /// @param out_multi_scattering_lut `out_multi_scattering_lut` value used by the operation.
        /// @param out_sky_view_lut `out_sky_view_lut` value used by the operation.
        /// @param transient_bind_groups `transient_bind_groups` value used by the operation.
        ///
        /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        [[nodiscard]] Core::RendererResult record_atmosphere_lut_bakes(
            RenderGraph &graph, RHI::BufferHandle atmosphere_buffer,
            RenderGraphTextureHandle &out_transmittance_lut, RenderGraphTextureHandle &out_multi_scattering_lut,
            RenderGraphTextureHandle &out_sky_view_lut, vector<RHI::BindGroupHandle> &transient_bind_groups);
        /// Destroys the atmosphere lut resources identified by the supplied parameters.
        ///
        /// @note This function does not throw exceptions.
        void destroy_atmosphere_lut_resources() noexcept;
        /// Prepares shadow frame for a later operation.
        ///
        /// @param submission `submission` value used by the operation.
        /// @param targets `targets` value used by the operation.
        /// @param prepared `prepared` value used by the operation.
        /// @param render_extent `render_extent` value used by the operation.
        ///
        /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        [[nodiscard]] Core::RendererResult prepare_shadow_frame(const FrameSubmission &submission,
                                                                 FrameShadowTargets &targets,
                                                                 DirectionalShadowState &directional_state,
                                                                 PreparedShadowFrame &prepared,
                                                                 Core::Extent2D render_extent);


        /// Finds or creates the frame GPU timing target required by the operation.
        ///
        /// @param slot Binding or storage slot addressed by the operation.
        /// @param required_pass_count Number of elements or operations to process.
        ///
        /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        [[nodiscard]] Core::RendererResult ensure_frame_gpu_timing_target(FrameInFlight &slot, u32 required_pass_count);
        /// Destroys the frame GPU timing target identified by the supplied parameters.
        ///
        /// @param slot Binding or storage slot addressed by the operation.
        ///
        /// @note This function does not throw exceptions.
        void destroy_frame_gpu_timing_target(FrameInFlight &slot) noexcept;


        /// Finds or creates the frame pregraph GPU timing target required by the operation.
        ///
        /// @param slot Binding or storage slot addressed by the operation.
        ///
        /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        [[nodiscard]] Core::RendererResult ensure_frame_pregraph_gpu_timing_target(FrameInFlight &slot);
        /// Destroys the frame pregraph GPU timing target identified by the supplied parameters.
        ///
        /// @param slot Binding or storage slot addressed by the operation.
        ///
        /// @note This function does not throw exceptions.
        void destroy_frame_pregraph_gpu_timing_target(FrameInFlight &slot) noexcept;


        /// Drains frames in flight using the supplied arguments and current state.
        ///
        /// @param record `record` value used by the operation.
        ///
        /// @note This function does not throw exceptions.
        void drain_frames_in_flight(WindowSurfaceRecord &record) noexcept;


        /// Performs the maybe flush retired swapchains operation for `Renderer` using the supplied arguments.
        ///
        /// @param record `record` value used by the operation.
        /// @param opportunistic `opportunistic` value used by the operation.
        ///
        /// @note This function does not throw exceptions.
        void maybe_flush_retired_swapchains(WindowSurfaceRecord &record, bool opportunistic) noexcept;
        /// Reclaims completed presentation fences using the supplied arguments and current state.
        ///
        /// @param record `record` value used by the operation.
        ///
        /// @note This function does not throw exceptions.
        void reclaim_completed_presentation_fences(WindowSurfaceRecord &record) noexcept;
        /// Reclaims completed retired presentations using the supplied arguments and current state.
        ///
        /// @param record `record` value used by the operation.
        ///
        /// @note This function does not throw exceptions.
        void reclaim_completed_retired_presentations(WindowSurfaceRecord &record) noexcept;
        /// Destroys the retired presentations identified by the supplied parameters.
        ///
        /// @param record `record` value used by the operation.
        ///
        /// @note This function does not throw exceptions.
        void destroy_retired_presentations(WindowSurfaceRecord &record) noexcept;
        /// Destroys the RHI presentation resources identified by the supplied parameters.
        ///
        /// @param record `record` value used by the operation.
        ///
        /// @note This function does not throw exceptions.
        void destroy_rhi_presentation_resources(WindowSurfaceRecord &record) noexcept;
        /// Prepares scene GPU data for a later operation.
        ///
        /// @param record `record` value used by the operation.
        /// @param frame_index Zero-based index of the target element or entry.
        /// @param submission `submission` value used by the operation.
        ///
        /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        [[nodiscard]] Core::RendererResult prepare_scene_gpu_data(
            WindowSurfaceRecord &record, u64 frame_index, const FrameSubmission &submission);
        /// Destroys the scene GPU resources identified by the supplied parameters.
        ///
        /// @param resources `resources` value used by the operation.
        ///
        /// @note This function does not throw exceptions.
        void destroy_scene_gpu_resources(vector<SceneFrameGpuResources> &resources) noexcept;


        /// Renders item visible using the current rendering state.
        ///
        /// @param item `item` value used by the operation.
        /// @param frustum `frustum` value used by the operation.
        ///
        /// @return Returns the boolean result of the operation.
        /// @note This function does not throw exceptions.


        /// Records render item using the supplied arguments and current state.
        ///
        /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        template <typename Encoder>
        [[nodiscard]] Core::RendererResult record_render_item(Encoder &pass,
                                                              const RenderItem &item,
                                                              span<const RHI::Format> color_formats,
                                                              RHI::Format depth_format,
                                                              u64 frame_index,
                                                              const glm::mat4 &view_projection,
                                                               bool depth_only,
                                                               RenderItemBindingState &binding_state,
                                                               bool standard_depth_test = false,
                                                               bool shadow_map = false,
                                                               f32 shadow_depth_bias = 0.0f,
                                                               f32 shadow_slope_bias = 0.0f,
                                                               RHI::SampleCount samples = RHI::SampleCount::X1,
                                                               bool with_object_history = false,
                                                               RHI::BindGroupHandle object_history_group = {});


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
        [[nodiscard]] Core::RendererResult record_render_items_culled(RHI::RenderPassEncoder &pass,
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
                                                                       bool shadow_map = false,
                                                                       f32 shadow_depth_bias = 0.0f,
                                                                       f32 shadow_slope_bias = 0.0f,
                                                                       RHI::SampleCount samples = RHI::SampleCount::X1,
                                                                       bool with_object_history = false,
                                                                       RHI::BindGroupHandle object_history_group = {},
                                                                       // Vulkan secondary command buffers inherit no dynamic state: bundle
                                                                       // chunk encoders need the pass's viewport/scissor set explicitly.
                                                                       optional<RHI::Viewport> bundle_viewport = std::nullopt,
                                                                       optional<RHI::Rect2D> bundle_scissor = std::nullopt,
                                                                       f32 camera_lens = 0.0f);


        /// Records shadow view chunk using the supplied arguments and current state.
        ///
        /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        template <typename Encoder>
        [[nodiscard]] Core::RendererResult record_shadow_view_chunk(Encoder &encoder,
                                                                     span<const ShadowRenderView> views,
                                                                     span<const RenderItem> draws,
                                                                     RHI::Format depth_format,
                                                                     u64 frame_index,
                                                                     f32 shadow_depth_bias,
                                                                     f32 shadow_slope_bias);


        /// Performs the detect instanced batches operation for `Renderer` using the supplied arguments.
        ///
        /// @param sorted_draws `sorted_draws` value used by the operation.
        ///
        /// @return Returns the value produced by the operation.
        /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
        [[nodiscard]] vector<InstancedBatch> detect_instanced_batches(span<const RenderItem> sorted_draws) const;

        /// Finds or creates the instance cull resources required by the operation.
        ///
        /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        [[nodiscard]] Core::RendererResult ensure_instance_cull_resources();
        /// Destroys the instance cull resources identified by the supplied parameters.
        ///
        /// @note This function does not throw exceptions.
        void destroy_instance_cull_resources() noexcept;


        /// Prepares instance cull GPU data for a later operation.
        ///
        /// @param batches `batches` value used by the operation.
        /// @param resources `resources` value used by the operation.
        ///
        /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        [[nodiscard]] Core::RendererResult prepare_instance_cull_gpu_data(span<const InstancedBatch> batches,
                                                                          SceneFrameGpuResources &resources);
        /// Resolves the instanced pipeline associated with the supplied key, handle, or resource.
        ///
        /// @param material_template `material_template` value used by the operation.
        /// @param color_formats Format used for the resource, render target, or conversion.
        /// @param depth_format Format used for the resource, render target, or conversion.
        /// @param cull_mode Face-culling mode used for the pipeline variant.
    /// @param front_face Authored front-face winding used for the pipeline variant.
    /// @param samples `samples` value used by the operation.
        ///
        /// @return Returns the value alternative on success; the error alternative describes why the operation failed.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        [[nodiscard]] Core::RendererExpected<RHI::RenderPipelineHandle> instanced_pipeline_for(
            MaterialTemplateResource &material_template, span<const RHI::Format> color_formats,
            RHI::Format depth_format, RHI::CullMode cull_mode = RHI::CullMode::Back,
            RHI::FrontFace front_face = RHI::FrontFace::CounterClockwise,
            RHI::SampleCount samples = RHI::SampleCount::X1);


        /// Finds or creates the object history resources required by the operation.
        ///
        /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        [[nodiscard]] Core::RendererResult ensure_object_history_resources();
        /// Destroys the object history resources identified by the supplied parameters.
        ///
        /// @note This function does not throw exceptions.
        void destroy_object_history_resources() noexcept;
        /// Resolves the history pipeline associated with the supplied key, handle, or resource.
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
        [[nodiscard]] Core::RendererExpected<RHI::RenderPipelineHandle> history_pipeline_for(
            MaterialTemplateResource &material_template, span<const RHI::Format> color_formats,
            RHI::Format depth_format, bool standard_depth_test = false,
            RHI::CullMode cull_mode = RHI::CullMode::Back,
            RHI::FrontFace front_face = RHI::FrontFace::CounterClockwise,
            RHI::SampleCount samples = RHI::SampleCount::X1);


        /// Finds or creates the object history bind group required by the operation.
        ///
        /// @param resources `resources` value used by the operation.
        /// @param transient_bind_groups `transient_bind_groups` value used by the operation.
        ///
        /// @return Returns the value alternative on success; the error alternative describes why the operation failed.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        [[nodiscard]] Core::RendererExpected<RHI::BindGroupHandle> ensure_object_history_bind_group(
            SceneFrameGpuResources &resources, vector<RHI::BindGroupHandle> &transient_bind_groups);


        /// Records instance cull using the supplied arguments and current state.
        ///
        /// @param pass Render-pass encoder that receives the draw commands.
        /// @param batches `batches` value used by the operation.
        /// @param view_projection `view_projection` value used by the operation.
        /// @param camera_world_position World used or affected by the operation.
        /// @param hiz `hiz` value used by the operation.
        /// @param resources `resources` value used by the operation.
        /// @param transient_bind_groups `transient_bind_groups` value used by the operation.
        ///
        /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        [[nodiscard]] Core::RendererResult record_instance_cull(RHI::ComputePassEncoder &pass,
                                                                span<const InstancedBatch> batches,
                                                                const glm::mat4 &view_projection,
                                                                const glm::vec3 &camera_world_position,
                                                                const HiZCullInput &hiz,
                                                                SceneFrameGpuResources &resources,
                                                                vector<RHI::BindGroupHandle> &transient_bind_groups);


        /// Finds or creates the hiz build resources required by the operation.
        ///
        /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        [[nodiscard]] Core::RendererResult ensure_hiz_build_resources();
        /// Destroys the hiz build resources identified by the supplied parameters.
        ///
        /// @note This function does not throw exceptions.
        void destroy_hiz_build_resources() noexcept;
        [[nodiscard]] Core::RendererResult create_hiz_minmax_pipeline(RHI::RhiDevice &device, const RendererShaderTarget &shader_target, HiZBuildResources &resources,
                                                                      const RHI::ColorTargetState &target);
        static void destroy_hiz_minmax_resources(RHI::RhiDevice &device, HiZBuildResources &resources) noexcept;
        /// Destroys the hiz pyramid identified by the supplied parameters.
        ///
        /// @param pyramid `pyramid` value used by the operation.
        ///
        /// @note This function does not throw exceptions.
        void destroy_hiz_pyramid(HiZPyramidTargets &pyramid) noexcept;


        /// Finds or creates the hiz pyramid required by the operation.
        ///
        /// @param pyramid `pyramid` value used by the operation.
        /// @param depth_extent `depth_extent` value used by the operation.
        ///
        /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        [[nodiscard]] Core::RendererResult ensure_hiz_pyramid(HiZPyramidTargets &pyramid, Core::Extent2D depth_extent);


        /// Records hiz build using the supplied arguments and current state.
        ///
        /// @param graph `graph` value used by the operation.
        /// @param depth_texture Texture used or affected by the operation.
        /// @param depth_view `depth_view` value used by the operation.
        /// @param depth_extent `depth_extent` value used by the operation.
        /// @param pyramid_texture Texture used or affected by the operation.
        /// @param pyramid `pyramid` value used by the operation.
        /// @param transient_bind_groups `transient_bind_groups` value used by the operation.
        ///
        /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        [[nodiscard]] Core::RendererResult record_hiz_build(RenderGraph &graph, RenderGraphTextureHandle depth_texture,
                                                             RHI::TextureViewHandle depth_view, Core::Extent2D depth_extent,
                                                             RenderGraphTextureHandle pyramid_texture, HiZPyramidTargets &pyramid,
                                                             vector<RHI::BindGroupHandle> &transient_bind_groups);


        /// Records instanced batches using the supplied arguments and current state.
        ///
        /// @param pass Render-pass encoder that receives the draw commands.
        /// @param batches `batches` value used by the operation.
        /// @param color_formats Format used for the resource, render target, or conversion.
        /// @param depth_format Format used for the resource, render target, or conversion.
        /// @param frame_index Zero-based index of the target element or entry.
        /// @param view_projection `view_projection` value used by the operation.
        /// @param previous_view_projection `previous_view_projection` value used by the operation.
        /// @param resources `resources` value used by the operation.
        /// @param transient_bind_groups `transient_bind_groups` value used by the operation.
        /// @param samples `samples` value used by the operation.
        ///
        /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        [[nodiscard]] Core::RendererResult record_instanced_batches(RHI::RenderPassEncoder &pass,
                                                                    span<const InstancedBatch> batches,
                                                                    span<const RHI::Format> color_formats,
                                                                    RHI::Format depth_format,
                                                                    u64 frame_index,
                                                                    const glm::mat4 &view_projection,
                                                                    const glm::mat4 &previous_view_projection,
                                                                    SceneFrameGpuResources &resources,
                                                                    vector<RHI::BindGroupHandle> &transient_bind_groups,
                                                                    RHI::SampleCount samples = RHI::SampleCount::X1);

        /// Attempts to upload mesh without requiring normal failure to be exceptional.
        ///
        /// @param mesh `mesh` value used by the operation.
        ///
        /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        [[nodiscard]] Core::RendererResult try_upload_mesh(MeshResource &mesh);
        /// Packs the live meshes together again: used when the arenas have plenty of free space but none of it in one piece large
        /// enough, instead of growing them. Waits for the GPU to be idle.
        void compact_geometry_arenas();



        /// Creates a owned texture GPU from the supplied parameters.
        ///
        /// @param resource `resource` value used by the operation.
        /// @param concurrent_queue_classes Queue used or affected by the operation.
        ///
        /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        [[nodiscard]] Core::RendererResult create_owned_texture_gpu(TextureResource &resource,
                                                                     span<const RHI::QueueClass> concurrent_queue_classes = {});


        /// Queues a texture's GPU objects for destruction once the frames that may still sample them have finished.
        void retire_texture_gpu(RHI::TextureHandle texture, RHI::TextureViewHandle view, RHI::SamplerHandle sampler) noexcept;
        /// Hands everything queued by `retire_texture_gpu` to a frame slot that is about to be submitted.
        void move_retired_texture_gpu_to_slot(FrameInFlight &slot);
        /// Destroys everything queued by `retire_texture_gpu` immediately. Only for when the GPU is known idle (waiting
        /// idle, device teardown).
        void destroy_retired_texture_gpu_now() noexcept;


        /// Uploads texture rgba using the supplied arguments and current state.
        ///
        /// @param resource `resource` value used by the operation.
        /// @param width Width of the target extent.
        /// @param height Height of the target extent.
        /// @param format Format used for the resource, render target, or conversion.
        /// @param data Data consumed or referenced by the operation.
        ///
        /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        /// With `fresh` (the texture was just created and nothing has used it) the data goes through `RhiDevice::write_texture`: staged and copied on the
        /// transfer queue without the calling thread waiting, where the device and the texture allow it. Otherwise (or when they do not) it is copied
        /// in order on the graphics queue and waited for.
        [[nodiscard]] Core::RendererResult upload_texture_rgba(TextureResource &resource, u32 width, u32 height,
                                                               RHI::Format format, span<const std::byte> data, bool fresh = false);


        /// Finds or creates the default white texture required by the operation.
        ///
        /// @return Returns the value alternative on success; the error alternative describes why the operation failed.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        [[nodiscard]] Core::RendererExpected<TextureHandle> ensure_default_white_texture();


        /// Finds or creates the default flat-normal texture used for unbound normal-map slots.
        ///
        /// White is the right neutral value for a color or mask slot, but not for a normal map: it
        /// unpacks to a direction lying in the tangent plane, perpendicular to the real surface
        /// normal, which shades every unlit-looking surface wrong rather than leaving it unaffected.
        /// This encodes the identity perturbation instead.
        ///
        /// @return Returns the value alternative on success; the error alternative describes why the operation failed.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        [[nodiscard]] Core::RendererExpected<TextureHandle> ensure_default_flat_normal_texture();
        /// Finds or creates a 1x1 (0, 0, 0, 0) texture: the neutral input for an optional effect whose alpha is a
        /// confidence (screen-space reflections), so a pass that binds it unconditionally reads "nothing here".
        [[nodiscard]] Core::RendererExpected<TextureHandle> ensure_default_transparent_black_texture();
        /// Imports one of the 1x1 default textures into `graph` as a sampled texture.
        [[nodiscard]] Core::RendererExpected<RenderGraphTextureHandle> import_default_texture(RenderGraph &graph, TextureHandle handle,
                                                                                            const char *label);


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
        [[nodiscard]] Core::RendererExpected<RHI::RenderPipelineHandle> material_pipeline_for(
            MaterialTemplateResource &material_template, span<const RHI::Format> color_formats, RHI::Format depth_format,
            bool standard_depth_test = false, RHI::CullMode cull_mode = RHI::CullMode::Back,
            RHI::FrontFace front_face = RHI::FrontFace::CounterClockwise,
            RHI::SampleCount samples = RHI::SampleCount::X1);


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
        [[nodiscard]] Core::RendererExpected<RHI::RenderPipelineHandle> depth_only_pipeline_for(
            MaterialTemplateResource &material_template, RHI::Format depth_format,
            bool shadow_map = false, f32 depth_bias = 0.0f, f32 slope_bias = 0.0f,
            RHI::CullMode cull_mode = RHI::CullMode::Back,
            RHI::FrontFace front_face = RHI::FrontFace::CounterClockwise,
            RHI::SampleCount samples = RHI::SampleCount::X1);


        /// Prepares material frame for a later operation.
        ///
        /// @param instance Instance used or affected by the operation.
        /// @param frame_slot Binding or storage slot addressed by the operation.
        ///
        /// @return Returns the value alternative on success; the error alternative describes why the operation failed.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        [[nodiscard]] Core::RendererExpected<span<const RHI::BindGroupHandle>> prepare_material_frame(
            MaterialInstanceResource &instance, u32 frame_slot);


        /// Builds material template GPU.
        ///
        /// @param resource `resource` value used by the operation.
        /// @param shader Shader used or affected by the operation.
        ///
        /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        [[nodiscard]] Core::RendererResult build_material_template_gpu(MaterialTemplateResource &resource,
                                                                       const Core::Slang::Shader &shader);


        /// Initializes material instance state for use.
        ///
        /// @param instance Instance used or affected by the operation.
        /// @param tmpl `tmpl` value used by the operation.
        ///
        /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        [[nodiscard]] Core::RendererResult initialize_material_instance_state(MaterialInstanceResource &instance,
                                                                              MaterialTemplateResource &tmpl);
        /// Destroys the material template GPU identified by the supplied parameters.
        ///
        /// @param resource `resource` value used by the operation.
        ///
        /// @note This function does not throw exceptions.
        void destroy_material_template_gpu(MaterialTemplateResource &resource) noexcept;
        /// Destroys the material instance GPU identified by the supplied parameters.
        ///
        /// @param resource `resource` value used by the operation.
        ///
        /// @note This function does not throw exceptions.
        void destroy_material_instance_gpu(MaterialInstanceResource &resource) noexcept;


        /// Finds or creates the shadow lighting resources required by the operation.
        ///
        /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        [[nodiscard]] Core::RendererResult ensure_shadow_lighting_resources();
        /// Resolves the shadow lighting pipeline associated with the supplied key, handle, or resource.
        ///
        /// @param color_format Format used for the resource, render target, or conversion.
        ///
        /// @return Returns the value alternative on success; the error alternative describes why the operation failed.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        [[nodiscard]] Core::RendererExpected<RHI::RenderPipelineHandle> shadow_lighting_pipeline_for(
            RHI::Format color_format);
        /// Records shadow lighting using the supplied arguments and current state.
        ///
        /// @param pass Render-pass encoder that receives the draw commands.
        /// @param albedo_view `albedo_view` value used by the operation.
        /// @param normal_view `normal_view` value used by the operation.
        /// @param material_view `material_view` value used by the operation.
        /// @param emissive_view `emissive_view` value used by the operation.
        /// @param depth_view `depth_view` value used by the operation.
        /// @param spectral_effect_view `spectral_effect_view` value used by the operation.
        /// @param shadow_atlas_view `shadow_atlas_view` value used by the operation.
        /// @param lighting_buffer Buffer used or affected by the operation.
        /// @param transmittance_lut_view `transmittance_lut_view` value used by the operation.
        /// @param multi_scattering_lut_view `multi_scattering_lut_view` value used by the operation.
        /// @param sky_view_lut_view `sky_view_lut_view` value used by the operation.
        /// @param atmosphere_buffer Buffer used or affected by the operation.
        /// @param color_format Format used for the resource, render target, or conversion.
        /// @param transient_bind_groups `transient_bind_groups` value used by the operation.
        ///
        /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        [[nodiscard]] Core::RendererResult record_shadow_lighting(
            RHI::RenderPassEncoder &pass,
            RHI::TextureViewHandle albedo_view,
            RHI::TextureViewHandle normal_view,
            RHI::TextureViewHandle material_view,
            RHI::TextureViewHandle emissive_view,
            RHI::TextureViewHandle depth_view,
            RHI::TextureViewHandle spectral_effect_view,
            RHI::TextureViewHandle shadow_atlas_view,
            RHI::TextureViewHandle directional_shadow_atlas_view,
            RHI::BufferHandle lighting_buffer,
            const FrameShadowTargets &cluster_targets,
            RHI::TextureViewHandle transmittance_lut_view,
            RHI::TextureViewHandle multi_scattering_lut_view,
            RHI::TextureViewHandle sky_view_lut_view,
            RHI::TextureViewHandle surfel_irradiance_view,
            RHI::TextureViewHandle gtao_ambient_occlusion_view,
            RHI::TextureViewHandle environment_atlas_view,
            RHI::TextureViewHandle ssr_radiance_view,
            RHI::BufferHandle atmosphere_buffer,
            RHI::Format color_format,
            vector<RHI::BindGroupHandle> &transient_bind_groups);
        /// Destroys the shadow lighting resources identified by the supplied parameters.
        ///
        /// @note This function does not throw exceptions.
        void destroy_shadow_lighting_resources() noexcept;
        /// Destroys the shadow lighting resources locked identified by the supplied parameters.
        ///
        /// @param resources `resources` value used by the operation.
        ///
        /// @note This function does not throw exceptions.
        void destroy_shadow_lighting_resources_locked(ShadowLightingResources &resources) noexcept;


        /// Builds deferred MSAA module.
        ///
        /// @param context Context that supplies state required by the operation.
        /// @param submission `submission` value used by the operation.
        /// @param samples `samples` value used by the operation.
        ///
        /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        [[nodiscard]] Core::RendererResult build_deferred_msaa_module(
            RenderGraphModuleBuildContext &context,
            FrameSubmission &submission,
            RHI::SampleCount samples);
        /// Builds custom graph stage.
        ///
        /// @param context Context that supplies state required by the operation.
        /// @param submission `submission` value used by the operation.
        /// @param stage `stage` value used by the operation.
        /// @param logical_textures Texture used or affected by the operation.
        ///
        /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        [[nodiscard]] Core::RendererResult build_custom_graph_stage(
            RenderGraphModuleBuildContext &context,
            FrameSubmission &submission,
            PostProcessStage stage,
            span<RenderGraphTextureHandle> logical_textures);
        /// Builds the display-space effect chain that follows tone mapping.
        ///
        /// Runs every `PostProcessStage::AfterToneMap` raster pass in order, each sampling the previous
        /// result (starting from `source`, the tone-mapped image). Intermediate results use
        /// `presentation_format`; the final pass renders into `final_target`.
        [[nodiscard]] Core::RendererResult build_display_effects_stage(
            RenderGraphModuleBuildContext &context,
            FrameSubmission &submission,
            RenderGraphTextureHandle source,
            RenderGraphTextureHandle final_target,
            RHI::Format presentation_format,
            span<RenderGraphTextureHandle> logical_textures);


        /// Finds or creates the deferred MSAA resources required by the operation.
        ///
        /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        [[nodiscard]] Core::RendererResult ensure_deferred_msaa_resources();
        /// Resolves the deferred MSAA pipeline associated with the supplied key, handle, or resource.
        ///
        /// @param color_format Format used for the resource, render target, or conversion.
        ///
        /// @return Returns the value alternative on success; the error alternative describes why the operation failed.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        [[nodiscard]] Core::RendererExpected<RHI::RenderPipelineHandle> deferred_msaa_pipeline_for(
            RHI::Format color_format);
        /// Records deferred MSAA reconstruction using the supplied arguments and current state.
        ///
        /// @param pass Render-pass encoder that receives the draw commands.
        /// @param color_view `color_view` value used by the operation.
        /// @param depth_view `depth_view` value used by the operation.
        /// @param geometry_depth_view `geometry_depth_view` value used by the operation.
        /// @param color_format Format used for the resource, render target, or conversion.
        /// @param extent `extent` value used by the operation.
        /// @param samples `samples` value used by the operation.
        /// @param near_plane `near_plane` value used by the operation.
        /// @param far_plane `far_plane` value used by the operation.
        /// @param transient_bind_groups `transient_bind_groups` value used by the operation.
        ///
        /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        [[nodiscard]] Core::RendererResult record_deferred_msaa_reconstruction(
            RHI::RenderPassEncoder &pass,
            RHI::TextureViewHandle color_view,
            RHI::TextureViewHandle depth_view,
            RHI::TextureViewHandle geometry_depth_view,
            RHI::Format color_format,
            Core::Extent2D extent,
            RHI::SampleCount samples,
            f32 near_plane,
            f32 far_plane,
            bool preserve_alpha,
            vector<RHI::BindGroupHandle> &transient_bind_groups);
        /// Destroys the deferred MSAA resources identified by the supplied parameters.
        ///
        /// @note This function does not throw exceptions.
        void destroy_deferred_msaa_resources() noexcept;
        /// Destroys the deferred MSAA resources locked identified by the supplied parameters.
        ///
        /// @param resources `resources` value used by the operation.
        ///
        /// @note This function does not throw exceptions.
        void destroy_deferred_msaa_resources_locked(DeferredMsaaResources &resources) noexcept;

        /// Finds or creates the custom post process required by the operation.
        ///
        /// @param effect `effect` value used by the operation.
        /// @param color_format Format used for the resource, render target, or conversion.
        ///
        /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        [[nodiscard]] Core::RendererResult ensure_custom_post_process(const CustomPostProcessEffect &effect,
                                                                      RHI::Format color_format);
        /// Records custom post process using the supplied arguments and current state.
        ///
        /// @param pass Render-pass encoder that receives the draw commands.
        /// @param source_view `source_view` value used by the operation.
        /// @param color_format Format used for the resource, render target, or conversion.
        /// @param effect `effect` value used by the operation.
        /// @param transient_bind_groups `transient_bind_groups` value used by the operation.
        ///
        /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        [[nodiscard]] Core::RendererResult record_custom_post_process(RHI::RenderPassEncoder &pass,
                                                                      RHI::TextureViewHandle source_view,
                                                                      RHI::Format color_format,
                                                                      const CustomPostProcessEffect &effect,
                                                                      vector<RHI::BindGroupHandle> &transient_bind_groups,
                                                                      span<const RHI::TextureViewHandle> extra_views = {});
        /// A device buffer holding `bytes`, shared between requests with identical content (`CustomPostProcessEffect::storage_data`).
        [[nodiscard]] Core::RendererExpected<RHI::BufferHandle> acquire_effect_storage_buffer(RHI::RhiDevice &device,
                                                                                              std::span<const std::byte> bytes);
        /// Destroys the custom post process resources identified by the supplied parameters.
        ///
        /// @note This function does not throw exceptions.
        void destroy_custom_post_process_resources() noexcept;

        /// Adds a render-graph pass that resamples the whole of `source` into the whole of
        /// `destination`, at whatever size each already is.
        ///
        /// This is the cross-backend replacement for `RHI::CommandEncoder::blit_texture`: Vulkan is
        /// the only backend with a native scaled/filtered blit, so `RenderGraph`'s own blit pass
        /// (`add_blit_pass`/`PassKind::Blit`) refuses to run on D3D12 or WebGPU. This instead records
        /// an ordinary full-screen-triangle render pass through the same
        /// `ensure_custom_post_process`/`record_custom_post_process` machinery every other portable
        /// shader-driven effect in this file already uses, so it costs no backend-specific code at
        /// all and works everywhere `create_render_pipeline` does.
        ///
        /// @param graph Render graph to add the pass to.
        /// @param source Texture read across its full extent.
        /// @param destination Texture written across its full extent; entirely overwritten, so its
        ///        prior contents do not need to be preserved.
        /// @param destination_format Format `destination` was created with.
        /// @param out_transient_bind_groups Bind groups this call creates are appended here, per the
        ///        same convention `add_ui_glow_bloom_passes` documents: the caller destroys them once
        ///        the frame's GPU work has completed.
        /// @param label Debug label for the added pass.
        ///
        /// @note Always resampled with linear filtering -- this goes through the same
        ///       `ensure_custom_post_process` cache every other portable shader-driven effect in this
        ///       file shares, which creates one Linear/Linear sampler for all of them. Nearest
        ///       filtering would need its own sampler and its own cache key, which nothing has asked
        ///       for yet; add it if a caller genuinely needs a point-sampled copy.
        ///
        /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        [[nodiscard]] Core::RendererResult add_texture_blit_pass(
            RenderGraph &graph, RenderGraphTextureHandle source, RenderGraphTextureHandle destination,
            RHI::Format destination_format, vector<RHI::BindGroupHandle> &out_transient_bind_groups,
            const ustr &label = "portable texture blit"_ustr);







        /// Finds or creates the ReSTIR GI resources required by the operation, (re)allocating the
        /// persistent reservoir buffers and history texture whenever the render extent changes (this is
        /// screen-space state, unlike surfel GI's scene-dependent grow-only capacity pool).
        ///
        /// @param render_extent Current render-target extent in pixels.
        ///
        /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        [[nodiscard]] Core::RendererResult ensure_restir_gi_resources(glm::uvec2 render_extent, u32 grid_scale);
        /// Destroys the ReSTIR GI resources identified by the supplied parameters.
        ///
        /// @note This function does not throw exceptions.
        void destroy_restir_gi_resources() noexcept;

        /// Records the ReSTIR GI initial-candidate-sample pass (one ray-traced diffuse bounce per pixel).
        ///
        /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        [[nodiscard]] Core::RendererResult record_restir_gi_initial_sample(
            RHI::ComputePassEncoder &pass,
            FrameInFlight &slot,
            RHI::TextureViewHandle gbuffer_normal_view,
            RHI::TextureViewHandle gbuffer_depth_view,
            RHI::TextureViewHandle gbuffer_albedo_view,
            RHI::TextureViewHandle gbuffer_material_view,
            RHI::TextureViewHandle gbuffer_emissive_view,
            RHI::TextureViewHandle gbuffer_motion_view,
            RHI::TextureViewHandle transmittance_lut_view,
            RHI::TextureViewHandle sky_view_lut_view,
            RHI::BufferHandle atmosphere_constants,
            RHI::BufferHandle constants_buffer,
            const RenderGraphSettings &settings,
            glm::uvec2 render_extent,
            vector<RHI::BindGroupHandle> &transient_bind_groups);

        /// Records the ReSTIR GI temporal reuse pass.
        ///
        /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        [[nodiscard]] Core::RendererResult record_restir_gi_temporal_reuse(
            RHI::ComputePassEncoder &pass,
            RHI::TextureViewHandle gbuffer_motion_view,
            RHI::BufferHandle constants_buffer,
            const RenderGraphSettings &settings,
            vector<RHI::BindGroupHandle> &transient_bind_groups);

        /// Records the ReSTIR GI spatial reuse pass.
        ///
        /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        [[nodiscard]] Core::RendererResult record_restir_gi_spatial_reuse(
            RHI::ComputePassEncoder &pass,
            RHI::TextureViewHandle gbuffer_normal_view,
            RHI::TextureViewHandle gbuffer_depth_view,
            RHI::BufferHandle constants_buffer,
            const RenderGraphSettings &settings,
            vector<RHI::BindGroupHandle> &transient_bind_groups);

        /// Records the ReSTIR GI shade-resolve pass, writing the final screen-space irradiance texture.
        ///
        /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        [[nodiscard]] Core::RendererResult record_restir_gi_shade_resolve(
            RHI::ComputePassEncoder &pass,
            RHI::TextureViewHandle gbuffer_normal_view,
            RHI::TextureViewHandle gbuffer_depth_view,
            RHI::TextureViewHandle output_view,
            RHI::BufferHandle constants_buffer,
            const RenderGraphSettings &settings,
            glm::uvec2 render_extent,
            vector<RHI::BindGroupHandle> &transient_bind_groups);

        /// Fixed input contract every ReSTIR GI denoiser backend consumes — the seam new backends
        /// (DLSS Ray Reconstruction, FSR Redstone) plug into alongside `Svgf` without requiring any
        /// change to `build_restir_gi_module`.
        struct RestirGiDenoiserInputs {
            RenderGraphTextureHandle raw_irradiance;
            RenderGraphTextureHandle gbuffer_normal;
            RenderGraphTextureHandle gbuffer_depth;
            RenderGraphTextureHandle gbuffer_motion;
        };

        /// Dispatches to the denoiser backend selected by `RestirGiSettings::denoiser`. `None` returns
        /// `inputs.raw_irradiance` unchanged; `DlssRayReconstruction`/`FsrRedstone` are not implemented
        /// yet and fall back to `Svgf` with a one-time warning.
        ///
        /// @return Returns the value alternative on success; the error alternative describes why the operation failed.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        [[nodiscard]] Core::RendererExpected<RenderGraphTextureHandle> build_restir_gi_denoiser_module(
            RenderGraphModuleBuildContext &context,
            FrameSubmission &submission,
            FrameInFlight &slot,
            const RestirGiDenoiserInputs &inputs);

        /// Finds or creates the SVGF resources required by the operation, (re)allocating the persistent
        /// history textures whenever the render extent changes.
        ///
        /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        [[nodiscard]] Core::RendererResult ensure_svgf_resources(glm::uvec2 render_extent);
        /// Destroys the SVGF resources identified by the supplied parameters.
        ///
        /// @note This function does not throw exceptions.
        void destroy_svgf_resources() noexcept;

        /// Records the SVGF temporal-accumulate pass.
        ///
        /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        [[nodiscard]] Core::RendererResult record_svgf_temporal_accumulate(
            RHI::ComputePassEncoder &pass,
            RHI::TextureViewHandle raw_irradiance_view,
            RHI::TextureViewHandle gbuffer_normal_view,
            RHI::TextureViewHandle gbuffer_depth_view,
            RHI::TextureViewHandle gbuffer_motion_view,
            RHI::TextureViewHandle accumulated_out_view,
            RHI::BufferHandle constants_buffer,
            glm::uvec2 render_extent,
            vector<RHI::BindGroupHandle> &transient_bind_groups);

        /// Records one SVGF a-trous wavelet filter iteration.
        ///
        /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        [[nodiscard]] Core::RendererResult record_svgf_atrous(
            RHI::ComputePassEncoder &pass,
            RHI::TextureViewHandle gbuffer_normal_view,
            RHI::TextureViewHandle gbuffer_depth_view,
            RHI::TextureViewHandle color_variance_in_view,
            RHI::TextureViewHandle color_variance_out_view,
            RHI::BufferHandle constants_buffer,
            u32 step_size,
            bool write_history,
            glm::uvec2 render_extent,
            vector<RHI::BindGroupHandle> &transient_bind_groups);

        /// Builds the SVGF denoiser render-graph module: one temporal-accumulate pass followed by
        /// `RestirGiSettings::svgf_atrous_iterations` a-trous passes, returning the final iteration's
        /// filtered irradiance texture.
        ///
        /// @return Returns the value alternative on success; the error alternative describes why the operation failed.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        [[nodiscard]] Core::RendererExpected<RenderGraphTextureHandle> build_svgf_denoiser_module(
            RenderGraphModuleBuildContext &context,
            FrameSubmission &submission,
            FrameInFlight &slot,
            const RestirGiDenoiserInputs &inputs);

        /// Records the end-of-frame copy of this frame's final scene color into ReSTIR GI's history
        /// texture, consumed next frame by `record_restir_gi_initial_sample`'s multi-bounce feedback.
        ///
        /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        [[nodiscard]] Core::RendererResult record_restir_gi_history_copy(
            RHI::ComputePassEncoder &pass,
            RHI::TextureViewHandle scene_color_view,
            vector<RHI::BindGroupHandle> &transient_bind_groups);

        /// Builds the ReSTIR GI render-graph module, returning the resolved screen-space irradiance texture (a
        /// 1x1 white dummy import when ReSTIR GI is disabled, keeping downstream binding layout fixed).
        ///
        /// @return Returns the value alternative on success; the error alternative describes why the operation failed.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        [[nodiscard]] Core::RendererExpected<RenderGraphTextureHandle> build_restir_gi_module(
            RenderGraphModuleBuildContext &context,
            FrameSubmission &submission,
            FrameInFlight &slot,
            RenderGraphTextureHandle gbuffer_normal,
            RenderGraphTextureHandle gbuffer_albedo,
            RenderGraphTextureHandle gbuffer_material,
            RenderGraphTextureHandle gbuffer_emissive,
            RenderGraphTextureHandle gbuffer_motion,
            RenderGraphTextureHandle depth_texture,
            RenderGraphTextureHandle transmittance_lut,
            RenderGraphTextureHandle sky_view_lut);


        /// Depth mip levels in `GtaoDepthPyramid`, matching `SFT_GTAO_DEPTH_MIP_LEVELS` in
        /// Shaders/gtao_common.slang. The prefilter shader writes all five in one dispatch, so the
        /// two definitions must stay in lockstep.
        static constexpr u32 kGtaoDepthMipLevels = 5;


        /// Smallest render extent GTAO will run at. Below this the depth pyramid cannot supply
        /// `kGtaoDepthMipLevels` levels and the effect is skipped outright.
        static constexpr u32 kGtaoMinimumRenderExtent = 16;

        /// Finds or creates the XeGTAO compute pipelines (prefilter/main/denoise) and their shared
        /// point-clamp sampler.
        ///
        /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        [[nodiscard]] Core::RendererResult ensure_gtao_resources();
        /// Destroys the GTAO pipelines identified by the supplied parameters.
        ///
        /// @note This function does not throw exceptions.
        void destroy_gtao_resources() noexcept;

        /// Finds or creates the per-window GTAO linear-depth pyramid for `render_extent`,
        /// reallocating it when the render extent changes.
        ///
        /// @param pyramid Per-window pyramid to size.
        /// @param render_extent Full-resolution render extent the AO runs at.
        ///
        /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        [[nodiscard]] Core::RendererResult ensure_gtao_depth_pyramid(GtaoDepthPyramid &pyramid,
                                                                     Core::Extent2D render_extent);
        /// Destroys the GTAO depth pyramid identified by the supplied parameters.
        ///
        /// @param pyramid `pyramid` value used by the operation.
        ///
        /// @note This function does not throw exceptions.
        void destroy_gtao_depth_pyramid(GtaoDepthPyramid &pyramid) noexcept;

        /// Records the GTAO depth prefilter pass: hardware depth to linear view depth plus the
        /// five-level depth-aware mip chain.
        ///
        /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        [[nodiscard]] Core::RendererResult record_gtao_prefilter_depth(
            RHI::ComputePassEncoder &pass,
            RHI::TextureViewHandle scene_depth_view,
            const GtaoDepthPyramid &pyramid,
            RHI::BufferHandle constants_buffer,
            Core::Extent2D render_extent,
            vector<RHI::BindGroupHandle> &transient_bind_groups);

        /// Records the GTAO horizon-search pass, writing the raw AO term and the depth-edge
        /// information the denoiser consumes.
        ///
        /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        [[nodiscard]] Core::RendererResult record_gtao_main(
            RHI::ComputePassEncoder &pass,
            const GtaoDepthPyramid &pyramid,
            RHI::TextureViewHandle gbuffer_normal_view,
            RHI::TextureViewHandle raw_ao_view,
            RHI::TextureViewHandle edges_view,
            RHI::BufferHandle constants_buffer,
            Core::Extent2D render_extent,
            vector<RHI::BindGroupHandle> &transient_bind_groups);

        /// Records the 5x5 edge-aware GTAO spatial denoise pass.
        ///
        /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        [[nodiscard]] Core::RendererResult record_gtao_denoise(
            RHI::ComputePassEncoder &pass,
            RHI::TextureViewHandle raw_ao_view,
            RHI::TextureViewHandle edges_view,
            RHI::TextureViewHandle gbuffer_normal_view,
            RHI::TextureViewHandle output_view,
            RHI::BufferHandle constants_buffer,
            Core::Extent2D render_extent,
            vector<RHI::BindGroupHandle> &transient_bind_groups);

        /// Builds the GTAO render-graph module, returning the screen-space ambient-occlusion texture
        /// the deferred lighting pass modulates indirect diffuse with. When AO is disabled (or the
        /// view cannot support it) this imports a 1x1 white dummy so the lighting bind group's
        /// layout is identical either way.
        ///
        /// @return Returns the value alternative on success; the error alternative describes why the operation failed.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        [[nodiscard]] Core::RendererExpected<RenderGraphTextureHandle> build_gtao_module(
            RenderGraphModuleBuildContext &context,
            FrameSubmission &submission,
            FrameInFlight &slot,
            RenderGraphTextureHandle gbuffer_normal,
            RenderGraphTextureHandle depth_texture);

        /// Finds or creates the spectral path tracing resources required by the operation.
        ///
        /// @param mode Mode controlling how the operation is performed.
        ///
        /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        [[nodiscard]] Core::RendererResult ensure_spectral_path_tracing_resources(
            SpectralRenderMode mode, bool restir_gi_enabled = false);
        /// Finds or creates the spectral mesh acceleration structures required by the operation.
        ///
        /// @param draws Draw descriptions processed in submission order.
        ///
        /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        [[nodiscard]] Core::RendererResult ensure_spectral_mesh_acceleration_structures(
            span<const RenderItem> draws);
        /// Prepares spectral scene acceleration structure for a later operation.
        ///
        /// @param encoder `encoder` value used by the operation.
        /// @param slot Binding or storage slot addressed by the operation.
        /// @param submission `submission` value used by the operation.
        ///
        /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        [[nodiscard]] Core::RendererResult prepare_spectral_scene_acceleration_structure(
            RHI::CommandEncoder &encoder, FrameInFlight &slot, const FrameSubmission &submission);
        /// Finds or creates the spectral accumulation target required by the operation.
        ///
        /// @param record `record` value used by the operation.
        /// @param extent `extent` value used by the operation.
        ///
        /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        [[nodiscard]] Core::RendererResult ensure_spectral_accumulation_target(
            WindowSurfaceRecord &record, Core::Extent2D extent);
        /// Destroys the spectral accumulation target identified by the supplied parameters.
        ///
        /// @param record `record` value used by the operation.
        ///
        /// @note This function does not throw exceptions.
        void destroy_spectral_accumulation_target(WindowSurfaceRecord &record) noexcept;
        /// Finds or creates the frame spectral photon targets required by the operation.
        ///
        /// @param slot Binding or storage slot addressed by the operation.
        /// @param photon_capacity `photon_capacity` value used by the operation.
        ///
        /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        [[nodiscard]] Core::RendererResult ensure_frame_spectral_photon_targets(
            FrameInFlight &slot, u32 photon_capacity);
        /// Destroys the frame spectral photon targets identified by the supplied parameters.
        ///
        /// @param slot Binding or storage slot addressed by the operation.
        ///
        /// @note This function does not throw exceptions.
        void destroy_frame_spectral_photon_targets(FrameInFlight &slot) noexcept;
        /// Prepares spectral photon mapping for a later operation.
        ///
        /// @param encoder `encoder` value used by the operation.
        /// @param slot Binding or storage slot addressed by the operation.
        /// @param submission `submission` value used by the operation.
        /// @param emission_needed `emission_needed` value used by the operation.
        /// @param photon_signature `photon_signature` value used by the operation.
        ///
        /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        [[nodiscard]] Core::RendererResult prepare_spectral_photon_mapping(
            RHI::CommandEncoder &encoder, FrameInFlight &slot, const FrameSubmission &submission,
            bool emission_needed, u64 photon_signature);
        /// Records spectral photon pass using the supplied arguments and current state.
        ///
        /// @param pass Render-pass encoder that receives the draw commands.
        /// @param slot Binding or storage slot addressed by the operation.
        /// @param submission `submission` value used by the operation.
        /// @param pipeline_index Zero-based index of the target element or entry.
        /// @param label `label` value used by the operation.
        ///
        /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        [[nodiscard]] Core::RendererResult record_spectral_photon_pass(
            RHI::ComputePassEncoder &pass, FrameInFlight &slot, const FrameSubmission &submission,
            usize pipeline_index, const char *label);
        /// Records spectral photon emission using the supplied arguments and current state.
        ///
        /// @param pass Render-pass encoder that receives the draw commands.
        /// @param slot Binding or storage slot addressed by the operation.
        /// @param submission `submission` value used by the operation.
        ///
        /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        [[nodiscard]] Core::RendererResult record_spectral_photon_emission(
            RHI::ComputePassEncoder &pass, FrameInFlight &slot, const FrameSubmission &submission);
        /// Records spectral photon hash using the supplied arguments and current state.
        ///
        /// @param pass Render-pass encoder that receives the draw commands.
        /// @param slot Binding or storage slot addressed by the operation.
        /// @param submission `submission` value used by the operation.
        ///
        /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        [[nodiscard]] Core::RendererResult record_spectral_photon_hash(
            RHI::ComputePassEncoder &pass, FrameInFlight &slot, const FrameSubmission &submission);
        /// Records spectral integrator using the supplied arguments and current state.
        ///
        /// @param pass Render-pass encoder that receives the draw commands.
        /// @param slot Binding or storage slot addressed by the operation.
        /// @param submission `submission` value used by the operation.
        /// @param extent `extent` value used by the operation.
        /// @param views `views` value used by the operation.
        /// @param accumulation_reset `accumulation_reset` value used by the operation.
        ///
        /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        [[nodiscard]] Core::RendererResult record_spectral_integrator(
            RHI::ComputePassEncoder &pass, FrameInFlight &slot, const FrameSubmission &submission,
            Core::Extent2D extent, const SpectralIntegratorViews &views, bool accumulation_reset);
        /// Records spectral depth commit using the supplied arguments and current state.
        ///
        /// @param pass Render-pass encoder that receives the draw commands.
        /// @param slot Binding or storage slot addressed by the operation.
        /// @param primary_depth_view `primary_depth_view` value used by the operation.
        /// @param extent `extent` value used by the operation.
        ///
        /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        [[nodiscard]] Core::RendererResult record_spectral_depth_commit(
            RHI::RenderPassEncoder &pass, FrameInFlight &slot, RHI::TextureViewHandle primary_depth_view,
            Core::Extent2D extent);
        /// Destroys the spectral path tracing resources identified by the supplied parameters.
        ///
        /// @note This function does not throw exceptions.
        void destroy_spectral_path_tracing_resources() noexcept;
        /// Destroys the spectral path tracing resources locked identified by the supplied parameters.
        ///
        /// @param resources `resources` value used by the operation.
        ///
        /// @note This function does not throw exceptions.
        void destroy_spectral_path_tracing_resources_locked(SpectralPathTracingResources &resources) noexcept;

        /// Finds or creates the custom compute effect required by the operation.
        ///
        /// @param effect `effect` value used by the operation.
        ///
        /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        [[nodiscard]] Core::RendererResult ensure_custom_compute_effect(const CustomComputeEffect &effect);
        /// Records custom compute effect using the supplied arguments and current state.
        ///
        /// @param pass Render-pass encoder that receives the draw commands.
        /// @param source_view `source_view` value used by the operation.
        /// @param output_view `output_view` value used by the operation.
        /// @param extent `extent` value used by the operation.
        /// @param effect `effect` value used by the operation.
        /// @param transient_bind_groups `transient_bind_groups` value used by the operation.
        ///
        /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        [[nodiscard]] Core::RendererResult record_custom_compute_effect(
            RHI::ComputePassEncoder &pass,
            RHI::TextureViewHandle source_view,
            RHI::TextureViewHandle output_view,
            Core::Extent2D extent,
            const CustomComputeEffect &effect,
            vector<RHI::BindGroupHandle> &transient_bind_groups);
        /// Destroys the custom compute effect resources identified by the supplied parameters.
        ///
        /// @note This function does not throw exceptions.
        void destroy_custom_compute_effect_resources() noexcept;
        void destroy_compute_kernels() noexcept;
        void destroy_ray_tracing_kernels() noexcept;









        /// Returns the current or globally available recover from device loss value.
        ///
        /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        [[nodiscard]] Core::RendererResult recover_from_device_loss();
        /// Performs the rebuild backend from create info operation for `Renderer` using the supplied arguments.
        ///
        /// @param create_info Description of the resource or operation to perform.
        /// @param reason `reason` value used by the operation.
        ///
        /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        [[nodiscard]] Core::RendererResult rebuild_backend_from_create_info(const Core::RendererCreateInfo &create_info,
                                                                            const char *reason);
        /// One rebuild attempt with no rollback. `allow_uninitialized` lets the rollback path rebuild after a failed
        /// attempt left `initialized_` false.
        [[nodiscard]] Core::RendererResult rebuild_backend_attempt(const Core::RendererCreateInfo &create_info,
                                                                   const char *reason, bool allow_uninitialized);
        /// Returns the current or globally available restore GPU resources after recovery value.
        ///
        /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        [[nodiscard]] Core::RendererResult restore_gpu_resources_after_recovery();
        /// Performs the invalidate GPU resource handles no destroy operation for `Renderer` using the supplied arguments.
        ///
        /// @note This function does not throw exceptions.
        void invalidate_gpu_resource_handles_no_destroy() noexcept;
        /// Performs the graphics error from RHI operation for `Renderer` using the supplied arguments.
        ///
        /// @param error Error value describing the failure.
        /// @param operation `operation` value used by the operation.
        ///
        /// @return Returns the value produced by the operation.
        /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
        [[nodiscard]] static Core::GraphicsBackendError graphics_error_from_rhi(const RHI::RhiError &error,
                                                                               const char *operation);

        unique_ptr<Core::EngineBackend> graphics_backend_;
        Core::RendererCreateInfo recovery_create_info_{};


        mutable Async::Mutex<vector<unique_ptr<WindowSurfaceRecord>>> window_surfaces_;
        mutable Async::Mutex<vector<OffscreenRenderTargetRecord>> offscreen_render_targets_;


        PresentationCoordinator graphics_presentation_coordinator_{"PresentationCoordinator-Graphics"};
        PresentationCoordinator compute_presentation_coordinator_{"PresentationCoordinator-Compute"};
        /// Resolves the presentation coordinator associated with the supplied key, handle, or resource.
        ///
        /// @param present_via_compute `present_via_compute` value used by the operation.
        ///
        /// @return Returns a reference to the requested state; the reference is tied to the lifetime of its owning object.
        /// @note This function does not throw exceptions.
        [[nodiscard]] PresentationCoordinator &presentation_coordinator_for(bool present_via_compute) noexcept;
        Core::RendererCapabilities capabilities_{};


        struct GeometryArena {
            RHI::BufferHandle buffer{};
            RHI::BufferUsage usage = RHI::BufferUsage::None;
            u64 capacity_bytes = 0;
            u64 used_bytes = 0;
        };
        /// Grows geometry arena using the supplied arguments and current state.
        ///
        /// @param arena `arena` value used by the operation.
        /// @param required_bytes `required_bytes` value used by the operation.
        /// @param label `label` value used by the operation.
        ///
        /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        [[nodiscard]] Core::RendererResult grow_geometry_arena(GeometryArena &arena, u64 required_bytes,
                                                               const char *label);
        /// Takes `bytes` of the vertex (`index == false`) or index arena for a mesh: a freed range when one fits, else the end of the
        /// arena (growing it if need be). Returns the byte offset.
        [[nodiscard]] Core::RendererExpected<u64> allocate_geometry(bool index, u64 bytes, const char *label);
        /// True when taking `bytes` would grow the arena although a quarter of it or more is free space (in pieces too small): packing
        /// the live meshes together is then cheaper than growing.
        [[nodiscard]] bool geometry_fragmented(bool index, u64 bytes);
        /// Queues a destroyed mesh's arena ranges to be freed once the frames that may still read them have finished.
        void retire_mesh_geometry(const MeshResource &mesh);
        /// Moves the ranges retired since the last submit onto the frame slot being submitted.
        void move_retired_geometry_to_slot(FrameInFlight &slot);
        /// Frees ranges whose frames have finished.
        void release_geometry_ranges(const vector<GeometryRange> &ranges);
        /// Frees everything retired so far; the GPU must be idle.
        void release_retired_geometry_now();
        /// Frees a range at once: it was never used by a frame (an upload that failed part way).
        void retire_range_now(bool index, u64 offset, u64 bytes);
        void reset_geometry_allocator() noexcept;
        /// Makes the camera-lens variant of every mesh in `items` that does not have one yet. Called before a frame under the lens is
        /// recorded: it writes to the arenas, which must not happen inside a render pass.
        void ensure_lens_variants(span<const RenderItem> items);
        /// Forgets a mesh's lens variant (its vertices changed) and frees its arena space.
        void drop_lens_variant(MeshResource &mesh);


        /// Result of resolving a mesh-path pipeline plus the per-template draw settings.
        struct DisplacementMeshDrawSetup {
            RHI::RenderPipelineHandle pipeline{};
            f32 target_edge_pixels = 16.0f;
            u32 max_level = 8;
        };
        [[nodiscard]] Core::RendererResult ensure_displacement_mesh_built(MaterialTemplateResource &tmpl);
        [[nodiscard]] Core::RendererExpected<DisplacementMeshDrawSetup> displacement_mesh_pipeline_for(
            MaterialTemplateResource &tmpl, span<const RHI::Format> color_formats, RHI::Format depth_format,
            bool depth_only, bool shadow_map, f32 depth_bias, f32 slope_bias, RHI::CullMode cull_mode,
            RHI::FrontFace front_face, RHI::SampleCount samples);
        [[nodiscard]] Core::RendererResult prepare_displacement_mesh_frame(WindowSurfaceRecord &record, u64 frame_index,
                                                                           FrameSubmission &submission,
                                                                           Core::Extent2D render_extent);
        template <typename Encoder>
        [[nodiscard]] Core::RendererResult record_displacement_mesh_item(
            Encoder &pass, const RenderItem &item, MaterialTemplateResource &tmpl, MaterialInstanceResource &material,
            span<const RHI::Format> color_formats, RHI::Format depth_format, u64 frame_index,
            const glm::mat4 &view_projection, bool depth_only, RenderItemBindingState &binding_state, bool shadow_map,
            f32 shadow_depth_bias, f32 shadow_slope_bias, RHI::SampleCount samples);
        void destroy_displacement_mesh_resources() noexcept;
        void reset_displacement_mesh_gpu_after_device_loss() noexcept;
        /// Drops a template's mesh-path GPU objects (keeps its settings); they rebuild lazily. Called before the
        /// template's own layouts are destroyed (hot reload).
        void invalidate_displacement_mesh_gpu(MaterialTemplateHandle handle) noexcept;
        mutable Async::Mutex<DisplacementMeshResources> displacement_mesh_;
        std::atomic<u32> displacement_mesh_template_count_{0};

        GeometryArena vertex_arena_{.usage = RHI::BufferUsage::Vertex | RHI::BufferUsage::Storage |
                                             RHI::BufferUsage::TransferSrc | RHI::BufferUsage::TransferDst};
        GeometryArena index_arena_{.usage = RHI::BufferUsage::Index | RHI::BufferUsage::Storage |
                                            RHI::BufferUsage::TransferSrc | RHI::BufferUsage::TransferDst};
        /// Free space inside each arena (see `GeometryRangeSet`), and the ranges of destroyed meshes still waiting for the frames that may
        /// read them. Guarded: ranges are released from the frame-retirement path and taken by uploads.
        struct GeometryAllocatorState {
            GeometryRangeSet vertex;
            GeometryRangeSet index;
            vector<GeometryRange> retired;
            u64 epoch = 1;
        };
        Async::Mutex<GeometryAllocatorState> geometry_allocator_;
        /// Slots of `meshes_` whose mesh was destroyed, to be reused.
        vector<u32> free_mesh_slots_;
        bool compacting_geometry_arenas_ = false;
        vector<MeshResource> meshes_;
        vector<MaterialResource> materials_;
        vector<TextureResource> textures_;
        /// GPU objects of textures that were replaced or destroyed while frames that may still sample them could be in
        /// flight. The next submitted frame slot takes them and frees them when its fence signals.
        struct RetiredTextureGpu {
            vector<RHI::TextureHandle> textures;
            vector<RHI::TextureViewHandle> views;
            vector<RHI::SamplerHandle> samplers;
        };
        Async::Mutex<RetiredTextureGpu> retired_texture_gpu_;
        Async::Mutex<std::unordered_map<u64, f32>> texture_demand_;
        vector<MaterialTemplateResource> material_templates_;
        vector<MaterialInstanceResource> material_instances_;
        // Displaced materials (RendererDisplacement.cpp): plan + owned textures + per-frame uniform cache.
        Async::Mutex<vector<DisplacedMaterialRecord>> displaced_materials_;
        TextureHandle default_white_texture_{};
        TextureHandle default_flat_normal_texture_{};
        TextureHandle default_transparent_black_texture_{};


        vector<RenderItem> frame_draws_;


        bool shader_hot_reload_enabled_ = true;
        std::filesystem::path shader_hot_reload_directory_{"Shaders"};
        std::shared_ptr<Core::Slang::ShaderWatcher> shader_watcher_;
        optional<Async::TaskHandle<ShaderHotReloadPollResult>> shader_hot_reload_poll_;
        steady_clock::time_point next_shader_hot_reload_poll_{};


        Async::Mutex<u8> shader_hot_reload_lock_;


        Async::Mutex<ShadowLightingResources> shadow_lighting_;
        Async::Mutex<DeferredMsaaResources> deferred_msaa_;


        Async::Mutex<std::unordered_map<u64, vector<MaterialPipelineVariant>>> material_pipeline_variants_;


        Async::Mutex<std::unordered_map<u64, vector<DepthOnlyPipelineVariant>>> depth_only_pipeline_variants_;
        Async::Mutex<vector<CustomPostProcessResources>> custom_post_process_resources_;
        Async::Mutex<EffectStorageCache> effect_storage_cache_;
        Async::Mutex<vector<CustomComputeEffectResources>> custom_compute_effect_resources_;
        Async::Mutex<vector<ComputeKernelResource>> compute_kernels_;
        Async::Mutex<vector<RayTracingKernelResource>> ray_tracing_kernels_;
        Async::Mutex<SpectralPathTracingResources> spectral_path_tracing_;


        Async::Mutex<std::unordered_map<u64, SpectralMaterialParameterCacheEntry>> spectral_material_parameter_cache_;
        Async::Mutex<InstanceCullResources> instance_cull_;


        Async::Mutex<std::unordered_map<u64, InstancedTemplateResources>> instanced_pipeline_variants_;
        Async::Mutex<ObjectHistoryResources> object_history_;


        Async::Mutex<std::unordered_map<u64, ObjectHistoryTemplateResources>> object_history_pipeline_variants_;
        Async::Mutex<RestirGiResources> restir_gi_;
        Async::Mutex<SvgfResources> svgf_denoiser_;
        Async::Mutex<GtaoResources> gtao_;


        Async::Mutex<u8> material_frame_prepare_lock_;


        Async::Mutex<u8> transient_bind_groups_lock_;


        Async::Mutex<std::unordered_map<u64, glm::mat4>> previous_world_transforms_;
        Async::Mutex<HiZBuildResources> hiz_build_;
        Async::Mutex<AtmosphereLutResources> atmosphere_lut_;


        Async::Mutex<u8> backend_operation_mutex_{0};
        bool initialized_ = false;
        bool recovering_from_device_loss_ = false;
        u64 device_generation_ = 0;
        std::atomic<u32> last_async_compute_passes_{0};
        /// Recycles the per-frame constant buffers (`upload_transient_buffer`) instead of creating and destroying them every frame.
        TransientBufferPool transient_buffer_pool_;
        DeviceChangeCallback device_change_callback_{};
    };

} // namespace SFT::Renderer
