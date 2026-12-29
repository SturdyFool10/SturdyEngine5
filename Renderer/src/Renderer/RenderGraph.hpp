#pragma once

#include <Foundation/Foundation.hpp>

#pragma region Imports
#include <expected>
#include <functional>
#include <memory>
#include <span>
#include <vector>
#pragma endregion

#include <Async/Async.hpp>
#include <Core/Core.hpp>
#include <RHI/RHI.hpp>

using std::expected;
using std::function;
using std::span;
using std::unique_ptr;
using std::vector;

namespace SFT::Renderer {


    struct RenderGraphTextureHandle {
        u32 index = ~0u;
        /// Converts the `RenderGraphTextureHandle` to `bool`.
        ///
        /// @return Returns the boolean result of the operation.
        /// @note This function does not throw exceptions.
        [[nodiscard]] constexpr explicit operator bool() const noexcept { return index != ~0u; }
        /// Compares the operands for equality.
        ///
        /// @return Returns `true` when the operands compare equal; otherwise returns `false`.
        /// @note This function does not throw exceptions.
        [[nodiscard]] friend constexpr bool operator==(RenderGraphTextureHandle, RenderGraphTextureHandle) noexcept = default;
    };

    struct RenderGraphBufferHandle {
        u32 index = ~0u;
        /// Converts the `RenderGraphBufferHandle` to `bool`.
        ///
        /// @return Returns the boolean result of the operation.
        /// @note This function does not throw exceptions.
        [[nodiscard]] constexpr explicit operator bool() const noexcept { return index != ~0u; }
        /// Compares the operands for equality.
        ///
        /// @return Returns `true` when the operands compare equal; otherwise returns `false`.
        /// @note This function does not throw exceptions.
        [[nodiscard]] friend constexpr bool operator==(RenderGraphBufferHandle, RenderGraphBufferHandle) noexcept = default;
    };

    struct RenderGraphImportedBufferDesc {
        RHI::BufferHandle buffer{};
        u64 size = 0;
        RHI::PipelineStage initial_stage = RHI::PipelineStage::None;
        RHI::AccessFlags initial_access = RHI::AccessFlags::None;
        RHI::PipelineStage final_stage = RHI::PipelineStage::None;
        RHI::AccessFlags final_access = RHI::AccessFlags::None;
        const char *label = nullptr;
    };

    struct RenderGraphBufferAccessDesc {
        RenderGraphBufferHandle buffer{};
        RHI::PipelineStage stages = RHI::PipelineStage::None;
        RHI::AccessFlags access = RHI::AccessFlags::None;


        u64 offset = 0;
        u64 size = 0;
        bool read = true;
        bool write = false;
    };

    struct RenderGraphBufferAccess {
        RHI::BufferHandle buffer{};
        u64 size = 0;
        /// Converts the `RenderGraphBufferAccess` to `bool`.
        ///
        /// @return Returns the boolean result of the operation.
        /// @note This function does not throw exceptions.
        [[nodiscard]] constexpr explicit operator bool() const noexcept { return static_cast<bool>(buffer); }
    };

    struct RenderGraphTextureDesc {
        /// `Dim3D` makes a volume (`extent.depth_or_layers` is its depth) viewed as a 3D texture; `Dim2D` with more than one
        /// layer is an array.
        RHI::TextureDimension dimension = RHI::TextureDimension::Dim2D;
        RHI::Format format = RHI::Format::Undefined;
        RHI::Extent3D extent{};
        u32 mip_levels = 1;
        RHI::SampleCount samples = RHI::SampleCount::X1;
        RHI::TextureUsage usage = RHI::TextureUsage::ColorAttachment | RHI::TextureUsage::Sampled;


        RHI::TextureLayout initial_layout = RHI::TextureLayout::Undefined;
        RHI::PipelineStage initial_stage = RHI::PipelineStage::None;
        RHI::AccessFlags initial_access = RHI::AccessFlags::None;


        RHI::TextureLayout final_layout = RHI::TextureLayout::Undefined;
        RHI::PipelineStage final_stage = RHI::PipelineStage::None;
        RHI::AccessFlags final_access = RHI::AccessFlags::None;

        const char *label = nullptr;
    };


    struct RenderGraphImportedTextureDesc {
        RHI::TextureHandle texture{};
        RHI::TextureViewHandle default_view{};
        /// For an imported 2D array (a runtime's stereo swapchain image): the single-layer 2D view of each layer, which the caller made and keeps (the graph never
        /// destroys it). Per-view passes read and render through these; without them a per-view pass sees the array view.
        std::vector<RHI::TextureViewHandle> layer_views;
        RHI::Format format = RHI::Format::Undefined;
        RHI::Extent3D extent{};
        u32 mip_levels = 1;
        RHI::SampleCount samples = RHI::SampleCount::X1;


        RHI::TextureUsage usage = RHI::TextureUsage::None;


        RHI::TextureLayout initial_layout = RHI::TextureLayout::Undefined;
        RHI::PipelineStage initial_stage = RHI::PipelineStage::None;
        RHI::AccessFlags initial_access = RHI::AccessFlags::None;


        RHI::TextureLayout final_layout = RHI::TextureLayout::Undefined;
        RHI::PipelineStage final_stage = RHI::PipelineStage::None;
        RHI::AccessFlags final_access = RHI::AccessFlags::None;

        /// The texture was created shared between the graphics and compute queue families (`TextureDesc::concurrent_queue_classes`), so a compute-queue
        /// pass may touch it. A pass that touches an imported texture without this stays on the graphics queue even when it asks for async compute.
        bool concurrent_queues = false;

        const char *label = nullptr;
    };

    struct RenderGraphColorAttachmentDesc {
        RenderGraphTextureHandle texture{};
        RHI::TextureViewHandle view{};
        RHI::TextureSubresourceRange subresources{};
        RenderGraphTextureHandle resolve_texture{};
        RHI::TextureViewHandle resolve_view{};
        RHI::TextureSubresourceRange resolve_subresources{};
        RHI::LoadOp load_op = RHI::LoadOp::Clear;
        RHI::StoreOp store_op = RHI::StoreOp::Store;
        RHI::ClearColor clear_color{0.0f, 0.0f, 0.0f, 1.0f};
    };

    struct RenderGraphDepthStencilAttachmentDesc {
        RenderGraphTextureHandle texture{};
        RHI::TextureViewHandle view{};
        RHI::TextureSubresourceRange subresources{};
        RenderGraphTextureHandle resolve_texture{};
        RHI::TextureViewHandle resolve_view{};
        RHI::TextureSubresourceRange resolve_subresources{};
        RHI::ResolveMode depth_resolve_mode = RHI::ResolveMode::Minimum;
        RHI::LoadOp depth_load_op = RHI::LoadOp::Clear;
        RHI::StoreOp depth_store_op = RHI::StoreOp::Store;
        RHI::LoadOp stencil_load_op = RHI::LoadOp::DontCare;
        RHI::StoreOp stencil_store_op = RHI::StoreOp::DontCare;
        RHI::ClearDepthStencil clear_value{};
    };


    struct RenderGraphSampledTextureReadDesc {
        RenderGraphTextureHandle texture{};
        RHI::TextureSubresourceRange subresources{};
        RHI::PipelineStage stages = RHI::PipelineStage::FragmentShader;
        RHI::AccessFlags access = RHI::AccessFlags::ShaderRead;
    };

    /// How a pass relates to the frame's views (`ViewSet`, `Renderer/Views/ViewSet.hpp`). A frame with one view (`RenderGraph::set_view_count(1)`, the default)
    /// ignores this entirely, so every pass behaves exactly as it did before views existed.
    enum class RenderGraphViewMode : u8 {
        /// Runs once and does not care about views (shadow maps, culling, simulation, sky tables).
        Shared,
        /// Render passes only: runs once with `view_mask` covering every view, the GPU repeating its draws into layer i for view i (`VK_KHR_multiview`). The pass's
        /// attachments must be array textures with one layer per view. Scene geometry: z prepass, G-buffer, background.
        Multiview,
        /// Runs once per view. `RenderGraphContext::texture` / `RenderGraphComputeContext::texture` hand back, for a texture that has one layer per view, the
        /// single-layer 2D view of the current view's layer, and attachments that were left at their default view follow the same rule, so a pass written for one view
        /// (2D shaders, one camera) needs no change but its declaration: it reads `view_index()` to pick that view's uniform data. Screen-space effects.
        PerView,
    };

    struct RenderGraphTextureAccess {
        RHI::TextureHandle texture{};
        RHI::TextureViewHandle default_view{};
        RHI::Format format = RHI::Format::Undefined;
        RHI::Extent3D extent{};

        RHI::TextureLayout current_layout = RHI::TextureLayout::Undefined;
        /// Converts the `RenderGraphTextureAccess` to `bool`.
        ///
        /// @return Returns the boolean result of the operation.
        /// @note This function does not throw exceptions.
        [[nodiscard]] constexpr explicit operator bool() const noexcept { return texture && default_view; }
    };

    class RenderGraph;

    class RenderGraphContext {
      public:
        /// Constructs a `RenderGraphContext` from the supplied initialization values.
        ///
        /// @param graph `graph` value used by the operation.
        /// @param command_encoder `command_encoder` value used by the operation.
        /// @param render_pass Render-pass encoder that receives the draw commands.
        ///
        /// @note This function does not throw exceptions.
        RenderGraphContext(RenderGraph &graph, RHI::CommandEncoder &command_encoder, RHI::RenderPassEncoder &render_pass) noexcept;

        /// Returns the current or globally available command encoder value.
        ///
        /// @return Returns a reference to the requested state; the reference is tied to the lifetime of its owning object.
        /// @note This function does not throw exceptions.
        [[nodiscard]] RHI::CommandEncoder &command_encoder() const noexcept;
        /// Renders pass using the current rendering state.
        ///
        /// @return Returns a reference to the requested state; the reference is tied to the lifetime of its owning object.
        /// @note This function does not throw exceptions.
        [[nodiscard]] RHI::RenderPassEncoder &render_pass() const noexcept;
        /// Performs the texture operation for `RenderGraphContext` using the supplied arguments.
        ///
        /// @param handle Handle identifying the target object or resource.
        ///
        /// @return Returns the value produced by the operation.
        /// @note This function does not throw exceptions.
        [[nodiscard]] RenderGraphTextureAccess texture(RenderGraphTextureHandle handle) const noexcept;
        /// Performs the buffer operation for `RenderGraphContext` using the supplied arguments.
        ///
        /// @param handle Handle identifying the target object or resource.
        ///
        /// @return Returns the value produced by the operation.
        /// @note This function does not throw exceptions.
        [[nodiscard]] RenderGraphBufferAccess buffer(RenderGraphBufferHandle handle) const noexcept;

        /// In a `PerView` pass: which view this execution is for (0 .. view_count - 1). 0 in every other pass.
        [[nodiscard]] u32 view_index() const noexcept { return view_index_ == ~0u ? 0u : view_index_; }
        /// True while a `PerView` pass of a multi-view frame runs (and `texture` hands out layer views).
        [[nodiscard]] bool is_per_view() const noexcept { return view_index_ != ~0u; }
        /// Set by the graph before it calls the pass.
        void set_view(u32 index) noexcept { view_index_ = index; }

      private:
        RenderGraph *graph_ = nullptr;
        RHI::CommandEncoder *command_encoder_ = nullptr;
        RHI::RenderPassEncoder *render_pass_ = nullptr;
        u32 view_index_ = ~0u;
    };

    using RenderGraphExecuteFn = function<Core::RendererResult(RenderGraphContext &)>;

    struct RenderGraphBlitDesc {
        RenderGraphTextureHandle source{};
        RenderGraphTextureHandle destination{};
        RHI::Filter filter = RHI::Filter::Linear;
        UString label;
    };


    struct RenderGraphCopyDesc {
        RenderGraphTextureHandle source{};
        RenderGraphTextureHandle destination{};
        UString label;
    };


    struct RenderGraphStorageTextureAccessDesc {
        RenderGraphTextureHandle texture{};
        bool read = false;
        bool write = true;
    };

    class RenderGraphComputeContext {
      public:
        /// Constructs a `RenderGraphComputeContext` from the supplied initialization values.
        ///
        /// @param graph `graph` value used by the operation.
        /// @param command_encoder `command_encoder` value used by the operation.
        /// @param compute_pass `compute_pass` value used by the operation.
        ///
        /// @note This function does not throw exceptions.
        RenderGraphComputeContext(RenderGraph &graph, RHI::CommandEncoder &command_encoder,
                                  RHI::ComputePassEncoder &compute_pass) noexcept;
        /// A context with no compute pass open (see `RenderGraphComputePassBuilder::set_raw_encoder`).
        RenderGraphComputeContext(RenderGraph &graph, RHI::CommandEncoder &command_encoder) noexcept;

        /// Returns the current or globally available command encoder value.
        ///
        /// @return Returns a reference to the requested state; the reference is tied to the lifetime of its owning object.
        /// @note This function does not throw exceptions.
        [[nodiscard]] RHI::CommandEncoder &command_encoder() const noexcept;
        /// Computes pass using the supplied arguments and current state.
        ///
        /// @return Returns a reference to the requested state; the reference is tied to the lifetime of its owning object.
        /// @note This function does not throw exceptions.
        [[nodiscard]] RHI::ComputePassEncoder &compute_pass() const noexcept;
        /// Performs the texture operation for `RenderGraphComputeContext` using the supplied arguments.
        ///
        /// @param handle Handle identifying the target object or resource.
        ///
        /// @return Returns the value produced by the operation.
        /// @note This function does not throw exceptions.
        [[nodiscard]] RenderGraphTextureAccess texture(RenderGraphTextureHandle handle) const noexcept;
        /// Performs the buffer operation for `RenderGraphComputeContext` using the supplied arguments.
        ///
        /// @param handle Handle identifying the target object or resource.
        ///
        /// @return Returns the value produced by the operation.
        /// @note This function does not throw exceptions.
        [[nodiscard]] RenderGraphBufferAccess buffer(RenderGraphBufferHandle handle) const noexcept;

        /// See `RenderGraphContext::view_index`.
        [[nodiscard]] u32 view_index() const noexcept { return view_index_ == ~0u ? 0u : view_index_; }
        [[nodiscard]] bool is_per_view() const noexcept { return view_index_ != ~0u; }
        void set_view(u32 index) noexcept { view_index_ = index; }

      private:
        RenderGraph *graph_ = nullptr;
        RHI::CommandEncoder *command_encoder_ = nullptr;
        RHI::ComputePassEncoder *compute_pass_ = nullptr;
        u32 view_index_ = ~0u;
    };

    using RenderGraphComputeExecuteFn = function<Core::RendererResult(RenderGraphComputeContext &)>;

    class RenderGraphComputePassBuilder {
      public:
        /// Constructs a `RenderGraphComputePassBuilder` from the supplied initialization values.
        ///
        /// @param label `label` value used by the operation.
        ///
        /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
        explicit RenderGraphComputePassBuilder(const ustr &label = {});


        /// Adds sampled texture using the supplied arguments and current state.
        ///
        /// @param texture Texture used or affected by the operation.
        ///
        /// @return Returns `*this` so the operation can be chained.
        /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
        RenderGraphComputePassBuilder &add_sampled_texture(RenderGraphTextureHandle texture);


        /// Adds storage texture using the supplied arguments and current state.
        ///
        /// @param access `access` value used by the operation.
        ///
        /// @return Returns `*this` so the operation can be chained.
        /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
        RenderGraphComputePassBuilder &add_storage_texture(const RenderGraphStorageTextureAccessDesc &access);

        /// Adds buffer using the supplied arguments and current state.
        ///
        /// @param access `access` value used by the operation.
        ///
        /// @return Returns `*this` so the operation can be chained.
        /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
        RenderGraphComputePassBuilder &add_buffer(const RenderGraphBufferAccessDesc &access);


        /// Sets the side effect for this `RenderGraphComputePassBuilder`.
        ///
        /// @param side_effect `side_effect` value used by the operation.
        ///
        /// @return Returns `*this` so the operation can be chained.
        /// @note This function does not throw exceptions.
        RenderGraphComputePassBuilder &set_side_effect(bool side_effect = true) noexcept;

        /// How this pass relates to the frame's views (default `Shared`). A compute pass cannot be `Multiview`; that is treated as `Shared`.
        RenderGraphComputePassBuilder &set_view_mode(RenderGraphViewMode mode) noexcept;

        /// The execute callback runs on the command encoder with no compute pass open (`RenderGraphComputeContext::compute_pass()` must not be
        /// used): for commands that are recorded outside a pass, such as acceleration-structure builds and copies. Barriers for the declared
        /// textures and buffers are still inserted before the callback.
        RenderGraphComputePassBuilder &set_raw_encoder(bool raw = true) noexcept;

        /// Asks for this pass to run on the async compute queue, beside the graphics work that does not depend on it. A request, not a command: the
        /// pass stays on the graphics queue when the device has no async compute queue, the graph was not allowed to split (`RenderGraph::set_async_compute`),
        /// the pass uses a raw encoder or an imported texture that is not `concurrent_queues`, or nothing on the graphics queue could overlap it.
        RenderGraphComputePassBuilder &set_async_compute(bool async = true) noexcept;

        /// Sets the execute for this `RenderGraphComputePassBuilder`.
        ///
        /// @param execute `execute` value used by the operation.
        ///
        /// @return Returns `*this` so the operation can be chained.
        /// @note This function does not throw exceptions.
        RenderGraphComputePassBuilder &set_execute(RenderGraphComputeExecuteFn execute) noexcept;

      private:
        friend class RenderGraph;

        UString label_;
        vector<RenderGraphTextureHandle> sampled_texture_reads_;
        vector<RenderGraphStorageTextureAccessDesc> storage_textures_;
        vector<RenderGraphBufferAccessDesc> buffers_;
        bool side_effect_ = false;
        bool raw_encoder_ = false;
        bool async_compute_ = false;
        RenderGraphViewMode view_mode_ = RenderGraphViewMode::Shared;
        RenderGraphComputeExecuteFn execute_;
    };

    class RenderGraphRenderPassBuilder {
      public:
        /// Constructs a `RenderGraphRenderPassBuilder` from the supplied initialization values.
        ///
        /// @param label `label` value used by the operation.
        ///
        /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
        explicit RenderGraphRenderPassBuilder(const ustr &label = {});

        /// Adds color attachment using the supplied arguments and current state.
        ///
        /// @param attachment `attachment` value used by the operation.
        ///
        /// @return Returns `*this` so the operation can be chained.
        /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
        RenderGraphRenderPassBuilder &add_color_attachment(const RenderGraphColorAttachmentDesc &attachment);

        /// Sets the depth stencil attachment for this `RenderGraphRenderPassBuilder`.
        ///
        /// @param attachment `attachment` value used by the operation.
        ///
        /// @return Returns `*this` so the operation can be chained.
        /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
        RenderGraphRenderPassBuilder &set_depth_stencil_attachment(const RenderGraphDepthStencilAttachmentDesc &attachment);

        /// Adds sampled texture using the supplied arguments and current state.
        ///
        /// @param read `read` value used by the operation.
        ///
        /// @return Returns `*this` so the operation can be chained.
        /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
        RenderGraphRenderPassBuilder &add_sampled_texture(const RenderGraphSampledTextureReadDesc &read);

        /// Adds buffer using the supplied arguments and current state.
        ///
        /// @param access `access` value used by the operation.
        ///
        /// @return Returns `*this` so the operation can be chained.
        /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
        RenderGraphRenderPassBuilder &add_buffer(const RenderGraphBufferAccessDesc &access);

        /// Sets the render area for this `RenderGraphRenderPassBuilder`.
        ///
        /// @param render_area `render_area` value used by the operation.
        ///
        /// @return Returns `*this` so the operation can be chained.
        /// @note This function does not throw exceptions.
        RenderGraphRenderPassBuilder &set_render_area(const RHI::Rect2D &render_area) noexcept;

        /// Sets the view mask for this `RenderGraphRenderPassBuilder`.
        ///
        /// @param view_mask `view_mask` value used by the operation.
        ///
        /// @return Returns `*this` so the operation can be chained.
        /// @note This function does not throw exceptions.
        RenderGraphRenderPassBuilder &set_view_mask(u32 view_mask) noexcept;


        /// Sets the allow bundles for this `RenderGraphRenderPassBuilder`.
        ///
        /// @param allow_bundles `allow_bundles` value used by the operation.
        ///
        /// @return Returns `*this` so the operation can be chained.
        /// @note This function does not throw exceptions.
        RenderGraphRenderPassBuilder &set_allow_bundles(bool allow_bundles) noexcept;


        /// Sets the side effect for this `RenderGraphRenderPassBuilder`.
        ///
        /// @param side_effect `side_effect` value used by the operation.
        ///
        /// @return Returns `*this` so the operation can be chained.
        /// @note This function does not throw exceptions.
        RenderGraphRenderPassBuilder &set_side_effect(bool side_effect = true) noexcept;

        /// How this pass relates to the frame's views (default `Shared`): see `RenderGraphViewMode`. `Multiview` sets the pass's `view_mask` to cover every view
        /// of a multi-view frame (an explicit `set_view_mask` still wins); in a one-view frame the mode changes nothing.
        RenderGraphRenderPassBuilder &set_view_mode(RenderGraphViewMode mode) noexcept;

        /// Sets the execute for this `RenderGraphRenderPassBuilder`.
        ///
        /// @param execute `execute` value used by the operation.
        ///
        /// @return Returns `*this` so the operation can be chained.
        /// @note This function does not throw exceptions.
        RenderGraphRenderPassBuilder &set_execute(RenderGraphExecuteFn execute) noexcept;

      private:
        friend class RenderGraph;

        UString label_;
        vector<RenderGraphColorAttachmentDesc> color_attachments_;
        RenderGraphDepthStencilAttachmentDesc depth_stencil_attachment_{};
        bool has_depth_stencil_attachment_ = false;
        vector<RenderGraphSampledTextureReadDesc> sampled_texture_reads_;
        vector<RenderGraphBufferAccessDesc> buffers_;
        RHI::Rect2D render_area_{};
        u32 view_mask_ = 0;
        RenderGraphViewMode view_mode_ = RenderGraphViewMode::Shared;
        bool allow_bundles_ = false;
        bool side_effect_ = false;
        RenderGraphExecuteFn execute_;
    };


    enum class RenderGraphCompileErrorCode : u8 {
        UnknownTextureHandle,
        UnknownBufferHandle,
        InvalidBufferAccess,
        IncompatibleTextureCopy,
        MissingProducer,
    };

    struct RenderGraphCompileError {
        RenderGraphCompileErrorCode code = RenderGraphCompileErrorCode::UnknownTextureHandle;
        UString message;
    };

    /// The two timeline semaphores a renderer keeps for splitting a frame between the graphics and the async compute queue, and the last value each was
    /// told to reach. Values only ever grow: every submission of a split frame signals the next one of its queue.
    struct RenderGraphQueueSync {
        RHI::SemaphoreHandle graphics{};
        RHI::SemaphoreHandle compute{};
        u64 graphics_value = 0;
        u64 compute_value = 0;
    };

    /// One `vkQueueSubmit`'s worth of a split frame: command buffers for one queue, what they wait for and what they signal.
    struct RenderGraphQueueSubmission {
        RHI::QueueClass queue = RHI::QueueClass::Graphics;
        vector<RHI::CommandBufferHandle> command_buffers;
        vector<RHI::QueueSemaphoreWait> waits;
        vector<RHI::QueueSemaphoreSignal> signals;
    };

    /// Input and output of `RenderGraph::execute_parallel` for a frame that may run on two queues. Set `sync` to allow the split; after the call `submissions`
    /// is empty when the frame did not split (submit `out_command_buffers` as one batch, as always) and otherwise lists every submission, in the order to
    /// submit them: the first graphics one carries whatever command buffers were already in `out_command_buffers` when the call began. Give the swapchain
    /// acquire wait to the first graphics submission (`SubmitFlags::PresentWaitOnly`) and the render-finished signal and the frame's fence to the last
    /// (`SubmitFlags::PresentSignalOnly`).
    struct RenderGraphMultiQueue {
        RenderGraphQueueSync *sync = nullptr;
        vector<RenderGraphQueueSubmission> submissions;
        /// Passes that ran on the compute queue (after the call; 0 when the frame did not split).
        u32 async_compute_passes = 0;
        /// Values `sync` was advanced to by the call; when a split frame cannot be submitted completely, signal both semaphores up to them so nothing waits forever.
        bool advanced_sync = false;
    };

    class RenderGraph {
      public:


        enum class PassKind : u8 {
            Render,
            Blit,
            Compute,
            Copy,
        };

        struct OrderedPass {
            PassKind kind = PassKind::Render;
            u32 index = 0;
        };


        struct CompiledPlan {
            vector<OrderedPass> order;


            vector<u32> levels;
        };

        using CompileResult = expected<CompiledPlan, RenderGraphCompileError>;


        struct GpuPassTiming {
            UString label;
            u32 begin_query_index = 0;
            u32 end_query_index = 0;
        };


        struct CpuPassTiming {
            UString label;
            f64 duration_ms = 0.0;
        };

        /// Imports texture using the supplied arguments and current state.
        ///
        /// @param desc Description of the resource or operation to perform.
        ///
        /// @return Returns the value produced by the operation.
        /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
        [[nodiscard]] RenderGraphTextureHandle import_texture(const RenderGraphImportedTextureDesc &desc);

        /// Imports buffer using the supplied arguments and current state.
        ///
        /// @param desc Description of the resource or operation to perform.
        ///
        /// @return Returns the value produced by the operation.
        /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
        [[nodiscard]] RenderGraphBufferHandle import_buffer(const RenderGraphImportedBufferDesc &desc);

        /// Creates a texture from the supplied parameters.
        ///
        /// @param desc Description of the resource or operation to perform.
        ///
        /// @return Returns the value produced by the operation.
        /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
        [[nodiscard]] RenderGraphTextureHandle create_texture(const RenderGraphTextureDesc &desc);

        /// Adds render pass using the supplied arguments and current state.
        ///
        /// @param label `label` value used by the operation.
        ///
        /// @return Returns a reference to the requested state; the reference is tied to the lifetime of its owning object.
        /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
        [[nodiscard]] RenderGraphRenderPassBuilder &add_render_pass(const ustr &label);

        /// Adds compute pass using the supplied arguments and current state.
        ///
        /// @param label `label` value used by the operation.
        ///
        /// @return Returns a reference to the requested state; the reference is tied to the lifetime of its owning object.
        /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
        [[nodiscard]] RenderGraphComputePassBuilder &add_compute_pass(const ustr &label);

        /// Adds blit pass using the supplied arguments and current state.
        ///
        /// @param desc Description of the resource or operation to perform.
        ///
        /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
        void add_blit_pass(const RenderGraphBlitDesc &desc);

        /// Adds copy pass using the supplied arguments and current state.
        ///
        /// @param desc Description of the resource or operation to perform.
        ///
        /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
        void add_copy_pass(const RenderGraphCopyDesc &desc);


        /// Marks output using the supplied arguments and current state.
        ///
        /// @param texture Texture used or affected by the operation.
        ///
        /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
        void mark_output(RenderGraphTextureHandle texture);

        /// Performs the texture access operation for `RenderGraph` using the supplied arguments.
        ///
        /// @param handle Handle identifying the target object or resource.
        ///
        /// @return Returns the value produced by the operation.
        /// @note This function does not throw exceptions.
        [[nodiscard]] RenderGraphTextureAccess texture_access(RenderGraphTextureHandle handle) const noexcept;
        /// `texture_access` for view `view_index` of a multi-view frame: for a texture with one layer per view, `default_view` is the single-layer 2D view of that
        /// layer; any other texture is returned as `texture_access(handle)` does.
        [[nodiscard]] RenderGraphTextureAccess texture_access(RenderGraphTextureHandle handle, u32 view_index) const noexcept;

        /// How many views the frame has (1..4; default 1). Set it before the passes that use views run (they are declared at any time, executed after). `reset()`
        /// returns it to 1, so a frame states its views every time.
        void set_view_count(u32 count) noexcept { view_count_ = count == 0 ? 1u : count; }
        [[nodiscard]] u32 view_count() const noexcept { return view_count_; }
        /// The size a texture was declared (created or imported) with; usable while passes are still being declared,
        /// unlike `texture_access`. Zero for an unknown handle.
        [[nodiscard]] RHI::Extent3D texture_extent(RenderGraphTextureHandle handle) const noexcept;
        /// The format a texture was declared with; `Undefined` for an unknown handle.
        [[nodiscard]] RHI::Format texture_format(RenderGraphTextureHandle handle) const noexcept;
        /// For backends whose render-target and depth layouts belong to the direct queue (D3D12's enhanced barriers): a texture with attachment usage
        /// may be in such a layout, and a barrier on the compute queue cannot leave it, so passes touching one stay on the graphics queue. Vulkan has
        /// no such rule. Off by default.
        void set_async_compute_needs_universal_layouts(bool enabled) noexcept { async_needs_universal_layouts_ = enabled; }
        /// Whether `execute_parallel` may move compute passes that asked for it to the async compute queue (`set_async_compute`).
        [[nodiscard]] bool async_compute_enabled() const noexcept { return async_compute_enabled_; }
        /// Performs the buffer access operation for `RenderGraph` using the supplied arguments.
        ///
        /// @param handle Handle identifying the target object or resource.
        ///
        /// @return Returns the value produced by the operation.
        /// @note This function does not throw exceptions.
        [[nodiscard]] RenderGraphBufferAccess buffer_access(RenderGraphBufferHandle handle) const noexcept;


        /// Compiles the supplied source or pipeline state.
        ///
        /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        /// @note Error/status alternatives explicitly produced by this implementation include `RenderGraphCompileErrorCode::UnknownTextureHandle`, `RenderGraphCompileErrorCode::UnknownBufferHandle`, `RenderGraphCompileErrorCode::InvalidBufferAccess`, `RenderGraphCompileErrorCode::IncompatibleTextureCopy`, `RenderGraphCompileErrorCode::MissingProducer`.
        [[nodiscard]] CompileResult compile() const;

        /// One pass of the compiled schedule: its label and the execution level it lands on. Passes on the same level have no
        /// dependency on each other (no shared resource where one writes) and are recorded in parallel; a pass on level N waits for what it
        /// reads from lower levels. Diagnostics and tests: it shows what the graph found independent.
        struct PassExecutionInfo {
            UString label;
            u32 level = 0;
        };
        /// The compiled schedule of the passes declared so far, in execution order, with each pass's level. Empty when compiling fails.
        [[nodiscard]] vector<PassExecutionInfo> execution_plan() const;


        /// Executes the requested work.
        ///
        /// @param device Device used or affected by the operation.
        /// @param encoder `encoder` value used by the operation.
        /// @param timestamp_query_set `timestamp_query_set` value used by the operation.
        /// @param out_pass_timings `out_pass_timings` value used by the operation.
        /// @param out_cpu_pass_timings `out_cpu_pass_timings` value used by the operation.
        ///
        /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        /// @note Error/status alternatives explicitly produced by this implementation include `GraphicsBackendErrorCode::OperationFailed`.
        [[nodiscard]] Core::RendererResult execute(RHI::RhiDevice &device, RHI::CommandEncoder &encoder,
                                                    RHI::QuerySetHandle timestamp_query_set = {},
                                                    vector<GpuPassTiming> *out_pass_timings = nullptr,
                                                    vector<CpuPassTiming> *out_cpu_pass_timings = nullptr);


        /// Executes parallel.
        ///
        /// @param device Device used or affected by the operation.
        /// @param primary_encoder `primary_encoder` value used by the operation.
        /// @param queue Queue used or affected by the operation.
        /// @param out_command_buffers Buffer used or affected by the operation.
        /// @param timestamp_query_set `timestamp_query_set` value used by the operation.
        /// @param out_pass_timings `out_pass_timings` value used by the operation.
        /// @param out_cpu_pass_timings `out_cpu_pass_timings` value used by the operation.
        ///
        /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        /// @note Error/status alternatives explicitly produced by this implementation include `GraphicsBackendErrorCode::OperationFailed`.
        [[nodiscard]] Core::RendererResult execute_parallel(RHI::RhiDevice &device,
                                                             unique_ptr<RHI::CommandEncoder> primary_encoder,
                                                             RHI::QueueLane queue,
                                                             vector<RHI::CommandBufferHandle> &out_command_buffers,
                                                             RHI::QuerySetHandle timestamp_query_set = {},
                                                             vector<GpuPassTiming> *out_pass_timings = nullptr,
                                                             vector<CpuPassTiming> *out_cpu_pass_timings = nullptr,
                                                             RenderGraphMultiQueue *multi_queue = nullptr);

        /// Lets compute passes that asked for it (`RenderGraphComputePassBuilder::set_async_compute`) be planned onto the async compute queue by
        /// `execute_parallel` when it is given a `RenderGraphMultiQueue`. Off by default; it also changes the pass order (the passes the async work
        /// needs go first, so graphics work that does not depend on it can run beside it), so it stays off when nothing asked for async compute.
        void set_async_compute(bool enabled) noexcept { async_compute_enabled_ = enabled; }

        /// What one declared pass reads and writes, in declaration order across all pass kinds: for tools that learn a feature's real dependencies
        /// (the node graph's engine feature contracts) from the passes it declared.
        struct DeclaredPassAccess {
            UString label;
            vector<RenderGraphTextureHandle> texture_reads, texture_writes;
            vector<RenderGraphBufferHandle> buffer_reads, buffer_writes;
        };
        [[nodiscard]] usize declared_pass_count() const noexcept { return ordered_passes_.size(); }
        [[nodiscard]] DeclaredPassAccess declared_pass(usize declaration_index) const;

        /// Destroys the transient resources identified by the supplied parameters.
        ///
        /// @param device Device used or affected by the operation.
        ///
        /// @note This function does not throw exceptions.
        void destroy_transient_resources(RHI::RhiDevice &device) noexcept;
        /// Lets transient textures of *different* formats and sizes share device memory (`RhiDevice::create_memory_heap`): slots whose whole use
        /// (first to last pass) does not overlap are placed on one heap, each handed over with a barrier from everything before it. Off by default;
        /// a device without placed memory silently allocates separately. Only for graphs that free their transients with
        /// `destroy_transient_resources` (the frame's deferred `take_transient_resources` path does not know about heaps).
        void set_placed_aliasing(bool enabled) noexcept { placed_aliasing_ = enabled; }
        /// Why this graph cannot be recorded on `queue` (empty when it can): render passes and blits are only valid on a graphics queue, compute
        /// passes need one that can compute. Submitting such a graph elsewhere does not fail cleanly, it hangs or resets the GPU, so callers that
        /// record a graph on a non-graphics queue check this first.
        [[nodiscard]] std::string unsupported_on_queue(RHI::QueueClass queue) const;
        /// Heaps the last `execute*` placed transient textures on (0 when none were shared).
        [[nodiscard]] usize placed_heap_count() const noexcept { return placed_heaps_.size(); }
        /// Transient slots created on a shared heap in the last execution.
        [[nodiscard]] usize placed_slot_count() const noexcept;


        /// Performs the take transient resources operation for `RenderGraph` using the supplied arguments.
        ///
        /// @param textures Texture used or affected by the operation.
        /// @param views `views` value used by the operation.
        ///
        /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
        void take_transient_resources(vector<RHI::TextureHandle> &textures,
                                      vector<RHI::TextureViewHandle> &views);

        /// Resets the object to its baseline state.
        ///
        /// @note This function does not throw exceptions.
        void reset() noexcept;


        struct TextureLifetime {
            i32 first_use = -1;
            i32 last_use = -1;
        };
        /// Computes transient lifetimes using the supplied arguments and current state.
        ///
        /// @param execution_order `execution_order` value used by the operation.
        ///
        /// @return Returns the value produced by the operation.
        /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
        [[nodiscard]] vector<TextureLifetime> compute_transient_lifetimes(const vector<OrderedPass> &execution_order) const;


        /// Computes execution levels using the supplied arguments and current state.
        ///
        /// @param execution_order `execution_order` value used by the operation.
        ///
        /// @return Returns the value produced by the operation.
        /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
        [[nodiscard]] vector<u32> compute_execution_levels(const vector<OrderedPass> &execution_order) const;

      private:


        struct TextureState {
            RHI::TextureLayout layout = RHI::TextureLayout::Undefined;
            RHI::PipelineStage stage = RHI::PipelineStage::None;
            RHI::AccessFlags access = RHI::AccessFlags::None;
        };

        struct PhysicalSlot {
            RHI::TextureHandle texture{};
            RHI::TextureViewHandle default_view{};
            /// For a transient 2D array texture: one single-layer 2D view per layer (what per-view passes see).
            vector<RHI::TextureViewHandle> layer_views;
            vector<TextureState> mip_states;
            bool owns_resource = false;
            /// Created on a memory heap that other slots (with later, non-overlapping use) share.
            bool placed = false;
        };


        struct BufferRecord {
            RenderGraphImportedBufferDesc imported{};
            RHI::PipelineStage stage = RHI::PipelineStage::None;
            RHI::AccessFlags access = RHI::AccessFlags::None;
            UString label;
        };

        struct TextureRecord {
            RenderGraphImportedTextureDesc imported{};
            RenderGraphTextureDesc transient{};
            bool is_transient = false;


            u32 physical_slot = ~0u;
            RHI::Format format = RHI::Format::Undefined;
            RHI::Extent3D extent{};
            u32 mip_levels = 1;
            RHI::SampleCount samples = RHI::SampleCount::X1;
            RHI::TextureUsage usage = RHI::TextureUsage::None;
            RHI::TextureLayout final_layout = RHI::TextureLayout::Undefined;
            RHI::PipelineStage final_stage = RHI::PipelineStage::None;
            RHI::AccessFlags final_access = RHI::AccessFlags::None;
            /// A transient texture that passes on both the graphics and the compute queue touch: created shared between the two families.
            bool shared_across_queues = false;
            UString label;
        };

        /// Performs the texture record operation for `RenderGraph` using the supplied arguments.
        ///
        /// @param handle Handle identifying the target object or resource.
        ///
        /// @return Returns a pointer to the requested object/resource, or `nullptr` when it is unavailable.
        /// @note Absence is represented by a null pointer rather than an exception.
        /// @note This function does not throw exceptions.
        [[nodiscard]] TextureRecord *texture_record(RenderGraphTextureHandle handle) noexcept;

        /// Performs the texture record operation for `RenderGraph` using the supplied arguments.
        ///
        /// @param handle Handle identifying the target object or resource.
        ///
        /// @return Returns a pointer to the requested object/resource, or `nullptr` when it is unavailable.
        /// @note Absence is represented by a null pointer rather than an exception.
        /// @note This function does not throw exceptions.
        [[nodiscard]] const TextureRecord *texture_record(RenderGraphTextureHandle handle) const noexcept;

        /// Resolves the physical slot associated with the supplied key, handle, or resource.
        ///
        /// @param handle Handle identifying the target object or resource.
        ///
        /// @return Returns a pointer to the requested object/resource, or `nullptr` when it is unavailable.
        /// @note Absence is represented by a null pointer rather than an exception.
        /// @note This function does not throw exceptions.
        [[nodiscard]] PhysicalSlot *physical_slot_for(RenderGraphTextureHandle handle) noexcept;

        /// Resolves the physical slot associated with the supplied key, handle, or resource.
        ///
        /// @param handle Handle identifying the target object or resource.
        ///
        /// @return Returns a pointer to the requested object/resource, or `nullptr` when it is unavailable.
        /// @note Absence is represented by a null pointer rather than an exception.
        /// @note This function does not throw exceptions.
        [[nodiscard]] const PhysicalSlot *physical_slot_for(RenderGraphTextureHandle handle) const noexcept;

        /// Performs the buffer record operation for `RenderGraph` using the supplied arguments.
        ///
        /// @param handle Handle identifying the target object or resource.
        ///
        /// @return Returns a pointer to the requested object/resource, or `nullptr` when it is unavailable.
        /// @note Absence is represented by a null pointer rather than an exception.
        /// @note This function does not throw exceptions.
        [[nodiscard]] BufferRecord *buffer_record(RenderGraphBufferHandle handle) noexcept;
        /// Performs the buffer record operation for `RenderGraph` using the supplied arguments.
        ///
        /// @param handle Handle identifying the target object or resource.
        ///
        /// @return Returns a pointer to the requested object/resource, or `nullptr` when it is unavailable.
        /// @note Absence is represented by a null pointer rather than an exception.
        /// @note This function does not throw exceptions.
        [[nodiscard]] const BufferRecord *buffer_record(RenderGraphBufferHandle handle) const noexcept;

        /// Performs the transition buffer operation for `RenderGraph` using the supplied arguments.
        ///
        /// @param encoder `encoder` value used by the operation.
        /// @param access `access` value used by the operation.
        ///
        /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        /// @note Error/status alternatives explicitly produced by this implementation include `GraphicsBackendErrorCode::OperationFailed`.
        [[nodiscard]] Core::RendererResult transition_buffer(RHI::CommandEncoder &encoder,
                                                             const RenderGraphBufferAccessDesc &access);

        /// Performs the transition texture operation for `RenderGraph` using the supplied arguments.
        ///
        /// @param encoder `encoder` value used by the operation.
        /// @param handle Handle identifying the target object or resource.
        /// @param next_layout `next_layout` value used by the operation.
        /// @param next_stage `next_stage` value used by the operation.
        /// @param next_access `next_access` value used by the operation.
        /// @param subresources `subresources` value used by the operation.
        ///
        /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        /// @note Error/status alternatives explicitly produced by this implementation include `GraphicsBackendErrorCode::OperationFailed`.
        [[nodiscard]] Core::RendererResult transition_texture(RHI::CommandEncoder &encoder,
                                                              RenderGraphTextureHandle handle,
                                                              RHI::TextureLayout next_layout,
                                                              RHI::PipelineStage next_stage,
                                                              RHI::AccessFlags next_access,
                                                              RHI::TextureSubresourceRange subresources = {});


        /// Executes one pass.
        ///
        /// @param encoder `encoder` value used by the operation.
        /// @param ordered `ordered` value used by the operation.
        /// @param begin_query_index Zero-based index of the target element or entry.
        /// @param timestamp_query_set `timestamp_query_set` value used by the operation.
        /// @param timing_enabled `timing_enabled` value used by the operation.
        /// @param cpu_timing_enabled `cpu_timing_enabled` value used by the operation.
        /// @param out_gpu_timing `out_gpu_timing` value used by the operation.
        /// @param out_cpu_timing `out_cpu_timing` value used by the operation.
        ///
        /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        [[nodiscard]] Core::RendererResult execute_one_pass(RHI::CommandEncoder &encoder, const OrderedPass &ordered,
                                                             u32 begin_query_index, RHI::QuerySetHandle timestamp_query_set,
                                                             bool timing_enabled, bool cpu_timing_enabled,
                                                             GpuPassTiming *out_gpu_timing, CpuPassTiming *out_cpu_timing);

        /// Executes render pass.
        ///
        /// @param encoder `encoder` value used by the operation.
        /// @param pass Render-pass encoder that receives the draw commands.
        ///
        /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        /// @note Error/status alternatives explicitly produced by this implementation include `GraphicsBackendErrorCode::OperationFailed`.
        [[nodiscard]] Core::RendererResult execute_render_pass(RHI::CommandEncoder &encoder,
                                                               RenderGraphRenderPassBuilder &pass);

        /// Returns a copy or derived value with debug group applied.
        ///
        /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        template <typename Fn>
        [[nodiscard]] Core::RendererResult with_debug_group(RHI::CommandEncoder &encoder, const UString &label, Fn &&fn) {
            if (!label.empty()) {
                encoder.push_debug_group(label.c_str());
            }
            Core::RendererResult result = fn();
            if (!label.empty()) {
                encoder.pop_debug_group();
            }
            return result;
        }

        /// Executes blit pass.
        ///
        /// @param encoder `encoder` value used by the operation.
        /// @param pass Render-pass encoder that receives the draw commands.
        ///
        /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        /// @note Error/status alternatives explicitly produced by this implementation include `GraphicsBackendErrorCode::OperationFailed`.
        [[nodiscard]] Core::RendererResult execute_blit_pass(RHI::CommandEncoder &encoder, const RenderGraphBlitDesc &pass);

        /// Executes compute pass.
        ///
        /// @param encoder `encoder` value used by the operation.
        /// @param pass Render-pass encoder that receives the draw commands.
        ///
        /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        /// @note Error/status alternatives explicitly produced by this implementation include `GraphicsBackendErrorCode::OperationFailed`.
        [[nodiscard]] Core::RendererResult execute_compute_pass(RHI::CommandEncoder &encoder,
                                                                RenderGraphComputePassBuilder &pass);

        /// Executes copy pass.
        ///
        /// @param encoder `encoder` value used by the operation.
        /// @param pass Render-pass encoder that receives the draw commands.
        ///
        /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        /// @note Error/status alternatives explicitly produced by this implementation include `GraphicsBackendErrorCode::OperationFailed`.
        [[nodiscard]] Core::RendererResult execute_copy_pass(RHI::CommandEncoder &encoder, const RenderGraphCopyDesc &pass);


        /// Creates a transient resources from the supplied parameters.
        ///
        /// @param device Device used or affected by the operation.
        /// @param execution_order `execution_order` value used by the operation.
        ///
        /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        /// @note Error/status alternatives explicitly produced by this implementation include `GraphicsBackendErrorCode::OperationFailed`.
        [[nodiscard]] Core::RendererResult create_transient_resources(RHI::RhiDevice &device,
                                                                      const vector<OrderedPass> &execution_order);

        /// Performs the transition to final states operation for `RenderGraph` using the supplied arguments.
        ///
        /// @param encoder `encoder` value used by the operation.
        ///
        /// @return Returns the successful result/status when the operation completes; the type-specific error state describes a failure.
        /// @note Normal failures are returned through the type-specific error/status state; invalid input/state and underlying backend or resource failures are reported there when detected.
        [[nodiscard]] Core::RendererResult transition_to_final_states(RHI::CommandEncoder &encoder);


        struct PassUsage {
            vector<RenderGraphTextureHandle> writes;
            vector<RenderGraphTextureHandle> reads;
            vector<RenderGraphBufferHandle> buffer_writes;
            vector<RenderGraphBufferHandle> buffer_reads;
            bool always_live = false;
            /// The pass's pure texture reads (sampled, not also written) may run at the same level as another pass's reads of the same
            /// texture: read-after-read is not a hazard, and `execute_parallel` puts the shared texture in its read layout first. Only
            /// render passes (whose reads are all `sampled_texture_reads_`) set it; any other pass keeps the conservative ordering.
            bool shareable_reads = false;
        };
        /// Performs the pass usage of operation for `RenderGraph` using the supplied arguments.
        ///
        /// @param pass Render-pass encoder that receives the draw commands.
        ///
        /// @return Returns the value produced by the operation.
        /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
        [[nodiscard]] static PassUsage pass_usage_of(const RenderGraphRenderPassBuilder &pass);
        /// Performs the pass usage of operation for `RenderGraph` using the supplied arguments.
        ///
        /// @param pass Render-pass encoder that receives the draw commands.
        ///
        /// @return Returns the value produced by the operation.
        /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
        [[nodiscard]] static PassUsage pass_usage_of(const RenderGraphBlitDesc &pass);
        /// Performs the pass usage of operation for `RenderGraph` using the supplied arguments.
        ///
        /// @param pass Render-pass encoder that receives the draw commands.
        ///
        /// @return Returns the value produced by the operation.
        /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
        [[nodiscard]] static PassUsage pass_usage_of(const RenderGraphComputePassBuilder &pass);
        /// Performs the pass usage of operation for `RenderGraph` using the supplied arguments.
        ///
        /// @param pass Render-pass encoder that receives the draw commands.
        ///
        /// @return Returns the value produced by the operation.
        /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
        [[nodiscard]] static PassUsage pass_usage_of(const RenderGraphCopyDesc &pass);
        /// Performs the usage of ordered operation for `RenderGraph` using the supplied arguments.
        ///
        /// @param ordered `ordered` value used by the operation.
        ///
        /// @return Returns the value produced by the operation.
        /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
        [[nodiscard]] PassUsage usage_of_ordered(const OrderedPass &ordered) const;


        /// Computes levels from usage using the supplied arguments and current state.
        ///
        /// @param usage_by_position `usage_by_position` value used by the operation.
        ///
        /// @return Returns the value produced by the operation.
        /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
        /// `deps`, when given, receives for each position the earlier positions it has to run after (the same hazards that decide the levels).
        [[nodiscard]] vector<u32> compute_levels_from_usage(const vector<PassUsage> &usage_by_position, vector<vector<u32>> *deps = nullptr) const;
        /// Whether a compute pass may run on the async compute queue as far as its own declaration goes (asked for it, no raw encoder, every texture it touches is
        /// transient or imported as `concurrent_queues`).
        [[nodiscard]] bool can_run_async(const OrderedPass &ordered, const PassUsage &usage) const;
        /// Which queue (0 graphics, 1 compute) each pass of `order` runs on; all zero when no pass should leave the graphics queue.
        [[nodiscard]] vector<u8> plan_async_queues(const vector<OrderedPass> &order, const vector<PassUsage> &usage) const;

        // The steps `compile` runs, in order (defined in RenderGraph.cpp).
        using CompileFailure = std::optional<RenderGraphCompileError>;
        /// Every texture and buffer the outputs and passes name was created or imported by this graph.
        [[nodiscard]] CompileFailure check_handles_exist(const vector<PassUsage> &usage) const;
        /// One declared buffer access has a valid range, stages, and read/write flags.
        [[nodiscard]] CompileFailure check_buffer_access(const RenderGraphBufferAccessDesc &access) const;
        /// Every buffer access the render and compute passes declare is valid.
        [[nodiscard]] CompileFailure check_buffer_accesses() const;
        /// Every exact-copy pass is between compatible, distinct textures.
        [[nodiscard]] CompileFailure check_copies() const;
        /// For each pass, the earlier passes it must run after (last writers of what it reads or overwrites).
        [[nodiscard]] expected<vector<vector<u32>>, RenderGraphCompileError> find_dependencies(const vector<PassUsage> &usage) const;
        /// The passes that write a graph output or are always live, and everything they depend on.
        [[nodiscard]] vector<bool> find_live_passes(const vector<PassUsage> &usage, const vector<vector<u32>> &depends_on) const;
        /// The live passes in dependency order (lowest declared index first), with their levels.
        [[nodiscard]] CompiledPlan order_live_passes(vector<PassUsage> usage, const vector<vector<u32>> &depends_on, const vector<bool> &live) const;

        vector<TextureRecord> textures_;
        u32 view_count_ = 1;
        vector<PhysicalSlot> physical_slots_;
        vector<RHI::MemoryHeapHandle> placed_heaps_;
        bool placed_aliasing_ = false;
        vector<BufferRecord> buffers_;


        vector<OrderedPass> ordered_passes_;
        vector<RenderGraphRenderPassBuilder> render_passes_;
        vector<RenderGraphBlitDesc> blit_passes_;
        vector<RenderGraphComputePassBuilder> compute_passes_;
        vector<RenderGraphCopyDesc> copy_passes_;
        vector<RenderGraphTextureHandle> outputs_;
        bool async_compute_enabled_ = false;
        bool async_needs_universal_layouts_ = false;
    };


} // namespace SFT::Renderer
