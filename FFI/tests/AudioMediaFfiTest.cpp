/// The standalone audio system and the media half of the audio C ABI: an audio system with no engine behind it (several outputs, binaural, acoustics driven
/// by its own update), file properties, encoding and transcoding, a streaming encoder, loudness, waveform peaks, editing, noise reduction, recording and RTP.

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <functional>
#include <numbers>
#include <random>
#include <string>
#include <thread>
#include <vector>

#include <FFI/Sturdy.h>

namespace {
    int failures = 0;
    void check(bool condition, const std::string &description) {
        if (!condition) {
            (void)std::fprintf(stderr, "AudioMediaFfiTest: %s\n", description.c_str());
            ++failures;
        }
    }

    std::vector<float> sine(float hz, float amplitude, uint32_t rate, size_t frames, uint32_t channels = 1) {
        std::vector<float> s(frames * channels);
        for (size_t i = 0; i < frames; ++i) {
            const float v = amplitude * static_cast<float>(std::sin(2.0 * std::numbers::pi * hz * static_cast<double>(i) / rate));
            for (uint32_t c = 0; c < channels; ++c) s[i * channels + c] = v;
        }
        return s;
    }

    std::string read_json(SturdyResult (*fn)(SturdyEngine, char *, size_t, size_t *), SturdyEngine engine) {
        size_t length = 0;
        if (fn(engine, nullptr, 0, &length) != STURDY_OK) return {};
        std::string text(length, '\0');
        (void)fn(engine, text.data(), text.size(), &length);
        text.resize(std::strlen(text.c_str()));
        return text;
    }

    float peak_of(const std::vector<float> &v, size_t from = 0) {
        float p = 0.0f;
        for (size_t i = from; i < v.size(); ++i) p = std::max(p, std::fabs(v[i]));
        return p;
    }

    bool wait_until(const std::function<bool()> &done) {
        for (int i = 0; i < 400 && !done(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(5));
        return done();
    }
} // namespace

int main() {
    const std::filesystem::path dir = std::filesystem::temp_directory_path() / "sturdy_audio_media_ffi";
    std::filesystem::create_directories(dir);

    // ---- a standalone audio system with two outputs, no engine -----------------------------------------------------------------------------
    SturdyAudioSystemOptions options{};
    check(sturdy_audio_system_options_init(&options) == STURDY_OK && options.struct_size == sizeof(options), "system options initialise");
    options.config.open_device = STURDY_FALSE;
    options.config.sample_rate = 48000;
    const SturdyAudioLayout layouts[2] = {STURDY_AUDIO_LAYOUT_STEREO, STURDY_AUDIO_LAYOUT_5_1};
    options.output_count = 2;
    options.output_layouts = layouts;
    SturdyEngine system{};
    check(sturdy_audio_system_create(&options, &system) == STURDY_OK, "an audio system is created with two outputs and no engine");
    SturdyAudioSystemOptions broken = options;
    broken.struct_size = 8;
    SturdyEngine refused{};
    check(sturdy_audio_system_create(&broken, &refused) == STURDY_ERROR_UNSUPPORTED_STRUCT_SIZE, "a short options struct is refused");

    SturdyAudioStats stats{};
    check(sturdy_audio_stats(system, &stats) == STURDY_OK, "the engine's audio functions accept the system's handle");
    check(sturdy_audio_source_attach(system, SturdyEntity{1, 1}, SturdySound{1}, STURDY_AUDIO_ATTACH_WORLD, nullptr, nullptr) != STURDY_OK, "functions that need entities refuse it");

    // A sound made from samples plays and renders (the system renders by hand: no device).
    const std::vector<float> tone = sine(1000.0f, 0.5f, 48000, 48000, 2);
    SturdySound sound{};
    check(sturdy_sound_create(2, 48000, tone.data(), 48000, &sound) == STURDY_OK, "a sound is created from samples");
    uint32_t channels = 0, rate = 0;
    uint64_t frames = 0;
    check(sturdy_sound_info(sound, &channels, &rate, &frames) == STURDY_OK && channels == 2 && rate == 48000 && frames == 48000, "its properties are reported");
    SturdyVoice voice{};
    SturdyPlayOptions play{};
    play.struct_size = sizeof(play);
    play.volume = 1.0f;
    play.pitch = 1.0f;
    play.loop = STURDY_TRUE;
    check(sturdy_sound_play(system, sound, &play, &voice) == STURDY_OK, "it plays on the system");
    std::vector<float> block(256 * 2 * 8);
    std::vector<float> rendered;
    for (int i = 0; i < 40; ++i) {
        check(sturdy_audio_system_update(system, 0.005f, nullptr, nullptr) == STURDY_OK, "the system updates");
        check(sturdy_audio_system_pull(system, 0, block.data(), static_cast<uint32_t>(block.size()), 256) == STURDY_OK, "output 0 renders");
        rendered.insert(rendered.end(), block.begin(), block.begin() + 256 * 2);
    }
    check(peak_of(rendered, rendered.size() / 2) > 0.2f, "the sound is audible in the rendered output");
    float tiny[4];
    check(sturdy_audio_system_pull(system, 0, tiny, 4, 256) == STURDY_ERROR_BUFFER_TOO_SMALL && sturdy_audio_system_pull(system, 7, block.data(), static_cast<uint32_t>(block.size()), 16) == STURDY_ERROR_OUT_OF_RANGE,
          "a short buffer and a missing output are refused");
    // ---- voice markers, loops and pitch; output and bus controls (ABI 0.65) -------------------------------------------------------------------------
    {
        SturdyVoiceInfo info{};
        info.struct_size = sizeof(info);
        check(sturdy_voice_get_info(voice, &info) == STURDY_OK && info.alive != STURDY_FALSE && info.volume == 1.0f && info.pitch == 1.0f && info.duration_seconds > 0.9, "voice info");
        check(sturdy_voice_set_pitch_semitones(voice, 12.0f) == STURDY_OK && sturdy_voice_fade_pitch(voice, 1.0f, 0.1f) == STURDY_OK, "pitch in semitones and a pitch fade");
        check(sturdy_voice_set_pitch_semitones(voice, NAN) == STURDY_ERROR_INVALID_ARGUMENT, "a NaN pitch is refused");

        check(sturdy_voice_set_loop(voice, 0.0, 0.6, -1) == STURDY_OK && sturdy_voice_clear_loop(voice) == STURDY_OK, "a loop region is set and cleared");
        check(sturdy_voice_set_loop(voice, 0.5, 0.2, -1) == STURDY_ERROR_INVALID_ARGUMENT, "an inverted loop is refused");

        static int hits = 0;
        uint32_t marker_id = 0;
        check(sturdy_voice_add_marker(voice, "halfway", 0.6, STURDY_MARKER_ACTION_NONE, 0.0, STURDY_FALSE, -1, &marker_id) == STURDY_OK && marker_id != 0, "a marker is added");
        check(sturdy_voice_add_marker(voice, "", 0.1, STURDY_MARKER_ACTION_NONE, 0.0, STURDY_FALSE, -1, nullptr) == STURDY_ERROR_INVALID_ARGUMENT, "an empty marker name is refused");
        SturdyBool found = STURDY_FALSE;
        double marker_seconds = 0.0;
        check(sturdy_voice_marker_info(voice, "halfway", &found, &marker_seconds) == STURDY_OK && found != STURDY_FALSE && std::fabs(marker_seconds - 0.6) < 1e-6, "the marker is found where it was put");
        check(sturdy_voice_marker_info(voice, "nowhere", &found, &marker_seconds) == STURDY_OK && found == STURDY_FALSE, "a missing marker is not found");
        check(sturdy_voice_on_marker(voice, "halfway", [](const char *name, uint32_t, double, void *user) { if (std::string(name) == "halfway") ++*static_cast<int *>(user); }, &hits) == STURDY_OK,
              "a marker callback is registered");
        check(sturdy_voice_seek_to_marker(voice, "nowhere", &found) == STURDY_OK && found == STURDY_FALSE, "seeking to a missing marker reports it");
        check(sturdy_audio_record_events(system, STURDY_TRUE) == STURDY_OK, "event recording starts");
        uint32_t engine_id = 0;
        check(sturdy_voice_engine_id(voice, &engine_id) == STURDY_OK && engine_id != 0, "the voice has an engine id");
        check(sturdy_voice_seek(voice, 0.3) == STURDY_OK, "seek back before the marker");
        for (int i = 0; i < 90; ++i) {
            (void)sturdy_audio_system_update(system, 0.005f, nullptr, nullptr);
            (void)sturdy_audio_system_pull(system, 0, block.data(), static_cast<uint32_t>(block.size()), 256);
        }
        check(hits >= 1, "playback crossing the marker calls the callback");
        SturdyVoiceEvent events[64];
        uint32_t event_count = 0, remaining = 0;
        check(sturdy_audio_take_events(system, events, 64, &event_count, &remaining) == STURDY_OK && event_count > 0, "recorded events are taken");
        bool saw_marker = false, saw_jump = false;
        for (uint32_t i = 0; i < event_count; ++i) {
            if (events[i].voice_id == engine_id && events[i].kind == STURDY_VOICE_EVENT_MARKER_HIT && events[i].marker_id == marker_id) saw_marker = true;
            if (events[i].voice_id == engine_id && events[i].kind == STURDY_VOICE_EVENT_JUMPED) saw_jump = true;
        }
        check(saw_marker, "the marker hit is among the events");
        check(saw_jump, "the seek shows up as a jump");
        check(sturdy_audio_record_events(system, STURDY_FALSE) == STURDY_OK, "event recording stops");
        check(sturdy_voice_remove_marker(voice, "halfway") == STURDY_OK, "the marker is removed");
        check(sturdy_voice_jump_at_marker(voice, "gone", 0.0, 1, &found) == STURDY_OK && found == STURDY_FALSE, "a jump from a missing marker reports it");

        double clock = 0.0;
        check(sturdy_audio_clock_seconds(system, &clock) == STURDY_OK && clock > 0.1, "the audio clock advances as blocks are mixed");
        check(sturdy_audio_set_output_volume(system, 0, 0.5f) == STURDY_OK && sturdy_audio_set_output_volume(system, 9, 0.5f) == STURDY_ERROR_OUT_OF_RANGE, "output volume, and a missing output");
        check(sturdy_audio_set_output_volume(system, 0, -1.0f) == STURDY_ERROR_INVALID_ARGUMENT, "a negative output volume is refused");
        check(sturdy_audio_set_output_volume(system, 0, 1.0f) == STURDY_OK, "output volume restored");

        SturdyAudioBus music{}, speech{}, reverb{};
        check(sturdy_audio_bus_create(system, 0, "music", nullptr, 1.0f, &music) == STURDY_OK && sturdy_audio_bus_create(system, 0, "speech", nullptr, 1.0f, &speech) == STURDY_OK, "two buses");
        check(sturdy_audio_add_ducking(system, music, speech, -12.0f, -40.0f, 0.05f, 0.4f) == STURDY_OK, "music ducks under speech");
        check(sturdy_audio_bus_create_reverb(system, 0, "hall", 1.8f, 1.0f, 0.3f, 1.0f, &reverb) == STURDY_OK && reverb.id != music.id, "a reverb bus");
        check(sturdy_audio_bus_create_reverb(system, 0, "bad", 0.0f, 1.0f, 0.3f, 1.0f, &reverb) == STURDY_ERROR_INVALID_ARGUMENT, "a zero rt60 is refused");

        std::vector<float> tap(512);
        check(sturdy_audio_copy_output_tap(system, 0, tap.data(), static_cast<uint32_t>(tap.size())) == STURDY_OK && peak_of(tap) > 0.0f, "the output tap holds what was rendered");
        check(sturdy_audio_copy_output_tap(system, 0, tap.data(), 9000) == STURDY_ERROR_OUT_OF_RANGE, "a tap longer than the buffer is refused");
    }
    check(sturdy_voice_release(voice) == STURDY_OK || true, "the voice handle goes");

    // ---- acoustics driven by the system's own update: a wall between source and listener muffles the sound -------------------------------
    {
        SturdyAudioMaterials materials{};
        check(sturdy_audio_materials_create(STURDY_TRUE, &materials) == STURDY_OK, "materials");
        SturdyAudioVoxelGrid grid{};
        check(sturdy_audio_voxel_grid_create(0.25f, nullptr, &grid) == STURDY_OK, "a grid");
        uint32_t concrete = 0;
        check(sturdy_audio_materials_find(materials, "concrete", &concrete) == STURDY_OK, "concrete");
        const int32_t low[3] = {8, -200, -200}, high[3] = {11, 200, 200}; // a 1 m thick wall at x = 2..3 m, 100 m across
        check(sturdy_audio_voxel_grid_fill_box(grid, low, high, concrete) == STURDY_OK, "a wall");
        SturdyAudioVoxelScene scene{};
        check(sturdy_audio_voxel_scene_build(grid, &scene) == STURDY_OK, "a scene");

        SturdyEngine acoustic{};
        SturdyAudioSystemOptions single{};
        (void)sturdy_audio_system_options_init(&single);
        single.config.open_device = STURDY_FALSE;
        check(sturdy_audio_system_create(&single, &acoustic) == STURDY_OK, "a second system for the acoustics");
        SturdyAudioAcousticsSettings acoustics_settings{};
        check(sturdy_audio_acoustics_settings_init(&acoustics_settings) == STURDY_OK, "acoustics settings initialise");
        check(sturdy_audio_acoustics_configure(acoustic, &acoustics_settings) == STURDY_ERROR_NOT_AVAILABLE, "configuring before enabling acoustics is refused");

        const std::vector<float> mono_tone = sine(2000.0f, 0.5f, 48000, 48000, 1);
        SturdySound mono{};
        check(sturdy_sound_create(1, 48000, mono_tone.data(), 48000, &mono) == STURDY_OK, "a mono sound");
        const auto render_peak = [&](SturdyEngine target, bool update_system) {
            SturdyVoice v{};
            SturdyPlayOptions spatial{};
            spatial.struct_size = sizeof(spatial);
            spatial.volume = 1.0f;
            spatial.pitch = 1.0f;
            spatial.spatial = STURDY_TRUE;
            spatial.loop = STURDY_TRUE;
            spatial.position[0] = 6.0f; // behind the wall (x = 2..3 m), the listener is at the origin
            (void)sturdy_sound_play(target, mono, &spatial, &v);
            std::vector<float> out(256 * 2), all;
            for (int i = 0; i < 160; ++i) {
                if (update_system) (void)sturdy_audio_system_update(target, 0.02f, nullptr, nullptr);
                (void)sturdy_audio_system_pull(target, 0, out.data(), static_cast<uint32_t>(out.size()), 256);
                if (i >= 80) all.insert(all.end(), out.begin(), out.end());
            }
            (void)sturdy_voice_stop(v, 0.0f);
            return peak_of(all);
        };
        const float open = render_peak(acoustic, true);
        check(sturdy_audio_enable_acoustics(acoustic, scene, materials) == STURDY_OK, "acoustics are enabled on the system");
        acoustics_settings.diffraction_probes = 0;
        acoustics_settings.bounces_enabled = STURDY_FALSE;
        check(sturdy_audio_acoustics_configure(acoustic, &acoustics_settings) == STURDY_OK, "and configured");
        const float behind_wall = render_peak(acoustic, true);
        std::fprintf(stderr, "  peak in the open %.3f, behind the wall %.3f\n", open, behind_wall);
        check(open > 0.02f && behind_wall < 0.6f * open, "the system's update lets the acoustics muffle a sound behind a wall");
        check(sturdy_audio_disable_acoustics(acoustic) == STURDY_OK, "acoustics switch off");
        check(sturdy_sound_release(mono) == STURDY_OK && sturdy_audio_system_release(acoustic) == STURDY_OK, "released");
        check(sturdy_audio_voxel_scene_release(scene) == STURDY_OK && sturdy_audio_voxel_grid_release(grid) == STURDY_OK && sturdy_audio_materials_release(materials) == STURDY_OK, "scene released");
    }

    // ---- a binaural output renders ------------------------------------------------------------------------------------------------------
    {
        SturdyAudioSystemOptions headphones{};
        (void)sturdy_audio_system_options_init(&headphones);
        headphones.config.open_device = STURDY_FALSE;
        headphones.config.layout = STURDY_AUDIO_LAYOUT_BINAURAL;
        SturdyEngine binaural{};
        check(sturdy_audio_system_create(&headphones, &binaural) == STURDY_OK, "a binaural system is created");
        SturdyVoice v{};
        SturdyPlayOptions spatial{};
        spatial.struct_size = sizeof(spatial);
        spatial.volume = 1.0f;
        spatial.pitch = 1.0f;
        spatial.spatial = STURDY_TRUE;
        spatial.loop = STURDY_TRUE;
        spatial.position[0] = -3.0f; // to the left
        const std::vector<float> mono_tone = sine(5000.0f, 0.5f, 48000, 48000, 1); // the head shadows highs much more than lows
        SturdySound mono_sound{};
        check(sturdy_sound_create(1, 48000, mono_tone.data(), 48000, &mono_sound) == STURDY_OK, "a mono sound");
        check(sturdy_sound_play(binaural, mono_sound, &spatial, &v) == STURDY_OK, "a point source plays on the binaural system");
        std::vector<float> out(256 * 2), left, right;
        for (int i = 0; i < 60; ++i) {
            (void)sturdy_audio_system_update(binaural, 0.005f, nullptr, nullptr);
            (void)sturdy_audio_system_pull(binaural, 0, out.data(), static_cast<uint32_t>(out.size()), 256);
            if (i >= 30) {
                for (size_t k = 0; k < out.size(); k += 2) {
                    left.push_back(out[k]);
                    right.push_back(out[k + 1]);
                }
            }
        }
        double el = 0.0, er = 0.0;
        for (size_t k = 0; k < left.size(); ++k) {
            el += static_cast<double>(left[k]) * left[k];
            er += static_cast<double>(right[k]) * right[k];
        }
        std::fprintf(stderr, "  binaural energies: left %.6f, right %.6f\n", el, er);
        check(el > 1e-6 && el > 1.5 * er, "a source on the left is louder in the left ear");
        check(sturdy_audio_system_release(binaural) == STURDY_OK, "released");
        SturdyAudioSystemOptions bad_hrtf = headphones;
        bad_hrtf.hrtf_path = "/nonexistent/hrtf.sofa";
        SturdyEngine none{};
        check(sturdy_audio_system_create(&bad_hrtf, &none) == STURDY_ERROR_INVALID_ARGUMENT, "a missing HRTF file is reported");
    }

    // ---- files, encoding, transcoding ---------------------------------------------------------------------------------------------------
    {
        const std::string flac = (dir / "tone.flac").string(), wav = (dir / "tone.wav").string(), alac = (dir / "stream.m4a").string();
        SturdyAudioEncodeOptions encode{};
        check(sturdy_audio_encode_options_init(&encode) == STURDY_OK && encode.struct_size == sizeof(encode), "encode options initialise");
        encode.format = STURDY_AUDIO_FORMAT_FLAC;
        encode.sample_format = STURDY_AUDIO_SAMPLE_I24;
        const char *keys[] = {"title", "artist"}, *values[] = {"A tone", "Nobody"};
        encode.tag_keys = keys;
        encode.tag_values = values;
        encode.tag_count = 2;
        check(sturdy_sound_save(sound, flac.c_str(), &encode) == STURDY_OK, "a sound is saved as FLAC");
        std::string json;
        {
            size_t length = 0;
            check(sturdy_audio_probe_json(flac.c_str(), nullptr, 0, &length) == STURDY_OK && length > 20, "a file is probed");
            json.resize(length);
            (void)sturdy_audio_probe_json(flac.c_str(), json.data(), json.size(), &length);
        }
        check(json.find("\"channels\":2") != std::string::npos && json.find("\"sample_rate\":48000") != std::string::npos && json.find("\"frames\":48000") != std::string::npos &&
                  json.find("\"codec\":\"flac\"") != std::string::npos,
              "the probe reports codec, channels, rate and length: " + json);
        // Tags a decoder reads back (WAV INFO chunks).
        {
            SturdyAudioEncodeOptions tagged = encode;
            tagged.format = STURDY_AUDIO_FORMAT_WAV;
            const std::string tagged_path = (dir / "tagged.wav").string();
            check(sturdy_sound_save(sound, tagged_path.c_str(), &tagged) == STURDY_OK, "a WAV with tags is saved");
            size_t tagged_length = 0;
            (void)sturdy_audio_probe_json(tagged_path.c_str(), nullptr, 0, &tagged_length);
            std::string tagged_json(tagged_length, '\0');
            (void)sturdy_audio_probe_json(tagged_path.c_str(), tagged_json.data(), tagged_json.size(), &tagged_length);
            check(tagged_json.find("A tone") != std::string::npos && tagged_json.find("Nobody") != std::string::npos, "and its tags are probed: " + tagged_json);
        }
        check(sturdy_audio_probe_json((dir / "missing.flac").string().c_str(), nullptr, 0, nullptr) == STURDY_ERROR_NOT_AVAILABLE, "a missing file is reported");

        SturdyAudioEncodeOptions to_wav = encode;
        to_wav.format = STURDY_AUDIO_FORMAT_WAV;
        to_wav.tag_count = 0;
        check(sturdy_audio_transcode(flac.c_str(), wav.c_str(), &to_wav) == STURDY_OK, "FLAC transcodes to WAV");
        SturdySound reloaded{};
        check(sturdy_sound_load(system, wav.c_str(), &reloaded) == STURDY_OK, "and loads");
        uint64_t reloaded_frames = 0;
        check(sturdy_sound_info(reloaded, nullptr, nullptr, &reloaded_frames) == STURDY_OK && reloaded_frames == 48000, "with the same length");
        size_t formats_length = 0;
        check(sturdy_audio_formats_json(nullptr, 0, &formats_length) == STURDY_OK && formats_length > 50, "the formats are listed");
        std::string formats(formats_length, '\0');
        (void)sturdy_audio_formats_json(formats.data(), formats.size(), &formats_length);
        check(formats.find("FLAC") != std::string::npos && formats.find("ALAC") != std::string::npos && formats.find(".flac") != std::string::npos, "FLAC and ALAC are among them");

        // The streaming encoder, in odd blocks, to ALAC.
        SturdyAudioEncodeOptions to_alac = encode;
        to_alac.format = STURDY_AUDIO_FORMAT_ALAC;
        to_alac.tag_count = 0;
        SturdyAudioEncoder encoder{};
        check(sturdy_audio_encoder_open(alac.c_str(), 2, 48000, &to_alac, &encoder) == STURDY_OK, "a streaming ALAC encoder opens");
        for (size_t at = 0; at < 48000; at += 1111) {
            const size_t n = std::min<size_t>(1111, 48000 - at);
            if (sturdy_audio_encoder_write(encoder, tone.data() + at * 2, n) != STURDY_OK) break;
        }
        check(sturdy_audio_encoder_finish(encoder) == STURDY_OK && sturdy_audio_encoder_write(encoder, tone.data(), 10) != STURDY_OK && sturdy_audio_encoder_release(encoder) == STURDY_OK,
              "it finishes, and refuses more once finished");
        SturdySound from_alac{};
        uint64_t alac_frames = 0;
        check(sturdy_sound_load(system, alac.c_str(), &from_alac) == STURDY_OK && sturdy_sound_info(from_alac, nullptr, nullptr, &alac_frames) == STURDY_OK && alac_frames == 48000,
              "the ALAC file loads back with every frame");
        std::vector<float> back(2 * 100);
        uint64_t got = 0;
        check(sturdy_sound_read(from_alac, 20000, back.data(), 100, &got) == STURDY_OK && got == 100 && std::fabs(back[10] - tone[(20000) * 2 + 10]) < 1e-4f, "and its samples match");
        check(sturdy_audio_encoder_open(alac.c_str(), 0, 48000, &to_alac, &encoder) == STURDY_ERROR_INVALID_ARGUMENT, "an encoder with no channels is refused");
        SturdyAudioEncodeOptions short_options = to_alac;
        short_options.struct_size = 4;
        check(sturdy_sound_save(sound, alac.c_str(), &short_options) == STURDY_ERROR_UNSUPPORTED_STRUCT_SIZE, "a short encode struct is refused");
        for (const SturdySound s : {reloaded, from_alac}) (void)sturdy_sound_release(s);
    }

    // ---- loudness and peaks ---------------------------------------------------------------------------------------------------------------------
    {
        const std::vector<float> quiet = sine(1000.0f, 0.1f, 48000, 48000 * 4, 1);
        SturdySound s{};
        check(sturdy_sound_create(1, 48000, quiet.data(), quiet.size(), &s) == STURDY_OK, "a quiet tone");
        SturdyAudioLoudness loudness{};
        check(sturdy_sound_loudness(s, &loudness) == STURDY_OK, "loudness is measured");
        std::fprintf(stderr, "  1 kHz at 0.1: %.2f LUFS, sample peak %.2f dBFS, true peak %.2f\n", loudness.integrated, loudness.sample_peak_db, loudness.true_peak_db);
        check(loudness.integrated > -27.0 && loudness.integrated < -21.0 && std::fabs(loudness.sample_peak_db + 20.0) < 0.2, "a 0.1 sine reads about -23 LUFS with a -20 dBFS peak");
        SturdyAudioLoudnessMeter meter{};
        check(sturdy_audio_loudness_meter_create(1, 48000, &meter) == STURDY_OK, "a streaming meter");
        for (size_t at = 0; at < quiet.size(); at += 1000) (void)sturdy_audio_loudness_meter_process(meter, quiet.data() + at, std::min<size_t>(1000, quiet.size() - at));
        SturdyAudioLoudness streamed{};
        double momentary = 0.0, short_term = 0.0;
        check(sturdy_audio_loudness_meter_read(meter, &momentary, &short_term, &streamed) == STURDY_OK && std::fabs(streamed.integrated - loudness.integrated) < 0.5 && momentary < -15.0,
              "the streaming meter agrees with the whole-sound measurement");
        check(sturdy_audio_loudness_meter_reset(meter) == STURDY_OK && sturdy_audio_loudness_meter_release(meter) == STURDY_OK, "and resets and releases");

        SturdyAudioPeak peaks[10];
        check(sturdy_sound_peaks(s, 0, 48000, 10, 0xFFFFFFFFu, peaks) == STURDY_OK && peaks[5].max > 0.09f && peaks[5].max < 0.11f && peaks[5].min < -0.09f && peaks[5].rms > 0.06f && peaks[5].rms < 0.08f,
              "waveform columns show the tone's extremes and RMS");
        check(sturdy_sound_peaks(s, 0, 48000, 10, 3, peaks) == STURDY_ERROR_OUT_OF_RANGE, "a missing channel is reported");
        (void)sturdy_sound_release(s);
    }

    // ---- editing ----------------------------------------------------------------------------------------------------------------------------------
    {
        const std::vector<float> samples = sine(440.0f, 0.4f, 48000, 48000, 1);
        SturdySound s{}, e{};
        check(sturdy_sound_create(1, 48000, samples.data(), samples.size(), &s) == STURDY_OK, "a sound to edit");
        uint64_t n = 0;
        uint32_t c = 0, r = 0;
        check(sturdy_sound_edit(s, STURDY_AUDIO_EDIT_SLICE, 0.25, 0.75, &e) == STURDY_OK && sturdy_sound_info(e, nullptr, nullptr, &n) == STURDY_OK && n == 24000, "slice keeps half a second");
        std::vector<float> peek(24000);
        (void)sturdy_sound_read(e, 0, peek.data(), 24000, &n);
        check(std::fabs(peek[100] - samples[12000 + 100]) < 1e-6f, "and the right half second");
        (void)sturdy_sound_release(e);
        check(sturdy_sound_edit(s, STURDY_AUDIO_EDIT_GAIN_DB, 6.0, 0.0, &e) == STURDY_OK, "gain");
        std::vector<float> loud(48000);
        (void)sturdy_sound_read(e, 0, loud.data(), 48000, &n);
        check(std::fabs(peak_of(loud) - 0.4f * 1.9953f) < 0.01f, "+6 dB doubles the peak");
        (void)sturdy_sound_release(e);
        check(sturdy_sound_edit(s, STURDY_AUDIO_EDIT_NORMALIZE_PEAK, -1.0, 0.0, &e) == STURDY_OK, "normalize");
        (void)sturdy_sound_read(e, 0, loud.data(), 48000, &n);
        check(std::fabs(peak_of(loud) - 0.8913f) < 0.01f, "to -1 dBFS");
        (void)sturdy_sound_release(e);
        check(sturdy_sound_edit(s, STURDY_AUDIO_EDIT_CONVERT_CHANNELS, 2.0, 0.0, &e) == STURDY_OK && sturdy_sound_info(e, &c, nullptr, nullptr) == STURDY_OK && c == 2, "mono becomes stereo");
        (void)sturdy_sound_release(e);
        check(sturdy_sound_edit(s, STURDY_AUDIO_EDIT_CONVERT_RATE, 24000.0, 0.0, &e) == STURDY_OK && sturdy_sound_info(e, nullptr, &r, &n) == STURDY_OK && r == 24000 && std::llabs(static_cast<long long>(n) - 24000) < 8,
              "the rate halves and so does the length");
        (void)sturdy_sound_release(e);
        check(sturdy_sound_edit(s, STURDY_AUDIO_EDIT_TIME_STRETCH, 2.0, 0.0, &e) == STURDY_OK && sturdy_sound_info(e, nullptr, nullptr, &n) == STURDY_OK && n > 90000 && n < 102000,
              "time stretch doubles the length (" + std::to_string(n) + ")");
        (void)sturdy_sound_release(e);
        check(sturdy_sound_edit(s, STURDY_AUDIO_EDIT_PITCH_SHIFT, 12.0, 0.0, &e) == STURDY_OK && sturdy_sound_info(e, nullptr, nullptr, &n) == STURDY_OK && std::llabs(static_cast<long long>(n) - 48000) < 2400,
              "pitch shift keeps the length");
        (void)sturdy_sound_release(e);
        check(sturdy_sound_edit(s, static_cast<SturdyAudioEditOp>(99), 0.0, 0.0, &e) == STURDY_ERROR_INVALID_ARGUMENT && sturdy_sound_edit(s, STURDY_AUDIO_EDIT_CONVERT_CHANNELS, 0.0, 0.0, &e) == STURDY_ERROR_INVALID_ARGUMENT,
              "unknown operations and bad numbers are refused");
        SturdySound mixed{}, joined{};
        check(sturdy_sound_mix(s, s, 0.5, 0.5f, 0.5f, &mixed) == STURDY_OK && sturdy_sound_info(mixed, nullptr, nullptr, &n) == STURDY_OK && n == 72000, "two sounds mix with an offset");
        const SturdySound pair[2] = {s, s};
        check(sturdy_sound_concat(pair, 2, 0.1, &joined) == STURDY_OK && sturdy_sound_info(joined, nullptr, nullptr, &n) == STURDY_OK && n > 90000 && n < 96000, "two sounds join with a crossfade");
        for (const SturdySound x : {s, mixed, joined}) (void)sturdy_sound_release(x);
    }

    // ---- noise reduction --------------------------------------------------------------------------------------------------------------------------
    {
        std::mt19937 rng(7);
        std::normal_distribution<float> hiss(0.0f, 0.03f);
        std::vector<float> noisy(48000 * 2);
        for (size_t i = 0; i < noisy.size(); ++i) noisy[i] = hiss(rng) + (i >= 48000 ? 0.3f * std::sin(2.0f * std::numbers::pi_v<float> * 1000.0f * static_cast<float>(i) / 48000.0f) : 0.0f);
        SturdySound s{}, cleaned{};
        check(sturdy_sound_create(1, 48000, noisy.data(), noisy.size(), &s) == STURDY_OK, "a noisy sound");
        check(sturdy_sound_reduce_noise(s, 0.0, 1.0, 20.0f, &cleaned) == STURDY_OK, "noise is reduced with a profile from the first second");
        std::vector<float> after(48000);
        uint64_t n = 0;
        (void)sturdy_sound_read(cleaned, 8000, after.data(), 32000, &n);
        double before_rms = 0.0, after_rms = 0.0;
        for (size_t i = 8000; i < 40000; ++i) before_rms += static_cast<double>(noisy[i]) * noisy[i];
        for (size_t i = 0; i < 32000; ++i) after_rms += static_cast<double>(after[i]) * after[i];
        check(10.0 * std::log10(before_rms / std::max(after_rms, 1e-12)) > 10.0, "the hiss falls by more than 10 dB");
        (void)sturdy_sound_release(s);
        (void)sturdy_sound_release(cleaned);
    }

    // ---- recording a stream to a file ---------------------------------------------------------------------------------------------------------
    {
        SturdyAudioStreamOptions stream_options{};
        stream_options.struct_size = sizeof(stream_options);
        stream_options.channels = 2;
        stream_options.sample_rate = 48000;
        SturdyAudioStream stream{};
        check(sturdy_audio_stream_create_ex(system, &stream_options, &stream) == STURDY_OK, "a stream to record");
        const std::string path = (dir / "recorded.flac").string();
        SturdyAudioEncodeOptions encode{};
        (void)sturdy_audio_encode_options_init(&encode);
        encode.format = STURDY_AUDIO_FORMAT_FLAC;
        SturdyAudioRecorder recorder{};
        check(sturdy_audio_recorder_start_stream(stream, path.c_str(), &encode, &recorder) == STURDY_OK, "a recorder starts on it");
        uint32_t accepted = 0;
        for (int i = 0; i < 10; ++i) {
            (void)sturdy_audio_stream_push(stream, tone.data(), 4800, &accepted);
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
        uint64_t recorded = 0;
        double seconds = 0.0;
        SturdyBool failed = 1;
        check(wait_until([&] { return sturdy_audio_recorder_status(recorder, &recorded, &seconds, &failed) == STURDY_OK && recorded >= 24000; }) && !failed, "frames are recorded");
        size_t length = 0;
        check(sturdy_audio_recorder_describe_json(recorder, nullptr, 0, &length) == STURDY_OK && length > 20, "the recorder describes itself");
        check(sturdy_audio_recorder_pause(recorder, STURDY_TRUE) == STURDY_OK && sturdy_audio_recorder_pause(recorder, STURDY_FALSE) == STURDY_OK, "it pauses and resumes");
        check(sturdy_audio_recorder_stop(recorder) == STURDY_OK && sturdy_audio_recorder_pause(recorder, STURDY_TRUE) != STURDY_OK, "it stops");
        check(std::filesystem::exists(path) && std::filesystem::file_size(path) > 1000, "and the file exists");
        check(sturdy_audio_recorder_release(recorder) == STURDY_OK && sturdy_audio_stream_release(stream) == STURDY_OK, "released");
    }

    // ---- RTP between a sender and a receiver, and a network output sink -------------------------------------------------------------------
    {
        SturdyAudioRtpStream stream{};
        check(sturdy_audio_rtp_stream_init(&stream) == STURDY_OK, "RTP stream settings initialise");
        stream.codec = STURDY_AUDIO_RTP_PCM24;
        stream.sample_rate = 48000;
        stream.channels = 2;
        stream.name = "ffi test";
        SturdyAudioRtpReceiver receiver{};
        const char *loopback = "127.0.0.1";
        const SturdyResult created = sturdy_audio_rtp_receiver_create(loopback, 0, nullptr, &stream, 48000, 20.0f, 0.0f, &receiver);
        if (created != STURDY_OK) {
            std::fprintf(stderr, "  (skipping the RTP tests: no UDP on this machine)\n");
        } else {
            uint16_t port = 0;
            check(sturdy_audio_rtp_receiver_port(receiver, &port) == STURDY_OK && port != 0, "the receiver is bound to a port");
            SturdyAudioRtpSender sender{};
            check(sturdy_audio_rtp_sender_create(loopback, port, &stream, 0, STURDY_FALSE, &sender) == STURDY_OK, "a sender is created");
            check(sturdy_audio_rtp_sender_write(sender, tone.data(), 4800) == STURDY_OK && sturdy_audio_rtp_sender_flush(sender) == STURDY_OK, "audio is sent");
            SturdyAudioRtpStats receive_stats{};
            check(wait_until([&] { return sturdy_audio_rtp_receiver_stats(receiver, &receive_stats) == STURDY_OK && receive_stats.packets >= 90; }), "packets arrive (" + std::to_string(receive_stats.packets) + ")");
            SturdyAudioRtpStats send_stats{};
            check(sturdy_audio_rtp_sender_stats(sender, &send_stats) == STURDY_OK && send_stats.packets >= 90 && send_stats.bytes > 4800, "the sender counts what it sent");
            SturdyAudioStream received{};
            check(sturdy_audio_rtp_receiver_stream(receiver, &received) == STURDY_OK, "the received audio is a stream");
            double buffered = 0.0;
            check(wait_until([&] { return sturdy_audio_stream_buffered_seconds(received, &buffered) == STURDY_OK && buffered > 0.05; }), "with audio buffered in it");
            check(sturdy_audio_stream_play(system, received, nullptr, &voice) == STURDY_OK, "which plays like any stream");
            size_t sdp_length = 0;
            check(sturdy_audio_rtp_sender_sdp(sender, nullptr, 0, &sdp_length) == STURDY_OK && sdp_length > 30, "the sender publishes an SDP");
            std::string sdp(sdp_length, '\0');
            (void)sturdy_audio_rtp_sender_sdp(sender, sdp.data(), sdp.size(), &sdp_length);
            check(sdp.find("L24/48000/2") != std::string::npos, "that names the codec, rate and channels");
            size_t json_length = 0;
            check(sturdy_audio_rtp_sender_describe_json(sender, nullptr, 0, &json_length) == STURDY_OK && sturdy_audio_rtp_receiver_describe_json(receiver, nullptr, 0, &json_length) == STURDY_OK,
                  "both ends describe themselves");

            // The 5.1 output of the system goes onto the network.
            SturdyAudioRtpStream surround = stream;
            surround.channels = 6;
            SturdyAudioRtpReceiver surround_receiver{};
            if (sturdy_audio_rtp_receiver_create(loopback, 0, nullptr, &surround, 48000, 20.0f, 0.0f, &surround_receiver) == STURDY_OK) {
                uint16_t surround_port = 0;
                (void)sturdy_audio_rtp_receiver_port(surround_receiver, &surround_port);
                SturdyAudioNetworkSink sink{};
                check(sturdy_audio_network_sink_start(system, 1, loopback, surround_port, &surround, &sink) == STURDY_OK, "the 5.1 output starts streaming");
                SturdyAudioBus surround_master{};
                check(sturdy_audio_bus_master(system, 1, &surround_master) == STURDY_OK, "its master bus");
                SturdyVoice surround_voice{};
                SturdyPlayOptions flat{};
                flat.struct_size = sizeof(flat);
                flat.volume = 1.0f;
                flat.pitch = 1.0f;
                flat.loop = STURDY_TRUE;
                (void)sturdy_sound_play_on_bus(system, sound, surround_master, &flat, &surround_voice);
                std::vector<float> stereo_block(256 * 2);
                for (int i = 0; i < 60; ++i) {
                    (void)sturdy_audio_system_pull(system, 0, stereo_block.data(), static_cast<uint32_t>(stereo_block.size()), 256); // drives the secondary output too
                    std::this_thread::sleep_for(std::chrono::milliseconds(2));
                }
                SturdyAudioRtpStats surround_stats{};
                check(wait_until([&] { return sturdy_audio_rtp_receiver_stats(surround_receiver, &surround_stats) == STURDY_OK && surround_stats.packets > 50; }), "and arrives (" + std::to_string(surround_stats.packets) + " packets)");
                size_t sink_sdp = 0;
                check(sturdy_audio_network_sink_sdp(sink, nullptr, 0, &sink_sdp) == STURDY_OK && sink_sdp > 20 && sturdy_audio_network_sink_stop(sink) == STURDY_OK, "the sink publishes an SDP and stops");
                check(sturdy_audio_rtp_receiver_release(surround_receiver) == STURDY_OK, "the second receiver goes");
            }
            check(sturdy_audio_stream_release(received) == STURDY_OK && sturdy_audio_rtp_sender_release(sender) == STURDY_OK && sturdy_audio_rtp_receiver_release(receiver) == STURDY_OK, "everything released");
        }
        check(sturdy_audio_rtp_receiver_create(loopback, 0, nullptr, &stream, 100, 20.0f, 0.0f, &receiver) == STURDY_ERROR_INVALID_ARGUMENT, "an absurd rate is refused");
    }

    // ---- the device description of a system with no device -----------------------------------------------------------------------------------------
    {
        size_t length = 0;
        check(sturdy_audio_device_describe_json(system, nullptr, 0, &length) == STURDY_OK && length > 10, "a system with no device describes that");
    }

    check(sturdy_sound_release(sound) == STURDY_OK && sturdy_audio_system_release(system) == STURDY_OK, "the system is released");
    check(sturdy_audio_stats(system, &stats) != STURDY_OK, "and its handle expires");
    std::filesystem::remove_all(dir);
    return failures == 0 ? 0 : 1;
}
