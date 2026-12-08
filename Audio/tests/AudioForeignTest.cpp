// Effects and sources supplied through plain function tables (what a C, Rust or C# program passes): they behave like built-in nodes.

#include <Audio/Foreign.hpp>
#include <Audio/Graph.hpp>
#include <Audio/Mixer.hpp>

#include <chrono>
#include <cmath>
#include <iostream>
#include <memory>
#include <thread>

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

    // A "foreign" gain effect with one parameter and a ring-down tail, written the way a C program would.
    struct GainState {
        float gain = 1.0f;
        float sample_rate = 0.0f;
        std::uint32_t channels = 0;
        int resets = 0;
        int destroyed = 0;
        std::uint32_t prepared_frames = 0;
    };
    void gain_prepare(void *user, float sample_rate, std::uint32_t channels, std::uint32_t frames) {
        auto *s = static_cast<GainState *>(user);
        s->sample_rate = sample_rate;
        s->channels = channels;
        s->prepared_frames = frames;
    }
    void gain_process(void *user, float *const *planes, std::uint32_t channels, std::uint32_t frames) {
        const float gain = static_cast<GainState *>(user)->gain;
        for (std::uint32_t c = 0; c < channels; ++c) {
            for (std::uint32_t i = 0; i < frames; ++i) planes[c][i] *= gain;
        }
    }
    void gain_keyed(void *user, float *const *planes, std::uint32_t channels, std::uint32_t frames, const float *const *key, std::uint32_t key_channels) {
        // Gates the signal with the key: silence unless the key is up.
        (void)user;
        for (std::uint32_t c = 0; c < channels; ++c) {
            for (std::uint32_t i = 0; i < frames; ++i) planes[c][i] *= std::fabs(key[std::min(c, key_channels - 1)][i]) > 0.1f ? 1.0f : 0.0f;
        }
    }
    void gain_set(void *user, std::uint32_t index, float value) {
        if (index == 0) static_cast<GainState *>(user)->gain = value;
    }
    void gain_reset(void *user) { ++static_cast<GainState *>(user)->resets; }
    std::uint32_t gain_latency(void *) { return 17; }
    void gain_destroy(void *user) { ++static_cast<GainState *>(user)->destroyed; }

    struct RampState {
        float next = 0.0f;
        bool done = false;
    };
    std::uint32_t ramp_read(void *user, float *const *planes, std::uint32_t channels, std::uint32_t frames) {
        auto *s = static_cast<RampState *>(user);
        for (std::uint32_t i = 0; i < frames; ++i) {
            for (std::uint32_t c = 0; c < channels; ++c) planes[c][i] = s->next * (c == 0 ? 1.0f : -1.0f);
            s->next += 0.001f;
        }
        return frames;
    }
} // namespace

int main() {
    GainState state;
    {
        ForeignEffectCallbacks callbacks;
        callbacks.user = &state;
        callbacks.prepare = gain_prepare;
        callbacks.process = gain_process;
        callbacks.process_keyed = gain_keyed;
        callbacks.accepts_sidechain = true;
        callbacks.reset = gain_reset;
        callbacks.set_parameter = gain_set;
        callbacks.latency_frames = gain_latency;
        callbacks.destroy = gain_destroy;
        ForeignParameter gain;
        gain.name = "gain";
        gain.unit = "x";
        gain.minimum = 0.0f;
        gain.maximum = 4.0f;
        gain.default_value = 0.5f;

        auto effect = std::make_unique<ForeignEffect>("Foreign gain", callbacks, std::vector<ForeignParameter>{gain});
        check(effect->parameter_count() == 1 && near(effect->parameter(0), 0.5f) && effect->accepts_sidechain(), "a foreign effect lists its parameter and its sidechain");

        // On its own: prepared, processed, parameter set and clamped.
        effect->prepare(48000.0f, 2, 256);
        check(state.channels == 2 && state.prepared_frames == 256 && near(state.gain, 0.5f), "prepare is called, and the parameter defaults reach the effect");
        AudioBuffer buffer(2, 256);
        for (u32 c = 0; c < 2; ++c) for (u32 i = 0; i < 256; ++i) buffer.data(c)[i] = 1.0f;
        effect->process(buffer);
        check(near(buffer.data(0)[10], 0.5f) && near(buffer.data(1)[10], 0.5f), "process runs in place on every channel");
        effect->set_parameter(0, 100.0f);
        check(near(state.gain, 4.0f) && near(effect->parameter(0), 4.0f), "a parameter is clamped to its range before the callback sees it");
        const EffectInfo info = describe_effect(*effect);
        check(info.name == "Foreign gain" && info.latency_frames == 17 && info.parameters.size() == 1 && info.parameters[0].unit == "x" && info.sample_rate == 48000,
              "introspection treats it like any effect (name, latency, parameters, format)");

        // In a graph, with a key.
        DspGraph graph;
        const NodeId in = graph.add_input(1), key = graph.add_input(1), out = graph.add_output(1);
        const NodeId node = graph.add_effect(std::move(effect), 1, "foreign");
        check(graph.connect(in, node, 0) && graph.connect(key, node, 1) && graph.connect(node, out) && graph.compile(), "it is a graph node with a key port");
        check(graph.find_parameter("foreign.gain") < graph.parameter_count(), "and its parameter is listed as foreign.gain");
        graph.prepare(48000.0f, 256);
        AudioBuffer signal(1, 256), keyed(1, 256), result(1, 256);
        for (u32 i = 0; i < 256; ++i) {
            signal.data(0)[i] = 0.5f;
            keyed.data(0)[i] = i < 128 ? 1.0f : 0.0f;
        }
        const AudioBuffer *inputs[2] = {&signal, &keyed};
        AudioBuffer *outputs[1] = {&result};
        graph.process(inputs, outputs);
        check(near(result.data(0)[10], 0.5f) && near(result.data(0)[200], 0.0f), "the keyed callback gets the key (the first half is passed, the second gated)");
    }
    check(state.destroyed == 1, "the destroy callback runs exactly once when the effect is gone");

    // ---- on a bus of the real engine ---------------------------------------------------------------------------------------------------------------------
    {
        GainState bus_state;
        ForeignEffectCallbacks callbacks;
        callbacks.user = &bus_state;
        callbacks.process = gain_process;
        callbacks.set_parameter = gain_set;
        ForeignParameter gain;
        gain.name = "gain";
        gain.minimum = 0.0f;
        gain.maximum = 2.0f;
        gain.default_value = 0.25f;
        AudioEngineConfig config;
        config.block_frames = 256;
        config.mix_threads = 0;
        config.outputs = {OutputDesc{OutputDesc::Kind::Speakers, "main", SpeakerLayout::stereo()}};
        AudioEngine engine(config);
        engine.set_listener({});
        const BusId bus = engine.add_bus(primary_output, "custom");
        engine.add_effect(bus, std::make_unique<ForeignEffect>("Mine", callbacks, std::vector<ForeignParameter>{gain}));
        PlayParams p;
        p.source = std::make_shared<CallbackSource>(2, 48000, [](AudioBuffer &out, u32 frames) {
            for (u32 i = 0; i < frames; ++i) out.data(0)[i] = out.data(1)[i] = 0.8f;
            return frames;
        });
        p.bus = bus;
        p.spatial = false;
        engine.play(std::move(p));
        for (int i = 0; i < 12; ++i) engine.render_block();
        check(near(engine.bed(0).data(0)[100], 0.2f, 0.01f), "on a bus it processes what plays through it (0.8 x 0.25)");
        engine.set_effect_parameter(bus, 0, "gain", 1.0f);
        for (int i = 0; i < 12; ++i) engine.render_block();
        check(near(engine.bed(0).data(0)[100], 0.8f, 0.02f), "and a parameter set by name reaches the callback");
        const auto described = engine.describe_bus(bus);
        check(described && described->effects.size() == 1 && described->effects[0].name == "Mine" && near(described->effects[0].parameters[0].value, 1.0f), "and the bus describes it");
    }

    // ---- an effect of your own on one voice ---------------------------------------------------------------------------------------------------------------
    {
        GainState voice_state;
        ForeignEffectCallbacks callbacks;
        callbacks.user = &voice_state;
        callbacks.process = gain_process;
        callbacks.set_parameter = gain_set;
        ForeignParameter gain;
        gain.name = "gain";
        gain.maximum = 2.0f;
        gain.default_value = 0.25f;
        AudioEngineConfig config;
        config.block_frames = 256;
        config.mix_threads = 0;
        config.outputs = {OutputDesc{OutputDesc::Kind::Speakers, "main", SpeakerLayout::stereo()}};
        AudioEngine engine(config);
        engine.set_listener({});
        const auto constant = [](float v) {
            return std::make_shared<CallbackSource>(2, 48000, [v](AudioBuffer &out, u32 frames) {
                for (u32 i = 0; i < frames; ++i) out.data(0)[i] = out.data(1)[i] = v;
                return frames;
            });
        };
        PlayParams plain, shaped;
        plain.source = constant(0.4f);
        plain.spatial = false;
        shaped.source = constant(0.4f);
        shaped.spatial = false;
        const VoiceId untouched = engine.play(std::move(plain));
        const VoiceId mine = engine.play(std::move(shaped));
        check(engine.add_voice_effect(mine, std::make_unique<ForeignEffect>("Per voice", callbacks, std::vector<ForeignParameter>{gain})), "an effect object goes on one voice");
        check(!engine.add_voice_effect(99999, std::make_unique<ForeignEffect>("x", callbacks, std::vector<ForeignParameter>{})), "and not on a voice that does not exist");
        for (int i = 0; i < 12; ++i) engine.render_block();
        // Both voices play together: 0.4 untouched plus 0.4 x 0.25 = 0.5.
        check(near(engine.bed(0).data(0)[100], 0.5f, 0.02f), "only that voice is shaped (0.4 + 0.4 x 0.25)");
        const auto described = engine.describe_voice(mine);
        check(described && described->effects.size() == 1 && described->effects[0].name == "Per voice", "and it is described with the voice");
        (void)untouched;
    }

    // ---- the real-time contract is watched: a node that overruns block after block is bypassed and reported ---------------------------------------------------
    {
        struct Slow {
            int calls = 0;
        };
        static Slow slow;
        ForeignEffectCallbacks callbacks;
        callbacks.user = &slow;
        callbacks.process = [](void *user, float *const *planes, std::uint32_t channels, std::uint32_t frames) {
            ++static_cast<Slow *>(user)->calls;
            std::this_thread::sleep_for(std::chrono::milliseconds(9)); // a block of 256 frames at 48 kHz lasts 5.3 ms: this cannot keep up
            for (std::uint32_t c = 0; c < channels; ++c) for (std::uint32_t i = 0; i < frames; ++i) planes[c][i] = 0.0f;
        };
        ForeignEffect effect("Slow", callbacks, {});
        effect.prepare(48000.0f, 1, 256);
        AudioBuffer buffer(1, 256);
        for (int i = 0; i < 40; ++i) {
            for (u32 n = 0; n < 256; ++n) buffer.data(0)[n] = 0.5f;
            effect.process(buffer);
        }
        check(slow.calls == static_cast<int>(RealtimeWatch::limit), "the node is called until it has overrun the limit, then no more");
        check(near(buffer.data(0)[10], 0.5f), "and once bypassed its input passes through untouched");
        std::vector<Property> meters;
        effect.meters(meters);
        const auto find = [&](std::string_view name) -> const Property * {
            for (const Property &p : meters) if (p.name.cpp_string_view() == name) return &p;
            return nullptr;
        };
        check(find("bypassed") && std::get<bool>(find("bypassed")->value) && std::get<SFT::i64>(find("overruns")->value) >= static_cast<SFT::i64>(RealtimeWatch::limit) &&
                  std::get<SFT::f64>(find("callback_peak_time")->value) > std::get<SFT::f64>(find("block_budget")->value),
              "its meters say so: overruns counted, the slowest call against the block's budget, bypassed");
        effect.reset();
        buffer.data(0)[0] = 0.5f;
        effect.process(buffer);
        check(slow.calls == static_cast<int>(RealtimeWatch::limit) + 1, "a reset gives it another chance");
    }

    // ---- a foreign source, as a graph node and as a voice ----------------------------------------------------------------------------------------------------
    {
        RampState ramp;
        ForeignSourceCallbacks callbacks;
        callbacks.user = &ramp;
        callbacks.channels = 2;
        callbacks.sample_rate = 48000;
        callbacks.read = ramp_read;
        auto source = std::make_shared<ForeignSource>(callbacks);
        check(source->channel_count() == 2 && source->inspect().kind == "foreign" && !source->live(), "a foreign source reports what it is");
        AudioBuffer out(2, 100);
        check(source->read(out, 100) == 100 && near(out.data(0)[10], 0.01f) && near(out.data(1)[10], -0.01f), "its callback fills each channel");

        DspGraph graph;
        const NodeId generator = graph.add_source(source, "ramp");
        const NodeId output = graph.add_output(2);
        (void)graph.connect(generator, output);
        check(graph.compile(), "it is a graph node");
        graph.prepare(48000.0f, 256);
        AudioBuffer block(2, 256);
        AudioBuffer *outputs[1] = {&block};
        graph.process({}, outputs);
        check(block.data(0)[255] > 0.1f, "and runs inside it");
    }

    if (failures == 0) {
        std::cout << "AudioForeignTest: all checks passed\n";
    }
    return failures == 0 ? 0 : 1;
}
