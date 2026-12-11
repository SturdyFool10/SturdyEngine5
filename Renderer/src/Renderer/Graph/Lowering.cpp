#include <Renderer/Graph/Lowering.hpp>

#include <array>
#include <chrono>
#include <thread>

namespace SFT::Renderer::Graph {

    namespace {

        // Imported resources are left in General with every stage and access: whoever touches them next (another segment, another queue, the next
        // frame) transitions from a state that already covers everything that could have happened to them.
        constexpr RHI::PipelineStage kStages = RHI::PipelineStage::AllCommands;
        constexpr RHI::AccessFlags kAccess = RHI::AccessFlags::MemoryRead | RHI::AccessFlags::MemoryWrite;

        /// Transient textures with no special requirements: the RenderGraph allocates and aliases these itself.
        [[nodiscard]] bool graph_owned(const PlannedResource &r) noexcept {
            return r.desc.kind == ResourceKind::Texture && r.desc.lifetime == Lifetime::Transient && r.desc.alias == AliasPolicy::Allowed && r.history_slots <= 1 && !r.exported;
        }

        [[nodiscard]] std::string to_std(const UString &s) { return std::string(s.cpp_string_view()); }

    } // namespace

    // ---- device capabilities ---------------------------------------------------------------------------------------------------------

    Capabilities capabilities_from_device(const RHI::RhiDevice &device) {
        Capabilities caps;
        const auto has = [&](RHI::Feature f) { return device.is_enabled(f); };
        const auto add = [&](bool on, const char *name) {
            if (on) caps.features.insert(name);
        };
        add(has(RHI::Feature::MeshShader), "mesh_shaders");
        add(has(RHI::Feature::TaskShader), "task_shaders");
        add(has(RHI::Feature::AccelerationStructures), "acceleration_structures");
        add(has(RHI::Feature::RayQuery), "ray_query");
        add(has(RHI::Feature::RayTracingPipeline), "ray_tracing_pipeline");
        add(has(RHI::Feature::AccelerationStructures) && (has(RHI::Feature::RayQuery) || has(RHI::Feature::RayTracingPipeline)), "ray_tracing");
        add(has(RHI::Feature::BindlessResources), "bindless");
        add(has(RHI::Feature::VariableRateShading), "variable_rate_shading");
        add(has(RHI::Feature::Multiview), "multiview");
        add(has(RHI::Feature::SparseBinding), "sparse_binding");
        add(has(RHI::Feature::TimelineSynchronization), "timeline_semaphores");
        caps.timeline_semaphores = has(RHI::Feature::TimelineSynchronization);
        for (const RHI::QueueInfo &q : device.queue_infos()) {
            if (q.lane_count == 0) continue;
            if (q.queue == RHI::QueueClass::Compute && (q.capabilities & RHI::QueueCapability::Compute) != RHI::QueueCapability::None && (q.dedicated || q.likely_parallel_with_graphics)) {
                caps.async_compute = true;
            }
            if (q.queue == RHI::QueueClass::Transfer && q.dedicated) caps.transfer_queue = true;
        }
        // Segments chain through timeline semaphores; without them everything stays on the graphics queue.
        if (!caps.timeline_semaphores) {
            caps.async_compute = false;
            caps.transfer_queue = false;
        }
        return caps;
    }

    // ---- allocator -------------------------------------------------------------------------------------------------------------------

    RhiResourceAllocator::~RhiResourceAllocator() {
        auto guard = items_.lock();
        for (auto &[handle, item] : *guard) {
            if (item.external) continue;
            if (item.is_structure) {
                device_->destroy_acceleration_structure(item.structure);
                device_->destroy_buffer(item.buffer);
            } else if (item.is_buffer) {
                device_->destroy_buffer(item.buffer);
            } else {
                if (item.texture.view) device_->destroy_texture_view(item.texture.view);
                if (item.texture.texture) device_->destroy_texture(item.texture.texture);
            }
        }
    }

    std::expected<u64, std::string> RhiResourceAllocator::allocate(const ResourceDesc &desc) {
        Item item;
        if (desc.kind == ResourceKind::Texture) {
            static constexpr std::array<RHI::QueueClass, 2> shared_queues{RHI::QueueClass::Graphics, RHI::QueueClass::Compute};
            const TextureResource &t = desc.texture;
            RHI::TextureDesc td;
            td.dimension = t.dimension;
            td.format = t.format;
            td.extent = t.extent;
            if (t.dimension != RHI::TextureDimension::Dim3D && t.layers > 1) td.extent.depth_or_layers = t.layers;
            td.mip_levels = std::max(1u, t.mip_levels);
            td.samples = t.samples;
            td.usage = t.usage | RHI::TextureUsage::TransferSrc;
            if (concurrent_) td.concurrent_queue_classes = std::span<const RHI::QueueClass>{shared_queues};
            td.label = desc.label.empty() ? "graph texture" : desc.label.c_str();
            auto texture = device_->create_texture(td);
            if (!texture) return std::unexpected(texture.error().message);
            RHI::TextureViewDesc vd;
            vd.texture = *texture;
            vd.view_type = t.dimension == RHI::TextureDimension::Dim3D ? RHI::TextureViewType::View3D : (t.layers > 1 ? RHI::TextureViewType::View2DArray : RHI::TextureViewType::View2D);
            vd.label = td.label;
            auto view = device_->create_texture_view(vd);
            if (!view) {
                device_->destroy_texture(*texture);
                return std::unexpected(view.error().message);
            }
            item.texture = GpuTexture{*texture, *view, td.format, td.extent, td.mip_levels, td.samples, td.usage, false};
        } else if (desc.kind == ResourceKind::Buffer) {
            RHI::BufferDesc bd;
            bd.size = std::max<u64>(desc.buffer.size, 4);
            bd.usage = desc.buffer.usage | RHI::BufferUsage::TransferSrc | RHI::BufferUsage::TransferDst;
            bd.memory = desc.buffer.host_readable ? RHI::MemoryLocation::HostReadback : RHI::MemoryLocation::DeviceLocal;
            bd.label = desc.label.empty() ? "graph buffer" : desc.label.c_str();
            auto buffer = device_->create_buffer(bd);
            if (!buffer) return std::unexpected(buffer.error().message);
            item.buffer = *buffer;
            item.buffer_size = bd.size;
            item.is_buffer = true;
        } else if (desc.kind == ResourceKind::AccelerationStructure) {
            if (!device_->is_enabled(RHI::Feature::AccelerationStructures)) return std::unexpected(std::string("this device has no acceleration structure support"));
            auto structure = device_->create_acceleration_structure(RHI::AccelerationStructureDesc{
                .type = desc.top_level ? RHI::AccelerationStructureType::TopLevel : RHI::AccelerationStructureType::BottomLevel,
                .size = desc.custom_bytes,
                .label = desc.label.empty() ? "graph acceleration structure" : desc.label.c_str()});
            if (!structure) return std::unexpected(structure.error().message);
            auto token = device_->create_buffer(RHI::BufferDesc{.size = 16, .usage = RHI::BufferUsage::Storage | RHI::BufferUsage::TransferDst, .memory = RHI::MemoryLocation::DeviceLocal, .label = "acceleration structure token"});
            if (!token) {
                device_->destroy_acceleration_structure(*structure);
                return std::unexpected(token.error().message);
            }
            item.structure = *structure;
            item.buffer = *token;
            item.buffer_size = 16;
            item.is_structure = true;
        } else {
            return std::unexpected(std::string("the RHI lowering cannot allocate a '") + desc.type + "' resource");
        }
        const u64 handle = next_.fetch_add(1);
        auto guard = items_.lock();
        (*guard)[handle] = item;
        return handle;
    }

    void RhiResourceAllocator::release(u64 handle) {
        Item item;
        {
            auto guard = items_.lock();
            const auto it = guard->find(handle);
            if (it == guard->end()) return;
            item = it->second;
            guard->erase(it);
        }
        if (item.external) return;
        if (item.is_structure) {
            device_->destroy_acceleration_structure(item.structure);
            device_->destroy_buffer(item.buffer);
        } else if (item.is_buffer) {
            device_->destroy_buffer(item.buffer);
        } else {
            if (item.texture.view) device_->destroy_texture_view(item.texture.view);
            if (item.texture.texture) device_->destroy_texture(item.texture.texture);
        }
    }

    u64 RhiResourceAllocator::register_external_texture(const GpuTexture &texture) {
        Item item;
        item.texture = texture;
        item.external = true;
        const u64 handle = next_.fetch_add(1);
        auto guard = items_.lock();
        (*guard)[handle] = item;
        return handle;
    }

    u64 RhiResourceAllocator::register_external_buffer(RHI::BufferHandle buffer, u64 size) {
        Item item;
        item.buffer = buffer;
        item.buffer_size = size;
        item.is_buffer = true;
        item.external = true;
        const u64 handle = next_.fetch_add(1);
        auto guard = items_.lock();
        (*guard)[handle] = item;
        return handle;
    }

    std::optional<GpuTexture> RhiResourceAllocator::texture(u64 handle) const {
        auto guard = items_.lock();
        const auto it = guard->find(handle);
        if (it == guard->end() || it->second.is_buffer || it->second.is_structure) return std::nullopt;
        return it->second.texture;
    }

    RHI::BufferHandle RhiResourceAllocator::buffer(u64 handle) const {
        auto guard = items_.lock();
        const auto it = guard->find(handle);
        return it == guard->end() || !(it->second.is_buffer || it->second.is_structure) ? RHI::BufferHandle{} : it->second.buffer;
    }

    RHI::AccelerationStructureHandle RhiResourceAllocator::acceleration_structure(u64 handle) const {
        auto guard = items_.lock();
        const auto it = guard->find(handle);
        return it == guard->end() || !it->second.is_structure ? RHI::AccelerationStructureHandle{} : it->second.structure;
    }

    void RhiResourceAllocator::mark_has_contents(u64 handle) {
        auto guard = items_.lock();
        if (const auto it = guard->find(handle); it != guard->end()) it->second.texture.has_contents = true;
    }

    // ---- lowering context ------------------------------------------------------------------------------------------------------------

    void LoweringContext::adopt(RHI::BindGroupHandle group) {
        auto guard = adopted_groups_.lock();
        guard->push_back(group);
    }
    void LoweringContext::adopt(std::vector<RHI::BindGroupHandle> &&groups) {
        auto guard = adopted_groups_.lock();
        for (const RHI::BindGroupHandle g : groups) guard->push_back(g);
        groups.clear();
    }
    void LoweringContext::adopt(RHI::BufferHandle buffer) {
        auto guard = adopted_buffers_.lock();
        guard->push_back(buffer);
    }
    void LoweringContext::destroy_adopted() noexcept {
        {
            auto guard = adopted_groups_.lock();
            for (const RHI::BindGroupHandle g : *guard) {
                if (g) device.destroy_bind_group(g);
            }
            guard->clear();
        }
        auto guard = adopted_buffers_.lock();
        for (const RHI::BufferHandle b : *guard) {
            if (b) device.destroy_buffer(b);
        }
        guard->clear();
    }

    RenderGraphTextureHandle LoweringContext::texture(const ExecuteContext &context, std::string_view pin) const {
        const ResolvedPin *p = context.pin(pin);
        if (p == nullptr || p->resource == ~0u || p->resource >= textures_.size()) return {};
        const auto &ages = textures_[p->resource];
        return p->history_age < ages.size() ? ages[p->history_age] : RenderGraphTextureHandle{};
    }

    RenderGraphBufferHandle LoweringContext::buffer(const ExecuteContext &context, std::string_view pin) const {
        const ResolvedPin *p = context.pin(pin);
        if (p == nullptr || p->resource == ~0u || p->resource >= buffers_.size()) return {};
        const auto &ages = buffers_[p->resource];
        return p->history_age < ages.size() ? ages[p->history_age] : RenderGraphBufferHandle{};
    }

    void LoweringContext::bind_texture(u32 resource, RenderGraphTextureHandle texture) {
        if (resource >= textures_.size()) textures_.resize(resource + 1);
        textures_[resource].assign(1, texture);
    }
    void LoweringContext::bind_buffer(u32 resource, RenderGraphBufferHandle buffer) {
        if (resource >= buffers_.size()) buffers_.resize(resource + 1);
        buffers_[resource].assign(1, buffer);
    }

    RHI::AccelerationStructureHandle LoweringContext::acceleration_structure(const ExecuteContext &context, std::string_view pin) const {
        const ResolvedPin *p = context.pin(pin);
        if (p == nullptr || p->resource == ~0u || p->resource >= structures_.size()) return {};
        return structures_[p->resource];
    }

    UString LoweringContext::label(const ExecuteContext &context, std::string_view suffix) {
        std::string text(context.node_path);
        if (!suffix.empty()) {
            text += '/';
            text += suffix;
        }
        return UString::from_c_str(text.c_str());
    }

    std::expected<void, std::string> LoweringContext::declare(const GraphSnapshot &snapshot, std::span<const u32> nodes, const DeclareOptions &options) {
        const auto &resources = snapshot.resources();
        textures_.assign(resources.size(), {});
        buffers_.assign(resources.size(), {});
        structures_.assign(resources.size(), {});
        std::vector<bool> used(resources.size(), false);
        for (const u32 n : nodes) {
            for (const PlannedBinding &b : snapshot.nodes()[n].bindings) {
                if (b.resource != ~0u) used[b.resource] = true;
            }
        }
        for (const PlannedResource &r : resources) {
            if (!used[r.index] || r.desc.late_bound) continue; // late-bound: its producer binds it while running
            if (r.desc.kind == ResourceKind::Texture) {
                if (options.external) {
                    if (const auto handle = options.external(r)) {
                        textures_[r.index].push_back(*handle);
                        continue;
                    }
                }
                if (options.graph_owned && options.graph_owned(r)) {
                    RenderGraphTextureDesc td;
                    td.dimension = r.desc.texture.dimension;
                    td.format = r.desc.texture.format;
                    td.extent = r.desc.texture.extent;
                    if (td.dimension != RHI::TextureDimension::Dim3D && r.desc.texture.layers > 1) td.extent.depth_or_layers = r.desc.texture.layers;
                    td.mip_levels = std::max(1u, r.desc.texture.mip_levels);
                    td.samples = r.desc.texture.samples;
                    td.usage = r.desc.texture.usage;
                    td.label = r.name.c_str();
                    textures_[r.index].push_back(graph.create_texture(td));
                    continue;
                }
                if (options.bound == nullptr || options.allocator == nullptr || r.index >= options.bound->bindings.size()) return std::unexpected("resource '" + r.name + "' has no allocation");
                for (const u64 handle : options.bound->bindings[r.index].handles) {
                    const auto gpu = options.allocator->texture(handle);
                    if (!gpu) return std::unexpected("resource '" + r.name + "' has no texture behind it");
                    const RenderGraphTextureHandle imported = graph.import_texture(RenderGraphImportedTextureDesc{
                        .texture = gpu->texture,
                        .default_view = gpu->view,
                        .format = gpu->format,
                        .extent = gpu->extent,
                        .mip_levels = gpu->mip_levels,
                        .samples = gpu->samples,
                        .usage = gpu->usage,
                        .initial_layout = gpu->has_contents ? RHI::TextureLayout::General : RHI::TextureLayout::Undefined,
                        .initial_stage = gpu->has_contents ? kStages : RHI::PipelineStage::None,
                        .initial_access = gpu->has_contents ? kAccess : RHI::AccessFlags::None,
                        .final_layout = RHI::TextureLayout::General,
                        .final_stage = kStages,
                        .final_access = kAccess,
                        .label = r.name.c_str(),
                    });
                    // Work that writes a texture the graph does not own is live: the RenderGraph keeps passes that write its marked outputs.
                    graph.mark_output(imported);
                    options.allocator->mark_has_contents(handle);
                    textures_[r.index].push_back(imported);
                }
            } else if (r.desc.kind == ResourceKind::AccelerationStructure) {
                if (options.bound == nullptr || options.allocator == nullptr || r.index >= options.bound->bindings.size() || options.bound->bindings[r.index].handles.empty()) {
                    return std::unexpected("resource '" + r.name + "' has no allocation");
                }
                const u64 handle = options.bound->bindings[r.index].handles.front();
                structures_[r.index] = options.allocator->acceleration_structure(handle);
                buffers_[r.index].push_back(graph.import_buffer(RenderGraphImportedBufferDesc{.buffer = options.allocator->buffer(handle), .size = 16, .label = r.name.c_str()}));
            } else if (r.desc.kind == ResourceKind::Buffer) {
                if (options.bound == nullptr || options.allocator == nullptr || r.index >= options.bound->bindings.size()) return std::unexpected("resource '" + r.name + "' has no allocation");
                for (const u64 handle : options.bound->bindings[r.index].handles) {
                    buffers_[r.index].push_back(graph.import_buffer(RenderGraphImportedBufferDesc{.buffer = options.allocator->buffer(handle), .size = r.desc.buffer.size, .label = r.name.c_str()}));
                }
            }
        }
        return {};
    }

    // ---- backend ---------------------------------------------------------------------------------------------------------------------

    struct RenderGraphBackend::Execution {
        struct Segment {
            RHI::QueueClass queue = RHI::QueueClass::Graphics;
            std::vector<u32> nodes;
            std::unique_ptr<RenderGraph> graph;
            std::unique_ptr<LoweringContext> context;
            std::vector<RHI::CommandBufferHandle> command_buffers;
            RHI::FenceHandle fence{};
            u64 signal_value = 0;
            std::vector<RHI::QueueSemaphoreWait> waits;
            std::vector<RHI::QueueSemaphoreSignal> signals;
            std::vector<RenderGraph::CpuPassTiming> timings;
            RHI::QuerySetHandle query_set{};
            std::vector<RenderGraph::GpuPassTiming> gpu_timings;
        };
        std::vector<Segment> segments;
        std::array<RHI::SemaphoreHandle, 3> semaphores{};
        ExecutionResources resources;
    };

    RenderGraphBackend::RenderGraphBackend(RHI::RhiDevice &device, RenderGraphBackendConfig config)
        : device_(&device), config_(std::move(config)), capabilities_(config_.capabilities ? *config_.capabilities : capabilities_from_device(device)),
          allocator_(std::make_shared<RhiResourceAllocator>(device, capabilities_.async_compute)), pool_(allocator_, config_.idle_frames) {}

    RenderGraphBackend::~RenderGraphBackend() {
        while (watchers_.load() != 0) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }

    void RenderGraphBackend::import_texture(const std::string &name, const GpuTexture &texture) {
        persistent_.import_resource(name, allocator_->register_external_texture(texture));
    }

    void RenderGraphBackend::import_buffer(const std::string &name, RHI::BufferHandle buffer, u64 size) {
        persistent_.import_resource(name, allocator_->register_external_buffer(buffer, size));
    }

    std::optional<GpuTexture> RenderGraphBackend::exported_texture(const std::string &name) const {
        u64 handle = 0;
        {
            auto guard = exports_.lock();
            const auto it = guard->find(name);
            if (it == guard->end() || it->second.empty()) return std::nullopt;
            handle = it->second.back();
        }
        return allocator_->texture(handle);
    }

    void RenderGraphBackend::release_export(const std::string &name) {
        std::vector<u64> handles;
        {
            auto guard = exports_.lock();
            const auto it = guard->find(name);
            if (it == guard->end()) return;
            handles = std::move(it->second);
            guard->erase(it);
        }
        for (const u64 h : handles) allocator_->release(h);
    }

    std::vector<PassTiming> RenderGraphBackend::last_pass_timings() const {
        auto guard = timings_.lock();
        return *guard;
    }

    void RenderGraphBackend::device_lost() { (void)pool_.trim(); }

    std::expected<ExecutionBackend::Submission, std::string> RenderGraphBackend::submit(SubmitContext &context) {
        const GraphSnapshot &snapshot = context.snapshot;
        auto exec = std::make_shared<Execution>();
        using Segment = Execution::Segment;
        const auto release_all = [this](Execution &e) {
            for (Segment &s : e.segments) {
                for (const RHI::CommandBufferHandle cb : s.command_buffers) {
                    if (cb) device_->destroy_command_buffer(cb);
                }
                s.command_buffers.clear();
                if (s.fence) device_->destroy_fence(s.fence);
                s.fence = {};
                if (s.query_set) device_->destroy_query_set(s.query_set);
                s.query_set = {};
                if (s.graph) s.graph->destroy_transient_resources(*device_);
                if (s.context) s.context->destroy_adopted();
            }
            for (RHI::SemaphoreHandle &sem : e.semaphores) {
                if (sem) device_->destroy_semaphore(sem);
                sem = {};
            }
            ResourceBinder::release(e.resources, pool_);
        };

        // ---- cut the plan into queue segments ----
        for (const u32 n : snapshot.order()) {
            const PlannedNode &node = snapshot.nodes()[n];
            const RHI::QueueClass q = node.uses_queue ? node.queue : (exec->segments.empty() ? RHI::QueueClass::Graphics : exec->segments.back().queue);
            if (exec->segments.empty() || exec->segments.back().queue != q) {
                exec->segments.emplace_back();
                exec->segments.back().queue = q;
            }
            exec->segments.back().nodes.push_back(n);
        }
        last_segments_ = static_cast<u32>(exec->segments.size());
        const bool multi_queue = std::ranges::any_of(exec->segments, [](const Segment &s) { return s.queue != RHI::QueueClass::Graphics; });
        std::vector<u32> segment_of(snapshot.nodes().size(), ~0u);
        for (u32 s = 0; s < exec->segments.size(); ++s) {
            for (const u32 n : exec->segments[s].nodes) segment_of[n] = s;
        }
        // A resource several segments touch cannot belong to one segment's graph.
        const auto &resources = snapshot.resources();
        std::vector<u32> first_segment(resources.size(), ~0u);
        std::vector<bool> shared(resources.size(), false);
        for (u32 s = 0; s < exec->segments.size(); ++s) {
            for (const u32 n : exec->segments[s].nodes) {
                for (const PlannedBinding &b : snapshot.nodes()[n].bindings) {
                    if (b.resource == ~0u) continue;
                    if (first_segment[b.resource] == ~0u) first_segment[b.resource] = s;
                    else if (first_segment[b.resource] != s) shared[b.resource] = true;
                }
            }
        }
        const auto owned_by_graph = [&](const PlannedResource &r) { return graph_owned(r) && !shared[r.index]; };

        // ---- allocations ----
        auto bound = ResourceBinder::bind(snapshot, pool_, persistent_, owned_by_graph, !multi_queue);
        if (!bound) return std::unexpected("resource allocation failed: " + bound.error().message);
        exec->resources = std::move(*bound);

        // ---- each segment declares its resources and its nodes' passes ----
        for (Segment &segment : exec->segments) {
            segment.graph = std::make_unique<RenderGraph>();
            segment.graph->set_placed_aliasing(config_.placed_aliasing);
            segment.context = std::make_unique<LoweringContext>(*segment.graph, *device_);
            segment.context->renderer = config_.renderer;
            LoweringContext::DeclareOptions declare;
            declare.allocator = allocator_.get();
            declare.bound = &exec->resources;
            declare.graph_owned = owned_by_graph;
            if (auto declared = segment.context->declare(snapshot, segment.nodes, declare); !declared) {
                release_all(*exec);
                return std::unexpected(declared.error());
            }
            RunEnvironment environment;
            environment.backend = segment.context.get();
            environment.service = context.service;
            environment.execution_index = context.execution_index;
            environment.frame_index = context.frame_index;
            environment.defer_until_complete = context.defer_until_complete;
            const RunReport report = run_nodes(snapshot, context.runs, environment, segment.nodes);
            if (context.diagnostics != nullptr) {
                for (const Diagnostic &d : report.diagnostics) context.diagnostics->push_back(d);
            }
            if (report.execution_failed) {
                release_all(*exec);
                return std::unexpected(report.message);
            }
        }

        // A pass the segment's queue cannot run (a blit on the transfer queue, say) does not fail on the GPU, it hangs or resets it: refuse the
        // whole execution before anything is recorded or submitted.
        for (const Segment &segment : exec->segments) {
            if (const std::string unsupported = segment.graph->unsupported_on_queue(segment.queue); !unsupported.empty()) {
                release_all(*exec);
                return std::unexpected("a queue segment cannot run on its queue: " + unsupported);
            }
        }

        // ---- record every segment before submitting any (a recording failure leaves nothing half submitted) ----
        for (Segment &segment : exec->segments) {
            const RHI::QueueLane lane{segment.queue, 0};
            auto encoder = device_->create_command_encoder(RHI::CommandEncoderDesc{.queue = lane, .label = "graph segment"});
            if (!encoder) {
                release_all(*exec);
                return std::unexpected(encoder.error().message);
            }
            if (config_.gpu_timestamps && device_->limits().timestamp_period_ns > 0.0f) {
                // A pair of timestamps per pass: size the query set from the compiled pass count.
                if (const auto plan = segment.graph->compile(); plan && !plan->order.empty()) {
                    auto set = device_->create_query_set(RHI::QuerySetDesc{.type = RHI::QueryType::Timestamp, .count = static_cast<u32>(plan->order.size() * 2 + 2), .label = "graph pass timing"});
                    if (set) segment.query_set = *set;
                }
            }
            Core::RendererResult executed = segment.graph->execute_parallel(*device_, std::move(*encoder), lane, segment.command_buffers, segment.query_set,
                                                                             segment.query_set ? &segment.gpu_timings : nullptr, &segment.timings);
            if (!executed) {
                release_all(*exec);
                return std::unexpected("render graph execution failed: " + executed.error().message);
            }
        }
        {
            u32 heaps = 0, textures = 0;
            for (const Segment &segment : exec->segments) {
                heaps += static_cast<u32>(segment.graph->placed_heap_count());
                textures += static_cast<u32>(segment.graph->placed_slot_count());
            }
            last_placed_heaps_ = heaps;
            last_placed_textures_ = textures;
        }

        // ---- queue synchronisation: one timeline semaphore per queue, a wait per cross-queue dependency ----
        if (multi_queue) {
            std::array<u64, 3> counter{0, 0, 0};
            for (Segment &segment : exec->segments) {
                const usize q = static_cast<usize>(segment.queue) < 3 ? static_cast<usize>(segment.queue) : 0;
                if (!exec->semaphores[q]) {
                    auto sem = device_->create_semaphore(RHI::SemaphoreDesc{.initial_value = 0, .label = "graph queue"});
                    if (!sem) {
                        release_all(*exec);
                        return std::unexpected(sem.error().message);
                    }
                    exec->semaphores[q] = *sem;
                }
                segment.signal_value = ++counter[q];
            }
            for (u32 i = 0; i < exec->segments.size(); ++i) {
                Segment &segment = exec->segments[i];
                std::array<u64, 3> wait_value{0, 0, 0};
                for (const u32 n : segment.nodes) {
                    for (const u32 dep : snapshot.nodes()[n].dependencies) {
                        const u32 j = segment_of[dep];
                        if (j == ~0u || j == i || exec->segments[j].queue == segment.queue) continue;
                        const usize jq = static_cast<usize>(exec->segments[j].queue) < 3 ? static_cast<usize>(exec->segments[j].queue) : 0;
                        wait_value[jq] = std::max(wait_value[jq], exec->segments[j].signal_value);
                    }
                }
                for (usize q = 0; q < 3; ++q) {
                    if (wait_value[q] != 0) segment.waits.push_back(RHI::QueueSemaphoreWait{exec->semaphores[q], wait_value[q], RHI::PipelineStage::AllCommands});
                }
                const usize q = static_cast<usize>(segment.queue) < 3 ? static_cast<usize>(segment.queue) : 0;
                segment.signals.push_back(RHI::QueueSemaphoreSignal{exec->semaphores[q], segment.signal_value, RHI::PipelineStage::AllCommands});
            }
        }

        // ---- submit in plan order ----
        for (Segment &segment : exec->segments) {
            auto fence = device_->create_fence(RHI::FenceDesc{.label = "graph segment"});
            if (!fence) {
                release_all(*exec);
                return std::unexpected(fence.error().message);
            }
            segment.fence = *fence;
            const RHI::SubmitDesc submit{.queue = RHI::QueueLane{segment.queue, 0},
                                         .command_buffers = std::span<const RHI::CommandBufferHandle>{segment.command_buffers},
                                         .waits = std::span<const RHI::QueueSemaphoreWait>{segment.waits},
                                         .signals = std::span<const RHI::QueueSemaphoreSignal>{segment.signals},
                                         .presented_textures = {},
                                         .fence = segment.fence,
                                         .flags = RHI::SubmitFlags::OneShot,
                                         .label = "graph segment"};
            if (auto submitted = device_->submit(submit); !submitted) {
                // Segments already submitted may still be running; their resources are freed when they finish.
                const std::string message = submitted.error().message;
                device_->wait_idle();
                release_all(*exec);
                return std::unexpected(message);
            }
        }
        {
            auto guard = exports_.lock();
            for (auto &[name, lease] : exec->resources.exported) (*guard)[name].push_back(lease.handle);
        }
        {
            std::vector<PassTiming> merged;
            for (const Segment &segment : exec->segments) {
                for (const RenderGraph::CpuPassTiming &t : segment.timings) merged.push_back(PassTiming{to_std(t.label), t.duration_ms});
            }
            auto guard = timings_.lock();
            *guard = std::move(merged);
        }
        return Submission{exec};
    }

    void RenderGraphBackend::on_complete(const Submission &submission, std::function<void(std::expected<void, std::string>)> done) {
        auto exec = std::static_pointer_cast<Execution>(submission.token);
        ++watchers_;
        auto job = [this, exec, done = std::move(done)]() {
            std::vector<RHI::FenceHandle> fences;
            for (const auto &segment : exec->segments) fences.push_back(segment.fence);
            auto waited = device_->wait_fences(std::span<const RHI::FenceHandle>{fences}, true);
            const bool ok = waited && *waited;
            // GPU pass times, mapped back to the labels the nodes gave their passes.
            if (ok) {
                const f64 period_ns = device_->limits().timestamp_period_ns;
                std::map<std::string, f64> gpu_ms;
                for (auto &segment : exec->segments) {
                    if (!segment.query_set || segment.gpu_timings.empty()) continue;
                    u32 used = 0;
                    for (const auto &t : segment.gpu_timings) used = std::max({used, t.begin_query_index + 1, t.end_query_index + 1});
                    std::vector<u64> ticks(used, 0);
                    if (!device_->get_query_set_results(segment.query_set, 0, used, std::as_writable_bytes(std::span<u64>{ticks}), sizeof(u64), RHI::QueryResultFlags::Result64Bit | RHI::QueryResultFlags::Wait)) continue;
                    for (const auto &t : segment.gpu_timings) {
                        if (t.end_query_index >= ticks.size() || ticks[t.end_query_index] <= ticks[t.begin_query_index]) continue;
                        gpu_ms[to_std(t.label)] += static_cast<f64>(ticks[t.end_query_index] - ticks[t.begin_query_index]) * period_ns / 1.0e6;
                    }
                }
                if (!gpu_ms.empty()) {
                    auto guard = timings_.lock();
                    for (PassTiming &t : *guard) {
                        if (const auto it = gpu_ms.find(t.label); it != gpu_ms.end()) t.gpu_ms = it->second;
                    }
                }
            }
            // Everything this execution used is idle now.
            for (auto &segment : exec->segments) {
                if (segment.query_set) device_->destroy_query_set(segment.query_set);
                segment.query_set = {};
                for (const RHI::CommandBufferHandle cb : segment.command_buffers) {
                    if (cb) device_->destroy_command_buffer(cb);
                }
                segment.command_buffers.clear();
                if (segment.fence) device_->destroy_fence(segment.fence);
                segment.fence = {};
                segment.graph->destroy_transient_resources(*device_);
                segment.context->destroy_adopted();
            }
            for (RHI::SemaphoreHandle &sem : exec->semaphores) {
                if (sem) device_->destroy_semaphore(sem);
                sem = {};
            }
            ResourceBinder::release(exec->resources, pool_);
            pool_.begin_frame(frame_.fetch_add(1) + 1);
            --watchers_;
            if (ok) done({});
            else done(std::unexpected(std::string("waiting for the GPU failed")));
        };
        if (Async::Scheduler::is_running()) (void)Async::Scheduler::spawn(std::move(job), Async::TaskWeight::Heavy);
        else std::thread(std::move(job)).detach();
    }

} // namespace SFT::Renderer::Graph
