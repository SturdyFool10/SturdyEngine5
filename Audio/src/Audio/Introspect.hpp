#pragma once

#include <Audio/Channels.hpp>
#include <Audio/Spatial.hpp>
#include <Foundation/Foundation.hpp>

#include <array>
#include <string>
#include <variant>
#include <vector>

/// Everything about everything: every source, effect, bus, voice, output and the engine itself can describe its state as plain
/// data, so an application can show it, log it, adapt to it (a stream's underruns say to raise its prefill; an effect's latency says
/// how far to delay the video) or hand it to another language. Each description also has a JSON form (`to_json`) with the same
/// field names, which is what the C ABI and scripting layers return.
///
/// Threading: the descriptions are built from state that is safe to read from any thread (atomics the audio thread publishes,
/// immutable data, and copies the game thread keeps of what it asked for). Values the audio thread changes by itself (a voice's
/// position in its sound, a compressor's gain reduction) are the last ones it published, at most one block old.
namespace SFT::Audio {

    /// A named value for the things that only some kinds of object have (a live stream's underruns, a compressor's gain reduction).
    struct Property {
        UString name;
        std::variant<bool, i64, f64, UString> value;
        UString unit;

        [[nodiscard]] static Property boolean(UString name, bool v) { return {std::move(name), v, {}}; }
        [[nodiscard]] static Property integer(UString name, i64 v, UString unit = {}) { return {std::move(name), v, std::move(unit)}; }
        [[nodiscard]] static Property real(UString name, f64 v, UString unit = {}) { return {std::move(name), v, std::move(unit)}; }
        [[nodiscard]] static Property text(UString name, UString v) { return {std::move(name), std::move(v), {}}; }
    };

    /// "front_left", "lfe", "top_rear_right", ... the stable names of channel roles.
    [[nodiscard]] const char *role_name(ChannelRole role) noexcept;

    /// One channel of a layout.
    struct ChannelDescription {
        UString role;
        f32 azimuth_degrees = 0.0f;   ///< positive is to the left of forward
        f32 elevation_degrees = 0.0f; ///< positive is up
    };

    /// What a source's channels are.
    struct LayoutInfo {
        UString kind;        ///< "speakers", "ambisonic" or "discrete"
        UString name;        ///< "5.1", "ambisonic order 3", "7 discrete channels"
        u32 channels = 0;
        u32 ambisonic_order = 0;
        std::vector<ChannelDescription> speakers; ///< per channel, for "speakers" layouts
    };

    [[nodiscard]] LayoutInfo describe_layout(const ChannelLayoutInfo &layout);
    [[nodiscard]] LayoutInfo describe_layout(const SpeakerLayout &layout);

    /// A source of audio: a decoded sound, a streamed file, a live feed (microphone, network, a decoder you push into), a callback,
    /// a synthesis patch, or a wrapper that converts one of those.
    struct SourceInfo {
        UString kind;                 ///< "buffer", "stream", "live", "rate_converter", "callback", "patch", "modal_impact", ...
        u32 channels = 0;
        u32 sample_rate = 0;          ///< the rate it delivers at (what the mixer reads)
        u32 native_rate = 0;          ///< the rate of its own data (a file's rate), which positions and lengths are counted in
        LayoutInfo layout;
        bool seekable = false;
        bool live = false;            ///< fed from outside: a short read means starved, not finished
        bool supports_rate = false;   ///< pitch and speed changes are applied by the source itself
        bool finished = false;
        u64 position_frames = 0;      ///< in `native_rate` frames
        u64 length_frames = 0;        ///< 0 for endless or unknown
        f64 position_seconds = 0.0;
        f64 duration_seconds = 0.0;   ///< 0 for endless or unknown
        std::vector<Property> details; ///< kind-specific values
        std::vector<SourceInfo> inputs; ///< the sources a wrapper reads from
    };

    /// One control of an effect with its range and current value.
    struct ParameterState {
        u32 index = 0;
        UString name;
        UString unit;
        f32 minimum = 0.0f;
        f32 maximum = 1.0f;
        f32 default_value = 0.0f;
        f32 value = 0.0f;
        bool logarithmic = false;
        std::vector<UString> choices; ///< for enumerated parameters: the name of value 0, 1, 2, ...
    };

    /// A processing node: a filter, a compressor, a reverb, anything that runs on a bus, a voice or a buffer.
    struct EffectInfo {
        u32 index = 0;                ///< position in its chain
        UString name;                 ///< "Compressor"
        UString kind;                 ///< the catalog token ("compressor"), or "custom"
        u32 sample_rate = 0;          ///< what it is prepared for (0 before `prepare`)
        u32 channels = 0;
        u32 max_block_frames = 0;
        u32 latency_frames = 0;       ///< how far it delays the signal (look-ahead)
        f64 latency_seconds = 0.0;
        u32 tail_frames = 0;          ///< how long it keeps sounding after its input stops
        f64 tail_seconds = 0.0;
        std::vector<ParameterState> parameters;
        std::vector<Property> meters; ///< live readings: gain reduction, gate state, ...
    };

    /// A mix bus.
    struct BusInfo {
        u32 id = 0;
        UString name;
        u32 output = 0;
        u32 parent = 0xFFFFFFFFu;     ///< 0xFFFFFFFF for an output's master
        u32 depth = 0;
        bool master = false;
        f32 volume = 1.0f;
        bool muted = false;
        f32 peak = 0.0f;              ///< of the last mixed block
        f32 rms = 0.0f;
        u32 channels = 0;
        u32 latency_frames = 0;       ///< the effect chain's total look-ahead
        std::vector<u32> children;
        std::vector<EffectInfo> effects;
    };

    /// A playing sound.
    struct VoiceInfo {
        u32 id = 0;
        UString state;                ///< "pending", "playing", "paused", "virtual" (inaudible, keeping its place) or "finished"
        SourceInfo source;
        std::vector<u32> buses;       ///< the bus(es) it plays through; the first is the primary
        f32 volume = 1.0f;            ///< as set
        f32 pitch = 1.0f;
        bool spatial = false;
        UString space;                ///< "world" or "listener_relative"
        UString panner;               ///< "vbap" or "ambisonic"
        std::array<f32, 3> position{};
        std::array<f32, 3> velocity{};
        UString rolloff;              ///< the distance model: "inverse", "linear", "exponential", "logarithmic"
        f32 min_distance = 0.0f, max_distance = 0.0f, rolloff_factor = 0.0f;
        f32 spread = 0.0f;
        f32 priority = 1.0f;
        f32 doppler_factor = 1.0f;
        u32 aux_bus = 0xFFFFFFFFu;
        f32 aux_send = 0.0f;
        bool use_acoustics = true;
        // What the mixer is doing with it right now (published once per block).
        f64 position_seconds_now = 0.0;
        f64 duration_seconds = 0.0;
        f32 effective_gain = 0.0f;    ///< volume, fades, distance and occlusion together
        f32 distance = 0.0f;          ///< from the listener
        std::array<f32, 3> direction{}; ///< unit vector to the source, in the listener's frame
        f32 doppler_ratio = 1.0f;
        f32 occlusion_gain = 1.0f;    ///< broadband gain the acoustics provider reported (1 is unobstructed)
        f32 occlusion_cutoff_hz = 20000.0f;
        f32 reverb_send = 0.0f;
        std::vector<EffectInfo> effects; ///< per-voice effects
    };

    /// An output: a speaker layout (or headphones, or an object bed) the mix ends up on.
    struct OutputInfo {
        u32 id = 0;
        UString name;
        UString kind;                 ///< "speakers", "binaural" or "objects"
        UString device;               ///< the device playing it, when a device sink is attached
        LayoutInfo layout;
        u32 master_bus = 0;
        u32 ambisonic_order = 0;
        u32 max_objects = 0;
        bool objects_consumed = false;
        f32 peak = 0.0f;
        f32 rms = 0.0f;
    };

    /// The engine.
    struct EngineInfo {
        u32 sample_rate = 0;
        u32 block_frames = 0;
        f64 block_seconds = 0.0;
        u32 max_voices = 0;
        u32 max_physical_voices = 0;
        u32 mix_threads = 0;
        f32 speed_of_sound = 343.0f;
        f32 acoustics_delay_seconds = 0.0f;
        bool compute_backend = false;
        UString simd;                 ///< the instruction set the mixing kernels run on
        // Live counters.
        u32 voices = 0;
        u32 physical_voices = 0;
        u32 virtual_voices = 0;
        u32 compute_voices = 0;
        u32 dropped_commands = 0;
        f32 master_peak = 0.0f;
        f64 clock_seconds = 0.0;
        std::vector<OutputInfo> outputs;
        std::vector<BusInfo> buses;
    };

    /// Anything else that runs alongside the engine: a device sink, a microphone, an RTP sender or receiver, a recorder. The
    /// same shape for all of them (what it is, who it is, a list of named values) so a status screen needs no per-kind code.
    struct ComponentInfo {
        UString kind;                 ///< "device_sink", "capture_device", "rtp_sender", "rtp_receiver", "rtp_decoder", "network_output", "recorder"
        UString name;                 ///< the device or stream it works on
        std::vector<Property> details;
    };

    // ---- JSON: the same fields, snake_case, numbers as numbers, no trailing whitespace ---------------------------------------------

    /// `text` as a JSON string literal, quotes and escapes included.
    [[nodiscard]] std::string json_quote(std::string_view text);

    [[nodiscard]] std::string to_json(const Property &value);
    [[nodiscard]] std::string to_json(const LayoutInfo &value);
    [[nodiscard]] std::string to_json(const SourceInfo &value);
    [[nodiscard]] std::string to_json(const ParameterState &value);
    [[nodiscard]] std::string to_json(const EffectInfo &value);
    [[nodiscard]] std::string to_json(const BusInfo &value);
    [[nodiscard]] std::string to_json(const VoiceInfo &value);
    [[nodiscard]] std::string to_json(const OutputInfo &value);
    [[nodiscard]] std::string to_json(const EngineInfo &value);
    [[nodiscard]] std::string to_json(const ComponentInfo &value);

} // namespace SFT::Audio
