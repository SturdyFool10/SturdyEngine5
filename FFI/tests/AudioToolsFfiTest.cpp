/// The audio tools through the C ABI: signal analysis, tempo maps, music, cues and waveform images. Headless (no device, no GPU).

#include <Foundation/Foundation.hpp>

#include <cmath>
#include <cstring>
#include <filesystem>
#include <numbers>
#include <string>
#include <vector>

#include <FFI/Sturdy.h>

namespace {

    int failures = 0;

    void check(bool condition, const char *description) {
        if (!condition) {
            SFT::Foundation::log_error("AudioToolsFfiTest: {}", description);
            ++failures;
        }
    }

    bool near(double a, double b, double tolerance = 1e-3) { return std::fabs(a - b) <= tolerance; }

    std::vector<float> sine(float hz, float seconds, uint32_t rate) {
        std::vector<float> out(static_cast<std::size_t>(seconds * rate));
        for (std::size_t i = 0; i < out.size(); ++i) out[i] = 0.5f * std::sin(2.0f * std::numbers::pi_v<float> * hz * static_cast<float>(i) / static_cast<float>(rate));
        return out;
    }

} // namespace

int main() {
    const uint32_t rate = 48000;
    const std::vector<float> a440 = sine(440.0f, 1.0f, rate);

    // ---- analysis -----------------------------------------------------------------------------------------------------------------------
    uint32_t frames = 0, bands = 0;
    check(sturdy_audio_mel_spectrogram(a440.data(), a440.size(), rate, nullptr, 40, 0, 0, STURDY_TRUE, nullptr, 0, &frames, &bands) == STURDY_OK && frames > 50 && bands == 40, "mel spectrogram sizes");
    std::vector<float> mel(static_cast<std::size_t>(frames) * bands);
    check(sturdy_audio_mel_spectrogram(a440.data(), a440.size(), rate, nullptr, 40, 0, 0, STURDY_TRUE, mel.data(), mel.size(), &frames, &bands) == STURDY_OK, "mel spectrogram");
    check(sturdy_audio_mel_spectrogram(a440.data(), a440.size(), rate, nullptr, 40, 0, 0, STURDY_TRUE, mel.data(), 10, &frames, &bands) == STURDY_ERROR_BUFFER_TOO_SMALL, "a short mel buffer is refused");
    check(sturdy_audio_mel_spectrogram(a440.data(), a440.size(), rate, nullptr, 0, 0, 0, STURDY_TRUE, nullptr, 0, &frames, &bands) == STURDY_ERROR_INVALID_ARGUMENT, "zero bands are refused");

    uint32_t mfcc_frames = 0, coefficients = 0;
    check(sturdy_audio_mfcc(a440.data(), a440.size(), rate, nullptr, 40, 13, nullptr, 0, &mfcc_frames, &coefficients) == STURDY_OK && coefficients == 13 && mfcc_frames == frames, "mfcc sizes");
    std::vector<float> mfcc(static_cast<std::size_t>(mfcc_frames) * coefficients);
    check(sturdy_audio_mfcc(a440.data(), a440.size(), rate, nullptr, 40, 13, mfcc.data(), mfcc.size(), &mfcc_frames, &coefficients) == STURDY_OK, "mfcc");

    uint32_t chroma_frames = 0;
    check(sturdy_audio_chromagram(a440.data(), a440.size(), rate, nullptr, 0, 0, nullptr, 0, &chroma_frames) == STURDY_OK && chroma_frames > 0, "chromagram sizes");
    std::vector<float> chroma(static_cast<std::size_t>(chroma_frames) * 12);
    check(sturdy_audio_chromagram(a440.data(), a440.size(), rate, nullptr, 0, 0, chroma.data(), chroma.size(), &chroma_frames) == STURDY_OK, "chromagram");
    std::size_t best = 0;
    for (std::size_t i = 0; i < 12; ++i) {
        if (chroma[(chroma_frames / 2) * 12 + i] > chroma[(chroma_frames / 2) * 12 + best]) best = i;
    }
    check(best == 9, "an A is heard as pitch class A");

    // One magnitude spectrum: the peak finder puts a peak near 440 Hz.
    uint32_t spec_frames = 0, spec_bins = 0;
    SturdyAudioStftOptions stft{};
    check(sturdy_audio_stft_options_init(&stft) == STURDY_OK, "stft options");
    stft.window_size = 4096;
    check(sturdy_audio_spectrogram(a440.data(), a440.size(), rate, &stft, nullptr, 0, &spec_frames, &spec_bins) == STURDY_OK, "spectrogram sizes");
    std::vector<float> spectrogram(static_cast<std::size_t>(spec_frames) * spec_bins);
    check(sturdy_audio_spectrogram(a440.data(), a440.size(), rate, &stft, spectrogram.data(), spectrogram.size(), &spec_frames, &spec_bins) == STURDY_OK, "spectrogram");
    const float *middle = spectrogram.data() + (spec_frames / 2) * spec_bins;
    SturdyAudioSpectralPeak peaks[4];
    uint64_t peak_count = 0;
    check(sturdy_audio_find_spectral_peaks(middle, spec_bins, 4096, rate, 4, 0.05f, peaks, 4, &peak_count) == STURDY_OK && peak_count >= 1 && near(peaks[0].frequency_hz, 440.0, 5.0), "a spectral peak sits at 440 Hz");
    SturdyAudioBandLevel levels[64];
    uint64_t level_count = 0;
    check(sturdy_audio_octave_bands(middle, spec_bins, 4096, rate, 3, 25.0f, 20000.0f, levels, 64, &level_count) == STURDY_OK && level_count > 10, "octave bands");

    std::vector<float> frequencies(2049), density(2049);
    uint64_t psd_count = 0;
    check(sturdy_audio_welch_psd(a440.data(), a440.size(), rate, 4096, 0.5f, 1, frequencies.data(), density.data(), frequencies.size(), &psd_count) == STURDY_OK && psd_count == 2049, "Welch PSD");
    std::size_t psd_peak = 0;
    for (std::size_t i = 0; i < psd_count; ++i) {
        if (density[i] > density[psd_peak]) psd_peak = i;
    }
    check(near(frequencies[psd_peak], 440.0, 15.0), "its peak is at 440 Hz");

    std::vector<float> ac(1000);
    uint64_t ac_count = 0;
    check(sturdy_audio_autocorrelation(a440.data(), 4800, 999, STURDY_TRUE, ac.data(), ac.size(), &ac_count) == STURDY_OK && ac_count == 1000 && near(ac[0], 1.0, 1e-3), "normalised autocorrelation starts at 1");
    check(sturdy_audio_autocorrelation(a440.data(), 100, 500, STURDY_TRUE, ac.data(), ac.size(), &ac_count) == STURDY_ERROR_INVALID_ARGUMENT, "a lag beyond the signal is refused");

    // Convolving with a unit impulse is the identity.
    const float impulse[1] = {1.0f};
    std::vector<float> convolved(4800);
    uint64_t convolved_count = 0;
    check(sturdy_audio_fast_convolve(a440.data(), 4800, impulse, 1, convolved.data(), convolved.size(), &convolved_count) == STURDY_OK && convolved_count == 4800 && near(convolved[100], a440[100], 1e-3), "convolving with an impulse changes nothing");
    std::vector<float> cross(9600);
    uint64_t cross_count = 0;
    check(sturdy_audio_cross_correlation(a440.data(), 4800, a440.data(), 4800, cross.data(), cross.size(), &cross_count) == STURDY_OK && cross_count == 9599, "cross-correlation has a + b - 1 values");

    std::vector<float> envelope(4800), cepstrum(4800), dct(4800), idct(4800);
    check(sturdy_audio_analytic_envelope(a440.data(), 4800, envelope.data(), envelope.size()) == STURDY_OK && near(envelope[2400], 0.5, 0.05), "the envelope of a 0.5 sine is about 0.5");
    check(sturdy_audio_real_cepstrum(a440.data(), 4800, cepstrum.data(), cepstrum.size()) == STURDY_OK, "cepstrum");
    check(sturdy_audio_dct2(a440.data(), 4800, dct.data(), dct.size()) == STURDY_OK && sturdy_audio_idct2(dct.data(), 4800, idct.data(), idct.size()) == STURDY_OK && near(idct[1234], a440[1234], 1e-3), "DCT round trip");
    check(sturdy_audio_dct2(a440.data(), 4800, dct.data(), 10) == STURDY_ERROR_BUFFER_TOO_SMALL, "a short DCT buffer is refused");

    SturdyAudioPitchFrame pitch[200];
    uint64_t pitch_count = 0;
    check(sturdy_audio_track_pitch(a440.data(), a440.size(), rate, 2048, 2048, 50.0f, 1500.0f, 0.15f, pitch, 200, &pitch_count) == STURDY_OK && pitch_count > 10 && near(pitch[pitch_count / 2].frequency_hz, 440.0, 5.0), "pitch tracking finds 440 Hz");

    float note = 0.0f, hz = 0.0f;
    check(sturdy_audio_frequency_to_midi(440.0f, &note) == STURDY_OK && near(note, 69.0, 1e-3) && sturdy_audio_midi_to_frequency(60.0f, &hz) == STURDY_OK && near(hz, 261.6256, 0.01), "hertz and MIDI notes");
    check(sturdy_audio_frequency_to_midi(-1.0f, &note) == STURDY_ERROR_INVALID_ARGUMENT, "a negative frequency is refused");
    float coherent = 0.0f, power = 0.0f, bandwidth = 0.0f;
    check(sturdy_audio_window_properties(1, 1024, 0.0f, &coherent, &power, &bandwidth) == STURDY_OK && near(coherent, 0.5, 0.01) && near(bandwidth, 1.5, 0.05), "a Hann window reads 0.5 and 1.5 bins");

    // ---- tempo maps -----------------------------------------------------------------------------------------------------------------------
    SturdyAudioTempoMap tempo{};
    check(sturdy_audio_tempo_map_create_constant(120.0, 4, 0.5, &tempo) == STURDY_OK, "a tempo map");
    double value = 0.0;
    uint32_t bar = 0;
    check(sturdy_audio_tempo_map_seconds_at_beat(tempo, 4.0, &value) == STURDY_OK && near(value, 2.5), "beat 4 at 120 bpm is 2 s after the first beat");
    check(sturdy_audio_tempo_map_beat_at_seconds(tempo, 2.5, &value) == STURDY_OK && near(value, 4.0), "and back");
    check(sturdy_audio_tempo_map_next_bar(tempo, 1.0, &value) == STURDY_OK && near(value, 4.0), "the next bar line after beat 1 is beat 4");
    check(sturdy_audio_tempo_map_beat_in_bar(tempo, 5.0, &value) == STURDY_OK && near(value, 1.0) && sturdy_audio_tempo_map_bar_at(tempo, 9.0, &bar) == STURDY_OK && bar == 2, "beat in bar, and the bar number");
    SturdyAudioTempoChange faster{16.0, 180.0, 3, 0};
    check(sturdy_audio_tempo_map_add(tempo, &faster) == STURDY_OK && sturdy_audio_tempo_map_bpm_at_beat(tempo, 20.0, &value) == STURDY_OK && near(value, 180.0), "a tempo change");
    check(sturdy_audio_tempo_map_create_constant(0.0, 4, 0.0, &tempo) == STURDY_ERROR_INVALID_ARGUMENT, "a zero tempo is refused");
    const SturdyAudioTempoChange descending[2] = {{0.0, 120.0, 4, 0}, {0.0, 100.0, 4, 0}};
    SturdyAudioTempoMap refused{};
    check(sturdy_audio_tempo_map_create(descending, 2, 0.0, &refused) == STURDY_ERROR_INVALID_ARGUMENT, "changes that do not ascend are refused");

    // ---- audio world: music, cues, voices ---------------------------------------------------------------------------------------------------
    SturdyAudioSystemOptions options{};
    check(sturdy_audio_system_options_init(&options) == STURDY_OK, "system options");
    options.config.open_device = STURDY_FALSE;
    options.config.sample_rate = rate;
    SturdyEngine system{};
    check(sturdy_audio_system_create(&options, &system) == STURDY_OK, "an audio system");

    std::vector<float> stereo(rate * 2 * 2);
    for (std::size_t i = 0; i < stereo.size() / 2; ++i) stereo[i * 2] = stereo[i * 2 + 1] = a440[i % a440.size()];
    SturdySound loop{};
    check(sturdy_sound_create(2, rate, stereo.data(), stereo.size() / 2, &loop) == STURDY_OK, "a sound");

    SturdyAudioMusicPlayer music{};
    check(sturdy_music_player_create(system, nullptr, &music) == STURDY_OK, "a music player");
    SturdyMusicTrack track{};
    check(sturdy_music_track_init(&track) == STURDY_OK && track.struct_size == sizeof(track), "track init");
    track.name = "theme";
    track.sound = loop;
    track.bpm = 120.0;
    SturdyBool started = STURDY_FALSE;
    check(sturdy_music_player_play(music, &track, 0.0f, STURDY_MUSIC_QUANTIZE_IMMEDIATE, &started) == STURDY_OK && started != STURDY_FALSE, "music starts");
    std::vector<float> block(256 * 2 * 8);
    for (int i = 0; i < 20; ++i) {
        (void)sturdy_audio_system_update(system, 0.005f, nullptr, nullptr);
        (void)sturdy_music_player_update(music);
        (void)sturdy_audio_system_pull(system, 0, block.data(), static_cast<uint32_t>(block.size()), 256);
    }
    SturdyBool playing = STURDY_FALSE;
    char name[32] = {};
    uint64_t length = 0;
    check(sturdy_music_player_playing(music, &playing) == STURDY_OK && playing != STURDY_FALSE, "it is playing");
    check(sturdy_music_player_current_name(music, name, sizeof(name), &length) == STURDY_OK && std::string(name) == "theme", "under its name");
    double beat = 0.0;
    check(sturdy_music_player_beat_position(music, &beat) == STURDY_OK && beat > 0.0, "and has a beat position");
    SturdyVoice music_voice{};
    check(sturdy_music_player_current_voice(music, &music_voice) == STURDY_OK, "its voice is reachable");
    check(sturdy_voice_release(music_voice) == STURDY_OK, "the voice handle goes");
    SturdyMusicTrack empty = track;
    empty.sound.token = 0;
    check(sturdy_music_player_play(music, &empty, 0.0f, STURDY_MUSIC_QUANTIZE_IMMEDIATE, &started) == STURDY_ERROR_INVALID_ARGUMENT, "a track with neither path nor sound is refused");
    check(sturdy_music_player_stop(music, 0.0f) == STURDY_OK && sturdy_music_player_release(music) == STURDY_OK, "music stops and goes");

    // A cue: two variations, at most one instance, a cooldown.
    SturdyAudioCueOptions cue_options{};
    check(sturdy_audio_cue_options_init(&cue_options) == STURDY_OK, "cue options");
    cue_options.selection = STURDY_CUE_ROUND_ROBIN;
    cue_options.max_instances = 1;
    cue_options.limit = STURDY_CUE_LIMIT_REJECT_NEW;
    cue_options.spatial = STURDY_FALSE;
    SturdyAudioCue cue{};
    check(sturdy_audio_cue_create("step", &cue_options, &cue) == STURDY_OK, "a cue");
    SturdyAudioCuePlayer cues{};
    check(sturdy_audio_cue_player_create(system, 7, &cues) == STURDY_OK, "a cue player");
    SturdyBool played = STURDY_TRUE;
    check(sturdy_audio_cue_play(cues, cue, 0.0, nullptr, nullptr, &played, nullptr) == STURDY_OK && played == STURDY_FALSE, "a cue with no variations plays nothing");
    check(sturdy_audio_cue_add_variation(cue, loop, 1.0f, 1.0f) == STURDY_OK && sturdy_audio_cue_add_variation(cue, loop, 0.0f, 1.0f) == STURDY_ERROR_INVALID_ARGUMENT, "variations, and a zero weight refused");
    SturdyVoice cue_voice{};
    check(sturdy_audio_cue_play(cues, cue, 0.0, nullptr, nullptr, &played, &cue_voice) == STURDY_OK && played != STURDY_FALSE, "the cue plays");
    uint32_t instances = 0;
    check(sturdy_audio_cue_active_instances(cues, cue, &instances) == STURDY_OK && instances == 1, "one instance is active");
    check(sturdy_audio_cue_play(cues, cue, 0.5, nullptr, nullptr, &played, nullptr) == STURDY_OK && played == STURDY_FALSE, "a second is rejected at the limit");
    check(sturdy_audio_cue_stop_all(cues, cue, 0.0f) == STURDY_OK, "stop all");
    check(sturdy_voice_release(cue_voice) == STURDY_OK, "cue voice released");

    // Beat markers on a voice.
    SturdyVoice marked{};
    SturdyPlayOptions play{};
    play.struct_size = sizeof(play);
    play.volume = 1.0f;
    play.pitch = 1.0f;
    check(sturdy_sound_play(system, loop, &play, &marked) == STURDY_OK && sturdy_audio_tempo_map_create_constant(120.0, 4, 0.0, &tempo) == STURDY_OK, "a voice and a fresh tempo map");
    check(sturdy_voice_add_beat_markers(marked, tempo, 0.0, 8.0, 2, "beat") == STURDY_OK, "beat markers are added");
    SturdyBool has = STURDY_FALSE;
    double at = 0.0;
    check(sturdy_voice_marker_info(marked, "beat2", &has, &at) == STURDY_OK, "marker lookup");
    check(sturdy_voice_add_beat_markers(marked, tempo, 4.0, 2.0, 1, "x") == STURDY_ERROR_INVALID_ARGUMENT, "a backwards range is refused");

    // ---- images -----------------------------------------------------------------------------------------------------------------------------
    std::vector<uint8_t> image(64 * 32 * 4);
    check(sturdy_audio_render_waveform(loop, 0, 0, 64, 32, 0, 0, STURDY_TRUE, image.data(), image.size()) == STURDY_OK, "a waveform is drawn");
    bool drawn = false;
    for (std::size_t i = 0; i + 4 < image.size(); i += 4) {
        if (std::memcmp(&image[i], &image[0], 4) != 0) drawn = true;
    }
    check(drawn, "and is not one flat colour");
    check(sturdy_audio_render_waveform(loop, 0, 0, 64, 32, 0, 0, STURDY_TRUE, image.data(), 10) == STURDY_ERROR_BUFFER_TOO_SMALL, "a short image buffer is refused");
    check(sturdy_audio_render_waveform(loop, 100, 50, 64, 32, 0, 0, STURDY_TRUE, image.data(), image.size()) == STURDY_ERROR_OUT_OF_RANGE, "an inverted frame range is refused");
    check(sturdy_audio_render_spectrogram(loop, 0, 0, 64, 32, 1, 2, -90.0f, 0.0f, image.data(), image.size()) == STURDY_OK, "a spectrogram image");
    check(sturdy_audio_render_oscilloscope(a440.data(), 2000, 64, 32, 0, 0, STURDY_TRUE, image.data(), image.size()) == STURDY_OK, "an oscilloscope");
    std::vector<uint8_t> square(32 * 32 * 4);
    check(sturdy_audio_render_goniometer(a440.data(), a440.data(), 2000, 32, 0, 0, square.data(), square.size()) == STURDY_OK, "a goniometer");
    const float bar_values[4] = {0.1f, 0.5f, 0.9f, 0.3f};
    check(sturdy_audio_render_bars(bar_values, 4, 64, 32, 0, 0, 1, image.data(), image.size()) == STURDY_OK, "bars");
    float correlation = 0.0f;
    check(sturdy_audio_stereo_correlation(a440.data(), a440.data(), 4800, &correlation) == STURDY_OK && near(correlation, 1.0, 1e-3), "identical channels correlate fully");
    const auto png = std::filesystem::temp_directory_path() / "sturdy_audio_tools_test.png";
    check(sturdy_audio_write_png(png.string().c_str(), image.data(), 64, 32) == STURDY_OK && std::filesystem::file_size(png) > 50, "a PNG is written");
    std::filesystem::remove(png);

    check(sturdy_voice_release(marked) == STURDY_OK && sturdy_audio_cue_player_release(cues) == STURDY_OK && sturdy_audio_cue_release(cue) == STURDY_OK, "handles are released");
    check(sturdy_audio_tempo_map_release(tempo) == STURDY_OK && sturdy_sound_release(loop) == STURDY_OK && sturdy_audio_system_release(system) == STURDY_OK, "everything goes");

    if (failures != 0) {
        SFT::Foundation::log_error("AudioToolsFfiTest: {} check(s) failed", failures);
        return 1;
    }
    return 0;
}
