#pragma once

/// What the audio C ABI's translation units share: the handle registries live in Audio.cpp, and these let AudioMedia.cpp (files, encoding, recording,
/// loudness, editing, network) resolve and mint sounds, streams and captures, and reach the audio world behind an engine or standalone-system handle.

#include <FFI/AbiSupport.hpp>

#include <Audio/DeviceSink.hpp>
#include <Audio/Sound.hpp>
#include <Audio/Source.hpp>
#include <Engine/EcsAudio.hpp>

#include <memory>

namespace SFT::Ffi::audio_internal {

    /// The audio world behind an engine handle or an audio-system handle (which must be enabled).
    [[nodiscard]] SturdyResult world(SturdyEngine engine, SFT::Engine::AudioWorld **out) noexcept;

    [[nodiscard]] SturdyResult sound(SturdySound handle, std::shared_ptr<const SFT::Audio::SampleBuffer> *out) noexcept;
    [[nodiscard]] SturdySound new_sound(std::shared_ptr<const SFT::Audio::SampleBuffer> buffer);

    [[nodiscard]] SturdyResult stream(SturdyAudioStream handle, std::shared_ptr<SFT::Audio::LiveSource> *out) noexcept;
    [[nodiscard]] SturdyAudioStream new_stream(std::shared_ptr<SFT::Audio::LiveSource> source);

    [[nodiscard]] SturdyVoice new_voice(SFT::Audio::SoundHandle handle);
    [[nodiscard]] SturdyResult voice(SturdyVoice handle, SFT::Audio::SoundHandle *out) noexcept;
    [[nodiscard]] SturdyResult capture(SturdyAudioCapture handle, SFT::Audio::CaptureDevice **out) noexcept;

} // namespace SFT::Ffi::audio_internal
