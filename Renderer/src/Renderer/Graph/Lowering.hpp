#pragma once

// The default ExecutionBackend: lowers a snapshot onto the renderer's RenderGraph and the RHI (plans/render-graph-v2.md section 11).
//
// Each node's `execute` is handed a `LoweringContext` through `ExecuteContext::backend`. A node declares what it needs into `context.graph` (render,
// compute, blit and copy passes over this execution's textures and buffers) exactly as the engine's own frame features do; the existing RenderGraph
// then orders the passes, inserts the barriers, aliases transient textures and records them (in parallel where independent).
//
// Queues: when the device has an async compute (or transfer) queue, the plan's queue assignment is honoured. The ordered nodes are cut into
// *segments* of consecutive nodes that share a queue; each segment is lowered into a RenderGraph of its own and recorded for its queue. Resources
// touched by more than one segment live in pooled allocations created with concurrent queue sharing, imported into every segment's graph, and the
// segments are chained with one timeline semaphore per queue (a segment waits for the segments of other queues it depends on). Independent
// segments on different queues therefore overlap on the GPU. With only a graphics queue there is a single segment and nothing changes.

#include <Renderer/Graph/ResourcePool.hpp>
#include <Renderer/Graph/Scheduler.hpp>
#include <Renderer/RenderGraph.hpp>

#include <set>

namespace SFT::Renderer {
    struct FrameBuildContext;
    class Renderer;
}

namespace SFT::Renderer::Graph {

    /// What the device can do, in the vocabulary the compiler reads: async compute and transfer queues, and the named features
    /// ("ray_tracing", "ray_query", "acceleration_structures", "mesh_shaders", "task_shaders", "bindless", "variable_rate_shading", "multiview",
    /// "sparse_binding", "timeline_semaphores").
    [[nodiscard]] Capabilities capabilities_from_device(const RHI::RhiDevice &device);

    /// An RHI texture the graph can use: allocated by the backend or imported from the application.
    struct GpuTexture {
        RHI::TextureHandle texture{};
        RHI::TextureViewHandle view{};
        RHI::Format format = RHI::Format::Undefined;
        RHI::Extent3D extent{};
        u32 mip_levels = 1;
        RHI::SampleCount samples = RHI::SampleCount::X1;
        RHI::TextureUsage usage = RHI::TextureUsage::None;
        /// The contents are meaningful (an imported texture the application already wrote); otherwise the first use may discard them.
        bool has_contents = false;
    };

    /// Creates RHI textures and buffers for the pool; also records the application's imports so they can be named like pooled handles.
    class RhiResourceAllocator final : public ResourceAllocator {
      public:
        /// `concurrent_queues`: create textures shared between the graphics and compute queues, so segments on different queues can use them
        /// without ownership transfers.
        explicit RhiResourceAllocator(RHI::RhiDevice &device, bool concurrent_queues = false) : device_(&device), concurrent_(concurrent_queues) {}
        ~RhiResourceAllocator() override;

        [[nodiscard]] std::expected<u64, std::string> allocate(const ResourceDesc &desc) override;
        void release(u64 handle) override;

        /// Registers a texture the application owns; returns the pool-style handle value (never destroyed by the graph).
        u64 register_external_texture(const GpuTexture &texture);
        u64 register_external_buffer(RHI::BufferHandle buffer, u64 size);
        [[nodiscard]] std::optional<GpuTexture> texture(u64 handle) const;
        /// The buffer behind a buffer allocation, or the small ordering token buffer of an acceleration structure.
        [[nodiscard]] RHI::BufferHandle buffer(u64 handle) const;
        [[nodiscard]] RHI::AccelerationStructureHandle acceleration_structure(u64 handle) const;
        void mark_has_contents(u64 handle);

      private:
        struct Item {
            GpuTexture texture;
            RHI::BufferHandle buffer{};
            u64 buffer_size = 0;
            bool is_buffer = false;
            bool external = false;
            /// An acceleration structure: `buffer` is a token the RenderGraph orders passes by (the structure itself is not a graph resource).
            RHI::AccelerationStructureHandle structure{};
            bool is_structure = false;
        };
        RHI::RhiDevice *device_;
        bool concurrent_ = false;
        mutable Async::Mutex<std::map<u64, Item>> items_;
        std::atomic<u64> next_{1};
    };

    /// What a node sees while it declares its passes: the RenderGraph being built and the graph-side handles of its pins' resources.
    class LoweringContext {
      public:
        RenderGraph &graph;
        RHI::RhiDevice &device;
        /// Set when the nodes are being lowered into an engine frame (see FrameHost.hpp): the frame's renderer, blackboard, camera and so on.
        FrameBuildContext *frame = nullptr;
        /// The renderer, for nodes that use its services (compute kernels, draw items): the frame's renderer inside a frame, the one given to the
        /// backend (`RenderGraphBackendConfig::renderer`) otherwise; null when there is none.
        Renderer *renderer = nullptr;
        /// In a frame: makes a graph texture the frame's texture of that name for everything after the graph feature (`scene_color` replaces the
        /// scene color the tone mapper reads). Set by the frame host; empty elsewhere.
        std::function<bool(const std::string &name, RenderGraphTextureHandle texture)> publish;

        LoweringContext(RenderGraph &g, RHI::RhiDevice &d) : graph(g), device(d) {}

        /// Hands per-execution objects a node created (bind groups, buffers) to the backend, which destroys them when the GPU finished this
        /// execution. Safe to call from pass callbacks recording in parallel.
        void adopt(RHI::BindGroupHandle group);
        void adopt(std::vector<RHI::BindGroupHandle> &&groups);
        void adopt(RHI::BufferHandle buffer);
        /// Destroys everything adopted so far.
        void destroy_adopted() noexcept;

        /// The graph texture behind a pin (`history_age` 0 is this execution's; N reads the copy from N executions ago).
        [[nodiscard]] RenderGraphTextureHandle texture(const ExecuteContext &context, std::string_view pin) const;
        [[nodiscard]] RenderGraphBufferHandle buffer(const ExecuteContext &context, std::string_view pin) const;
        /// Binds a graph texture/buffer to a resource whose producer creates it while running (`ResourceDesc::late_bound`); nodes after it see it
        /// through their pins like any other. `resource` is `ResolvedPin::resource`.
        void bind_texture(u32 resource, RenderGraphTextureHandle texture);
        void bind_buffer(u32 resource, RenderGraphBufferHandle buffer);
        /// The acceleration structure behind a pin of type "acceleration_structure". Passes that build or read it declare access to
        /// `buffer(context, pin)` (an ordering token with the same lifetime) so the RenderGraph orders them; the data itself is synchronised with a
        /// global barrier recorded by the pass (see `rt.blas_build`).
        [[nodiscard]] RHI::AccelerationStructureHandle acceleration_structure(const ExecuteContext &context, std::string_view pin) const;
        /// A label for a pass of this node: the node's path, plus `/suffix`. Pass timings are reported under these labels.
        [[nodiscard]] static UString label(const ExecuteContext &context, std::string_view suffix = {});

        struct DeclareOptions {
            RhiResourceAllocator *allocator = nullptr;
            /// Allocations the binder made for this execution (persistent, history, exported, shared, alias-forbidden resources).
            const ExecutionResources *bound = nullptr;
            /// Resources the RenderGraph itself allocates and aliases (transient textures used by a single graph).
            std::function<bool(const PlannedResource &)> graph_owned;
            /// Resources that already are graph textures (the frame's scene color, ...), by resource.
            std::function<std::optional<RenderGraphTextureHandle>(const PlannedResource &)> external;
        };
        /// Declares the textures and buffers the given nodes touch into `graph` and records the pin -> handle tables.
        [[nodiscard]] std::expected<void, std::string> declare(const GraphSnapshot &snapshot, std::span<const u32> nodes, const DeclareOptions &options);

      private:
        friend class RenderGraphBackend;
        /// Per snapshot resource, per history age.
        std::vector<std::vector<RenderGraphTextureHandle>> textures_;
        std::vector<std::vector<RenderGraphBufferHandle>> buffers_;
        std::vector<RHI::AccelerationStructureHandle> structures_;
        Async::Mutex<std::vector<RHI::BindGroupHandle>> adopted_groups_;
        Async::Mutex<std::vector<RHI::BufferHandle>> adopted_buffers_;
    };

    struct PassTiming {
        std::string label;
        f64 cpu_ms = 0.0;
        /// GPU time of the pass (timestamps); 0 until the execution finished on the GPU, or when timestamps are off/unsupported.
        f64 gpu_ms = 0.0;
    };

    struct RenderGraphBackendConfig {
        /// Frames a pooled allocation stays idle before it is freed.
        u32 idle_frames = 3;
        /// Write a GPU timestamp pair around every pass and report `PassTiming::gpu_ms` once the execution completes.
        bool gpu_timestamps = false;
        /// Overrides what the device reports (tests, forcing a single queue). When unset the backend asks the device.
        std::optional<Capabilities> capabilities;
        /// Lets nodes use the renderer's services outside a frame (`LoweringContext::renderer`).
        Renderer *renderer = nullptr;
        /// Lets graph-owned transient textures of different formats and sizes share device memory when their use does not overlap
        /// (`RenderGraph::set_placed_aliasing`). Off by default; a device without placed memory allocates them separately.
        bool placed_aliasing = false;
    };

    class RenderGraphBackend final : public ExecutionBackend {
      public:
        explicit RenderGraphBackend(RHI::RhiDevice &device, RenderGraphBackendConfig config = {});
        ~RenderGraphBackend() override;

        [[nodiscard]] Capabilities capabilities() const override { return capabilities_; }
        [[nodiscard]] std::expected<Submission, std::string> submit(SubmitContext &context) override;
        void on_complete(const Submission &submission, std::function<void(std::expected<void, std::string>)> done) override;
        void device_lost() override;

        /// Makes an application texture available to nodes whose output pin is declared with `Lifetime::External` under this name.
        void import_texture(const std::string &name, const GpuTexture &texture);
        /// The same for a buffer (vertex data, a simulation buffer): the graph never destroys it.
        void import_buffer(const std::string &name, RHI::BufferHandle buffer, u64 size);
        /// The most recent export under `name` (an output pin with `exported = true`), valid until `release_export`.
        [[nodiscard]] std::optional<GpuTexture> exported_texture(const std::string &name) const;
        void release_export(const std::string &name);

        /// CPU recording time of every pass of the most recently submitted execution, labelled as the nodes labelled them.
        [[nodiscard]] std::vector<PassTiming> last_pass_timings() const;
        /// How many queue segments the last submission was cut into (1 = single queue).
        [[nodiscard]] u32 last_segment_count() const noexcept { return last_segments_.load(); }
        /// Memory heaps / transient textures placed on them in the most recently submitted execution (`RenderGraph::placed_heap_count`).
        [[nodiscard]] u32 last_placed_heap_count() const noexcept { return last_placed_heaps_.load(); }
        [[nodiscard]] u32 last_placed_texture_count() const noexcept { return last_placed_textures_.load(); }

        [[nodiscard]] RenderTargetPool &pool() noexcept { return pool_; }
        [[nodiscard]] RhiResourceAllocator &allocator() noexcept { return *allocator_; }

      private:
        struct Execution;
        RHI::RhiDevice *device_;
        RenderGraphBackendConfig config_;
        Capabilities capabilities_;
        std::shared_ptr<RhiResourceAllocator> allocator_;
        RenderTargetPool pool_;
        PersistentResources persistent_;
        /// Exported allocations by name, oldest first; they leave the pool and live until `release_export`.
        mutable Async::Mutex<std::map<std::string, std::vector<u64>>> exports_;
        mutable Async::Mutex<std::vector<PassTiming>> timings_;
        std::atomic<u32> watchers_{0};
        std::atomic<u64> frame_{0};
        std::atomic<u32> last_segments_{0};
        std::atomic<u32> last_placed_heaps_{0};
        std::atomic<u32> last_placed_textures_{0};
    };

} // namespace SFT::Renderer::Graph
