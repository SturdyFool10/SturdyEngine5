#pragma once

// Saving, loading, comparing and reusing graph definitions (plans/render-graph-v2.md section 16). The format is versioned JSON that names node
// types, configurations, metadata and connections; it never contains GPU handles, so a graph can be reconstructed in another process or run.

#include <Renderer/Graph/Compiler.hpp>

#include <expected>

namespace SFT::Renderer::Graph {

    inline constexpr u32 graph_format_version = 1;

    /// Serializes the definition (nodes by name, so names must be unique, which `add_node` guarantees).
    [[nodiscard]] UString to_json(const GraphDefinition &definition, bool pretty = true);

    /// Rebuilds a definition from `to_json` output against `registry` (every node type must be registered there). Newer format versions are refused.
    [[nodiscard]] std::expected<std::shared_ptr<GraphDefinition>, GraphError> from_json(const ustr &text, std::shared_ptr<NodeRegistry> registry);

    struct GraphDiff {
        std::vector<UString> added_nodes;
        std::vector<UString> removed_nodes;
        /// Present in both but different type, configuration, flags or metadata.
        std::vector<UString> changed_nodes;
        /// Connections written "node.pin->node.pin".
        std::vector<UString> added_edges;
        std::vector<UString> removed_edges;
        [[nodiscard]] bool empty() const noexcept {
            return added_nodes.empty() && removed_nodes.empty() && changed_nodes.empty() && added_edges.empty() && removed_edges.empty();
        }
    };

    /// What differs between two definitions (matched by node name).
    [[nodiscard]] GraphDiff compare(const GraphDefinition &before, const GraphDefinition &after);

    /// Reusable subgraph templates: register a graph once with its exposed pins and instantiate it wherever it is needed.
    class SubgraphLibrary {
      public:
        void add(UString name, std::shared_ptr<const GraphDefinition> graph, std::vector<SubgraphExposure> exposures);
        [[nodiscard]] bool contains(const ustr &name) const { return templates_.contains(UString{name}); }
        [[nodiscard]] std::vector<UString> names() const;
        /// Adds a subgraph node named `instance_name` using the template.
        [[nodiscard]] std::expected<NodeId, GraphError> instantiate(GraphDefinition &target, const ustr &template_name, UString instance_name) const;
        [[nodiscard]] UString to_json() const;
        [[nodiscard]] static std::expected<SubgraphLibrary, GraphError> from_json(const ustr &text, const std::shared_ptr<NodeRegistry> &registry);

      private:
        struct Template {
            std::shared_ptr<const GraphDefinition> graph;
            std::vector<SubgraphExposure> exposures;
        };
        std::map<UString, Template> templates_;
    };

} // namespace SFT::Renderer::Graph
