// Rust <-> SturdyEngine 5 shim for the audio package's offline and music tools. See src/audio_tools.rs.
#pragma once

#include <array>
#include <cstdint>
#include <memory>

#include <rust/cxx.h>

#include <Audio/Cue.hpp>
#include <Audio/Music.hpp>
#include <Audio/Tempo.hpp>

#include "sturdy_rs/audio.hpp"

namespace sturdy_rs::audio_tools {

    struct StftDesc;
    struct FramesDesc;
    struct BandDesc;
    struct PeakDesc;
    struct PsdDesc;
    struct PitchDesc;
    struct WindowPropsDesc;
    struct TempoChangeDesc;
    struct TrackDesc;
    struct CueDesc;
    struct ImageDesc;

    using SystemBox = ::sturdy_rs::audio::SystemBox;
    using SoundObj = ::sturdy_rs::audio::SoundObj;

    struct TempoObj {
        SFT::Audio::TempoMap map;
    };
    struct MusicObj {
        std::uint32_t sample_rate = 48000;
        std::unique_ptr<SFT::Audio::MusicPlayer> player;
    };
    struct CueObj {
        SFT::Audio::SoundCue cue;
    };
    struct CuePlayerObj {
        std::unique_ptr<SFT::Audio::CuePlayer> player;
    };

    FramesDesc mel_spectrogram(rust::Slice<const float> samples, std::uint32_t sample_rate, const StftDesc &stft, std::uint32_t bands, float low_hz, float high_hz,
                               bool decibels);
    FramesDesc mfcc(rust::Slice<const float> samples, std::uint32_t sample_rate, const StftDesc &stft, std::uint32_t bands, std::uint32_t coefficients);
    FramesDesc chromagram(rust::Slice<const float> samples, std::uint32_t sample_rate, const StftDesc &stft, float low_hz, float high_hz);
    rust::Vec<BandDesc> octave_bands(rust::Slice<const float> magnitudes, std::uint32_t fft_size, std::uint32_t sample_rate, std::uint32_t bands_per_octave, float low_hz,
                                     float high_hz);
    rust::Vec<PeakDesc> find_spectral_peaks(rust::Slice<const float> magnitudes, std::uint32_t fft_size, std::uint32_t sample_rate, std::uint32_t max_peaks,
                                            float min_magnitude);
    PsdDesc welch_psd(rust::Slice<const float> samples, std::uint32_t sample_rate, std::uint32_t segment, float overlap, std::uint32_t window_type);
    rust::Vec<float> autocorrelation(rust::Slice<const float> samples, std::uint64_t max_lag, bool normalize);
    rust::Vec<float> cross_correlation(rust::Slice<const float> a, rust::Slice<const float> b);
    rust::Vec<float> fast_convolve(rust::Slice<const float> a, rust::Slice<const float> b);
    rust::Vec<float> analytic_envelope(rust::Slice<const float> samples);
    rust::Vec<float> real_cepstrum(rust::Slice<const float> samples);
    rust::Vec<float> dct2(rust::Slice<const float> samples);
    rust::Vec<float> idct2(rust::Slice<const float> coefficients);
    rust::Vec<PitchDesc> track_pitch(rust::Slice<const float> samples, std::uint32_t sample_rate, std::uint32_t window, std::uint32_t hop, float min_hz, float max_hz,
                                     float threshold);
    float frequency_to_midi(float hz);
    float midi_to_frequency(float note);
    WindowPropsDesc window_properties(std::uint32_t window_type, std::uint32_t size, float parameter);

    std::unique_ptr<TempoObj> tempo_new_constant(double bpm, std::uint32_t beats_per_bar, double first_beat_seconds);
    std::unique_ptr<TempoObj> tempo_new(rust::Slice<const TempoChangeDesc> changes, double first_beat_seconds);
    void tempo_add(TempoObj &tempo, const TempoChangeDesc &change);
    void tempo_set_first_beat(TempoObj &tempo, double seconds);
    double tempo_query(const TempoObj &tempo, std::uint8_t query, double value);
    rust::Vec<double> tempo_beat_seconds(const TempoObj &tempo, double first_beat, double last_beat, std::uint32_t every_n);

    std::unique_ptr<MusicObj> music_new(const SystemBox &system, std::uint32_t bus);
    bool music_play_path(MusicObj &music, const TrackDesc &track, float crossfade_seconds, std::uint8_t quantize);
    bool music_play_sound(MusicObj &music, const TrackDesc &track, const SoundObj &sound, float crossfade_seconds, std::uint8_t quantize);
    void music_queue_path(MusicObj &music, const TrackDesc &track, float crossfade_seconds);
    void music_queue_sound(MusicObj &music, const TrackDesc &track, const SoundObj &sound, float crossfade_seconds);
    void music_stop(MusicObj &music, float fade_seconds);
    void music_pause(MusicObj &music);
    void music_resume(MusicObj &music);
    void music_set_volume(MusicObj &music, float volume, float fade_seconds);
    std::uint64_t music_play_stinger(MusicObj &music, const SoundObj &stinger, std::uint8_t quantize, float volume);
    void music_update(MusicObj &music);
    bool music_playing(const MusicObj &music);
    rust::String music_current_name(const MusicObj &music);
    std::uint64_t music_current_voice(const MusicObj &music);
    double music_beat_position(const MusicObj &music);
    double music_seconds_to_next(const MusicObj &music, std::uint8_t quantize);

    std::unique_ptr<CueObj> cue_new(rust::Str name, const CueDesc &options);
    void cue_add_variation(CueObj &cue, const SoundObj &sound, float weight, float volume);
    std::unique_ptr<CuePlayerObj> cue_player_new(const SystemBox &system, std::uint64_t seed);
    std::uint64_t cue_play(CuePlayerObj &player, const CueObj &cue, double now_seconds, float volume, float pitch, std::array<float, 3> position, float delay_seconds,
                           std::uint32_t bus);
    std::uint32_t cue_active_instances(CuePlayerObj &player, const CueObj &cue);
    void cue_stop_all(CuePlayerObj &player, const CueObj &cue, float fade_seconds);

    ImageDesc render_waveform(const SoundObj &sound, std::uint64_t start_frame, std::uint64_t end_frame, std::uint32_t width, std::uint32_t height, std::uint32_t background,
                              std::uint32_t wave, bool stacked);
    ImageDesc render_spectrogram(const SoundObj &sound, std::uint64_t start_frame, std::uint64_t end_frame, std::uint32_t width, std::uint32_t height, std::uint32_t scale,
                                 std::uint32_t color_map, float db_floor, float db_ceiling);
    ImageDesc render_oscilloscope(rust::Slice<const float> samples, std::uint32_t width, std::uint32_t height, std::uint32_t trace, std::uint32_t background, bool trigger);
    ImageDesc render_goniometer(rust::Slice<const float> left, rust::Slice<const float> right, std::uint32_t size, std::uint32_t trace, std::uint32_t background);
    ImageDesc render_bars(rust::Slice<const float> values, std::uint32_t width, std::uint32_t height, std::uint32_t bar, std::uint32_t background, std::uint32_t gap);
    float stereo_correlation(rust::Slice<const float> left, rust::Slice<const float> right);
    void write_png(rust::Str path, rust::Slice<const std::uint8_t> rgba, std::uint32_t width, std::uint32_t height);

} // namespace sturdy_rs::audio_tools
