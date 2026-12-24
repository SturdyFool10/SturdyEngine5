#include <Audio/Patch.hpp>

#include <Foundation/EnumFlags.hpp>

#include <array>

#include <algorithm>
#include <cmath>
#include <format>
#include <memory>

namespace SFT::Audio {

    namespace {

        enum class Kind : u8 {
            Constant, Param, Oscillator, Noise, Envelope, Filter, Add, Multiply, Mix, Scale, Saturate, Delay, MidiToHz,
            // added later: appended so the numbering of the first group never changes
            NoiseColored, Lfo, Random, SampleHold, Slew, EnvelopeSegments, Waveshape, ResonatorBank, Waveguide, Modal, Granular, Math, Clamp,
        };

        struct NodeDef {
            Kind kind = Kind::Constant;
            std::array<PatchNode, 3> input{no_patch_node, no_patch_node, no_patch_node};
            f32 a = 0.0f, b = 0.0f, c = 0.0f, d = 0.0f; // kind-specific constants
            u32 selector = 0;                           // waveform / band / pink flag / shape / op
            u32 seed = 1;
            u32 param_index = 0;
            std::vector<f32> data;                      // lists: envelope points, resonances, modes
            std::shared_ptr<const std::vector<f32>> table; // granular: the sound, mixed to mono
            f32 table_rate = 48000.0f;
        };

        /// xorshift32 in [0, 1) and [-1, 1].
        struct Random {
            u32 state = 1;
            f32 unit() noexcept {
                state ^= state << 13;
                state ^= state >> 17;
                state ^= state << 5;
                return static_cast<f32>(state >> 8) * (1.0f / 16777216.0f);
            }
            f32 bipolar() noexcept { return unit() * 2.0f - 1.0f; }
        };

    } // namespace

    struct PatchDef {
        std::vector<NodeDef> nodes;
        std::vector<UString> param_names;
        std::vector<f32> param_defaults, param_min, param_max;
        std::vector<ParameterInfo> param_infos;
        std::vector<PatchNode> outputs; // one per channel
    };

    struct PatchBuilder::Impl {
        std::vector<NodeDef> nodes;
        std::vector<UString> param_names;
        std::vector<f32> param_defaults, param_min, param_max;

        PatchNode add(NodeDef node) {
            nodes.push_back(std::move(node));
            return static_cast<PatchNode>(nodes.size() - 1);
        }
        // Inputs must name earlier nodes (or be absent); anything else becomes "absent" so a bad wire cannot form a cycle.
        [[nodiscard]] PatchNode valid(PatchNode n) const noexcept { return n < nodes.size() ? n : no_patch_node; }
    };

    PatchBuilder::PatchBuilder() : impl_(std::make_unique<Impl>()) {}
    PatchBuilder::~PatchBuilder() = default;
    PatchBuilder::PatchBuilder(PatchBuilder &&) noexcept = default;
    PatchBuilder &PatchBuilder::operator=(PatchBuilder &&) noexcept = default;

    PatchNode PatchBuilder::constant(f32 value) {
        NodeDef n;
        n.kind = Kind::Constant;
        n.a = value;
        return impl_->add(n);
    }

    PatchNode PatchBuilder::param(const UString &name, f32 default_value) { return param(name, default_value, -1.0e6f, 1.0e6f); }

    PatchNode PatchBuilder::param(const UString &name, f32 default_value, f32 minimum, f32 maximum) {
        for (usize i = 0; i < impl_->param_names.size(); ++i) {
            if (impl_->param_names[i] == name) {
                NodeDef n;
                n.kind = Kind::Param;
                n.param_index = static_cast<u32>(i);
                return impl_->add(n);
            }
        }
        NodeDef n;
        n.kind = Kind::Param;
        n.param_index = static_cast<u32>(impl_->param_names.size());
        impl_->param_names.push_back(name);
        impl_->param_defaults.push_back(std::clamp(default_value, minimum, maximum));
        impl_->param_min.push_back(minimum);
        impl_->param_max.push_back(std::max(minimum, maximum));
        return impl_->add(n);
    }

    PatchNode PatchBuilder::oscillator(Waveform waveform, PatchNode frequency, PatchNode pulse_width) {
        NodeDef n;
        n.kind = Kind::Oscillator;
        n.selector = static_cast<u32>(waveform);
        n.input = {impl_->valid(frequency), impl_->valid(pulse_width), no_patch_node};
        return impl_->add(n);
    }

    PatchNode PatchBuilder::noise(bool pink, u32 seed) {
        NodeDef n;
        n.kind = Kind::Noise;
        n.selector = pink ? 1u : 0u;
        n.seed = seed;
        return impl_->add(n);
    }

    PatchNode PatchBuilder::noise(NoiseColor color, u32 seed) {
        NodeDef n;
        n.kind = Kind::NoiseColored;
        n.selector = static_cast<u32>(color);
        n.seed = seed;
        return impl_->add(n);
    }

    PatchNode PatchBuilder::envelope(PatchNode gate, f32 attack, f32 decay, f32 sustain, f32 release) {
        NodeDef n;
        n.kind = Kind::Envelope;
        n.input = {impl_->valid(gate), no_patch_node, no_patch_node};
        n.a = attack;
        n.b = decay;
        n.c = sustain;
        n.d = release;
        return impl_->add(n);
    }

    PatchNode PatchBuilder::envelope_ar(PatchNode gate, f32 attack, f32 release) { return envelope(gate, attack, 0.001f, 1.0f, release); }

    PatchNode PatchBuilder::envelope_segments(PatchNode gate, std::span<const EnvelopePoint> points, i32 sustain_index, bool loop, f32 release) {
        NodeDef n;
        n.kind = Kind::EnvelopeSegments;
        n.input = {impl_->valid(gate), no_patch_node, no_patch_node};
        for (const EnvelopePoint &p : points) {
            n.data.push_back(std::max(p.seconds, 0.0f));
            n.data.push_back(p.level);
            n.data.push_back(std::clamp(p.curve, -0.99f, 0.99f));
        }
        n.a = static_cast<f32>(sustain_index);
        n.b = std::max(release, 0.0f);
        n.selector = loop ? 1u : 0u;
        return impl_->add(n);
    }

    PatchNode PatchBuilder::filter(Band band, PatchNode input, PatchNode cutoff, f32 q) {
        NodeDef n;
        n.kind = Kind::Filter;
        n.selector = static_cast<u32>(band);
        n.input = {impl_->valid(input), impl_->valid(cutoff), no_patch_node};
        n.a = q;
        return impl_->add(n);
    }

    PatchNode PatchBuilder::add(PatchNode a, PatchNode b) {
        NodeDef n;
        n.kind = Kind::Add;
        n.input = {impl_->valid(a), impl_->valid(b), no_patch_node};
        return impl_->add(n);
    }

    PatchNode PatchBuilder::multiply(PatchNode a, PatchNode b) {
        NodeDef n;
        n.kind = Kind::Multiply;
        n.input = {impl_->valid(a), impl_->valid(b), no_patch_node};
        return impl_->add(n);
    }

    PatchNode PatchBuilder::mix(PatchNode a, PatchNode b, PatchNode t) {
        NodeDef n;
        n.kind = Kind::Mix;
        n.input = {impl_->valid(a), impl_->valid(b), impl_->valid(t)};
        return impl_->add(n);
    }

    PatchNode PatchBuilder::scale(PatchNode input, f32 scale, f32 offset) {
        NodeDef n;
        n.kind = Kind::Scale;
        n.input = {impl_->valid(input), no_patch_node, no_patch_node};
        n.a = scale;
        n.b = offset;
        return impl_->add(n);
    }

    PatchNode PatchBuilder::saturate(PatchNode input, f32 drive) {
        NodeDef n;
        n.kind = Kind::Saturate;
        n.input = {impl_->valid(input), no_patch_node, no_patch_node};
        n.a = drive;
        return impl_->add(n);
    }

    PatchNode PatchBuilder::delay(PatchNode input, f32 max_seconds, PatchNode time, f32 feedback) {
        NodeDef n;
        n.kind = Kind::Delay;
        n.input = {impl_->valid(input), impl_->valid(time), no_patch_node};
        n.a = std::max(max_seconds, 0.001f);
        n.b = std::clamp(feedback, 0.0f, 0.98f);
        return impl_->add(n);
    }

    PatchNode PatchBuilder::midi_to_hz(PatchNode note) {
        NodeDef n;
        n.kind = Kind::MidiToHz;
        n.input = {impl_->valid(note), no_patch_node, no_patch_node};
        return impl_->add(n);
    }

    PatchNode PatchBuilder::lfo(Waveform waveform, PatchNode rate, f32 depth, f32 offset, PatchNode pulse_width) {
        NodeDef n;
        n.kind = Kind::Lfo;
        n.selector = static_cast<u32>(waveform);
        n.input = {impl_->valid(rate), impl_->valid(pulse_width), no_patch_node};
        n.a = depth;
        n.b = offset;
        return impl_->add(n);
    }

    PatchNode PatchBuilder::random(PatchNode rate, PatchNode glide, u32 seed) {
        NodeDef n;
        n.kind = Kind::Random;
        n.input = {impl_->valid(rate), impl_->valid(glide), no_patch_node};
        n.seed = seed;
        return impl_->add(n);
    }

    PatchNode PatchBuilder::sample_hold(PatchNode input, PatchNode trigger) {
        NodeDef n;
        n.kind = Kind::SampleHold;
        n.input = {impl_->valid(input), impl_->valid(trigger), no_patch_node};
        return impl_->add(n);
    }

    PatchNode PatchBuilder::slew(PatchNode input, f32 rise_seconds, f32 fall_seconds) {
        NodeDef n;
        n.kind = Kind::Slew;
        n.input = {impl_->valid(input), no_patch_node, no_patch_node};
        n.a = std::max(rise_seconds, 0.0f);
        n.b = std::max(fall_seconds, 0.0f);
        return impl_->add(n);
    }

    PatchNode PatchBuilder::waveshape(PatchNode input, Shape shape, PatchNode drive, f32 amount) {
        NodeDef n;
        n.kind = Kind::Waveshape;
        n.selector = static_cast<u32>(shape);
        n.input = {impl_->valid(input), impl_->valid(drive), no_patch_node};
        n.a = amount;
        return impl_->add(n);
    }

    PatchNode PatchBuilder::resonator_bank(PatchNode input, std::span<const Resonance> resonances, PatchNode frequency_scale) {
        NodeDef n;
        n.kind = Kind::ResonatorBank;
        n.input = {impl_->valid(input), impl_->valid(frequency_scale), no_patch_node};
        for (const Resonance &r : resonances) {
            n.data.push_back(std::max(r.frequency, 20.0f));
            n.data.push_back(std::max(r.q, 0.5f));
            n.data.push_back(r.gain);
        }
        return impl_->add(n);
    }

    PatchNode PatchBuilder::waveguide(PatchNode excitation, PatchNode frequency, Waveguide kind, f32 decay, f32 brightness) {
        NodeDef n;
        n.kind = Kind::Waveguide;
        n.selector = static_cast<u32>(kind);
        n.input = {impl_->valid(excitation), impl_->valid(frequency), no_patch_node};
        n.a = std::clamp(decay, 0.0f, 0.9999f);
        n.b = std::clamp(brightness, 0.0f, 1.0f);
        return impl_->add(n);
    }

    PatchNode PatchBuilder::modal(PatchNode strike, std::span<const Mode> modes, PatchNode frequency_scale) {
        NodeDef n;
        n.kind = Kind::Modal;
        n.input = {impl_->valid(strike), impl_->valid(frequency_scale), no_patch_node};
        for (const Mode &m : modes) {
            n.data.push_back(m.frequency);
            n.data.push_back(m.decay_seconds);
            n.data.push_back(m.gain);
        }
        return impl_->add(n);
    }

    PatchNode PatchBuilder::granular(std::shared_ptr<const SampleBuffer> source, PatchNode position, PatchNode density, f32 grain_seconds, PatchNode pitch,
                                     f32 position_jitter, f32 pitch_jitter, u32 seed) {
        NodeDef n;
        n.kind = Kind::Granular;
        n.input = {impl_->valid(position), impl_->valid(density), impl_->valid(pitch)};
        n.a = std::max(grain_seconds, 0.002f);
        n.b = std::max(position_jitter, 0.0f);
        n.c = std::max(pitch_jitter, 0.0f);
        n.seed = seed;
        if (source && source->samples && source->channels > 0 && !source->samples->empty()) {
            auto mono = std::make_shared<std::vector<f32>>(source->samples->size() / source->channels);
            for (usize i = 0; i < mono->size(); ++i) {
                f32 sum = 0.0f;
                for (u32 c = 0; c < source->channels; ++c) sum += (*source->samples)[i * source->channels + c];
                (*mono)[i] = sum / static_cast<f32>(source->channels);
            }
            n.table = std::move(mono);
            n.table_rate = static_cast<f32>(std::max(source->sample_rate, 1u));
        }
        return impl_->add(n);
    }

    PatchNode PatchBuilder::math(MathOp op, PatchNode a, PatchNode b) {
        NodeDef n;
        n.kind = Kind::Math;
        n.selector = static_cast<u32>(op);
        n.input = {impl_->valid(a), impl_->valid(b), no_patch_node};
        return impl_->add(n);
    }

    PatchNode PatchBuilder::clamp(PatchNode input, f32 minimum, f32 maximum) {
        NodeDef n;
        n.kind = Kind::Clamp;
        n.input = {impl_->valid(input), no_patch_node, no_patch_node};
        n.a = std::min(minimum, maximum);
        n.b = std::max(minimum, maximum);
        return impl_->add(n);
    }

    std::shared_ptr<const PatchDef> PatchBuilder::build(PatchNode output) {
        const PatchNode single[1] = {output};
        return build(std::span<const PatchNode>(single, 1));
    }

    std::shared_ptr<const PatchDef> PatchBuilder::build(std::span<const PatchNode> outputs) {
        auto def = std::make_shared<PatchDef>();
        def->nodes = impl_->nodes;
        def->param_names = impl_->param_names;
        def->param_defaults = impl_->param_defaults;
        def->param_min = impl_->param_min;
        def->param_max = impl_->param_max;
        for (usize i = 0; i < def->param_names.size(); ++i) {
            ParameterInfo info;
            info.name = def->param_names[i];
            info.minimum = def->param_min[i];
            info.maximum = def->param_max[i];
            info.default_value = def->param_defaults[i];
            def->param_infos.push_back(std::move(info));
        }
        // An output that names nothing falls back to the last node, as a single output always has.
        const PatchNode fallback = def->nodes.empty() ? 0 : static_cast<PatchNode>(def->nodes.size() - 1);
        for (const PatchNode output : outputs) {
            def->outputs.push_back(output < def->nodes.size() ? output : fallback);
        }
        if (def->outputs.empty()) def->outputs.push_back(fallback);
        if (def->outputs.size() > max_source_channels) def->outputs.resize(max_source_channels);
        return def;
    }

    // ---- runtime ---------------------------------------------------------------------------------------------------

    namespace {

        /// One grain of a granular node: a windowed read through the node's table.
        struct PatchGrain {
            bool active = false;
            f64 position = 0.0; // in table samples
            f32 step = 1.0f;    // table samples per output sample
            u32 age = 0;
            u32 length = 1;
            f32 level = 1.0f;
        };

        /// A node's yes/no state between samples (`PatchState::flags`).
        enum class PatchFlag : u8 {
            GateWasOn,
            TriggerWasOn,
            // segmented envelope
            Holding,
            Releasing,
            Running,
            PassSustain,
            Count,
        };

        /// What one node remembers between samples; each kind uses the part it needs.
        struct PatchState {
            Oscillator oscillator;
            Noise noise;
            Envelope envelope;
            StateVariableFilter filter;
            DelayLine delay;
            f32 smoothed = 0.0f;
            f32 value = 0.0f;
            u32 control_counter = 0;
            f32 last_cutoff = -1.0f;
            // the later kinds
            Random random;
            f32 brown = 0.0f;
            f32 held = 0.0f;
            f32 target = 0.0f;
            f32 phase = 0.0f;
            // segmented envelope
            u32 segment = 0;
            f32 segment_time = 0.0f;
            f32 segment_from = 0.0f;
            f32 level = 0.0f;
            // resonator bank / modal
            std::vector<StateVariableFilter> bank;
            f32 last_scale = -1.0f;
            ModalBank modal;
            // waveguide
            f32 loop_filter = 0.0f;
            // granular
            std::array<PatchGrain, 32> grains{};
            f32 grain_phase = 1.0f;
            Foundation::EnumFlags<PatchFlag> flags;
        };

    } // namespace

    struct PatchSource::Runtime {
        std::vector<PatchState> states;
        std::vector<std::atomic<f32>> params;
        f32 smoothing = 0.01f;

        Runtime(usize node_count, usize param_count) : states(node_count), params(param_count) {}
    };

    namespace {

        f32 shape_sample(u32 shape, f32 x, f32 amount) noexcept {
            switch (static_cast<PatchBuilder::Shape>(shape)) {
                case PatchBuilder::Shape::Clip: return std::clamp(x, -1.0f, 1.0f);
                case PatchBuilder::Shape::Fold: {
                    // Triangle fold: reflect at +-1 until inside.
                    const f32 t = std::fmod(x + 1.0f, 4.0f);
                    const f32 u = t < 0.0f ? t + 4.0f : t;
                    return u < 2.0f ? u - 1.0f : 3.0f - u;
                }
                case PatchBuilder::Shape::Tanh: return std::tanh(x);
                case PatchBuilder::Shape::Sine: return std::sin(x * 1.5707963f);
                case PatchBuilder::Shape::Chebyshev3: {
                    const f32 c = std::clamp(x, -1.0f, 1.0f);
                    return 4.0f * c * c * c - 3.0f * c;
                }
                case PatchBuilder::Shape::Asymmetric: {
                    const f32 biased = x + amount;
                    return biased >= 0.0f ? std::tanh(biased) : std::tanh(biased * 0.5f) * 2.0f;
                }
                case PatchBuilder::Shape::Crush: {
                    const f32 levels = std::exp2(std::clamp(amount, 1.0f, 24.0f) - 1.0f);
                    return std::round(std::clamp(x, -1.0f, 1.0f) * levels) / levels;
                }
                case PatchBuilder::Shape::Rectify: return std::fabs(x);
            }
            return x;
        }

        /// A point on a segment from `from` to `to` after `t` of the way (0..1), bent by `curve`.
        f32 curve_point(f32 from, f32 to, f32 t, f32 curve) noexcept {
            const f32 shaped = curve == 0.0f ? t : (curve > 0.0f ? std::pow(t, 1.0f + curve * 3.0f) : 1.0f - std::pow(1.0f - t, 1.0f - curve * 3.0f));
            return from + (to - from) * shaped;
        }

    } // namespace

    namespace {

        /// A node's view of the patch while it runs one sample: its definition, the other nodes' latest outputs, and the shared parameters.
        struct NodeIo {
            const NodeDef &node;
            const std::vector<PatchState> &states;
            const std::vector<std::atomic<f32>> &params;
            f32 smoothing;
            f32 sr;

            /// The latest output of the node wired to input `slot`, or `fallback` when nothing is.
            [[nodiscard]] f32 in(usize slot, f32 fallback = 0.0f) const {
                return node.input[slot] == no_patch_node ? fallback : states[node.input[slot]].value;
            }
        };

        void param_node(const NodeIo &io, PatchState &s) {
            const f32 target = io.params[io.node.param_index].load(std::memory_order_relaxed);
            s.smoothed += (target - s.smoothed) * io.smoothing;
            s.value = s.smoothed;
        }

        void colored_noise_node(const NodeIo &io, PatchState &s) {
            const auto color = static_cast<PatchBuilder::NoiseColor>(io.node.selector);
            if (color == PatchBuilder::NoiseColor::Brown) {
                // A leaky integral of white noise: -6 dB/octave, scaled back toward unity peak.
                s.brown = (s.brown + 0.02f * s.noise.white()) / 1.02f;
                s.value = std::clamp(s.brown * 3.5f, -1.0f, 1.0f);
            } else {
                s.value = color == PatchBuilder::NoiseColor::Pink ? s.noise.pink() : s.noise.white();
            }
        }

        void envelope_node(const NodeIo &io, PatchState &s) {
            const bool gate = io.in(0, 0.0f) > 0.5f;
            if (gate && !s.flags[PatchFlag::GateWasOn]) {
                s.envelope.gate_on();
            } else if (!gate && s.flags[PatchFlag::GateWasOn]) {
                s.envelope.gate_off();
            }
            s.flags[PatchFlag::GateWasOn] = gate;
            s.value = s.envelope.next();
        }

        void filter_node(const NodeIo &io, PatchState &s) {
            // Coefficients are refreshed every 8 samples (control rate) or when the cutoff jumps.
            const f32 cutoff = std::max(io.in(1, 1000.0f), 20.0f);
            if (s.control_counter++ % 8u == 0u && std::fabs(cutoff - s.last_cutoff) > 0.5f) {
                s.filter.set(io.sr, cutoff, io.node.a);
                s.last_cutoff = cutoff;
            }
            const auto o = s.filter.process(io.in(0));
            s.value = io.node.selector == 0u ? o.low : (io.node.selector == 1u ? o.band : o.high);
        }

        void delay_node(const NodeIo &io, PatchState &s) {
            const f32 time = std::clamp(io.in(1, 0.1f), 1.0f / io.sr, io.node.a);
            const f32 delayed = s.delay.read(std::max(1.0f, time * io.sr));
            s.delay.write(io.in(0) + delayed * io.node.b);
            s.value = delayed;
        }

        void random_node(const NodeIo &io, PatchState &s) {
            const f32 rate = std::max(io.in(0, 1.0f), 0.0f);
            s.phase += rate / io.sr;
            if (s.phase >= 1.0f) {
                s.phase -= std::floor(s.phase);
                s.target = s.random.bipolar();
            }
            const f32 glide = io.in(1, 0.0f);
            if (glide <= 0.0f) {
                s.held = s.target;
            } else {
                s.held += (s.target - s.held) * (1.0f - std::exp(-1.0f / (glide * io.sr)));
            }
            s.value = s.held;
        }

        void sample_hold_node(const NodeIo &io, PatchState &s) {
            const bool trigger = io.in(1, 0.0f) > 0.5f;
            if (trigger && !s.flags[PatchFlag::TriggerWasOn]) s.held = io.in(0);
            s.flags[PatchFlag::TriggerWasOn] = trigger;
            s.value = s.held;
        }

        void slew_node(const NodeIo &io, PatchState &s) {
            const f32 target = io.in(0);
            const f32 seconds = target > s.held ? io.node.a : io.node.b;
            s.held = seconds <= 0.0f ? target : s.held + (target - s.held) * (1.0f - std::exp(-1.0f / (seconds * io.sr)));
            s.value = s.held;
        }

        // ---- segmented envelope ----

        void restart_segment(PatchState &s, u32 segment) noexcept {
            s.segment = segment;
            s.segment_time = 0.0f;
            s.segment_from = s.level;
        }

        /// The gate went up: start from the first point, from wherever the level is.
        void segments_gate_on(PatchState &s, usize points) noexcept {
            s.flags[PatchFlag::Running] = points > 0;
            s.flags[PatchFlag::Holding] = false;
            s.flags[PatchFlag::Releasing] = false;
            restart_segment(s, 0);
            s.flags[PatchFlag::PassSustain] = false;
        }

        /// The gate went down: leave the sustain point (or fall to zero when there is none).
        void segments_gate_off(const NodeDef &node, PatchState &s, usize points) noexcept {
            const i32 sustain = static_cast<i32>(node.a);
            if (!s.flags[PatchFlag::Running]) {
                // The points ran out while the gate was still held: the level has been waiting at the last one. Let it go.
                if (s.level > 1e-6f) {
                    s.flags[PatchFlag::Running] = true;
                    s.flags[PatchFlag::Releasing] = true;
                    s.segment_time = 0.0f;
                    s.segment_from = s.level;
                }
            } else if (sustain < 0) {
                // No sustain point: fall to zero over the release time, wherever it was.
                s.flags[PatchFlag::Releasing] = true;
                s.segment_time = 0.0f;
                s.segment_from = s.level;
            } else if (s.flags[PatchFlag::Holding]) {
                // Waiting at the sustain point: carry on with the points after it.
                s.flags[PatchFlag::Holding] = false;
                restart_segment(s, static_cast<u32>(sustain) + 1);
                if (s.segment >= points) s.flags[PatchFlag::Running] = false;
            } else {
                // Let go before the sustain point was reached: do not wait there.
                s.flags[PatchFlag::PassSustain] = true;
            }
        }

        /// Falls linearly from the level it was released at to zero over the release time (`node.b`).
        void segments_release(const NodeDef &node, PatchState &s, f32 sr) noexcept {
            s.segment_time += 1.0f / sr;
            const f32 t = node.b <= 0.0f ? 1.0f : std::min(s.segment_time / node.b, 1.0f);
            s.level = s.segment_from * (1.0f - t);
            if (t >= 1.0f) {
                s.flags[PatchFlag::Running] = false;
                s.level = 0.0f;
            }
        }

        /// Moves along the current segment; at its end holds at the sustain point, moves on, loops, or stops.
        void segments_advance(const NodeDef &node, PatchState &s, bool gate, usize points, f32 sr) noexcept {
            const f32 seconds = node.data[s.segment * 3], level = node.data[s.segment * 3 + 1], curve = node.data[s.segment * 3 + 2];
            s.segment_time += 1.0f / sr;
            const f32 t = seconds <= 0.0f ? 1.0f : std::min(s.segment_time / seconds, 1.0f);
            s.level = curve_point(s.segment_from, level, t, curve);
            if (t < 1.0f) return;
            const i32 sustain = static_cast<i32>(node.a);
            if (sustain >= 0 && static_cast<i32>(s.segment) == sustain && gate && !s.flags[PatchFlag::PassSustain]) {
                s.flags[PatchFlag::Holding] = true;
            } else if (s.segment + 1 < points) {
                restart_segment(s, s.segment + 1);
            } else if (node.selector == 1u && gate) {
                restart_segment(s, 0); // loop
            } else {
                s.flags[PatchFlag::Running] = false;
            }
        }

        void envelope_segments_node(const NodeIo &io, PatchState &s) {
            const NodeDef &node = io.node;
            const usize points = node.data.size() / 3;
            const bool gate = io.in(0, 0.0f) > 0.5f;
            if (gate && !s.flags[PatchFlag::GateWasOn]) segments_gate_on(s, points);
            else if (!gate && s.flags[PatchFlag::GateWasOn]) segments_gate_off(node, s, points);
            s.flags[PatchFlag::GateWasOn] = gate;
            if (s.flags[PatchFlag::Running]) {
                if (s.flags[PatchFlag::Releasing]) segments_release(node, s, io.sr);
                else if (!s.flags[PatchFlag::Holding]) segments_advance(node, s, gate, points, io.sr);
            }
            s.value = s.level;
        }

        // ---- resonators, waveguide, modal ----

        void resonator_bank_node(const NodeIo &io, PatchState &s) {
            const NodeDef &node = io.node;
            const f32 scale = std::max(io.in(1, 1.0f), 0.01f);
            const f32 x = io.in(0);
            if (s.control_counter++ % 16u == 0u && std::fabs(scale - s.last_scale) > 1e-4f) {
                s.last_scale = scale;
                for (usize k = 0; k < s.bank.size(); ++k) {
                    const f32 frequency = std::clamp(node.data[k * 3] * scale, 20.0f, io.sr * 0.45f);
                    s.bank[k].set(io.sr, frequency, node.data[k * 3 + 1]);
                }
            }
            f32 sum = 0.0f;
            for (usize k = 0; k < s.bank.size(); ++k) {
                // Band-pass output; normalised so a resonance of any Q passes its centre at about the gain given.
                sum += s.bank[k].process(x).band * node.data[k * 3 + 2] / std::max(node.data[k * 3 + 1], 1.0f) * 2.0f;
            }
            s.value = sum;
        }

        void waveguide_node(const NodeIo &io, PatchState &s) {
            const NodeDef &node = io.node;
            const f32 frequency = std::clamp(io.in(1, 220.0f), 20.0f, io.sr * 0.4f);
            const bool tube = node.selector == static_cast<u32>(PatchBuilder::Waveguide::Tube);
            const f32 length = std::max(2.0f, io.sr / (tube ? 2.0f * frequency : frequency));
            const f32 returned = s.delay.read(length);
            // The loop's tone: a one-pole low-pass whose strength is the (inverse) brightness, and the loss per trip.
            s.loop_filter += (returned - s.loop_filter) * (0.15f + 0.85f * node.b);
            const f32 loop = s.loop_filter * node.a * (tube ? -1.0f : 1.0f);
            s.delay.write(io.in(0) + loop);
            s.value = returned;
        }

        void modal_node(const NodeIo &io, PatchState &s) {
            const bool strike = io.in(0, 0.0f) > 0.5f;
            if (strike && !s.flags[PatchFlag::TriggerWasOn]) s.modal.excite(std::min(io.in(0), 1.0f));
            s.flags[PatchFlag::TriggerWasOn] = strike;
            s.value = s.modal.next();
        }

        // ---- granular ----

        /// Starts a grain in the first free slot: a random spot near the position input, at a randomly detuned pitch.
        void spawn_grain(const NodeIo &io, PatchState &s, f32 density, usize table_size) {
            const NodeDef &node = io.node;
            for (PatchGrain &g : s.grains) {
                if (g.active) continue;
                const f32 position = std::clamp(io.in(0, 0.0f) + node.b * s.random.bipolar(), 0.0f, 1.0f);
                const f32 pitch = std::max(io.in(2, 1.0f) * (1.0f + node.c * s.random.bipolar()), 0.05f);
                g.active = true;
                g.position = static_cast<f64>(position) * static_cast<f64>(table_size - 1);
                g.step = pitch * node.table_rate / io.sr;
                g.age = 0;
                g.length = std::max(static_cast<u32>(node.a * io.sr), 8u);
                g.level = 1.0f / std::sqrt(std::max(1.0f, density * node.a));
                return;
            }
        }

        /// The sum of every active grain's next sample (Hann-windowed linear read); a grain that runs off the table ends.
        f32 mix_grains(const NodeDef &node, PatchState &s) {
            const usize size = node.table->size();
            f32 sum = 0.0f;
            for (PatchGrain &g : s.grains) {
                if (!g.active) continue;
                const usize i0 = static_cast<usize>(g.position);
                if (i0 + 1 >= size) {
                    g.active = false;
                    continue;
                }
                const f32 frac = static_cast<f32>(g.position - static_cast<f64>(i0));
                const f32 sample = (*node.table)[i0] + ((*node.table)[i0 + 1] - (*node.table)[i0]) * frac;
                const f32 w = std::sin(3.14159265f * static_cast<f32>(g.age) / static_cast<f32>(g.length));
                sum += sample * w * w * g.level;
                g.position += g.step;
                if (++g.age >= g.length) g.active = false;
            }
            return sum;
        }

        void granular_node(const NodeIo &io, PatchState &s) {
            const NodeDef &node = io.node;
            if (!node.table || node.table->empty()) {
                s.value = 0.0f;
                return;
            }
            const f32 density = std::max(io.in(1, 20.0f), 0.0f);
            s.grain_phase += density / io.sr;
            if (s.grain_phase >= 1.0f) {
                s.grain_phase -= std::floor(s.grain_phase);
                spawn_grain(io, s, density, node.table->size());
            }
            s.value = mix_grains(node, s);
        }

        // ---- math ----

        void math_node(const NodeIo &io, PatchState &s) {
            const f32 a = io.in(0), b = io.in(1);
            switch (static_cast<PatchBuilder::MathOp>(io.node.selector)) {
                case PatchBuilder::MathOp::Subtract: s.value = a - b; break;
                case PatchBuilder::MathOp::Divide: s.value = std::fabs(b) < 1e-9f ? 0.0f : a / b; break;
                case PatchBuilder::MathOp::Min: s.value = std::min(a, b); break;
                case PatchBuilder::MathOp::Max: s.value = std::max(a, b); break;
                case PatchBuilder::MathOp::Abs: s.value = std::fabs(a); break;
                case PatchBuilder::MathOp::Power: s.value = a >= 0.0f ? std::pow(a, b) : -std::pow(-a, b); break;
                case PatchBuilder::MathOp::Greater: s.value = a > b ? 1.0f : 0.0f; break;
                case PatchBuilder::MathOp::Less: s.value = a < b ? 1.0f : 0.0f; break;
                case PatchBuilder::MathOp::Sign: s.value = a > 0.0f ? 1.0f : (a < 0.0f ? -1.0f : 0.0f); break;
                case PatchBuilder::MathOp::Floor: s.value = std::floor(a); break;
                case PatchBuilder::MathOp::Modulo: s.value = std::fabs(b) < 1e-9f ? 0.0f : a - b * std::floor(a / b); break;
            }
        }

        /// Runs one node for one sample, leaving its output in `s.value`.
        void process_node(const NodeIo &io, PatchState &s) {
            const NodeDef &node = io.node;
            switch (node.kind) {
                case Kind::Constant: s.value = node.a; break;
                case Kind::Param: param_node(io, s); break;
                case Kind::Oscillator:
                    s.oscillator.set_frequency(std::max(io.in(0, 440.0f), 0.0f));
                    s.value = s.oscillator.next();
                    break;
                case Kind::Noise: s.value = node.selector == 1u ? s.noise.pink() : s.noise.white(); break;
                case Kind::NoiseColored: colored_noise_node(io, s); break;
                case Kind::Envelope: envelope_node(io, s); break;
                case Kind::Filter: filter_node(io, s); break;
                case Kind::Add: s.value = io.in(0) + io.in(1); break;
                case Kind::Multiply: s.value = io.in(0) * io.in(1, 1.0f); break;
                case Kind::Mix: {
                    const f32 a = io.in(0), b = io.in(1), t = std::clamp(io.in(2, 0.5f), 0.0f, 1.0f);
                    s.value = a + (b - a) * t;
                    break;
                }
                case Kind::Scale: s.value = io.in(0) * node.a + node.b; break;
                case Kind::Saturate: s.value = std::tanh(io.in(0) * node.a); break;
                case Kind::Delay: delay_node(io, s); break;
                case Kind::MidiToHz: s.value = 440.0f * std::exp2((io.in(0) - 69.0f) / 12.0f); break;
                case Kind::Lfo:
                    s.oscillator.set_frequency(std::max(io.in(0, 1.0f), 0.0f));
                    s.value = node.b + node.a * s.oscillator.next();
                    break;
                case Kind::Random: random_node(io, s); break;
                case Kind::SampleHold: sample_hold_node(io, s); break;
                case Kind::Slew: slew_node(io, s); break;
                case Kind::EnvelopeSegments: envelope_segments_node(io, s); break;
                case Kind::Waveshape: s.value = shape_sample(node.selector, io.in(0) * io.in(1, 1.0f), node.a); break;
                case Kind::ResonatorBank: resonator_bank_node(io, s); break;
                case Kind::Waveguide: waveguide_node(io, s); break;
                case Kind::Modal: modal_node(io, s); break;
                case Kind::Granular: granular_node(io, s); break;
                case Kind::Math: math_node(io, s); break;
                case Kind::Clamp: s.value = std::clamp(io.in(0), node.a, node.b); break;
            }
        }

    } // namespace

    PatchSource::PatchSource(std::shared_ptr<const PatchDef> def, u32 sample_rate)
        : def_(std::move(def)), runtime_(std::make_unique<Runtime>(def_->nodes.size(), def_->param_names.size())), sample_rate_(sample_rate) {
        const f32 sr = static_cast<f32>(sample_rate);
        runtime_->smoothing = 1.0f - std::exp(-1.0f / (0.005f * sr));
        for (usize i = 0; i < def_->param_names.size(); ++i) {
            runtime_->params[i].store(def_->param_defaults[i], std::memory_order_relaxed);
        }
        for (usize i = 0; i < def_->nodes.size(); ++i) {
            const NodeDef &n = def_->nodes[i];
            PatchState &s = runtime_->states[i];
            switch (n.kind) {
                case Kind::Oscillator: s.oscillator.set(static_cast<Waveform>(n.selector), sr, 440.0f); break;
                case Kind::Noise: s.noise = Noise(n.seed); break;
                case Kind::Envelope: s.envelope.set(sr, n.a, n.b, n.c, n.d); break;
                case Kind::Delay: s.delay.resize(static_cast<u32>(n.a * sr) + 2); break;
                case Kind::Param: s.smoothed = def_->param_defaults[n.param_index]; break;
                case Kind::NoiseColored: s.noise = Noise(n.seed); break;
                case Kind::Lfo: s.oscillator.set(static_cast<Waveform>(n.selector), sr, 1.0f); break;
                case Kind::Random:
                    s.random.state = n.seed != 0 ? n.seed : 1;
                    s.target = s.random.bipolar();
                    s.held = s.target;
                    break;
                case Kind::Granular: s.random.state = n.seed != 0 ? n.seed : 1; break;
                case Kind::ResonatorBank: s.bank.resize(n.data.size() / 3); break;
                case Kind::Modal: {
                    std::vector<Mode> modes;
                    for (usize k = 0; k + 2 < n.data.size(); k += 3) modes.push_back(Mode{n.data[k], n.data[k + 1], n.data[k + 2]});
                    s.modal.set(sr, modes);
                    break;
                }
                case Kind::Waveguide: s.delay.resize(static_cast<u32>(sr / 20.0f) + 4); break; // down to 20 Hz
                default: break;
            }
        }
    }

    PatchSource::~PatchSource() = default;

    u32 PatchSource::channel_count() const { return static_cast<u32>(def_->outputs.size()); }

    usize PatchSource::param_count() const noexcept { return def_->param_names.size(); }
    std::span<const ParameterInfo> PatchSource::param_infos() const noexcept { return def_->param_infos; }

    bool PatchSource::set_param(const ustr &name, f32 value) noexcept {
        for (usize i = 0; i < def_->param_names.size(); ++i) {
            if (def_->param_names[i] == name) {
                set_param(i, value);
                return true;
            }
        }
        return false;
    }

    void PatchSource::set_param(usize index, f32 value) noexcept {
        if (index < def_->param_names.size()) {
            runtime_->params[index].store(std::clamp(value, def_->param_min[index], def_->param_max[index]), std::memory_order_relaxed);
        }
    }

    f32 PatchSource::param_value(usize index) const noexcept {
        return index < def_->param_names.size() ? runtime_->params[index].load(std::memory_order_relaxed) : 0.0f;
    }

    void PatchSource::describe(SourceInfo &out) const {
        out.details.push_back(Property::integer("nodes", static_cast<i64>(def_->nodes.size())));
        out.details.push_back(Property::integer("parameters", static_cast<i64>(param_count())));
        for (usize i = 0; i < param_count(); ++i) {
            out.details.push_back(Property::real(UString{std::format("parameter.{}", def_->param_names[i].cpp_string_view())}, param_value(i)));
        }
        out.details.push_back(Property::real("limit_seconds", static_cast<f64>(duration_frames_) / static_cast<f64>(std::max(sample_rate_, 1u)), "s"));
        out.details.push_back(Property::real("played_seconds", static_cast<f64>(produced_) / static_cast<f64>(std::max(sample_rate_, 1u)), "s"));
    }

    u32 PatchSource::read(AudioBuffer &out, u32 frames) {
        if (finished_ || out.channels() == 0) {
            return 0;
        }
        u32 count = frames;
        if (duration_frames_ > 0) {
            count = static_cast<u32>(std::min<u64>(frames, duration_frames_ - std::min(duration_frames_, produced_)));
        }
        const u32 channels = std::min<u32>(out.channels(), static_cast<u32>(def_->outputs.size()));
        const f32 sr = static_cast<f32>(sample_rate_);
        const usize node_count = def_->nodes.size();

        for (u32 n = 0; n < count; ++n) {
            for (usize i = 0; i < node_count; ++i) {
                const NodeIo io{def_->nodes[i], runtime_->states, runtime_->params, runtime_->smoothing, sr};
                process_node(io, runtime_->states[i]);
            }
            for (u32 c = 0; c < channels; ++c) {
                out.data(c)[n] = runtime_->states[def_->outputs[c]].value;
            }
        }
        produced_ += count;
        if (duration_frames_ > 0 && produced_ >= duration_frames_) {
            finished_ = true;
        }
        return count;
    }

} // namespace SFT::Audio
