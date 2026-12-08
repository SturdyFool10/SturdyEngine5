// Modular routing: parallel chains, sends, sidechains, loops, channel matrices, sources and effects as nodes, a graph as one effect or one source.

#include <Audio/Effects.hpp>
#include <Audio/Graph.hpp>
#include <Audio/Mixer.hpp>
#include <Audio/Source.hpp>

#include <cmath>
#include <iostream>
#include <memory>
#include <string>

using namespace SFT::Audio;
using SFT::u32;

namespace {
    int failures = 0;
    void check(bool ok, const char *what) {
        if (!ok) {
            std::cerr << "FAILED: " << what << '\n';
            ++failures;
        }
    }
    bool near(float a, float b, float eps = 1e-3f) { return std::fabs(a - b) <= eps; }
    // `string == "literal"` is ambiguous between UString and ustr; an exact match settles it.
    bool operator==(const SFT::UString &a, const char *b) { return a.cpp_string_view() == std::string_view{b}; }
    constexpr u32 block = 256;

    void fill(AudioBuffer &buffer, float value) {
        for (u32 c = 0; c < buffer.channels(); ++c) {
            for (u32 i = 0; i < buffer.frames(); ++i) buffer.data(c)[i] = value;
        }
    }

    std::unique_ptr<AudioEffect> gain_db(float db) {
        auto effect = make_effect(EffectSpec(EffectKind::GainPan, {{"gain", db}}));
        return std::move(*effect);
    }

    // Runs one block through a graph with one input and one output.
    void run(DspGraph &graph, const AudioBuffer &in, AudioBuffer &out) {
        const AudioBuffer *inputs[1] = {&in};
        AudioBuffer *outputs[1] = {&out};
        graph.process(inputs, outputs);
    }
} // namespace

int main() {
    // ---- a parallel chain: the dry signal plus a quieter copy, summed in a mixer ----------------------------------------------------
    {
        DspGraph graph;
        const NodeId in = graph.add_input(2), out = graph.add_output(2), mixer = graph.add_mixer(2);
        const NodeId half = graph.add_effect(gain_db(-6.0206f), 2, "half");
        check(graph.connect(in, mixer) && graph.connect(in, half) && graph.connect(half, mixer) && graph.connect(mixer, out), "nodes connect");
        std::string error;
        check(graph.compile(&error), "a parallel graph compiles");
        graph.prepare(48000.0f, block);
        AudioBuffer input(2, block), output(2, block);
        fill(input, 0.4f);
        run(graph, input, output);
        check(near(output.data(0)[100], 0.6f, 0.01f) && near(output.data(1)[100], 0.6f, 0.01f), "dry plus a half-level copy is 1.5x");
        check(graph.parameter_count() > 0 && graph.find_parameter("half.gain") < graph.parameter_count(), "every node's parameters are listed as node.parameter");
        check(graph.set_parameter("half.gain", -96.0f), "a parameter is set by name");
        for (int i = 0; i < 4; ++i) run(graph, input, output); // the gain ramps; give it a few blocks
        check(near(output.data(0)[200], 0.4f, 0.01f), "and takes effect at the next block (the copy is silent: only the dry remains)");
    }

    // ---- sends and returns: a wet-only path on a different channel layout ---------------------------------------------------------------
    {
        DspGraph graph;
        const NodeId in = graph.add_input(2), out = graph.add_output(1);
        const float fold[2] = {0.5f, 0.5f};
        const NodeId mono = graph.add_matrix(2, 1, fold, "fold");
        check(graph.connect(in, mono) && graph.connect(mono, out) && graph.compile(), "a stereo-to-mono matrix node");
        graph.prepare(48000.0f, block);
        AudioBuffer input(2, block), output(1, block);
        for (u32 i = 0; i < block; ++i) {
            input.data(0)[i] = 0.8f;
            input.data(1)[i] = 0.2f;
        }
        run(graph, input, output);
        check(near(output.data(0)[10], 0.5f), "the matrix folds two channels to one");

        DspGraph spread;
        const NodeId s_in = spread.add_input(1), s_out = spread.add_output(6);
        const float first_and_last[6] = {1, 0, 0, 0, 0, 1}; // six outputs, one input each: output 0 and output 5 get it
        const NodeId wide = spread.add_matrix(1, 6, first_and_last, "wide");
        check(spread.connect(s_in, wide) && spread.connect(wide, s_out) && spread.compile(), "a mono-to-5.1 matrix node");
        spread.prepare(48000.0f, block);
        AudioBuffer mono_in(1, block), six(6, block);
        fill(mono_in, 0.3f);
        const AudioBuffer *inputs[1] = {&mono_in};
        AudioBuffer *outputs[1] = {&six};
        spread.process(inputs, outputs);
        check(near(six.data(0)[5], 0.3f) && near(six.data(5)[5], 0.3f) && near(six.data(1)[5], 0.0f) && near(six.data(3)[5], 0.0f), "mono goes where the matrix sends it");
    }

    // ---- a sidechain ducker: the signal drops while the key is loud --------------------------------------------------------------------
    {
        DspGraph graph;
        const NodeId music = graph.add_input(2, "music"), voice = graph.add_input(1, "voice"), out = graph.add_output(2);
        const NodeId duck = graph.add_ducker(2, -30.0f, 12.0f, 1.0f, 50.0f);
        check(graph.connect(music, duck, 0) && graph.connect(voice, duck, 1) && graph.connect(duck, out), "a ducker takes a signal and a key");
        check(!graph.connect(music, duck, 2), "but only two ports");
        check(graph.compile(), "it compiles");
        graph.prepare(48000.0f, block);
        AudioBuffer music_in(2, block), voice_in(1, block), output(2, block);
        fill(music_in, 0.5f);
        fill(voice_in, 0.0f);
        const AudioBuffer *inputs[2] = {&music_in, &voice_in};
        AudioBuffer *outputs[1] = {&output};
        graph.process(inputs, outputs);
        check(near(output.data(0)[100], 0.5f), "with a silent key the music is untouched");
        fill(voice_in, 0.4f);
        for (int i = 0; i < 4; ++i) graph.process(inputs, outputs);
        check(output.data(0)[200] < 0.5f * 0.3f && output.data(0)[200] > 0.5f * 0.2f, "a loud key ducks it by the depth (12 dB is x0.25)");
        fill(voice_in, 0.0f);
        for (int i = 0; i < 40; ++i) graph.process(inputs, outputs);
        check(near(output.data(0)[200], 0.5f, 0.01f), "and it recovers after the key stops");
    }

    // ---- feedback: an echo built from a loop (mixer -> gain -> feedback -> mixer) ---------------------------------------------------
    {
        DspGraph graph;
        const NodeId in = graph.add_input(1), out = graph.add_output(1), mixer = graph.add_mixer(1);
        const NodeId half = graph.add_effect(gain_db(-6.0206f), 1, "half");
        const NodeId back = graph.add_feedback(1);
        check(graph.connect(in, mixer) && graph.connect(mixer, out) && graph.connect(mixer, half) && graph.connect(half, back) && graph.connect(back, mixer),
              "a loop through a feedback node");
        std::string error;
        check(graph.compile(&error), "compiles");
        graph.prepare(48000.0f, block);
        AudioBuffer input(1, block), output(1, block);
        input.clear();
        input.data(0)[0] = 1.0f;
        run(graph, input, output);
        check(near(output.data(0)[0], 1.0f), "the impulse passes at once");
        input.clear();
        run(graph, input, output);
        check(near(output.data(0)[0], 0.5f, 0.01f), "its echo returns exactly one block later at half the level");
        run(graph, input, output);
        check(near(output.data(0)[0], 0.25f, 0.01f), "and the next at a quarter");
        check(graph.latency_frames() >= block, "the loop's latency is reported");

        DspGraph bad;
        const NodeId a = bad.add_mixer(1), b = bad.add_mixer(1);
        (void)bad.connect(a, b);
        (void)bad.connect(b, a);
        std::string why;
        check(!bad.compile(&why) && !why.empty(), "a loop with no feedback node is refused, with the nodes named");
    }

    // ---- sources and effects as nodes, rates converted ---------------------------------------------------------------------------------
    {
        DspGraph graph;
        auto tone = std::make_shared<CallbackSource>(1, 24000, [](AudioBuffer &out, u32 frames) {
            for (u32 i = 0; i < frames; ++i) out.data(0)[i] = 0.25f;
            return frames;
        });
        const NodeId generator = graph.add_source(tone, "tone");
        const NodeId out = graph.add_output(1);
        check(graph.connect(generator, out) && graph.compile(), "a source is a node");
        graph.prepare(48000.0f, block);
        AudioBuffer output(1, block);
        for (int i = 0; i < 3; ++i) {
            output.clear();
            AudioBuffer *outputs[1] = {&output};
            graph.process({}, outputs);
        }
        check(near(output.data(0)[128], 0.25f, 0.01f), "a 24 kHz source plays in a 48 kHz graph");
        check(!graph.connect(out, generator) && !graph.connect(generator, 77), "nothing connects into a source, or from an output");
    }

    // ---- a graph as one effect on a bus, and as one source ---------------------------------------------------------------------------------
    {
        AudioEngineConfig config;
        config.block_frames = block;
        config.mix_threads = 0;
        config.outputs = {OutputDesc{OutputDesc::Kind::Speakers, "main", SpeakerLayout::stereo()}};
        AudioEngine engine(config);
        engine.set_listener({});

        auto graph = std::make_shared<DspGraph>();
        const NodeId in = graph->add_input(2), out = graph->add_output(2);
        const NodeId quiet = graph->add_effect(gain_db(-20.0f), 2, "quiet");
        (void)graph->connect(in, quiet);
        (void)graph->connect(quiet, out);
        const BusId bus = engine.add_bus(primary_output, "wet");
        engine.add_effect(bus, std::make_unique<GraphEffect>(graph, "My graph"));

        PlayParams p;
        p.source = std::make_shared<CallbackSource>(2, 48000, [](AudioBuffer &out, u32 frames) {
            for (u32 i = 0; i < frames; ++i) out.data(0)[i] = out.data(1)[i] = 0.5f;
            return frames;
        });
        p.bus = bus;
        p.spatial = false;
        engine.play(std::move(p));
        for (int i = 0; i < 12; ++i) engine.render_block();
        check(near(engine.bed(0).data(0)[100], 0.05f, 0.005f), "a graph on a bus processes what plays through it (-20 dB)");
        const auto described = engine.describe_bus(bus);
        check(described && described->effects.size() == 1 && described->effects[0].name == "My graph" && !described->effects[0].parameters.empty(), "and introspection sees its flattened parameters");

        auto generator_graph = std::make_shared<DspGraph>();
        auto constant = std::make_shared<CallbackSource>(1, 48000, [](AudioBuffer &out, u32 frames) {
            for (u32 i = 0; i < frames; ++i) out.data(0)[i] = 0.5f;
            return frames;
        });
        const NodeId g = generator_graph->add_source(constant, "constant");
        const NodeId trim = generator_graph->add_effect(gain_db(-6.0206f), 1, "trim");
        const NodeId o = generator_graph->add_output(1);
        (void)generator_graph->connect(g, trim);
        (void)generator_graph->connect(trim, o);
        auto source = std::make_shared<GraphSource>(generator_graph, 48000, block);
        check(source->channel_count() == 1 && source->inspect().kind == "graph", "a graph as a source says what it is");
        AudioBuffer read(1, 300);
        check(source->read(read, 300) == 300 && near(read.data(0)[299], 0.25f, 0.01f), "and reads any number of frames, block by block");
        PlayParams q;
        q.source = source;
        q.spatial = false;
        engine.play(std::move(q));
        for (int i = 0; i < 6; ++i) engine.render_block();
        check(engine.bed(0).data(0)[50] > 0.1f, "played by a voice like any sound");
    }

    // ---- sidechain on catalog effects: the ducker, compressor and gate listen to a key ---------------------------------------------------------
    {
        DspGraph graph;
        const NodeId music = graph.add_input(1, "music"), key = graph.add_input(1, "key"), out = graph.add_output(1);
        auto ducker = make_effect(EffectSpec(EffectKind::Ducker, {{"threshold", -30.0f}, {"depth", 20.0f}, {"attack", 1.0f}, {"release", 20.0f}}));
        check(ducker.has_value() && (*ducker)->accepts_sidechain(), "the ducker takes a sidechain");
        const NodeId node = graph.add_effect(std::move(*ducker), 1, "duck");
        check(graph.connect(music, node, 0) && graph.connect(key, node, 1) && graph.connect(node, out) && graph.compile(), "an effect with a key is wired like the ducker node");
        {
            DspGraph other;
            const NodeId a = other.add_input(1);
            check(!other.connect(a, other.add_effect(gain_db(0.0f), 1, "plain"), 1), "an effect without a sidechain has no key port");
        }
        graph.prepare(48000.0f, block);
        AudioBuffer music_in(1, block), key_in(1, block), output(1, block);
        fill(music_in, 0.5f);
        const AudioBuffer *inputs[2] = {&music_in, &key_in};
        AudioBuffer *outputs[1] = {&output};
        fill(key_in, 0.0f);
        graph.process(inputs, outputs);
        check(near(output.data(0)[100], 0.5f), "a quiet key leaves the music alone");
        fill(key_in, 0.5f);
        for (int i = 0; i < 6; ++i) graph.process(inputs, outputs);
        check(near(output.data(0)[200], 0.05f, 0.01f), "a loud key ducks it by the depth (20 dB is x0.1) although the music itself is the same");

        // A compressor keyed by another signal: quiet material squashed by a loud key.
        DspGraph keyed;
        const NodeId signal = keyed.add_input(1), loud = keyed.add_input(1), result = keyed.add_output(1);
        auto compressor = make_effect(EffectSpec(EffectKind::Compressor, {{"threshold", -20.0f}, {"ratio", 20.0f}, {"attack", 0.5f}, {"release", 30.0f}, {"knee", 0.0f}}));
        const NodeId comp = keyed.add_effect(std::move(*compressor), 1, "comp");
        (void)keyed.connect(signal, comp, 0);
        (void)keyed.connect(loud, comp, 1);
        (void)keyed.connect(comp, result);
        check(keyed.compile(), "a keyed compressor");
        keyed.prepare(48000.0f, block);
        AudioBuffer quiet_in(1, block), hot_in(1, block), squashed(1, block);
        fill(quiet_in, 0.05f);
        fill(hot_in, 0.0f);
        const AudioBuffer *ins[2] = {&quiet_in, &hot_in};
        AudioBuffer *outs[1] = {&squashed};
        for (int i = 0; i < 6; ++i) keyed.process(ins, outs);
        check(near(squashed.data(0)[200], 0.05f, 0.005f), "below the threshold nothing happens");
        fill(hot_in, 0.9f);
        for (int i = 0; i < 12; ++i) keyed.process(ins, outs);
        check(squashed.data(0)[200] < 0.02f, "the key's level, not the signal's, sets the gain reduction");
    }

    // ---- Doppler: a velocity (or ratio) shifts the pitch of any signal ---------------------------------------------------------------------------
    {
        const auto frequency_of = [](EffectSpec spec) {
            auto effect = make_effect(spec, 48000.0f, 1, block);
            AudioBuffer buffer(1, block);
            std::vector<float> captured;
            double phase = 0.0;
            for (int b = 0; b < 400; ++b) {
                for (u32 i = 0; i < block; ++i) {
                    buffer.data(0)[i] = static_cast<float>(0.5 * std::sin(phase));
                    phase += 2.0 * 3.14159265358979 * 1000.0 / 48000.0;
                }
                (*effect)->process(buffer);
                if (b >= 300) captured.insert(captured.end(), buffer.data(0), buffer.data(0) + block);
            }
            size_t crossings = 0;
            for (size_t i = 1; i < captured.size(); ++i) crossings += (captured[i - 1] < 0.0f) != (captured[i] < 0.0f) ? 1 : 0;
            return 0.5 * static_cast<double>(crossings) / static_cast<double>(captured.size()) * 48000.0;
        };
        const double up = frequency_of(EffectSpec(EffectKind::Doppler, {{"ratio", 1.5f}, {"smoothing", 1.0f}}));
        check(std::fabs(up - 1500.0) < 40.0, "a ratio of 1.5 turns 1000 Hz into 1500 Hz");
        const double down = frequency_of(EffectSpec(EffectKind::Doppler, {{"ratio", 0.5f}, {"smoothing", 1.0f}}));
        check(std::fabs(down - 500.0) < 25.0, "and 0.5 into 500 Hz");
        const double approaching = frequency_of(EffectSpec(EffectKind::Doppler, {{"velocity", 68.6f}, {"smoothing", 1.0f}}));
        check(std::fabs(approaching - 1250.0) < 35.0, "a source approaching at 68.6 m/s is heard a fifth higher... a quarter higher (c / (c - v) = 1.25)");
        const double unity = frequency_of(EffectSpec(EffectKind::Doppler));
        check(std::fabs(unity - 1000.0) < 25.0, "at no velocity the pitch is unchanged");
    }

    // ---- JSON ----------------------------------------------------------------------------------------------------------------------------
    {
        DspGraph graph;
        const NodeId in = graph.add_input(2), out = graph.add_output(2);
        (void)graph.connect(graph.add_effect(gain_db(-3.0f), 2, "trim"), out);
        (void)in;
        check(graph.compile(), "compiles");
        graph.prepare(48000.0f, block);
        const std::string json = to_json(graph.describe());
        check(json.front() == '{' && json.back() == '}' && json.find("\"name\":\"trim\"") != std::string::npos && json.find("\"trim.gain\"") != std::string::npos,
              "a graph describes its nodes, connections and parameters as JSON");
    }

    if (failures == 0) {
        std::cout << "AudioGraphTest: all checks passed\n";
    }
    return failures == 0 ? 0 : 1;
}
