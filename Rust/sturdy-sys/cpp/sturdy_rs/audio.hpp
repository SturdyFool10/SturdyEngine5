// Rust <-> SturdyEngine 5 shim for the standalone audio system (Audio/*). See src/audio.rs.
#pragma once

#include <array>
#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include <rust/cxx.h>

#include <Audio/DeviceSink.hpp>
#include <Audio/Foreign.hpp>
#include <Audio/GameParameters.hpp>
#include <Audio/Graph.hpp>
#include <Audio/Mixer.hpp>
#include <Audio/Source.hpp>
#include <Engine/EcsAudio.hpp>

namespace sturdy_rs::audio {

    struct SystemInfoDesc;
    struct StreamStatsDesc;
    struct PlayDesc;

    /// The audio system: the very same `AudioWorld` the engine and the C ABI run (mixer, device, sound manager, acoustics driver, physical
    /// reverbs), with no entities behind it. `engine` and `sink` are views into it. The world stops its device before the engine goes away.
    struct SystemBox {
        std::unique_ptr<SFT::Engine::AudioWorld> world;
        SFT::Audio::AudioEngine *engine = nullptr;
        const SFT::Audio::DeviceSink *sink = nullptr;
        SFT::u32 sample_rate = 48000;
        SFT::u32 block_frames = 256;
        /// Channels of each output, in order.
        std::vector<SFT::u32> output_channels;
    };

    struct StreamBox {
        std::shared_ptr<SFT::Audio::LiveSource> source;
    };

    /// A microphone and the tap its audio is read from (a tap delivers every captured frame once; the device's main source is what
    /// `play_capture` hands to the mixer).
    struct CaptureBox {
        std::unique_ptr<SFT::Audio::CaptureDevice> device;
        std::shared_ptr<SFT::Audio::LiveSource> tap;
        SFT::Audio::AudioBuffer scratch;
    };

    struct DeviceDesc;
    struct EffectParamDesc;
    struct MarkerDesc;
    struct VoiceEventDesc;

    rust::Vec<DeviceDesc> playback_devices();
    rust::Vec<DeviceDesc> capture_devices();
    rust::Vec<rust::String> effect_kinds();
    bool bus_add_effect(const SystemBox &system, std::uint32_t bus, rust::Str kind, rust::Slice<const EffectParamDesc> params);

    std::unique_ptr<CaptureBox> capture_start(rust::Str device, std::uint32_t sample_rate, std::uint32_t channels, float buffer_seconds);
    std::uint32_t capture_channels(const CaptureBox &capture);
    std::uint32_t capture_sample_rate(const CaptureBox &capture);
    rust::String capture_device_name(const CaptureBox &capture);
    std::size_t capture_read(const CaptureBox &capture, rust::Slice<float> out);
    float capture_peak(const CaptureBox &capture, std::uint32_t channel);
    std::uint64_t capture_dropped_samples(const CaptureBox &capture);
    std::uint64_t play_capture(const SystemBox &system, const CaptureBox &capture, const PlayDesc &desc);

    std::unique_ptr<SystemBox> system_new(rust::Slice<const std::uint32_t> layouts, const rust::Vec<rust::String> &devices, std::uint32_t sample_rate,
                                          std::uint32_t block_frames, bool headless);
    SystemInfoDesc system_info(const SystemBox &system);
    std::uint32_t system_output_count(const SystemBox &system);
    void system_pull(const SystemBox &system, std::uint32_t output, rust::Slice<float> out, std::uint32_t frames);

    rust::String system_describe(const SystemBox &system);
    rust::String output_describe(const SystemBox &system, std::uint32_t output);
    rust::String bus_describe(const SystemBox &system, std::uint32_t bus);
    rust::String voice_describe(const SystemBox &system, std::uint64_t voice);
    rust::Vec<std::uint64_t> voice_ids(const SystemBox &system);
    rust::Vec<std::uint32_t> bus_ids(const SystemBox &system);
    rust::String stream_describe(const StreamBox &stream);
    rust::String capture_describe(const CaptureBox &capture);
    rust::String effect_catalog();

    std::uint32_t bus_master(const SystemBox &system, std::uint32_t output);
    std::uint32_t bus_create(const SystemBox &system, std::uint32_t output, rust::Str name, std::uint32_t parent, float volume);
    void bus_set_volume(const SystemBox &system, std::uint32_t bus, float volume);
    void bus_set_muted(const SystemBox &system, std::uint32_t bus, bool muted);
    std::array<float, 2> bus_levels(const SystemBox &system, std::uint32_t bus);

    std::unique_ptr<StreamBox> stream_new(const SystemBox &system, std::uint32_t channels, std::uint32_t sample_rate, float buffer_seconds,
                                          float prefill_seconds, float max_latency_seconds, bool adaptive, std::uint32_t layout);
    std::size_t stream_push(const StreamBox &stream, rust::Slice<const float> interleaved);
    std::size_t stream_push_i16(const StreamBox &stream, rust::Slice<const std::int16_t> interleaved);
    void stream_close(const StreamBox &stream);
    StreamStatsDesc stream_stats(const StreamBox &stream);
    std::uint32_t stream_channels(const StreamBox &stream);

    std::uint64_t play_stream(const SystemBox &system, const StreamBox &stream, const PlayDesc &desc);
    void voice_stop(const SystemBox &system, std::uint64_t voice, float fade_seconds);
    void voice_set_volume(const SystemBox &system, std::uint64_t voice, float volume);
    void voice_set_pitch(const SystemBox &system, std::uint64_t voice, float pitch);
    void voice_set_position(const SystemBox &system, std::uint64_t voice, std::array<float, 3> position, std::array<float, 3> velocity);
    void voice_set_paused(const SystemBox &system, std::uint64_t voice, bool paused);
    void voice_seek(const SystemBox &system, std::uint64_t voice, double seconds);
    void voice_fade_volume(const SystemBox &system, std::uint64_t voice, float target, float seconds);
    void voice_fade_pitch(const SystemBox &system, std::uint64_t voice, float target, float seconds);
    bool voice_set_loop(const SystemBox &system, std::uint64_t voice, double start_seconds, double end_seconds, std::int32_t count);
    void voice_clear_loop(const SystemBox &system, std::uint64_t voice);
    std::uint32_t voice_add_marker(const SystemBox &system, std::uint64_t voice, const MarkerDesc &marker);
    void voice_remove_marker(const SystemBox &system, std::uint64_t voice, std::uint32_t marker_id);
    void voice_clear_markers(const SystemBox &system, std::uint64_t voice);
    void voice_reset_marker(const SystemBox &system, std::uint64_t voice, std::uint32_t marker_id, std::int32_t triggers);
    void voice_set_effect_parameter(const SystemBox &system, std::uint64_t voice, std::uint32_t effect_index, std::uint32_t parameter, float value);
    void record_voice_events(const SystemBox &system, bool enabled);
    rust::Vec<VoiceEventDesc> take_voice_events(const SystemBox &system, std::size_t max_count);
    bool set_output_volume(const SystemBox &system, std::uint32_t output, float volume);
    void add_ducking(const SystemBox &system, std::uint32_t target_bus, std::uint32_t trigger_bus, float reduction_db, float threshold_db, float attack_seconds,
                     float release_seconds);
    std::uint32_t bus_create_reverb(const SystemBox &system, std::uint32_t output, rust::Str name, float rt60, float size, float damping, float volume);
    void bus_set_effect_parameter(const SystemBox &system, std::uint32_t bus, std::uint32_t effect_index, rust::Str parameter, float value);
    double clock_seconds(const SystemBox &system);
    rust::Vec<float> output_tap(const SystemBox &system, std::uint32_t output, std::uint32_t count);
    void set_listener(const SystemBox &system, std::array<float, 3> position, std::array<float, 4> rotation, std::array<float, 3> velocity);
    void system_update(const SystemBox &system, float delta_seconds, std::array<float, 3> position, std::array<float, 4> rotation);

    // ---- nodes, graphs, game parameters ----------------------------------------------------------------------------------------

    struct EffectNodeBox;
    struct SourceNodeBox;
    struct ParameterCallbackBox;
    struct ParameterDefDesc;
    struct CurveDesc;

    struct EffectObj {
        std::unique_ptr<SFT::Audio::AudioEffect> effect;
    };
    struct SourceObj {
        std::shared_ptr<SFT::Audio::DataSource> source;
    };
    struct GraphObj {
        std::shared_ptr<SFT::Audio::DspGraph> graph;
    };
    struct ParametersObj {
        std::unique_ptr<SFT::Audio::GameParameters> parameters;
    };

    std::unique_ptr<EffectObj> effect_new_catalog(rust::Str kind, rust::Slice<const EffectParamDesc> params);
    std::unique_ptr<EffectObj> effect_new_custom(rust::Str name, rust::Slice<const ParameterDefDesc> parameters, rust::Box<EffectNodeBox> node, bool sidechain);
    bool bus_add_effect_object(const SystemBox &system, std::uint32_t bus, std::unique_ptr<EffectObj> effect);
    bool voice_add_effect_object(const SystemBox &system, std::uint64_t voice, std::unique_ptr<EffectObj> effect);

    std::unique_ptr<SourceObj> source_new_custom(std::uint32_t channels, std::uint32_t sample_rate, bool live, rust::Box<SourceNodeBox> node);
    std::uint64_t source_play(const SystemBox &system, const SourceObj &source, const PlayDesc &desc);
    struct SoundObj {
        std::shared_ptr<const SFT::Audio::SampleBuffer> buffer;
    };
    struct ResolverObj {
        std::map<std::string, std::shared_ptr<const SFT::Audio::SampleBuffer>> sounds;
    };
    std::unique_ptr<SourceObj> source_new_patch_resolved(const SystemBox &system, rust::Str json, const ResolverObj &resolver);
    std::unique_ptr<SoundObj> sound_load(rust::Str path);
    std::unique_ptr<SoundObj> sound_from_pcm(std::uint32_t channels, std::uint32_t sample_rate, rust::Slice<const float> interleaved);
    std::uint32_t sound_channels(const SoundObj &sound);
    std::uint32_t sound_sample_rate(const SoundObj &sound);
    std::uint64_t sound_frames(const SoundObj &sound);
    std::uint64_t sound_play(const SystemBox &system, const SoundObj &sound, const PlayDesc &desc, bool looping);
    std::unique_ptr<ResolverObj> resolver_new();
    void resolver_add(const ResolverObj &resolver, rust::Str name, const SoundObj &sound);
    std::unique_ptr<SourceObj> source_new_patch(const SystemBox &system, rust::Str json);
    bool source_set_parameter(const SourceObj &source, rust::Str name, float value);
    rust::String source_describe(const SourceObj &source);

    std::unique_ptr<GraphObj> graph_new();
    std::uint32_t graph_add_input(const GraphObj &graph, std::uint32_t channels, rust::Str name);
    std::uint32_t graph_add_output(const GraphObj &graph, std::uint32_t channels, rust::Str name);
    std::uint32_t graph_add_effect(const GraphObj &graph, std::unique_ptr<EffectObj> effect, std::uint32_t channels, rust::Str name);
    std::uint32_t graph_add_source(const GraphObj &graph, const SourceObj &source, rust::Str name);
    std::uint32_t graph_add_stream(const GraphObj &graph, const StreamBox &stream, rust::Str name);
    std::uint32_t graph_add_mixer(const GraphObj &graph, std::uint32_t channels, rust::Str name);
    std::uint32_t graph_add_matrix(const GraphObj &graph, std::uint32_t inputs, std::uint32_t outputs, rust::Slice<const float> gains, rust::Str name);
    std::uint32_t graph_add_delay(const GraphObj &graph, std::uint32_t channels, float max_seconds, float seconds, float feedback, float mix, rust::Str name);
    std::uint32_t graph_add_feedback(const GraphObj &graph, std::uint32_t channels, rust::Str name);
    std::uint32_t graph_add_ducker(const GraphObj &graph, std::uint32_t channels, float threshold_db, float depth_db, float attack_ms, float release_ms, rust::Str name);
    bool graph_connect(const GraphObj &graph, std::uint32_t from, std::uint32_t to, std::uint32_t port, float gain);
    bool graph_disconnect(const GraphObj &graph, std::uint32_t from, std::uint32_t to, std::uint32_t port);
    void graph_compile(const GraphObj &graph);
    bool graph_set_parameter(const GraphObj &graph, rust::Str name, float value);
    rust::Vec<rust::String> graph_parameter_names(const GraphObj &graph);
    rust::String graph_describe(const GraphObj &graph);
    std::unique_ptr<EffectObj> graph_as_effect(const GraphObj &graph, rust::Str name);
    std::unique_ptr<SourceObj> graph_as_source(const SystemBox &system, const GraphObj &graph);

    std::unique_ptr<ParametersObj> parameters_new(const SystemBox &system);
    std::uint32_t parameters_define(const ParametersObj &parameters, rust::Str name, float minimum, float maximum, float default_value);
    bool parameters_set(const ParametersObj &parameters, std::uint32_t id, float value);
    bool parameters_set_named(const ParametersObj &parameters, rust::Str name, float value);
    float parameters_get(const ParametersObj &parameters, std::uint32_t id);
    std::uint32_t parameters_bind_bus_volume(const ParametersObj &parameters, std::uint32_t id, std::uint32_t bus, const CurveDesc &curve, float smoothing_seconds);
    std::uint32_t parameters_bind_bus_effect(const ParametersObj &parameters, std::uint32_t id, std::uint32_t bus, std::uint32_t effect_index, rust::Str effect_parameter,
                                             const CurveDesc &curve, float smoothing_seconds);
    std::uint32_t parameters_bind_voice_volume(const ParametersObj &parameters, std::uint32_t id, std::uint64_t voice, const CurveDesc &curve, float smoothing_seconds);
    std::uint32_t parameters_bind_voice_pitch(const ParametersObj &parameters, std::uint32_t id, std::uint64_t voice, const CurveDesc &curve, float smoothing_seconds);
    std::uint32_t parameters_bind_graph(const ParametersObj &parameters, std::uint32_t id, const GraphObj &graph, rust::Str graph_parameter, const CurveDesc &curve,
                                        float smoothing_seconds);
    std::uint32_t parameters_bind_callback(const ParametersObj &parameters, std::uint32_t id, rust::Box<ParameterCallbackBox> callback, const CurveDesc &curve, float smoothing_seconds);
    bool parameters_unbind(const ParametersObj &parameters, std::uint32_t binding);
    void parameters_update(const ParametersObj &parameters, float dt);
    rust::String parameters_describe(const ParametersObj &parameters);

} // namespace sturdy_rs::audio
