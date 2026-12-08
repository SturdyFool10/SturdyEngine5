#pragma once

#include <Audio/AudioBuffer.hpp>
#include <Audio/Channels.hpp>
#include <Audio/Effects.hpp>
#include <Audio/Source.hpp>

#include <Foundation/Foundation.hpp>

#include <atomic>
#include <memory>
#include <span>
#include <string>
#include <vector>

/// Modular routing: a graph of audio nodes connected however you like. Any effect (a catalog effect, a graph of your own, a node a C or Rust
/// program supplied) and any source (a decoded sound, a live feed, a synthesis patch, a foreign generator) can be a node; mixers, channel
/// matrices, delays, a sidechain ducker and a block-delayed feedback return join them. A finished graph runs as one effect (on a bus or a
/// single voice) or as one source (a voice of its own), so parallel chains, sends and returns, sidechains and feedback are all just wiring.
///
/// Rules of the road:
///  - The graph works at one block size (the one it is prepared for): no allocation, locks or I/O while processing.
///  - A connection copies channel `i` to channel `i`; extra channels are dropped or left silent, and a mono signal feeds every channel of
///    a wider input. Use a matrix node to fold or spread by role.
///  - The graph is acyclic except through a feedback node, which delays its input by exactly one block and so allows loops.
///  - Every node's parameters appear as one list (`node.parameter`), settable from any thread by index or name, applied at the start of the
///    next block: that is what makes a graph a target for game-parameter mappings and for automation.
namespace SFT::Audio {

    using NodeId = u32;
    inline constexpr NodeId no_node = 0xFFFFFFFFu;

    enum class NodeKind : u8 {
        Input,    ///< audio fed in from outside (`process`'s inputs)
        Output,   ///< audio handed back (`process`'s outputs)
        Effect,   ///< any `AudioEffect`, processed in place on the sum of what is connected to it
        Source,   ///< any `DataSource`: a generator with no inputs
        Mixer,    ///< the sum of its inputs, each at its connection's gain
        Matrix,   ///< channel matrix: N input channels to M output channels with a gain per pair
        Delay,    ///< a plain delay line (any length up to its maximum) with feedback and mix
        Feedback, ///< a one-block delay: the way back around a loop
        Ducker,   ///< sidechain ducker: port 0 is the signal, port 1 the key whose level lowers it
    };

    [[nodiscard]] const char *node_kind_name(NodeKind kind) noexcept;

    struct GraphNodeInfo {
        NodeId id = 0;
        UString name;
        UString kind;
        u32 channels = 0;
        UString detail; ///< the effect's or source's own name
        std::vector<EffectInfo> effects; ///< for an effect node: its full description
        std::vector<SourceInfo> sources; ///< for a source node
    };

    struct GraphConnectionInfo {
        NodeId from = 0;
        NodeId to = 0;
        u32 port = 0;
        f32 gain = 1.0f;
    };

    struct GraphInfo {
        std::vector<GraphNodeInfo> nodes;
        std::vector<GraphConnectionInfo> connections;
        std::vector<NodeId> order; ///< the order the nodes run in (empty before `compile`)
        std::vector<ParameterState> parameters;
        u32 sample_rate = 0;
        u32 block_frames = 0;
        u32 latency_frames = 0; ///< the longest path through effects' look-ahead (feedback loops add a block)
    };

    [[nodiscard]] std::string to_json(const GraphInfo &info);

    class DspGraph {
      public:
        DspGraph();
        ~DspGraph();
        DspGraph(const DspGraph &) = delete;
        DspGraph &operator=(const DspGraph &) = delete;

        // ---- building (one thread, before `compile`) ---------------------------------------------------------------------------
        /// External input number `index` (in the order inputs were added) feeds this node.
        NodeId add_input(u32 channels, UString name = "input");
        NodeId add_output(u32 channels, UString name = "output");
        /// The effect works in place on `channels` channels. It is prepared by `prepare`.
        NodeId add_effect(std::unique_ptr<AudioEffect> effect, u32 channels, UString name = {});
        /// A generator. Sources at another rate than the graph's are converted.
        NodeId add_source(std::shared_ptr<DataSource> source, UString name = {});
        NodeId add_mixer(u32 channels, UString name = "mixer");
        /// `gains` is row-major `[output][input]`, `outputs * inputs` values.
        NodeId add_matrix(u32 inputs, u32 outputs, std::span<const f32> gains, UString name = "matrix");
        /// A delay of `seconds` (up to `max_seconds`), with `feedback` (0..0.99) and `mix` of the delayed signal (1 = only delayed).
        NodeId add_delay(u32 channels, f32 max_seconds, f32 seconds, f32 feedback = 0.0f, f32 mix = 1.0f, UString name = "delay");
        NodeId add_feedback(u32 channels, UString name = "feedback");
        /// Lowers the signal on port 0 when the key on port 1 is louder than `threshold_db`, by up to `depth_db`.
        NodeId add_ducker(u32 channels, f32 threshold_db = -30.0f, f32 depth_db = 12.0f, f32 attack_ms = 10.0f, f32 release_ms = 200.0f, UString name = "ducker");

        /// Connects `from` to `to` (port 1 of a ducker is its key). False when a node is unknown or the target takes no such port.
        bool connect(NodeId from, NodeId to, u32 port = 0, f32 gain = 1.0f);
        bool disconnect(NodeId from, NodeId to, u32 port = 0);

        /// Orders the nodes and builds the parameter list. Fails (with a reason) on a loop that does not pass through a feedback node,
        /// or an effect node with no way to be reached from an input or source and no output to reach.
        [[nodiscard]] bool compile(std::string *error = nullptr);
        [[nodiscard]] bool compiled() const noexcept;

        // ---- running ----------------------------------------------------------------------------------------------------------------
        /// Sets up for `sample_rate` and blocks of exactly `block_frames` (allocates). Call before `process`, again if either changes.
        void prepare(f32 sample_rate, u32 block_frames);
        /// Runs one block: `inputs[i]` feeds the i-th input node, the i-th output node's result is written to `outputs[i]`: the channels
        /// the output node has are overwritten and any further channels of the buffer are left as they are (so an input buffer can also be
        /// the output buffer: an in-place effect passes through the channels the graph does not use). Buffers must be `block_frames` long.
        void process(std::span<const AudioBuffer *const> inputs, std::span<AudioBuffer *const> outputs);
        void reset();

        // ---- parameters: every node's, flattened as "node.parameter" ------------------------------------------------------------
        [[nodiscard]] std::span<const ParameterInfo> parameters() const noexcept;
        [[nodiscard]] u32 parameter_count() const noexcept;
        /// Safe from any thread; takes effect at the start of the next block.
        void set_parameter(u32 index, f32 value) noexcept;
        bool set_parameter(const ustr &name, f32 value) noexcept;
        [[nodiscard]] f32 parameter(u32 index) const noexcept;
        [[nodiscard]] u32 find_parameter(const ustr &name) const noexcept;

        // ---- facts -------------------------------------------------------------------------------------------------------------------
        [[nodiscard]] u32 input_count() const noexcept;
        [[nodiscard]] u32 output_count() const noexcept;
        [[nodiscard]] u32 input_channels(u32 index) const noexcept;
        [[nodiscard]] u32 output_channels(u32 index) const noexcept;
        [[nodiscard]] u32 latency_frames() const noexcept;
        [[nodiscard]] u32 tail_frames() const noexcept;
        [[nodiscard]] f32 sample_rate() const noexcept;
        [[nodiscard]] u32 block_frames() const noexcept;
        [[nodiscard]] GraphInfo describe() const;
        /// The node's id by name, or `no_node`.
        [[nodiscard]] NodeId find_node(const ustr &name) const noexcept;

        struct Impl;

      private:
        std::unique_ptr<Impl> impl_;
    };

    /// A graph with one input and one output used as an effect: on a bus, on a voice, inside another graph, or offline.
    class GraphEffect final : public AudioEffect {
      public:
        explicit GraphEffect(std::shared_ptr<DspGraph> graph, UString name = "Graph");

        void process(AudioBuffer &buffer) override;
        void prepare(f32 sample_rate, u32 channels, u32 max_frames) override;
        void reset() override;
        [[nodiscard]] u32 latency_frames() const override;
        [[nodiscard]] u32 tail_frames() const override;
        [[nodiscard]] ustr name() const override { return name_.cpp_string_view(); }
        [[nodiscard]] std::span<const ParameterInfo> parameters() const override;
        void set_parameter(u32 index, f32 value) override;
        using AudioEffect::set_parameter;
        [[nodiscard]] f32 parameter(u32 index) const override;
        [[nodiscard]] Format format() const override { return format_; }

        [[nodiscard]] const std::shared_ptr<DspGraph> &graph() const noexcept { return graph_; }

      private:
        std::shared_ptr<DspGraph> graph_;
        UString name_;
        Format format_;
        AudioBuffer staging_in_, staging_out_;
    };

    /// A graph with no inputs and one output used as a source: generators wired through effects, played by a voice like any sound.
    class GraphSource final : public DataSource {
      public:
        /// `sample_rate` is what the graph (and the source) runs at; the graph is prepared for the engine's block size on the first read.
        GraphSource(std::shared_ptr<DspGraph> graph, u32 sample_rate, u32 block_frames);

        u32 channel_count() const override;
        u32 sample_rate() const override { return sample_rate_; }
        u32 read(AudioBuffer &out, u32 frames) override;
        UString kind() const override { return "graph"; }
        void describe(SourceInfo &info) const override;

        [[nodiscard]] const std::shared_ptr<DspGraph> &graph() const noexcept { return graph_; }
        /// Safe from any thread.
        void set_parameter(u32 index, f32 value) noexcept { graph_->set_parameter(index, value); }
        bool set_parameter(const ustr &name, f32 value) noexcept { return graph_->set_parameter(name, value); }

      private:
        std::shared_ptr<DspGraph> graph_;
        u32 sample_rate_;
        u32 block_frames_;
        AudioBuffer block_;
        u32 block_read_ = 0; ///< frames of `block_` already handed out
    };

} // namespace SFT::Audio
