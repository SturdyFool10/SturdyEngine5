#include <Renderer/Graph/FrameHost.hpp>

#include <Foundation/Log.hpp>

namespace SFT::Renderer::Graph {

    namespace {

        /// Frames whose per-frame objects are kept alive before they are released: more than the renderer's frames in flight.
        constexpr usize kRetireAfterFrames = 6;

        [[nodiscard]] bool graph_owned(const PlannedResource &r) noexcept {
            return r.desc.kind == ResourceKind::Texture && r.desc.lifetime == Lifetime::Transient && r.desc.alias == AliasPolicy::Allowed && r.history_slots <= 1 && !r.exported;
        }

        [[nodiscard]] Core::RendererResult failure(const UString &message) {
            return std::unexpected(Core::GraphicsBackendError{Core::GraphicsBackendErrorCode::OperationFailed, message.cpp_string()});
        }

    } // namespace

    void register_frame_nodes(NodeRegistry &registry) {
        registry.register_type(std::make_shared<FunctionNodeType>(
            "frame.texture",
            [](NodeDecl &decl, const PropertyBag &) {
                decl.kind = NodeKind::Cpu;
                PinDecl out;
                out.name = "out";
                out.direction = PinDirection::Output;
                out.access = AccessKind::Token;
                out.resource = ResourceDesc::texture_2d(RHI::Format::Undefined, 1, 1, RHI::TextureUsage::None);
                out.resource.lifetime = Lifetime::External;
                out.resource.alias = AliasPolicy::Forbidden;
                decl.pins.push_back(std::move(out));
            },
            [](ExecuteContext &) -> NodeResult { return {}; }));
        registry.register_type(std::make_shared<FunctionNodeType>(
            "frame.publish",
            [](NodeDecl &decl, const PropertyBag &) {
                decl.kind = NodeKind::Cpu;
                decl.side_effect = true;
                PinDecl in;
                in.name = "in";
                in.direction = PinDirection::Input;
                in.access = AccessKind::SampledRead;
                decl.pins.push_back(std::move(in));
            },
            [](ExecuteContext &ctx) -> NodeResult {
                auto &lc = *ctx.backend_as<LoweringContext>();
                const UString name = ctx.config->get_string("frame_texture");
                if (!lc.publish || !lc.publish(name, lc.texture(ctx, "in"))) {
                    return std::unexpected(NodeError{NodeError::Code::Unsupported, "the frame cannot publish a texture named '" + name + "'"});
                }
                return {};
            }));
    }

    struct GraphFrameHost::State {
        Async::Mutex<u8> build_lock;
        std::shared_ptr<const GraphSnapshot> previous;
        std::set<std::pair<UString, u64>> prepared;
        struct Exposure {
            std::function<RenderGraphTextureHandle(FrameBuildContext &)> resolve;
            std::function<void(FrameBuildContext &, RenderGraphTextureHandle)> publish;
        };
        std::map<UString, Exposure> exposures;
        std::deque<FrameRecord> ring;
        RunReport report;
        std::shared_ptr<RhiResourceAllocator> allocator;
        std::unique_ptr<RenderTargetPool> pool;
        PersistentResources persistent;
        RHI::RhiDevice *device = nullptr;
    };

    GraphFrameHost::GraphFrameHost(std::shared_ptr<GraphDefinition> definition, std::shared_ptr<PipelineService> pipelines)
        : definition_(std::move(definition)), pipelines_(std::move(pipelines)), state_(std::make_unique<State>()) {
        register_frame_nodes(*definition_->registry());
        expose("scene_color", [](FrameBuildContext &f) { return f.resources.texture<RenderGraphSemantics::SceneHdrColor>(); },
               [](FrameBuildContext &f, RenderGraphTextureHandle t) { f.resources.publish_texture<RenderGraphSemantics::SceneHdrColor>(t); });
        expose("scene_depth", [](FrameBuildContext &f) { return f.resources.texture<RenderGraphSemantics::ResolvedSceneDepth>(); });
        expose("output", [](FrameBuildContext &f) { return f.final_output; });
    }

    // The renderer destroys its frame pipeline (and with it this host) after the device, so the destructor must not touch the device: call
    // `shutdown()` while the renderer is still alive.
    GraphFrameHost::~GraphFrameHost() = default;

    void GraphFrameHost::shutdown() {
        auto guard = state_->build_lock.lock();
        State &s = *state_;
        for (FrameRecord &record : s.ring) retire(record);
        s.ring.clear();
        if (s.pool) {
            // Two sweeps: the first clears the "touched" marks, the second frees every persistent resource.
            (void)s.persistent.release_unused(*s.pool);
            (void)s.persistent.release_unused(*s.pool);
            (void)s.pool->trim();
        }
        s.pool.reset();
        s.allocator.reset();
        s.device = nullptr;
        s.previous.reset();
    }

    void GraphFrameHost::expose(UString name, std::function<RenderGraphTextureHandle(FrameBuildContext &)> resolve,
                                std::function<void(FrameBuildContext &, RenderGraphTextureHandle)> publish) {
        auto guard = state_->build_lock.lock();
        state_->exposures[std::move(name)] = State::Exposure{std::move(resolve), std::move(publish)};
    }

    void GraphFrameHost::expose_renderer_texture(UString name, std::function<TextureHandle()> texture) {
        expose(std::move(name), [texture = std::move(texture)](FrameBuildContext &frame) -> RenderGraphTextureHandle {
            const SFT::Renderer::TextureResource *resource = frame.renderer.texture(texture());
            if (resource == nullptr || !resource->texture || !resource->view) return {};
            constexpr RHI::PipelineStage kStages = RHI::PipelineStage::FragmentShader | RHI::PipelineStage::ComputeShader;
            return frame.graph.import_texture(RenderGraphImportedTextureDesc{
                .texture = resource->texture,
                .default_view = resource->view,
                .format = resource->format,
                .extent = RHI::Extent3D{resource->width, resource->height, 1},
                .mip_levels = resource->mip_levels,
                .usage = RHI::TextureUsage::Sampled,
                .initial_layout = RHI::TextureLayout::ShaderReadOnly,
                .initial_stage = kStages,
                .initial_access = RHI::AccessFlags::ShaderRead,
                .final_layout = RHI::TextureLayout::ShaderReadOnly,
                .final_stage = kStages,
                .final_access = RHI::AccessFlags::ShaderRead,
                .label = "renderer texture",
            });
        });
    }

    void GraphFrameHost::retire(FrameRecord &record) {
        if (record.context) record.context->destroy_adopted();
        if (state_->pool) ResourceBinder::release(record.resources, *state_->pool);
        record.context.reset();
    }

    std::shared_ptr<const GraphSnapshot> GraphFrameHost::last_snapshot() const {
        auto guard = state_->build_lock.lock();
        return state_->previous;
    }

    RunReport GraphFrameHost::last_report() const {
        auto guard = state_->build_lock.lock();
        return state_->report;
    }

    Core::RendererResult GraphFrameHost::build(FrameBuildContext &frame) {
        auto lock = state_->build_lock.lock();
        State &s = *state_;
        if (s.allocator == nullptr || s.device != &frame.device) {
            s.device = &frame.device;
            s.allocator = std::make_shared<RhiResourceAllocator>(frame.device, false);
            s.pool = std::make_unique<RenderTargetPool>(s.allocator, 3);
        }

        // ---- compile (incremental) ----
        CompileOptions options;
        options.capabilities = capabilities_from_device(frame.device);
        // One RenderGraph records the whole frame on the graphics queue; async compute is the standalone backend's business.
        options.capabilities.async_compute = false;
        options.capabilities.transfer_queue = false;
        options.sizes["frame.render"] = RHI::Extent3D{frame.module.render_extent.x, frame.module.render_extent.y, 1};
        options.sizes["frame.presentation"] = RHI::Extent3D{frame.module.presentation_extent.x, frame.module.presentation_extent.y, 1};
        const std::shared_ptr<const GraphSnapshot> snapshot = GraphCompiler::compile(*definition_, options, s.previous);
        s.previous = snapshot;
        if (snapshot->stats().scheduled == 0) {
            s.report = {};
            return {};
        }

        // ---- node preparation (pipeline requests; never waits) ----
        for (const u32 n : snapshot->order()) {
            const PlannedNode &node = snapshot->nodes()[n];
            if (!node.node_type || s.prepared.contains({node.path, node.key})) continue;
            PrepareContext context{node.path, node.config.get(), pipelines_.get()};
            const NodeResult prepared = node.node_type->prepare(context, *node.config);
            if (prepared) s.prepared.insert({node.path, node.key});
            else Foundation::log_warn("graph node '{}' failed to prepare: {}", node.path, prepared.error().message);
        }

        // ---- what runs this frame ----
        RunSet runs = RunSet::resolve(*snapshot, pipelines_.get());

        // ---- frame textures ----
        std::map<u32, RenderGraphTextureHandle> externals; // resource index -> frame texture
        for (const PlannedResource &r : snapshot->resources()) {
            if (r.desc.lifetime != Lifetime::External || r.producer == ~0u) continue;
            const PlannedNode &producer = snapshot->nodes()[r.producer];
            if (producer.type != "frame.texture") continue;
            const UString name = producer.config->get_string("frame_texture");
            const auto it = s.exposures.find(name);
            const RenderGraphTextureHandle handle = it != s.exposures.end() && it->second.resolve ? it->second.resolve(frame) : RenderGraphTextureHandle{};
            if (handle) {
                externals[r.index] = handle;
                continue;
            }
            // The frame has no such texture (a scene-less overlay frame has no scene color): nodes that need it do not run.
            for (const u32 user : r.users) {
                if (runs.at(user).kind == NodeDecision::Kind::Run && user != r.producer) runs.mark_failed(*snapshot, user, "frame texture '" + name + "' is not available this frame", true);
            }
            runs.mark_failed(*snapshot, r.producer, "frame texture '" + name + "' is not available this frame", true);
        }
        const auto is_external = [&](const PlannedResource &r) { return externals.contains(r.index) || (r.desc.lifetime == Lifetime::External && r.producer != ~0u && snapshot->nodes()[r.producer].type == "frame.texture"); };

        // ---- allocations (persistent, history, exported, alias-forbidden); the frame graph aliases the rest itself ----
        auto bound = ResourceBinder::bind(*snapshot, *s.pool, s.persistent, [&](const PlannedResource &r) { return graph_owned(r) || is_external(r); }, false);
        if (!bound) return failure("node graph: resource allocation failed: " + bound.error().message);

        FrameRecord record;
        record.resources = std::move(*bound);
        record.context = std::make_unique<LoweringContext>(frame.graph, frame.device);
        record.context->frame = &frame;
        record.context->renderer = &frame.renderer;
        record.context->publish = [&s, &frame](const ustr &name, RenderGraphTextureHandle texture) {
            const auto it = s.exposures.find(name);
            if (it == s.exposures.end() || !it->second.publish || !texture) return false;
            it->second.publish(frame, texture);
            return true;
        };
        LoweringContext::DeclareOptions declare;
        declare.allocator = s.allocator.get();
        declare.bound = &record.resources;
        declare.graph_owned = graph_owned;
        declare.external = [&](const PlannedResource &r) -> std::optional<RenderGraphTextureHandle> {
            const auto it = externals.find(r.index);
            if (it == externals.end()) return std::nullopt;
            return it->second;
        };
        // An unavailable frame texture still needs a placeholder handle so declaration succeeds; the nodes using it were marked not to run.
        std::vector<u32> nodes(snapshot->order().begin(), snapshot->order().end());
        if (auto declared = record.context->declare(*snapshot, nodes, declare); !declared) {
            retire(record);
            return failure("node graph: " + declared.error());
        }

        // ---- the nodes declare their passes into the frame graph ----
        RunEnvironment environment;
        environment.backend = record.context.get();
        environment.service = pipelines_.get();
        // Pins tagged with a blackboard semantic exchange the frame's textures and buffers with the engine's features: connected inputs publish
        // before the node runs, outputs afterwards (or, for late-bound outputs, are bound to what the node published itself).
        LoweringContext *lowering = record.context.get();
        environment.before_node = [lowering, &frame](const PlannedNode &node, ExecuteContext &ctx) {
            for (const ResolvedPin &pin : ctx.pins) {
                if (pin.direction != PinDirection::Input || !pin.connected || pin.resource == ~0u) continue;
                const PinDecl *decl = node.decl.find_pin(pin.name, PinDirection::Input);
                if (decl == nullptr || decl->semantic.empty()) continue;
                if (pin.desc.kind == ResourceKind::Texture) {
                    if (const RenderGraphTextureHandle t = lowering->texture(ctx, pin.name)) frame.resources.publish_texture_by_key(decl->semantic, t);
                } else if (pin.desc.kind == ResourceKind::Buffer) {
                    if (const RenderGraphBufferHandle b = lowering->buffer(ctx, pin.name)) frame.resources.publish_buffer_by_key(decl->semantic, b);
                }
            }
        };
        environment.after_node = [lowering, &frame](const PlannedNode &node, ExecuteContext &ctx) {
            for (const ResolvedPin &pin : ctx.pins) {
                if (pin.direction != PinDirection::Output || pin.resource == ~0u) continue;
                const PinDecl *decl = node.decl.find_pin(pin.name, PinDirection::Output);
                if (decl == nullptr || decl->semantic.empty()) continue;
                if (pin.desc.kind == ResourceKind::Texture) {
                    if (pin.desc.late_bound) {
                        if (const RenderGraphTextureHandle t = frame.resources.texture_by_key(decl->semantic)) lowering->bind_texture(pin.resource, t);
                    } else if (const RenderGraphTextureHandle t = lowering->texture(ctx, pin.name)) {
                        frame.resources.publish_texture_by_key(decl->semantic, t);
                    }
                } else if (pin.desc.kind == ResourceKind::Buffer) {
                    if (pin.desc.late_bound) {
                        if (const RenderGraphBufferHandle b = frame.resources.buffer_by_key(decl->semantic)) lowering->bind_buffer(pin.resource, b);
                    } else if (const RenderGraphBufferHandle b = lowering->buffer(ctx, pin.name)) {
                        frame.resources.publish_buffer_by_key(decl->semantic, b);
                    }
                }
            }
        };
        environment.execution_index = frame.frame_index;
        environment.frame_index = frame.frame_index;
        RunReport report = run_nodes(*snapshot, runs, environment);
        for (const Diagnostic &d : report.diagnostics) {
            if (d.severity == Severity::Error) Foundation::log_warn("graph node '{}': {}", d.node, d.message);
        }
        const bool failed = report.execution_failed;
        const UString message = report.message;
        s.report = std::move(report);
        s.ring.push_back(std::move(record));
        while (s.ring.size() > kRetireAfterFrames) {
            retire(s.ring.front());
            s.ring.pop_front();
        }
        if (failed) return failure(message);
        return {};
    }

    bool install_graph_feature(Renderer &renderer, std::shared_ptr<GraphFrameHost> host, const ustr &name, const ustr &before) {
        bool ok = true;
        FrameFeatureFn feature = [host](FrameBuildContext &frame) -> Core::RendererResult { return host->build(frame); };
        renderer.edit_frame_pipeline([&](FramePipeline &pipeline) {
            if (pipeline.contains(before.cpp_string())) {
                ok = pipeline.insert_before(before.cpp_string(), name.cpp_string(), feature).has_value();
            } else {
                ok = pipeline.add(name.cpp_string(), feature, FrameStage::Post).has_value();
            }
        });
        return ok;
    }

} // namespace SFT::Renderer::Graph
