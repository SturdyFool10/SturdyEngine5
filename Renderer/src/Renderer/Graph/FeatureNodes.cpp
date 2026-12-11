#include <Renderer/Graph/FeatureNodes.hpp>

namespace SFT::Renderer::Graph {

    void FeatureNodeSources::set(std::string name, FrameFeatureFn feature) {
        auto guard = features_.lock();
        (*guard)[std::move(name)] = std::move(feature);
    }
    void FeatureNodeSources::remove(const std::string &name) {
        auto guard = features_.lock();
        guard->erase(name);
    }
    FrameFeatureFn FeatureNodeSources::find(const std::string &name) const {
        auto guard = features_.lock();
        const auto it = guard->find(name);
        return it == guard->end() ? FrameFeatureFn{} : it->second;
    }

    void register_feature_nodes(NodeRegistry &registry, std::shared_ptr<FeatureNodeSources> sources) {
        registry.register_type(std::make_shared<FunctionNodeType>(
            "feature.run",
            [](NodeDecl &decl, const PropertyBag &) {
                decl.kind = NodeKind::Cpu;
                decl.side_effect = true;
                PinDecl after;
                after.name = "after";
                after.direction = PinDirection::Input;
                after.type = "value";
                after.optional = true;
                after.access = AccessKind::Token;
                decl.pins.push_back(std::move(after));
                PinDecl out;
                out.name = "out";
                out.direction = PinDirection::Output;
                out.type = "value";
                out.access = AccessKind::Token;
                out.resource = ResourceDesc::value();
                decl.pins.push_back(std::move(out));
            },
            [sources](ExecuteContext &ctx) -> NodeResult {
                auto &lc = *ctx.backend_as<LoweringContext>();
                if (lc.frame == nullptr) return std::unexpected(NodeError{NodeError::Code::Unsupported, "feature.run runs inside a frame host"});
                const std::string name = ctx.config->get_string("feature");
                const FrameFeatureFn feature = sources->find(name);
                if (!feature) return std::unexpected(NodeError{NodeError::Code::InvalidInput, "no frame feature named '" + name + "'"});
                const Core::RendererResult result = feature(*lc.frame);
                if (!result) return std::unexpected(NodeError{NodeError::Code::Failed, "feature '" + name + "': " + result.error().message});
                return {};
            }));
    }

} // namespace SFT::Renderer::Graph
