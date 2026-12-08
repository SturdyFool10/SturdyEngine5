/// C ABI for audio: engine setup, sounds and voices, entity-attached sources, user-fed streams, microphones, custom sinks
/// and effects. Everything forwards to the Audio package and `Engine/EcsAudio.hpp`; this file checks handles and arguments
/// and translates types.

#include <Foundation/Foundation.hpp>

#include <array>
#include <map>
#include <memory>
#include <optional>
#include <mutex>

#include <Audio/AudioData.hpp>
#include <Audio/DeviceSink.hpp>
#include <Audio/Effects.hpp>
#include <Audio/Foreign.hpp>
#include <Audio/GameParameters.hpp>
#include <Audio/Graph.hpp>
#include <Audio/Sink.hpp>
#include <Audio/Sound.hpp>
#include <Audio/Stream.hpp>
#include <Engine/Engine.hpp>
#include <Engine/EcsAudio.hpp>

#include <FFI/AbiSupport.hpp>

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

    Owned<SoundBox, HandleKind::AudioSound> g_sounds;
    Owned<VoiceBox, HandleKind::AudioVoice> g_voices;
    Owned<StreamBox, HandleKind::AudioStream> g_streams;
    Owned<SinkBox, HandleKind::AudioSink> g_sinks;
    Owned<CaptureBox, HandleKind::AudioCapture> g_captures;

    /// The engine's audio world, which must be enabled.
    [[nodiscard]] SturdyResult resolve_audio(SturdyEngine engine, SFT::Engine::AudioWorld **out) noexcept {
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

} // extern "C"
