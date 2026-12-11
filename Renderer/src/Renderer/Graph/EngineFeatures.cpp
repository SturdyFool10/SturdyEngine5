#include <Renderer/Graph/EngineFeatures.hpp>

#include <Foundation/Trace.hpp>
#include <Renderer/RendererModule.hpp>

#include <algorithm>
#include <map>
#include <set>

namespace SFT::Renderer::Graph {

    namespace {

        using V = std::vector<std::string>;

        V cat(std::initializer_list<V> parts) {
            V out;
            for (const V &p : parts) out.insert(out.end(), p.begin(), p.end());
            return out;
        }

        const V kLuts{"atmosphere-multi-scattering-lut", "atmosphere-sky-view-lut", "atmosphere-transmittance-lut"};
        const V kGBuffer{"gbuffer-albedo", "gbuffer-emissive", "gbuffer-material", "gbuffer-motion", "gbuffer-normal"};
        const V kShadows{"directional-shadow-atlas", "punctual-shadow-atlas"};
        const V kReflectionColors{"reflection-color-level-0", "reflection-color-level-1", "reflection-color-level-2", "reflection-color-level-3", "reflection-color-level-4"};
        /// What the core makes available before the scene stage runs.
        const V kFrame = cat({kLuts, kGBuffer, kShadows, {"resolved-scene-depth", "scene-hdr-color"}});
        const V kColor{"scene-hdr-color"};

        /// The contracts, measured by FeatureContractProbeGpuTest (reads: what the feature or the passes it declared touched; writes: what it
        /// published or its passes wrote), plus entries for features the probe's settings leave idle (spectral tracing, MSAA resolve, temporal upscale,
        /// light indicators, scene background, overlays), filled in from what those features document.
        std::vector<EngineFeatureContract> build_contracts() {
            std::vector<EngineFeatureContract> c;
            const auto add = [&](std::string name, V tr, V tw, V br = {}, V bw = {}) { c.push_back(EngineFeatureContract{std::move(name), std::move(tr), std::move(tw), std::move(br), std::move(bw)}); };
            add("mesh_skinning", {}, {});
            add("atmosphere_luts", kFrame, kLuts, {}, {"atmosphere-constants"});
            add("instance_culling", cat({kShadows, kGBuffer, {"hiz-pyramid", "resolved-scene-depth"}}), {}, {}, {"instance-indirect-commands", "compacted-instance-indices"});
            add("shadow_maps", cat({kShadows, kGBuffer, {"hiz-pyramid", "resolved-scene-depth"}}), kShadows);
            add("z_prepass", {"raster-visibility-depth"}, {"raster-visibility-depth"});
            add("gbuffer", cat({kShadows, kGBuffer, {"hiz-pyramid", "raster-visibility-depth", "resolved-scene-depth"}}),
                cat({kGBuffer, {"raster-visibility-depth", "reusable-scene-hdr-scratch", "resolved-scene-depth"}}), {"compacted-instance-indices", "instance-indirect-commands"});
            add("hiz_build", cat({kShadows, kGBuffer, {"hiz-pyramid", "raster-visibility-depth", "resolved-scene-depth"}}), {"hiz-pyramid"});
            add("spectral_path_tracing", kFrame, {"scene-hdr-color", "gbuffer-motion"});
            add("lighting_data", {}, {}, {}, {"lighting-constants"});
            add("ambient_occlusion", cat({kFrame, {"raster-visibility-depth"}}), {"ambient-occlusion"});
            add("global_illumination", kFrame, {"surfel-irradiance"});
            add("screen_space_gi", {"gbuffer-motion", "gbuffer-normal", "raster-visibility-depth", "resolved-scene-depth", "ssgi-radiance-history"}, {"ssgi-radiance-history", "surfel-irradiance"});
            add("reflections", cat({{"atmosphere-sky-view-lut", "gbuffer-material", "gbuffer-motion", "gbuffer-normal", "raster-visibility-depth", "reflection-environment", "resolved-scene-depth"}, kReflectionColors}),
                cat({kReflectionColors, {"reflection-environment", "screen-space-reflections"}}), {"atmosphere-constants", "lighting-constants"});
            add("lighting", cat({kLuts, kShadows, kGBuffer, {"ambient-occlusion", "raster-visibility-depth", "reflection-environment", "resolved-scene-depth", "reusable-scene-hdr-scratch", "scene-hdr-color", "screen-space-reflections", "surfel-irradiance"}}),
                {"scene-hdr-color"}, {"lighting-constants"}, {"local-lights", "light-cluster-ranges", "light-cluster-indices", "lighting-constants"});
            add("restir_history_copy", kFrame, {});
            add("msaa_resolve", kFrame, {"scene-hdr-color", "resolved-scene-depth"});
            add("screen_space_gi_history", {"scene-hdr-color", "ssgi-radiance-history"}, {"ssgi-radiance-history"});
            add("reflections_history", cat({{"raster-visibility-depth", "resolved-scene-depth", "scene-hdr-color", "screen-space-reflections"}, kReflectionColors}), kReflectionColors, {"lighting-constants"});
            add("scene_background", cat({kLuts, {"resolved-scene-depth", "scene-hdr-color"}}), kColor);
            add("volumetric_fog", cat({kShadows, {"raster-visibility-depth", "resolved-scene-depth", "scene-hdr-color"}}), kColor, {"light-cluster-indices", "light-cluster-ranges", "lighting-constants", "local-lights"});
            add("depth_of_field", {"raster-visibility-depth", "resolved-scene-depth", "scene-hdr-color"}, kColor);
            add("light_indicators", {"resolved-scene-depth", "scene-hdr-color"}, kColor);
            add("motion_blur", {"gbuffer-motion", "raster-visibility-depth", "scene-hdr-color"}, kColor);
            add("post_process_aa", {"reusable-scene-hdr-scratch", "scene-hdr-color"}, {"reusable-scene-hdr-scratch", "scene-hdr-color"});
            add("effects_before_bloom", kColor, kColor);
            add("bloom", {"reusable-scene-hdr-scratch", "scene-hdr-color"}, kColor);
            add("effects_after_bloom", kColor, kColor);
            add("color_grade", kColor, kColor);
            add("temporal_upscale", {"gbuffer-motion", "resolved-scene-depth", "scene-hdr-color"}, kColor);
            add("auto_exposure", kColor, kColor);
            add("camera_emulation", kColor, kColor);
            add("tone_mapping", {"presentation-target", "scene-hdr-color"}, {"presentation-target"});
            add("overlay_passes", {"presentation-target"}, {"presentation-target"});
            return c;
        }

        [[nodiscard]] PinDecl semantic_pin(const std::string &short_name, PinDirection direction, bool buffer) {
            PinDecl pin;
            pin.name = short_name;
            pin.direction = direction;
            pin.type = buffer ? "buffer" : "texture";
            pin.optional = direction == PinDirection::Input;
            pin.access = AccessKind::Token;
            pin.semantic = std::string(engine_semantic_prefix) + short_name;
            if (direction == PinDirection::Output) {
                pin.resource = buffer ? ResourceDesc::storage_buffer(1) : ResourceDesc::texture_2d(RHI::Format::Undefined, 1, 1, RHI::TextureUsage::None);
                pin.resource.lifetime = Lifetime::External;
                pin.resource.alias = AliasPolicy::Forbidden;
                pin.resource.late_bound = true; // the feature creates it; the host binds it after the node ran
            }
            return pin;
        }

        void declare_pins(NodeDecl &decl, const EngineFeatureContract &contract) {
            decl.kind = NodeKind::Cpu;
            decl.side_effect = true;
            add_sequence_pins(decl);
            for (const std::string &name : contract.texture_reads) decl.pins.push_back(semantic_pin(name, PinDirection::Input, false));
            for (const std::string &name : contract.buffer_reads) decl.pins.push_back(semantic_pin(name, PinDirection::Input, true));
            for (const std::string &name : contract.texture_writes) decl.pins.push_back(semantic_pin(name, PinDirection::Output, false));
            for (const std::string &name : contract.buffer_writes) decl.pins.push_back(semantic_pin(name, PinDirection::Output, true));
        }

        /// `engine.<feature>`: runs the renderer's current implementation of the feature.
        class EngineFeatureNode final : public NodeType {
          public:
            EngineFeatureNode(std::string feature, EngineFeatureContract contract, Renderer *renderer) : feature_(std::move(feature)), type_("engine." + feature_), contract_(std::move(contract)), renderer_(renderer) {}
            [[nodiscard]] std::string_view name() const noexcept override { return type_; }
            void describe(NodeDecl &decl, const PropertyBag &) const override { declare_pins(decl, contract_); }
            NodeResult execute(ExecuteContext &ctx) const override {
                auto &lc = *ctx.backend_as<LoweringContext>();
                if (lc.frame == nullptr) return std::unexpected(NodeError{NodeError::Code::Unsupported, "engine nodes run inside the frame"});
                if (!renderer_->frame_feature_enabled(feature_)) return {};
                const FrameFeatureFn feature = renderer_->frame_feature(feature_);
                if (!feature) return {};
                const Foundation::TraceScope scope{Foundation::intern_trace_name(feature_)};
                const Core::RendererResult built = feature(*lc.frame);
                if (!built) return std::unexpected(NodeError{NodeError::Code::Failed, built.error().message});
                return {};
            }

          private:
            std::string feature_, type_;
            EngineFeatureContract contract_;
            Renderer *renderer_;
        };

        /// `engine.frame_inputs`: everything the core published before the stage, as outputs.
        class FrameInputsNode final : public NodeType {
          public:
            [[nodiscard]] std::string_view name() const noexcept override { return "engine.frame_inputs"; }
            void describe(NodeDecl &decl, const PropertyBag &) const override {
                decl.kind = NodeKind::Cpu;
                decl.side_effect = true;
                add_sequence_pins(decl);
                std::set<std::string> textures, buffers;
                for (const EngineFeatureContract &c : engine_feature_contracts()) {
                    textures.insert(c.texture_reads.begin(), c.texture_reads.end());
                    buffers.insert(c.buffer_reads.begin(), c.buffer_reads.end());
                }
                for (const std::string &name : textures) decl.pins.push_back(semantic_pin(name, PinDirection::Output, false));
                for (const std::string &name : buffers) decl.pins.push_back(semantic_pin(name, PinDirection::Output, true));
            }
            NodeResult execute(ExecuteContext &) const override { return {}; }
        };

    } // namespace

    // ---- public pieces ---------------------------------------------------------------------------------------------------------------

    void add_sequence_pins(NodeDecl &decl) {
        PinDecl in;
        in.name = "sequence_in";
        in.direction = PinDirection::Input;
        in.type = "value";
        in.optional = true;
        in.access = AccessKind::Token;
        decl.pins.push_back(std::move(in));
        PinDecl out;
        out.name = "sequence_out";
        out.direction = PinDirection::Output;
        out.type = "value";
        out.access = AccessKind::Token;
        out.resource = ResourceDesc::value();
        decl.pins.push_back(std::move(out));
    }

    const std::vector<EngineFeatureContract> &engine_feature_contracts() {
        static const std::vector<EngineFeatureContract> contracts = build_contracts();
        return contracts;
    }

    const EngineFeatureContract &engine_feature_contract(std::string_view feature) {
        for (const EngineFeatureContract &c : engine_feature_contracts()) {
            if (c.name == feature) return c;
        }
        // A feature the table does not know (an application's, the world UI's): assume it draws on the scene colour and the output, so
        // everything after it reads what it left there.
        static const EngineFeatureContract unknown{"", {"resolved-scene-depth", "scene-hdr-color", "presentation-target"}, {"scene-hdr-color", "presentation-target"}, {}, {}};
        return unknown;
    }

    bool engine_feature_is_known(std::string_view feature) {
        return std::ranges::any_of(engine_feature_contracts(), [&](const EngineFeatureContract &c) { return c.name == feature; });
    }

    void register_engine_feature_nodes(NodeRegistry &registry, Renderer &renderer) {
        registry.register_type(std::make_shared<FrameInputsNode>());
        std::set<std::string> done;
        for (const FramePipeline::FeatureInfo &info : renderer.frame_feature_info()) {
            if (!done.insert(info.name).second) continue;
            registry.register_type(std::make_shared<EngineFeatureNode>(info.name, engine_feature_contract(info.name), &renderer));
        }
    }

    usize splice_after(GraphDefinition &definition, NodeId producer, std::string_view producer_pin, NodeId inserted, std::string_view in_pin, std::string_view out_pin) {
        std::vector<EdgeInfo> to_move;
        for (const EdgeInfo &e : definition.edges_of(producer)) {
            if (e.from == producer && e.from_pin == producer_pin && e.to != inserted) to_move.push_back(e);
        }
        usize moved = 0;
        for (const EdgeInfo &e : to_move) {
            (void)definition.disconnect(e.id);
            if (definition.connect(inserted, out_pin, e.to, e.to_pin, ConnectOptions{e.temporal_frames})) ++moved;
        }
        (void)definition.connect(producer, producer_pin, inserted, in_pin);
        return moved;
    }

    // ---- the engine frame graph ------------------------------------------------------------------------------------------------------

    EngineFrameGraph::EngineFrameGraph(Renderer &renderer) : renderer_(&renderer), registry_(std::make_shared<NodeRegistry>()) {
        scene_ = std::make_shared<GraphDefinition>(registry_);
        post_ = std::make_shared<GraphDefinition>(registry_);
        ui_sources_ = std::make_shared<UiLayerSources>();
        register_ui_nodes(*registry_, ui_sources_);
        register_engine_feature_nodes(*registry_, renderer);
        kernels_ = make_compute_kernel_service(renderer);
        scene_host_ = std::make_shared<GraphFrameHost>(scene_, kernels_);
        post_host_ = std::make_shared<GraphFrameHost>(post_, kernels_);
    }

    EngineFrameGraph::~EngineFrameGraph() = default;

    void EngineFrameGraph::build_stage(GraphDefinition &definition, FrameStage stage, const std::vector<FramePipeline::FeatureInfo> &features) {
        for (const NodeInfo &n : definition.nodes()) (void)definition.remove_node(n.id);
        // Every stage starts from what the core published.
        const auto inputs = definition.add_node("engine.frame_inputs", "engine.frame_inputs");
        if (!inputs) return;
        std::map<std::string, std::pair<NodeId, bool>> last_writer; // short name -> (node, is a buffer)
        for (const EngineFeatureContract &c : engine_feature_contracts()) {
            for (const std::string &t : c.texture_reads) last_writer.try_emplace(t, *inputs, false);
            for (const std::string &b : c.buffer_reads) last_writer.try_emplace(b, *inputs, true);
        }
        NodeId previous = *inputs;
        for (const FramePipeline::FeatureInfo &info : features) {
            if (info.stage != stage) continue;
            const std::string type = "engine." + info.name;
            auto node = definition.add_node(type, type);
            if (!node) continue;
            (void)definition.connect(previous, "sequence_out", *node, "sequence_in");
            previous = *node;
            const EngineFeatureContract &contract = engine_feature_contract(info.name);
            for (const std::string &name : contract.texture_reads) {
                if (const auto it = last_writer.find(name); it != last_writer.end()) (void)definition.connect(it->second.first, name, *node, name);
            }
            for (const std::string &name : contract.buffer_reads) {
                if (const auto it = last_writer.find(name); it != last_writer.end()) (void)definition.connect(it->second.first, name, *node, name);
            }
            for (const std::string &name : contract.texture_writes) last_writer[name] = {*node, false};
            for (const std::string &name : contract.buffer_writes) last_writer[name] = {*node, true};
        }
    }

    void EngineFrameGraph::rebuild() {
        removed_.clear();
        const std::vector<FramePipeline::FeatureInfo> features = renderer_->frame_feature_info();
        register_engine_feature_nodes(*registry_, *renderer_);
        build_stage(*scene_, FrameStage::Scene, features);
        build_stage(*post_, FrameStage::Post, features);
    }

    void EngineFrameGraph::sync_features() {
        const std::vector<FramePipeline::FeatureInfo> features = renderer_->frame_feature_info();
        bool missing = false;
        for (const FramePipeline::FeatureInfo &info : features) {
            if (!node(info.name) && !removed_.contains(info.name)) missing = true;
        }
        if (!missing) return;
        register_engine_feature_nodes(*registry_, *renderer_);
        for (const FrameStage stage : {FrameStage::Scene, FrameStage::Post}) {
            GraphDefinition &definition = *(stage == FrameStage::Scene ? scene_ : post_);
            std::optional<NodeId> previous = definition.find_node("engine.frame_inputs");
            if (!previous) continue;
            // Position of every node in the pipeline's order, and who last wrote each name before the node being placed.
            std::map<NodeId, usize> position;
            position[*previous] = 0;
            std::map<std::string, NodeId> last_writer;
            for (const EngineFeatureContract &c : engine_feature_contracts()) {
                for (const std::string &t : c.texture_reads) last_writer.try_emplace(t, *previous);
                for (const std::string &b : c.buffer_reads) last_writer.try_emplace(b, *previous);
            }
            usize index = 1;
            for (const FramePipeline::FeatureInfo &info : features) {
                if (info.stage != stage) continue;
                const std::string name = "engine." + info.name;
                const EngineFeatureContract &contract = engine_feature_contract(info.name);
                std::optional<NodeId> id = definition.find_node(name);
                if (!id && !removed_.contains(info.name)) {
                    if (auto made = definition.add_node(name, name)) {
                        id = *made;
                        (void)splice_after(definition, *previous, "sequence_out", *made, "sequence_in", "sequence_out");
                        position[*made] = index;
                        // Reads come from the nearest earlier writer; what it writes takes over the consumers that come after this node.
                        const auto has_pin = [&](const std::string &pin, PinDirection direction) {
                            const auto info_node = definition.node(*made);
                            return info_node && info_node->decl.find_pin(pin, direction) != nullptr;
                        };
                        std::vector<std::string> names = contract.texture_reads;
                        names.insert(names.end(), contract.buffer_reads.begin(), contract.buffer_reads.end());
                        for (const std::string &read : names) {
                            if (const auto it = last_writer.find(read); it != last_writer.end() && has_pin(read, PinDirection::Input)) (void)definition.connect(it->second, read, *made, read);
                        }
                        std::vector<std::string> writes = contract.texture_writes;
                        writes.insert(writes.end(), contract.buffer_writes.begin(), contract.buffer_writes.end());
                        for (const std::string &written : writes) {
                            const auto it = last_writer.find(written);
                            if (it == last_writer.end() || !has_pin(written, PinDirection::Output)) continue;
                            std::vector<EdgeInfo> later;
                            for (const EdgeInfo &e : definition.edges_of(it->second)) {
                                if (e.from != it->second || e.from_pin != written || e.to == *made) continue;
                                const auto p = position.find(e.to);
                                if (p == position.end() || p->second > index) later.push_back(e);
                            }
                            for (const EdgeInfo &e : later) {
                                (void)definition.disconnect(e.id);
                                (void)definition.connect(*made, written, e.to, e.to_pin, ConnectOptions{e.temporal_frames});
                            }
                        }
                    }
                } else if (id) {
                    position[*id] = index;
                }
                if (id) {
                    previous = id;
                    for (const std::string &t : contract.texture_writes) last_writer[t] = *id;
                    for (const std::string &b : contract.buffer_writes) last_writer[b] = *id;
                }
                ++index;
            }
        }
    }

    void EngineFrameGraph::install() {
        rebuild();
        renderer_->set_frame_stage_driver(FrameStage::Scene, [host = scene_host_](FrameBuildContext &frame) { return host->build(frame); });
        renderer_->set_frame_stage_driver(FrameStage::Post, [host = post_host_](FrameBuildContext &frame) { return host->build(frame); });
        installed_ = true;
    }

    void EngineFrameGraph::uninstall() {
        renderer_->set_frame_stage_driver(FrameStage::Scene, {});
        renderer_->set_frame_stage_driver(FrameStage::Post, {});
        installed_ = false;
    }

    void EngineFrameGraph::shutdown() {
        if (installed_) uninstall();
        scene_host_->shutdown();
        post_host_->shutdown();
    }

    std::optional<NodeId> EngineFrameGraph::node(std::string_view feature) const {
        const std::string name = "engine." + std::string(feature);
        if (const auto id = scene_->find_node(name)) return id;
        return post_->find_node(name);
    }

    const std::shared_ptr<GraphDefinition> &EngineFrameGraph::definition_of(std::string_view feature) const {
        return scene_->find_node("engine." + std::string(feature)) ? scene_ : post_;
    }

    std::optional<NodeId> EngineFrameGraph::frame_inputs(FrameStage stage) const { return (stage == FrameStage::Scene ? scene_ : post_)->find_node("engine.frame_inputs"); }

    bool EngineFrameGraph::replace_feature(std::string_view feature, std::shared_ptr<const NodeType> type) {
        if (!type || type->name() != "engine." + std::string(feature)) return false;
        registry_->register_type(std::move(type));
        const usize changed = scene_->refresh_node_types().size() + post_->refresh_node_types().size();
        return changed != 0;
    }

    bool EngineFrameGraph::remove(NodeId id, FrameStage stage) {
        GraphDefinition &definition = *(stage == FrameStage::Scene ? scene_ : post_);
        const auto info = definition.node(id);
        if (!info) return false;
        // Rewire what read each of the node's outputs to what fed the node's input of the same semantic (the sequence chain: sequence_in).
        std::map<std::string, std::pair<NodeId, std::string>> sources; // input pin -> (producer, producer pin)
        for (const EdgeInfo &e : definition.edges_of(id)) {
            if (e.to == id) sources[e.to_pin] = {e.from, e.from_pin};
        }
        const auto input_for_output = [&](const std::string &output_pin) -> std::string {
            if (output_pin == "sequence_out") return "sequence_in";
            const PinDecl *out = info->decl.find_pin(output_pin, PinDirection::Output);
            if (out == nullptr || out->semantic.empty()) return {};
            for (const PinDecl &pin : info->decl.pins) {
                if (pin.direction == PinDirection::Input && pin.semantic == out->semantic) return pin.name;
            }
            return {};
        };
        for (const EdgeInfo &e : definition.edges_of(id)) {
            if (e.from != id) continue;
            const std::string input_name = input_for_output(e.from_pin);
            if (const auto it = sources.find(input_name); !input_name.empty() && it != sources.end()) {
                (void)definition.connect(it->second.first, it->second.second, e.to, e.to_pin, ConnectOptions{e.temporal_frames});
            }
        }
        return definition.remove_node(id).has_value();
    }

    bool EngineFrameGraph::remove_feature(std::string_view feature) {
        const auto id = node(feature);
        if (!id) return false;
        removed_.insert(std::string(feature)); // a feature you took out stays out when new features are synced in
        return remove(*id, scene_->find_node("engine." + std::string(feature)) ? FrameStage::Scene : FrameStage::Post);
    }

    std::expected<NodeId, GraphError> EngineFrameGraph::insert_after(NodeId anchor, FrameStage stage, std::string_view type, std::string name, PropertyBag config) {
        GraphDefinition &definition = *(stage == FrameStage::Scene ? scene_ : post_);
        auto inserted = definition.add_node(type, std::move(name), std::move(config));
        if (!inserted) return inserted;
        const auto info = definition.node(*inserted);
        if (!info || info->decl.find_pin("sequence_in", PinDirection::Input) == nullptr || info->decl.find_pin("sequence_out", PinDirection::Output) == nullptr) {
            (void)definition.remove_node(*inserted);
            return std::unexpected(GraphError{GraphError::Code::InvalidArgument, "a node placed in the engine's frame declares sequence_in / sequence_out pins (add_sequence_pins) so its place in the order is explicit"});
        }
        (void)splice_after(definition, anchor, "sequence_out", *inserted, "sequence_in", "sequence_out");
        return inserted;
    }

} // namespace SFT::Renderer::Graph
