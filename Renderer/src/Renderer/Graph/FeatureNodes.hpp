#pragma once

// Existing frame features as graph nodes. The engine's frame is a list of `FrameFeature`s that declare passes into the frame's RenderGraph; the node
// graph lowers into the same RenderGraph (see GraphFrameHost). `feature.run` runs any registered feature from inside the graph, so a feature (one of
// the engine's own, or an application's) can be ordered by graph dependencies, switched on and off by editing a node, serialized with the rest of the
// graph and replaced like any node, without rewriting it.
//
// ```cpp
// auto features = std::make_shared<FeatureNodeSources>();
// features->set("my_lens_flare", my_feature_fn);
// register_feature_nodes(*registry, features);
// rec.add_node("feature.run", "flare", {{"feature", std::string("my_lens_flare")}});
// ```
//
// The node has an optional `after` input and an `out` token output (type "value"): connect `out` to another feature node's `after` to run one
// feature after another. It runs only inside a frame host.

#include <Renderer/FramePipeline.hpp>
#include <Renderer/Graph/Lowering.hpp>

namespace SFT::Renderer::Graph {

    class FeatureNodeSources {
      public:
        void set(std::string name, FrameFeatureFn feature);
        void remove(const std::string &name);
        [[nodiscard]] FrameFeatureFn find(const std::string &name) const;

      private:
        mutable Async::Mutex<std::map<std::string, FrameFeatureFn>> features_;
    };

    /// Registers `feature.run` (config `feature`: the name in `sources`).
    void register_feature_nodes(NodeRegistry &registry, std::shared_ptr<FeatureNodeSources> sources);

} // namespace SFT::Renderer::Graph
