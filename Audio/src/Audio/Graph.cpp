#include <Audio/Graph.hpp>

#include <Audio/Patch.hpp>

#include <algorithm>
#include <cmath>
#include <format>

namespace SFT::Audio {

    const char *node_kind_name(NodeKind kind) noexcept {
        switch (kind) {
            case NodeKind::Input: return "input";
            case NodeKind::Output: return "output";
            case NodeKind::Effect: return "effect";
            case NodeKind::Source: return "source";
            case NodeKind::Mixer: return "mixer";
            case NodeKind::Matrix: return "matrix";
            case NodeKind::Delay: return "delay";
            case NodeKind::Feedback: return "feedback";
            case NodeKind::Ducker: return "ducker";
        }
        return "unknown";
    }

    namespace {

        struct Edge {
            NodeId from = 0;
            NodeId to = 0;
            u32 port = 0;
            f32 gain = 1.0f;
        };

        struct Node {
            NodeKind kind = NodeKind::Mixer;
            UString name;
            u32 channels = 0;

            std::unique_ptr<AudioEffect> effect;
            std::shared_ptr<DataSource> source;
            std::shared_ptr<DataSource> playing; ///< `source`, wrapped when its rate differs from the graph's

            u32 matrix_in = 0;
            std::vector<f32> matrix; // [output][input]

            // Delay
            f32 max_seconds = 0.0f;
            std::vector<DelayLine> lines;

            // Parameters of the node itself (effects bring their own).
            std::vector<ParameterInfo> local_params;
            std::vector<f32> local_values;

            // Ducker state
            f32 duck_gain = 1.0f;

            u32 io_index = 0; // which external input / output this node is

            AudioBuffer out;
            AudioBuffer key;   // ducker port 1
            AudioBuffer stored; // feedback: last block's input
            AudioBuffer in;     // matrix: the gathered input
        };

        struct ParameterBinding {
            NodeId node = 0;
            u32 index = 0; // into the effect's parameters or the node's local ones
        };

        ParameterInfo make_parameter(const char *name, const char *unit, f32 minimum, f32 maximum, f32 default_value, bool logarithmic = false) {
            ParameterInfo info;
            info.name = name;
            info.unit = unit;
            info.minimum = minimum;
            info.maximum = maximum;
            info.default_value = default_value;
            info.logarithmic = logarithmic;
            return info;
        }

        /// `dst += src * gain`, channel for channel; a mono source feeds every channel.
        void mix_into(AudioBuffer &dst, const AudioBuffer &src, f32 gain) noexcept {
            const u32 frames = std::min(dst.frames(), src.frames());
            if (src.channels() == 1) {
                for (u32 c = 0; c < dst.channels(); ++c) {
                    f32 *d = dst.data(c);
                    const f32 *s = src.data(0);
                    for (u32 i = 0; i < frames; ++i) d[i] += s[i] * gain;
                }
                return;
            }
            const u32 channels = std::min(dst.channels(), src.channels());
            for (u32 c = 0; c < channels; ++c) {
                f32 *d = dst.data(c);
                const f32 *s = src.data(c);
                for (u32 i = 0; i < frames; ++i) d[i] += s[i] * gain;
            }
        }

        f32 one_pole(f32 sample_rate, f32 milliseconds) noexcept {
            return milliseconds <= 0.0f ? 0.0f : std::exp(-1.0f / (milliseconds * 0.001f * sample_rate));
        }

    } // namespace

    struct DspGraph::Impl {
        std::vector<Node> nodes;
        std::vector<Edge> edges;
        std::vector<NodeId> order;       // evaluation order (feedback nodes excluded)
        std::vector<NodeId> feedbacks;
        std::vector<NodeId> input_nodes, output_nodes;
        bool is_compiled = false;
        bool is_prepared = false;
        f32 rate = 48000.0f;
        u32 frames = 0;

        std::vector<ParameterBinding> bindings;
        std::vector<ParameterInfo> infos;
        std::unique_ptr<std::atomic<f32>[]> pending;
        std::vector<f32> applied;

        [[nodiscard]] bool valid(NodeId id) const noexcept { return id < nodes.size(); }

        UString unique_name(UString wanted, const char *fallback) {
            if (wanted.empty()) wanted = fallback;
            UString name = wanted;
            for (u32 n = 2;; ++n) {
                const bool taken = std::any_of(nodes.begin(), nodes.end(), [&](const Node &node) { return node.name == name; });
                if (!taken) return name;
                name = UString{std::format("{}_{}", wanted.cpp_string_view(), n)};
            }
        }

        NodeId add(Node node) {
            nodes.push_back(std::move(node));
            is_compiled = false;
            return static_cast<NodeId>(nodes.size() - 1);
        }

        static PatchSource *patch_of(const Node &n) { return n.kind == NodeKind::Source ? dynamic_cast<PatchSource *>(n.source.get()) : nullptr; }

        std::span<const ParameterInfo> node_infos(const Node &n) const {
            if (n.kind == NodeKind::Effect && n.effect) return n.effect->parameters();
            if (const PatchSource *patch = patch_of(n)) return patch->param_infos(); // a synthesis patch's named controls
            return n.local_params;
        }

        void apply(const ParameterBinding &b, f32 value) {
            Node &n = nodes[b.node];
            if (n.kind == NodeKind::Effect && n.effect) {
                n.effect->set_parameter(b.index, value);
            } else if (PatchSource *patch = patch_of(n)) {
                patch->set_param(static_cast<usize>(b.index), value);
            } else if (b.index < n.local_values.size()) {
                const ParameterInfo &info = n.local_params[b.index];
                n.local_values[b.index] = std::clamp(value, info.minimum, info.maximum);
            }
        }

        void apply_pending() {
            for (usize i = 0; i < bindings.size(); ++i) {
                const f32 value = pending[i].load(std::memory_order_relaxed);
                if (value != applied[i]) {
                    applied[i] = value;
                    apply(bindings[i], value);
                }
            }
        }

        void gather(Node &node, AudioBuffer &dst, u32 port, NodeId self) {
            for (const Edge &e : edges) {
                if (e.to == self && e.port == port) {
                    mix_into(dst, nodes[e.from].out, e.gain);
                }
            }
        }
    };

    DspGraph::DspGraph() : impl_(std::make_unique<Impl>()) {}
    DspGraph::~DspGraph() = default;

    NodeId DspGraph::add_input(u32 channels, UString name) {
        Node n;
        n.kind = NodeKind::Input;
        n.channels = std::max(channels, 1u);
        n.name = impl_->unique_name(std::move(name), "input");
        n.io_index = static_cast<u32>(impl_->input_nodes.size());
        const NodeId id = impl_->add(std::move(n));
        impl_->input_nodes.push_back(id);
        return id;
    }

    NodeId DspGraph::add_output(u32 channels, UString name) {
        Node n;
        n.kind = NodeKind::Output;
        n.channels = std::max(channels, 1u);
        n.name = impl_->unique_name(std::move(name), "output");
        n.io_index = static_cast<u32>(impl_->output_nodes.size());
        const NodeId id = impl_->add(std::move(n));
        impl_->output_nodes.push_back(id);
        return id;
    }

    NodeId DspGraph::add_effect(std::unique_ptr<AudioEffect> effect, u32 channels, UString name) {
        if (!effect) return no_node;
        Node n;
        n.kind = NodeKind::Effect;
        n.channels = std::max(channels, 1u);
        n.name = impl_->unique_name(name.empty() ? UString{effect->name().cpp_string_view()} : std::move(name), "effect");
        n.effect = std::move(effect);
        return impl_->add(std::move(n));
    }

    NodeId DspGraph::add_source(std::shared_ptr<DataSource> source, UString name) {
        if (!source) return no_node;
        Node n;
        n.kind = NodeKind::Source;
        n.channels = std::max(source->channel_count(), 1u);
        n.name = impl_->unique_name(std::move(name), "source");
        n.source = std::move(source);
        return impl_->add(std::move(n));
    }

    NodeId DspGraph::add_mixer(u32 channels, UString name) {
        Node n;
        n.kind = NodeKind::Mixer;
        n.channels = std::max(channels, 1u);
        n.name = impl_->unique_name(std::move(name), "mixer");
        return impl_->add(std::move(n));
    }

    NodeId DspGraph::add_matrix(u32 inputs, u32 outputs, std::span<const f32> gains, UString name) {
        if (inputs == 0 || outputs == 0 || gains.size() < static_cast<usize>(inputs) * outputs) return no_node;
        Node n;
        n.kind = NodeKind::Matrix;
        n.channels = outputs;
        n.matrix_in = inputs;
        n.matrix.assign(gains.begin(), gains.begin() + static_cast<std::ptrdiff_t>(static_cast<usize>(inputs) * outputs));
        n.name = impl_->unique_name(std::move(name), "matrix");
        return impl_->add(std::move(n));
    }

    NodeId DspGraph::add_delay(u32 channels, f32 max_seconds, f32 seconds, f32 feedback, f32 mix, UString name) {
        Node n;
        n.kind = NodeKind::Delay;
        n.channels = std::max(channels, 1u);
        n.max_seconds = std::max(max_seconds, 0.001f);
        n.name = impl_->unique_name(std::move(name), "delay");
        n.local_params = {make_parameter("time", "s", 0.0f, n.max_seconds, std::clamp(seconds, 0.0f, n.max_seconds)),
                          make_parameter("feedback", "", 0.0f, 0.99f, std::clamp(feedback, 0.0f, 0.99f)),
                          make_parameter("mix", "", 0.0f, 1.0f, std::clamp(mix, 0.0f, 1.0f))};
        for (const ParameterInfo &p : n.local_params) n.local_values.push_back(p.default_value);
        return impl_->add(std::move(n));
    }

    NodeId DspGraph::add_feedback(u32 channels, UString name) {
        Node n;
        n.kind = NodeKind::Feedback;
        n.channels = std::max(channels, 1u);
        n.name = impl_->unique_name(std::move(name), "feedback");
        const NodeId id = impl_->add(std::move(n));
        impl_->feedbacks.push_back(id);
        return id;
    }

    NodeId DspGraph::add_ducker(u32 channels, f32 threshold_db, f32 depth_db, f32 attack_ms, f32 release_ms, UString name) {
        Node n;
        n.kind = NodeKind::Ducker;
        n.channels = std::max(channels, 1u);
        n.name = impl_->unique_name(std::move(name), "ducker");
        n.local_params = {make_parameter("threshold", "dB", -80.0f, 0.0f, std::clamp(threshold_db, -80.0f, 0.0f)),
                          make_parameter("depth", "dB", 0.0f, 80.0f, std::clamp(depth_db, 0.0f, 80.0f)),
                          make_parameter("attack", "ms", 0.1f, 500.0f, std::clamp(attack_ms, 0.1f, 500.0f), true),
                          make_parameter("release", "ms", 1.0f, 3000.0f, std::clamp(release_ms, 1.0f, 3000.0f), true)};
        for (const ParameterInfo &p : n.local_params) n.local_values.push_back(p.default_value);
        return impl_->add(std::move(n));
    }

    bool DspGraph::connect(NodeId from, NodeId to, u32 port, f32 gain) {
        Impl &m = *impl_;
        if (!m.valid(from) || !m.valid(to) || from == to) return false;
        const NodeKind source_kind = m.nodes[from].kind, target_kind = m.nodes[to].kind;
        if (source_kind == NodeKind::Output || target_kind == NodeKind::Input || target_kind == NodeKind::Source) return false;
        const bool takes_key = target_kind == NodeKind::Ducker || (target_kind == NodeKind::Effect && m.nodes[to].effect && m.nodes[to].effect->accepts_sidechain());
        if (port > (takes_key ? 1u : 0u)) return false;
        for (Edge &e : m.edges) {
            if (e.from == from && e.to == to && e.port == port) {
                e.gain = gain; // reconnecting changes the gain
                return true;
            }
        }
        m.edges.push_back(Edge{from, to, port, gain});
        m.is_compiled = false;
        return true;
    }

    bool DspGraph::disconnect(NodeId from, NodeId to, u32 port) {
        Impl &m = *impl_;
        const auto it = std::remove_if(m.edges.begin(), m.edges.end(), [&](const Edge &e) { return e.from == from && e.to == to && e.port == port; });
        const bool found = it != m.edges.end();
        m.edges.erase(it, m.edges.end());
        if (found) m.is_compiled = false;
        return found;
    }

    bool DspGraph::compile(std::string *error) {
        Impl &m = *impl_;
        const auto fail = [&](std::string message) {
            if (error != nullptr) *error = std::move(message);
            return false;
        };
        // Kahn's algorithm over every edge except those leaving a feedback node (its output is last block's input, so it is available
        // before anything runs): what is left over is a loop with no feedback node in it.
        const usize count = m.nodes.size();
        std::vector<u32> pending_inputs(count, 0);
        std::vector<std::vector<NodeId>> followers(count);
        for (const Edge &e : m.edges) {
            // A feedback node's output is last block's input and its input is taken after everything else ran: neither side orders anything.
            if (m.nodes[e.from].kind == NodeKind::Feedback || m.nodes[e.to].kind == NodeKind::Feedback) continue;
            ++pending_inputs[e.to];
            followers[e.from].push_back(e.to);
        }
        std::vector<NodeId> ready;
        for (NodeId id = 0; id < count; ++id) {
            if (pending_inputs[id] == 0 && m.nodes[id].kind != NodeKind::Feedback) ready.push_back(id);
        }
        m.order.clear();
        while (!ready.empty()) {
            const NodeId id = ready.back();
            ready.pop_back();
            m.order.push_back(id);
            for (const NodeId next : followers[id]) {
                if (--pending_inputs[next] == 0) ready.push_back(next);
            }
        }
        usize ordered_feedbacks = 0;
        for (const Node &n : m.nodes) ordered_feedbacks += n.kind == NodeKind::Feedback ? 1 : 0;
        if (m.order.size() + ordered_feedbacks != count) {
            std::string names;
            for (NodeId id = 0; id < count; ++id) {
                if (pending_inputs[id] > 0 && m.nodes[id].kind != NodeKind::Feedback) {
                    names += (names.empty() ? "" : ", ") + std::string{m.nodes[id].name.cpp_string_view()};
                }
            }
            return fail("the graph has a loop that does not pass through a feedback node (" + names + ")");
        }

        // The parameter list: every node's parameters as "node.parameter".
        m.bindings.clear();
        m.infos.clear();
        std::vector<f32> initial;
        for (NodeId id = 0; id < count; ++id) {
            Node &n = m.nodes[id];
            const std::span<const ParameterInfo> infos = m.node_infos(n);
            for (u32 i = 0; i < infos.size(); ++i) {
                ParameterInfo flattened = infos[i];
                flattened.name = UString{std::format("{}.{}", n.name.cpp_string_view(), infos[i].name.cpp_string_view())};
                m.infos.push_back(std::move(flattened));
                m.bindings.push_back(ParameterBinding{id, i});
                if (n.kind == NodeKind::Effect && n.effect) {
                    initial.push_back(n.effect->parameter(i));
                } else if (const PatchSource *patch = Impl::patch_of(n)) {
                    initial.push_back(patch->param_value(i));
                } else {
                    initial.push_back(n.local_values[i]);
                }
            }
        }
        m.pending = std::make_unique<std::atomic<f32>[]>(std::max<usize>(m.bindings.size(), 1));
        m.applied = initial;
        for (usize i = 0; i < initial.size(); ++i) m.pending[i].store(initial[i], std::memory_order_relaxed);
        m.is_compiled = true;
        return true;
    }

    bool DspGraph::compiled() const noexcept { return impl_->is_compiled; }

    void DspGraph::prepare(f32 sample_rate, u32 block_frames) {
        Impl &m = *impl_;
        m.rate = sample_rate;
        m.frames = std::max(block_frames, 1u);
        for (Node &n : m.nodes) {
            n.out.resize(n.channels, m.frames);
            if (n.kind == NodeKind::Ducker || (n.kind == NodeKind::Effect && n.effect && n.effect->accepts_sidechain())) n.key.resize(n.channels, m.frames);
            if (n.kind == NodeKind::Feedback) n.stored.resize(n.channels, m.frames);
            if (n.kind == NodeKind::Matrix) n.in.resize(n.matrix_in, m.frames);
            if (n.kind == NodeKind::Effect && n.effect) n.effect->prepare(sample_rate, n.channels, m.frames);
            if (n.kind == NodeKind::Source && n.source) {
                n.playing = n.source;
                if (static_cast<f32>(n.source->sample_rate()) != sample_rate) {
                    n.playing = std::make_shared<RateConverter>(n.source, m.frames, static_cast<u32>(sample_rate));
                }
            }
            if (n.kind == NodeKind::Delay) {
                const u32 capacity = static_cast<u32>(n.max_seconds * sample_rate) + 4;
                n.lines.assign(n.channels, DelayLine(capacity));
            }
            n.duck_gain = 1.0f;
        }
        m.is_prepared = true;
    }

    void DspGraph::reset() {
        Impl &m = *impl_;
        for (Node &n : m.nodes) {
            if (n.effect) n.effect->reset();
            for (DelayLine &line : n.lines) line.clear();
            if (n.stored.channels() > 0) n.stored.clear();
            n.duck_gain = 1.0f;
        }
    }

    void DspGraph::process(std::span<const AudioBuffer *const> inputs, std::span<AudioBuffer *const> outputs) {
        Impl &m = *impl_;
        if (!m.is_compiled || !m.is_prepared) {
            for (AudioBuffer *out : outputs) {
                if (out != nullptr) out->clear();
            }
            return;
        }
        const u32 frames = m.frames;
        m.apply_pending();

        // Feedback nodes put out what they were given last block.
        for (const NodeId id : m.feedbacks) {
            Node &n = m.nodes[id];
            n.out.clear();
            mix_into(n.out, n.stored, 1.0f);
        }

        for (const NodeId id : m.order) {
            Node &n = m.nodes[id];
            switch (n.kind) {
                case NodeKind::Input: {
                    n.out.clear();
                    if (n.io_index < inputs.size() && inputs[n.io_index] != nullptr) {
                        mix_into(n.out, *inputs[n.io_index], 1.0f);
                    }
                    break;
                }
                case NodeKind::Source: {
                    n.out.clear();
                    if (n.playing) {
                        // Read into a block of the source's own channel count (it may differ from what the node reports after a wrapper).
                        (void)n.playing->read(n.out, frames);
                    }
                    break;
                }
                case NodeKind::Mixer:
                case NodeKind::Output: {
                    n.out.clear();
                    m.gather(n, n.out, 0, id);
                    break;
                }
                case NodeKind::Effect: {
                    n.out.clear();
                    m.gather(n, n.out, 0, id);
                    if (n.effect) {
                        if (n.key.channels() > 0) {
                            // A keyed effect (compressor, gate, ducker) listens to what is connected to port 1, or to its own input if nothing is.
                            n.key.clear();
                            m.gather(n, n.key, 1, id);
                            const bool keyed = std::any_of(m.edges.begin(), m.edges.end(), [id](const Edge &e) { return e.to == id && e.port == 1; });
                            n.effect->set_sidechain(keyed ? &n.key : nullptr);
                        }
                        n.effect->process(n.out);
                    }
                    break;
                }
                case NodeKind::Matrix: {
                    n.in.clear();
                    m.gather(n, n.in, 0, id);
                    n.out.clear();
                    for (u32 o = 0; o < n.channels; ++o) {
                        for (u32 i = 0; i < n.matrix_in; ++i) {
                            const f32 gain = n.matrix[static_cast<usize>(o) * n.matrix_in + i];
                            if (gain != 0.0f) n.out.add_channel(o, n.in, i, gain, frames);
                        }
                    }
                    break;
                }
                case NodeKind::Delay: {
                    n.out.clear();
                    m.gather(n, n.out, 0, id);
                    const f32 seconds = n.local_values[0], feedback = n.local_values[1], mix = n.local_values[2];
                    const f32 delay = std::max(1.0f, seconds * m.rate);
                    for (u32 c = 0; c < n.channels; ++c) {
                        f32 *x = n.out.data(c);
                        DelayLine &line = n.lines[c];
                        for (u32 i = 0; i < frames; ++i) {
                            const f32 delayed = line.read(delay);
                            line.write(x[i] + delayed * feedback);
                            x[i] = x[i] * (1.0f - mix) + delayed * mix;
                        }
                    }
                    break;
                }
                case NodeKind::Ducker: {
                    n.out.clear();
                    n.key.clear();
                    m.gather(n, n.out, 0, id);
                    m.gather(n, n.key, 1, id);
                    const f32 threshold = std::pow(10.0f, n.local_values[0] / 20.0f);
                    const f32 ducked = std::pow(10.0f, -n.local_values[1] / 20.0f);
                    const f32 attack = one_pole(m.rate, n.local_values[2]), release = one_pole(m.rate, n.local_values[3]);
                    for (u32 i = 0; i < frames; ++i) {
                        f32 level = 0.0f;
                        for (u32 c = 0; c < n.channels; ++c) level = std::max(level, std::fabs(n.key.data(c)[i]));
                        const f32 target = level > threshold ? ducked : 1.0f;
                        const f32 coefficient = target < n.duck_gain ? attack : release;
                        n.duck_gain = target + (n.duck_gain - target) * coefficient;
                        for (u32 c = 0; c < n.channels; ++c) n.out.data(c)[i] *= n.duck_gain;
                    }
                    break;
                }
                case NodeKind::Feedback: break; // not in the order
            }
        }

        // What the feedback nodes were given becomes next block's output.
        for (const NodeId id : m.feedbacks) {
            Node &n = m.nodes[id];
            n.stored.clear();
            m.gather(n, n.stored, 0, id);
        }

        // Hand the results back. The channels an output node has are overwritten (the rest of a buffer is left alone, so an in-place
        // effect passes the channels the graph does not touch).
        for (usize j = 0; j < m.output_nodes.size() && j < outputs.size(); ++j) {
            AudioBuffer *out = outputs[j];
            if (out == nullptr) continue;
            const Node &n = m.nodes[m.output_nodes[j]];
            const u32 channels = std::min(n.channels, out->channels());
            for (u32 c = 0; c < channels; ++c) out->clear_channel(c);
            mix_into(*out, n.out, 1.0f);
        }
    }

    std::span<const ParameterInfo> DspGraph::parameters() const noexcept { return impl_->infos; }
    u32 DspGraph::parameter_count() const noexcept { return static_cast<u32>(impl_->infos.size()); }

    void DspGraph::set_parameter(u32 index, f32 value) noexcept {
        Impl &m = *impl_;
        if (index < m.infos.size() && m.pending) {
            m.pending[index].store(std::clamp(value, m.infos[index].minimum, m.infos[index].maximum), std::memory_order_relaxed);
        }
    }

    bool DspGraph::set_parameter(const ustr &name, f32 value) noexcept {
        const u32 index = find_parameter(name);
        if (index >= impl_->infos.size()) return false;
        set_parameter(index, value);
        return true;
    }

    f32 DspGraph::parameter(u32 index) const noexcept {
        const Impl &m = *impl_;
        return index < m.infos.size() && m.pending ? m.pending[index].load(std::memory_order_relaxed) : 0.0f;
    }

    u32 DspGraph::find_parameter(const ustr &name) const noexcept {
        const Impl &m = *impl_;
        for (u32 i = 0; i < m.infos.size(); ++i) {
            if (m.infos[i].name == name) return i;
        }
        return static_cast<u32>(m.infos.size());
    }

    u32 DspGraph::input_count() const noexcept { return static_cast<u32>(impl_->input_nodes.size()); }
    u32 DspGraph::output_count() const noexcept { return static_cast<u32>(impl_->output_nodes.size()); }
    u32 DspGraph::input_channels(u32 index) const noexcept { return index < impl_->input_nodes.size() ? impl_->nodes[impl_->input_nodes[index]].channels : 0; }
    u32 DspGraph::output_channels(u32 index) const noexcept { return index < impl_->output_nodes.size() ? impl_->nodes[impl_->output_nodes[index]].channels : 0; }
    f32 DspGraph::sample_rate() const noexcept { return impl_->rate; }
    u32 DspGraph::block_frames() const noexcept { return impl_->frames; }

    u32 DspGraph::latency_frames() const noexcept {
        const Impl &m = *impl_;
        std::vector<u32> through(m.nodes.size(), 0);
        u32 longest = 0;
        for (const NodeId id : m.order) {
            u32 incoming = 0;
            for (const Edge &e : m.edges) {
                if (e.to == id) {
                    incoming = std::max(incoming, m.nodes[e.from].kind == NodeKind::Feedback ? m.frames : through[e.from]);
                }
            }
            const Node &n = m.nodes[id];
            through[id] = incoming + (n.kind == NodeKind::Effect && n.effect ? n.effect->latency_frames() : 0);
            longest = std::max(longest, through[id]);
        }
        return longest;
    }

    u32 DspGraph::tail_frames() const noexcept {
        const Impl &m = *impl_;
        u32 tail = 0;
        for (const Node &n : m.nodes) {
            if (n.kind == NodeKind::Effect && n.effect) tail = std::max(tail, n.effect->tail_frames());
            if (n.kind == NodeKind::Delay) tail = std::max(tail, static_cast<u32>(n.max_seconds * m.rate * 4.0f));
            if (n.kind == NodeKind::Feedback) tail = std::max(tail, m.frames * 64);
        }
        return tail;
    }

    NodeId DspGraph::find_node(const ustr &name) const noexcept {
        const Impl &m = *impl_;
        for (NodeId id = 0; id < m.nodes.size(); ++id) {
            if (m.nodes[id].name == name) return id;
        }
        return no_node;
    }

    GraphInfo DspGraph::describe() const {
        const Impl &m = *impl_;
        GraphInfo info;
        info.sample_rate = static_cast<u32>(m.rate);
        info.block_frames = m.frames;
        info.order = m.order;
        info.latency_frames = latency_frames();
        for (NodeId id = 0; id < m.nodes.size(); ++id) {
            const Node &n = m.nodes[id];
            GraphNodeInfo node;
            node.id = id;
            node.name = n.name;
            node.kind = node_kind_name(n.kind);
            node.channels = n.channels;
            if (n.kind == NodeKind::Effect && n.effect) {
                node.detail = UString{n.effect->name().cpp_string_view()};
                node.effects.push_back(describe_effect(*n.effect, 0));
            } else if (n.kind == NodeKind::Source && n.source) {
                node.sources.push_back(n.source->inspect());
                node.detail = node.sources.front().kind;
            }
            info.nodes.push_back(std::move(node));
        }
        for (const Edge &e : m.edges) info.connections.push_back(GraphConnectionInfo{e.from, e.to, e.port, e.gain});
        for (u32 i = 0; i < m.infos.size(); ++i) {
            ParameterState state;
            state.index = i;
            state.name = m.infos[i].name;
            state.unit = m.infos[i].unit;
            state.minimum = m.infos[i].minimum;
            state.maximum = m.infos[i].maximum;
            state.default_value = m.infos[i].default_value;
            state.value = m.pending ? m.pending[i].load(std::memory_order_relaxed) : m.infos[i].default_value;
            state.logarithmic = m.infos[i].logarithmic;
            info.parameters.push_back(std::move(state));
        }
        return info;
    }

    std::string to_json(const GraphInfo &g) {
        std::string json = "{";
        json += "\"sample_rate\":" + std::to_string(g.sample_rate) + ",\"block_frames\":" + std::to_string(g.block_frames);
        json += ",\"latency_frames\":" + std::to_string(g.latency_frames) + ",\"nodes\":[";
        for (usize i = 0; i < g.nodes.size(); ++i) {
            const GraphNodeInfo &n = g.nodes[i];
            json += (i != 0 ? "," : "");
            json += "{\"id\":" + std::to_string(n.id) + ",\"name\":" + json_quote(n.name.cpp_string_view()) + ",\"kind\":" + json_quote(n.kind.cpp_string_view());
            json += ",\"channels\":" + std::to_string(n.channels) + ",\"detail\":" + json_quote(n.detail.cpp_string_view());
            json += ",\"effect\":" + (n.effects.empty() ? std::string{"null"} : to_json(n.effects.front()));
            json += ",\"source\":" + (n.sources.empty() ? std::string{"null"} : to_json(n.sources.front())) + "}";
        }
        json += "],\"connections\":[";
        for (usize i = 0; i < g.connections.size(); ++i) {
            const GraphConnectionInfo &c = g.connections[i];
            json += (i != 0 ? "," : "");
            json += "{\"from\":" + std::to_string(c.from) + ",\"to\":" + std::to_string(c.to) + ",\"port\":" + std::to_string(c.port) +
                    ",\"gain\":" + std::to_string(c.gain) + "}";
        }
        json += "],\"order\":[";
        for (usize i = 0; i < g.order.size(); ++i) json += (i != 0 ? "," : "") + std::to_string(g.order[i]);
        json += "],\"parameters\":[";
        for (usize i = 0; i < g.parameters.size(); ++i) json += (i != 0 ? "," : "") + to_json(g.parameters[i]);
        json += "]}";
        return json;
    }

    // ---- GraphEffect ----------------------------------------------------------------------------------------------------------

    GraphEffect::GraphEffect(std::shared_ptr<DspGraph> graph, UString name) : graph_(std::move(graph)), name_(std::move(name)) {
        if (graph_ && !graph_->compiled()) {
            (void)graph_->compile();
        }
    }

    void GraphEffect::prepare(f32 sample_rate, u32 channels, u32 max_frames) {
        format_ = Format{static_cast<u32>(sample_rate), channels, max_frames};
        graph_->prepare(sample_rate, max_frames);
        staging_in_.resize(std::max(graph_->input_channels(0), 1u), max_frames);
        staging_out_.resize(std::max(graph_->output_channels(0), 1u), max_frames);
    }

    void GraphEffect::reset() { graph_->reset(); }
    u32 GraphEffect::latency_frames() const { return graph_->latency_frames(); }
    u32 GraphEffect::tail_frames() const { return graph_->tail_frames(); }
    std::span<const ParameterInfo> GraphEffect::parameters() const { return graph_->parameters(); }
    void GraphEffect::set_parameter(u32 index, f32 value) { graph_->set_parameter(index, value); }
    f32 GraphEffect::parameter(u32 index) const { return graph_->parameter(index); }

    void GraphEffect::process(AudioBuffer &buffer) {
        if (buffer.frames() == graph_->block_frames()) {
            const AudioBuffer *inputs[1] = {&buffer};
            AudioBuffer *outputs[1] = {&buffer};
            graph_->process(inputs, outputs);
            return;
        }
        // A block of another size than the graph was prepared for: run it through a padded block (the graph's state advances by the padding).
        const u32 frames = std::min(buffer.frames(), graph_->block_frames());
        staging_in_.clear();
        for (u32 c = 0; c < std::min(buffer.channels(), staging_in_.channels()); ++c) {
            std::copy_n(buffer.data(c), frames, staging_in_.data(c));
        }
        const AudioBuffer *inputs[1] = {&staging_in_};
        AudioBuffer *outputs[1] = {&staging_out_};
        graph_->process(inputs, outputs);
        for (u32 c = 0; c < std::min(buffer.channels(), staging_out_.channels()); ++c) {
            std::copy_n(staging_out_.data(c), frames, buffer.data(c));
        }
    }

    // ---- GraphSource ----------------------------------------------------------------------------------------------------------

    GraphSource::GraphSource(std::shared_ptr<DspGraph> graph, u32 sample_rate, u32 block_frames)
        : graph_(std::move(graph)), sample_rate_(sample_rate), block_frames_(std::max(block_frames, 1u)) {
        if (!graph_->compiled()) (void)graph_->compile();
        graph_->prepare(static_cast<f32>(sample_rate_), block_frames_);
        block_.resize(std::max(graph_->output_channels(0), 1u), block_frames_);
        block_read_ = block_frames_; // nothing buffered yet
    }

    u32 GraphSource::channel_count() const { return std::max(graph_->output_channels(0), 1u); }

    void GraphSource::describe(SourceInfo &info) const {
        info.details.push_back(Property::integer("graph_nodes", static_cast<i64>(graph_->describe().nodes.size())));
        info.details.push_back(Property::integer("graph_parameters", graph_->parameter_count()));
        info.details.push_back(Property::integer("block_frames", block_frames_));
        info.details.push_back(Property::integer("latency_frames", graph_->latency_frames()));
    }

    u32 GraphSource::read(AudioBuffer &out, u32 frames) {
        u32 produced = 0;
        const u32 channels = std::min(out.channels(), block_.channels());
        while (produced < frames) {
            if (block_read_ >= block_frames_) {
                block_.clear();
                AudioBuffer *outputs[1] = {&block_};
                graph_->process({}, outputs);
                block_read_ = 0;
            }
            const u32 n = std::min(frames - produced, block_frames_ - block_read_);
            for (u32 c = 0; c < channels; ++c) {
                std::copy_n(block_.data(c) + block_read_, n, out.data(c) + produced);
            }
            block_read_ += n;
            produced += n;
        }
        return produced;
    }

} // namespace SFT::Audio
