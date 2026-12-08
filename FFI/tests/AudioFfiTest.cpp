/// Exercises the audio C ABI against a real `Engine`, headless (no playback device): setup with rare layouts, sounds and voices,
/// user-fed streams, a custom sink on the primary output, entity-attached sources, effects and handle lifetime rules.

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <numbers>
#include <string>
#include <thread>
#include <vector>

#include <Audio/Decoder.hpp>
#include <Engine/Engine.hpp>

#include <FFI/AbiSupport.hpp>

namespace {

    int failures = 0;
    void check(bool condition, const char *description) {
        if (!condition) {
            (void)std::fprintf(stderr, "AudioFfiTest: %s\n", description);
            ++failures;
        }
    }

    struct SinkProbe {
        std::atomic<uint64_t> frames{0};
        std::atomic<uint32_t> channels{0};
        std::atomic<float> peak{0.0f};
    };

    void STURDY_ABI_CALL on_audio(void *user, const float *interleaved, uint32_t frames, uint32_t channels, uint32_t) {
        auto *probe = static_cast<SinkProbe *>(user);
        probe->channels = channels;
        float peak = probe->peak.load();
        for (uint32_t i = 0; i < frames * channels; ++i) peak = std::max(peak, std::fabs(interleaved[i]));
        probe->peak = peak;
        probe->frames += frames;
    }

    bool wait_until(const std::function<bool()> &done) {
        for (int i = 0; i < 400 && !done(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(5));
        return done();
    }
} // namespace

int main() {
    using SFT::Ffi::HandleKind;
    using SFT::Ffi::ScopedHandle;

    SFT::Engine::Engine engine_object;
    const ScopedHandle engine_handle{HandleKind::Engine, &engine_object};
    const SturdyEngine engine{engine_handle.token()};

    SturdyAudioStats stats{};
    check(sturdy_audio_stats(engine, &stats) == STURDY_ERROR_NOT_AVAILABLE, "audio calls fail cleanly before enable");

    SturdyAudioConfig config{};
    config.struct_size = sizeof(config);
    config.layout = STURDY_AUDIO_LAYOUT_CHANNEL_COUNT;
    config.channel_count = 11; // a rare layout
    config.open_device = STURDY_FALSE;
    check(sturdy_audio_enable(engine, &config) == STURDY_OK, "audio enables without a device on an 11-speaker layout");
    config.channel_count = 99;
    check(sturdy_audio_enable(engine, &config) == STURDY_ERROR_OUT_OF_RANGE, "an impossible channel count is rejected");
    config.channel_count = 11;
    config.struct_size = 4;
    check(sturdy_audio_enable(engine, &config) == STURDY_ERROR_UNSUPPORTED_STRUCT_SIZE, "a short struct is rejected");

    // A custom sink on the primary output drives the mix with no device.
    SinkProbe probe;
    SturdyAudioSink sink{};
    check(sturdy_audio_sink_start(engine, 0, on_audio, &probe, 512, STURDY_TRUE, &sink) == STURDY_OK, "a sink starts on the primary output");

    // A stream fed from the outside (voice chat, video soundtrack), two channels at 44.1 kHz.
    SturdyAudioStream stream{};
    check(sturdy_audio_stream_create(engine, 2, 44100, 1.0f, &stream) == STURDY_OK, "a stream is created");
    std::vector<float> tone(44100 * 2);
    for (size_t i = 0; i < 44100; ++i) tone[i * 2] = tone[i * 2 + 1] = 0.4f * std::sin(2.0f * std::numbers::pi_v<float> * 330.0f * static_cast<float>(i) / 44100.0f);
    uint32_t accepted = 0;
    check(sturdy_audio_stream_push(stream, tone.data(), 44100, &accepted) == STURDY_OK && accepted == 44100, "frames are accepted");
    SturdyPlayOptions options{};
    options.struct_size = sizeof(options);
    options.volume = 1.0f;
    SturdyVoice voice{};
    check(sturdy_audio_stream_play(engine, stream, &options, &voice) == STURDY_OK, "the stream plays");
    check(wait_until([&] { return probe.peak.load() > 0.05f; }), "the stream's audio reaches the sink");
    check(probe.channels == 11, "the sink is delivered the layout's eleven channels");

    SturdyBool playing = STURDY_FALSE, finished = STURDY_FALSE;
    double position = 0.0;
    check(sturdy_voice_state(voice, &playing, &finished, &position) == STURDY_OK && finished == STURDY_FALSE, "voice state is readable");
    check(sturdy_voice_set_volume(voice, 0.5f) == STURDY_OK && sturdy_voice_pause(voice) == STURDY_OK && sturdy_voice_resume(voice) == STURDY_OK, "voice controls");
    check(sturdy_audio_stream_close(stream) == STURDY_OK, "the stream closes");
    double buffered = 0.0;
    check(sturdy_audio_stream_buffered_seconds(stream, &buffered) == STURDY_OK, "buffered time is readable");

    // The same kind of stream, created with explicit buffering and layout, fed 16-bit PCM and watched through its stats.
    {
        SturdyAudioStreamOptions ex{};
        ex.struct_size = sizeof(ex);
        ex.channels = 6;
        ex.sample_rate = 48000;
        ex.buffer_seconds = 1.0f;
        ex.prefill_seconds = 0.02f;
        ex.max_latency_seconds = 0.5f;
        ex.adaptive_rate = STURDY_TRUE;
        ex.layout = STURDY_AUDIO_STREAM_LAYOUT_SURROUND_5_1;
        SturdyAudioStream surround{};
        check(sturdy_audio_stream_create_ex(engine, &ex, &surround) == STURDY_OK, "a 5.1 stream is created with options");
        ex.layout = STURDY_AUDIO_STREAM_LAYOUT_STEREO;
        SturdyAudioStream refused{};
        check(sturdy_audio_stream_create_ex(engine, &ex, &refused) == STURDY_ERROR_INVALID_ARGUMENT, "a layout with the wrong channel count is refused");
        std::vector<int16_t> pcm(4800 * 6, 8192);
        uint32_t taken = 0;
        check(sturdy_audio_stream_push_i16(surround, pcm.data(), 4800, &taken) == STURDY_OK && taken == 4800, "16-bit frames are accepted");
        SturdyAudioStreamStats stats{};
        stats.struct_size = sizeof(stats);
        check(sturdy_audio_stream_stats(surround, &stats) == STURDY_OK && stats.buffered_seconds > 0.05 && stats.buffered_seconds < 0.11, "stream stats report the backlog");
        check(sturdy_audio_stream_release(surround) == STURDY_OK, "the 5.1 stream is released");
    }

    // Introspection: every part describes itself as JSON.
    {
        const auto read = [](auto &&call) {
            size_t need = 0;
            std::string text;
            if (call(nullptr, size_t{0}, &need) != STURDY_OK && need == 0) return std::string{};
            text.resize(need);
            if (call(text.data(), text.size(), &need) != STURDY_OK) return std::string{};
            text.resize(need > 0 ? need - 1 : 0); // without the terminator
            return text;
        };
        const std::string engine_json = read([&](char *b, size_t c, size_t *n) { return sturdy_audio_describe_json(engine, STURDY_AUDIO_INFO_ENGINE, 0, b, c, n); });
        check(engine_json.find("\"sample_rate\":") != std::string::npos && engine_json.find("\"buses\":[") != std::string::npos && engine_json.front() == '{' && engine_json.back() == '}',
              "the engine describes itself");
        const std::string bus_json = read([&](char *b, size_t c, size_t *n) { return sturdy_audio_describe_json(engine, STURDY_AUDIO_INFO_BUS, 0, b, c, n); });
        check(bus_json.find("\"name\":\"main master\"") != std::string::npos && bus_json.find("Master limiter") != std::string::npos, "so does a bus, with its effect chain");
        const std::string buses = read([&](char *b, size_t c, size_t *n) { return sturdy_audio_list_json(engine, STURDY_AUDIO_LIST_BUSES, b, c, n); });
        check(buses.size() > 2 && buses.front() == '[' && buses.back() == ']', "buses can be listed");
        const std::string stream_json = read([&](char *b, size_t c, size_t *n) { return sturdy_audio_stream_describe_json(stream, b, c, n); });
        check(stream_json.find("\"kind\":\"live\"") != std::string::npos && stream_json.find("\"underruns\"") != std::string::npos, "a stream reports its health");
        const std::string catalog = read([&](char *b, size_t c, size_t *n) { return sturdy_audio_effect_catalog_json(b, c, n); });
        check(catalog.find("\"kind\":\"compressor\"") != std::string::npos && catalog.find("\"threshold\"") != std::string::npos, "the effect catalog lists parameters with ranges");
        const std::string playback = read([&](char *b, size_t c, size_t *n) { return sturdy_audio_devices_json(STURDY_FALSE, b, c, n); });
        check(!playback.empty() && playback.front() == '[', "devices can be listed");
        size_t unused = 0;
        check(sturdy_audio_describe_json(engine, STURDY_AUDIO_INFO_BUS, 999, nullptr, 0, &unused) == STURDY_ERROR_OUT_OF_RANGE, "an unknown bus is an error");
    }

    // Nodes of your own, a routing graph, and game-parameter mappings, all through the C ABI.
    {
        struct Halver {
            float gain = 1.0f;
            std::atomic<int> destroyed{0};
        };
        static Halver halver;
        SturdyAudioEffectCallbacks callbacks{};
        callbacks.struct_size = sizeof(callbacks);
        callbacks.user_data = &halver;
        callbacks.process = [](void *user, float *const *planes, uint32_t channels, uint32_t frames) {
            const float gain = static_cast<Halver *>(user)->gain;
            for (uint32_t c = 0; c < channels; ++c) {
                for (uint32_t i = 0; i < frames; ++i) planes[c][i] *= gain;
            }
        };
        callbacks.set_parameter = [](void *user, uint32_t index, float value) {
            if (index == 0) static_cast<Halver *>(user)->gain = value;
        };
        callbacks.destroy = [](void *user) { ++static_cast<Halver *>(user)->destroyed; };
        SturdyAudioParameterDesc gain_param{};
        gain_param.name = "gain";
        gain_param.unit = "x";
        gain_param.minimum = 0.0f;
        gain_param.maximum = 2.0f;
        gain_param.default_value = 0.5f;
        SturdyAudioEffect custom{};
        check(sturdy_audio_effect_create_custom("Halver", &callbacks, &gain_param, 1, &custom) == STURDY_OK, "a custom effect is created from function pointers");
        SturdyAudioEffectCallbacks bad = callbacks;
        bad.process = nullptr;
        SturdyAudioEffect refused{};
        check(sturdy_audio_effect_create_custom("x", &bad, nullptr, 0, &refused) == STURDY_ERROR_INVALID_ARGUMENT, "an effect without a process callback is refused");

        SturdyAudioBus effect_bus{};
        check(sturdy_audio_bus_create(engine, 0, "custom", nullptr, 1.0f, &effect_bus) == STURDY_OK, "a bus for it");
        check(sturdy_audio_bus_add_effect(engine, effect_bus, custom) == STURDY_OK, "the effect goes on the bus, which takes it over");
        check(sturdy_audio_bus_add_effect(engine, effect_bus, custom) == STURDY_ERROR_HANDLE_EXPIRED, "and the handle is used up");
        std::string bus_json;
        {
            size_t need = 0;
            (void)sturdy_audio_describe_json(engine, STURDY_AUDIO_INFO_BUS, effect_bus.id, nullptr, 0, &need);
            bus_json.resize(need);
            (void)sturdy_audio_describe_json(engine, STURDY_AUDIO_INFO_BUS, effect_bus.id, bus_json.data(), bus_json.size(), &need);
        }
        check(bus_json.find("\"name\":\"Halver\"") != std::string::npos && bus_json.find("\"name\":\"gain\"") != std::string::npos, "and introspection lists it with its parameter");

        // A constant generator, a mixer, a ducker keyed by a second generator, played as one source.
        struct Constant {
            float value;
        };
        static Constant music_level{0.5f}, voice_level{0.4f};
        const auto make_source = [&](Constant *level, SturdyAudioSource *out) {
            SturdyAudioSourceCallbacks source{};
            source.struct_size = sizeof(source);
            source.user_data = level;
            source.channels = 1;
            source.sample_rate = 48000;
            source.read = [](void *user, float *const *planes, uint32_t, uint32_t frames) {
                const float v = static_cast<Constant *>(user)->value;
                for (uint32_t i = 0; i < frames; ++i) planes[0][i] = v;
                return frames;
            };
            return sturdy_audio_source_create_custom(&source, out);
        };
        SturdyAudioSource music{}, speech{};
        check(make_source(&music_level, &music) == STURDY_OK && make_source(&voice_level, &speech) == STURDY_OK, "custom sources");

        SturdyAudioGraph graph{};
        check(sturdy_audio_graph_create(&graph) == STURDY_OK, "a graph");
        SturdyAudioNode music_node = 0, speech_node = 0, duck = 0, out_node = 0;
        check(sturdy_audio_graph_add_source(graph, music, "music", &music_node) == STURDY_OK && sturdy_audio_graph_add_source(graph, speech, "speech", &speech_node) == STURDY_OK &&
                  sturdy_audio_graph_add_ducker(graph, 1, -30.0f, 20.0f, 1.0f, 30.0f, "duck", &duck) == STURDY_OK && sturdy_audio_graph_add_output(graph, 1, "out", &out_node) == STURDY_OK,
              "its nodes are added");
        check(sturdy_audio_graph_connect(graph, music_node, duck, 0, 1.0f) == STURDY_OK && sturdy_audio_graph_connect(graph, speech_node, duck, 1, 1.0f) == STURDY_OK &&
                  sturdy_audio_graph_connect(graph, duck, out_node, 0, 1.0f) == STURDY_OK,
              "wired: music through the ducker, speech as its key");
        check(sturdy_audio_graph_connect(graph, out_node, music_node, 0, 1.0f) == STURDY_ERROR_INVALID_ARGUMENT, "a nonsense connection is refused");
        char error[256] = {};
        size_t error_length = 0;
        check(sturdy_audio_graph_compile(graph, error, sizeof(error), &error_length) == STURDY_OK, "it compiles");
        check(sturdy_audio_graph_set_parameter(graph, "duck.depth", 30.0f) == STURDY_OK && sturdy_audio_graph_set_parameter(graph, "nothing.here", 1.0f) == STURDY_ERROR_INVALID_ARGUMENT,
              "its parameters are set by node.parameter");
        SturdyAudioSource graph_source{};
        check(sturdy_audio_graph_as_source(engine, graph, &graph_source) == STURDY_OK, "run as a source");
        SturdyAudioBus graph_bus{};
        check(sturdy_audio_bus_create(engine, 0, "graph", nullptr, 1.0f, &graph_bus) == STURDY_OK, "on a bus of its own");
        SturdyPlayOptions graph_options{};
        graph_options.struct_size = sizeof(graph_options);
        graph_options.volume = 1.0f;
        SturdyVoice graph_voice{};
        check(sturdy_audio_source_play(engine, graph_source, graph_bus, &graph_options, &graph_voice) == STURDY_OK, "and played");
        float peak = 0.0f, rms = 0.0f;
        check(wait_until([&] { return sturdy_audio_bus_levels(engine, graph_bus, &peak, &rms) == STURDY_OK && peak > 0.001f && peak < 0.05f; }),
              "the music is ducked by the speech (0.5 -> about 0.05 with 20 dB of depth)");

        // A game parameter drives the graph and a bus.
        SturdyAudioParameters game{};
        check(sturdy_audio_parameters_create(engine, &game) == STURDY_OK, "game parameters");
        uint32_t tension = 0, binding = 0, volume_binding = 0;
        check(sturdy_audio_parameters_define(game, "tension", 0.0f, 1.0f, 0.0f, &tension) == STURDY_OK, "a parameter is defined");
        const float points[4] = {0.0f, 0.0f, 1.0f, 60.0f};
        SturdyAudioCurve curve{};
        curve.struct_size = sizeof(curve);
        curve.shape = STURDY_AUDIO_CURVE_LINEAR;
        curve.point_count = 2;
        curve.points = points;
        check(sturdy_audio_parameters_bind_graph(game, tension, graph, "duck.depth", &curve, 0.0f, &binding) == STURDY_OK, "bound to the ducker's depth");
        const float volume_points[4] = {0.0f, 1.0f, 1.0f, 0.25f};
        SturdyAudioCurve volume_curve = curve;
        volume_curve.points = volume_points;
        check(sturdy_audio_parameters_bind_bus_volume(game, tension, graph_bus, &volume_curve, 0.0f, &volume_binding) == STURDY_OK, "and to a bus's volume");
        check(sturdy_audio_parameters_bind_graph(game, tension, graph, "no.such", &curve, 0.0f, &binding) == STURDY_ERROR_INVALID_ARGUMENT, "an unknown graph parameter is refused");
        check(sturdy_audio_parameters_set_named(game, "tension", 1.0f) == STURDY_OK && sturdy_audio_parameters_update(game, 0.016f) == STURDY_OK, "set and updated");
        std::string described;
        {
            size_t need = 0;
            (void)sturdy_audio_parameters_describe_json(game, nullptr, 0, &need);
            described.resize(need);
            (void)sturdy_audio_parameters_describe_json(game, described.data(), described.size(), &need);
        }
        check(described.find("\"name\":\"tension\"") != std::string::npos && described.find("\"value\":1.0") != std::string::npos, "the mapping describes itself");
        std::string bus_after;
        {
            size_t need = 0;
            (void)sturdy_audio_describe_json(engine, STURDY_AUDIO_INFO_BUS, graph_bus.id, nullptr, 0, &need);
            bus_after.resize(need);
            (void)sturdy_audio_describe_json(engine, STURDY_AUDIO_INFO_BUS, graph_bus.id, bus_after.data(), bus_after.size(), &need);
        }
        check(bus_after.find("\"volume\":0.25") != std::string::npos, "and the bus volume followed the game value");
        check(sturdy_audio_parameters_unbind(game, volume_binding) == STURDY_OK && sturdy_audio_parameters_unbind(game, volume_binding) == STURDY_ERROR_INVALID_ARGUMENT, "bindings can be removed");
        check(sturdy_audio_parameters_release(game) == STURDY_OK && sturdy_audio_graph_release(graph) == STURDY_OK && sturdy_audio_source_release(music) == STURDY_OK &&
                  sturdy_audio_source_release(speech) == STURDY_OK && sturdy_audio_source_release(graph_source) == STURDY_OK && sturdy_voice_release(graph_voice) == STURDY_OK,
              "everything releases");
    }

    // Procedural sound from data: a patch described in JSON, with a live control.
    {
        const char *bell = R"({
            "nodes": [
              {"id": "hit", "type": "param", "name": "hit", "default": 0, "min": 0, "max": 1},
              {"id": "ring", "type": "modal", "strike": "hit", "modes": [ {"frequency": 800, "decay": 0.5, "gain": 1}, {"frequency": 2140, "decay": 0.3, "gain": 0.4} ]} ],
            "output": "ring" })";
        SturdyAudioSource patch{};
        char error[256] = {};
        size_t error_length = 0;
        check(sturdy_audio_patch_create(engine, bell, error, sizeof(error), &error_length, &patch) == STURDY_OK && error_length == 0, "a patch is created from JSON");
        SturdyAudioSource broken{};
        check(sturdy_audio_patch_create(engine, R"({"nodes":[{"id":"w","type":"waveshape","input":1,"shape":"zigzag"}],"output":"w"})", error, sizeof(error), &error_length, &broken) ==
                      STURDY_ERROR_INVALID_ARGUMENT &&
                  std::string{error}.find("zigzag") != std::string::npos,
              "a mistake in the patch is reported by name");
        check(sturdy_audio_source_set_parameter(patch, "hit", 1.0f) == STURDY_OK && sturdy_audio_source_set_parameter(patch, "nothing", 1.0f) == STURDY_ERROR_INVALID_ARGUMENT,
              "its controls are set by name");
        SturdyAudioBus patch_bus{};
        check(sturdy_audio_bus_create(engine, 0, "bells", nullptr, 1.0f, &patch_bus) == STURDY_OK, "a bus");
        SturdyPlayOptions patch_options{};
        patch_options.struct_size = sizeof(patch_options);
        patch_options.volume = 1.0f;
        SturdyVoice bell_voice{};
        check(sturdy_audio_source_play(engine, patch, patch_bus, &patch_options, &bell_voice) == STURDY_OK, "played");
        float peak = 0.0f, rms = 0.0f;
        check(wait_until([&] { return sturdy_audio_bus_levels(engine, patch_bus, &peak, &rms) == STURDY_OK && peak > 0.01f; }), "the struck bell is heard");
        std::string patch_json;
        {
            size_t need = 0;
            (void)sturdy_audio_source_describe_json(patch, nullptr, 0, &need);
            patch_json.resize(need);
            (void)sturdy_audio_source_describe_json(patch, patch_json.data(), patch_json.size(), &need);
        }
        check(patch_json.find("\"kind\":\"patch\"") != std::string::npos && patch_json.find("parameter.hit") != std::string::npos, "and the patch lists its controls");
        check(sturdy_voice_release(bell_voice) == STURDY_OK && sturdy_audio_source_release(patch) == STURDY_OK, "released");
    }

    // A stereo patch (an output node per channel) and an effect on one voice.
    {
        const char *pair = R"({"nodes":[{"id":"l","type":"oscillator","waveform":"sine","frequency":300},{"id":"r","type":"oscillator","waveform":"sine","frequency":700}],"outputs":["l","r"]})";
        SturdyAudioSource stereo{};
        char error[128] = {};
        size_t length = 0;
        check(sturdy_audio_patch_create(engine, pair, error, sizeof(error), &length, &stereo) == STURDY_OK, "a patch with two outputs is created");
        std::string described;
        {
            size_t need = 0;
            (void)sturdy_audio_source_describe_json(stereo, nullptr, 0, &need);
            described.resize(need);
            (void)sturdy_audio_source_describe_json(stereo, described.data(), described.size(), &need);
        }
        check(described.find("\"channels\":2") != std::string::npos, "and is a two-channel source");

        SturdyAudioBus voice_bus{};
        check(sturdy_audio_bus_create(engine, 0, "per-voice", nullptr, 1.0f, &voice_bus) == STURDY_OK, "a bus");
        SturdyPlayOptions options{};
        options.struct_size = sizeof(options);
        options.volume = 1.0f;
        SturdyVoice the_voice{};
        check(sturdy_audio_source_play(engine, stereo, voice_bus, &options, &the_voice) == STURDY_OK, "played");
        float peak = 0.0f, rms = 0.0f;
        check(wait_until([&] { return sturdy_audio_bus_levels(engine, voice_bus, &peak, &rms) == STURDY_OK && peak > 0.3f; }), "at full level");
        SturdyAudioEffect quarter{};
        const char *names[1] = {"gain"};
        const float values[1] = {-12.0f};
        check(sturdy_audio_effect_create("gain_pan", names, values, 1, &quarter) == STURDY_OK, "a catalog effect for the voice");
        check(sturdy_voice_add_effect(engine, the_voice, quarter) == STURDY_OK && sturdy_voice_add_effect(engine, the_voice, quarter) == STURDY_ERROR_HANDLE_EXPIRED,
              "goes on the voice, which takes it over");
        check(wait_until([&] { return sturdy_audio_bus_levels(engine, voice_bus, &peak, &rms) == STURDY_OK && peak < 0.3f && peak > 0.05f; }), "and only that voice gets quieter (12 dB down)");
        check(sturdy_voice_release(the_voice) == STURDY_OK && sturdy_audio_source_release(stereo) == STURDY_OK, "released");
    }

    // A bus per participant: its own volume, mute and meter, under the master.
    {
        SturdyAudioBus master{}, caller{};
        check(sturdy_audio_bus_master(engine, 0, &master) == STURDY_OK, "the master bus is found");
        check(sturdy_audio_bus_create(engine, 0, "caller", nullptr, 1.0f, &caller) == STURDY_OK && caller.id != master.id, "a participant bus is created");
        check(sturdy_audio_bus_master(engine, 99, &master) == STURDY_ERROR_OUT_OF_RANGE, "an unknown output is refused");
        SturdyAudioStreamOptions ex{};
        ex.struct_size = sizeof(ex);
        ex.channels = 2;
        ex.sample_rate = 48000;
        ex.buffer_seconds = 1.0f;
        ex.layout = STURDY_AUDIO_STREAM_LAYOUT_STEREO;
        SturdyAudioStream voice_stream{};
        check(sturdy_audio_stream_create_ex(engine, &ex, &voice_stream) == STURDY_OK, "a participant stream is created");
        std::vector<float> chatter(48000 * 2, 0.3f);
        uint32_t taken = 0;
        check(sturdy_audio_stream_push(voice_stream, chatter.data(), 48000, &taken) == STURDY_OK && taken == 48000, "participant audio is accepted");
        SturdyPlayOptions options{};
        options.struct_size = sizeof(options);
        options.volume = 1.0f;
        SturdyVoice on_bus{};
        check(sturdy_audio_stream_play_on_bus(engine, voice_stream, caller, &options, &on_bus) == STURDY_OK, "the stream plays on its bus");
        float peak = 0.0f, rms = 0.0f;
        check(wait_until([&] { return sturdy_audio_bus_levels(engine, caller, &peak, &rms) == STURDY_OK && peak > 0.05f; }), "the bus meter sees the audio");
        check(sturdy_audio_bus_set_muted(engine, caller, STURDY_TRUE) == STURDY_OK, "a bus can be muted");
        check(wait_until([&] { return sturdy_audio_bus_levels(engine, caller, &peak, &rms) == STURDY_OK && peak < 0.001f; }), "a muted bus is silent");
        check(sturdy_audio_bus_set_volume(engine, caller, 0.5f) == STURDY_OK, "a bus volume can be set");
        check(sturdy_audio_stream_release(voice_stream) == STURDY_OK, "the participant stream is released");
    }

    // A sound from a file, attached to an entity.
    const auto path = std::filesystem::temp_directory_path() / "sturdy_ffi_audio_test.wav";
    {
        SFT::Audio::SampleBuffer buffer;
        buffer.channels = 1;
        buffer.sample_rate = 48000;
        auto samples = std::make_shared<std::vector<float>>(48000);
        for (size_t i = 0; i < samples->size(); ++i) (*samples)[i] = 0.3f * std::sin(0.06f * static_cast<float>(i));
        buffer.samples = samples;
        check(SFT::Audio::write_wav(path, buffer).has_value(), "the test file is written");
    }
    SturdySound sound{};
    check(sturdy_sound_load(engine, path.string().c_str(), &sound) == STURDY_OK, "a sound loads");
    SturdyVoice second{};
    check(sturdy_sound_play(engine, sound, nullptr, &second) == STURDY_OK, "a sound plays with default options");
    check(sturdy_audio_stats(engine, &stats) == STURDY_OK && stats.voices >= 1, "stats count the voices");

    const SFT::Ecs::Entity spawned = engine_object.ecs_world().spawn(SFT::Engine::WorldTransform{});
    const SturdyEntity entity{spawned.index, spawned.generation};
    const float offset[3] = {0.0f, 1.0f, 0.0f};
    check(sturdy_audio_source_attach(engine, entity, sound, STURDY_AUDIO_ATTACH_ENTITY, offset, &options) == STURDY_OK, "a source attaches to an entity (parenting)");
    check(sturdy_audio_listener_attach(engine, entity, 1.0f) == STURDY_OK, "an entity becomes the listener");
    check(static_cast<bool>(engine_object.ecs_world().get_component<SFT::Engine::AudioSource>(spawned)), "the source component exists");
    check(sturdy_audio_source_attach(engine, SturdyEntity{999, 1}, sound, STURDY_AUDIO_ATTACH_WORLD, nullptr, nullptr) == STURDY_ERROR_ENTITY_NOT_ALIVE, "a dead entity is reported");

    // Effects by catalog name.
    uint32_t effects = 0;
    check(sturdy_audio_effect_count(&effects) == STURDY_OK && effects >= 15, "the effect catalog is listed");
    char name[64] = {};
    bool has_noise_reduction = false;
    for (uint32_t i = 0; i < effects; ++i) {
        size_t length = 0;
        check(sturdy_audio_effect_name(i, name, sizeof(name), &length) == STURDY_OK, "effect names are readable");
        has_noise_reduction |= std::strcmp(name, "noise_reduction") == 0;
    }
    check(has_noise_reduction, "noise reduction is in the catalog");
    const char *names[] = {"reduction"};
    const float values[] = {18.0f};
    check(sturdy_audio_master_effect_add(engine, "noise_reduction", names, values, 1) == STURDY_OK, "an effect is added by name");
    const char *typo[] = {"redution"};
    check(sturdy_audio_master_effect_add(engine, "noise_reduction", typo, values, 1) == STURDY_ERROR_INVALID_ARGUMENT, "a misspelt parameter is reported");
    check(sturdy_audio_master_effect_add(engine, "no_such_effect", nullptr, nullptr, 0) == STURDY_ERROR_NOT_AVAILABLE, "an unknown effect is reported");

    // Lifetime: released handles expire, never alias.
    check(sturdy_voice_release(voice) == STURDY_OK && sturdy_voice_release(voice) != STURDY_OK, "a voice releases once");
    check(sturdy_voice_set_volume(voice, 1.0f) != STURDY_OK, "a released voice is refused");
    check(sturdy_voice_release(second) == STURDY_OK && sturdy_sound_release(sound) == STURDY_OK && sturdy_audio_stream_release(stream) == STURDY_OK, "everything releases");
    check(sturdy_audio_sink_stop(sink) == STURDY_OK, "the sink stops");
    check(sturdy_sound_play(engine, sound, nullptr, nullptr) != STURDY_OK, "a released sound is refused");
    check(sturdy_audio_disable(engine) == STURDY_OK, "audio disables");
    std::filesystem::remove(path);
    return failures == 0 ? 0 : 1;
}
