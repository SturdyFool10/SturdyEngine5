/// C ABI for audio: engine setup, sounds and voices, entity-attached sources, user-fed streams, microphones, custom sinks
/// and effects. Everything forwards to the Audio package and `Engine/EcsAudio.hpp`; this file checks handles and arguments
/// and translates types.

#include <Foundation/Foundation.hpp>

#include <glm/geometric.hpp>
#include <glm/gtc/quaternion.hpp>
#include <glm/mat4x4.hpp>
#include <glm/vec3.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <optional>
#include <mutex>

#include <Audio/AcousticReverb.hpp>
#include <Audio/AcousticVoxels.hpp>
#include <Audio/Acoustics.hpp>
#include <Audio/AudioData.hpp>
#include <Audio/DeviceSink.hpp>
#include <Audio/Effects.hpp>
#include <Audio/Hrtf.hpp>
#include <Audio/Foreign.hpp>
#include <Audio/GameParameters.hpp>
#include <Audio/Graph.hpp>
#include <Audio/Sink.hpp>
#include <Audio/Sound.hpp>
#include <Audio/Spectral.hpp>
#include <Audio/Stream.hpp>
#include <Engine/Engine.hpp>
#include <Engine/EcsAudio.hpp>

#include <FFI/AbiSupport.hpp>
#include <FFI/AudioInternal.hpp>

namespace {

    using SFT::Ffi::HandleKind;
    using SFT::Ffi::copy_string_out;
    using SFT::Ffi::guarded;
    using SFT::Ffi::mint_handle;
    using SFT::Ffi::resolve_engine;
    using SFT::Ffi::resolve_handle;
    using SFT::Ffi::revoke_handle;
    using SFT::Ffi::set_error;
    using SFT::u64;

    /// Owns the objects behind one kind of owned handle. Tokens are never reused, so a released handle can only ever
    /// resolve to "expired".
    template <class T, HandleKind Kind>
    class Owned {
      public:
        [[nodiscard]] u64 add(std::unique_ptr<T> object) {
            const std::lock_guard lock{mutex_};
            const u64 token = mint_handle(Kind, object.get());
            items_.emplace(token, std::move(object));
            return token;
        }
        [[nodiscard]] SturdyResult get(u64 token, T **out) const noexcept {
            void *pointer = nullptr;
            const SturdyResult result = resolve_handle(token, Kind, &pointer);
            if (result == STURDY_OK) {
                *out = static_cast<T *>(pointer);
            }
            return result;
        }
        [[nodiscard]] SturdyResult release(u64 token) {
            T *object = nullptr;
            if (const SturdyResult result = get(token, &object); result != STURDY_OK) {
                return result;
            }
            revoke_handle(token);
            std::unique_ptr<T> doomed;
            {
                const std::lock_guard lock{mutex_};
                if (const auto it = items_.find(token); it != items_.end()) {
                    doomed = std::move(it->second);
                    items_.erase(it);
                }
            }
            return STURDY_OK; // `doomed` dies here, outside the lock: stopping a sink joins its thread
        }

      private:
        mutable std::mutex mutex_;
        std::map<u64, std::unique_ptr<T>> items_;
    };

    struct SoundBox { std::shared_ptr<const SFT::Audio::SampleBuffer> buffer; };
    struct VoiceBox { SFT::Audio::SoundHandle handle; };
    struct StreamBox { std::shared_ptr<SFT::Audio::LiveSource> source; };
    struct SinkBox {
        std::shared_ptr<SFT::Audio::CallbackSink> sink;
        std::unique_ptr<SFT::Audio::SinkPump> pump;
    };
    struct CaptureBox {
        std::unique_ptr<SFT::Audio::CaptureDevice> device;
        // Made by the first `sturdy_audio_capture_read`: a private copy of the stream, and the buffer it is read into.
        std::shared_ptr<SFT::Audio::LiveSource> tap;
        SFT::Audio::AudioBuffer scratch;
    };

    struct EffectBox { std::unique_ptr<SFT::Audio::AudioEffect> effect; };
    struct SourceBox { std::shared_ptr<SFT::Audio::DataSource> source; };
    struct GraphBox { std::shared_ptr<SFT::Audio::DspGraph> graph; };
    struct ParametersBox { std::unique_ptr<SFT::Audio::GameParameters> parameters; };

    Owned<EffectBox, HandleKind::AudioEffect> g_effects;
    Owned<SourceBox, HandleKind::AudioSource> g_audio_sources;
    Owned<GraphBox, HandleKind::AudioGraph> g_graphs;
    Owned<ParametersBox, HandleKind::AudioParameters> g_parameters;

    struct MaterialsBox { std::shared_ptr<SFT::Audio::AcousticMaterialTable> table; };
    struct VoxelGridBox {
        VoxelGridBox(float size, const glm::vec3 &origin) : grid(size, origin) {}
        SFT::Audio::AcousticVoxelGrid grid;
    };
    struct VoxelSceneBox { std::shared_ptr<SFT::Audio::VoxelBvh> bvh; };
    struct RoomBox { SFT::Audio::RoomImpulseResponse response; };
    struct ReverbBox { std::shared_ptr<SFT::Audio::PhysicalReverb> reverb; };
    struct SpectrumBox {
        explicit SpectrumBox(const SFT::Audio::StreamingSpectrumSettings &settings) : spectrum(settings) {}
        SFT::Audio::StreamingSpectrum spectrum;
    };

    Owned<MaterialsBox, HandleKind::AudioMaterials> g_materials;
    Owned<VoxelGridBox, HandleKind::AudioVoxelGrid> g_voxel_grids;
    Owned<VoxelSceneBox, HandleKind::AudioVoxelScene> g_voxel_scenes;
    Owned<RoomBox, HandleKind::AudioRoomResponse> g_rooms;
    Owned<ReverbBox, HandleKind::AudioPhysicalReverb> g_reverbs;
    Owned<SpectrumBox, HandleKind::AudioSpectrum> g_spectra;

    Owned<SoundBox, HandleKind::AudioSound> g_sounds;
    Owned<VoiceBox, HandleKind::AudioVoice> g_voices;
    Owned<StreamBox, HandleKind::AudioStream> g_streams;
    Owned<SinkBox, HandleKind::AudioSink> g_sinks;
    Owned<CaptureBox, HandleKind::AudioCapture> g_captures;

    /// A standalone audio system: an audio world with no engine behind it.
    struct AudioSystemBox { SFT::Engine::AudioWorld world; };
    Owned<AudioSystemBox, HandleKind::AudioSystem> g_systems;

    /// The audio world behind an engine handle or a standalone system handle, which must be enabled.
    [[nodiscard]] SturdyResult resolve_audio(SturdyEngine engine, SFT::Engine::AudioWorld **out) noexcept {
        {
            AudioSystemBox *system = nullptr;
            if (g_systems.get(engine.token, &system) == STURDY_OK) {
                if (!system->world.enabled()) {
                    return set_error(STURDY_ERROR_NOT_AVAILABLE, "the audio system is not enabled");
                }
                *out = &system->world;
                return STURDY_OK;
            }
        }
        SFT::Engine::Engine *resolved = nullptr;
        if (const SturdyResult result = resolve_engine(engine, &resolved); result != STURDY_OK) {
            return result;
        }
        SFT::Engine::AudioWorld &world = resolved->audio();
        if (!world.enabled()) {
            return set_error(STURDY_ERROR_NOT_AVAILABLE, "audio is not enabled (call sturdy_audio_enable first)");
        }
        *out = &world;
        return STURDY_OK;
    }

    [[nodiscard]] SFT::Audio::PlayParams to_params(const SturdyPlayOptions *options) {
        SFT::Audio::PlayParams params;
        if (options == nullptr) {
            params.spatial = false;
            return params;
        }
        params.volume = options->volume > 0.0f ? options->volume : 1.0f;
        params.pitch = options->pitch > 0.0f ? options->pitch : 1.0f;
        params.spatial = options->spatial != 0;
        params.position = {options->position[0], options->position[1], options->position[2]};
        params.start_delay_seconds = options->delay_seconds;
        params.fade_in_seconds = options->fade_in_seconds;
        return params;
    }

    [[nodiscard]] SturdyResult check_options(const SturdyPlayOptions *options) noexcept {
        if (options != nullptr && options->struct_size < sizeof(SturdyPlayOptions)) {
            return set_error(STURDY_ERROR_UNSUPPORTED_STRUCT_SIZE, "SturdyPlayOptions::struct_size is too small");
        }
        return STURDY_OK;
    }

    [[nodiscard]] SturdyResult hand_out_voice(SFT::Audio::SoundHandle handle, SturdyVoice *out_voice) {
        if (out_voice != nullptr) {
            out_voice->token = g_voices.add(std::make_unique<VoiceBox>(VoiceBox{std::move(handle)}));
        }
        return STURDY_OK;
    }

    template <class Body>
    [[nodiscard]] SturdyResult with_voice(SturdyVoice voice, Body &&body) {
        return guarded([&]() -> SturdyResult {
            VoiceBox *box = nullptr;
            if (const SturdyResult result = g_voices.get(voice.token, &box); result != STURDY_OK) {
                return result;
            }
            body(box->handle);
            return STURDY_OK;
        });
    }

    [[nodiscard]] glm::vec3 vec3_from(const float *p) { return glm::vec3(p[0], p[1], p[2]); }

    [[nodiscard]] SFT::Audio::SpeakerLayout to_layout(SturdyAudioLayout layout, uint32_t channel_count) {
        using SFT::Audio::SpeakerLayout;
        switch (layout) {
            case STURDY_AUDIO_LAYOUT_MONO: return SpeakerLayout::mono();
            case STURDY_AUDIO_LAYOUT_QUAD: return SpeakerLayout::quad();
            case STURDY_AUDIO_LAYOUT_5_1: return SpeakerLayout::surround_5_1();
            case STURDY_AUDIO_LAYOUT_7_1: return SpeakerLayout::surround_7_1();
            case STURDY_AUDIO_LAYOUT_7_1_4: return SpeakerLayout::surround_7_1_4();
            case STURDY_AUDIO_LAYOUT_9_1_6: return SpeakerLayout::surround_9_1_6();
            case STURDY_AUDIO_LAYOUT_22_2: return SpeakerLayout::surround_22_2();
            case STURDY_AUDIO_LAYOUT_CHANNEL_COUNT: return SpeakerLayout::from_channel_count(channel_count);
            default: return SpeakerLayout::stereo();
        }
    }

    [[nodiscard]] SFT::Audio::SpeakerLayout to_layout(const SturdyAudioConfig &config) {
        using SFT::Audio::SpeakerLayout;
        switch (config.layout) {
            case STURDY_AUDIO_LAYOUT_MONO: return SpeakerLayout::mono();
            case STURDY_AUDIO_LAYOUT_QUAD: return SpeakerLayout::quad();
            case STURDY_AUDIO_LAYOUT_5_1: return SpeakerLayout::surround_5_1();
            case STURDY_AUDIO_LAYOUT_7_1: return SpeakerLayout::surround_7_1();
            case STURDY_AUDIO_LAYOUT_7_1_4: return SpeakerLayout::surround_7_1_4();
            case STURDY_AUDIO_LAYOUT_9_1_6: return SpeakerLayout::surround_9_1_6();
            case STURDY_AUDIO_LAYOUT_22_2: return SpeakerLayout::surround_22_2();
            case STURDY_AUDIO_LAYOUT_CHANNEL_COUNT: return SpeakerLayout::from_channel_count(config.channel_count);
            default: return SpeakerLayout::stereo();
        }
    }

} // namespace

extern "C" {

SturdyResult STURDY_ABI_CALL sturdy_audio_enable(SturdyEngine engine, const SturdyAudioConfig *config) {
    return guarded([&]() -> SturdyResult {
        if (config == nullptr) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, "config must not be null");
        }
        if (config->struct_size < sizeof(SturdyAudioConfig)) {
            return set_error(STURDY_ERROR_UNSUPPORTED_STRUCT_SIZE, "SturdyAudioConfig::struct_size is too small");
        }
        if (config->layout == STURDY_AUDIO_LAYOUT_CHANNEL_COUNT && (config->channel_count == 0 || config->channel_count > SFT::Audio::max_channels)) {
            return set_error(STURDY_ERROR_OUT_OF_RANGE, "channel_count must be 1..32");
        }
        SFT::Engine::Engine *resolved = nullptr;
        if (const SturdyResult result = resolve_engine(engine, &resolved); result != STURDY_OK) {
            return result;
        }
        SFT::Audio::AudioEngineConfig audio;
        audio.outputs = {SFT::Audio::OutputDesc{SFT::Audio::OutputDesc::Kind::Speakers, "main", to_layout(*config)}};
        if (config->sample_rate != 0) audio.sample_rate = config->sample_rate;
        if (config->max_voices != 0) audio.max_voices = config->max_voices;
        if (config->max_physical_voices != 0) audio.max_physical_voices = config->max_physical_voices;
        if (config->mix_threads != 0) audio.mix_threads = config->mix_threads;
        const SFT::UString failure = resolved->audio().enable(std::move(audio), config->open_device != 0);
        if (!failure.empty()) {
            // The mixer still runs silently when the device would not open; report it without failing the call.
            return set_error(STURDY_ERROR_NOT_AVAILABLE, failure.cpp_string_view());
        }
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_disable(SturdyEngine engine) {
    return guarded([&]() -> SturdyResult {
        SFT::Engine::Engine *resolved = nullptr;
        if (const SturdyResult result = resolve_engine(engine, &resolved); result != STURDY_OK) {
            return result;
        }
        resolved->audio().disable();
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_system_options_init(SturdyAudioSystemOptions *options) {
    return guarded([&]() -> SturdyResult {
        if (options == nullptr) return set_error(STURDY_ERROR_INVALID_ARGUMENT, "options must not be null");
        *options = {};
        options->struct_size = sizeof(SturdyAudioSystemOptions);
        options->config.struct_size = sizeof(SturdyAudioConfig);
        options->config.sample_rate = 48000;
        options->config.layout = STURDY_AUDIO_LAYOUT_STEREO;
        options->config.open_device = STURDY_TRUE;
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_system_create(const SturdyAudioSystemOptions *options, SturdyEngine *out_system) {
    return guarded([&]() -> SturdyResult {
        if (options == nullptr || out_system == nullptr) return set_error(STURDY_ERROR_INVALID_ARGUMENT, "options and out_system must not be null");
        if (options->struct_size < sizeof(SturdyAudioSystemOptions) || options->config.struct_size < sizeof(SturdyAudioConfig)) {
            return set_error(STURDY_ERROR_UNSUPPORTED_STRUCT_SIZE, "SturdyAudioSystemOptions (or its config) has a struct_size that is too small");
        }
        const SturdyAudioConfig &config = options->config;
        const uint32_t outputs = std::max(options->output_count, 1u);
        if (outputs > 16) return set_error(STURDY_ERROR_OUT_OF_RANGE, "at most 16 outputs");
        if (outputs > 1 && options->output_layouts == nullptr) return set_error(STURDY_ERROR_INVALID_ARGUMENT, "output_layouts must describe every output");
        SFT::Audio::AudioEngineConfig audio;
        if (config.sample_rate != 0) audio.sample_rate = config.sample_rate;
        if (config.max_voices != 0) audio.max_voices = config.max_voices;
        if (config.max_physical_voices != 0) audio.max_physical_voices = config.max_physical_voices;
        if (config.mix_threads != 0) audio.mix_threads = config.mix_threads;
        audio.block_frames = options->block_frames;
        SFT::Audio::DeviceSinkConfig devices;
        std::shared_ptr<const SFT::Audio::HrtfSet> hrtf;
        if (options->hrtf_path != nullptr && *options->hrtf_path != '\0') {
            auto loaded = SFT::Audio::HrtfSet::from_sofa_file(options->hrtf_path, audio.sample_rate);
            if (!loaded) return set_error(STURDY_ERROR_INVALID_ARGUMENT, std::string(loaded.error().cpp_string_view()).c_str());
            hrtf = std::move(*loaded);
        }
        for (uint32_t i = 0; i < outputs; ++i) {
            SFT::Audio::SpeakerLayout layout;
            const SturdyAudioLayout layout_code = outputs == 1 && options->output_count == 0 ? config.layout : options->output_layouts[i];
            if (layout_code == STURDY_AUDIO_LAYOUT_BINAURAL) {
                SFT::Audio::OutputDesc headphones{SFT::Audio::OutputDesc::Kind::Binaural, SFT::UString::from_c_str(std::format("output {}", i).c_str()), SFT::Audio::SpeakerLayout::stereo()};
                if (hrtf) headphones.binaural = SFT::Audio::make_hrtf_filter_factory(hrtf);
                audio.outputs.push_back(std::move(headphones));
                const char *device = options->device_names != nullptr ? options->device_names[i] : nullptr;
                devices.device_names.push_back(SFT::UString::from_c_str(device != nullptr ? device : ""));
                continue;
            }
            if (outputs == 1 && options->output_count == 0) {
                if (config.layout == STURDY_AUDIO_LAYOUT_CHANNEL_COUNT && (config.channel_count == 0 || config.channel_count > SFT::Audio::max_channels)) {
                    return set_error(STURDY_ERROR_OUT_OF_RANGE, "channel_count must be 1..32");
                }
                layout = to_layout(config);
            } else {
                const uint32_t count = options->output_channel_counts != nullptr ? options->output_channel_counts[i] : 0;
                if (options->output_layouts[i] == STURDY_AUDIO_LAYOUT_CHANNEL_COUNT && (count == 0 || count > SFT::Audio::max_channels)) {
                    return set_error(STURDY_ERROR_OUT_OF_RANGE, "an output with a channel-count layout needs a channel count of 1..32");
                }
                layout = to_layout(options->output_layouts[i], count);
            }
            audio.outputs.push_back(SFT::Audio::OutputDesc{SFT::Audio::OutputDesc::Kind::Speakers, SFT::UString::from_c_str(std::format("output {}", i).c_str()), std::move(layout)});
            const char *device = options->device_names != nullptr ? options->device_names[i] : nullptr;
            devices.device_names.push_back(SFT::UString::from_c_str(device != nullptr ? device : ""));
        }
        auto box = std::make_unique<AudioSystemBox>();
        const SFT::UString failure = box->world.enable(std::move(audio), config.open_device != 0, devices);
        if (!failure.empty()) {
            // The mixer runs silently when the device would not open (the same as `sturdy_audio_enable`); say so without refusing the system.
            SFT::Foundation::log_warn("audio system: {}", failure.cpp_string_view());
        }
        out_system->token = g_systems.add(std::move(box));
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_system_release(SturdyEngine system) {
    return guarded([&]() -> SturdyResult { return g_systems.release(system.token); });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_system_update(SturdyEngine system, float delta_seconds, const float *position, const float *rotation) {
    return guarded([&]() -> SturdyResult {
        AudioSystemBox *box = nullptr;
        if (const SturdyResult result = g_systems.get(system.token, &box); result != STURDY_OK) return result;
        if (!box->world.enabled()) return set_error(STURDY_ERROR_NOT_AVAILABLE, "the audio system is not enabled");
        if (!(delta_seconds >= 0.0f) || !std::isfinite(delta_seconds)) return set_error(STURDY_ERROR_INVALID_ARGUMENT, "delta_seconds must be a non-negative number");
        SFT::Audio::ListenerState listener;
        if (position != nullptr) listener.position = vec3_from(position);
        if (rotation != nullptr) {
            const glm::quat q(rotation[3], rotation[0], rotation[1], rotation[2]); // glm takes w first
            if (!(glm::dot(q, q) > 1e-6f)) return set_error(STURDY_ERROR_INVALID_ARGUMENT, "the rotation must be a non-zero quaternion");
            listener.rotation = glm::normalize(q);
        }
        box->world.advance(delta_seconds, listener);
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_system_pull(SturdyEngine system, uint32_t output, float *out, uint32_t capacity, uint32_t frames) {
    return guarded([&]() -> SturdyResult {
        AudioSystemBox *box = nullptr;
        if (const SturdyResult result = g_systems.get(system.token, &box); result != STURDY_OK) return result;
        if (!box->world.enabled()) return set_error(STURDY_ERROR_NOT_AVAILABLE, "the audio system is not enabled");
        if (box->world.has_device()) return set_error(STURDY_ERROR_BUSY, "a playback device is pulling this system (open it with open_device false to render by hand)");
        const auto info = box->world.engine()->describe_output(output);
        if (!info) return set_error(STURDY_ERROR_OUT_OF_RANGE, "no such output");
        if (out == nullptr || static_cast<uint64_t>(frames) * info->layout.channels > capacity) return set_error(STURDY_ERROR_BUFFER_TOO_SMALL, "out must hold frames * channels floats");
        box->world.engine()->pull(output, out, frames);
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_listener_attach(SturdyEngine engine, SturdyEntity entity, float priority) {
    return guarded([&]() -> SturdyResult {
        SFT::Engine::Engine *resolved = nullptr;
        if (const SturdyResult result = resolve_engine(engine, &resolved); result != STURDY_OK) {
            return result;
        }
        SFT::Ecs::World &world = resolved->ecs_world();
        const SFT::Ecs::Entity target{.index = entity.index, .generation = entity.generation};
        if (!world.is_alive(target)) {
            return set_error(STURDY_ERROR_ENTITY_NOT_ALIVE, "the entity is not alive");
        }
        world.add_component(target, SFT::Engine::AudioListener{.priority = priority, .enabled = true});
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_stats(SturdyEngine engine, SturdyAudioStats *out_stats) {
    return guarded([&]() -> SturdyResult {
        if (out_stats == nullptr) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, "out_stats must not be null");
        }
        SFT::Engine::AudioWorld *audio = nullptr;
        if (const SturdyResult result = resolve_audio(engine, &audio); result != STURDY_OK) {
            return result;
        }
        const SFT::Audio::AudioStats stats = audio->engine()->stats();
        *out_stats = SturdyAudioStats{stats.voices, stats.physical, stats.virtualized, stats.master_peak};
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_sound_load(SturdyEngine engine, const char *path, SturdySound *out_sound) {
    return guarded([&]() -> SturdyResult {
        if (path == nullptr || out_sound == nullptr) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, "path and out_sound must not be null");
        }
        SFT::Engine::AudioWorld *audio = nullptr;
        if (const SturdyResult result = resolve_audio(engine, &audio); result != STURDY_OK) {
            return result;
        }
        auto loaded = audio->sounds()->load(path);
        if (!loaded) {
            return set_error(STURDY_ERROR_NOT_AVAILABLE, loaded.error().cpp_string_view());
        }
        out_sound->token = g_sounds.add(std::make_unique<SoundBox>(SoundBox{std::move(*loaded)}));
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_sound_release(SturdySound sound) {
    return guarded([&]() -> SturdyResult { return g_sounds.release(sound.token); });
}

SturdyResult STURDY_ABI_CALL sturdy_sound_play(SturdyEngine engine, SturdySound sound, const SturdyPlayOptions *options, SturdyVoice *out_voice) {
    return guarded([&]() -> SturdyResult {
        if (const SturdyResult result = check_options(options); result != STURDY_OK) {
            return result;
        }
        SFT::Engine::AudioWorld *audio = nullptr;
        if (const SturdyResult result = resolve_audio(engine, &audio); result != STURDY_OK) {
            return result;
        }
        SoundBox *box = nullptr;
        if (const SturdyResult result = g_sounds.get(sound.token, &box); result != STURDY_OK) {
            return result;
        }
        return hand_out_voice(audio->sounds()->play_buffer(box->buffer, to_params(options), {}, options != nullptr && options->loop != 0), out_voice);
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_stream_file(SturdyEngine engine, const char *path, const SturdyPlayOptions *options, SturdyVoice *out_voice) {
    return guarded([&]() -> SturdyResult {
        if (path == nullptr) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, "path must not be null");
        }
        if (const SturdyResult result = check_options(options); result != STURDY_OK) {
            return result;
        }
        SFT::Engine::AudioWorld *audio = nullptr;
        if (const SturdyResult result = resolve_audio(engine, &audio); result != STURDY_OK) {
            return result;
        }
        SFT::Audio::StreamingOptions streaming;
        streaming.loop = options != nullptr && options->loop != 0;
        auto handle = audio->sounds()->stream_file(path, to_params(options), streaming);
        if (!handle) {
            return set_error(STURDY_ERROR_NOT_AVAILABLE, handle.error().cpp_string_view());
        }
        return hand_out_voice(std::move(*handle), out_voice);
    });
}

SturdyResult STURDY_ABI_CALL sturdy_voice_release(SturdyVoice voice) {
    return guarded([&]() -> SturdyResult { return g_voices.release(voice.token); });
}
SturdyResult STURDY_ABI_CALL sturdy_voice_set_volume(SturdyVoice voice, float volume) {
    return with_voice(voice, [&](const SFT::Audio::SoundHandle &h) { h.set_volume(volume); });
}
SturdyResult STURDY_ABI_CALL sturdy_voice_fade_volume(SturdyVoice voice, float target, float seconds) {
    return with_voice(voice, [&](const SFT::Audio::SoundHandle &h) { h.fade_volume(target, seconds); });
}
SturdyResult STURDY_ABI_CALL sturdy_voice_set_pitch(SturdyVoice voice, float pitch) {
    return with_voice(voice, [&](const SFT::Audio::SoundHandle &h) { h.set_pitch(pitch); });
}
SturdyResult STURDY_ABI_CALL sturdy_voice_set_position(SturdyVoice voice, const float position[3], const float *velocity) {
    if (position == nullptr) {
        return set_error(STURDY_ERROR_INVALID_ARGUMENT, "position must not be null");
    }
    return with_voice(voice, [&](const SFT::Audio::SoundHandle &h) {
        h.set_position({position[0], position[1], position[2]}, velocity != nullptr ? glm::vec3{velocity[0], velocity[1], velocity[2]} : glm::vec3{0.0f});
    });
}
SturdyResult STURDY_ABI_CALL sturdy_voice_stop(SturdyVoice voice, float fade_seconds) {
    return with_voice(voice, [&](const SFT::Audio::SoundHandle &h) { h.stop(fade_seconds); });
}
SturdyResult STURDY_ABI_CALL sturdy_voice_pause(SturdyVoice voice) {
    return with_voice(voice, [&](const SFT::Audio::SoundHandle &h) { h.pause(); });
}
SturdyResult STURDY_ABI_CALL sturdy_voice_resume(SturdyVoice voice) {
    return with_voice(voice, [&](const SFT::Audio::SoundHandle &h) { h.resume(); });
}
SturdyResult STURDY_ABI_CALL sturdy_voice_seek(SturdyVoice voice, double seconds) {
    return with_voice(voice, [&](const SFT::Audio::SoundHandle &h) { h.seek(seconds); });
}
SturdyResult STURDY_ABI_CALL sturdy_voice_state(SturdyVoice voice, SturdyBool *out_playing, SturdyBool *out_finished, double *out_position_seconds) {
    return with_voice(voice, [&](const SFT::Audio::SoundHandle &h) {
        if (out_playing != nullptr) *out_playing = h.playing() ? STURDY_TRUE : STURDY_FALSE;
        if (out_finished != nullptr) *out_finished = h.finished() ? STURDY_TRUE : STURDY_FALSE;
        if (out_position_seconds != nullptr) *out_position_seconds = h.position_seconds();
    });
}

SturdyResult STURDY_ABI_CALL sturdy_voice_get_info(SturdyVoice voice, SturdyVoiceInfo *out_info) {
    if (out_info == nullptr) {
        return set_error(STURDY_ERROR_INVALID_ARGUMENT, "out_info must not be null");
    }
    if (out_info->struct_size < sizeof(SturdyVoiceInfo)) {
        return set_error(STURDY_ERROR_UNSUPPORTED_STRUCT_SIZE, "out_info->struct_size is too small");
    }
    return with_voice(voice, [&](const SFT::Audio::SoundHandle &h) {
        SturdyVoiceInfo info{};
        info.struct_size = static_cast<uint32_t>(sizeof(SturdyVoiceInfo));
        info.volume = h.volume();
        info.pitch = h.pitch();
        info.position_seconds = h.position_seconds();
        info.duration_seconds = h.duration_seconds();
        info.alive = h.alive() ? STURDY_TRUE : STURDY_FALSE;
        info.playing = h.playing() ? STURDY_TRUE : STURDY_FALSE;
        info.paused = h.paused() ? STURDY_TRUE : STURDY_FALSE;
        info.finished = h.finished() ? STURDY_TRUE : STURDY_FALSE;
        *out_info = info;
    });
}
SturdyResult STURDY_ABI_CALL sturdy_voice_set_pitch_semitones(SturdyVoice voice, float semitones) {
    if (!std::isfinite(semitones)) {
        return set_error(STURDY_ERROR_INVALID_ARGUMENT, "semitones must be finite");
    }
    return with_voice(voice, [&](const SFT::Audio::SoundHandle &h) { h.set_pitch_semitones(semitones); });
}
SturdyResult STURDY_ABI_CALL sturdy_voice_fade_pitch(SturdyVoice voice, float target, float seconds) {
    return with_voice(voice, [&](const SFT::Audio::SoundHandle &h) { h.fade_pitch(target, seconds); });
}
SturdyResult STURDY_ABI_CALL sturdy_voice_set_loop(SturdyVoice voice, double start_seconds, double end_seconds, int32_t count) {
    if (!std::isfinite(start_seconds) || !std::isfinite(end_seconds) || start_seconds < 0.0 || end_seconds <= start_seconds) {
        return set_error(STURDY_ERROR_INVALID_ARGUMENT, "the loop needs finite times with 0 <= start_seconds < end_seconds");
    }
    return with_voice(voice, [&](const SFT::Audio::SoundHandle &h) { h.set_loop(start_seconds, end_seconds, count); });
}
SturdyResult STURDY_ABI_CALL sturdy_voice_clear_loop(SturdyVoice voice) {
    return with_voice(voice, [&](const SFT::Audio::SoundHandle &h) { h.clear_loop(); });
}
SturdyResult STURDY_ABI_CALL sturdy_voice_add_marker(SturdyVoice voice, const char *name, double seconds, SturdyMarkerAction action, double jump_seconds,
                                                     SturdyBool seamless, int32_t max_triggers, uint32_t *out_id) {
    if (name == nullptr || *name == '\0') {
        return set_error(STURDY_ERROR_INVALID_ARGUMENT, "name must be a non-empty string");
    }
    if (!std::isfinite(seconds) || !std::isfinite(jump_seconds) || seconds < 0.0 || jump_seconds < 0.0) {
        return set_error(STURDY_ERROR_INVALID_ARGUMENT, "marker times must be finite and not negative");
    }
    if (static_cast<uint32_t>(action) > static_cast<uint32_t>(STURDY_MARKER_ACTION_FADE_STOP)) {
        return set_error(STURDY_ERROR_INVALID_ARGUMENT, "unknown marker action");
    }
    return with_voice(voice, [&](const SFT::Audio::SoundHandle &h) {
        const uint32_t id = h.add_marker(SFT::UString::from_c_str(name), seconds, static_cast<SFT::Audio::MarkerAction>(action), jump_seconds, seamless != 0, max_triggers);
        if (out_id != nullptr) *out_id = id;
    });
}
SturdyResult STURDY_ABI_CALL sturdy_voice_remove_marker(SturdyVoice voice, const char *name) {
    if (name == nullptr) {
        return set_error(STURDY_ERROR_INVALID_ARGUMENT, "name must not be null");
    }
    return with_voice(voice, [&](const SFT::Audio::SoundHandle &h) { h.remove_marker(SFT::ustr{name}); });
}
SturdyResult STURDY_ABI_CALL sturdy_voice_seek_to_marker(SturdyVoice voice, const char *name, SturdyBool *out_found) {
    if (name == nullptr) {
        return set_error(STURDY_ERROR_INVALID_ARGUMENT, "name must not be null");
    }
    return with_voice(voice, [&](const SFT::Audio::SoundHandle &h) {
        const bool found = h.seek_to_marker(SFT::ustr{name});
        if (out_found != nullptr) *out_found = found ? STURDY_TRUE : STURDY_FALSE;
    });
}
SturdyResult STURDY_ABI_CALL sturdy_voice_jump_at_marker(SturdyVoice voice, const char *marker, double target_seconds, int32_t max_triggers, SturdyBool *out_found) {
    if (marker == nullptr || !std::isfinite(target_seconds) || target_seconds < 0.0) {
        return set_error(STURDY_ERROR_INVALID_ARGUMENT, "marker must not be null and target_seconds must be finite and not negative");
    }
    return with_voice(voice, [&](const SFT::Audio::SoundHandle &h) {
        const bool found = h.jump_at_marker(SFT::ustr{marker}, target_seconds, max_triggers);
        if (out_found != nullptr) *out_found = found ? STURDY_TRUE : STURDY_FALSE;
    });
}
SturdyResult STURDY_ABI_CALL sturdy_voice_stop_at_marker(SturdyVoice voice, const char *marker) {
    if (marker == nullptr) {
        return set_error(STURDY_ERROR_INVALID_ARGUMENT, "marker must not be null");
    }
    return with_voice(voice, [&](const SFT::Audio::SoundHandle &h) { h.stop_at_marker(SFT::ustr{marker}); });
}
SturdyResult STURDY_ABI_CALL sturdy_voice_marker_info(SturdyVoice voice, const char *name, SturdyBool *out_found, double *out_seconds) {
    if (name == nullptr) {
        return set_error(STURDY_ERROR_INVALID_ARGUMENT, "name must not be null");
    }
    return with_voice(voice, [&](const SFT::Audio::SoundHandle &h) {
        const bool found = h.has_marker(SFT::ustr{name});
        if (out_found != nullptr) *out_found = found ? STURDY_TRUE : STURDY_FALSE;
        if (out_seconds != nullptr) *out_seconds = found ? h.marker_seconds(SFT::ustr{name}) : 0.0;
    });
}
SturdyResult STURDY_ABI_CALL sturdy_voice_on_marker(SturdyVoice voice, const char *name, SturdyVoiceMarkerCallback callback, void *user_data) {
    if (name == nullptr || callback == nullptr) {
        return set_error(STURDY_ERROR_INVALID_ARGUMENT, "name and callback must not be null");
    }
    return with_voice(voice, [&](const SFT::Audio::SoundHandle &h) {
        h.on_marker(SFT::UString::from_c_str(name), [callback, user_data](const SFT::Audio::MarkerHit &hit) {
            const std::string marker = hit.name.cpp_string();
            callback(marker.c_str(), hit.id, hit.seconds, user_data);
        });
    });
}
SturdyResult STURDY_ABI_CALL sturdy_voice_set_effect_parameter(SturdyEngine engine, SturdyVoice voice, uint32_t effect_index, uint32_t parameter, float value) {
    return guarded([&]() -> SturdyResult {
        SFT::Engine::AudioWorld *audio = nullptr;
        if (const SturdyResult result = resolve_audio(engine, &audio); result != STURDY_OK) {
            return result;
        }
        VoiceBox *box = nullptr;
        if (const SturdyResult result = g_voices.get(voice.token, &box); result != STURDY_OK) {
            return result;
        }
        audio->engine()->set_voice_effect_parameter(box->handle.voice(), effect_index, parameter, value);
        return STURDY_OK;
    });
}
SturdyResult STURDY_ABI_CALL sturdy_voice_engine_id(SturdyVoice voice, uint32_t *out_id) {
    if (out_id == nullptr) {
        return set_error(STURDY_ERROR_INVALID_ARGUMENT, "out_id must not be null");
    }
    return with_voice(voice, [&](const SFT::Audio::SoundHandle &h) { *out_id = h.voice(); });
}
SturdyResult STURDY_ABI_CALL sturdy_audio_record_events(SturdyEngine engine, SturdyBool enabled) {
    return guarded([&]() -> SturdyResult {
        SFT::Engine::AudioWorld *audio = nullptr;
        if (const SturdyResult result = resolve_audio(engine, &audio); result != STURDY_OK) {
            return result;
        }
        audio->sounds()->record_events(enabled != STURDY_FALSE);
        return STURDY_OK;
    });
}
SturdyResult STURDY_ABI_CALL sturdy_audio_take_events(SturdyEngine engine, SturdyVoiceEvent *out_events, uint32_t capacity, uint32_t *out_count, uint32_t *out_remaining) {
    return guarded([&]() -> SturdyResult {
        if (out_count == nullptr || (out_events == nullptr && capacity != 0)) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, "out_count must not be null, and out_events not when capacity is not zero");
        }
        SFT::Engine::AudioWorld *audio = nullptr;
        if (const SturdyResult result = resolve_audio(engine, &audio); result != STURDY_OK) {
            return result;
        }
        std::vector<SFT::Audio::VoiceEvent> events;
        audio->sounds()->take_events(events, capacity);
        for (std::size_t i = 0; i < events.size(); ++i) {
            out_events[i] = SturdyVoiceEvent{events[i].voice, static_cast<SturdyVoiceEventKind>(events[i].kind), events[i].marker_id, 0, events[i].position_seconds};
        }
        *out_count = static_cast<uint32_t>(events.size());
        if (out_remaining != nullptr) *out_remaining = static_cast<uint32_t>(audio->sounds()->recorded_event_count());
        return STURDY_OK;
    });
}
SturdyResult STURDY_ABI_CALL sturdy_audio_set_output_volume(SturdyEngine engine, uint32_t output, float volume) {
    return guarded([&]() -> SturdyResult {
        SFT::Engine::AudioWorld *audio = nullptr;
        if (const SturdyResult result = resolve_audio(engine, &audio); result != STURDY_OK) {
            return result;
        }
        if (output >= audio->engine()->output_count()) {
            return set_error(STURDY_ERROR_OUT_OF_RANGE, "no such audio output");
        }
        if (!std::isfinite(volume) || volume < 0.0f) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, "volume must be finite and not negative");
        }
        audio->engine()->set_output_volume(output, volume);
        return STURDY_OK;
    });
}
SturdyResult STURDY_ABI_CALL sturdy_audio_add_ducking(SturdyEngine engine, SturdyAudioBus target_bus, SturdyAudioBus trigger_bus, float reduction_db, float threshold_db,
                                                      float attack_seconds, float release_seconds) {
    return guarded([&]() -> SturdyResult {
        SFT::Engine::AudioWorld *audio = nullptr;
        if (const SturdyResult result = resolve_audio(engine, &audio); result != STURDY_OK) {
            return result;
        }
        if (!std::isfinite(reduction_db) || !std::isfinite(threshold_db) || !std::isfinite(attack_seconds) || !std::isfinite(release_seconds) || attack_seconds < 0.0f ||
            release_seconds < 0.0f) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, "the ducking numbers must be finite and the times not negative");
        }
        audio->engine()->add_ducking(target_bus.id, trigger_bus.id, reduction_db, threshold_db, attack_seconds, release_seconds);
        return STURDY_OK;
    });
}
SturdyResult STURDY_ABI_CALL sturdy_audio_bus_create_reverb(SturdyEngine engine, uint32_t output, const char *name, float rt60, float size, float damping, float volume,
                                                            SturdyAudioBus *out_bus) {
    return guarded([&]() -> SturdyResult {
        if (out_bus == nullptr) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, "out_bus must not be null");
        }
        if (!std::isfinite(rt60) || !std::isfinite(size) || !std::isfinite(damping) || !std::isfinite(volume) || !(rt60 > 0.0f)) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, "the reverb numbers must be finite and rt60 positive");
        }
        SFT::Engine::AudioWorld *audio = nullptr;
        if (const SturdyResult result = resolve_audio(engine, &audio); result != STURDY_OK) {
            return result;
        }
        if (output >= audio->engine()->output_count()) {
            return set_error(STURDY_ERROR_OUT_OF_RANGE, "no such audio output");
        }
        const SFT::Audio::BusId id =
            audio->engine()->add_reverb_bus(output, SFT::UString::from_c_str(name != nullptr ? name : "reverb"), rt60, size, damping, volume);
        if (id == SFT::Audio::no_bus) {
            return set_error(STURDY_ERROR_OUT_OF_RANGE, "the reverb bus could not be created (too many buses)");
        }
        out_bus->id = id;
        return STURDY_OK;
    });
}
SturdyResult STURDY_ABI_CALL sturdy_audio_bus_set_effect_parameter(SturdyEngine engine, SturdyAudioBus bus, uint32_t effect_index, const char *parameter, float value) {
    return guarded([&]() -> SturdyResult {
        if (parameter == nullptr || !std::isfinite(value)) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, "parameter must not be null and value must be finite");
        }
        SFT::Engine::AudioWorld *audio = nullptr;
        if (const SturdyResult result = resolve_audio(engine, &audio); result != STURDY_OK) {
            return result;
        }
        audio->engine()->set_effect_parameter(bus.id, effect_index, SFT::ustr{parameter}, value);
        return STURDY_OK;
    });
}
SturdyResult STURDY_ABI_CALL sturdy_audio_clock_seconds(SturdyEngine engine, double *out_seconds) {
    return guarded([&]() -> SturdyResult {
        if (out_seconds == nullptr) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, "out_seconds must not be null");
        }
        SFT::Engine::AudioWorld *audio = nullptr;
        if (const SturdyResult result = resolve_audio(engine, &audio); result != STURDY_OK) {
            return result;
        }
        *out_seconds = audio->engine()->clock_seconds();
        return STURDY_OK;
    });
}
SturdyResult STURDY_ABI_CALL sturdy_audio_copy_output_tap(SturdyEngine engine, uint32_t output, float *out_samples, uint32_t sample_count) {
    return guarded([&]() -> SturdyResult {
        if (out_samples == nullptr && sample_count != 0) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, "out_samples must not be null");
        }
        if (sample_count > 8192) {
            return set_error(STURDY_ERROR_OUT_OF_RANGE, "the tap holds at most 8192 samples");
        }
        SFT::Engine::AudioWorld *audio = nullptr;
        if (const SturdyResult result = resolve_audio(engine, &audio); result != STURDY_OK) {
            return result;
        }
        if (output >= audio->engine()->output_count()) {
            return set_error(STURDY_ERROR_OUT_OF_RANGE, "no such audio output");
        }
        audio->engine()->copy_output_tap(output, out_samples, sample_count);
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_source_attach(SturdyEngine engine, SturdyEntity entity, SturdySound sound, SturdyAudioAttachment attachment,
                                                        const float offset[3], const SturdyPlayOptions *options) {
    return guarded([&]() -> SturdyResult {
        if (const SturdyResult result = check_options(options); result != STURDY_OK) {
            return result;
        }
        SFT::Engine::Engine *resolved = nullptr;
        if (const SturdyResult result = resolve_engine(engine, &resolved); result != STURDY_OK) {
            return result;
        }
        SoundBox *box = nullptr;
        if (const SturdyResult result = g_sounds.get(sound.token, &box); result != STURDY_OK) {
            return result;
        }
        SFT::Ecs::World &world = resolved->ecs_world();
        const SFT::Ecs::Entity target{.index = entity.index, .generation = entity.generation};
        if (!world.is_alive(target)) {
            return set_error(STURDY_ERROR_ENTITY_NOT_ALIVE, "the entity is not alive");
        }
        SFT::Engine::AudioSource source;
        source.sound = box->buffer;
        source.attachment = attachment == STURDY_AUDIO_ATTACH_WORLD ? SFT::Engine::AudioAttachment::World
                            : attachment == STURDY_AUDIO_ATTACH_LISTENER ? SFT::Engine::AudioAttachment::Listener
                                                                         : SFT::Engine::AudioAttachment::Entity;
        if (offset != nullptr) {
            source.offset = {offset[0], offset[1], offset[2]};
        }
        if (options != nullptr) {
            source.volume = options->volume > 0.0f ? options->volume : 1.0f;
            source.pitch = options->pitch > 0.0f ? options->pitch : 1.0f;
            source.spatial = options->spatial != 0;
            source.loop = options->loop != 0;
        }
        world.add_component(target, std::move(source));
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_stream_create(SturdyEngine engine, uint32_t channels, uint32_t sample_rate, float buffer_seconds,
                                                        SturdyAudioStream *out_stream) {
    return guarded([&]() -> SturdyResult {
        if (out_stream == nullptr) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, "out_stream must not be null");
        }
        if (channels == 0 || channels > SFT::Audio::max_source_channels || sample_rate < 1 || sample_rate > SFT::Audio::max_sample_rate) {
            return set_error(STURDY_ERROR_OUT_OF_RANGE, "a stream needs 1..256 channels and a sample rate of 1..384000 Hz");
        }
        SFT::Engine::AudioWorld *audio = nullptr;
        if (const SturdyResult result = resolve_audio(engine, &audio); result != STURDY_OK) {
            return result;
        }
        const SFT::u32 engine_rate = audio->engine()->config().sample_rate;
        const auto capacity = static_cast<SFT::usize>(std::max(buffer_seconds, 0.1f) * static_cast<float>(sample_rate));
        auto source = std::make_shared<SFT::Audio::LiveSource>(channels, sample_rate, engine_rate, capacity);
        out_stream->token = g_streams.add(std::make_unique<StreamBox>(StreamBox{std::move(source)}));
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_stream_push(SturdyAudioStream stream, const float *interleaved, uint32_t frames, uint32_t *out_accepted) {
    return guarded([&]() -> SturdyResult {
        if (interleaved == nullptr && frames != 0) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, "interleaved must not be null");
        }
        StreamBox *box = nullptr;
        if (const SturdyResult result = g_streams.get(stream.token, &box); result != STURDY_OK) {
            return result;
        }
        const SFT::usize accepted = box->source->push(interleaved, frames);
        if (out_accepted != nullptr) {
            *out_accepted = static_cast<uint32_t>(accepted);
        }
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_stream_close(SturdyAudioStream stream) {
    return guarded([&]() -> SturdyResult {
        StreamBox *box = nullptr;
        if (const SturdyResult result = g_streams.get(stream.token, &box); result != STURDY_OK) {
            return result;
        }
        box->source->close();
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_stream_buffered_seconds(SturdyAudioStream stream, double *out_seconds) {
    return guarded([&]() -> SturdyResult {
        if (out_seconds == nullptr) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, "out_seconds must not be null");
        }
        StreamBox *box = nullptr;
        if (const SturdyResult result = g_streams.get(stream.token, &box); result != STURDY_OK) {
            return result;
        }
        *out_seconds = box->source->buffered_seconds();
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_stream_play(SturdyEngine engine, SturdyAudioStream stream, const SturdyPlayOptions *options, SturdyVoice *out_voice) {
    return guarded([&]() -> SturdyResult {
        if (const SturdyResult result = check_options(options); result != STURDY_OK) {
            return result;
        }
        SFT::Engine::AudioWorld *audio = nullptr;
        if (const SturdyResult result = resolve_audio(engine, &audio); result != STURDY_OK) {
            return result;
        }
        StreamBox *box = nullptr;
        if (const SturdyResult result = g_streams.get(stream.token, &box); result != STURDY_OK) {
            return result;
        }
        SFT::Audio::PlayParams params = to_params(options);
        params.source = box->source;
        return hand_out_voice(audio->sounds()->play(std::move(params)), out_voice);
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_stream_release(SturdyAudioStream stream) {
    return guarded([&]() -> SturdyResult { return g_streams.release(stream.token); });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_stream_create_ex(SturdyEngine engine, const SturdyAudioStreamOptions *options, SturdyAudioStream *out_stream) {
    return guarded([&]() -> SturdyResult {
        if (options == nullptr || out_stream == nullptr) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, "options and out_stream must not be null");
        }
        if (options->struct_size < sizeof(SturdyAudioStreamOptions)) {
            return set_error(STURDY_ERROR_UNSUPPORTED_STRUCT_SIZE, "SturdyAudioStreamOptions::struct_size is too small");
        }
        if (options->channels == 0 || options->channels > SFT::Audio::max_source_channels || options->sample_rate < 1 ||
            options->sample_rate > SFT::Audio::max_sample_rate) {
            return set_error(STURDY_ERROR_OUT_OF_RANGE, "a stream needs 1..256 channels and a sample rate of 1..384000 Hz");
        }
        SFT::Engine::AudioWorld *audio = nullptr;
        if (const SturdyResult result = resolve_audio(engine, &audio); result != STURDY_OK) {
            return result;
        }
        std::optional<SFT::Audio::ChannelLayoutInfo> layout;
        switch (options->layout) {
            case STURDY_AUDIO_STREAM_LAYOUT_AUTO: break;
            case STURDY_AUDIO_STREAM_LAYOUT_DISCRETE: layout = SFT::Audio::ChannelLayoutInfo::discrete(options->channels); break;
            case STURDY_AUDIO_STREAM_LAYOUT_MONO: layout = SFT::Audio::ChannelLayoutInfo::from_speakers(SFT::Audio::SpeakerLayout::mono()); break;
            case STURDY_AUDIO_STREAM_LAYOUT_STEREO: layout = SFT::Audio::ChannelLayoutInfo::from_speakers(SFT::Audio::SpeakerLayout::stereo()); break;
            case STURDY_AUDIO_STREAM_LAYOUT_QUAD: layout = SFT::Audio::ChannelLayoutInfo::from_speakers(SFT::Audio::SpeakerLayout::quad()); break;
            case STURDY_AUDIO_STREAM_LAYOUT_SURROUND_5_1: layout = SFT::Audio::ChannelLayoutInfo::from_speakers(SFT::Audio::SpeakerLayout::surround_5_1()); break;
            case STURDY_AUDIO_STREAM_LAYOUT_SURROUND_7_1: layout = SFT::Audio::ChannelLayoutInfo::from_speakers(SFT::Audio::SpeakerLayout::surround_7_1()); break;
            default: return set_error(STURDY_ERROR_INVALID_ARGUMENT, "unknown SturdyAudioStreamLayout");
        }
        if (layout && layout->channels != options->channels) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, "the layout does not have as many channels as the stream");
        }
        const SFT::u32 engine_rate = audio->engine()->config().sample_rate;
        const auto frames = [&](float seconds) { return static_cast<SFT::u32>(std::max(seconds, 0.0f) * static_cast<float>(options->sample_rate)); };
        SFT::Audio::LiveSourceOptions live;
        live.prefill_frames = frames(options->prefill_seconds);
        live.max_latency_frames = frames(options->max_latency_seconds);
        live.adaptive = options->adaptive_rate != 0;
        const auto capacity = static_cast<SFT::usize>(std::max(options->buffer_seconds, 0.1f) * static_cast<float>(options->sample_rate));
        auto source = std::make_shared<SFT::Audio::LiveSource>(options->channels, options->sample_rate, engine_rate, capacity, live);
        if (layout) {
            source->set_layout(*layout);
        }
        out_stream->token = g_streams.add(std::make_unique<StreamBox>(StreamBox{std::move(source)}));
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_stream_stats(SturdyAudioStream stream, SturdyAudioStreamStats *out_stats) {
    return guarded([&]() -> SturdyResult {
        if (out_stats == nullptr) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, "out_stats must not be null");
        }
        if (out_stats->struct_size < sizeof(SturdyAudioStreamStats)) {
            return set_error(STURDY_ERROR_UNSUPPORTED_STRUCT_SIZE, "SturdyAudioStreamStats::struct_size is too small");
        }
        StreamBox *box = nullptr;
        if (const SturdyResult result = g_streams.get(stream.token, &box); result != STURDY_OK) {
            return result;
        }
        out_stats->buffered_seconds = box->source->buffered_seconds();
        out_stats->underruns = box->source->underruns();
        out_stats->dropped_frames = box->source->dropped_frames();
        out_stats->overflowed_frames = box->source->overflowed_frames();
        out_stats->rate_adjustment = box->source->rate_adjustment();
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_stream_push_i16(SturdyAudioStream stream, const int16_t *interleaved, uint32_t frames, uint32_t *out_accepted) {
    return guarded([&]() -> SturdyResult {
        if (interleaved == nullptr && frames != 0) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, "interleaved must not be null");
        }
        StreamBox *box = nullptr;
        if (const SturdyResult result = g_streams.get(stream.token, &box); result != STURDY_OK) {
            return result;
        }
        // Converted in bounded pieces so a large push does not allocate to match.
        const SFT::usize channels = box->source->channel_count();
        std::array<float, 4096> block{};
        const SFT::usize per_block = std::max<SFT::usize>(block.size() / channels, 1);
        if (channels > block.size()) {
            return set_error(STURDY_ERROR_OUT_OF_RANGE, "too many channels for 16-bit pushes");
        }
        SFT::usize done = 0;
        while (done < frames) {
            const SFT::usize n = std::min<SFT::usize>(per_block, frames - done);
            for (SFT::usize i = 0; i < n * channels; ++i) {
                block[i] = static_cast<float>(interleaved[done * channels + i]) * (1.0f / 32768.0f);
            }
            const SFT::usize accepted = box->source->push(block.data(), n);
            done += accepted;
            if (accepted < n) {
                break;
            }
        }
        if (out_accepted != nullptr) {
            *out_accepted = static_cast<uint32_t>(done);
        }
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_capture_start(const char *device_name, uint32_t sample_rate, uint32_t channels, SturdyAudioCapture *out_capture) {
    return guarded([&]() -> SturdyResult {
        if (out_capture == nullptr) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, "out_capture must not be null");
        }
        SFT::Audio::CaptureConfig config;
        if (device_name != nullptr) {
            config.device_name = SFT::UString::from_c_str(device_name);
        }
        if (sample_rate != 0) config.sample_rate = sample_rate;
        config.channels = channels;
        auto device = SFT::Audio::CaptureDevice::start(config);
        if (!device) {
            return set_error(STURDY_ERROR_NOT_AVAILABLE, device.error().cpp_string_view());
        }
        out_capture->token = g_captures.add(std::make_unique<CaptureBox>(CaptureBox{std::move(*device)}));
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_capture_read(SturdyAudioCapture capture, float *out, uint32_t frames, uint32_t *out_frames) {
    return guarded([&]() -> SturdyResult {
        if (out == nullptr && frames != 0) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, "out must not be null");
        }
        CaptureBox *box = nullptr;
        if (const SturdyResult result = g_captures.get(capture.token, &box); result != STURDY_OK) {
            return result;
        }
        const uint32_t channels = box->device->channels();
        uint32_t got = 0;
        if (frames != 0 && channels != 0) {
            if (!box->tap) {
                box->tap = box->device->add_tap();
            }
            if (box->scratch.channels() != channels || box->scratch.frames() < frames) {
                box->scratch.resize(channels, frames);
            }
            got = box->tap->read(box->scratch, frames);
            for (uint32_t i = 0; i < got; ++i) {
                for (uint32_t c = 0; c < channels; ++c) {
                    out[static_cast<size_t>(i) * channels + c] = box->scratch.data(c)[i];
                }
            }
        }
        if (out_frames != nullptr) {
            *out_frames = got;
        }
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_capture_info(SturdyAudioCapture capture, uint32_t *out_channels, uint32_t *out_sample_rate) {
    return guarded([&]() -> SturdyResult {
        CaptureBox *box = nullptr;
        if (const SturdyResult result = g_captures.get(capture.token, &box); result != STURDY_OK) {
            return result;
        }
        if (out_channels != nullptr) *out_channels = box->device->channels();
        if (out_sample_rate != nullptr) *out_sample_rate = box->device->sample_rate();
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_capture_peak(SturdyAudioCapture capture, uint32_t channel, float *out_peak) {
    return guarded([&]() -> SturdyResult {
        if (out_peak == nullptr) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, "out_peak must not be null");
        }
        CaptureBox *box = nullptr;
        if (const SturdyResult result = g_captures.get(capture.token, &box); result != STURDY_OK) {
            return result;
        }
        *out_peak = box->device->take_channel_peak(channel);
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_capture_play(SturdyEngine engine, SturdyAudioCapture capture, const SturdyPlayOptions *options, SturdyVoice *out_voice) {
    return guarded([&]() -> SturdyResult {
        if (const SturdyResult result = check_options(options); result != STURDY_OK) {
            return result;
        }
        SFT::Engine::AudioWorld *audio = nullptr;
        if (const SturdyResult result = resolve_audio(engine, &audio); result != STURDY_OK) {
            return result;
        }
        CaptureBox *box = nullptr;
        if (const SturdyResult result = g_captures.get(capture.token, &box); result != STURDY_OK) {
            return result;
        }
        SFT::Audio::PlayParams params = to_params(options);
        params.source = box->device->source();
        return hand_out_voice(audio->sounds()->play(std::move(params)), out_voice);
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_capture_stop(SturdyAudioCapture capture) {
    return guarded([&]() -> SturdyResult { return g_captures.release(capture.token); });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_sink_start(SturdyEngine engine, uint32_t output, SturdyAudioSinkCallback callback, void *user_data,
                                                     uint32_t block_frames, SturdyBool realtime, SturdyAudioSink *out_sink) {
    return guarded([&]() -> SturdyResult {
        if (callback == nullptr || out_sink == nullptr) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, "callback and out_sink must not be null");
        }
        SFT::Engine::AudioWorld *audio = nullptr;
        if (const SturdyResult result = resolve_audio(engine, &audio); result != STURDY_OK) {
            return result;
        }
        const SFT::u32 rate = audio->engine()->config().sample_rate;
        auto box = std::make_unique<SinkBox>();
        box->sink = std::make_shared<SFT::Audio::CallbackSink>(
            [callback, user_data, rate](std::span<const float> interleaved, SFT::u32 frames) {
                callback(user_data, interleaved.data(), frames, frames != 0 ? static_cast<uint32_t>(interleaved.size() / frames) : 0u, rate);
            });
        SFT::Audio::SinkPumpConfig config;
        if (block_frames != 0) config.block_frames = block_frames;
        config.realtime = realtime != 0;
        auto pump = SFT::Audio::SinkPump::start(*audio->engine(), output, box->sink, config);
        if (!pump) {
            return set_error(STURDY_ERROR_NOT_AVAILABLE, pump.error().cpp_string_view());
        }
        box->pump = std::move(*pump);
        out_sink->token = g_sinks.add(std::move(box));
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_sink_stop(SturdyAudioSink sink) {
    return guarded([&]() -> SturdyResult { return g_sinks.release(sink.token); });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_master_effect_add(SturdyEngine engine, const char *kind, const char *const *names, const float *values, uint32_t count) {
    return guarded([&]() -> SturdyResult {
        if (kind == nullptr || (count != 0 && (names == nullptr || values == nullptr))) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, "kind, names and values must not be null");
        }
        SFT::Engine::AudioWorld *audio = nullptr;
        if (const SturdyResult result = resolve_audio(engine, &audio); result != STURDY_OK) {
            return result;
        }
        std::optional<SFT::Audio::EffectKind> found;
        for (const SFT::Audio::EffectKind candidate : SFT::Audio::all_effect_kinds()) {
            if (SFT::Audio::effect_kind_token(candidate) == std::string_view{kind}) {
                found = candidate;
            }
        }
        if (!found) {
            return set_error(STURDY_ERROR_NOT_AVAILABLE, "unknown effect kind");
        }
        SFT::Audio::EffectSpec spec(*found);
        for (uint32_t i = 0; i < count; ++i) {
            spec.set(SFT::ustr{names[i]}, values[i]);
        }
        if (!audio->engine()->add_effect(audio->engine()->master_bus(), spec)) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, "the effect could not be created (unknown parameter name?)");
        }
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_effect_count(uint32_t *out_count) {
    return guarded([&]() -> SturdyResult {
        if (out_count == nullptr) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, "out_count must not be null");
        }
        *out_count = static_cast<uint32_t>(SFT::Audio::all_effect_kinds().size());
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_effect_name(uint32_t index, char *buffer, size_t capacity, size_t *out_length) {
    return guarded([&]() -> SturdyResult {
        const auto kinds = SFT::Audio::all_effect_kinds();
        if (index >= kinds.size()) {
            return set_error(STURDY_ERROR_OUT_OF_RANGE, "no effect with that index");
        }
        return copy_string_out(SFT::Audio::effect_kind_token(kinds[index]), buffer, capacity, out_length);
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_describe_json(SturdyEngine engine, SturdyAudioInfoKind kind, uint32_t id, char *buffer, size_t capacity,
                                                        size_t *out_length) {
    return guarded([&]() -> SturdyResult {
        SFT::Engine::AudioWorld *audio = nullptr;
        if (const SturdyResult result = resolve_audio(engine, &audio); result != STURDY_OK) {
            return result;
        }
        const SFT::Audio::AudioEngine &mixer = *audio->engine();
        std::string json;
        switch (kind) {
            case STURDY_AUDIO_INFO_ENGINE: json = SFT::Audio::to_json(mixer.describe()); break;
            case STURDY_AUDIO_INFO_OUTPUT:
                if (const auto info = mixer.describe_output(id)) json = SFT::Audio::to_json(*info);
                else return set_error(STURDY_ERROR_OUT_OF_RANGE, "no such output");
                break;
            case STURDY_AUDIO_INFO_BUS:
                if (const auto info = mixer.describe_bus(id)) json = SFT::Audio::to_json(*info);
                else return set_error(STURDY_ERROR_OUT_OF_RANGE, "no such bus");
                break;
            case STURDY_AUDIO_INFO_VOICE:
                if (const auto info = mixer.describe_voice(id)) json = SFT::Audio::to_json(*info);
                else return set_error(STURDY_ERROR_NOT_AVAILABLE, "no such voice (finished voices are not described)");
                break;
            default: return set_error(STURDY_ERROR_INVALID_ARGUMENT, "unknown SturdyAudioInfoKind");
        }
        return copy_string_out(json, buffer, capacity, out_length);
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_list_json(SturdyEngine engine, SturdyAudioListKind kind, char *buffer, size_t capacity, size_t *out_length) {
    return guarded([&]() -> SturdyResult {
        SFT::Engine::AudioWorld *audio = nullptr;
        if (const SturdyResult result = resolve_audio(engine, &audio); result != STURDY_OK) {
            return result;
        }
        const SFT::Audio::AudioEngine &mixer = *audio->engine();
        std::vector<SFT::u32> ids;
        if (kind == STURDY_AUDIO_LIST_BUSES) {
            ids = mixer.bus_ids();
        } else if (kind == STURDY_AUDIO_LIST_VOICES) {
            ids = mixer.voice_ids();
        } else {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, "unknown SturdyAudioListKind");
        }
        std::string json = "[";
        for (size_t i = 0; i < ids.size(); ++i) {
            json += (i != 0 ? "," : "") + std::to_string(ids[i]);
        }
        json += ']';
        return copy_string_out(json, buffer, capacity, out_length);
    });
}

SturdyResult STURDY_ABI_CALL sturdy_voice_describe_json(SturdyEngine engine, SturdyVoice voice, char *buffer, size_t capacity, size_t *out_length) {
    return guarded([&]() -> SturdyResult {
        SFT::Engine::AudioWorld *audio = nullptr;
        if (const SturdyResult result = resolve_audio(engine, &audio); result != STURDY_OK) {
            return result;
        }
        VoiceBox *box = nullptr;
        if (const SturdyResult result = g_voices.get(voice.token, &box); result != STURDY_OK) {
            return result;
        }
        const auto info = audio->engine()->describe_voice(box->handle.voice());
        if (!info) {
            return set_error(STURDY_ERROR_NOT_AVAILABLE, "the voice has finished (finished voices are not described)");
        }
        return copy_string_out(SFT::Audio::to_json(*info), buffer, capacity, out_length);
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_stream_describe_json(SturdyAudioStream stream, char *buffer, size_t capacity, size_t *out_length) {
    return guarded([&]() -> SturdyResult {
        StreamBox *box = nullptr;
        if (const SturdyResult result = g_streams.get(stream.token, &box); result != STURDY_OK) {
            return result;
        }
        return copy_string_out(SFT::Audio::to_json(box->source->inspect()), buffer, capacity, out_length);
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_capture_describe_json(SturdyAudioCapture capture, char *buffer, size_t capacity, size_t *out_length) {
    return guarded([&]() -> SturdyResult {
        CaptureBox *box = nullptr;
        if (const SturdyResult result = g_captures.get(capture.token, &box); result != STURDY_OK) {
            return result;
        }
        const SFT::Audio::CaptureDevice &device = *box->device;
        std::string json = "{\"device\":" + SFT::Audio::json_quote(device.device_name().cpp_string_view());
        json += ",\"channels\":" + std::to_string(device.channels());
        json += ",\"sample_rate\":" + std::to_string(device.sample_rate());
        json += ",\"dropped_samples\":" + std::to_string(device.dropped_samples());
        json += ",\"layout\":" + SFT::Audio::to_json(SFT::Audio::describe_layout(device.layout()));
        json += ",\"component\":" + SFT::Audio::to_json(device.describe());
        json += ",\"source\":" + SFT::Audio::to_json(device.source()->inspect()) + "}";
        return copy_string_out(json, buffer, capacity, out_length);
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_devices_json(SturdyBool capture, char *buffer, size_t capacity, size_t *out_length) {
    return guarded([&]() -> SturdyResult {
        const std::vector<SFT::Audio::AudioDeviceInfo> devices = capture != 0 ? SFT::Audio::enumerate_capture_devices() : SFT::Audio::enumerate_playback_devices();
        std::string json = "[";
        for (size_t i = 0; i < devices.size(); ++i) {
            const SFT::Audio::AudioDeviceInfo &d = devices[i];
            json += (i != 0 ? "," : "");
            json += "{\"name\":" + SFT::Audio::json_quote(d.name.cpp_string_view());
            json += std::string{",\"is_default\":"} + (d.is_default ? "true" : "false");
            json += ",\"max_channels\":" + std::to_string(d.max_channels) + ",\"sample_rates\":[";
            for (size_t r = 0; r < d.sample_rates.size(); ++r) {
                json += (r != 0 ? "," : "") + std::to_string(d.sample_rates[r]);
            }
            json += "]}";
        }
        json += ']';
        return copy_string_out(json, buffer, capacity, out_length);
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_effect_catalog_json(char *buffer, size_t capacity, size_t *out_length) {
    return guarded([&]() -> SturdyResult {
        std::string json = "[";
        bool first = true;
        for (const SFT::Audio::EffectKind kind : SFT::Audio::all_effect_kinds()) {
            json += (first ? "" : ",") + SFT::Audio::to_json(SFT::Audio::describe_effect_kind(kind));
            first = false;
        }
        json += ']';
        return copy_string_out(json, buffer, capacity, out_length);
    });
}

} // extern "C"

namespace {

    using SFT::Audio::ParameterCurve;

    /// The curve a caller described (the identity over [0, 1] when none), or a reason it is not usable.
    [[nodiscard]] SturdyResult read_curve(const SturdyAudioCurve *curve, ParameterCurve *out) noexcept {
        if (curve == nullptr) {
            *out = ParameterCurve{};
            return STURDY_OK;
        }
        if (curve->struct_size < sizeof(SturdyAudioCurve)) {
            return set_error(STURDY_ERROR_UNSUPPORTED_STRUCT_SIZE, "SturdyAudioCurve::struct_size is too small");
        }
        if (curve->point_count == 0 || curve->points == nullptr) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, "a curve needs at least one point");
        }
        std::vector<ParameterCurve::Point> points;
        for (uint32_t i = 0; i < curve->point_count; ++i) {
            points.push_back({curve->points[i * 2], curve->points[i * 2 + 1]});
        }
        ParameterCurve::Interpolation shape = ParameterCurve::Interpolation::Linear;
        switch (curve->shape) {
            case STURDY_AUDIO_CURVE_LINEAR: break;
            case STURDY_AUDIO_CURVE_SMOOTH: shape = ParameterCurve::Interpolation::Smooth; break;
            case STURDY_AUDIO_CURVE_STEP: shape = ParameterCurve::Interpolation::Step; break;
            case STURDY_AUDIO_CURVE_LOGARITHMIC: shape = ParameterCurve::Interpolation::Logarithmic; break;
            default: return set_error(STURDY_ERROR_INVALID_ARGUMENT, "unknown SturdyAudioCurveShape");
        }
        *out = ParameterCurve::through(std::move(points), shape);
        return STURDY_OK;
    }

    [[nodiscard]] SturdyResult graph_of(SturdyAudioGraph graph, GraphBox **out) noexcept { return g_graphs.get(graph.token, out); }

    /// Takes an effect out of its handle (the handle is used up).
    [[nodiscard]] SturdyResult take_effect(SturdyAudioEffect handle, std::unique_ptr<SFT::Audio::AudioEffect> *out) {
        EffectBox *box = nullptr;
        if (const SturdyResult result = g_effects.get(handle.token, &box); result != STURDY_OK) {
            return result;
        }
        *out = std::move(box->effect);
        return g_effects.release(handle.token);
    }

    [[nodiscard]] SturdyResult finish_node(SFT::Audio::NodeId id, SturdyAudioNode *out_node, const char *what) {
        if (id == SFT::Audio::no_node) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, what);
        }
        if (out_node != nullptr) *out_node = id;
        return STURDY_OK;
    }

    [[nodiscard]] SturdyResult parameters_of(SturdyAudioParameters handle, ParametersBox **out) noexcept { return g_parameters.get(handle.token, out); }

    [[nodiscard]] SturdyResult finish_binding(SFT::Audio::BindingId id, uint32_t *out_binding) {
        if (id == 0) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, "the binding could not be made (unknown parameter, bus, graph parameter or voice)");
        }
        if (out_binding != nullptr) *out_binding = id;
        return STURDY_OK;
    }

} // namespace

extern "C" {

SturdyResult STURDY_ABI_CALL sturdy_audio_effect_create_custom(const char *name, const SturdyAudioEffectCallbacks *callbacks, const SturdyAudioParameterDesc *parameters,
                                                               uint32_t parameter_count, SturdyAudioEffect *out_effect) {
    return guarded([&]() -> SturdyResult {
        if (callbacks == nullptr || out_effect == nullptr || (parameter_count != 0 && parameters == nullptr)) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, "callbacks and out_effect must not be null");
        }
        if (callbacks->struct_size < sizeof(SturdyAudioEffectCallbacks)) {
            return set_error(STURDY_ERROR_UNSUPPORTED_STRUCT_SIZE, "SturdyAudioEffectCallbacks::struct_size is too small");
        }
        if (callbacks->process == nullptr) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, "an effect needs a process callback");
        }
        SFT::Audio::ForeignEffectCallbacks table;
        table.user = callbacks->user_data;
        table.prepare = callbacks->prepare;
        table.process = callbacks->process;
        table.process_keyed = callbacks->process_keyed;
        table.accepts_sidechain = callbacks->accepts_sidechain != 0 && callbacks->process_keyed != nullptr;
        table.reset = callbacks->reset;
        table.set_parameter = callbacks->set_parameter;
        table.latency_frames = callbacks->latency_frames;
        table.tail_frames = callbacks->tail_frames;
        table.destroy = callbacks->destroy;
        std::vector<SFT::Audio::ForeignParameter> described;
        for (uint32_t i = 0; i < parameter_count; ++i) {
            SFT::Audio::ForeignParameter p;
            p.name = SFT::UString::from_c_str(parameters[i].name != nullptr ? parameters[i].name : "parameter");
            p.unit = SFT::UString::from_c_str(parameters[i].unit != nullptr ? parameters[i].unit : "");
            p.minimum = parameters[i].minimum;
            p.maximum = parameters[i].maximum;
            p.default_value = parameters[i].default_value;
            p.logarithmic = parameters[i].logarithmic != 0;
            described.push_back(std::move(p));
        }
        auto box = std::make_unique<EffectBox>();
        box->effect = std::make_unique<SFT::Audio::ForeignEffect>(SFT::UString::from_c_str(name != nullptr ? name : ""), table, std::move(described));
        out_effect->token = g_effects.add(std::move(box));
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_effect_create(const char *kind, const char *const *names, const float *values, uint32_t count, SturdyAudioEffect *out_effect) {
    return guarded([&]() -> SturdyResult {
        if (kind == nullptr || out_effect == nullptr || (count != 0 && (names == nullptr || values == nullptr))) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, "kind and out_effect must not be null");
        }
        std::optional<SFT::Audio::EffectKind> found;
        for (const SFT::Audio::EffectKind candidate : SFT::Audio::all_effect_kinds()) {
            if (SFT::Audio::effect_kind_token(candidate) == std::string_view{kind}) found = candidate;
        }
        if (!found) {
            return set_error(STURDY_ERROR_NOT_AVAILABLE, "unknown effect kind");
        }
        SFT::Audio::EffectSpec spec(*found);
        for (uint32_t i = 0; i < count; ++i) spec.set(SFT::ustr{names[i]}, values[i]);
        auto made = SFT::Audio::make_effect(spec);
        if (!made) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, made.error().cpp_string_view());
        }
        auto box = std::make_unique<EffectBox>();
        box->effect = std::move(*made);
        out_effect->token = g_effects.add(std::move(box));
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_effect_release(SturdyAudioEffect effect) {
    return guarded([&]() -> SturdyResult { return g_effects.release(effect.token); });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_bus_add_effect(SturdyEngine engine, SturdyAudioBus bus, SturdyAudioEffect effect) {
    return guarded([&]() -> SturdyResult {
        SFT::Engine::AudioWorld *audio = nullptr;
        if (const SturdyResult result = resolve_audio(engine, &audio); result != STURDY_OK) {
            return result;
        }
        std::unique_ptr<SFT::Audio::AudioEffect> taken;
        if (const SturdyResult result = take_effect(effect, &taken); result != STURDY_OK) {
            return result;
        }
        audio->engine()->add_effect(bus.id, std::move(taken));
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_voice_add_effect(SturdyEngine engine, SturdyVoice voice, SturdyAudioEffect effect) {
    return guarded([&]() -> SturdyResult {
        SFT::Engine::AudioWorld *audio = nullptr;
        if (const SturdyResult result = resolve_audio(engine, &audio); result != STURDY_OK) {
            return result;
        }
        VoiceBox *voice_box = nullptr;
        if (const SturdyResult result = g_voices.get(voice.token, &voice_box); result != STURDY_OK) {
            return result;
        }
        std::unique_ptr<SFT::Audio::AudioEffect> taken;
        if (const SturdyResult result = take_effect(effect, &taken); result != STURDY_OK) {
            return result;
        }
        if (!audio->engine()->add_voice_effect(voice_box->handle.voice(), std::move(taken))) {
            return set_error(STURDY_ERROR_NOT_AVAILABLE, "the voice has finished (or the engine's command queue is full)");
        }
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_source_create_custom(const SturdyAudioSourceCallbacks *callbacks, SturdyAudioSource *out_source) {
    return guarded([&]() -> SturdyResult {
        if (callbacks == nullptr || out_source == nullptr) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, "callbacks and out_source must not be null");
        }
        if (callbacks->struct_size < sizeof(SturdyAudioSourceCallbacks)) {
            return set_error(STURDY_ERROR_UNSUPPORTED_STRUCT_SIZE, "SturdyAudioSourceCallbacks::struct_size is too small");
        }
        if (callbacks->read == nullptr || callbacks->channels == 0 || callbacks->channels > SFT::Audio::max_source_channels || callbacks->sample_rate == 0 ||
            callbacks->sample_rate > SFT::Audio::max_sample_rate) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, "a source needs a read callback, 1..256 channels and a sample rate of 1..384000 Hz");
        }
        SFT::Audio::ForeignSourceCallbacks table;
        table.user = callbacks->user_data;
        table.channels = callbacks->channels;
        table.sample_rate = callbacks->sample_rate;
        table.read = callbacks->read;
        table.live = callbacks->live != 0;
        table.finished = callbacks->finished; // both return a byte (SturdyBool is uint8_t)
        table.destroy = callbacks->destroy;
        auto box = std::make_unique<SourceBox>();
        box->source = std::make_shared<SFT::Audio::ForeignSource>(table);
        out_source->token = g_audio_sources.add(std::move(box));
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_source_release(SturdyAudioSource source) {
    return guarded([&]() -> SturdyResult { return g_audio_sources.release(source.token); });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_source_play(SturdyEngine engine, SturdyAudioSource source, SturdyAudioBus bus, const SturdyPlayOptions *options,
                                                      SturdyVoice *out_voice) {
    return guarded([&]() -> SturdyResult {
        if (const SturdyResult result = check_options(options); result != STURDY_OK) {
            return result;
        }
        SFT::Engine::AudioWorld *audio = nullptr;
        if (const SturdyResult result = resolve_audio(engine, &audio); result != STURDY_OK) {
            return result;
        }
        SourceBox *box = nullptr;
        if (const SturdyResult result = g_audio_sources.get(source.token, &box); result != STURDY_OK) {
            return result;
        }
        SFT::Audio::PlayParams params = to_params(options);
        params.source = box->source;
        params.bus = bus.id;
        return hand_out_voice(audio->sounds()->play(std::move(params)), out_voice);
    });
}

} // extern "C"

namespace {
    [[nodiscard]] SturdyResult make_patch_source(SturdyEngine engine, const char *json, const std::function<std::shared_ptr<const SFT::Audio::SampleBuffer>(const SFT::UString &)> &resolve,
                                                 char *error_buffer, size_t capacity, size_t *out_length, SturdyAudioSource *out_source) {
        SFT::Engine::AudioWorld *audio = nullptr;
        if (const SturdyResult result = resolve_audio(engine, &audio); result != STURDY_OK) {
            return result;
        }
        if (json == nullptr || out_source == nullptr) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, "json and out_source must not be null");
        }
        const SFT::UString text = SFT::UString::from_c_str(json);
        auto patch = SFT::Audio::load_patch_json(SFT::ustr{text}, resolve);
        if (!patch) {
            const std::string message{patch.error().cpp_string_view()};
            (void)copy_string_out(message, error_buffer, capacity, out_length);
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, message);
        }
        if (out_length != nullptr) *out_length = 0;
        if (error_buffer != nullptr && capacity > 0) error_buffer[0] = '\0';
        auto box = std::make_unique<SourceBox>();
        box->source = std::make_shared<SFT::Audio::PatchSource>(*patch, audio->engine()->config().sample_rate);
        out_source->token = g_audio_sources.add(std::move(box));
        return STURDY_OK;
    }
} // namespace

extern "C" {

SturdyResult STURDY_ABI_CALL sturdy_audio_patch_create(SturdyEngine engine, const char *json, char *error_buffer, size_t capacity, size_t *out_length,
                                                       SturdyAudioSource *out_source) {
    return guarded([&]() -> SturdyResult { return make_patch_source(engine, json, {}, error_buffer, capacity, out_length, out_source); });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_patch_create_with_sounds(SturdyEngine engine, const char *json, const char *const *names, const SturdySound *sounds,
                                                                   uint32_t sound_count, char *error_buffer, size_t capacity, size_t *out_length, SturdyAudioSource *out_source) {
    return guarded([&]() -> SturdyResult {
        if (sound_count != 0 && (names == nullptr || sounds == nullptr)) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, "names and sounds must not be null");
        }
        std::map<std::string, std::shared_ptr<const SFT::Audio::SampleBuffer>> found;
        for (uint32_t i = 0; i < sound_count; ++i) {
            SoundBox *box = nullptr;
            if (const SturdyResult result = g_sounds.get(sounds[i].token, &box); result != STURDY_OK) {
                return result;
            }
            if (names[i] != nullptr) found[names[i]] = box->buffer;
        }
        return make_patch_source(
            engine, json,
            [&](const SFT::UString &name) -> std::shared_ptr<const SFT::Audio::SampleBuffer> {
                const auto it = found.find(std::string{name.cpp_string_view()});
                return it != found.end() ? it->second : nullptr;
            },
            error_buffer, capacity, out_length, out_source);
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_source_set_parameter(SturdyAudioSource source, const char *name, float value) {
    return guarded([&]() -> SturdyResult {
        SourceBox *box = nullptr;
        if (const SturdyResult result = g_audio_sources.get(source.token, &box); result != STURDY_OK) {
            return result;
        }
        if (name == nullptr) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, "name must not be null");
        }
        if (auto *patch = dynamic_cast<SFT::Audio::PatchSource *>(box->source.get())) {
            if (patch->set_param(SFT::ustr{name}, value)) return STURDY_OK;
        } else if (auto *graph = dynamic_cast<SFT::Audio::GraphSource *>(box->source.get())) {
            if (graph->set_parameter(SFT::ustr{name}, value)) return STURDY_OK;
        } else {
            return set_error(STURDY_ERROR_NOT_AVAILABLE, "this source has no named parameters (only patches and graphs do)");
        }
        return set_error(STURDY_ERROR_INVALID_ARGUMENT, "no such parameter");
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_source_describe_json(SturdyAudioSource source, char *buffer, size_t capacity, size_t *out_length) {
    return guarded([&]() -> SturdyResult {
        SourceBox *box = nullptr;
        if (const SturdyResult result = g_audio_sources.get(source.token, &box); result != STURDY_OK) {
            return result;
        }
        return copy_string_out(SFT::Audio::to_json(box->source->inspect()), buffer, capacity, out_length);
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_graph_create(SturdyAudioGraph *out_graph) {
    return guarded([&]() -> SturdyResult {
        if (out_graph == nullptr) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, "out_graph must not be null");
        }
        auto box = std::make_unique<GraphBox>();
        box->graph = std::make_shared<SFT::Audio::DspGraph>();
        out_graph->token = g_graphs.add(std::move(box));
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_graph_release(SturdyAudioGraph graph) {
    return guarded([&]() -> SturdyResult { return g_graphs.release(graph.token); });
}

#define STURDY_GRAPH_NODE_BODY(...)                                                          \
    return guarded([&]() -> SturdyResult {                                                   \
        GraphBox *box = nullptr;                                                             \
        if (const SturdyResult result = graph_of(graph, &box); result != STURDY_OK) {        \
            return result;                                                                   \
        }                                                                                    \
        const SFT::Audio::NodeId id = __VA_ARGS__;                                           \
        return finish_node(id, out_node, "the node could not be added (invalid arguments)"); \
    })

SturdyResult STURDY_ABI_CALL sturdy_audio_graph_add_input(SturdyAudioGraph graph, uint32_t channels, const char *name, SturdyAudioNode *out_node) {
    STURDY_GRAPH_NODE_BODY(box->graph->add_input(channels, SFT::UString::from_c_str(name != nullptr ? name : "input")));
}

SturdyResult STURDY_ABI_CALL sturdy_audio_graph_add_output(SturdyAudioGraph graph, uint32_t channels, const char *name, SturdyAudioNode *out_node) {
    STURDY_GRAPH_NODE_BODY(box->graph->add_output(channels, SFT::UString::from_c_str(name != nullptr ? name : "output")));
}

SturdyResult STURDY_ABI_CALL sturdy_audio_graph_add_effect(SturdyAudioGraph graph, SturdyAudioEffect effect, uint32_t channels, const char *name, SturdyAudioNode *out_node) {
    return guarded([&]() -> SturdyResult {
        GraphBox *box = nullptr;
        if (const SturdyResult result = graph_of(graph, &box); result != STURDY_OK) {
            return result;
        }
        std::unique_ptr<SFT::Audio::AudioEffect> taken;
        if (const SturdyResult result = take_effect(effect, &taken); result != STURDY_OK) {
            return result;
        }
        return finish_node(box->graph->add_effect(std::move(taken), channels, SFT::UString::from_c_str(name != nullptr ? name : "")), out_node, "the effect could not be added");
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_graph_add_source(SturdyAudioGraph graph, SturdyAudioSource source, const char *name, SturdyAudioNode *out_node) {
    return guarded([&]() -> SturdyResult {
        GraphBox *box = nullptr;
        if (const SturdyResult result = graph_of(graph, &box); result != STURDY_OK) {
            return result;
        }
        SourceBox *source_box = nullptr;
        if (const SturdyResult result = g_audio_sources.get(source.token, &source_box); result != STURDY_OK) {
            return result;
        }
        return finish_node(box->graph->add_source(source_box->source, SFT::UString::from_c_str(name != nullptr ? name : "")), out_node, "the source could not be added");
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_graph_add_stream(SturdyAudioGraph graph, SturdyAudioStream stream, const char *name, SturdyAudioNode *out_node) {
    return guarded([&]() -> SturdyResult {
        GraphBox *box = nullptr;
        if (const SturdyResult result = graph_of(graph, &box); result != STURDY_OK) {
            return result;
        }
        StreamBox *stream_box = nullptr;
        if (const SturdyResult result = g_streams.get(stream.token, &stream_box); result != STURDY_OK) {
            return result;
        }
        return finish_node(box->graph->add_source(stream_box->source, SFT::UString::from_c_str(name != nullptr ? name : "stream")), out_node, "the stream could not be added");
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_graph_add_mixer(SturdyAudioGraph graph, uint32_t channels, const char *name, SturdyAudioNode *out_node) {
    STURDY_GRAPH_NODE_BODY(box->graph->add_mixer(channels, SFT::UString::from_c_str(name != nullptr ? name : "mixer")));
}

SturdyResult STURDY_ABI_CALL sturdy_audio_graph_add_matrix(SturdyAudioGraph graph, uint32_t inputs, uint32_t outputs, const float *gains, const char *name,
                                                           SturdyAudioNode *out_node) {
    if (gains == nullptr) {
        return set_error(STURDY_ERROR_INVALID_ARGUMENT, "gains must not be null");
    }
    STURDY_GRAPH_NODE_BODY(box->graph->add_matrix(inputs, outputs, std::span<const float>(gains, static_cast<size_t>(inputs) * outputs),
                                                  SFT::UString::from_c_str(name != nullptr ? name : "matrix")));
}

SturdyResult STURDY_ABI_CALL sturdy_audio_graph_add_delay(SturdyAudioGraph graph, uint32_t channels, float max_seconds, float seconds, float feedback, float mix,
                                                          const char *name, SturdyAudioNode *out_node) {
    STURDY_GRAPH_NODE_BODY(box->graph->add_delay(channels, max_seconds, seconds, feedback, mix, SFT::UString::from_c_str(name != nullptr ? name : "delay")));
}

SturdyResult STURDY_ABI_CALL sturdy_audio_graph_add_feedback(SturdyAudioGraph graph, uint32_t channels, const char *name, SturdyAudioNode *out_node) {
    STURDY_GRAPH_NODE_BODY(box->graph->add_feedback(channels, SFT::UString::from_c_str(name != nullptr ? name : "feedback")));
}

SturdyResult STURDY_ABI_CALL sturdy_audio_graph_add_ducker(SturdyAudioGraph graph, uint32_t channels, float threshold_db, float depth_db, float attack_ms, float release_ms,
                                                           const char *name, SturdyAudioNode *out_node) {
    STURDY_GRAPH_NODE_BODY(box->graph->add_ducker(channels, threshold_db, depth_db, attack_ms, release_ms, SFT::UString::from_c_str(name != nullptr ? name : "ducker")));
}

#undef STURDY_GRAPH_NODE_BODY

SturdyResult STURDY_ABI_CALL sturdy_audio_graph_connect(SturdyAudioGraph graph, SturdyAudioNode from, SturdyAudioNode to, uint32_t port, float gain) {
    return guarded([&]() -> SturdyResult {
        GraphBox *box = nullptr;
        if (const SturdyResult result = graph_of(graph, &box); result != STURDY_OK) {
            return result;
        }
        if (!box->graph->connect(from, to, port, gain)) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, "those nodes cannot be connected (unknown node, an output as a source, an input or source as a target, or a port the target does not have)");
        }
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_graph_disconnect(SturdyAudioGraph graph, SturdyAudioNode from, SturdyAudioNode to, uint32_t port) {
    return guarded([&]() -> SturdyResult {
        GraphBox *box = nullptr;
        if (const SturdyResult result = graph_of(graph, &box); result != STURDY_OK) {
            return result;
        }
        return box->graph->disconnect(from, to, port) ? STURDY_OK : set_error(STURDY_ERROR_INVALID_ARGUMENT, "those nodes are not connected");
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_graph_compile(SturdyAudioGraph graph, char *error_buffer, size_t capacity, size_t *out_length) {
    return guarded([&]() -> SturdyResult {
        GraphBox *box = nullptr;
        if (const SturdyResult result = graph_of(graph, &box); result != STURDY_OK) {
            return result;
        }
        std::string error;
        if (box->graph->compile(&error)) {
            if (out_length != nullptr) *out_length = 0;
            if (error_buffer != nullptr && capacity > 0) error_buffer[0] = '\0';
            return STURDY_OK;
        }
        (void)copy_string_out(error, error_buffer, capacity, out_length);
        return set_error(STURDY_ERROR_INVALID_ARGUMENT, error);
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_graph_set_parameter(SturdyAudioGraph graph, const char *name, float value) {
    return guarded([&]() -> SturdyResult {
        GraphBox *box = nullptr;
        if (const SturdyResult result = graph_of(graph, &box); result != STURDY_OK) {
            return result;
        }
        if (name == nullptr || !box->graph->set_parameter(SFT::ustr{name}, value)) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, "no such graph parameter (compile the graph first; names are node.parameter)");
        }
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_graph_as_effect(SturdyAudioGraph graph, const char *name, SturdyAudioEffect *out_effect) {
    return guarded([&]() -> SturdyResult {
        GraphBox *box = nullptr;
        if (const SturdyResult result = graph_of(graph, &box); result != STURDY_OK) {
            return result;
        }
        if (out_effect == nullptr) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, "out_effect must not be null");
        }
        if (!box->graph->compiled()) {
            return set_error(STURDY_ERROR_NOT_AVAILABLE, "compile the graph first");
        }
        auto effect = std::make_unique<EffectBox>();
        effect->effect = std::make_unique<SFT::Audio::GraphEffect>(box->graph, SFT::UString::from_c_str(name != nullptr && *name != '\0' ? name : "Graph"));
        out_effect->token = g_effects.add(std::move(effect));
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_graph_as_source(SturdyEngine engine, SturdyAudioGraph graph, SturdyAudioSource *out_source) {
    return guarded([&]() -> SturdyResult {
        SFT::Engine::AudioWorld *audio = nullptr;
        if (const SturdyResult result = resolve_audio(engine, &audio); result != STURDY_OK) {
            return result;
        }
        GraphBox *box = nullptr;
        if (const SturdyResult result = graph_of(graph, &box); result != STURDY_OK) {
            return result;
        }
        if (out_source == nullptr) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, "out_source must not be null");
        }
        if (!box->graph->compiled() || box->graph->output_count() == 0) {
            return set_error(STURDY_ERROR_NOT_AVAILABLE, "compile the graph first, and give it an output");
        }
        const SFT::Audio::AudioEngineConfig &config = audio->engine()->config();
        auto source = std::make_unique<SourceBox>();
        source->source = std::make_shared<SFT::Audio::GraphSource>(box->graph, config.sample_rate, config.block_frames);
        out_source->token = g_audio_sources.add(std::move(source));
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_graph_describe_json(SturdyAudioGraph graph, char *buffer, size_t capacity, size_t *out_length) {
    return guarded([&]() -> SturdyResult {
        GraphBox *box = nullptr;
        if (const SturdyResult result = graph_of(graph, &box); result != STURDY_OK) {
            return result;
        }
        return copy_string_out(SFT::Audio::to_json(box->graph->describe()), buffer, capacity, out_length);
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_parameters_create(SturdyEngine engine, SturdyAudioParameters *out_parameters) {
    return guarded([&]() -> SturdyResult {
        SFT::Engine::AudioWorld *audio = nullptr;
        if (const SturdyResult result = resolve_audio(engine, &audio); result != STURDY_OK) {
            return result;
        }
        if (out_parameters == nullptr) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, "out_parameters must not be null");
        }
        auto box = std::make_unique<ParametersBox>();
        box->parameters = std::make_unique<SFT::Audio::GameParameters>(audio->engine());
        out_parameters->token = g_parameters.add(std::move(box));
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_parameters_release(SturdyAudioParameters parameters) {
    return guarded([&]() -> SturdyResult { return g_parameters.release(parameters.token); });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_parameters_define(SturdyAudioParameters parameters, const char *name, float minimum, float maximum, float default_value,
                                                            uint32_t *out_id) {
    return guarded([&]() -> SturdyResult {
        ParametersBox *box = nullptr;
        if (const SturdyResult result = parameters_of(parameters, &box); result != STURDY_OK) {
            return result;
        }
        if (name == nullptr || *name == '\0') {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, "a parameter needs a name");
        }
        const SFT::Audio::GameParameterId id = box->parameters->define(SFT::UString::from_c_str(name), minimum, maximum, default_value);
        if (id == SFT::Audio::no_game_parameter) {
            return set_error(STURDY_ERROR_OUT_OF_RANGE, "too many parameters");
        }
        if (out_id != nullptr) *out_id = id;
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_parameters_set(SturdyAudioParameters parameters, uint32_t id, float value) {
    return guarded([&]() -> SturdyResult {
        ParametersBox *box = nullptr;
        if (const SturdyResult result = parameters_of(parameters, &box); result != STURDY_OK) {
            return result;
        }
        return box->parameters->set(id, value) ? STURDY_OK : set_error(STURDY_ERROR_INVALID_ARGUMENT, "unknown parameter id, or a non-finite value");
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_parameters_set_named(SturdyAudioParameters parameters, const char *name, float value) {
    return guarded([&]() -> SturdyResult {
        ParametersBox *box = nullptr;
        if (const SturdyResult result = parameters_of(parameters, &box); result != STURDY_OK) {
            return result;
        }
        return name != nullptr && box->parameters->set(SFT::ustr{name}, value) ? STURDY_OK : set_error(STURDY_ERROR_INVALID_ARGUMENT, "unknown parameter name, or a non-finite value");
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_parameters_get(SturdyAudioParameters parameters, uint32_t id, float *out_value) {
    return guarded([&]() -> SturdyResult {
        ParametersBox *box = nullptr;
        if (const SturdyResult result = parameters_of(parameters, &box); result != STURDY_OK) {
            return result;
        }
        if (out_value == nullptr) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, "out_value must not be null");
        }
        *out_value = box->parameters->get(id);
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_parameters_bind_bus_volume(SturdyAudioParameters parameters, uint32_t id, SturdyAudioBus bus, const SturdyAudioCurve *curve,
                                                                     float smoothing_seconds, uint32_t *out_binding) {
    return guarded([&]() -> SturdyResult {
        ParametersBox *box = nullptr;
        if (const SturdyResult result = parameters_of(parameters, &box); result != STURDY_OK) {
            return result;
        }
        ParameterCurve mapped;
        if (const SturdyResult result = read_curve(curve, &mapped); result != STURDY_OK) {
            return result;
        }
        return finish_binding(box->parameters->bind_bus_volume(id, bus.id, std::move(mapped), smoothing_seconds), out_binding);
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_parameters_bind_bus_effect(SturdyAudioParameters parameters, uint32_t id, SturdyAudioBus bus, uint32_t effect_index,
                                                                     const char *effect_parameter, const SturdyAudioCurve *curve, float smoothing_seconds,
                                                                     uint32_t *out_binding) {
    return guarded([&]() -> SturdyResult {
        ParametersBox *box = nullptr;
        if (const SturdyResult result = parameters_of(parameters, &box); result != STURDY_OK) {
            return result;
        }
        ParameterCurve mapped;
        if (const SturdyResult result = read_curve(curve, &mapped); result != STURDY_OK) {
            return result;
        }
        if (effect_parameter == nullptr) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, "effect_parameter must not be null");
        }
        return finish_binding(box->parameters->bind_bus_effect(id, bus.id, effect_index, SFT::UString::from_c_str(effect_parameter), std::move(mapped), smoothing_seconds),
                              out_binding);
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_parameters_bind_voice_volume(SturdyAudioParameters parameters, uint32_t id, SturdyVoice voice, const SturdyAudioCurve *curve,
                                                                       float smoothing_seconds, uint32_t *out_binding) {
    return guarded([&]() -> SturdyResult {
        ParametersBox *box = nullptr;
        if (const SturdyResult result = parameters_of(parameters, &box); result != STURDY_OK) {
            return result;
        }
        VoiceBox *voice_box = nullptr;
        if (const SturdyResult result = g_voices.get(voice.token, &voice_box); result != STURDY_OK) {
            return result;
        }
        ParameterCurve mapped;
        if (const SturdyResult result = read_curve(curve, &mapped); result != STURDY_OK) {
            return result;
        }
        return finish_binding(box->parameters->bind_voice_volume(id, voice_box->handle.voice(), std::move(mapped), smoothing_seconds), out_binding);
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_parameters_bind_voice_pitch(SturdyAudioParameters parameters, uint32_t id, SturdyVoice voice, const SturdyAudioCurve *curve,
                                                                      float smoothing_seconds, uint32_t *out_binding) {
    return guarded([&]() -> SturdyResult {
        ParametersBox *box = nullptr;
        if (const SturdyResult result = parameters_of(parameters, &box); result != STURDY_OK) {
            return result;
        }
        VoiceBox *voice_box = nullptr;
        if (const SturdyResult result = g_voices.get(voice.token, &voice_box); result != STURDY_OK) {
            return result;
        }
        ParameterCurve mapped;
        if (const SturdyResult result = read_curve(curve, &mapped); result != STURDY_OK) {
            return result;
        }
        return finish_binding(box->parameters->bind_voice_pitch(id, voice_box->handle.voice(), std::move(mapped), smoothing_seconds), out_binding);
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_parameters_bind_graph(SturdyAudioParameters parameters, uint32_t id, SturdyAudioGraph graph, const char *graph_parameter,
                                                                const SturdyAudioCurve *curve, float smoothing_seconds, uint32_t *out_binding) {
    return guarded([&]() -> SturdyResult {
        ParametersBox *box = nullptr;
        if (const SturdyResult result = parameters_of(parameters, &box); result != STURDY_OK) {
            return result;
        }
        GraphBox *graph_box = nullptr;
        if (const SturdyResult result = graph_of(graph, &graph_box); result != STURDY_OK) {
            return result;
        }
        ParameterCurve mapped;
        if (const SturdyResult result = read_curve(curve, &mapped); result != STURDY_OK) {
            return result;
        }
        if (graph_parameter == nullptr) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, "graph_parameter must not be null");
        }
        return finish_binding(box->parameters->bind_graph(id, graph_box->graph, SFT::UString::from_c_str(graph_parameter), std::move(mapped), smoothing_seconds), out_binding);
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_parameters_bind_callback(SturdyAudioParameters parameters, uint32_t id, SturdyAudioParameterCallback callback, void *user_data,
                                                                   const SturdyAudioCurve *curve, float smoothing_seconds, uint32_t *out_binding) {
    return guarded([&]() -> SturdyResult {
        ParametersBox *box = nullptr;
        if (const SturdyResult result = parameters_of(parameters, &box); result != STURDY_OK) {
            return result;
        }
        if (callback == nullptr) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, "callback must not be null");
        }
        ParameterCurve mapped;
        if (const SturdyResult result = read_curve(curve, &mapped); result != STURDY_OK) {
            return result;
        }
        return finish_binding(box->parameters->bind_callback(id, [callback, user_data](float v) { callback(user_data, v); }, std::move(mapped), smoothing_seconds),
                              out_binding);
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_parameters_unbind(SturdyAudioParameters parameters, uint32_t binding) {
    return guarded([&]() -> SturdyResult {
        ParametersBox *box = nullptr;
        if (const SturdyResult result = parameters_of(parameters, &box); result != STURDY_OK) {
            return result;
        }
        return box->parameters->unbind(binding) ? STURDY_OK : set_error(STURDY_ERROR_INVALID_ARGUMENT, "no such binding");
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_parameters_update(SturdyAudioParameters parameters, float dt) {
    return guarded([&]() -> SturdyResult {
        ParametersBox *box = nullptr;
        if (const SturdyResult result = parameters_of(parameters, &box); result != STURDY_OK) {
            return result;
        }
        box->parameters->update(dt);
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_parameters_describe_json(SturdyAudioParameters parameters, char *buffer, size_t capacity, size_t *out_length) {
    return guarded([&]() -> SturdyResult {
        ParametersBox *box = nullptr;
        if (const SturdyResult result = parameters_of(parameters, &box); result != STURDY_OK) {
            return result;
        }
        std::string json = "[";
        bool first = true;
        for (const SFT::Audio::GameParameterInfo &info : box->parameters->describe()) {
            json += (first ? "" : ",") + SFT::Audio::to_json(info);
            first = false;
        }
        json += ']';
        return copy_string_out(json, buffer, capacity, out_length);
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_bus_master(SturdyEngine engine, uint32_t output, SturdyAudioBus *out_bus) {
    return guarded([&]() -> SturdyResult {
        if (out_bus == nullptr) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, "out_bus must not be null");
        }
        SFT::Engine::AudioWorld *audio = nullptr;
        if (const SturdyResult result = resolve_audio(engine, &audio); result != STURDY_OK) {
            return result;
        }
        if (output >= audio->engine()->output_count()) {
            return set_error(STURDY_ERROR_OUT_OF_RANGE, "no such audio output");
        }
        out_bus->id = audio->engine()->master_bus(output);
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_bus_create(SturdyEngine engine, uint32_t output, const char *name, const SturdyAudioBus *parent, float volume,
                                                     SturdyAudioBus *out_bus) {
    return guarded([&]() -> SturdyResult {
        if (out_bus == nullptr) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, "out_bus must not be null");
        }
        SFT::Engine::AudioWorld *audio = nullptr;
        if (const SturdyResult result = resolve_audio(engine, &audio); result != STURDY_OK) {
            return result;
        }
        if (output >= audio->engine()->output_count()) {
            return set_error(STURDY_ERROR_OUT_OF_RANGE, "no such audio output");
        }
        const SFT::UString label = SFT::UString::from_c_str(name != nullptr ? name : "bus");
        const SFT::Audio::BusId id = audio->engine()->add_bus(output, label, parent != nullptr ? parent->id : SFT::Audio::no_bus, volume);
        if (id == SFT::Audio::no_bus) {
            return set_error(STURDY_ERROR_OUT_OF_RANGE, "the bus could not be created (unknown parent for that output, or too many buses)");
        }
        out_bus->id = id;
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_bus_set_volume(SturdyEngine engine, SturdyAudioBus bus, float volume) {
    return guarded([&]() -> SturdyResult {
        SFT::Engine::AudioWorld *audio = nullptr;
        if (const SturdyResult result = resolve_audio(engine, &audio); result != STURDY_OK) {
            return result;
        }
        audio->engine()->set_bus_volume(bus.id, volume);
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_bus_set_muted(SturdyEngine engine, SturdyAudioBus bus, SturdyBool muted) {
    return guarded([&]() -> SturdyResult {
        SFT::Engine::AudioWorld *audio = nullptr;
        if (const SturdyResult result = resolve_audio(engine, &audio); result != STURDY_OK) {
            return result;
        }
        audio->engine()->set_bus_muted(bus.id, muted != 0);
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_bus_levels(SturdyEngine engine, SturdyAudioBus bus, float *out_peak, float *out_rms) {
    return guarded([&]() -> SturdyResult {
        SFT::Engine::AudioWorld *audio = nullptr;
        if (const SturdyResult result = resolve_audio(engine, &audio); result != STURDY_OK) {
            return result;
        }
        const SFT::Audio::BusLevels levels = audio->engine()->bus_levels(bus.id);
        if (out_peak != nullptr) *out_peak = levels.peak;
        if (out_rms != nullptr) *out_rms = levels.rms;
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_stream_play_on_bus(SturdyEngine engine, SturdyAudioStream stream, SturdyAudioBus bus,
                                                             const SturdyPlayOptions *options, SturdyVoice *out_voice) {
    return guarded([&]() -> SturdyResult {
        if (const SturdyResult result = check_options(options); result != STURDY_OK) {
            return result;
        }
        SFT::Engine::AudioWorld *audio = nullptr;
        if (const SturdyResult result = resolve_audio(engine, &audio); result != STURDY_OK) {
            return result;
        }
        StreamBox *box = nullptr;
        if (const SturdyResult result = g_streams.get(stream.token, &box); result != STURDY_OK) {
            return result;
        }
        SFT::Audio::PlayParams params = to_params(options);
        params.source = box->source;
        params.bus = bus.id;
        return hand_out_voice(audio->sounds()->play(std::move(params)), out_voice);
    });
}

SturdyResult STURDY_ABI_CALL sturdy_sound_play_on_bus(SturdyEngine engine, SturdySound sound, SturdyAudioBus bus, const SturdyPlayOptions *options,
                                                      SturdyVoice *out_voice) {
    return guarded([&]() -> SturdyResult {
        if (const SturdyResult result = check_options(options); result != STURDY_OK) {
            return result;
        }
        SFT::Engine::AudioWorld *audio = nullptr;
        if (const SturdyResult result = resolve_audio(engine, &audio); result != STURDY_OK) {
            return result;
        }
        SoundBox *box = nullptr;
        if (const SturdyResult result = g_sounds.get(sound.token, &box); result != STURDY_OK) {
            return result;
        }
        SFT::Audio::PlayParams params = to_params(options);
        params.bus = bus.id;
        return hand_out_voice(audio->sounds()->play_buffer(box->buffer, std::move(params), {}, options != nullptr && options->loop != 0), out_voice);
    });
}

// ---- the acoustic scene as voxels, and physically based reverb ----------------------------------------------------------------------------

static SturdyResult materials_of(SturdyAudioMaterials handle, MaterialsBox **out) noexcept { return g_materials.get(handle.token, out); }
static SturdyResult grid_of(SturdyAudioVoxelGrid handle, VoxelGridBox **out) noexcept { return g_voxel_grids.get(handle.token, out); }
static SturdyResult scene_of(SturdyAudioVoxelScene handle, VoxelSceneBox **out) noexcept { return g_voxel_scenes.get(handle.token, out); }
static SturdyResult room_of(SturdyAudioRoomResponse handle, RoomBox **out) noexcept { return g_rooms.get(handle.token, out); }
static SturdyResult reverb_of(SturdyAudioPhysicalReverb handle, ReverbBox **out) noexcept { return g_reverbs.get(handle.token, out); }
static SturdyResult spectrum_of(SturdyAudioSpectrum handle, SpectrumBox **out) noexcept { return g_spectra.get(handle.token, out); }

/// The engine's reverb settings from the C struct (null: defaults).
static SturdyResult reverb_settings_from(const SturdyAudioReverbSettings *c, SFT::Audio::PhysicalReverbSettings &out) {
    out = {};
    if (c == nullptr) {
        return STURDY_OK;
    }
    if (c->struct_size < sizeof(SturdyAudioReverbSettings)) {
        return set_error(STURDY_ERROR_UNSUPPORTED_STRUCT_SIZE, "SturdyAudioReverbSettings::struct_size is too small (use sturdy_audio_reverb_settings_init)");
    }
    SFT::Audio::ReverbSolverSettings &s = out.solver;
    s.rays = c->rays;
    s.max_bounces = c->max_bounces;
    s.max_seconds = c->max_seconds;
    s.sample_rate = c->sample_rate;
    s.receiver_radius = c->receiver_radius;
    s.speed_of_sound = c->speed_of_sound;
    s.early_seconds = c->early_seconds;
    for (int i = 0; i < 3; ++i) s.air_absorption_db_per_meter[i] = c->air_absorption_db_per_meter[i];
    s.seed = c->seed;
    s.threads = c->threads;
    s.include_direct = c->include_direct != 0;
    s.output = c->output == 0 ? SFT::Audio::ReverbOutput::Mono : SFT::Audio::ReverbOutput::FirstOrderAmbisonic;
    out.listener_distance = c->listener_distance;
    out.source_offset = c->source_offset;
    out.min_interval_seconds = c->min_interval_seconds;
    out.fade_ms = c->fade_ms;
    if (s.rays == 0 || s.sample_rate < 8000 || s.sample_rate > 384000 || !(s.max_seconds > 0.0f) || s.max_seconds > 30.0f || !(s.receiver_radius > 0.0f) ||
        !(s.speed_of_sound > 50.0f)) {
        return set_error(STURDY_ERROR_INVALID_ARGUMENT, "reverb settings out of range (rays > 0, 8000 <= sample_rate <= 384000, 0 < max_seconds <= 30, positive radius and speed of sound)");
    }
    return STURDY_OK;
}

static void fill_room_parameters(const SFT::Audio::RoomAcousticParameters &p, SturdyAudioRoomParameters *out) {
    for (int i = 0; i < 3; ++i) out->rt60[i] = p.rt60[i];
    out->rt60_broadband = p.rt60_broadband;
    out->early_decay_time = p.early_decay_time;
    out->clarity_c80_db = p.clarity_c80;
    out->definition_d50 = p.definition_d50;
    out->total_energy = p.total_energy;
    out->mean_bounce_interval = p.mean_bounce_interval;
}

static SturdyResult copy_floats_out(const std::vector<float> &values, float *out, uint64_t capacity, uint64_t *out_count) {
    if (out_count != nullptr) *out_count = values.size();
    if (out == nullptr) return STURDY_OK;
    const uint64_t n = std::min<uint64_t>(capacity, values.size());
    std::copy(values.begin(), values.begin() + static_cast<std::ptrdiff_t>(n), out);
    return n < values.size() ? set_error(STURDY_ERROR_BUFFER_TOO_SMALL, "the supplied buffer is too small") : STURDY_OK;
}

SturdyResult STURDY_ABI_CALL sturdy_audio_materials_create(SturdyBool with_defaults, SturdyAudioMaterials *out_materials) {
    return guarded([&]() -> SturdyResult {
        if (out_materials == nullptr) return set_error(STURDY_ERROR_INVALID_ARGUMENT, "out_materials must not be null");
        auto box = std::make_unique<MaterialsBox>();
        box->table = std::make_shared<SFT::Audio::AcousticMaterialTable>(with_defaults != 0 ? SFT::Audio::AcousticMaterialTable::with_defaults() : SFT::Audio::AcousticMaterialTable{});
        out_materials->token = g_materials.add(std::move(box));
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_materials_release(SturdyAudioMaterials materials) {
    return guarded([&]() -> SturdyResult { return g_materials.release(materials.token); });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_materials_add(SturdyAudioMaterials materials, const char *name, const float *absorption, const float *transmission,
                                                        float scattering, uint32_t *out_id) {
    return guarded([&]() -> SturdyResult {
        MaterialsBox *box = nullptr;
        if (const SturdyResult result = materials_of(materials, &box); result != STURDY_OK) return result;
        if (name == nullptr || *name == '\0' || absorption == nullptr || transmission == nullptr) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, "a material needs a name, absorption[3] and transmission[3]");
        }
        SFT::Audio::AcousticMaterial material;
        material.name = SFT::UString::from_c_str(name);
        for (int i = 0; i < 3; ++i) {
            material.absorption[i] = std::clamp(absorption[i], 0.0f, 1.0f);
            material.transmission[i] = std::clamp(transmission[i], 0.0f, 1.0f);
        }
        material.scattering = std::clamp(scattering, 0.0f, 1.0f);
        const SFT::Audio::AcousticMaterialId id = box->table->add(std::move(material));
        if (out_id != nullptr) *out_id = id;
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_materials_find(SturdyAudioMaterials materials, const char *name, uint32_t *out_id) {
    return guarded([&]() -> SturdyResult {
        MaterialsBox *box = nullptr;
        if (const SturdyResult result = materials_of(materials, &box); result != STURDY_OK) return result;
        if (name == nullptr || out_id == nullptr) return set_error(STURDY_ERROR_INVALID_ARGUMENT, "name and out_id must not be null");
        const SFT::UString key = SFT::UString::from_c_str(name);
        const SFT::Audio::AcousticMaterialId id = box->table->find(key);
        if (id == SFT::Audio::no_acoustic_material) return set_error(STURDY_ERROR_OUT_OF_RANGE, "no material of that name");
        *out_id = id;
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_voxel_grid_create(float voxel_size, const float *origin, SturdyAudioVoxelGrid *out_grid) {
    return guarded([&]() -> SturdyResult {
        if (out_grid == nullptr) return set_error(STURDY_ERROR_INVALID_ARGUMENT, "out_grid must not be null");
        if (!(voxel_size > 1e-3f) || !std::isfinite(voxel_size)) return set_error(STURDY_ERROR_INVALID_ARGUMENT, "voxel_size must be a positive number of meters");
        out_grid->token = g_voxel_grids.add(std::make_unique<VoxelGridBox>(voxel_size, origin != nullptr ? vec3_from(origin) : glm::vec3(0.0f)));
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_voxel_grid_release(SturdyAudioVoxelGrid grid) {
    return guarded([&]() -> SturdyResult { return g_voxel_grids.release(grid.token); });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_voxel_grid_set(SturdyAudioVoxelGrid grid, int32_t x, int32_t y, int32_t z, uint32_t material) {
    return guarded([&]() -> SturdyResult {
        VoxelGridBox *box = nullptr;
        if (const SturdyResult result = grid_of(grid, &box); result != STURDY_OK) return result;
        if (std::abs(x) >= (1 << 23) || std::abs(y) >= (1 << 23) || std::abs(z) >= (1 << 23)) return set_error(STURDY_ERROR_OUT_OF_RANGE, "voxel coordinate out of range");
        box->grid.set({x, y, z}, material);
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_voxel_grid_get(SturdyAudioVoxelGrid grid, int32_t x, int32_t y, int32_t z, uint32_t *out_material) {
    return guarded([&]() -> SturdyResult {
        VoxelGridBox *box = nullptr;
        if (const SturdyResult result = grid_of(grid, &box); result != STURDY_OK) return result;
        if (out_material == nullptr) return set_error(STURDY_ERROR_INVALID_ARGUMENT, "out_material must not be null");
        *out_material = box->grid.get({x, y, z});
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_voxel_grid_fill_box(SturdyAudioVoxelGrid grid, const int32_t *low, const int32_t *high, uint32_t material) {
    return guarded([&]() -> SturdyResult {
        VoxelGridBox *box = nullptr;
        if (const SturdyResult result = grid_of(grid, &box); result != STURDY_OK) return result;
        if (low == nullptr || high == nullptr) return set_error(STURDY_ERROR_INVALID_ARGUMENT, "low and high must not be null");
        const int64_t cells = (static_cast<int64_t>(high[0]) - low[0] + 1) * (static_cast<int64_t>(high[1]) - low[1] + 1) * (static_cast<int64_t>(high[2]) - low[2] + 1);
        if (cells > (int64_t{1} << 28)) return set_error(STURDY_ERROR_OUT_OF_RANGE, "that box holds too many voxels");
        for (int i = 0; i < 3; ++i) {
            if (std::abs(low[i]) >= (1 << 23) || std::abs(high[i]) >= (1 << 23)) return set_error(STURDY_ERROR_OUT_OF_RANGE, "voxel coordinate out of range");
        }
        box->grid.fill_box({low[0], low[1], low[2]}, {high[0], high[1], high[2]}, material);
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_voxel_grid_voxelize_mesh(SturdyAudioVoxelGrid grid, const float *positions, uint32_t vertex_count, const uint32_t *indices,
                                                                   uint32_t index_count, uint32_t material, const float *transform, SturdyBool keep_existing,
                                                                   uint64_t *out_added) {
    return guarded([&]() -> SturdyResult {
        VoxelGridBox *box = nullptr;
        if (const SturdyResult result = grid_of(grid, &box); result != STURDY_OK) return result;
        if ((vertex_count > 0 && positions == nullptr) || (index_count > 0 && indices == nullptr) || index_count % 3 != 0) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, "positions and indices must be non-null, and indices a multiple of three");
        }
        glm::mat4 matrix(1.0f);
        if (transform != nullptr) std::memcpy(&matrix[0][0], transform, sizeof(float) * 16);
        std::vector<glm::vec3> points(vertex_count);
        for (uint32_t i = 0; i < vertex_count; ++i) points[i] = glm::vec3(positions[i * 3], positions[i * 3 + 1], positions[i * 3 + 2]);
        const size_t added = box->grid.voxelize_mesh(points, std::span<const uint32_t>(indices, index_count), material, matrix,
                                                     keep_existing != 0 ? SFT::Audio::AcousticVoxelGrid::Overwrite::KeepExisting : SFT::Audio::AcousticVoxelGrid::Overwrite::Replace);
        if (out_added != nullptr) *out_added = added;
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_voxel_grid_count(SturdyAudioVoxelGrid grid, uint64_t *out_count) {
    return guarded([&]() -> SturdyResult {
        VoxelGridBox *box = nullptr;
        if (const SturdyResult result = grid_of(grid, &box); result != STURDY_OK) return result;
        if (out_count == nullptr) return set_error(STURDY_ERROR_INVALID_ARGUMENT, "out_count must not be null");
        *out_count = box->grid.voxel_count();
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_voxel_grid_bounds(SturdyAudioVoxelGrid grid, float *low, float *high) {
    return guarded([&]() -> SturdyResult {
        VoxelGridBox *box = nullptr;
        if (const SturdyResult result = grid_of(grid, &box); result != STURDY_OK) return result;
        if (low == nullptr || high == nullptr) return set_error(STURDY_ERROR_INVALID_ARGUMENT, "low and high must not be null");
        glm::vec3 a, b;
        if (!box->grid.world_bounds(a, b)) return set_error(STURDY_ERROR_NOT_AVAILABLE, "the grid is empty");
        for (int i = 0; i < 3; ++i) {
            low[i] = a[i];
            high[i] = b[i];
        }
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_voxel_grid_serialize(SturdyAudioVoxelGrid grid, uint8_t *buffer, size_t capacity, size_t *out_length) {
    return guarded([&]() -> SturdyResult {
        VoxelGridBox *box = nullptr;
        if (const SturdyResult result = grid_of(grid, &box); result != STURDY_OK) return result;
        const std::vector<std::byte> bytes = box->grid.serialize();
        if (out_length != nullptr) *out_length = bytes.size();
        if (buffer == nullptr) return STURDY_OK;
        if (capacity < bytes.size()) return set_error(STURDY_ERROR_BUFFER_TOO_SMALL, "the supplied buffer is too small");
        std::memcpy(buffer, bytes.data(), bytes.size());
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_voxel_grid_deserialize(const uint8_t *bytes, size_t length, SturdyAudioVoxelGrid *out_grid) {
    return guarded([&]() -> SturdyResult {
        if (bytes == nullptr || out_grid == nullptr) return set_error(STURDY_ERROR_INVALID_ARGUMENT, "bytes and out_grid must not be null");
        auto loaded = SFT::Audio::AcousticVoxelGrid::deserialize(std::span<const std::byte>(reinterpret_cast<const std::byte *>(bytes), length));
        if (!loaded) return set_error(STURDY_ERROR_INVALID_ARGUMENT, std::string(loaded.error().cpp_string_view()).c_str());
        auto box = std::make_unique<VoxelGridBox>(loaded->voxel_size(), loaded->origin());
        box->grid = std::move(*loaded);
        out_grid->token = g_voxel_grids.add(std::move(box));
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_voxel_scene_build(SturdyAudioVoxelGrid grid, SturdyAudioVoxelScene *out_scene) {
    return guarded([&]() -> SturdyResult {
        VoxelGridBox *box = nullptr;
        if (const SturdyResult result = grid_of(grid, &box); result != STURDY_OK) return result;
        if (out_scene == nullptr) return set_error(STURDY_ERROR_INVALID_ARGUMENT, "out_scene must not be null");
        auto scene = std::make_unique<VoxelSceneBox>();
        scene->bvh = SFT::Audio::VoxelBvh::build(box->grid);
        out_scene->token = g_voxel_scenes.add(std::move(scene));
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_voxel_scene_release(SturdyAudioVoxelScene scene) {
    return guarded([&]() -> SturdyResult { return g_voxel_scenes.release(scene.token); });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_voxel_scene_box_count(SturdyAudioVoxelScene scene, uint64_t *out_boxes, uint64_t *out_voxels) {
    return guarded([&]() -> SturdyResult {
        VoxelSceneBox *box = nullptr;
        if (const SturdyResult result = scene_of(scene, &box); result != STURDY_OK) return result;
        if (out_boxes != nullptr) *out_boxes = box->bvh->box_count();
        if (out_voxels != nullptr) *out_voxels = box->bvh->voxel_count();
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_voxel_scene_raycast(SturdyAudioVoxelScene scene, const float *origin, const float *direction, float max_distance,
                                                              SturdyBool *out_hit_found, SturdyAudioRayHit *out_hit) {
    return guarded([&]() -> SturdyResult {
        VoxelSceneBox *box = nullptr;
        if (const SturdyResult result = scene_of(scene, &box); result != STURDY_OK) return result;
        if (origin == nullptr || direction == nullptr || out_hit_found == nullptr) return set_error(STURDY_ERROR_INVALID_ARGUMENT, "origin, direction and out_hit_found must not be null");
        glm::vec3 d = vec3_from(direction);
        const float length = glm::length(d);
        if (!(length > 1e-6f) || !std::isfinite(length)) return set_error(STURDY_ERROR_INVALID_ARGUMENT, "direction must be a non-zero vector");
        d /= length;
        SFT::Audio::AudioRayHit hit;
        const bool found = box->bvh->closest_hit(vec3_from(origin), d, max_distance, hit);
        *out_hit_found = found ? 1 : 0;
        if (found && out_hit != nullptr) {
            out_hit->distance = hit.distance;
            out_hit->normal[0] = hit.normal.x;
            out_hit->normal[1] = hit.normal.y;
            out_hit->normal[2] = hit.normal.z;
            out_hit->material = hit.material;
        }
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_enable_acoustics(SturdyEngine engine, SturdyAudioVoxelScene scene, SturdyAudioMaterials materials) {
    return guarded([&]() -> SturdyResult {
        SFT::Engine::AudioWorld *audio = nullptr;
        if (const SturdyResult result = resolve_audio(engine, &audio); result != STURDY_OK) return result;
        VoxelSceneBox *scene_box = nullptr;
        MaterialsBox *materials_box = nullptr;
        if (const SturdyResult result = scene_of(scene, &scene_box); result != STURDY_OK) return result;
        if (const SturdyResult result = materials_of(materials, &materials_box); result != STURDY_OK) return result;
        // The provider gets a snapshot of the table, so later edits through the handle cannot race the tracing thread.
        audio->set_acoustics(std::make_shared<SFT::Audio::RaycastAcoustics>(scene_box->bvh, std::make_shared<SFT::Audio::AcousticMaterialTable>(*materials_box->table)));
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_disable_acoustics(SturdyEngine engine) {
    return guarded([&]() -> SturdyResult {
        SFT::Engine::AudioWorld *audio = nullptr;
        if (const SturdyResult result = resolve_audio(engine, &audio); result != STURDY_OK) return result;
        audio->set_acoustics(nullptr);
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_reverb_settings_init(SturdyAudioReverbSettings *settings) {
    return guarded([&]() -> SturdyResult {
        if (settings == nullptr) return set_error(STURDY_ERROR_INVALID_ARGUMENT, "settings must not be null");
        const SFT::Audio::PhysicalReverbSettings d;
        *settings = {};
        settings->struct_size = sizeof(SturdyAudioReverbSettings);
        settings->rays = d.solver.rays;
        settings->max_bounces = d.solver.max_bounces;
        settings->max_seconds = d.solver.max_seconds;
        settings->sample_rate = d.solver.sample_rate;
        settings->receiver_radius = d.solver.receiver_radius;
        settings->speed_of_sound = d.solver.speed_of_sound;
        settings->early_seconds = d.solver.early_seconds;
        for (int i = 0; i < 3; ++i) settings->air_absorption_db_per_meter[i] = d.solver.air_absorption_db_per_meter[i];
        settings->seed = d.solver.seed;
        settings->threads = d.solver.threads;
        settings->include_direct = d.solver.include_direct ? 1 : 0;
        settings->output = d.solver.output == SFT::Audio::ReverbOutput::Mono ? 0 : 1;
        settings->listener_distance = d.listener_distance;
        settings->source_offset = d.source_offset;
        settings->min_interval_seconds = d.min_interval_seconds;
        settings->fade_ms = d.fade_ms;
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_room_solve(SturdyAudioVoxelScene scene, SturdyAudioMaterials materials, const float *source, const float *listener,
                                                     const SturdyAudioReverbSettings *settings, SturdyAudioRoomResponse *out_response) {
    return guarded([&]() -> SturdyResult {
        VoxelSceneBox *scene_box = nullptr;
        MaterialsBox *materials_box = nullptr;
        if (const SturdyResult result = scene_of(scene, &scene_box); result != STURDY_OK) return result;
        if (const SturdyResult result = materials_of(materials, &materials_box); result != STURDY_OK) return result;
        if (source == nullptr || listener == nullptr || out_response == nullptr) return set_error(STURDY_ERROR_INVALID_ARGUMENT, "source, listener and out_response must not be null");
        SFT::Audio::PhysicalReverbSettings parsed;
        if (const SturdyResult result = reverb_settings_from(settings, parsed); result != STURDY_OK) return result;
        SFT::Audio::ReverbSolver solver(scene_box->bvh, std::make_shared<SFT::Audio::AcousticMaterialTable>(*materials_box->table));
        auto room = std::make_unique<RoomBox>();
        room->response = solver.solve(vec3_from(source), vec3_from(listener), parsed.solver);
        out_response->token = g_rooms.add(std::move(room));
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_room_response_release(SturdyAudioRoomResponse response) {
    return guarded([&]() -> SturdyResult { return g_rooms.release(response.token); });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_room_response_parameters(SturdyAudioRoomResponse response, SturdyAudioRoomParameters *out_parameters) {
    return guarded([&]() -> SturdyResult {
        RoomBox *box = nullptr;
        if (const SturdyResult result = room_of(response, &box); result != STURDY_OK) return result;
        if (out_parameters == nullptr) return set_error(STURDY_ERROR_INVALID_ARGUMENT, "out_parameters must not be null");
        fill_room_parameters(box->response.parameters, out_parameters);
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_room_response_info(SturdyAudioRoomResponse response, SturdyAudioRoomInfo *out_info) {
    return guarded([&]() -> SturdyResult {
        RoomBox *box = nullptr;
        if (const SturdyResult result = room_of(response, &box); result != STURDY_OK) return result;
        if (out_info == nullptr) return set_error(STURDY_ERROR_INVALID_ARGUMENT, "out_info must not be null");
        const SFT::Audio::RoomImpulseResponse &r = box->response;
        *out_info = {};
        out_info->channels = r.impulse ? r.impulse->channels : 0;
        out_info->sample_rate = r.impulse ? r.impulse->sample_rate : 0;
        out_info->frames = r.impulse ? r.impulse->frames() : 0;
        out_info->early_arrivals = r.early.size();
        out_info->rays_traced = r.rays_traced;
        out_info->paths_to_listener = r.paths_to_listener;
        out_info->solve_seconds = r.solve_seconds;
        out_info->direct_distance = r.direct_distance;
        out_info->direct_visible = r.direct_visible ? 1 : 0;
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_room_response_read(SturdyAudioRoomResponse response, float *out, uint64_t capacity_frames, uint64_t *out_frames) {
    return guarded([&]() -> SturdyResult {
        RoomBox *box = nullptr;
        if (const SturdyResult result = room_of(response, &box); result != STURDY_OK) return result;
        const auto &impulse = box->response.impulse;
        const uint64_t frames = impulse ? impulse->frames() : 0;
        if (out_frames != nullptr) *out_frames = frames;
        if (out == nullptr || frames == 0) return STURDY_OK;
        const uint64_t n = std::min(capacity_frames, frames);
        std::copy(impulse->samples->begin(), impulse->samples->begin() + static_cast<std::ptrdiff_t>(n * impulse->channels), out);
        return n < frames ? set_error(STURDY_ERROR_BUFFER_TOO_SMALL, "the supplied buffer is too small") : STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_room_response_read_decoded(SturdyAudioRoomResponse response, const float *azimuths_degrees, const float *elevations_degrees,
                                                                     const uint8_t *is_lfe, uint32_t speaker_count, float *out, uint64_t capacity_frames,
                                                                     uint64_t *out_frames) {
    return guarded([&]() -> SturdyResult {
        RoomBox *box = nullptr;
        if (const SturdyResult result = room_of(response, &box); result != STURDY_OK) return result;
        if (azimuths_degrees == nullptr || elevations_degrees == nullptr || speaker_count == 0 || speaker_count > 64) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, "describe 1..64 speakers with azimuths and elevations");
        }
        const auto &impulse = box->response.impulse;
        if (!impulse || impulse->channels != 4) return set_error(STURDY_ERROR_NOT_AVAILABLE, "the response is not first-order ambisonic (solve with output = 1)");
        SFT::Audio::SpeakerLayout layout;
        for (uint32_t i = 0; i < speaker_count; ++i) {
            const bool lfe = is_lfe != nullptr && is_lfe[i] != 0;
            layout.speakers.push_back({lfe ? SFT::Audio::ChannelRole::Lfe : SFT::Audio::ChannelRole::Mono, azimuths_degrees[i], elevations_degrees[i]});
        }
        const auto decoded = SFT::Audio::decode_ambisonic_impulse(*impulse, layout);
        if (!decoded) return set_error(STURDY_ERROR_INTERNAL, "the response could not be decoded");
        const uint64_t frames = decoded->frames();
        if (out_frames != nullptr) *out_frames = frames;
        if (out == nullptr || frames == 0) return STURDY_OK;
        const uint64_t n = std::min(capacity_frames, frames);
        std::copy(decoded->samples->begin(), decoded->samples->begin() + static_cast<std::ptrdiff_t>(n * speaker_count), out);
        return n < frames ? set_error(STURDY_ERROR_BUFFER_TOO_SMALL, "the supplied buffer is too small") : STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_room_response_early(SturdyAudioRoomResponse response, SturdyAudioReverbArrival *out, uint64_t capacity, uint64_t *out_count) {
    return guarded([&]() -> SturdyResult {
        RoomBox *box = nullptr;
        if (const SturdyResult result = room_of(response, &box); result != STURDY_OK) return result;
        const auto &early = box->response.early;
        if (out_count != nullptr) *out_count = early.size();
        if (out == nullptr) return STURDY_OK;
        const uint64_t n = std::min<uint64_t>(capacity, early.size());
        for (uint64_t i = 0; i < n; ++i) {
            out[i].seconds = early[i].seconds;
            for (int b = 0; b < 3; ++b) out[i].energy[b] = early[i].energy[b];
            out[i].direction[0] = early[i].direction.x;
            out[i].direction[1] = early[i].direction.y;
            out[i].direction[2] = early[i].direction.z;
        }
        return n < early.size() ? set_error(STURDY_ERROR_BUFFER_TOO_SMALL, "the supplied buffer is too small") : STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_room_response_energy_time(SturdyAudioRoomResponse response, uint32_t band, float *out, uint64_t capacity, uint64_t *out_count) {
    return guarded([&]() -> SturdyResult {
        RoomBox *box = nullptr;
        if (const SturdyResult result = room_of(response, &box); result != STURDY_OK) return result;
        if (band >= 3) return set_error(STURDY_ERROR_OUT_OF_RANGE, "band must be 0, 1 or 2");
        return copy_floats_out(box->response.energy_time[band], out, capacity, out_count);
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_reverb_attach(SturdyEngine engine, SturdyAudioBus bus, SturdyAudioVoxelScene scene, SturdyAudioMaterials materials,
                                                        const SturdyAudioReverbSettings *settings, SturdyAudioPhysicalReverb *out_reverb) {
    return guarded([&]() -> SturdyResult {
        SFT::Engine::AudioWorld *audio = nullptr;
        if (const SturdyResult result = resolve_audio(engine, &audio); result != STURDY_OK) return result;
        VoxelSceneBox *scene_box = nullptr;
        MaterialsBox *materials_box = nullptr;
        if (const SturdyResult result = scene_of(scene, &scene_box); result != STURDY_OK) return result;
        if (const SturdyResult result = materials_of(materials, &materials_box); result != STURDY_OK) return result;
        if (out_reverb == nullptr) return set_error(STURDY_ERROR_INVALID_ARGUMENT, "out_reverb must not be null");
        SFT::Audio::PhysicalReverbSettings parsed;
        if (const SturdyResult result = reverb_settings_from(settings, parsed); result != STURDY_OK) return result;
        parsed.solver.include_direct = false; // the mixer plays the direct path
        // The speaker layout of the bus's output decides how the response is decoded.
        const auto bus_info = audio->engine()->describe_bus(bus.id);
        if (!bus_info) return set_error(STURDY_ERROR_OUT_OF_RANGE, "no such bus");
        const auto output_info = audio->engine()->describe_output(bus_info->output);
        if (!output_info) return set_error(STURDY_ERROR_INTERNAL, "the bus's output is unknown");
        SFT::Audio::SpeakerLayout layout;
        for (const SFT::Audio::ChannelDescription &c : output_info->layout.speakers) {
            const std::string_view role = c.role.cpp_string_view();
            layout.speakers.push_back({role == "lfe" || role == "lfe2" ? SFT::Audio::ChannelRole::Lfe : SFT::Audio::ChannelRole::Mono, c.azimuth_degrees, c.elevation_degrees});
        }
        if (layout.speakers.empty()) return set_error(STURDY_ERROR_NOT_AVAILABLE, "the bus's output has no speakers");
        auto reverb = std::make_shared<SFT::Audio::PhysicalReverb>(scene_box->bvh, std::make_shared<SFT::Audio::AcousticMaterialTable>(*materials_box->table), parsed, layout);
        audio->engine()->add_effect(bus.id, reverb->effect());
        audio->add_physical_reverb(reverb);
        auto box = std::make_unique<ReverbBox>();
        box->reverb = std::move(reverb);
        out_reverb->token = g_reverbs.add(std::move(box));
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_reverb_set_scene(SturdyAudioPhysicalReverb reverb, SturdyAudioVoxelScene scene) {
    return guarded([&]() -> SturdyResult {
        ReverbBox *reverb_box = nullptr;
        VoxelSceneBox *scene_box = nullptr;
        if (const SturdyResult result = reverb_of(reverb, &reverb_box); result != STURDY_OK) return result;
        if (const SturdyResult result = scene_of(scene, &scene_box); result != STURDY_OK) return result;
        reverb_box->reverb->set_scene(scene_box->bvh);
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_reverb_set_source(SturdyAudioPhysicalReverb reverb, const float *position) {
    return guarded([&]() -> SturdyResult {
        ReverbBox *box = nullptr;
        if (const SturdyResult result = reverb_of(reverb, &box); result != STURDY_OK) return result;
        if (position == nullptr) {
            box->reverb->set_source(std::nullopt);
        } else {
            if (!std::isfinite(position[0] + position[1] + position[2])) return set_error(STURDY_ERROR_INVALID_ARGUMENT, "the source position must be finite");
            box->reverb->set_source(vec3_from(position));
        }
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_reverb_parameters(SturdyAudioPhysicalReverb reverb, SturdyAudioRoomParameters *out_parameters, uint64_t *out_solves,
                                                            SturdyBool *out_solving) {
    return guarded([&]() -> SturdyResult {
        ReverbBox *box = nullptr;
        if (const SturdyResult result = reverb_of(reverb, &box); result != STURDY_OK) return result;
        if (out_parameters != nullptr) fill_room_parameters(box->reverb->parameters(), out_parameters);
        if (out_solves != nullptr) *out_solves = box->reverb->solves();
        if (out_solving != nullptr) *out_solving = box->reverb->solving() ? 1 : 0;
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_reverb_release(SturdyEngine engine, SturdyAudioPhysicalReverb reverb) {
    return guarded([&]() -> SturdyResult {
        ReverbBox *box = nullptr;
        if (const SturdyResult result = reverb_of(reverb, &box); result != STURDY_OK) return result;
        SFT::Engine::AudioWorld *audio = nullptr;
        if (resolve_audio(engine, &audio) == STURDY_OK) {
            audio->remove_physical_reverb(box->reverb);
        }
        return g_reverbs.release(reverb.token);
    });
}

// ---- signal analysis ---------------------------------------------------------------------------------------------------------------------------

static SturdyResult check_samples(const float *samples, uint64_t count) {
    if (samples == nullptr || count == 0) return set_error(STURDY_ERROR_INVALID_ARGUMENT, "samples must be non-null with a non-zero count");
    return STURDY_OK;
}

SturdyResult STURDY_ABI_CALL sturdy_audio_window(uint32_t type, uint32_t size, SturdyBool periodic, float parameter, float *out) {
    return guarded([&]() -> SturdyResult {
        if (out == nullptr || size == 0 || size > (1u << 26) || type > 10) return set_error(STURDY_ERROR_INVALID_ARGUMENT, "window: a valid type (0..10), a size and an output are required");
        const auto window = SFT::Audio::make_window(static_cast<SFT::Audio::WindowType>(type), size, periodic != 0, parameter);
        std::copy(window.begin(), window.end(), out);
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_fft_real(const float *input, uint32_t n, float *re, float *im) {
    return guarded([&]() -> SturdyResult {
        if (input == nullptr || re == nullptr || im == nullptr || n < 2 || n > (1u << 26)) return set_error(STURDY_ERROR_INVALID_ARGUMENT, "fft: need 2 <= n <= 2^26 and non-null arrays");
        SFT::Audio::RealFft fft(n);
        fft.forward(input, re, im);
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_ifft_real(const float *re, const float *im, uint32_t n, float *out) {
    return guarded([&]() -> SturdyResult {
        if (re == nullptr || im == nullptr || out == nullptr || n < 2 || n > (1u << 26)) return set_error(STURDY_ERROR_INVALID_ARGUMENT, "ifft: need 2 <= n <= 2^26 and non-null arrays");
        SFT::Audio::RealFft fft(n);
        fft.inverse(re, im, out);
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_stft_options_init(SturdyAudioStftOptions *options) {
    return guarded([&]() -> SturdyResult {
        if (options == nullptr) return set_error(STURDY_ERROR_INVALID_ARGUMENT, "options must not be null");
        *options = {};
        options->struct_size = sizeof(SturdyAudioStftOptions);
        options->window_size = 2048;
        options->hop = 512;
        options->fft_size = 0;
        options->window_type = static_cast<uint32_t>(SFT::Audio::WindowType::Hann);
        options->center = 1;
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_spectrogram(const float *samples, uint64_t count, uint32_t sample_rate, const SturdyAudioStftOptions *options, float *out,
                                                      uint64_t capacity, uint32_t *out_frames, uint32_t *out_bins) {
    return guarded([&]() -> SturdyResult {
        if (const SturdyResult result = check_samples(samples, count); result != STURDY_OK) return result;
        SFT::Audio::StftSettings settings;
        if (options != nullptr) {
            if (options->struct_size < sizeof(SturdyAudioStftOptions)) return set_error(STURDY_ERROR_UNSUPPORTED_STRUCT_SIZE, "SturdyAudioStftOptions::struct_size is too small");
            if (options->window_type > 10 || options->window_size < 2 || options->window_size > (1u << 22) || options->hop == 0) {
                return set_error(STURDY_ERROR_INVALID_ARGUMENT, "invalid STFT options");
            }
            settings.window_size = options->window_size;
            settings.hop = options->hop;
            settings.fft_size = options->fft_size;
            settings.window = static_cast<SFT::Audio::WindowType>(options->window_type);
            settings.center = options->center != 0;
        }
        SFT::Audio::Stft stft(settings);
        const uint32_t frames = stft.frame_count(count);
        const uint32_t bins = (settings.fft_size == 0 ? settings.window_size : std::max(settings.fft_size, settings.window_size)) / 2 + 1;
        if (out_frames != nullptr) *out_frames = frames;
        if (out_bins != nullptr) *out_bins = bins;
        if (out == nullptr) return STURDY_OK;
        if (capacity < static_cast<uint64_t>(frames) * bins) return set_error(STURDY_ERROR_BUFFER_TOO_SMALL, "the supplied spectrogram buffer is too small");
        const SFT::Audio::SpectrumFrames result = stft.magnitude(std::span<const float>(samples, count), sample_rate);
        std::copy(result.data.begin(), result.data.end(), out);
        return STURDY_OK;
    });
}

static void fill_features(const SFT::Audio::SpectralFeatures &f, SturdyAudioSpectralFeatures *out) {
    out->centroid_hz = f.centroid_hz;
    out->spread_hz = f.spread_hz;
    out->rolloff_hz = f.rolloff_hz;
    out->flatness = f.flatness;
    out->flux = f.flux;
    out->crest = f.crest;
    out->slope = f.slope;
    out->energy = f.energy;
}

SturdyResult STURDY_ABI_CALL sturdy_audio_spectral_features(const float *magnitudes, uint32_t bins, uint32_t fft_size, uint32_t sample_rate, const float *previous,
                                                            SturdyAudioSpectralFeatures *out_features) {
    return guarded([&]() -> SturdyResult {
        if (magnitudes == nullptr || out_features == nullptr || bins < 2 || fft_size < 2) return set_error(STURDY_ERROR_INVALID_ARGUMENT, "features: magnitudes, bins >= 2 and fft_size >= 2 are required");
        fill_features(SFT::Audio::spectral_features(std::span<const float>(magnitudes, bins), fft_size, sample_rate,
                                                    previous != nullptr ? std::span<const float>(previous, bins) : std::span<const float>{}),
                      out_features);
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_estimate_pitch(const float *samples, uint64_t count, uint32_t sample_rate, float min_hz, float max_hz, float threshold,
                                                         float *out_frequency_hz, float *out_confidence) {
    return guarded([&]() -> SturdyResult {
        if (const SturdyResult result = check_samples(samples, count); result != STURDY_OK) return result;
        if (sample_rate == 0 || !(min_hz > 0.0f) || !(max_hz > min_hz)) return set_error(STURDY_ERROR_INVALID_ARGUMENT, "pitch: need a sample rate and 0 < min_hz < max_hz");
        const SFT::Audio::PitchEstimate p = SFT::Audio::estimate_pitch(std::span<const float>(samples, count), sample_rate, min_hz, max_hz, threshold > 0.0f ? threshold : 0.15f);
        if (out_frequency_hz != nullptr) *out_frequency_hz = p.frequency_hz;
        if (out_confidence != nullptr) *out_confidence = p.confidence;
        return STURDY_OK;
    });
}

static SturdyResult copy_doubles_out(const std::vector<double> &values, double *out, uint64_t capacity, uint64_t *out_count) {
    if (out_count != nullptr) *out_count = values.size();
    if (out == nullptr) return STURDY_OK;
    const uint64_t n = std::min<uint64_t>(capacity, values.size());
    std::copy(values.begin(), values.begin() + static_cast<std::ptrdiff_t>(n), out);
    return n < values.size() ? set_error(STURDY_ERROR_BUFFER_TOO_SMALL, "the supplied buffer is too small") : STURDY_OK;
}

SturdyResult STURDY_ABI_CALL sturdy_audio_detect_onsets(const float *samples, uint64_t count, uint32_t sample_rate, double *out, uint64_t capacity, uint64_t *out_count) {
    return guarded([&]() -> SturdyResult {
        if (const SturdyResult result = check_samples(samples, count); result != STURDY_OK) return result;
        if (sample_rate == 0) return set_error(STURDY_ERROR_INVALID_ARGUMENT, "sample_rate must not be 0");
        return copy_doubles_out(SFT::Audio::detect_onsets(std::span<const float>(samples, count), sample_rate), out, capacity, out_count);
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_estimate_tempo(const float *samples, uint64_t count, uint32_t sample_rate, double min_bpm, double max_bpm, double *out_bpm,
                                                         float *out_confidence) {
    return guarded([&]() -> SturdyResult {
        if (const SturdyResult result = check_samples(samples, count); result != STURDY_OK) return result;
        if (sample_rate == 0) return set_error(STURDY_ERROR_INVALID_ARGUMENT, "sample_rate must not be 0");
        double hop = 0.0;
        const auto novelty = SFT::Audio::onset_strength(std::span<const float>(samples, count), sample_rate, {}, &hop);
        const SFT::Audio::TempoEstimate t = SFT::Audio::estimate_tempo(novelty, hop, min_bpm > 0.0 ? min_bpm : 60.0, max_bpm > min_bpm ? max_bpm : 200.0);
        if (out_bpm != nullptr) *out_bpm = t.bpm;
        if (out_confidence != nullptr) *out_confidence = t.confidence;
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_track_beats(const float *samples, uint64_t count, uint32_t sample_rate, double bpm, double *out, uint64_t capacity,
                                                      uint64_t *out_count) {
    return guarded([&]() -> SturdyResult {
        if (const SturdyResult result = check_samples(samples, count); result != STURDY_OK) return result;
        if (sample_rate == 0) return set_error(STURDY_ERROR_INVALID_ARGUMENT, "sample_rate must not be 0");
        double hop = 0.0;
        const auto novelty = SFT::Audio::onset_strength(std::span<const float>(samples, count), sample_rate, {}, &hop);
        if (!(bpm > 0.0)) bpm = SFT::Audio::estimate_tempo(novelty, hop).bpm;
        return copy_doubles_out(SFT::Audio::track_beats(novelty, hop, bpm), out, capacity, out_count);
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_estimate_delay(const float *a, uint64_t a_count, const float *b, uint64_t b_count, uint32_t sample_rate, double max_delay_seconds,
                                                         double *out_seconds, float *out_peak) {
    return guarded([&]() -> SturdyResult {
        if (a == nullptr || b == nullptr || a_count == 0 || b_count == 0 || sample_rate == 0) return set_error(STURDY_ERROR_INVALID_ARGUMENT, "delay: two non-empty signals and a sample rate are required");
        const SFT::Audio::TimeDelay d = SFT::Audio::estimate_delay_gcc_phat(std::span<const float>(a, a_count), std::span<const float>(b, b_count), sample_rate, max_delay_seconds);
        if (out_seconds != nullptr) *out_seconds = d.seconds;
        if (out_peak != nullptr) *out_peak = d.peak;
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_spectrum_create(uint32_t fft_size, uint32_t hop, uint32_t sample_rate, uint32_t window_type, SturdyAudioSpectrum *out_spectrum) {
    return guarded([&]() -> SturdyResult {
        if (out_spectrum == nullptr || fft_size < 16 || fft_size > (1u << 22) || hop == 0 || sample_rate == 0 || window_type > 10) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, "spectrum: fft_size 16..2^22, a hop, a sample rate and a window type 0..10 are required");
        }
        SFT::Audio::StreamingSpectrumSettings settings;
        settings.fft_size = fft_size;
        settings.hop = hop;
        settings.sample_rate = sample_rate;
        settings.window = static_cast<SFT::Audio::WindowType>(window_type);
        out_spectrum->token = g_spectra.add(std::make_unique<SpectrumBox>(settings));
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_spectrum_release(SturdyAudioSpectrum spectrum) {
    return guarded([&]() -> SturdyResult { return g_spectra.release(spectrum.token); });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_spectrum_push(SturdyAudioSpectrum spectrum, const float *samples, uint64_t count, uint32_t *out_spectra) {
    return guarded([&]() -> SturdyResult {
        SpectrumBox *box = nullptr;
        if (const SturdyResult result = spectrum_of(spectrum, &box); result != STURDY_OK) return result;
        if (count > 0 && samples == nullptr) return set_error(STURDY_ERROR_INVALID_ARGUMENT, "samples must not be null");
        const uint32_t computed = box->spectrum.push(std::span<const float>(samples, count));
        if (out_spectra != nullptr) *out_spectra = computed;
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_spectrum_bars(SturdyAudioSpectrum spectrum, uint32_t count, float low_hz, float high_hz, float floor_db, float *levels, float *peaks) {
    return guarded([&]() -> SturdyResult {
        SpectrumBox *box = nullptr;
        if (const SturdyResult result = spectrum_of(spectrum, &box); result != STURDY_OK) return result;
        if (levels == nullptr || count == 0 || count > 4096 || !(low_hz > 0.0f) || !(high_hz > low_hz) || !(floor_db < 0.0f)) {
            return set_error(STURDY_ERROR_INVALID_ARGUMENT, "bars: levels, 1..4096 bars, 0 < low_hz < high_hz and a negative floor_db are required");
        }
        std::vector<float> l, p;
        box->spectrum.bars(count, l, p, low_hz, high_hz, floor_db);
        std::copy(l.begin(), l.end(), levels);
        if (peaks != nullptr) std::copy(p.begin(), p.end(), peaks);
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_spectrum_magnitudes(SturdyAudioSpectrum spectrum, float *out, uint32_t capacity, uint32_t *out_bins) {
    return guarded([&]() -> SturdyResult {
        SpectrumBox *box = nullptr;
        if (const SturdyResult result = spectrum_of(spectrum, &box); result != STURDY_OK) return result;
        const auto magnitudes = box->spectrum.magnitudes();
        if (out_bins != nullptr) *out_bins = static_cast<uint32_t>(magnitudes.size());
        if (out == nullptr) return STURDY_OK;
        const size_t n = std::min<size_t>(capacity, magnitudes.size());
        std::copy(magnitudes.begin(), magnitudes.begin() + static_cast<std::ptrdiff_t>(n), out);
        return n < magnitudes.size() ? set_error(STURDY_ERROR_BUFFER_TOO_SMALL, "the supplied buffer is too small") : STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_spectrum_features(SturdyAudioSpectrum spectrum, SturdyAudioSpectralFeatures *out_features) {
    return guarded([&]() -> SturdyResult {
        SpectrumBox *box = nullptr;
        if (const SturdyResult result = spectrum_of(spectrum, &box); result != STURDY_OK) return result;
        if (out_features == nullptr) return set_error(STURDY_ERROR_INVALID_ARGUMENT, "out_features must not be null");
        fill_features(box->spectrum.features(), out_features);
        return STURDY_OK;
    });
}

} // extern "C"

// What the other audio translation unit (AudioMedia.cpp) needs from the registries above.
namespace SFT::Ffi::audio_internal {

    SturdyResult world(SturdyEngine engine, SFT::Engine::AudioWorld **out) noexcept { return resolve_audio(engine, out); }

    SturdyResult sound(SturdySound handle, std::shared_ptr<const SFT::Audio::SampleBuffer> *out) noexcept {
        SoundBox *box = nullptr;
        if (const SturdyResult result = g_sounds.get(handle.token, &box); result != STURDY_OK) return result;
        *out = box->buffer;
        return STURDY_OK;
    }

    SturdySound new_sound(std::shared_ptr<const SFT::Audio::SampleBuffer> buffer) {
        return SturdySound{g_sounds.add(std::make_unique<SoundBox>(SoundBox{std::move(buffer)}))};
    }

    SturdyResult stream(SturdyAudioStream handle, std::shared_ptr<SFT::Audio::LiveSource> *out) noexcept {
        StreamBox *box = nullptr;
        if (const SturdyResult result = g_streams.get(handle.token, &box); result != STURDY_OK) return result;
        *out = box->source;
        return STURDY_OK;
    }

    SturdyAudioStream new_stream(std::shared_ptr<SFT::Audio::LiveSource> source) {
        return SturdyAudioStream{g_streams.add(std::make_unique<StreamBox>(StreamBox{std::move(source)}))};
    }

    SturdyVoice new_voice(SFT::Audio::SoundHandle handle) {
        return SturdyVoice{g_voices.add(std::make_unique<VoiceBox>(VoiceBox{std::move(handle)}))};
    }

    SturdyResult voice(SturdyVoice handle, SFT::Audio::SoundHandle *out) noexcept {
        VoiceBox *box = nullptr;
        if (const SturdyResult result = g_voices.get(handle.token, &box); result != STURDY_OK) return result;
        *out = box->handle;
        return STURDY_OK;
    }

    SturdyResult capture(SturdyAudioCapture handle, SFT::Audio::CaptureDevice **out) noexcept {
        CaptureBox *box = nullptr;
        if (const SturdyResult result = g_captures.get(handle.token, &box); result != STURDY_OK) return result;
        *out = box->device.get();
        return STURDY_OK;
    }

} // namespace SFT::Ffi::audio_internal
