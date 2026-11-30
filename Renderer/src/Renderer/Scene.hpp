#pragma once

#include <Renderer/FrameUpload.hpp>
#include <Foundation/Foundation.hpp>
#include <RenderSettings/RenderSettings.hpp>

#pragma region Imports
#include <array>
#include <cstddef>
#include <functional>
#include <span>
#include <string>
#include <utility>
#include <vector>
#include <glm/mat4x4.hpp>
#include <glm/vec2.hpp>
#include <glm/vec3.hpp>
#include <glm/vec4.hpp>
#pragma endregion

#include <Core/Core.hpp>
#include <RHI/RHI.hpp>
#include <Renderer/SpectralPathTracing.hpp>
#include <Renderer/Handles.hpp>
#include <Renderer/RenderGraph.hpp>
#include <Renderer/RenderTarget.hpp>
#include <Renderer/Light.hpp>
#include <Renderer/TextAtlas.hpp>

using std::span;

namespace SFT::Renderer {

    class RenderGraphBlackboard;

    struct CameraView {
        glm::mat4 view{1.0f};
        glm::mat4 projection{1.0f};
        glm::vec3 world_position{0.0f, 0.0f, 0.0f};
        f32 near_plane = 0.01f;
        f32 far_plane = 1000.0f;
        f32 vertical_fov_radians = 1.0471975512f;


        glm::mat4 previous_view_projection{1.0f};
    };


    struct SceneRenderable {
        MeshHandle mesh{};
        MaterialInstanceHandle material{};
        glm::mat4 world_transform{1.0f};
        u64 stable_id = 0;
        u32 visibility_mask = ~0u;
        u32 sort_key = 0;
        bool casts_shadows = true;
        RHI::CullMode cull_mode = RHI::CullMode::Back;
        RHI::FrontFace front_face = RHI::FrontFace::CounterClockwise;
    };

    struct SceneLighting {
        glm::vec3 ambient_radiance{0.02f, 0.02f, 0.02f};
        f32 exposure = 1.0f;
        DirectionalLight sun{};
        std::vector<SpotLight> spot_lights;
        std::vector<PointLight> point_lights;
    };


    using ToneMappingOperator = RenderSettings::ToneMappingOperator;
    using AgxLook = RenderSettings::AgxLook;
    using FisheyeMode = RenderSettings::FisheyeMode;
    using RestirGiSettings = RenderSettings::RestirGiSettings;
    using MotionBlurSettings = RenderSettings::MotionBlurSettings;
    using CameraEmulationSettings = RenderSettings::CameraEmulationSettings;
    using AutoExposureSettings = RenderSettings::AutoExposureSettings;
    using TemporalUpscalerSettings = RenderSettings::TemporalUpscalerSettings;
    using ScreenSpaceGiSettings = RenderSettings::ScreenSpaceGiSettings;
    using LightingSettings = RenderSettings::LightingSettings;
    using VolumetricFogSettings = RenderSettings::VolumetricFogSettings;
    using ReflectionSettings = RenderSettings::ReflectionSettings;
    using DepthOfFieldSettings = RenderSettings::DepthOfFieldSettings;
    using ColorGradeSettings = RenderSettings::ColorGradeSettings;

    enum class PostProcessStage : u8 {
        BeforeBloom,
        AfterBloomBeforeToneMap,
        /// After tone mapping, on the display-encoded image. Raster effects only; the last one writes
        /// the presentation target.
        AfterToneMap,
    };


    enum class FullscreenBlend : u8 {
        None,
        ConstantMix,
        /// The effect outputs premultiplied color and alpha; draws with `src + dst * (1 - src.a)` over what is in the
        /// target (use a load-op that keeps it). This is how the display-encoded overlay layer is put over a frame.
        PremultipliedOver,
    };

    /// How a fullscreen effect's `sourceSampler` reads its textures. The default is what every effect used before this existed: bilinear,
    /// clamped to the edge, no anisotropy.
    struct FullscreenSampler {
        RHI::Filter min_filter = RHI::Filter::Linear;
        RHI::Filter mag_filter = RHI::Filter::Linear;
        RHI::AddressMode address_u = RHI::AddressMode::ClampToEdge;
        RHI::AddressMode address_v = RHI::AddressMode::ClampToEdge;
        f32 mip_lod_bias = 0.0f;
        /// 0 or 1 means no anisotropic filtering.
        f32 max_anisotropy = 0.0f;
        /// Blend between mip levels or snap to one. Only matters for a source that has several.
        RHI::MipmapMode mipmap_mode = RHI::MipmapMode::Nearest;
        /// The mip levels a sample may use. The default 0..0 reads level 0 only, which is what every effect written before mips could do.
        f32 min_lod = 0.0f;
        f32 max_lod = 0.0f;

        friend constexpr bool operator==(const FullscreenSampler &, const FullscreenSampler &) noexcept = default;
    };

    struct CustomPostProcessEffect {
        std::string shader_path;
        std::string module_name;
        std::string fragment_entry_point = "fragmentMain";
        std::vector<std::byte> push_constants;
        /// Read-only data for a shader that declares `StructuredBuffer<float4> effectData;` (a multiple of 16 bytes). Empty when the shader
        /// declares none; the two must agree. Uploaded once per distinct content and shared between draws.
        std::vector<std::byte> storage_data;
        UString label;
        PostProcessStage stage = PostProcessStage::BeforeBloom;
        /// How many `extraTexture<N>` inputs the caller supplies (see `CustomGraphPass::extra_inputs`).
        u32 extra_input_count = 0;
        /// How the effect's output combines with what is already in the target. `None` overwrites it.
        /// `ConstantMix` draws with blend `src * c + dst * (1 - c)` where `c` is `blend_constant`
        /// (bloom's upsample accumulates this way); use a load-op that keeps the target's contents.
        FullscreenBlend blend = FullscreenBlend::None;
        f32 blend_constant = 1.0f;
        /// Filtering and addressing of `sourceSampler`, which every texture the effect reads goes through.
        FullscreenSampler sampler{};
    };

    struct LogicalRenderGraphTexture {
        u32 index = ~0u;
        /// Converts the `LogicalRenderGraphTexture` to `bool`.
        ///
        /// @return Returns the boolean result of the operation.
        /// @note This function does not throw exceptions.
        [[nodiscard]] explicit constexpr operator bool() const noexcept { return index != ~0u; }
        /// Compares the operands for equality.
        ///
        /// @return Returns `true` when the operands compare equal; otherwise returns `false`.
        /// @note This function does not throw exceptions.
        friend constexpr bool operator==(LogicalRenderGraphTexture, LogicalRenderGraphTexture) noexcept = default;
    };

    enum class CustomGraphPassKind : u8 {
        RasterEffect,
        ComputeEffect,
        Copy,
    };

    struct CustomComputeEffect {
        std::string shader_path;
        std::string module_name;
        std::string compute_entry_point = "computeMain";
        std::vector<std::byte> push_constants;
        UString label;
    };

    struct CustomGraphPass {
        CustomGraphPassKind kind = CustomGraphPassKind::RasterEffect;
        PostProcessStage stage = PostProcessStage::BeforeBloom;
        LogicalRenderGraphTexture input{};
        LogicalRenderGraphTexture output{};
        /// Extra sampled textures for a raster effect, bound as `extraTexture0..N`.
        std::vector<LogicalRenderGraphTexture> extra_inputs;
        CustomPostProcessEffect raster{};
        CustomComputeEffect compute{};
        UString label;
    };


    struct CustomGraphProgram {
        u32 texture_count = 0;
        std::vector<CustomGraphPass> passes;
        std::vector<LogicalRenderGraphTexture> outputs;
        LogicalRenderGraphTexture deferred_scene_output{};
        LogicalRenderGraphTexture anti_aliasing_output{};
        LogicalRenderGraphTexture bloom_output{};
        LogicalRenderGraphTexture before_bloom_presentation_output{};
        LogicalRenderGraphTexture after_bloom_presentation_output{};
    };


    /// What an overlay's optional `prepare` step gets, before its pass is drawn. Use it to upload data (text
    /// atlases, vertex buffers) with `encoder`, create frame-transient GPU objects, and even add render-graph
    /// nodes of your own (a glow, a blur) ahead of the overlay. Anything created here must be handed back through
    /// the out-params so the renderer frees it once the frame has finished on the GPU.
    struct OverlayPrepareContext {
        RHI::RhiDevice &device;
        RHI::CommandEncoder &encoder;
        RenderGraph &graph;
        /// The presentation extent in pixels.
        glm::vec2 viewport{0.0f};
        /// Format of the target the overlay's pass will draw into: the swapchain's, or the linear RGBA16Float layer
        /// when the frame is HDR or an overlay-only frame on a transparent surface. Pipelines must match it.
        RHI::Format format = RHI::Format::Undefined;
        Core::RenderSurfaceHandle surface{};
        u32 frame_slot_index = 0;
        TransientBuffers &transient_buffers;
        TextAtlasRetiredResources &retired_text_atlas_resources;
        std::vector<RHI::BindGroupHandle> &transient_bind_groups;
        /// Graph textures the overlay's draw samples. Declared as reads of the overlay pass so the graph keeps
        /// their memory alive (and out of aliasing) until it has run.
        std::vector<RenderGraphTextureHandle> &sampled_textures;
        /// The frame's semantic resources (`RenderGraphSemantics::*`): how an overlay finds the scene depth or color to
        /// sample (empty handles when the frame has no scene). Add what you read to `sampled_textures`.
        const RenderGraphBlackboard &resources;
        /// The graph texture this overlay's pass will draw into. Passes you add from `prepare` run *before* that pass and *after* every
        /// earlier overlay, so sampling this texture there sees the scene plus the overlays ahead of this one: that is how an effect reads
        /// "what is behind me" (a frosted-glass panel, a blur-behind). It is not safe to also attach it in the same pass.
        RenderGraphTextureHandle target{};
        /// Finished command buffers to submit before any pass of the frame's graph, owned by the renderer once added: record uploads
        /// on an encoder of your own (several overlays, or the pieces of one, can then record at the same time on worker threads) and
        /// push the finished buffer here. Null when the frame offers none.
        std::vector<RHI::CommandBufferHandle> *extra_command_buffers = nullptr;
    };

    /// What an overlay pass draws into: a render pass already targeting the frame (see `OverlayPass`), with
    /// viewport and scissor set to the whole presentation extent.
    struct OverlayPassContext {
        RHI::RenderPassEncoder &pass;
        Core::Extent2D extent{};
        /// Format of the target being drawn into (pipelines you create must match it).
        RHI::Format format = RHI::Format::Undefined;
        bool hdr_output = false;
        Core::RenderSurfaceHandle surface{};
        u32 frame_slot_index = 0;
        /// Resolves a graph texture to its view (the ones declared in `OverlayPrepareContext::sampled_textures`).
        RenderGraphContext &graph;
    };

    using OverlayPrepareFn = std::function<Core::RendererResult(OverlayPrepareContext &)>;
    using OverlayDrawFn = std::function<Core::RendererResult(OverlayPassContext &)>;

    /// A named piece of application drawing composited on top of the finished frame: a HUD, on-screen UI, gizmos,
    /// diagnostics. The engine ships none of them; this is the one hook an application (or a UI library) uses.
    ///
    /// Overlays run after tone mapping, in order, so they are never tone mapped, bloomed or anti-aliased. They
    /// draw straight onto the display-encoded frame. On an HDR display (and for an overlay-only frame on a transparent
    /// surface) the renderer instead gives them a linear RGBA16F layer, encodes it to the display at the reference
    /// white level and composites it over the frame, so an overlay authored in sRGB looks the same in SDR and HDR;
    /// `OverlayPassContext::format` always tells you what you are drawing into.
    struct OverlayPass {
        std::string name;
        /// Optional; runs once per frame before the frame's passes are declared.
        OverlayPrepareFn prepare;
        OverlayDrawFn draw;
        /// HDR only: scales the reference-white level this overlay is composed at (UI brightness). The first overlay
        /// in the list decides for the frame.
        f32 hdr_reference_white_scale = 1.0f;
        /// HDR only: when above zero, the absolute reference white in nits this overlay is composed at, in place of the
        /// window compositor's SDR white (or the render graph's paper white). `hdr_reference_white_scale` still applies.
        f32 hdr_paper_white_nits = 0.0f;
        /// A side overlay: `prepare` runs like any overlay's, but the overlay gets no render pass on the frame's target and `draw` is not
        /// called. Its `prepare` declares whatever passes it wants on `OverlayPrepareContext::graph` (typically into a render target of
        /// its own), so one frame can carry the independent work of several targets, and the graph records the passes that do not depend
        /// on each other in parallel.
        bool prepare_only = false;
    };


    struct FrameTimingSnapshot {


        bool has_data = false;
        std::vector<std::pair<std::string, f64>> gpu_pass_timings_ms;
        std::vector<std::pair<std::string, f64>> cpu_pass_timings_ms;
        std::vector<std::pair<std::string, f64>> cpu_stage_timings_ms;
    };

    /// What the renderer is asked to do this frame: the shared `RenderSettings::FrameSettings` (as the caller set them, with
    /// the engine's per-frame adjustments applied: features without a scene switched off, values the engine computes such
    /// as jitter and overscan filled in) plus what only exists at run time.
    struct RenderGraphSettings {
        RenderSettings::FrameSettings frame{};
        bool render_scene = true;
        SpectralPathTracingSettings spectral_path_tracing{};
        /// The frame is presented to an HDR display, in this encoding.
        bool hdr_output = false;
        Core::HdrColorSpaceMode hdr_color_space = Core::HdrColorSpaceMode::Hdr10St2084;
        /// The frame writes linear, unclamped values (a float off-screen target) rather than display-encoded ones. Set by the renderer.
        bool linear_output = false;
        std::vector<CustomPostProcessEffect> custom_post_processes;
        CustomGraphProgram custom_graph;
        /// Application overlays, drawn in order on the finished frame (see `OverlayPass`).
        std::vector<OverlayPass> overlay_passes;
    };


    /// Whether the frame uses the atmosphere module: the setting, forced on for the spectral integrators that sample it.
    [[nodiscard]] inline bool atmosphere_active(const RenderGraphSettings &settings) noexcept {
        return settings.frame.atmosphere.enabled || settings.spectral_path_tracing.mode != SpectralRenderMode::RasterDeferred;
    }

    struct DeferredTargetFormats {
        RHI::Format albedo = RHI::Format::RGBA8Unorm;


        RHI::Format normal = RHI::Format::RG16Float;
        RHI::Format material = RHI::Format::RGBA8Unorm;

        RHI::Format emissive = RHI::Format::RGBA16Float;
        RHI::Format scene_color = RHI::Format::RGBA16Float;


        RHI::Format motion = RHI::Format::RG16Float;
        RHI::Format depth = RHI::Format::D32Float;
    };


    struct RenderViewDesc {
        CameraView camera{};
        SceneLighting lighting{};
        span<const SceneRenderable> renderables{};


        span<const SceneRenderable> gizmo_renderables{};
        u32 visibility_mask = ~0u;
        DeferredTargetFormats deferred_formats{};
        RenderGraphSettings render_graph{};
        UString debug_label;
    };


    struct RenderFrameDesc {
        Core::RenderSurfaceHandle surface{};
        OffscreenRenderTargetHandle offscreen_target{};
        Core::FrameInput frame{};
        RenderViewDesc view{};
    };


    struct SceneDrawConstants {
        glm::mat4 view_projection{1.0f};
        glm::mat4 model{1.0f};
    };


    struct ObjectHistoryDrawConstants {
        u32 object_index = 0;
        /// Non-zero for a GPU-skinned mesh: its previous-frame positions come from the skinning pass's
        /// previous-position buffer instead of being the current ones moved by the previous model matrix.
        u32 skinned = 0;
    };


    struct SceneViewGpuData {
        glm::mat4 view{1.0f};
        glm::mat4 projection{1.0f};
        glm::mat4 view_projection{1.0f};


        glm::mat4 previous_view_projection{1.0f};
        glm::vec4 camera_world_position_near{0.0f, 0.0f, 0.0f, 0.01f};
        glm::vec4 ambient_radiance_exposure{0.02f, 0.02f, 0.02f, 1.0f};
        glm::vec4 far_fov_object_count_time{1000.0f, 1.0471975512f, 0.0f, 0.0f};
    };


    struct SceneObjectGpuData {
        glm::mat4 model{1.0f};
        glm::mat4 previous_model{1.0f};
        glm::vec4 id_sort_visibility_flags{0.0f, 0.0f, 0.0f, 0.0f};
    };

} // namespace SFT::Renderer
