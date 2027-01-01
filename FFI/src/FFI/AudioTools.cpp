/// C ABI for the audio package's offline and music tools: signal analysis beyond the basics (mel, MFCC, chroma, peaks, PSD, correlation, cepstrum, DCT, pitch tracks),
/// tempo maps, a music player, sound cues and waveform/spectrogram images. Thin: the work lives in the Audio package.

#include <Foundation/Foundation.hpp>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include <Audio/Cue.hpp>
#include <Audio/Music.hpp>
#include <Audio/Spectral.hpp>
#include <Audio/Tempo.hpp>
#include <Audio/Waveform.hpp>

#include <FFI/AbiSupport.hpp>
#include <FFI/AudioInternal.hpp>

namespace {

    namespace A = SFT::Audio;
    namespace I = SFT::Ffi::audio_internal;
    using SFT::Ffi::copy_string_out;
    using SFT::Ffi::guarded;
    using SFT::Ffi::HandleKind;
    using SFT::Ffi::mint_handle;
    using SFT::Ffi::resolve_handle;
    using SFT::Ffi::revoke_handle;
    using SFT::Ffi::set_error;
    using SFT::u64;

    constexpr uint64_t max_samples = 1ull << 28;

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
            if (result == STURDY_OK) *out = static_cast<T *>(pointer);
            return result;
        }
        [[nodiscard]] SturdyResult release(u64 token) {
            T *object = nullptr;
            if (const SturdyResult result = get(token, &object); result != STURDY_OK) return result;
            revoke_handle(token);
            std::unique_ptr<T> doomed;
            {
                const std::lock_guard lock{mutex_};
                if (const auto it = items_.find(token); it != items_.end()) {
                    doomed = std::move(it->second);
                    items_.erase(it);
                }
            }
            return STURDY_OK;
        }

      private:
        mutable std::mutex mutex_;
        std::map<u64, std::unique_ptr<T>> items_;
    };

    struct TempoBox { A::TempoMap map; };
    struct MusicBox {
        SFT::Engine::AudioWorld *world = nullptr;
        std::unique_ptr<A::MusicPlayer> player;
    };
    struct CueBox { A::SoundCue cue; };
    struct CuePlayerBox {
        SFT::Engine::AudioWorld *world = nullptr;
        std::unique_ptr<A::CuePlayer> player;
    };

    Owned<TempoBox, HandleKind::AudioTempoMap> g_tempos;
    Owned<MusicBox, HandleKind::AudioMusicPlayer> g_music;
    Owned<CueBox, HandleKind::AudioCue> g_cues;
    Owned<CuePlayerBox, HandleKind::AudioCuePlayer> g_cue_players;

    [[nodiscard]] SturdyResult invalid(const char *what) noexcept { return set_error(STURDY_ERROR_INVALID_ARGUMENT, what); }

    [[nodiscard]] bool finite_all(const float *values, std::size_t count) noexcept {
        for (std::size_t i = 0; i < count; ++i) {
            if (!std::isfinite(values[i])) return false;
        }
        return true;
    }

    [[nodiscard]] SturdyResult check_samples(const float *samples, uint64_t count) noexcept {
        if (samples == nullptr || count == 0 || count > max_samples) return invalid("samples must not be null and count must be 1 to 2^28");
        if (!finite_all(samples, count)) return invalid("samples must be finite");
        return STURDY_OK;
    }

    /// Copies `values` to `out` by the list convention: the count is always reported; too short a buffer is an error.
    template <class T>
    [[nodiscard]] SturdyResult copy_list(const std::vector<T> &values, T *out, uint64_t capacity, uint64_t *out_count) noexcept {
        if (out_count != nullptr) *out_count = values.size();
        if (out == nullptr) return STURDY_OK;
        if (capacity < values.size()) return set_error(STURDY_ERROR_BUFFER_TOO_SMALL, "the supplied buffer is too small");
        std::copy(values.begin(), values.end(), out);
        return STURDY_OK;
    }

    /// A transform whose result has as many values as its input (envelope, cepstrum, DCT).
    template <class Fn>
    [[nodiscard]] SturdyResult same_size(const float *samples, uint64_t count, float *out, uint64_t capacity, Fn &&fn) {
        if (const SturdyResult r = check_samples(samples, count); r != STURDY_OK) return r;
        if (out == nullptr || capacity < count) return set_error(STURDY_ERROR_BUFFER_TOO_SMALL, "out is too small");
        const std::vector<float> result = fn(std::span<const float>(samples, count));
        if (result.size() != count) return set_error(STURDY_ERROR_INTERNAL, "the result has an unexpected size");
        std::copy(result.begin(), result.end(), out);
        return STURDY_OK;
    }

    [[nodiscard]] SturdyResult stft_settings(const SturdyAudioStftOptions *options, A::StftSettings *out) noexcept {
        if (options == nullptr) return STURDY_OK;
        if (options->struct_size < sizeof(SturdyAudioStftOptions)) return set_error(STURDY_ERROR_UNSUPPORTED_STRUCT_SIZE, "SturdyAudioStftOptions::struct_size is too small");
        if (options->window_type > 10 || options->window_size < 2 || options->window_size > (1u << 22) || options->hop == 0) return invalid("invalid STFT options");
        out->window_size = options->window_size;
        out->hop = options->hop;
        out->fft_size = options->fft_size;
        out->window = static_cast<A::WindowType>(options->window_type);
        out->center = options->center != STURDY_FALSE;
        return STURDY_OK;
    }

    [[nodiscard]] SturdyResult string_out(const std::string &text, char *buffer, uint64_t capacity, uint64_t *out_length) noexcept {
        SFT::usize length = 0;
        const SturdyResult result = copy_string_out(text, buffer, static_cast<SFT::usize>(capacity), &length);
        if (out_length != nullptr) *out_length = length;
        return result;
    }

    [[nodiscard]] SturdyResult resolve_tempo(SturdyAudioTempoMap handle, TempoBox **out) noexcept { return g_tempos.get(handle.token, out); }

    template <class Body>
    [[nodiscard]] SturdyResult with_tempo(SturdyAudioTempoMap handle, Body &&body) {
        return guarded([&]() -> SturdyResult {
            TempoBox *box = nullptr;
            if (const SturdyResult r = resolve_tempo(handle, &box); r != STURDY_OK) return r;
            return body(box->map);
        });
    }

    [[nodiscard]] SturdyResult write_rgba(const A::Image &image, uint8_t *out, uint64_t capacity) noexcept {
        if (image.empty()) return set_error(STURDY_ERROR_INTERNAL, "the image could not be drawn");
        if (out == nullptr || capacity < image.rgba.size()) return set_error(STURDY_ERROR_BUFFER_TOO_SMALL, "out_rgba is too small");
        std::memcpy(out, image.rgba.data(), image.rgba.size());
        return STURDY_OK;
    }

    [[nodiscard]] bool image_size_ok(uint32_t width, uint32_t height) noexcept { return width > 0 && height > 0 && width <= 16384 && height <= 16384; }

    [[nodiscard]] std::uint32_t colour(uint32_t value, std::uint32_t fallback) noexcept { return value != 0 ? value : fallback; }

    [[nodiscard]] A::MusicTrack to_track(const SturdyMusicTrack &track, SFT::Engine::AudioWorld &world, SturdyResult *result) {
        *result = STURDY_OK;
        const uint32_t rate = world.engine()->config().sample_rate;
        A::MusicTrack out;
        if (track.path != nullptr) {
            out = A::stream_track(track.path, rate, track.loop != STURDY_FALSE, track.bpm);
        } else {
            std::shared_ptr<const A::SampleBuffer> buffer;
            if (const SturdyResult r = I::sound(track.sound, &buffer); r != STURDY_OK) {
                *result = r;
                return out;
            }
            out = A::buffer_track(std::move(buffer), rate, track.loop != STURDY_FALSE, track.bpm);
        }
        if (track.name != nullptr && *track.name != '\0') out.name = SFT::UString::from_c_str(track.name);
        out.beats_per_bar = track.beats_per_bar != 0 ? track.beats_per_bar : 4;
        out.first_beat_seconds = track.first_beat_seconds;
        out.volume = track.volume > 0.0f ? track.volume : 1.0f;
        if (track.tempo_map.token != 0) {
            TempoBox *box = nullptr;
            if (const SturdyResult r = resolve_tempo(track.tempo_map, &box); r != STURDY_OK) {
                *result = r;
                return out;
            }
            out.tempo = std::make_shared<const A::TempoMap>(box->map);
        }
        return out;
    }

    [[nodiscard]] SturdyResult check_track(const SturdyMusicTrack *track) noexcept {
        if (track == nullptr) return invalid("track must not be null");
        if (track->struct_size < sizeof(SturdyMusicTrack)) return set_error(STURDY_ERROR_UNSUPPORTED_STRUCT_SIZE, "SturdyMusicTrack::struct_size is too small");
        if (!std::isfinite(track->bpm) || track->bpm < 0.0 || !std::isfinite(track->first_beat_seconds) || !std::isfinite(track->volume)) return invalid("the track's numbers must be finite");
        if (track->path == nullptr && track->sound.token == 0) return invalid("a track needs a path or a sound");
        return STURDY_OK;
    }

    [[nodiscard]] A::Quantize quantize_of(SturdyMusicQuantize q) noexcept {
        return q == STURDY_MUSIC_QUANTIZE_NEXT_BAR ? A::Quantize::NextBar : q == STURDY_MUSIC_QUANTIZE_NEXT_BEAT ? A::Quantize::NextBeat : A::Quantize::Immediate;
    }

} // namespace

extern "C" {

SturdyResult STURDY_ABI_CALL sturdy_audio_mel_spectrogram(const float *samples, uint64_t count, uint32_t sample_rate, const SturdyAudioStftOptions *options, uint32_t bands,
                                                          float low_hz, float high_hz, SturdyBool decibels, float *out, uint64_t capacity, uint32_t *out_frames,
                                                          uint32_t *out_bands) {
    return guarded([&]() -> SturdyResult {
        if (const SturdyResult r = check_samples(samples, count); r != STURDY_OK) return r;
        if (bands == 0 || bands > 1024 || sample_rate == 0 || !std::isfinite(low_hz) || !std::isfinite(high_hz) || low_hz < 0.0f || high_hz < 0.0f) return invalid("invalid mel arguments");
        A::StftSettings settings;
        if (const SturdyResult r = stft_settings(options, &settings); r != STURDY_OK) return r;
        A::Stft stft(settings);
        const uint32_t frames = stft.frame_count(count);
        if (out_frames != nullptr) *out_frames = frames;
        if (out_bands != nullptr) *out_bands = bands;
        if (out == nullptr) return STURDY_OK;
        if (capacity < static_cast<uint64_t>(frames) * bands) return set_error(STURDY_ERROR_BUFFER_TOO_SMALL, "the supplied buffer is too small");
        A::SpectrumFrames mel = A::mel_spectrogram(stft.magnitude(std::span<const float>(samples, count), sample_rate), bands, low_hz, high_hz);
        if (decibels != STURDY_FALSE) A::to_decibels(mel.data);
        std::copy(mel.data.begin(), mel.data.end(), out);
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_mfcc(const float *samples, uint64_t count, uint32_t sample_rate, const SturdyAudioStftOptions *options, uint32_t bands,
                                               uint32_t coefficients, float *out, uint64_t capacity, uint32_t *out_frames, uint32_t *out_coefficients) {
    return guarded([&]() -> SturdyResult {
        if (const SturdyResult r = check_samples(samples, count); r != STURDY_OK) return r;
        if (bands == 0 || bands > 1024 || coefficients == 0 || coefficients > bands || sample_rate == 0) return invalid("need 1 <= coefficients <= bands <= 1024");
        A::StftSettings settings;
        if (const SturdyResult r = stft_settings(options, &settings); r != STURDY_OK) return r;
        A::Stft stft(settings);
        const uint32_t frames = stft.frame_count(count);
        if (out_frames != nullptr) *out_frames = frames;
        if (out_coefficients != nullptr) *out_coefficients = coefficients;
        if (out == nullptr) return STURDY_OK;
        if (capacity < static_cast<uint64_t>(frames) * coefficients) return set_error(STURDY_ERROR_BUFFER_TOO_SMALL, "the supplied buffer is too small");
        A::SpectrumFrames mel = A::mel_spectrogram(stft.magnitude(std::span<const float>(samples, count), sample_rate), bands);
        A::to_decibels(mel.data);
        const A::SpectrumFrames result = A::mfcc(mel, coefficients);
        std::copy(result.data.begin(), result.data.end(), out);
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_chromagram(const float *samples, uint64_t count, uint32_t sample_rate, const SturdyAudioStftOptions *options, float low_hz,
                                                     float high_hz, float *out, uint64_t capacity, uint32_t *out_frames) {
    return guarded([&]() -> SturdyResult {
        if (const SturdyResult r = check_samples(samples, count); r != STURDY_OK) return r;
        if (sample_rate == 0 || !std::isfinite(low_hz) || !std::isfinite(high_hz) || low_hz < 0.0f || high_hz < 0.0f) return invalid("invalid chromagram arguments");
        A::StftSettings settings;
        if (const SturdyResult r = stft_settings(options, &settings); r != STURDY_OK) return r;
        A::Stft stft(settings);
        const uint32_t frames = stft.frame_count(count);
        if (out_frames != nullptr) *out_frames = frames;
        if (out == nullptr) return STURDY_OK;
        if (capacity < static_cast<uint64_t>(frames) * 12) return set_error(STURDY_ERROR_BUFFER_TOO_SMALL, "the supplied buffer is too small");
        const A::SpectrumFrames result =
            A::chromagram(stft.magnitude(std::span<const float>(samples, count), sample_rate), low_hz > 0.0f ? low_hz : 55.0f, high_hz > 0.0f ? high_hz : 5000.0f);
        std::copy(result.data.begin(), result.data.end(), out);
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_octave_bands(const float *magnitudes, uint32_t bins, uint32_t fft_size, uint32_t sample_rate, uint32_t bands_per_octave, float low_hz,
                                                       float high_hz, SturdyAudioBandLevel *out, uint64_t capacity, uint64_t *out_count) {
    return guarded([&]() -> SturdyResult {
        if (magnitudes == nullptr || fft_size < 2 || bins != fft_size / 2 + 1 || sample_rate == 0 || bands_per_octave == 0 || bands_per_octave > 24 || !(low_hz > 0.0f) ||
            !(high_hz > low_hz)) {
            return invalid("need bins == fft_size / 2 + 1, a sample rate, 1 to 24 bands per octave and 0 < low_hz < high_hz");
        }
        if (!finite_all(magnitudes, bins)) return invalid("magnitudes must be finite");
        const std::vector<A::BandLevel> levels = A::octave_bands(std::span<const float>(magnitudes, bins), fft_size, sample_rate, bands_per_octave, low_hz, high_hz);
        std::vector<SturdyAudioBandLevel> list;
        for (const A::BandLevel &l : levels) list.push_back({l.center_hz, l.low_hz, l.high_hz, l.level_db});
        return copy_list(list, out, capacity, out_count);
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_find_spectral_peaks(const float *magnitudes, uint32_t bins, uint32_t fft_size, uint32_t sample_rate, uint32_t max_peaks,
                                                              float min_magnitude, SturdyAudioSpectralPeak *out, uint64_t capacity, uint64_t *out_count) {
    return guarded([&]() -> SturdyResult {
        if (magnitudes == nullptr || fft_size < 2 || bins != fft_size / 2 + 1 || sample_rate == 0 || max_peaks == 0 || !std::isfinite(min_magnitude)) {
            return invalid("need bins == fft_size / 2 + 1, a sample rate, max_peaks and a finite minimum");
        }
        if (!finite_all(magnitudes, bins)) return invalid("magnitudes must be finite");
        const auto peaks = A::find_spectral_peaks(std::span<const float>(magnitudes, bins), fft_size, sample_rate, max_peaks, min_magnitude);
        std::vector<SturdyAudioSpectralPeak> list;
        for (const auto &p : peaks) list.push_back({p.frequency_hz, p.magnitude});
        return copy_list(list, out, capacity, out_count);
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_welch_psd(const float *samples, uint64_t count, uint32_t sample_rate, uint32_t segment, float overlap, uint32_t window_type,
                                                    float *out_frequencies, float *out_density, uint64_t capacity, uint64_t *out_count) {
    return guarded([&]() -> SturdyResult {
        if (const SturdyResult r = check_samples(samples, count); r != STURDY_OK) return r;
        if (sample_rate == 0 || segment < 2 || segment > (1u << 22) || !(overlap >= 0.0f && overlap < 1.0f) || window_type > 10 || count < segment) {
            return invalid("need a sample rate, 2 <= segment <= 2^22 <= count, 0 <= overlap < 1 and a known window");
        }
        const A::PowerSpectrum psd = A::welch_psd(std::span<const float>(samples, count), sample_rate, segment, overlap, static_cast<A::WindowType>(window_type));
        if (out_count != nullptr) *out_count = psd.frequencies.size();
        if (out_frequencies == nullptr || out_density == nullptr) return STURDY_OK;
        if (capacity < psd.frequencies.size()) return set_error(STURDY_ERROR_BUFFER_TOO_SMALL, "the supplied buffers are too small");
        std::copy(psd.frequencies.begin(), psd.frequencies.end(), out_frequencies);
        std::copy(psd.density.begin(), psd.density.end(), out_density);
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_autocorrelation(const float *samples, uint64_t count, uint64_t max_lag, SturdyBool normalize, float *out, uint64_t capacity,
                                                          uint64_t *out_count) {
    return guarded([&]() -> SturdyResult {
        if (const SturdyResult r = check_samples(samples, count); r != STURDY_OK) return r;
        if (max_lag >= count) return invalid("max_lag must be below the sample count");
        return copy_list(A::autocorrelation(std::span<const float>(samples, count), max_lag, normalize != STURDY_FALSE), out, capacity, out_count);
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_cross_correlation(const float *a, uint64_t a_count, const float *b, uint64_t b_count, float *out, uint64_t capacity,
                                                            uint64_t *out_count) {
    return guarded([&]() -> SturdyResult {
        if (const SturdyResult r = check_samples(a, a_count); r != STURDY_OK) return r;
        if (const SturdyResult r = check_samples(b, b_count); r != STURDY_OK) return r;
        return copy_list(A::cross_correlation(std::span<const float>(a, a_count), std::span<const float>(b, b_count)), out, capacity, out_count);
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_fast_convolve(const float *a, uint64_t a_count, const float *b, uint64_t b_count, float *out, uint64_t capacity, uint64_t *out_count) {
    return guarded([&]() -> SturdyResult {
        if (const SturdyResult r = check_samples(a, a_count); r != STURDY_OK) return r;
        if (const SturdyResult r = check_samples(b, b_count); r != STURDY_OK) return r;
        return copy_list(A::fast_convolve(std::span<const float>(a, a_count), std::span<const float>(b, b_count)), out, capacity, out_count);
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_analytic_envelope(const float *samples, uint64_t count, float *out, uint64_t capacity) {
    return guarded([&]() -> SturdyResult { return same_size(samples, count, out, capacity, [](std::span<const float> s) { return A::analytic_envelope(s); }); });
}
SturdyResult STURDY_ABI_CALL sturdy_audio_real_cepstrum(const float *samples, uint64_t count, float *out, uint64_t capacity) {
    return guarded([&]() -> SturdyResult { return same_size(samples, count, out, capacity, [](std::span<const float> s) { return A::real_cepstrum(s); }); });
}
SturdyResult STURDY_ABI_CALL sturdy_audio_dct2(const float *samples, uint64_t count, float *out, uint64_t capacity) {
    return guarded([&]() -> SturdyResult { return same_size(samples, count, out, capacity, [](std::span<const float> s) { return A::dct2(s); }); });
}
SturdyResult STURDY_ABI_CALL sturdy_audio_idct2(const float *coefficients, uint64_t count, float *out, uint64_t capacity) {
    return guarded([&]() -> SturdyResult { return same_size(coefficients, count, out, capacity, [](std::span<const float> s) { return A::idct2(s); }); });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_track_pitch(const float *samples, uint64_t count, uint32_t sample_rate, uint32_t window, uint32_t hop, float min_hz, float max_hz,
                                                      float threshold, SturdyAudioPitchFrame *out, uint64_t capacity, uint64_t *out_count) {
    return guarded([&]() -> SturdyResult {
        if (const SturdyResult r = check_samples(samples, count); r != STURDY_OK) return r;
        if (sample_rate == 0 || window < 16 || window > (1u << 20) || hop == 0 || !(min_hz > 0.0f) || !(max_hz > min_hz) || !(threshold > 0.0f && threshold < 1.0f)) {
            return invalid("need a sample rate, a window of 16 to 2^20, a hop, 0 < min_hz < max_hz and 0 < threshold < 1");
        }
        const auto frames = A::track_pitch(std::span<const float>(samples, count), sample_rate, window, hop, min_hz, max_hz, threshold);
        std::vector<SturdyAudioPitchFrame> list;
        for (const auto &f : frames) list.push_back({f.seconds, f.frequency_hz, f.confidence});
        return copy_list(list, out, capacity, out_count);
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_frequency_to_midi(float hz, float *out_note) {
    return guarded([&]() -> SturdyResult {
        if (out_note == nullptr || !(hz > 0.0f) || !std::isfinite(hz)) return invalid("hz must be positive and finite, and out_note not null");
        *out_note = A::frequency_to_midi(hz);
        return STURDY_OK;
    });
}
SturdyResult STURDY_ABI_CALL sturdy_audio_midi_to_frequency(float note, float *out_hz) {
    return guarded([&]() -> SturdyResult {
        if (out_hz == nullptr || !std::isfinite(note)) return invalid("note must be finite and out_hz not null");
        *out_hz = A::midi_to_frequency(note);
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_window_properties(uint32_t window_type, uint32_t size, float parameter, float *out_coherent_gain, float *out_power_gain,
                                                            float *out_noise_bandwidth_bins) {
    return guarded([&]() -> SturdyResult {
        if (window_type > 10 || size < 2 || size > (1u << 22) || !std::isfinite(parameter)) return invalid("need a known window, a size of 2 to 2^22 and a finite parameter");
        const A::WindowProperties p = A::window_properties(A::make_window(static_cast<A::WindowType>(window_type), size, true, parameter));
        if (out_coherent_gain != nullptr) *out_coherent_gain = p.coherent_gain;
        if (out_power_gain != nullptr) *out_power_gain = p.power_gain;
        if (out_noise_bandwidth_bins != nullptr) *out_noise_bandwidth_bins = p.noise_bandwidth_bins;
        return STURDY_OK;
    });
}

// ---- tempo maps ---------------------------------------------------------------------------------------------------------------------------

SturdyResult STURDY_ABI_CALL sturdy_audio_tempo_map_create_constant(double bpm, uint32_t beats_per_bar, double first_beat_seconds, SturdyAudioTempoMap *out_map) {
    return guarded([&]() -> SturdyResult {
        if (out_map == nullptr || !(bpm > 0.0) || !std::isfinite(bpm) || beats_per_bar == 0 || beats_per_bar > 64 || !std::isfinite(first_beat_seconds)) {
            return invalid("need out_map, a positive finite bpm, 1 to 64 beats per bar and a finite first beat");
        }
        out_map->token = g_tempos.add(std::make_unique<TempoBox>(TempoBox{A::TempoMap::constant(bpm, beats_per_bar, first_beat_seconds)}));
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_tempo_map_create(const SturdyAudioTempoChange *changes, uint32_t count, double first_beat_seconds, SturdyAudioTempoMap *out_map) {
    return guarded([&]() -> SturdyResult {
        if (out_map == nullptr || changes == nullptr || count == 0 || count > 65536 || !std::isfinite(first_beat_seconds)) return invalid("need out_map, 1 to 65536 changes and a finite first beat");
        std::vector<A::TempoChange> list;
        for (uint32_t i = 0; i < count; ++i) {
            const SturdyAudioTempoChange &c = changes[i];
            if (!std::isfinite(c.beat) || c.beat < 0.0 || !(c.bpm > 0.0) || !std::isfinite(c.bpm) || c.beats_per_bar == 0 || c.beats_per_bar > 64 || (i > 0 && !(c.beat > changes[i - 1].beat))) {
                return invalid("changes need ascending beats, a positive bpm and 1 to 64 beats per bar");
            }
            list.push_back(A::TempoChange{c.beat, c.bpm, c.beats_per_bar});
        }
        out_map->token = g_tempos.add(std::make_unique<TempoBox>(TempoBox{A::TempoMap(std::move(list), first_beat_seconds)}));
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_tempo_map_release(SturdyAudioTempoMap map) {
    return guarded([&]() -> SturdyResult { return g_tempos.release(map.token); });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_tempo_map_add(SturdyAudioTempoMap map, const SturdyAudioTempoChange *change) {
    return with_tempo(map, [&](A::TempoMap &m) -> SturdyResult {
        if (change == nullptr || !std::isfinite(change->beat) || change->beat < 0.0 || !(change->bpm > 0.0) || !std::isfinite(change->bpm) || change->beats_per_bar == 0 ||
            change->beats_per_bar > 64) {
            return invalid("need a change with a non-negative beat, a positive bpm and 1 to 64 beats per bar");
        }
        m.add(A::TempoChange{change->beat, change->bpm, change->beats_per_bar});
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_tempo_map_set_first_beat(SturdyAudioTempoMap map, double first_beat_seconds) {
    return with_tempo(map, [&](A::TempoMap &m) -> SturdyResult {
        if (!std::isfinite(first_beat_seconds)) return invalid("first_beat_seconds must be finite");
        m.set_first_beat_seconds(first_beat_seconds);
        return STURDY_OK;
    });
}

#define STURDY_TEMPO_QUERY(NAME, OUT_TYPE, EXPR)                                                                                        \
    SturdyResult STURDY_ABI_CALL sturdy_audio_tempo_map_##NAME(SturdyAudioTempoMap map, double value, OUT_TYPE *out) {                   \
        return with_tempo(map, [&](A::TempoMap &m) -> SturdyResult {                                                                    \
            if (out == nullptr || !std::isfinite(value)) return invalid("out must not be null and the input must be finite");          \
            if (m.empty()) return set_error(STURDY_ERROR_NOT_AVAILABLE, "the tempo map has no tempo");                                  \
            *out = (EXPR);                                                                                                              \
            return STURDY_OK;                                                                                                           \
        });                                                                                                                             \
    }

STURDY_TEMPO_QUERY(seconds_at_beat, double, m.seconds_at_beat(value))
STURDY_TEMPO_QUERY(beat_at_seconds, double, m.beat_at_seconds(value))
STURDY_TEMPO_QUERY(bpm_at_beat, double, m.bpm_at_beat(value))
STURDY_TEMPO_QUERY(beats_per_bar_at, uint32_t, m.beats_per_bar_at(value))
STURDY_TEMPO_QUERY(next_beat, double, m.next_beat(value))
STURDY_TEMPO_QUERY(next_bar, double, m.next_bar(value))
STURDY_TEMPO_QUERY(beat_at_or_after, double, m.beat_at_or_after(value))
STURDY_TEMPO_QUERY(bar_at_or_after, double, m.bar_at_or_after(value))
STURDY_TEMPO_QUERY(beat_in_bar, double, m.beat_in_bar(value))
STURDY_TEMPO_QUERY(bar_at, uint32_t, m.bar_at(value))

SturdyResult STURDY_ABI_CALL sturdy_voice_add_beat_markers(SturdyVoice voice, SturdyAudioTempoMap map, double first_beat, double last_beat, uint32_t every_n, const char *prefix) {
    return with_tempo(map, [&](A::TempoMap &m) -> SturdyResult {
        if (!std::isfinite(first_beat) || !std::isfinite(last_beat) || first_beat < 0.0 || last_beat < first_beat || every_n == 0 || (last_beat - first_beat) / every_n > 100000.0) {
            return invalid("need 0 <= first_beat <= last_beat, every_n >= 1 and at most 100000 markers");
        }
        if (m.empty()) return set_error(STURDY_ERROR_NOT_AVAILABLE, "the tempo map has no tempo");
        A::SoundHandle handle;
        if (const SturdyResult r = I::voice(voice, &handle); r != STURDY_OK) return r;
        for (const A::MarkerSpec &spec : m.beat_markers(first_beat, last_beat, every_n, SFT::UString::from_c_str(prefix != nullptr ? prefix : "beat"))) {
            handle.add_marker(spec.name, spec.seconds, spec.action, spec.jump_seconds, spec.seamless, spec.max_triggers);
        }
        return STURDY_OK;
    });
}

// ---- music ---------------------------------------------------------------------------------------------------------------------------------

SturdyResult STURDY_ABI_CALL sturdy_music_track_init(SturdyMusicTrack *track) {
    return guarded([&]() -> SturdyResult {
        if (track == nullptr) return invalid("track must not be null");
        *track = {};
        track->struct_size = static_cast<uint32_t>(sizeof(SturdyMusicTrack));
        track->beats_per_bar = 4;
        track->loop = STURDY_TRUE;
        track->volume = 1.0f;
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_music_player_create(SturdyEngine engine, const SturdyAudioBus *bus, SturdyAudioMusicPlayer *out_player) {
    return guarded([&]() -> SturdyResult {
        if (out_player == nullptr) return invalid("out_player must not be null");
        SFT::Engine::AudioWorld *world = nullptr;
        if (const SturdyResult r = I::world(engine, &world); r != STURDY_OK) return r;
        auto box = std::make_unique<MusicBox>();
        box->world = world;
        box->player = std::make_unique<A::MusicPlayer>(*world->sounds(), bus != nullptr ? bus->id : A::BusId{0});
        out_player->token = g_music.add(std::move(box));
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_music_player_release(SturdyAudioMusicPlayer player) {
    return guarded([&]() -> SturdyResult { return g_music.release(player.token); });
}

#define STURDY_WITH_MUSIC(box)                                                                       \
    MusicBox *box = nullptr;                                                                         \
    if (const SturdyResult resolved_ = g_music.get(player.token, &box); resolved_ != STURDY_OK) return resolved_

SturdyResult STURDY_ABI_CALL sturdy_music_player_play(SturdyAudioMusicPlayer player, const SturdyMusicTrack *track, float crossfade_seconds, SturdyMusicQuantize quantize,
                                                      SturdyBool *out_started) {
    return guarded([&]() -> SturdyResult {
        STURDY_WITH_MUSIC(box);
        if (const SturdyResult r = check_track(track); r != STURDY_OK) return r;
        if (!std::isfinite(crossfade_seconds) || crossfade_seconds < 0.0f) return invalid("crossfade_seconds must be finite and not negative");
        SturdyResult result = STURDY_OK;
        const A::MusicTrack music = to_track(*track, *box->world, &result);
        if (result != STURDY_OK) return result;
        const bool started = box->player->play(music, A::MusicTransition{crossfade_seconds, quantize_of(quantize)});
        if (out_started != nullptr) *out_started = started ? STURDY_TRUE : STURDY_FALSE;
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_music_player_queue(SturdyAudioMusicPlayer player, const SturdyMusicTrack *track, float crossfade_seconds) {
    return guarded([&]() -> SturdyResult {
        STURDY_WITH_MUSIC(box);
        if (const SturdyResult r = check_track(track); r != STURDY_OK) return r;
        if (!std::isfinite(crossfade_seconds) || crossfade_seconds < 0.0f) return invalid("crossfade_seconds must be finite and not negative");
        SturdyResult result = STURDY_OK;
        const A::MusicTrack music = to_track(*track, *box->world, &result);
        if (result != STURDY_OK) return result;
        box->player->queue(music, crossfade_seconds);
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_music_player_stop(SturdyAudioMusicPlayer player, float fade_seconds) {
    return guarded([&]() -> SturdyResult {
        STURDY_WITH_MUSIC(box);
        if (!std::isfinite(fade_seconds) || fade_seconds < 0.0f) return invalid("fade_seconds must be finite and not negative");
        box->player->stop(fade_seconds);
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_music_player_pause(SturdyAudioMusicPlayer player) {
    return guarded([&]() -> SturdyResult {
        STURDY_WITH_MUSIC(box);
        box->player->pause();
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_music_player_resume(SturdyAudioMusicPlayer player) {
    return guarded([&]() -> SturdyResult {
        STURDY_WITH_MUSIC(box);
        box->player->resume();
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_music_player_set_volume(SturdyAudioMusicPlayer player, float volume, float fade_seconds) {
    return guarded([&]() -> SturdyResult {
        STURDY_WITH_MUSIC(box);
        if (!std::isfinite(volume) || volume < 0.0f || !std::isfinite(fade_seconds) || fade_seconds < 0.0f) return invalid("volume and fade must be finite and not negative");
        box->player->set_volume(volume, fade_seconds);
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_music_player_play_stinger(SturdyAudioMusicPlayer player, SturdySound stinger, SturdyMusicQuantize quantize, float volume,
                                                              SturdyVoice *out_voice) {
    return guarded([&]() -> SturdyResult {
        STURDY_WITH_MUSIC(box);
        if (!std::isfinite(volume) || volume < 0.0f) return invalid("volume must be finite and not negative");
        std::shared_ptr<const A::SampleBuffer> buffer;
        if (const SturdyResult r = I::sound(stinger, &buffer); r != STURDY_OK) return r;
        A::SoundHandle handle = box->player->play_stinger(std::move(buffer), quantize_of(quantize), volume);
        if (out_voice != nullptr) *out_voice = I::new_voice(std::move(handle));
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_music_player_update(SturdyAudioMusicPlayer player) {
    return guarded([&]() -> SturdyResult {
        STURDY_WITH_MUSIC(box);
        box->player->update();
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_music_player_playing(SturdyAudioMusicPlayer player, SturdyBool *out_playing) {
    return guarded([&]() -> SturdyResult {
        STURDY_WITH_MUSIC(box);
        if (out_playing == nullptr) return invalid("out_playing must not be null");
        *out_playing = box->player->playing() ? STURDY_TRUE : STURDY_FALSE;
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_music_player_current_name(SturdyAudioMusicPlayer player, char *buffer, uint64_t capacity, uint64_t *out_length) {
    return guarded([&]() -> SturdyResult {
        STURDY_WITH_MUSIC(box);
        return string_out(box->player->current_name().cpp_string(), buffer, capacity, out_length);
    });
}

SturdyResult STURDY_ABI_CALL sturdy_music_player_current_voice(SturdyAudioMusicPlayer player, SturdyVoice *out_voice) {
    return guarded([&]() -> SturdyResult {
        STURDY_WITH_MUSIC(box);
        if (out_voice == nullptr) return invalid("out_voice must not be null");
        if (!box->player->playing()) return set_error(STURDY_ERROR_NOT_AVAILABLE, "no music is playing");
        *out_voice = I::new_voice(box->player->current());
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_music_player_beat_position(SturdyAudioMusicPlayer player, double *out_beat) {
    return guarded([&]() -> SturdyResult {
        STURDY_WITH_MUSIC(box);
        if (out_beat == nullptr) return invalid("out_beat must not be null");
        *out_beat = box->player->beat_position();
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_music_player_seconds_to_next(SturdyAudioMusicPlayer player, SturdyMusicQuantize quantize, double *out_seconds) {
    return guarded([&]() -> SturdyResult {
        STURDY_WITH_MUSIC(box);
        if (out_seconds == nullptr) return invalid("out_seconds must not be null");
        *out_seconds = box->player->seconds_to_next(quantize_of(quantize));
        return STURDY_OK;
    });
}

// ---- cues ----------------------------------------------------------------------------------------------------------------------------------

SturdyResult STURDY_ABI_CALL sturdy_audio_cue_options_init(SturdyAudioCueOptions *options) {
    return guarded([&]() -> SturdyResult {
        if (options == nullptr) return invalid("options must not be null");
        *options = {};
        options->struct_size = static_cast<uint32_t>(sizeof(SturdyAudioCueOptions));
        options->selection = STURDY_CUE_RANDOM_NO_REPEAT;
        options->volume = 1.0f;
        options->pitch = 1.0f;
        options->limit = STURDY_CUE_LIMIT_STOP_OLDEST;
        options->spatial = STURDY_TRUE;
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_cue_create(const char *name, const SturdyAudioCueOptions *options, SturdyAudioCue *out_cue) {
    return guarded([&]() -> SturdyResult {
        if (out_cue == nullptr) return invalid("out_cue must not be null");
        auto box = std::make_unique<CueBox>();
        box->cue.name = SFT::UString::from_c_str(name != nullptr ? name : "");
        if (options != nullptr) {
            if (options->struct_size < sizeof(SturdyAudioCueOptions)) return set_error(STURDY_ERROR_UNSUPPORTED_STRUCT_SIZE, "SturdyAudioCueOptions::struct_size is too small");
            if (static_cast<uint32_t>(options->selection) > static_cast<uint32_t>(STURDY_CUE_LAYERED) || static_cast<uint32_t>(options->limit) > static_cast<uint32_t>(STURDY_CUE_LIMIT_STOP_OLDEST) ||
                !std::isfinite(options->volume) || !std::isfinite(options->volume_variation) || !std::isfinite(options->pitch) || !(options->pitch > 0.0f) ||
                !std::isfinite(options->pitch_variation_semitones) || !std::isfinite(options->cooldown_seconds)) {
                return invalid("invalid cue options");
            }
            box->cue.selection = static_cast<A::CueSelection>(options->selection);
            box->cue.volume = options->volume;
            box->cue.volume_variation = options->volume_variation;
            box->cue.pitch = options->pitch;
            box->cue.pitch_variation_semitones = options->pitch_variation_semitones;
            box->cue.max_instances = options->max_instances;
            box->cue.limit = static_cast<A::CueLimit>(options->limit);
            box->cue.cooldown_seconds = options->cooldown_seconds;
            box->cue.base.spatial = options->spatial != STURDY_FALSE;
        }
        out_cue->token = g_cues.add(std::move(box));
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_cue_release(SturdyAudioCue cue) {
    return guarded([&]() -> SturdyResult { return g_cues.release(cue.token); });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_cue_add_variation(SturdyAudioCue cue, SturdySound sound, float weight, float volume) {
    return guarded([&]() -> SturdyResult {
        CueBox *box = nullptr;
        if (const SturdyResult r = g_cues.get(cue.token, &box); r != STURDY_OK) return r;
        if (!(weight > 0.0f) || !std::isfinite(weight) || !(volume >= 0.0f) || !std::isfinite(volume)) return invalid("weight must be positive and volume not negative, both finite");
        std::shared_ptr<const A::SampleBuffer> buffer;
        if (const SturdyResult r = I::sound(sound, &buffer); r != STURDY_OK) return r;
        box->cue.variations.push_back(A::CueVariation{std::move(buffer), weight, volume});
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_cue_player_create(SturdyEngine engine, uint64_t seed, SturdyAudioCuePlayer *out_player) {
    return guarded([&]() -> SturdyResult {
        if (out_player == nullptr) return invalid("out_player must not be null");
        SFT::Engine::AudioWorld *world = nullptr;
        if (const SturdyResult r = I::world(engine, &world); r != STURDY_OK) return r;
        auto box = std::make_unique<CuePlayerBox>();
        box->world = world;
        box->player = std::make_unique<A::CuePlayer>(*world->sounds(), seed);
        out_player->token = g_cue_players.add(std::move(box));
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_cue_player_release(SturdyAudioCuePlayer player) {
    return guarded([&]() -> SturdyResult { return g_cue_players.release(player.token); });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_cue_play(SturdyAudioCuePlayer player, SturdyAudioCue cue, double now_seconds, const SturdyPlayOptions *options,
                                                   const SturdyAudioBus *bus, SturdyBool *out_played, SturdyVoice *out_voice) {
    return guarded([&]() -> SturdyResult {
        CuePlayerBox *pbox = nullptr;
        CueBox *cbox = nullptr;
        if (const SturdyResult r = g_cue_players.get(player.token, &pbox); r != STURDY_OK) return r;
        if (const SturdyResult r = g_cues.get(cue.token, &cbox); r != STURDY_OK) return r;
        if (!std::isfinite(now_seconds)) return invalid("now_seconds must be finite");
        A::PlayParams overrides;
        if (options != nullptr) {
            if (options->struct_size < sizeof(SturdyPlayOptions)) return set_error(STURDY_ERROR_UNSUPPORTED_STRUCT_SIZE, "SturdyPlayOptions::struct_size is too small");
            if (!finite_all(options->position, 3) || !std::isfinite(options->volume) || !std::isfinite(options->pitch) || !std::isfinite(options->delay_seconds)) {
                return invalid("the play options must be finite");
            }
            overrides.volume = options->volume > 0.0f ? options->volume : 1.0f;
            overrides.pitch = options->pitch > 0.0f ? options->pitch : 1.0f;
            overrides.position = {options->position[0], options->position[1], options->position[2]};
            overrides.start_delay_seconds = std::max(options->delay_seconds, 0.0f);
        }
        if (bus != nullptr) overrides.bus = bus->id;
        A::SoundHandle handle = pbox->player->play(cbox->cue, now_seconds, overrides);
        if (out_played != nullptr) *out_played = handle.valid() ? STURDY_TRUE : STURDY_FALSE;
        if (out_voice != nullptr && handle.valid()) *out_voice = I::new_voice(std::move(handle));
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_cue_active_instances(SturdyAudioCuePlayer player, SturdyAudioCue cue, uint32_t *out_count) {
    return guarded([&]() -> SturdyResult {
        CuePlayerBox *pbox = nullptr;
        CueBox *cbox = nullptr;
        if (const SturdyResult r = g_cue_players.get(player.token, &pbox); r != STURDY_OK) return r;
        if (const SturdyResult r = g_cues.get(cue.token, &cbox); r != STURDY_OK) return r;
        if (out_count == nullptr) return invalid("out_count must not be null");
        *out_count = pbox->player->active_instances(cbox->cue);
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_cue_stop_all(SturdyAudioCuePlayer player, SturdyAudioCue cue, float fade_seconds) {
    return guarded([&]() -> SturdyResult {
        CuePlayerBox *pbox = nullptr;
        CueBox *cbox = nullptr;
        if (const SturdyResult r = g_cue_players.get(player.token, &pbox); r != STURDY_OK) return r;
        if (const SturdyResult r = g_cues.get(cue.token, &cbox); r != STURDY_OK) return r;
        if (!std::isfinite(fade_seconds) || fade_seconds < 0.0f) return invalid("fade_seconds must be finite and not negative");
        pbox->player->stop_all(cbox->cue, fade_seconds);
        return STURDY_OK;
    });
}

// ---- images --------------------------------------------------------------------------------------------------------------------------------

SturdyResult STURDY_ABI_CALL sturdy_audio_render_waveform(SturdySound sound, uint64_t start_frame, uint64_t end_frame, uint32_t width, uint32_t height, uint32_t background,
                                                          uint32_t wave, SturdyBool stacked, uint8_t *out_rgba, uint64_t capacity) {
    return guarded([&]() -> SturdyResult {
        if (!image_size_ok(width, height)) return invalid("width and height must be 1 to 16384");
        std::shared_ptr<const A::SampleBuffer> buffer;
        if (const SturdyResult r = I::sound(sound, &buffer); r != STURDY_OK) return r;
        const uint64_t frames = buffer->frames();
        if (end_frame == 0) end_frame = frames;
        if (start_frame >= end_frame || end_frame > frames) return set_error(STURDY_ERROR_OUT_OF_RANGE, "the frame range is empty or beyond the sound");
        A::WaveformStyle style;
        style.background = colour(background, style.background);
        style.wave = colour(wave, style.wave);
        style.channels = stacked != STURDY_FALSE ? A::ChannelArrangement::Stacked : A::ChannelArrangement::Merged;
        return write_rgba(A::render_waveform(*buffer, start_frame, end_frame, width, height, style), out_rgba, capacity);
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_render_spectrogram(SturdySound sound, uint64_t start_frame, uint64_t end_frame, uint32_t width, uint32_t height, uint32_t scale,
                                                             uint32_t color_map, float db_floor, float db_ceiling, uint8_t *out_rgba, uint64_t capacity) {
    return guarded([&]() -> SturdyResult {
        if (!image_size_ok(width, height) || scale > 2 || color_map > 5 || !std::isfinite(db_floor) || !std::isfinite(db_ceiling) || !(db_ceiling > db_floor)) {
            return invalid("need a size of 1 to 16384, scale 0 to 2, color_map 0 to 5 and db_floor < db_ceiling");
        }
        std::shared_ptr<const A::SampleBuffer> buffer;
        if (const SturdyResult r = I::sound(sound, &buffer); r != STURDY_OK) return r;
        const uint64_t frames = buffer->frames();
        if (end_frame == 0) end_frame = frames;
        if (start_frame >= end_frame || end_frame > frames) return set_error(STURDY_ERROR_OUT_OF_RANGE, "the frame range is empty or beyond the sound");
        A::SpectrogramOptions options;
        options.columns = width;
        options.rows = height;
        options.scale = static_cast<A::FrequencyScale>(scale);
        options.db_floor = db_floor;
        options.db_ceiling = db_ceiling;
        const A::Spectrogram spectrogram = A::compute_spectrogram(*buffer, start_frame, end_frame, options);
        return write_rgba(A::render_spectrogram(spectrogram, width, height, static_cast<A::ColorMap>(color_map)), out_rgba, capacity);
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_render_oscilloscope(const float *samples, uint64_t count, uint32_t width, uint32_t height, uint32_t trace, uint32_t background,
                                                              SturdyBool trigger, uint8_t *out_rgba, uint64_t capacity) {
    return guarded([&]() -> SturdyResult {
        if (!image_size_ok(width, height)) return invalid("width and height must be 1 to 16384");
        if (const SturdyResult r = check_samples(samples, count); r != STURDY_OK) return r;
        return write_rgba(A::render_oscilloscope(std::span<const float>(samples, count), width, height, colour(trace, 0x6BE675FF), colour(background, 0x0B120DFF),
                                                  trigger != STURDY_FALSE),
                          out_rgba, capacity);
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_render_goniometer(const float *left, const float *right, uint64_t count, uint32_t size, uint32_t trace, uint32_t background,
                                                            uint8_t *out_rgba, uint64_t capacity) {
    return guarded([&]() -> SturdyResult {
        if (!image_size_ok(size, size)) return invalid("size must be 1 to 16384");
        if (const SturdyResult r = check_samples(left, count); r != STURDY_OK) return r;
        if (const SturdyResult r = check_samples(right, count); r != STURDY_OK) return r;
        return write_rgba(A::render_goniometer(std::span<const float>(left, count), std::span<const float>(right, count), size, colour(trace, 0x6BE675FF),
                                               colour(background, 0x0B120DFF)),
                          out_rgba, capacity);
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_render_bars(const float *values, uint32_t count, uint32_t width, uint32_t height, uint32_t bar, uint32_t background, uint32_t gap,
                                                      uint8_t *out_rgba, uint64_t capacity) {
    return guarded([&]() -> SturdyResult {
        if (!image_size_ok(width, height) || count == 0 || count > 65536) return invalid("need a size of 1 to 16384 and 1 to 65536 values");
        if (const SturdyResult r = check_samples(values, count); r != STURDY_OK) return r;
        return write_rgba(A::render_bars(std::span<const float>(values, count), width, height, colour(bar, 0x4FA3D8FF), 0xFFFFFFFF, colour(background, 0x11161BFF), gap),
                          out_rgba, capacity);
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_stereo_correlation(const float *left, const float *right, uint64_t count, float *out_correlation) {
    return guarded([&]() -> SturdyResult {
        if (out_correlation == nullptr) return invalid("out_correlation must not be null");
        if (const SturdyResult r = check_samples(left, count); r != STURDY_OK) return r;
        if (const SturdyResult r = check_samples(right, count); r != STURDY_OK) return r;
        *out_correlation = A::stereo_correlation(std::span<const float>(left, count), std::span<const float>(right, count));
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_audio_write_png(const char *path, const uint8_t *rgba, uint32_t width, uint32_t height) {
    return guarded([&]() -> SturdyResult {
        if (path == nullptr || rgba == nullptr || !image_size_ok(width, height)) return invalid("path and rgba must not be null and the size must be 1 to 16384");
        A::Image image;
        image.width = width;
        image.height = height;
        image.rgba.assign(rgba, rgba + static_cast<std::size_t>(width) * height * 4);
        auto written = A::write_png(path, image);
        if (!written) return set_error(STURDY_ERROR_NOT_AVAILABLE, written.error().cpp_string().c_str());
        return STURDY_OK;
    });
}

} // extern "C"
