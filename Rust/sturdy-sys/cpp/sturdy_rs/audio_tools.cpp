#include "sturdy_rs/audio_tools.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>

#include <Audio/Spectral.hpp>
#include <Audio/Waveform.hpp>

#include "sturdy_rs/audio_tools_bridge.h"

namespace sturdy_rs::audio_tools {
    namespace {

        namespace A = SFT::Audio;

        constexpr std::uint64_t max_samples = 1ull << 28;

        [[noreturn]] void fail(const char *message) { throw std::invalid_argument(message); }

        [[nodiscard]] bool finite_all(rust::Slice<const float> values) noexcept {
            return std::ranges::all_of(values, [](float v) { return std::isfinite(v); });
        }

        void check_samples(rust::Slice<const float> samples) {
            if (samples.empty() || samples.size() > max_samples) {
                fail("samples must number 1 to 2^28");
            }
            if (!finite_all(samples)) {
                fail("samples must be finite");
            }
        }

        [[nodiscard]] std::span<const float> span_of(rust::Slice<const float> s) noexcept { return {s.data(), s.size()}; }

        [[nodiscard]] A::StftSettings settings_of(const StftDesc &d) {
            if (d.window_type > 10 || d.window_size < 2 || d.window_size > (1u << 22) || d.hop == 0) {
                fail("invalid STFT options");
            }
            A::StftSettings s;
            s.window_size = d.window_size;
            s.hop = d.hop;
            s.fft_size = d.fft_size;
            s.window = static_cast<A::WindowType>(d.window_type);
            s.center = d.center;
            return s;
        }

        [[nodiscard]] FramesDesc frames_of(const A::SpectrumFrames &f) {
            FramesDesc out{};
            out.frames = f.frames;
            out.columns = f.bins;
            out.data.reserve(f.data.size());
            for (const float v : f.data) out.data.push_back(v);
            return out;
        }

        template <class T>
        [[nodiscard]] rust::Vec<float> floats(const std::vector<T> &values) {
            rust::Vec<float> out;
            out.reserve(values.size());
            for (const float v : values) out.push_back(v);
            return out;
        }

        template <class Fn>
        [[nodiscard]] rust::Vec<float> same_size(rust::Slice<const float> samples, Fn &&fn) {
            check_samples(samples);
            const std::vector<float> result = fn(span_of(samples));
            if (result.size() != samples.size()) {
                fail("the result has an unexpected size");
            }
            return floats(result);
        }

        [[nodiscard]] std::string str(rust::Str s) { return std::string(s.data(), s.size()); }

        [[nodiscard]] A::Quantize quantize_of(std::uint8_t q) noexcept { return q == 2 ? A::Quantize::NextBar : q == 1 ? A::Quantize::NextBeat : A::Quantize::Immediate; }

        [[nodiscard]] A::MusicTrack track_of(const TrackDesc &d, std::uint32_t sample_rate, std::shared_ptr<const A::SampleBuffer> buffer) {
            if (!std::isfinite(d.bpm) || d.bpm < 0.0 || !std::isfinite(d.first_beat_seconds) || !std::isfinite(d.volume)) {
                fail("the track's numbers must be finite");
            }
            A::MusicTrack track = buffer ? A::buffer_track(std::move(buffer), sample_rate, d.looping, d.bpm) : A::stream_track(str(d.path), sample_rate, d.looping, d.bpm);
            if (!d.name.empty()) {
                track.name = SFT::UString::from_c_str(std::string(d.name).c_str());
            }
            track.beats_per_bar = d.beats_per_bar != 0 ? d.beats_per_bar : 4;
            track.first_beat_seconds = d.first_beat_seconds;
            track.volume = d.volume > 0.0f ? d.volume : 1.0f;
            return track;
        }

        [[nodiscard]] A::TempoChange change_of(const TempoChangeDesc &c) {
            if (!std::isfinite(c.beat) || c.beat < 0.0 || !(c.bpm > 0.0) || !std::isfinite(c.bpm) || c.beats_per_bar == 0 || c.beats_per_bar > 64) {
                fail("a tempo change needs a non-negative beat, a positive bpm and 1 to 64 beats per bar");
            }
            return A::TempoChange{c.beat, c.bpm, c.beats_per_bar};
        }

        [[nodiscard]] ImageDesc image_of(const A::Image &image) {
            if (image.empty()) {
                throw std::runtime_error("the image could not be drawn");
            }
            ImageDesc out{};
            out.width = image.width;
            out.height = image.height;
            out.rgba.reserve(image.rgba.size());
            for (const std::uint8_t b : image.rgba) out.rgba.push_back(b);
            return out;
        }

        void check_size(std::uint32_t width, std::uint32_t height) {
            if (width == 0 || height == 0 || width > 16384 || height > 16384) {
                fail("width and height must be 1 to 16384");
            }
        }

        [[nodiscard]] std::uint32_t colour(std::uint32_t value, std::uint32_t fallback) noexcept { return value != 0 ? value : fallback; }

        struct FrameRange {
            std::uint64_t start;
            std::uint64_t end;
        };

        [[nodiscard]] FrameRange range_of(const A::SampleBuffer &buffer, std::uint64_t start, std::uint64_t end) {
            const std::uint64_t frames = buffer.frames();
            if (end == 0) {
                end = frames;
            }
            if (start >= end || end > frames) {
                throw std::out_of_range("the frame range is empty or beyond the sound");
            }
            return {start, end};
        }

    } // namespace

    FramesDesc mel_spectrogram(rust::Slice<const float> samples, std::uint32_t sample_rate, const StftDesc &stft, std::uint32_t bands, float low_hz, float high_hz,
                               bool decibels) {
        check_samples(samples);
        if (bands == 0 || bands > 1024 || sample_rate == 0 || !std::isfinite(low_hz) || !std::isfinite(high_hz) || low_hz < 0.0f || high_hz < 0.0f) {
            fail("invalid mel arguments");
        }
        A::Stft transform(settings_of(stft));
        A::SpectrumFrames mel = A::mel_spectrogram(transform.magnitude(span_of(samples), sample_rate), bands, low_hz, high_hz);
        if (decibels) {
            A::to_decibels(mel.data);
        }
        return frames_of(mel);
    }

    FramesDesc mfcc(rust::Slice<const float> samples, std::uint32_t sample_rate, const StftDesc &stft, std::uint32_t bands, std::uint32_t coefficients) {
        check_samples(samples);
        if (bands == 0 || bands > 1024 || coefficients == 0 || coefficients > bands || sample_rate == 0) {
            fail("need 1 <= coefficients <= bands <= 1024");
        }
        A::Stft transform(settings_of(stft));
        A::SpectrumFrames mel = A::mel_spectrogram(transform.magnitude(span_of(samples), sample_rate), bands);
        A::to_decibels(mel.data);
        return frames_of(A::mfcc(mel, coefficients));
    }

    FramesDesc chromagram(rust::Slice<const float> samples, std::uint32_t sample_rate, const StftDesc &stft, float low_hz, float high_hz) {
        check_samples(samples);
        if (sample_rate == 0 || !std::isfinite(low_hz) || !std::isfinite(high_hz) || low_hz < 0.0f || high_hz < 0.0f) {
            fail("invalid chromagram arguments");
        }
        A::Stft transform(settings_of(stft));
        return frames_of(A::chromagram(transform.magnitude(span_of(samples), sample_rate), low_hz > 0.0f ? low_hz : 55.0f, high_hz > 0.0f ? high_hz : 5000.0f));
    }

    rust::Vec<BandDesc> octave_bands(rust::Slice<const float> magnitudes, std::uint32_t fft_size, std::uint32_t sample_rate, std::uint32_t bands_per_octave, float low_hz,
                                     float high_hz) {
        if (fft_size < 2 || magnitudes.size() != fft_size / 2 + 1 || sample_rate == 0 || bands_per_octave == 0 || bands_per_octave > 24 || !(low_hz > 0.0f) || !(high_hz > low_hz) ||
            !finite_all(magnitudes)) {
            fail("need a finite spectrum of fft_size / 2 + 1 bins, a sample rate, 1 to 24 bands per octave and 0 < low_hz < high_hz");
        }
        rust::Vec<BandDesc> out;
        for (const A::BandLevel &l : A::octave_bands(span_of(magnitudes), fft_size, sample_rate, bands_per_octave, low_hz, high_hz)) {
            out.push_back(BandDesc{l.center_hz, l.low_hz, l.high_hz, l.level_db});
        }
        return out;
    }

    rust::Vec<PeakDesc> find_spectral_peaks(rust::Slice<const float> magnitudes, std::uint32_t fft_size, std::uint32_t sample_rate, std::uint32_t max_peaks,
                                            float min_magnitude) {
        if (fft_size < 2 || magnitudes.size() != fft_size / 2 + 1 || sample_rate == 0 || max_peaks == 0 || !std::isfinite(min_magnitude) || !finite_all(magnitudes)) {
            fail("need a finite spectrum of fft_size / 2 + 1 bins, a sample rate, max_peaks and a finite minimum");
        }
        rust::Vec<PeakDesc> out;
        for (const auto &p : A::find_spectral_peaks(span_of(magnitudes), fft_size, sample_rate, max_peaks, min_magnitude)) {
            out.push_back(PeakDesc{p.frequency_hz, p.magnitude});
        }
        return out;
    }

    PsdDesc welch_psd(rust::Slice<const float> samples, std::uint32_t sample_rate, std::uint32_t segment, float overlap, std::uint32_t window_type) {
        check_samples(samples);
        if (sample_rate == 0 || segment < 2 || segment > (1u << 22) || !(overlap >= 0.0f && overlap < 1.0f) || window_type > 10 || samples.size() < segment) {
            fail("need a sample rate, 2 <= segment <= 2^22 <= the sample count, 0 <= overlap < 1 and a known window");
        }
        const A::PowerSpectrum psd = A::welch_psd(span_of(samples), sample_rate, segment, overlap, static_cast<A::WindowType>(window_type));
        return PsdDesc{floats(psd.frequencies), floats(psd.density)};
    }

    rust::Vec<float> autocorrelation(rust::Slice<const float> samples, std::uint64_t max_lag, bool normalize) {
        check_samples(samples);
        if (max_lag >= samples.size()) {
            fail("max_lag must be below the sample count");
        }
        return floats(A::autocorrelation(span_of(samples), max_lag, normalize));
    }

    rust::Vec<float> cross_correlation(rust::Slice<const float> a, rust::Slice<const float> b) {
        check_samples(a);
        check_samples(b);
        return floats(A::cross_correlation(span_of(a), span_of(b)));
    }

    rust::Vec<float> fast_convolve(rust::Slice<const float> a, rust::Slice<const float> b) {
        check_samples(a);
        check_samples(b);
        return floats(A::fast_convolve(span_of(a), span_of(b)));
    }

    rust::Vec<float> analytic_envelope(rust::Slice<const float> samples) {
        return same_size(samples, [](std::span<const float> s) { return A::analytic_envelope(s); });
    }
    rust::Vec<float> real_cepstrum(rust::Slice<const float> samples) {
        return same_size(samples, [](std::span<const float> s) { return A::real_cepstrum(s); });
    }
    rust::Vec<float> dct2(rust::Slice<const float> samples) {
        return same_size(samples, [](std::span<const float> s) { return A::dct2(s); });
    }
    rust::Vec<float> idct2(rust::Slice<const float> coefficients) {
        return same_size(coefficients, [](std::span<const float> s) { return A::idct2(s); });
    }

    rust::Vec<PitchDesc> track_pitch(rust::Slice<const float> samples, std::uint32_t sample_rate, std::uint32_t window, std::uint32_t hop, float min_hz, float max_hz,
                                     float threshold) {
        check_samples(samples);
        if (sample_rate == 0 || window < 16 || window > (1u << 20) || hop == 0 || !(min_hz > 0.0f) || !(max_hz > min_hz) || !(threshold > 0.0f && threshold < 1.0f)) {
            fail("need a sample rate, a window of 16 to 2^20, a hop, 0 < min_hz < max_hz and 0 < threshold < 1");
        }
        rust::Vec<PitchDesc> out;
        for (const auto &f : A::track_pitch(span_of(samples), sample_rate, window, hop, min_hz, max_hz, threshold)) {
            out.push_back(PitchDesc{f.seconds, f.frequency_hz, f.confidence});
        }
        return out;
    }

    float frequency_to_midi(float hz) { return hz > 0.0f && std::isfinite(hz) ? A::frequency_to_midi(hz) : 0.0f; }
    float midi_to_frequency(float note) { return std::isfinite(note) ? A::midi_to_frequency(note) : 0.0f; }

    WindowPropsDesc window_properties(std::uint32_t window_type, std::uint32_t size, float parameter) {
        if (window_type > 10 || size < 2 || size > (1u << 22) || !std::isfinite(parameter)) {
            fail("need a known window, a size of 2 to 2^22 and a finite parameter");
        }
        const A::WindowProperties p = A::window_properties(A::make_window(static_cast<A::WindowType>(window_type), size, true, parameter));
        return WindowPropsDesc{p.coherent_gain, p.power_gain, p.noise_bandwidth_bins};
    }

    std::unique_ptr<TempoObj> tempo_new_constant(double bpm, std::uint32_t beats_per_bar, double first_beat_seconds) {
        if (!(bpm > 0.0) || !std::isfinite(bpm) || beats_per_bar == 0 || beats_per_bar > 64 || !std::isfinite(first_beat_seconds)) {
            fail("need a positive finite bpm, 1 to 64 beats per bar and a finite first beat");
        }
        auto object = std::make_unique<TempoObj>();
        object->map = A::TempoMap::constant(bpm, beats_per_bar, first_beat_seconds);
        return object;
    }

    std::unique_ptr<TempoObj> tempo_new(rust::Slice<const TempoChangeDesc> changes, double first_beat_seconds) {
        if (changes.empty() || changes.size() > 65536 || !std::isfinite(first_beat_seconds)) {
            fail("need 1 to 65536 changes and a finite first beat");
        }
        std::vector<A::TempoChange> list;
        for (std::size_t i = 0; i < changes.size(); ++i) {
            if (i > 0 && !(changes[i].beat > changes[i - 1].beat)) {
                fail("tempo changes must have ascending beats");
            }
            list.push_back(change_of(changes[i]));
        }
        auto object = std::make_unique<TempoObj>();
        object->map = A::TempoMap(std::move(list), first_beat_seconds);
        return object;
    }

    void tempo_add(TempoObj &tempo, const TempoChangeDesc &change) { tempo.map.add(change_of(change)); }

    void tempo_set_first_beat(TempoObj &tempo, double seconds) {
        if (!std::isfinite(seconds)) {
            fail("the first beat must be finite");
        }
        tempo.map.set_first_beat_seconds(seconds);
    }

    double tempo_query(const TempoObj &tempo, std::uint8_t query, double value) {
        if (!std::isfinite(value)) {
            fail("the input must be finite");
        }
        if (tempo.map.empty()) {
            throw std::runtime_error("the tempo map has no tempo");
        }
        const A::TempoMap &m = tempo.map;
        switch (query) {
            case 0: return m.seconds_at_beat(value);
            case 1: return m.beat_at_seconds(value);
            case 2: return m.bpm_at_beat(value);
            case 3: return m.beats_per_bar_at(value);
            case 4: return m.next_beat(value);
            case 5: return m.next_bar(value);
            case 6: return m.beat_at_or_after(value);
            case 7: return m.bar_at_or_after(value);
            case 8: return m.beat_in_bar(value);
            case 9: return m.bar_at(value);
            default: fail("unknown tempo query");
        }
    }

    rust::Vec<double> tempo_beat_seconds(const TempoObj &tempo, double first_beat, double last_beat, std::uint32_t every_n) {
        if (!std::isfinite(first_beat) || !std::isfinite(last_beat) || first_beat < 0.0 || last_beat < first_beat || every_n == 0 || (last_beat - first_beat) / every_n > 100000.0) {
            fail("need 0 <= first_beat <= last_beat, every_n >= 1 and at most 100000 beats");
        }
        if (tempo.map.empty()) {
            throw std::runtime_error("the tempo map has no tempo");
        }
        rust::Vec<double> out;
        for (const A::MarkerSpec &spec : tempo.map.beat_markers(first_beat, last_beat, every_n)) {
            out.push_back(spec.seconds);
        }
        return out;
    }

    std::unique_ptr<MusicObj> music_new(const SystemBox &system, std::uint32_t bus) {
        auto object = std::make_unique<MusicObj>();
        object->sample_rate = system.engine->config().sample_rate;
        object->player = std::make_unique<A::MusicPlayer>(*system.world->sounds(), bus);
        return object;
    }

    bool music_play_path(MusicObj &music, const TrackDesc &track, float crossfade_seconds, std::uint8_t quantize) {
        if (track.path.empty() || !std::isfinite(crossfade_seconds) || crossfade_seconds < 0.0f) {
            fail("a track needs a path, and the crossfade must be finite and not negative");
        }
        return music.player->play(track_of(track, music.sample_rate, nullptr), A::MusicTransition{crossfade_seconds, quantize_of(quantize)});
    }

    bool music_play_sound(MusicObj &music, const TrackDesc &track, const SoundObj &sound, float crossfade_seconds, std::uint8_t quantize) {
        if (!std::isfinite(crossfade_seconds) || crossfade_seconds < 0.0f) {
            fail("the crossfade must be finite and not negative");
        }
        return music.player->play(track_of(track, music.sample_rate, sound.buffer), A::MusicTransition{crossfade_seconds, quantize_of(quantize)});
    }

    void music_queue_path(MusicObj &music, const TrackDesc &track, float crossfade_seconds) {
        if (track.path.empty() || !std::isfinite(crossfade_seconds) || crossfade_seconds < 0.0f) {
            fail("a track needs a path, and the crossfade must be finite and not negative");
        }
        music.player->queue(track_of(track, music.sample_rate, nullptr), crossfade_seconds);
    }

    void music_queue_sound(MusicObj &music, const TrackDesc &track, const SoundObj &sound, float crossfade_seconds) {
        if (!std::isfinite(crossfade_seconds) || crossfade_seconds < 0.0f) {
            fail("the crossfade must be finite and not negative");
        }
        music.player->queue(track_of(track, music.sample_rate, sound.buffer), crossfade_seconds);
    }

    void music_stop(MusicObj &music, float fade_seconds) {
        if (std::isfinite(fade_seconds) && fade_seconds >= 0.0f) {
            music.player->stop(fade_seconds);
        }
    }
    void music_pause(MusicObj &music) { music.player->pause(); }
    void music_resume(MusicObj &music) { music.player->resume(); }
    void music_set_volume(MusicObj &music, float volume, float fade_seconds) {
        if (std::isfinite(volume) && volume >= 0.0f && std::isfinite(fade_seconds) && fade_seconds >= 0.0f) {
            music.player->set_volume(volume, fade_seconds);
        }
    }

    std::uint64_t music_play_stinger(MusicObj &music, const SoundObj &stinger, std::uint8_t quantize, float volume) {
        if (!std::isfinite(volume) || volume < 0.0f) {
            return 0;
        }
        const A::SoundHandle handle = music.player->play_stinger(stinger.buffer, quantize_of(quantize), volume);
        return handle.valid() ? handle.voice() : 0;
    }

    void music_update(MusicObj &music) { music.player->update(); }
    bool music_playing(const MusicObj &music) { return music.player->playing(); }
    rust::String music_current_name(const MusicObj &music) { return rust::String::lossy(music.player->current_name().cpp_string()); }
    std::uint64_t music_current_voice(const MusicObj &music) {
        const A::SoundHandle handle = music.player->current();
        return handle.valid() ? handle.voice() : 0;
    }
    double music_beat_position(const MusicObj &music) { return music.player->beat_position(); }
    double music_seconds_to_next(const MusicObj &music, std::uint8_t quantize) { return music.player->seconds_to_next(quantize_of(quantize)); }

    std::unique_ptr<CueObj> cue_new(rust::Str name, const CueDesc &options) {
        if (options.selection > 3 || options.limit > 1 || !std::isfinite(options.volume) || !std::isfinite(options.volume_variation) || !std::isfinite(options.pitch) ||
            !(options.pitch > 0.0f) || !std::isfinite(options.pitch_variation_semitones) || !std::isfinite(options.cooldown_seconds)) {
            fail("invalid cue options");
        }
        auto object = std::make_unique<CueObj>();
        object->cue.name = SFT::UString::from_c_str(str(name).c_str());
        object->cue.selection = static_cast<A::CueSelection>(options.selection);
        object->cue.volume = options.volume;
        object->cue.volume_variation = options.volume_variation;
        object->cue.pitch = options.pitch;
        object->cue.pitch_variation_semitones = options.pitch_variation_semitones;
        object->cue.max_instances = options.max_instances;
        object->cue.limit = static_cast<A::CueLimit>(options.limit);
        object->cue.cooldown_seconds = options.cooldown_seconds;
        object->cue.base.spatial = options.spatial;
        return object;
    }

    void cue_add_variation(CueObj &cue, const SoundObj &sound, float weight, float volume) {
        if (!(weight > 0.0f) || !std::isfinite(weight) || !(volume >= 0.0f) || !std::isfinite(volume)) {
            fail("weight must be positive and volume not negative, both finite");
        }
        cue.cue.variations.push_back(A::CueVariation{sound.buffer, weight, volume});
    }

    std::unique_ptr<CuePlayerObj> cue_player_new(const SystemBox &system, std::uint64_t seed) {
        auto object = std::make_unique<CuePlayerObj>();
        object->player = std::make_unique<A::CuePlayer>(*system.world->sounds(), seed);
        return object;
    }

    std::uint64_t cue_play(CuePlayerObj &player, const CueObj &cue, double now_seconds, float volume, float pitch, std::array<float, 3> position, float delay_seconds,
                           std::uint32_t bus) {
        if (!std::isfinite(now_seconds) || !std::isfinite(volume) || !std::isfinite(pitch) || !std::isfinite(delay_seconds) || !std::isfinite(position[0]) ||
            !std::isfinite(position[1]) || !std::isfinite(position[2])) {
            fail("the play numbers must be finite");
        }
        A::PlayParams overrides;
        overrides.volume = volume > 0.0f ? volume : 1.0f;
        overrides.pitch = pitch > 0.0f ? pitch : 1.0f;
        overrides.position = {position[0], position[1], position[2]};
        overrides.start_delay_seconds = std::max(delay_seconds, 0.0f);
        if (bus != 0xFFFFFFFFu) {
            overrides.bus = bus;
        }
        const A::SoundHandle handle = player.player->play(cue.cue, now_seconds, overrides);
        return handle.valid() ? handle.voice() : 0;
    }

    std::uint32_t cue_active_instances(CuePlayerObj &player, const CueObj &cue) { return player.player->active_instances(cue.cue); }

    void cue_stop_all(CuePlayerObj &player, const CueObj &cue, float fade_seconds) {
        if (std::isfinite(fade_seconds) && fade_seconds >= 0.0f) {
            player.player->stop_all(cue.cue, fade_seconds);
        }
    }

    ImageDesc render_waveform(const SoundObj &sound, std::uint64_t start_frame, std::uint64_t end_frame, std::uint32_t width, std::uint32_t height, std::uint32_t background,
                              std::uint32_t wave, bool stacked) {
        check_size(width, height);
        const FrameRange range = range_of(*sound.buffer, start_frame, end_frame);
        A::WaveformStyle style;
        style.background = colour(background, style.background);
        style.wave = colour(wave, style.wave);
        style.channels = stacked ? A::ChannelArrangement::Stacked : A::ChannelArrangement::Merged;
        return image_of(A::render_waveform(*sound.buffer, range.start, range.end, width, height, style));
    }

    ImageDesc render_spectrogram(const SoundObj &sound, std::uint64_t start_frame, std::uint64_t end_frame, std::uint32_t width, std::uint32_t height, std::uint32_t scale,
                                 std::uint32_t color_map, float db_floor, float db_ceiling) {
        check_size(width, height);
        if (scale > 2 || color_map > 5 || !std::isfinite(db_floor) || !std::isfinite(db_ceiling) || !(db_ceiling > db_floor)) {
            fail("need scale 0 to 2, color_map 0 to 5 and db_floor < db_ceiling");
        }
        const FrameRange range = range_of(*sound.buffer, start_frame, end_frame);
        A::SpectrogramOptions options;
        options.columns = width;
        options.rows = height;
        options.scale = static_cast<A::FrequencyScale>(scale);
        options.db_floor = db_floor;
        options.db_ceiling = db_ceiling;
        const A::Spectrogram spectrogram = A::compute_spectrogram(*sound.buffer, range.start, range.end, options);
        return image_of(A::render_spectrogram(spectrogram, width, height, static_cast<A::ColorMap>(color_map)));
    }

    ImageDesc render_oscilloscope(rust::Slice<const float> samples, std::uint32_t width, std::uint32_t height, std::uint32_t trace, std::uint32_t background, bool trigger) {
        check_size(width, height);
        check_samples(samples);
        return image_of(A::render_oscilloscope(span_of(samples), width, height, colour(trace, 0x6BE675FF), colour(background, 0x0B120DFF), trigger));
    }

    ImageDesc render_goniometer(rust::Slice<const float> left, rust::Slice<const float> right, std::uint32_t size, std::uint32_t trace, std::uint32_t background) {
        check_size(size, size);
        check_samples(left);
        check_samples(right);
        if (left.size() != right.size()) {
            fail("the channels must be the same length");
        }
        return image_of(A::render_goniometer(span_of(left), span_of(right), size, colour(trace, 0x6BE675FF), colour(background, 0x0B120DFF)));
    }

    ImageDesc render_bars(rust::Slice<const float> values, std::uint32_t width, std::uint32_t height, std::uint32_t bar, std::uint32_t background, std::uint32_t gap) {
        check_size(width, height);
        check_samples(values);
        if (values.size() > 65536) {
            fail("at most 65536 values");
        }
        return image_of(A::render_bars(span_of(values), width, height, colour(bar, 0x4FA3D8FF), 0xFFFFFFFF, colour(background, 0x11161BFF), gap));
    }

    float stereo_correlation(rust::Slice<const float> left, rust::Slice<const float> right) {
        check_samples(left);
        check_samples(right);
        if (left.size() != right.size()) {
            fail("the channels must be the same length");
        }
        return A::stereo_correlation(span_of(left), span_of(right));
    }

    void write_png(rust::Str path, rust::Slice<const std::uint8_t> rgba, std::uint32_t width, std::uint32_t height) {
        check_size(width, height);
        if (rgba.size() != static_cast<std::size_t>(width) * height * 4) {
            fail("rgba must hold width * height * 4 bytes");
        }
        A::Image image;
        image.width = width;
        image.height = height;
        image.rgba.assign(rgba.begin(), rgba.end());
        auto written = A::write_png(str(path), image);
        if (!written) {
            throw std::runtime_error(written.error().cpp_string());
        }
    }

} // namespace sturdy_rs::audio_tools
