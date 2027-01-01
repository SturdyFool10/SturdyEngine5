#include "sturdy_rs/audio.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <filesystem>
#include <format>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

#include <glm/gtc/quaternion.hpp>

#include <Audio/AudioData.hpp>
#include <Audio/Channels.hpp>
#include <Audio/Decoder.hpp>
#include <Audio/Effects.hpp>
#include <Audio/Introspect.hpp>
#include <Audio/Spatial.hpp>

// Generated from src/audio.rs.
#include "sturdy_rs/audio_bridge.h"

namespace sturdy_rs::audio {
    namespace {

        namespace A = SFT::Audio;

        SFT::UString ustring(rust::Str s) {
            return SFT::UString::try_from_utf8(std::string_view{s.data(), s.size()}).value_or(SFT::UString{});
        }

        A::SpeakerLayout output_layout(std::uint32_t code) {
            switch (code) {
                case 1: return A::SpeakerLayout::mono();
                case 2: return A::SpeakerLayout::quad();
                case 3: return A::SpeakerLayout::surround_5_1();
                case 4: return A::SpeakerLayout::surround_7_1();
                default: return A::SpeakerLayout::stereo();
            }
        }

        // 0 is the conventional layout for the channel count (no explicit layout).
        bool stream_layout(std::uint32_t code, std::uint32_t channels, A::ChannelLayoutInfo &out) {
            switch (code) {
                case 0: return false;
                case 1: out = A::ChannelLayoutInfo::discrete(channels); return true;
                case 2: out = A::ChannelLayoutInfo::from_speakers(A::SpeakerLayout::mono()); return true;
                case 3: out = A::ChannelLayoutInfo::from_speakers(A::SpeakerLayout::stereo()); return true;
                case 4: out = A::ChannelLayoutInfo::from_speakers(A::SpeakerLayout::quad()); return true;
                case 5: out = A::ChannelLayoutInfo::from_speakers(A::SpeakerLayout::surround_5_1()); return true;
                case 6: out = A::ChannelLayoutInfo::from_speakers(A::SpeakerLayout::surround_7_1()); return true;
                default: throw std::invalid_argument("unknown stream layout code");
            }
        }

        glm::vec3 v3(const std::array<float, 3> &a) noexcept { return {a[0], a[1], a[2]}; }

        bool finite(const glm::vec3 &v) noexcept { return std::isfinite(v.x + v.y + v.z); }

    } // namespace

    namespace {
        rust::Vec<DeviceDesc> describe(const std::vector<A::AudioDeviceInfo> &devices) {
            rust::Vec<DeviceDesc> out;
            for (const A::AudioDeviceInfo &d : devices) {
                DeviceDesc desc;
                desc.name = rust::String::lossy(d.name.cpp_string_view().data(), d.name.cpp_string_view().size());
                desc.is_default = d.is_default;
                desc.max_channels = d.max_channels;
                for (const SFT::u32 rate : d.sample_rates) {
                    desc.sample_rates.push_back(rate);
                }
                out.push_back(std::move(desc));
            }
            return out;
        }
    } // namespace

    rust::Vec<DeviceDesc> playback_devices() { return describe(A::enumerate_playback_devices()); }
    rust::Vec<DeviceDesc> capture_devices() { return describe(A::enumerate_capture_devices()); }

    rust::Vec<rust::String> effect_kinds() {
        rust::Vec<rust::String> out;
        for (const A::EffectKind kind : A::all_effect_kinds()) {
            const std::string_view token = A::effect_kind_token(kind);
            out.push_back(rust::String::lossy(token.data(), token.size()));
        }
        return out;
    }

    bool bus_add_effect(const SystemBox &system, std::uint32_t bus, rust::Str kind, rust::Slice<const EffectParamDesc> params) {
        std::optional<A::EffectKind> found;
        for (const A::EffectKind candidate : A::all_effect_kinds()) {
            if (A::effect_kind_token(candidate) == std::string_view{kind.data(), kind.size()}) {
                found = candidate;
            }
        }
        if (!found) {
            return false;
        }
        A::EffectSpec spec(*found);
        for (const EffectParamDesc &p : params) {
            const std::string name{p.name.data(), p.name.size()};
            spec.set(SFT::ustr{name.c_str()}, p.value);
        }
        return system.engine->add_effect(bus, spec);
    }

    std::unique_ptr<CaptureBox> capture_start(rust::Str device, std::uint32_t sample_rate, std::uint32_t channels, float buffer_seconds) {
        A::CaptureConfig config;
        config.device_name = ustring(device);
        config.sample_rate = sample_rate;
        config.channels = channels;
        config.buffer_seconds = buffer_seconds > 0.0f ? buffer_seconds : 1.0f;
        auto started = A::CaptureDevice::start(config);
        if (!started) {
            throw std::runtime_error(std::string{started.error().cpp_string_view()});
        }
        auto box = std::make_unique<CaptureBox>();
        box->device = std::move(*started);
        box->tap = box->device->add_tap(config.buffer_seconds);
        return box;
    }

    std::uint32_t capture_channels(const CaptureBox &capture) { return capture.device->channels(); }
    std::uint32_t capture_sample_rate(const CaptureBox &capture) { return capture.device->sample_rate(); }

    rust::String capture_device_name(const CaptureBox &capture) {
        const std::string_view name = capture.device->device_name().cpp_string_view();
        return rust::String::lossy(name.data(), name.size());
    }

    std::size_t capture_read(const CaptureBox &capture, rust::Slice<float> out) {
        // One reader (the thread encoding or sending the audio); the scratch buffer is only ever touched from there.
        auto &box = const_cast<CaptureBox &>(capture);
        const std::uint32_t channels = box.device->channels();
        if (channels == 0 || !box.tap) {
            return 0;
        }
        const auto frames = static_cast<std::uint32_t>(out.size() / channels);
        if (frames == 0) {
            return 0;
        }
        if (box.scratch.channels() != channels || box.scratch.frames() < frames) {
            box.scratch.resize(channels, frames);
        }
        const std::uint32_t got = box.tap->read(box.scratch, frames);
        for (std::uint32_t i = 0; i < got; ++i) {
            for (std::uint32_t c = 0; c < channels; ++c) {
                out[static_cast<std::size_t>(i) * channels + c] = box.scratch.data(c)[i];
            }
        }
        return got;
    }

    float capture_peak(const CaptureBox &capture, std::uint32_t channel) { return capture.device->take_channel_peak(channel); }
    std::uint64_t capture_dropped_samples(const CaptureBox &capture) { return capture.device->dropped_samples(); }

    std::uint64_t play_capture(const SystemBox &system, const CaptureBox &capture, const PlayDesc &desc) {
        A::PlayParams params;
        params.source = capture.device->source();
        params.bus = desc.bus == A::no_bus ? system.engine->master_bus(A::primary_output) : desc.bus;
        params.volume = desc.volume > 0.0f ? desc.volume : 1.0f;
        params.pitch = desc.pitch > 0.0f ? desc.pitch : 1.0f;
        params.spatial = desc.spatial;
        params.position = v3(desc.position);
        return system.engine->play(std::move(params));
    }

    std::unique_ptr<SystemBox> system_new(rust::Slice<const std::uint32_t> layouts, const rust::Vec<rust::String> &devices, std::uint32_t sample_rate,
                                          std::uint32_t block_frames, bool headless) {
        if (layouts.empty()) {
            throw std::invalid_argument("an audio system needs at least one output");
        }
        A::AudioEngineConfig config;
        config.sample_rate = sample_rate != 0 ? sample_rate : 48000;
        config.block_frames = block_frames; // 0 lets the engine pick about 5 ms for the rate
        auto system = std::make_unique<SystemBox>();
        for (std::size_t i = 0; i < layouts.size(); ++i) {
            A::OutputDesc output{A::OutputDesc::Kind::Speakers, SFT::UString{std::format("output {}", i).c_str()}, output_layout(layouts[i])};
            system->output_channels.push_back(output.layout.channel_count());
            config.outputs.push_back(std::move(output));
        }
        // The same world the engine and the C ABI use: it owns the mixer, the device, the sound manager, acoustics and the physical reverbs.
        system->world = std::make_unique<SFT::Engine::AudioWorld>();
        A::DeviceSinkConfig sink_config;
        if (!headless) {
            for (std::size_t i = 0; i < layouts.size(); ++i) {
                const rust::String empty;
                const rust::String &name = i < devices.size() ? devices[i] : empty;
                sink_config.device_names.push_back(ustring(rust::Str{name.data(), name.size()}));
            }
        }
        const SFT::UString failure = system->world->enable(std::move(config), !headless, sink_config);
        if (!headless && !failure.empty()) {
            throw std::runtime_error(std::string{failure.cpp_string_view()});
        }
        system->engine = system->world->engine();
        system->sink = system->world->device();
        // What the engine settled on (rate clamped to its limits, block size chosen when 0 was asked).
        system->sample_rate = system->engine->config().sample_rate;
        system->block_frames = system->engine->config().block_frames;
        return system;
    }

    SystemInfoDesc system_info(const SystemBox &system) {
        SystemInfoDesc info;
        if (system.sink) {
            info.backend = rust::String{system.sink->backend_name()};
            info.silent = system.sink->is_silent();
            info.output_latency_seconds = system.sink->output_latency_seconds();
        }
        info.sample_rate = system.sample_rate;
        info.block_frames = system.block_frames;
        info.output_channels = system.output_channels.front();
        return info;
    }

    std::uint32_t system_output_count(const SystemBox &system) { return static_cast<std::uint32_t>(system.output_channels.size()); }

    void system_pull(const SystemBox &system, std::uint32_t output, rust::Slice<float> out, std::uint32_t frames) {
        if (system.sink || output >= system.output_channels.size() || out.size() < static_cast<std::size_t>(frames) * system.output_channels[output]) {
            return; // a device pulls by itself; a short buffer would be overrun
        }
        system.engine->pull(output, out.data(), frames);
    }

    namespace {
        rust::String text(const std::string &s) { return rust::String::lossy(s.data(), s.size()); }
    } // namespace

    rust::String system_describe(const SystemBox &system) { return text(A::to_json(system.engine->describe())); }

    rust::String output_describe(const SystemBox &system, std::uint32_t output) {
        const auto info = system.engine->describe_output(output);
        return info ? text(A::to_json(*info)) : rust::String{};
    }

    rust::String bus_describe(const SystemBox &system, std::uint32_t bus) {
        const auto info = system.engine->describe_bus(bus);
        return info ? text(A::to_json(*info)) : rust::String{};
    }

    rust::String voice_describe(const SystemBox &system, std::uint64_t voice) {
        const auto info = system.engine->describe_voice(static_cast<A::VoiceId>(voice));
        return info ? text(A::to_json(*info)) : rust::String{};
    }

    rust::Vec<std::uint64_t> voice_ids(const SystemBox &system) {
        rust::Vec<std::uint64_t> out;
        for (const A::VoiceId id : system.engine->voice_ids()) out.push_back(id);
        return out;
    }

    rust::Vec<std::uint32_t> bus_ids(const SystemBox &system) {
        rust::Vec<std::uint32_t> out;
        for (const A::BusId id : system.engine->bus_ids()) out.push_back(id);
        return out;
    }

    rust::String stream_describe(const StreamBox &stream) { return text(A::to_json(stream.source->inspect())); }

    rust::String capture_describe(const CaptureBox &capture) {
        const A::CaptureDevice &device = *capture.device;
        std::string json = "{\"device\":" + A::json_quote(device.device_name().cpp_string_view());
        json += ",\"channels\":" + std::to_string(device.channels());
        json += ",\"sample_rate\":" + std::to_string(device.sample_rate());
        json += ",\"dropped_samples\":" + std::to_string(device.dropped_samples());
        json += ",\"layout\":" + A::to_json(A::describe_layout(device.layout()));
        json += ",\"source\":" + A::to_json(device.source()->inspect()) + "}";
        return text(json);
    }

    rust::String effect_catalog() {
        std::string json = "[";
        bool first = true;
        for (const A::EffectKind kind : A::all_effect_kinds()) {
            json += (first ? "" : ",") + A::to_json(A::describe_effect_kind(kind));
            first = false;
        }
        json += ']';
        return text(json);
    }

    std::uint32_t bus_master(const SystemBox &system, std::uint32_t output) {
        return output < system.output_channels.size() ? system.engine->master_bus(output) : A::no_bus;
    }

    std::uint32_t bus_create(const SystemBox &system, std::uint32_t output, rust::Str name, std::uint32_t parent, float volume) {
        if (output >= system.output_channels.size()) {
            return A::no_bus;
        }
        return system.engine->add_bus(output, ustring(name), parent == A::no_bus ? A::no_bus : parent, volume);
    }

    void bus_set_volume(const SystemBox &system, std::uint32_t bus, float volume) { system.engine->set_bus_volume(bus, volume); }
    void bus_set_muted(const SystemBox &system, std::uint32_t bus, bool muted) { system.engine->set_bus_muted(bus, muted); }

    std::array<float, 2> bus_levels(const SystemBox &system, std::uint32_t bus) {
        const A::BusLevels levels = system.engine->bus_levels(bus);
        return {levels.peak, levels.rms};
    }

    std::unique_ptr<StreamBox> stream_new(const SystemBox &system, std::uint32_t channels, std::uint32_t sample_rate, float buffer_seconds,
                                          float prefill_seconds, float max_latency_seconds, bool adaptive, std::uint32_t layout) {
        if (channels == 0 || channels > A::max_source_channels || sample_rate < 1 || sample_rate > A::max_sample_rate) {
            throw std::invalid_argument("a stream needs 1..256 channels and a sample rate of 1..384000 Hz");
        }
        A::ChannelLayoutInfo info;
        const bool explicit_layout = stream_layout(layout, channels, info);
        if (explicit_layout && info.channels != channels) {
            throw std::invalid_argument("the layout does not have as many channels as the stream");
        }
        const auto frames = [&](float seconds) { return static_cast<SFT::u32>(std::max(seconds, 0.0f) * static_cast<float>(sample_rate)); };
        A::LiveSourceOptions options;
        options.prefill_frames = frames(prefill_seconds);
        options.max_latency_frames = frames(max_latency_seconds);
        options.adaptive = adaptive;
        const auto capacity = static_cast<SFT::usize>(std::max(buffer_seconds, 0.1f) * static_cast<float>(sample_rate));
        auto box = std::make_unique<StreamBox>();
        box->source = std::make_shared<A::LiveSource>(channels, sample_rate, system.engine->config().sample_rate, capacity, options);
        if (explicit_layout) {
            box->source->set_layout(info);
        }
        return box;
    }

    std::size_t stream_push(const StreamBox &stream, rust::Slice<const float> interleaved) {
        const std::size_t channels = stream.source->channel_count();
        return stream.source->push(interleaved.data(), interleaved.size() / channels);
    }

    std::size_t stream_push_i16(const StreamBox &stream, rust::Slice<const std::int16_t> interleaved) {
        // Converted in bounded pieces so a big push does not allocate to match.
        const std::size_t channels = stream.source->channel_count();
        const std::size_t total = interleaved.size() / channels;
        std::array<float, 4096> block{};
        if (channels > block.size()) {
            return 0;
        }
        const std::size_t per_block = block.size() / channels;
        std::size_t done = 0;
        while (done < total) {
            const std::size_t n = std::min(per_block, total - done);
            for (std::size_t i = 0; i < n * channels; ++i) {
                block[i] = static_cast<float>(interleaved[done * channels + i]) * (1.0f / 32768.0f);
            }
            const std::size_t accepted = stream.source->push(block.data(), n);
            done += accepted;
            if (accepted < n) {
                break;
            }
        }
        return done;
    }

    void stream_close(const StreamBox &stream) { stream.source->close(); }

    StreamStatsDesc stream_stats(const StreamBox &stream) {
        StreamStatsDesc stats;
        stats.buffered_seconds = stream.source->buffered_seconds();
        stats.underruns = stream.source->underruns();
        stats.dropped_frames = stream.source->dropped_frames();
        stats.overflowed_frames = stream.source->overflowed_frames();
        stats.rate_adjustment = stream.source->rate_adjustment();
        return stats;
    }

    std::uint32_t stream_channels(const StreamBox &stream) { return stream.source->channel_count(); }

    std::uint64_t play_stream(const SystemBox &system, const StreamBox &stream, const PlayDesc &desc) {
        A::PlayParams params;
        params.source = stream.source;
        params.bus = desc.bus == A::no_bus ? system.engine->master_bus(A::primary_output) : desc.bus;
        params.volume = desc.volume > 0.0f ? desc.volume : 1.0f;
        params.pitch = desc.pitch > 0.0f ? desc.pitch : 1.0f;
        params.spatial = desc.spatial;
        params.position = v3(desc.position);
        return system.engine->play(std::move(params));
    }

    void voice_stop(const SystemBox &system, std::uint64_t voice, float fade_seconds) {
        system.engine->stop(static_cast<A::VoiceId>(voice), std::max(fade_seconds, 0.0f));
    }
    void voice_set_volume(const SystemBox &system, std::uint64_t voice, float volume) {
        system.engine->set_volume(static_cast<A::VoiceId>(voice), std::max(volume, 0.0f));
    }
    void voice_set_pitch(const SystemBox &system, std::uint64_t voice, float pitch) {
        system.engine->set_pitch(static_cast<A::VoiceId>(voice), pitch > 0.0f ? pitch : 1.0f);
    }
    void voice_set_position(const SystemBox &system, std::uint64_t voice, std::array<float, 3> position, std::array<float, 3> velocity) {
        const glm::vec3 p = v3(position), v = v3(velocity);
        if (finite(p) && finite(v)) {
            system.engine->set_position(static_cast<A::VoiceId>(voice), p, v);
        }
    }
    void voice_set_paused(const SystemBox &system, std::uint64_t voice, bool paused) { system.engine->set_paused(static_cast<A::VoiceId>(voice), paused); }

    void voice_seek(const SystemBox &system, std::uint64_t voice, double seconds) {
        if (std::isfinite(seconds) && seconds >= 0.0) {
            system.engine->seek(static_cast<A::VoiceId>(voice), seconds);
        }
    }
    void voice_fade_volume(const SystemBox &system, std::uint64_t voice, float target, float seconds) {
        if (std::isfinite(target) && std::isfinite(seconds)) {
            system.engine->fade_volume(static_cast<A::VoiceId>(voice), std::max(target, 0.0f), std::max(seconds, 0.0f));
        }
    }
    void voice_fade_pitch(const SystemBox &system, std::uint64_t voice, float target, float seconds) {
        if (std::isfinite(target) && std::isfinite(seconds) && target > 0.0f) {
            system.engine->fade_pitch(static_cast<A::VoiceId>(voice), target, std::max(seconds, 0.0f));
        }
    }
    bool voice_set_loop(const SystemBox &system, std::uint64_t voice, double start_seconds, double end_seconds, std::int32_t count) {
        if (!std::isfinite(start_seconds) || !std::isfinite(end_seconds) || start_seconds < 0.0 || end_seconds <= start_seconds) {
            return false;
        }
        system.engine->set_loop(static_cast<A::VoiceId>(voice), A::LoopSpec{start_seconds, end_seconds, count});
        return true;
    }
    void voice_clear_loop(const SystemBox &system, std::uint64_t voice) { system.engine->set_loop(static_cast<A::VoiceId>(voice), std::nullopt); }

    std::uint32_t voice_add_marker(const SystemBox &system, std::uint64_t voice, const MarkerDesc &marker) {
        if (!std::isfinite(marker.seconds) || !std::isfinite(marker.jump_seconds) || marker.seconds < 0.0 || marker.jump_seconds < 0.0 || marker.action > 4) {
            return 0;
        }
        // The engine takes marker ids from the caller; they only have to differ within one voice, so one counter for the process will do.
        static std::atomic<std::uint32_t> next_id{1};
        A::MarkerSpec spec;
        spec.id = next_id.fetch_add(1, std::memory_order_relaxed);
        if (spec.id == 0) {
            spec.id = next_id.fetch_add(1, std::memory_order_relaxed);
        }
        spec.seconds = marker.seconds;
        spec.action = static_cast<A::MarkerAction>(marker.action);
        spec.jump_seconds = marker.jump_seconds;
        spec.seamless = marker.seamless;
        spec.max_triggers = marker.max_triggers;
        spec.fire_event = marker.fire_event;
        system.engine->add_marker(static_cast<A::VoiceId>(voice), spec);
        return spec.id;
    }
    void voice_remove_marker(const SystemBox &system, std::uint64_t voice, std::uint32_t marker_id) { system.engine->remove_marker(static_cast<A::VoiceId>(voice), marker_id); }
    void voice_clear_markers(const SystemBox &system, std::uint64_t voice) { system.engine->clear_markers(static_cast<A::VoiceId>(voice)); }
    void voice_reset_marker(const SystemBox &system, std::uint64_t voice, std::uint32_t marker_id, std::int32_t triggers) {
        system.engine->reset_marker(static_cast<A::VoiceId>(voice), marker_id, triggers);
    }
    void voice_set_effect_parameter(const SystemBox &system, std::uint64_t voice, std::uint32_t effect_index, std::uint32_t parameter, float value) {
        if (std::isfinite(value)) {
            system.engine->set_voice_effect_parameter(static_cast<A::VoiceId>(voice), effect_index, parameter, value);
        }
    }

    void record_voice_events(const SystemBox &system, bool enabled) { system.world->sounds()->record_events(enabled); }
    rust::Vec<VoiceEventDesc> take_voice_events(const SystemBox &system, std::size_t max_count) {
        std::vector<A::VoiceEvent> events;
        system.world->sounds()->take_events(events, max_count);
        rust::Vec<VoiceEventDesc> out;
        for (const A::VoiceEvent &event : events) {
            out.push_back(VoiceEventDesc{event.voice, static_cast<std::uint8_t>(event.kind), event.marker_id, event.position_seconds});
        }
        return out;
    }

    bool set_output_volume(const SystemBox &system, std::uint32_t output, float volume) {
        if (output >= system.engine->output_count() || !std::isfinite(volume) || volume < 0.0f) {
            return false;
        }
        system.engine->set_output_volume(output, volume);
        return true;
    }
    void add_ducking(const SystemBox &system, std::uint32_t target_bus, std::uint32_t trigger_bus, float reduction_db, float threshold_db, float attack_seconds,
                     float release_seconds) {
        if (std::isfinite(reduction_db) && std::isfinite(threshold_db) && std::isfinite(attack_seconds) && std::isfinite(release_seconds) && attack_seconds >= 0.0f &&
            release_seconds >= 0.0f) {
            system.engine->add_ducking(target_bus, trigger_bus, reduction_db, threshold_db, attack_seconds, release_seconds);
        }
    }
    std::uint32_t bus_create_reverb(const SystemBox &system, std::uint32_t output, rust::Str name, float rt60, float size, float damping, float volume) {
        if (output >= system.engine->output_count() || !std::isfinite(rt60) || !std::isfinite(size) || !std::isfinite(damping) || !std::isfinite(volume) || !(rt60 > 0.0f)) {
            return A::no_bus;
        }
        return system.engine->add_reverb_bus(output, ustring(name), rt60, size, damping, volume);
    }
    void bus_set_effect_parameter(const SystemBox &system, std::uint32_t bus, std::uint32_t effect_index, rust::Str parameter, float value) {
        if (std::isfinite(value)) {
            const std::string name{parameter.data(), parameter.size()};
            system.engine->set_effect_parameter(bus, effect_index, SFT::ustr{name.c_str()}, value);
        }
    }
    double clock_seconds(const SystemBox &system) { return system.engine->clock_seconds(); }
    rust::Vec<float> output_tap(const SystemBox &system, std::uint32_t output, std::uint32_t count) {
        rust::Vec<float> out;
        if (output >= system.engine->output_count()) {
            return out;
        }
        std::vector<float> samples(std::min<std::uint32_t>(count, 8192u));
        system.engine->copy_output_tap(output, samples.data(), static_cast<std::uint32_t>(samples.size()));
        for (const float sample : samples) {
            out.push_back(sample);
        }
        return out;
    }

    void set_listener(const SystemBox &system, std::array<float, 3> position, std::array<float, 4> rotation, std::array<float, 3> velocity) {
        A::ListenerState state;
        state.position = v3(position);
        state.velocity = v3(velocity);
        const glm::quat q{rotation[3], rotation[0], rotation[1], rotation[2]};
        const float length = glm::length(q);
        state.rotation = std::isfinite(length) && length > 1e-6f ? q / length : glm::quat{1.0f, 0.0f, 0.0f, 0.0f};
        if (finite(state.position) && finite(state.velocity)) {
            system.engine->set_listener(state);
        }
    }

    void system_update(const SystemBox &system, float delta_seconds, std::array<float, 3> position, std::array<float, 4> rotation) {
        A::ListenerState state;
        state.position = v3(position);
        const glm::quat q{rotation[3], rotation[0], rotation[1], rotation[2]};
        const float length = glm::length(q);
        state.rotation = std::isfinite(length) && length > 1e-6f ? q / length : glm::quat{1.0f, 0.0f, 0.0f, 0.0f};
        if (!finite(state.position) || !(delta_seconds >= 0.0f) || !std::isfinite(delta_seconds)) {
            return;
        }
        system.world->advance(delta_seconds, state);
    }

    // ---- nodes, graphs, game parameters ----------------------------------------------------------------------------------------

    namespace {

        /// What the engine's callbacks reach: the Rust object. Created with the node, destroyed by the node's destroy callback.
        struct RustEffectHolder {
            rust::Box<EffectNodeBox> node;
        };
        struct RustSourceHolder {
            rust::Box<SourceNodeBox> node;
        };

        RustEffectHolder &effect_of(void *user) { return *static_cast<RustEffectHolder *>(user); }

        void effect_prepare_trampoline(void *user, float sample_rate, std::uint32_t channels, std::uint32_t max_frames) {
            effect_node_prepare(*effect_of(user).node, sample_rate, channels, max_frames);
        }
        // Planar blocks are contiguous (channel c starts at c * frames), so the first plane's address describes all of them.
        void effect_process_trampoline(void *user, float *const *planes, std::uint32_t channels, std::uint32_t frames) {
            effect_node_process(*effect_of(user).node, planes[0], channels, frames);
        }
        void effect_keyed_trampoline(void *user, float *const *planes, std::uint32_t channels, std::uint32_t frames, const float *const *key, std::uint32_t key_channels) {
            effect_node_process_keyed(*effect_of(user).node, planes[0], channels, frames, key[0], key_channels);
        }
        void effect_reset_trampoline(void *user) { effect_node_reset(*effect_of(user).node); }
        void effect_parameter_trampoline(void *user, std::uint32_t index, float value) { effect_node_set_parameter(*effect_of(user).node, index, value); }
        std::uint32_t effect_latency_trampoline(void *user) { return effect_node_latency(*effect_of(user).node); }
        std::uint32_t effect_tail_trampoline(void *user) { return effect_node_tail(*effect_of(user).node); }
        void effect_destroy_trampoline(void *user) { delete static_cast<RustEffectHolder *>(user); }

        std::uint32_t source_read_trampoline(void *user, float *const *planes, std::uint32_t channels, std::uint32_t frames) {
            return source_node_read(*static_cast<RustSourceHolder *>(user)->node, planes[0], channels, frames);
        }
        std::uint8_t source_finished_trampoline(void *user) { return source_node_finished(*static_cast<RustSourceHolder *>(user)->node) ? 1 : 0; }
        void source_destroy_trampoline(void *user) { delete static_cast<RustSourceHolder *>(user); }

        A::ParameterCurve curve_of(const CurveDesc &curve) {
            if (curve.points.size() < 2) {
                return A::ParameterCurve{};
            }
            std::vector<A::ParameterCurve::Point> points;
            for (std::size_t i = 0; i + 1 < curve.points.size(); i += 2) {
                points.push_back({curve.points[i], curve.points[i + 1]});
            }
            A::ParameterCurve::Interpolation shape = A::ParameterCurve::Interpolation::Linear;
            switch (curve.shape) {
                case 1: shape = A::ParameterCurve::Interpolation::Smooth; break;
                case 2: shape = A::ParameterCurve::Interpolation::Step; break;
                case 3: shape = A::ParameterCurve::Interpolation::Logarithmic; break;
                default: break;
            }
            return A::ParameterCurve::through(std::move(points), shape);
        }

        SFT::UString name_of(rust::Str s) { return ustring(s); }

    } // namespace

    std::unique_ptr<EffectObj> effect_new_catalog(rust::Str kind, rust::Slice<const EffectParamDesc> params) {
        std::optional<A::EffectKind> found;
        for (const A::EffectKind candidate : A::all_effect_kinds()) {
            if (A::effect_kind_token(candidate) == std::string_view{kind.data(), kind.size()}) {
                found = candidate;
            }
        }
        if (!found) {
            throw std::invalid_argument("unknown effect kind");
        }
        A::EffectSpec spec(*found);
        for (const EffectParamDesc &p : params) {
            const std::string name{p.name.data(), p.name.size()};
            spec.set(SFT::ustr{name.c_str()}, p.value);
        }
        auto made = A::make_effect(spec);
        if (!made) {
            throw std::invalid_argument(std::string{made.error().cpp_string_view()});
        }
        auto object = std::make_unique<EffectObj>();
        object->effect = std::move(*made);
        return object;
    }

    std::unique_ptr<EffectObj> effect_new_custom(rust::Str name, rust::Slice<const ParameterDefDesc> parameters, rust::Box<EffectNodeBox> node, bool sidechain) {
        A::ForeignEffectCallbacks table;
        table.user = new RustEffectHolder{std::move(node)};
        table.prepare = effect_prepare_trampoline;
        table.process = effect_process_trampoline;
        table.process_keyed = sidechain ? effect_keyed_trampoline : nullptr;
        table.accepts_sidechain = sidechain;
        table.reset = effect_reset_trampoline;
        table.set_parameter = effect_parameter_trampoline;
        table.latency_frames = effect_latency_trampoline;
        table.tail_frames = effect_tail_trampoline;
        table.destroy = effect_destroy_trampoline;
        std::vector<A::ForeignParameter> described;
        for (const ParameterDefDesc &p : parameters) {
            A::ForeignParameter out;
            out.name = SFT::UString{std::string{p.name.data(), p.name.size()}.c_str()};
            out.unit = SFT::UString{std::string{p.unit.data(), p.unit.size()}.c_str()};
            out.minimum = p.minimum;
            out.maximum = p.maximum;
            out.default_value = p.default_value;
            out.logarithmic = p.logarithmic;
            described.push_back(std::move(out));
        }
        auto object = std::make_unique<EffectObj>();
        object->effect = std::make_unique<A::ForeignEffect>(name_of(name), table, std::move(described)); // takes `table.user` (destroyed with the effect)
        return object;
    }

    bool bus_add_effect_object(const SystemBox &system, std::uint32_t bus, std::unique_ptr<EffectObj> effect) {
        if (!effect || !effect->effect) {
            return false;
        }
        if (!system.engine->describe_bus(bus)) {
            return false;
        }
        system.engine->add_effect(bus, std::move(effect->effect));
        return true;
    }

    bool voice_add_effect_object(const SystemBox &system, std::uint64_t voice, std::unique_ptr<EffectObj> effect) {
        if (!effect || !effect->effect) {
            return false;
        }
        return system.engine->add_voice_effect(static_cast<A::VoiceId>(voice), std::move(effect->effect));
    }

    std::unique_ptr<SourceObj> source_new_custom(std::uint32_t channels, std::uint32_t sample_rate, bool live, rust::Box<SourceNodeBox> node) {
        if (channels == 0 || channels > A::max_source_channels || sample_rate == 0 || sample_rate > A::max_sample_rate) {
            throw std::invalid_argument("a source needs 1..256 channels and a sample rate of 1..384000 Hz");
        }
        A::ForeignSourceCallbacks table;
        table.user = new RustSourceHolder{std::move(node)};
        table.channels = channels;
        table.sample_rate = sample_rate;
        table.read = source_read_trampoline;
        table.live = live;
        table.finished = source_finished_trampoline;
        table.destroy = source_destroy_trampoline;
        auto object = std::make_unique<SourceObj>();
        object->source = std::make_shared<A::ForeignSource>(table);
        return object;
    }

    std::uint64_t source_play(const SystemBox &system, const SourceObj &source, const PlayDesc &desc) {
        A::PlayParams params;
        params.source = source.source;
        params.bus = desc.bus == A::no_bus ? system.engine->master_bus(A::primary_output) : desc.bus;
        params.volume = desc.volume > 0.0f ? desc.volume : 1.0f;
        params.pitch = desc.pitch > 0.0f ? desc.pitch : 1.0f;
        params.spatial = desc.spatial;
        params.position = v3(desc.position);
        return system.engine->play(std::move(params));
    }

    std::unique_ptr<SourceObj> source_new_patch(const SystemBox &system, rust::Str json) {
        const SFT::UString text = ustring(json);
        auto patch = A::load_patch_json(SFT::ustr{text});
        if (!patch) {
            throw std::invalid_argument(std::string{patch.error().cpp_string_view()});
        }
        auto object = std::make_unique<SourceObj>();
        object->source = std::make_shared<A::PatchSource>(*patch, system.sample_rate);
        return object;
    }

    std::unique_ptr<SourceObj> source_new_patch_resolved(const SystemBox &system, rust::Str json, const ResolverObj &resolver) {
        const SFT::UString text = ustring(json);
        auto patch = A::load_patch_json(SFT::ustr{text}, [&resolver](const SFT::UString &name) -> std::shared_ptr<const A::SampleBuffer> {
            const auto it = resolver.sounds.find(std::string{name.cpp_string_view()});
            return it != resolver.sounds.end() ? it->second : nullptr;
        });
        if (!patch) {
            throw std::invalid_argument(std::string{patch.error().cpp_string_view()});
        }
        auto object = std::make_unique<SourceObj>();
        object->source = std::make_shared<A::PatchSource>(*patch, system.sample_rate);
        return object;
    }

    std::unique_ptr<SoundObj> sound_load(rust::Str path) {
        auto loaded = A::load_sound_file(std::filesystem::path{std::string{path.data(), path.size()}});
        if (!loaded) {
            throw std::runtime_error(std::string{loaded.error().cpp_string_view()});
        }
        auto object = std::make_unique<SoundObj>();
        object->buffer = std::move(*loaded);
        return object;
    }

    std::unique_ptr<SoundObj> sound_from_pcm(std::uint32_t channels, std::uint32_t sample_rate, rust::Slice<const float> interleaved) {
        if (channels == 0 || channels > A::max_source_channels || sample_rate == 0 || sample_rate > A::max_sample_rate || interleaved.size() % channels != 0) {
            throw std::invalid_argument("a sound needs 1..256 channels, a sample rate of 1..384000 Hz and a whole number of frames");
        }
        auto buffer = std::make_shared<A::SampleBuffer>();
        buffer->channels = channels;
        buffer->sample_rate = sample_rate;
        buffer->samples = std::make_shared<const std::vector<float>>(interleaved.begin(), interleaved.end());
        auto object = std::make_unique<SoundObj>();
        object->buffer = std::move(buffer);
        return object;
    }

    std::uint32_t sound_channels(const SoundObj &sound) { return sound.buffer->channels; }
    std::uint32_t sound_sample_rate(const SoundObj &sound) { return sound.buffer->sample_rate; }
    std::uint64_t sound_frames(const SoundObj &sound) { return sound.buffer->frames(); }

    std::uint64_t sound_play(const SystemBox &system, const SoundObj &sound, const PlayDesc &desc, bool looping) {
        A::PlayParams params;
        params.source = std::make_shared<A::BufferSource>(sound.buffer, system.sample_rate, looping);
        params.bus = desc.bus == A::no_bus ? system.engine->master_bus(A::primary_output) : desc.bus;
        params.volume = desc.volume > 0.0f ? desc.volume : 1.0f;
        params.pitch = desc.pitch > 0.0f ? desc.pitch : 1.0f;
        params.spatial = desc.spatial;
        params.position = v3(desc.position);
        return system.engine->play(std::move(params));
    }

    std::unique_ptr<ResolverObj> resolver_new() { return std::make_unique<ResolverObj>(); }

    void resolver_add(const ResolverObj &resolver, rust::Str name, const SoundObj &sound) {
        // The map is filled while building a patch, on one thread; the object is otherwise read-only.
        const_cast<ResolverObj &>(resolver).sounds[std::string{name.data(), name.size()}] = sound.buffer;
    }

    bool source_set_parameter(const SourceObj &source, rust::Str name, float value) {
        const std::string text{name.data(), name.size()};
        if (auto *patch = dynamic_cast<A::PatchSource *>(source.source.get())) {
            return patch->set_param(SFT::ustr{text.c_str()}, value);
        }
        if (auto *graph = dynamic_cast<A::GraphSource *>(source.source.get())) {
            return graph->set_parameter(SFT::ustr{text.c_str()}, value);
        }
        return false;
    }

    rust::String source_describe(const SourceObj &source) { return text(A::to_json(source.source->inspect())); }

    std::unique_ptr<GraphObj> graph_new() {
        auto object = std::make_unique<GraphObj>();
        object->graph = std::make_shared<A::DspGraph>();
        return object;
    }

    std::uint32_t graph_add_input(const GraphObj &graph, std::uint32_t channels, rust::Str name) { return graph.graph->add_input(channels, name_of(name)); }
    std::uint32_t graph_add_output(const GraphObj &graph, std::uint32_t channels, rust::Str name) { return graph.graph->add_output(channels, name_of(name)); }
    std::uint32_t graph_add_effect(const GraphObj &graph, std::unique_ptr<EffectObj> effect, std::uint32_t channels, rust::Str name) {
        return effect && effect->effect ? graph.graph->add_effect(std::move(effect->effect), channels, name_of(name)) : A::no_node;
    }
    std::uint32_t graph_add_source(const GraphObj &graph, const SourceObj &source, rust::Str name) { return graph.graph->add_source(source.source, name_of(name)); }
    std::uint32_t graph_add_stream(const GraphObj &graph, const StreamBox &stream, rust::Str name) { return graph.graph->add_source(stream.source, name_of(name)); }
    std::uint32_t graph_add_mixer(const GraphObj &graph, std::uint32_t channels, rust::Str name) { return graph.graph->add_mixer(channels, name_of(name)); }
    std::uint32_t graph_add_matrix(const GraphObj &graph, std::uint32_t inputs, std::uint32_t outputs, rust::Slice<const float> gains, rust::Str name) {
        return graph.graph->add_matrix(inputs, outputs, std::span<const float>(gains.data(), gains.size()), name_of(name));
    }
    std::uint32_t graph_add_delay(const GraphObj &graph, std::uint32_t channels, float max_seconds, float seconds, float feedback, float mix, rust::Str name) {
        return graph.graph->add_delay(channels, max_seconds, seconds, feedback, mix, name_of(name));
    }
    std::uint32_t graph_add_feedback(const GraphObj &graph, std::uint32_t channels, rust::Str name) { return graph.graph->add_feedback(channels, name_of(name)); }
    std::uint32_t graph_add_ducker(const GraphObj &graph, std::uint32_t channels, float threshold_db, float depth_db, float attack_ms, float release_ms, rust::Str name) {
        return graph.graph->add_ducker(channels, threshold_db, depth_db, attack_ms, release_ms, name_of(name));
    }
    bool graph_connect(const GraphObj &graph, std::uint32_t from, std::uint32_t to, std::uint32_t port, float gain) { return graph.graph->connect(from, to, port, gain); }
    bool graph_disconnect(const GraphObj &graph, std::uint32_t from, std::uint32_t to, std::uint32_t port) { return graph.graph->disconnect(from, to, port); }

    void graph_compile(const GraphObj &graph) {
        std::string error;
        if (!graph.graph->compile(&error)) {
            throw std::runtime_error(error);
        }
    }

    bool graph_set_parameter(const GraphObj &graph, rust::Str name, float value) {
        const std::string text{name.data(), name.size()};
        return graph.graph->set_parameter(SFT::ustr{text.c_str()}, value);
    }

    rust::Vec<rust::String> graph_parameter_names(const GraphObj &graph) {
        rust::Vec<rust::String> out;
        for (const A::ParameterInfo &info : graph.graph->parameters()) {
            const std::string_view view = info.name.cpp_string_view();
            out.push_back(rust::String::lossy(view.data(), view.size()));
        }
        return out;
    }

    rust::String graph_describe(const GraphObj &graph) {
        const std::string json = A::to_json(graph.graph->describe());
        return rust::String::lossy(json.data(), json.size());
    }

    std::unique_ptr<EffectObj> graph_as_effect(const GraphObj &graph, rust::Str name) {
        if (!graph.graph->compiled()) {
            throw std::runtime_error("compile the graph first");
        }
        auto object = std::make_unique<EffectObj>();
        object->effect = std::make_unique<A::GraphEffect>(graph.graph, name.size() > 0 ? name_of(name) : SFT::UString{"Graph"});
        return object;
    }

    std::unique_ptr<SourceObj> graph_as_source(const SystemBox &system, const GraphObj &graph) {
        if (!graph.graph->compiled() || graph.graph->output_count() == 0) {
            throw std::runtime_error("compile the graph first, and give it an output");
        }
        auto object = std::make_unique<SourceObj>();
        object->source = std::make_shared<A::GraphSource>(graph.graph, system.sample_rate, system.block_frames);
        return object;
    }

    std::unique_ptr<ParametersObj> parameters_new(const SystemBox &system) {
        auto object = std::make_unique<ParametersObj>();
        object->parameters = std::make_unique<A::GameParameters>(system.engine);
        return object;
    }

    std::uint32_t parameters_define(const ParametersObj &parameters, rust::Str name, float minimum, float maximum, float default_value) {
        return parameters.parameters->define(name_of(name), minimum, maximum, default_value);
    }
    bool parameters_set(const ParametersObj &parameters, std::uint32_t id, float value) { return parameters.parameters->set(id, value); }
    bool parameters_set_named(const ParametersObj &parameters, rust::Str name, float value) {
        const std::string text{name.data(), name.size()};
        return parameters.parameters->set(SFT::ustr{text.c_str()}, value);
    }
    float parameters_get(const ParametersObj &parameters, std::uint32_t id) { return parameters.parameters->get(id); }

    std::uint32_t parameters_bind_bus_volume(const ParametersObj &parameters, std::uint32_t id, std::uint32_t bus, const CurveDesc &curve, float smoothing_seconds) {
        return parameters.parameters->bind_bus_volume(id, bus, curve_of(curve), smoothing_seconds);
    }
    std::uint32_t parameters_bind_bus_effect(const ParametersObj &parameters, std::uint32_t id, std::uint32_t bus, std::uint32_t effect_index, rust::Str effect_parameter,
                                             const CurveDesc &curve, float smoothing_seconds) {
        return parameters.parameters->bind_bus_effect(id, bus, effect_index, name_of(effect_parameter), curve_of(curve), smoothing_seconds);
    }
    std::uint32_t parameters_bind_voice_volume(const ParametersObj &parameters, std::uint32_t id, std::uint64_t voice, const CurveDesc &curve, float smoothing_seconds) {
        return parameters.parameters->bind_voice_volume(id, static_cast<A::VoiceId>(voice), curve_of(curve), smoothing_seconds);
    }
    std::uint32_t parameters_bind_voice_pitch(const ParametersObj &parameters, std::uint32_t id, std::uint64_t voice, const CurveDesc &curve, float smoothing_seconds) {
        return parameters.parameters->bind_voice_pitch(id, static_cast<A::VoiceId>(voice), curve_of(curve), smoothing_seconds);
    }
    std::uint32_t parameters_bind_graph(const ParametersObj &parameters, std::uint32_t id, const GraphObj &graph, rust::Str graph_parameter, const CurveDesc &curve,
                                        float smoothing_seconds) {
        return parameters.parameters->bind_graph(id, graph.graph, name_of(graph_parameter), curve_of(curve), smoothing_seconds);
    }
    std::uint32_t parameters_bind_callback(const ParametersObj &parameters, std::uint32_t id, rust::Box<ParameterCallbackBox> callback, const CurveDesc &curve,
                                           float smoothing_seconds) {
        auto shared = std::make_shared<rust::Box<ParameterCallbackBox>>(std::move(callback));
        return parameters.parameters->bind_callback(id, [shared](float v) { parameter_callback_call(**shared, v); }, curve_of(curve), smoothing_seconds, "callback");
    }
    bool parameters_unbind(const ParametersObj &parameters, std::uint32_t binding) { return parameters.parameters->unbind(binding); }
    void parameters_update(const ParametersObj &parameters, float dt) { parameters.parameters->update(dt); }

    rust::String parameters_describe(const ParametersObj &parameters) {
        std::string json = "[";
        bool first = true;
        for (const A::GameParameterInfo &info : parameters.parameters->describe()) {
            json += (first ? "" : ",") + A::to_json(info);
            first = false;
        }
        json += ']';
        return rust::String::lossy(json.data(), json.size());
    }

} // namespace sturdy_rs::audio
