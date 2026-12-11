#pragma once

#include <memory>
#include <string>

#include <Renderer/Graph/Definition.hpp>

#include <FFI/AbiSupport.hpp>

namespace SFT::Ffi {

    /// A node type whose describe and execute steps are the foreign callbacks of `desc` (see `SturdyNodeTypeDesc`), registered under `name`
    /// (`desc.name` is ignored so the frame graph can register the same callbacks as `engine.<feature>`). The callbacks and `desc.user` must stay valid
    /// for as long as the type is registered.
    /// `frame_node`: the type is for the engine's frame graph, so after the describe callback the engine adds the `sequence_in` / `sequence_out` pins when the
    /// callback did not (a node in the frame, or one replacing a feature, keeps its place in the run order through them).
    [[nodiscard]] std::shared_ptr<const Renderer::Graph::NodeType> make_foreign_node_type(std::string name, const SturdyNodeTypeDesc &desc, bool frame_node = false);

} // namespace SFT::Ffi
