/// The voxel acoustic scene, the physically based reverb and the signal-analysis part of the audio C ABI: materials, voxel grids and meshes, the
/// BVH, a solved room against Eyring's formula, the reverb on an engine bus, spectrograms, pitch, onsets, tempo, delay and the live spectrum.

#include <cmath>
#include <cstdio>
#include <cstring>
#include <numbers>
#include <random>
#include <string>
#include <vector>

#include <Engine/Engine.hpp>

#include <FFI/AbiSupport.hpp>

namespace {
    int failures = 0;
    void check(bool condition, const std::string &description) {
        if (!condition) {
            (void)std::fprintf(stderr, "AudioAcousticsFfiTest: %s\n", description.c_str());
            ++failures;
        }
    }

    std::vector<float> sine(float hz, float amplitude, uint32_t rate, size_t frames) {
        std::vector<float> s(frames);
        for (size_t i = 0; i < frames; ++i) s[i] = amplitude * static_cast<float>(std::sin(2.0 * std::numbers::pi * hz * static_cast<double>(i) / rate));
        return s;
    }
} // namespace

int main() {
    // ---- materials ----------------------------------------------------------------------------------------------------------------------
    SturdyAudioMaterials defaults{}, custom{};
    check(sturdy_audio_materials_create(STURDY_TRUE, &defaults) == STURDY_OK, "default materials are created");
    uint32_t id = 0;
    check(sturdy_audio_materials_find(defaults, "carpet", &id) == STURDY_OK && id == 5, "the carpet is material 5");
    check(sturdy_audio_materials_find(defaults, "unobtainium", &id) == STURDY_ERROR_OUT_OF_RANGE, "an unknown material is reported");
    check(sturdy_audio_materials_create(STURDY_FALSE, &custom) == STURDY_OK, "an empty table is created");
    const float absorption[3] = {0.2f, 0.2f, 0.2f}, transmission[3] = {0.0f, 0.0f, 0.0f};
    uint32_t wall = 0;
    check(sturdy_audio_materials_add(custom, "wall", absorption, transmission, 0.5f, &wall) == STURDY_OK && wall == 0, "a custom material is added");
    check(sturdy_audio_materials_add(custom, "", absorption, transmission, 0.5f, &wall) == STURDY_ERROR_INVALID_ARGUMENT, "a nameless material is refused");

    // ---- voxels ------------------------------------------------------------------------------------------------------------------------
    SturdyAudioVoxelGrid grid{};
    check(sturdy_audio_voxel_grid_create(0.25f, nullptr, &grid) == STURDY_OK, "a grid is created");
    check(sturdy_audio_voxel_grid_create(-1.0f, nullptr, &grid) == STURDY_ERROR_INVALID_ARGUMENT, "a negative voxel size is refused");
    check(sturdy_audio_voxel_grid_set(grid, 3, -4, 5, wall) == STURDY_OK, "a voxel is set");
    uint32_t read = 0;
    check(sturdy_audio_voxel_grid_get(grid, 3, -4, 5, &read) == STURDY_OK && read == wall && sturdy_audio_voxel_grid_get(grid, 0, 0, 0, &read) == STURDY_OK && read == STURDY_AUDIO_NO_MATERIAL,
          "and read back, empty voxels reading as empty");
    uint64_t count = 0;
    check(sturdy_audio_voxel_grid_count(grid, &count) == STURDY_OK && count == 1, "the grid counts its voxels");
    // A shoebox room 8 x 6 x 3 m: the walls are everything in the outer box, minus the inside.
    SturdyAudioVoxelGrid room_grid{};
    check(sturdy_audio_voxel_grid_create(0.25f, nullptr, &room_grid) == STURDY_OK, "the room's grid is created");
    {
        const int32_t outer_low[3] = {-1, -1, -1}, outer_high[3] = {32, 24, 12}, inner_low[3] = {0, 0, 0}, inner_high[3] = {31, 23, 11};
        check(sturdy_audio_voxel_grid_fill_box(room_grid, outer_low, outer_high, wall) == STURDY_OK, "the room's shell is filled");
        check(sturdy_audio_voxel_grid_fill_box(room_grid, inner_low, inner_high, STURDY_AUDIO_NO_MATERIAL) == STURDY_OK, "and its inside emptied");
        const int32_t absurd_low[3] = {0, 0, 0}, absurd_high[3] = {100000, 100000, 100000};
        check(sturdy_audio_voxel_grid_fill_box(room_grid, absurd_low, absurd_high, wall) == STURDY_ERROR_OUT_OF_RANGE, "an absurd box is refused");
    }
    float low[3], high[3];
    check(sturdy_audio_voxel_grid_bounds(room_grid, low, high) == STURDY_OK && std::fabs(high[0] - low[0] - 8.5f) < 1e-3f, "the room's bounds are reported in meters");

    // A mesh voxelizes: a 2 x 2 m quad on a voxel-centre plane is one layer of 8 x 8 voxels.
    SturdyAudioVoxelGrid mesh_grid{};
    check(sturdy_audio_voxel_grid_create(0.25f, nullptr, &mesh_grid) == STURDY_OK, "a grid for a mesh");
    const float quad[] = {0, 0.125f, 0, 2, 0.125f, 0, 2, 0.125f, 2, 0, 0.125f, 2};
    const uint32_t quad_indices[] = {0, 1, 2, 0, 2, 3};
    uint64_t added = 0;
    check(sturdy_audio_voxel_grid_voxelize_mesh(mesh_grid, quad, 4, quad_indices, 6, wall, nullptr, STURDY_FALSE, &added) == STURDY_OK && added >= 64 && added <= 81, "a quad voxelizes into one layer of voxels (" + std::to_string(added) + ")");
    const uint32_t bad_indices[] = {0, 1};
    check(sturdy_audio_voxel_grid_voxelize_mesh(mesh_grid, quad, 4, bad_indices, 2, wall, nullptr, STURDY_FALSE, nullptr) == STURDY_ERROR_INVALID_ARGUMENT, "indices that are not whole triangles are refused");

    // Saving and loading.
    size_t length = 0;
    check(sturdy_audio_voxel_grid_serialize(room_grid, nullptr, 0, &length) == STURDY_OK && length > 16, "a grid reports its saved size");
    std::vector<uint8_t> saved(length);
    check(sturdy_audio_voxel_grid_serialize(room_grid, saved.data(), 4, &length) == STURDY_ERROR_BUFFER_TOO_SMALL, "a short buffer is refused");
    check(sturdy_audio_voxel_grid_serialize(room_grid, saved.data(), saved.size(), &length) == STURDY_OK, "a grid saves");
    SturdyAudioVoxelGrid loaded{};
    uint64_t original_count = 0, loaded_count = 0;
    check(sturdy_audio_voxel_grid_deserialize(saved.data(), saved.size(), &loaded) == STURDY_OK && sturdy_audio_voxel_grid_count(loaded, &loaded_count) == STURDY_OK &&
              sturdy_audio_voxel_grid_count(room_grid, &original_count) == STURDY_OK && loaded_count == original_count,
          "a saved grid loads with the same voxels");
    SturdyAudioVoxelGrid damaged{};
    check(sturdy_audio_voxel_grid_deserialize(saved.data(), saved.size() / 3, &damaged) == STURDY_ERROR_INVALID_ARGUMENT, "a damaged grid is refused");

    // The BVH.
    SturdyAudioVoxelScene scene{};
    check(sturdy_audio_voxel_scene_build(room_grid, &scene) == STURDY_OK, "the scene is built");
    uint64_t boxes = 0, voxels = 0;
    check(sturdy_audio_voxel_scene_box_count(scene, &boxes, &voxels) == STURDY_OK && voxels == original_count && boxes > 0 && boxes < 20, "the shell merges into a handful of boxes (" + std::to_string(boxes) + ")");
    const float origin[3] = {2.0f, 1.5f, 1.5f}, direction[3] = {1.0f, 0.0f, 0.0f};
    SturdyBool found = 0;
    SturdyAudioRayHit hit{};
    check(sturdy_audio_voxel_scene_raycast(scene, origin, direction, 100.0f, &found, &hit) == STURDY_OK && found && std::fabs(hit.distance - 6.0f) < 1e-3f && hit.normal[0] == -1.0f && hit.material == wall,
          "a ray across the room hits the far wall 6 m away, from inside");
    const float zero[3] = {0, 0, 0};
    check(sturdy_audio_voxel_scene_raycast(scene, origin, zero, 100.0f, &found, &hit) == STURDY_ERROR_INVALID_ARGUMENT, "a zero direction is refused");

    // ---- the solved room, against Eyring ------------------------------------------------------------------------------------------------
    SturdyAudioReverbSettings settings{};
    check(sturdy_audio_reverb_settings_init(&settings) == STURDY_OK && settings.struct_size == sizeof(settings), "reverb settings initialise");
    settings.rays = 20000;
    settings.max_seconds = 2.5f;
    for (float &a : settings.air_absorption_db_per_meter) a = 0.0f;
    const float source[3] = {2.0f, 1.5f, 1.5f}, listener[3] = {5.5f, 3.5f, 1.5f};
    SturdyAudioRoomResponse response{};
    check(sturdy_audio_room_solve(scene, custom, source, listener, &settings, &response) == STURDY_OK, "the room is solved");
    SturdyAudioRoomParameters parameters{};
    check(sturdy_audio_room_response_parameters(response, &parameters) == STURDY_OK, "its measurements are read");
    const double volume = 8.0 * 6.0 * 3.0, surface = 2.0 * (8 * 6 + 8 * 3 + 6 * 3), eyring = 0.161 * volume / (-surface * std::log(0.8));
    check(std::fabs(parameters.rt60_broadband - eyring) < 0.15 * eyring, "the reverberation time matches Eyring (" + std::to_string(parameters.rt60_broadband) + " s against " + std::to_string(eyring) + " s)");
    SturdyAudioRoomInfo info{};
    check(sturdy_audio_room_response_info(response, &info) == STURDY_OK && info.channels == 4 && info.sample_rate == 48000 && info.frames > 4800 && info.early_arrivals > 0, "the response is first-order ambisonic");
    uint64_t frames = 0;
    check(sturdy_audio_room_response_read(response, nullptr, 0, &frames) == STURDY_OK && frames == info.frames, "the response's length is queried");
    std::vector<float> impulse(frames * info.channels);
    check(sturdy_audio_room_response_read(response, impulse.data(), frames, &frames) == STURDY_OK, "and copied");
    check(sturdy_audio_room_response_read(response, impulse.data(), 10, &frames) == STURDY_ERROR_BUFFER_TOO_SMALL, "a short buffer is refused");
    const float azimuths[2] = {30.0f, -30.0f}, elevations[2] = {0.0f, 0.0f};
    std::vector<float> stereo(info.frames * 2);
    check(sturdy_audio_room_response_read_decoded(response, azimuths, elevations, nullptr, 2, stereo.data(), info.frames, &frames) == STURDY_OK && frames == info.frames, "the response decodes to stereo");
    uint64_t arrivals = 0;
    check(sturdy_audio_room_response_early(response, nullptr, 0, &arrivals) == STURDY_OK && arrivals == info.early_arrivals, "the early arrivals are counted");
    std::vector<SturdyAudioReverbArrival> early(arrivals);
    check(sturdy_audio_room_response_early(response, early.data(), arrivals, &arrivals) == STURDY_OK && std::fabs(early[0].direction[0] * early[0].direction[0] + early[0].direction[1] * early[0].direction[1] + early[0].direction[2] * early[0].direction[2] - 1.0f) < 1e-3f,
          "and carry unit directions");
    uint64_t curve = 0;
    check(sturdy_audio_room_response_energy_time(response, 1, nullptr, 0, &curve) == STURDY_OK && curve > 1000 && sturdy_audio_room_response_energy_time(response, 3, nullptr, 0, &curve) == STURDY_ERROR_OUT_OF_RANGE,
          "the energy-time curve is available per band");
    check(sturdy_audio_room_response_release(response) == STURDY_OK && sturdy_audio_room_response_parameters(response, &parameters) != STURDY_OK, "a released response expires");

    // ---- the reverb on an engine ----------------------------------------------------------------------------------------------------------------
    {
        using SFT::Ffi::HandleKind;
        using SFT::Ffi::ScopedHandle;
        SFT::Engine::Engine engine_object;
        const ScopedHandle engine_handle{HandleKind::Engine, &engine_object};
        const SturdyEngine engine{engine_handle.token()};
        SturdyAudioConfig config{};
        config.struct_size = sizeof(config);
        config.layout = STURDY_AUDIO_LAYOUT_CHANNEL_COUNT;
        config.channel_count = 2;
        config.open_device = STURDY_FALSE;
        check(sturdy_audio_enable(engine, &config) == STURDY_OK, "audio enables headless");
        check(sturdy_audio_enable_acoustics(engine, scene, custom) == STURDY_OK, "the engine traces the voxel scene");
        SturdyAudioBus master{};
        check(sturdy_audio_bus_master(engine, 0, &master) == STURDY_OK, "the master bus");
        SturdyAudioBus reverb_bus{};
        check(sturdy_audio_bus_create(engine, 0, "room", nullptr, 1.0f, &reverb_bus) == STURDY_OK, "a reverb bus is created");
        settings.rays = 4000;
        settings.max_seconds = 1.5f;
        settings.min_interval_seconds = 0.0f;
        SturdyAudioPhysicalReverb reverb{};
        check(sturdy_audio_reverb_attach(engine, reverb_bus, scene, custom, &settings, &reverb) == STURDY_OK, "the physical reverb attaches to the bus");
        SturdyAudioReverbSettings tiny = settings;
        tiny.struct_size = 8;
        SturdyAudioPhysicalReverb refused{};
        check(sturdy_audio_reverb_attach(engine, reverb_bus, scene, custom, &tiny, &refused) == STURDY_ERROR_UNSUPPORTED_STRUCT_SIZE, "a short settings struct is refused");
        check(sturdy_audio_reverb_set_scene(reverb, scene) == STURDY_OK, "the geometry can be replaced");
        const float emitter[3] = {2.0f, 1.5f, 1.5f}, bad_emitter[3] = {NAN, 0.0f, 0.0f};
        check(sturdy_audio_reverb_set_source(reverb, emitter) == STURDY_OK && sturdy_audio_reverb_set_source(reverb, bad_emitter) == STURDY_ERROR_INVALID_ARGUMENT &&
                  sturdy_audio_reverb_set_source(reverb, nullptr) == STURDY_OK,
              "a reverb can be tied to a source and released from it");
        uint64_t solves = 0;
        SturdyBool solving = 0;
        check(sturdy_audio_reverb_parameters(reverb, &parameters, &solves, &solving) == STURDY_OK, "the reverb's state is readable");
        check(sturdy_audio_disable_acoustics(engine) == STURDY_OK, "acoustics switch off");
        check(sturdy_audio_reverb_release(engine, reverb) == STURDY_OK && sturdy_audio_reverb_parameters(reverb, &parameters, &solves, &solving) != STURDY_OK, "the reverb detaches and its handle expires");
        check(sturdy_audio_disable(engine) == STURDY_OK, "audio disables");
    }

    // ---- analysis ---------------------------------------------------------------------------------------------------------------------------
    {
        float window[1024];
        check(sturdy_audio_window(1, 1024, STURDY_TRUE, 0.0f, window) == STURDY_OK && std::fabs(window[512] - 1.0f) < 1e-4f && window[0] == 0.0f, "a Hann window");
        check(sturdy_audio_window(99, 1024, STURDY_TRUE, 0.0f, window) == STURDY_ERROR_INVALID_ARGUMENT, "an unknown window type is refused");

        const std::vector<float> tone = sine(1000.0f, 0.5f, 48000, 1000); // not a power of two
        std::vector<float> re(501), im(501), back(1000);
        check(sturdy_audio_fft_real(tone.data(), 1000, re.data(), im.data()) == STURDY_OK, "an FFT of 1000 samples");
        uint32_t peak = 0;
        for (uint32_t k = 0; k < 501; ++k) {
            if (std::hypot(re[k], im[k]) > std::hypot(re[peak], im[peak])) peak = k;
        }
        check(peak == 21, "its peak is bin 21 (1 kHz of 48 kHz over 1000 samples is bin 20.8)");
        check(sturdy_audio_ifft_real(re.data(), im.data(), 1000, back.data()) == STURDY_OK && std::fabs(back[137] - tone[137]) < 1e-4f, "and it inverts");
        check(sturdy_audio_fft_real(tone.data(), 1, re.data(), im.data()) == STURDY_ERROR_INVALID_ARGUMENT, "a one-sample FFT is refused");

        const std::vector<float> second = sine(3000.0f, 0.5f, 48000, 48000);
        SturdyAudioStftOptions options{};
        check(sturdy_audio_stft_options_init(&options) == STURDY_OK, "STFT options initialise");
        uint32_t frames_out = 0, bins_out = 0;
        check(sturdy_audio_spectrogram(second.data(), second.size(), 48000, &options, nullptr, 0, &frames_out, &bins_out) == STURDY_OK && bins_out == 1025 && frames_out > 90, "a spectrogram's size is queried");
        std::vector<float> spectrogram(static_cast<size_t>(frames_out) * bins_out);
        check(sturdy_audio_spectrogram(second.data(), second.size(), 48000, &options, spectrogram.data(), 10, &frames_out, &bins_out) == STURDY_ERROR_BUFFER_TOO_SMALL, "a short spectrogram buffer is refused");
        check(sturdy_audio_spectrogram(second.data(), second.size(), 48000, &options, spectrogram.data(), spectrogram.size(), &frames_out, &bins_out) == STURDY_OK, "and computed");
        SturdyAudioSpectralFeatures features{};
        check(sturdy_audio_spectral_features(spectrogram.data() + static_cast<size_t>(frames_out / 2) * bins_out, bins_out, 2048, 48000, nullptr, &features) == STURDY_OK && std::fabs(features.centroid_hz - 3000.0f) < 200.0f && features.flatness < 0.1f,
              "its features put the centroid at 3 kHz");

        float frequency = 0.0f, confidence = 0.0f;
        const std::vector<float> a3 = sine(220.0f, 0.5f, 44100, 4096);
        check(sturdy_audio_estimate_pitch(a3.data(), a3.size(), 44100, 50.0f, 1500.0f, 0.0f, &frequency, &confidence) == STURDY_OK && std::fabs(frequency - 220.0f) < 0.6f && confidence > 0.9f, "pitch: 220 Hz");

        // Drums at 128 bpm: onsets, tempo, beats.
        const uint32_t rate = 22050;
        const double period = 60.0 / 128.0;
        std::vector<float> drums(static_cast<size_t>(rate * 12.0), 0.0f);
        std::mt19937 rng(4);
        std::normal_distribution<float> burst(0.0f, 1.0f);
        size_t hits = 0;
        for (double t = 0.4; t < 11.5; t += period, ++hits) {
            const size_t start = static_cast<size_t>(t * rate);
            for (size_t i = 0; i < 1500 && start + i < drums.size(); ++i) drums[start + i] += burst(rng) * 0.8f * std::exp(-static_cast<float>(i) / 200.0f);
        }
        uint64_t onsets = 0;
        check(sturdy_audio_detect_onsets(drums.data(), drums.size(), rate, nullptr, 0, &onsets) == STURDY_OK && onsets >= hits - 1 && onsets <= hits + 1, "onsets: every hit once (" + std::to_string(onsets) + " for " + std::to_string(hits) + ")");
        double bpm = 0.0;
        check(sturdy_audio_estimate_tempo(drums.data(), drums.size(), rate, 60.0, 200.0, &bpm, &confidence) == STURDY_OK && std::fabs(bpm - 128.0) < 2.0, "tempo: 128 bpm (" + std::to_string(bpm) + ")");
        uint64_t beats = 0;
        check(sturdy_audio_track_beats(drums.data(), drums.size(), rate, 0.0, nullptr, 0, &beats) == STURDY_OK && beats >= hits - 2, "beats are tracked with the tempo estimated first");

        // A delay hidden in noise.
        std::mt19937 noise_rng(8);
        std::normal_distribution<float> noise(0.0f, 0.5f);
        std::vector<float> reference(48000), delayed(48000, 0.0f);
        for (float &v : reference) v = noise(noise_rng);
        for (size_t i = 777; i < delayed.size(); ++i) delayed[i] = 0.7f * reference[i - 777];
        double seconds = 0.0;
        float correlation = 0.0f;
        check(sturdy_audio_estimate_delay(reference.data(), reference.size(), delayed.data(), delayed.size(), 48000, 0.0, &seconds, &correlation) == STURDY_OK && std::fabs(seconds - 777.0 / 48000.0) < 2e-5, "delay: 777 samples by GCC-PHAT");

        // The live spectrum.
        SturdyAudioSpectrum spectrum{};
        check(sturdy_audio_spectrum_create(2048, 512, 48000, 1, &spectrum) == STURDY_OK, "a live spectrum is created");
        const std::vector<float> live = sine(1000.0f, 0.8f, 48000, 24000);
        uint32_t computed = 0;
        check(sturdy_audio_spectrum_push(spectrum, live.data(), live.size(), &computed) == STURDY_OK && computed > 30, "audio is pushed");
        std::vector<float> levels(32), peaks(32);
        check(sturdy_audio_spectrum_bars(spectrum, 32, 40.0f, 16000.0f, -80.0f, levels.data(), peaks.data()) == STURDY_OK, "bars are read");
        size_t loudest = 0;
        for (size_t i = 0; i < levels.size(); ++i) {
            if (levels[i] > levels[loudest]) loudest = i;
        }
        const double expected_bar = 32.0 * std::log(1000.0 / 40.0) / std::log(16000.0 / 40.0);
        check(std::fabs(static_cast<double>(loudest) - expected_bar) < 1.6 && levels[loudest] > 0.8f, "the 1 kHz bar is the tallest");
        uint32_t spectrum_bins = 0;
        check(sturdy_audio_spectrum_magnitudes(spectrum, nullptr, 0, &spectrum_bins) == STURDY_OK && spectrum_bins == 1025, "the spectrum has 1025 bins");
        check(sturdy_audio_spectrum_features(spectrum, &features) == STURDY_OK && features.centroid_hz > 800.0f && features.centroid_hz < 1300.0f, "its centroid is the tone");
        check(sturdy_audio_spectrum_release(spectrum) == STURDY_OK && sturdy_audio_spectrum_push(spectrum, live.data(), 10, nullptr) != STURDY_OK, "a released spectrum expires");
    }

    for (const SturdyAudioVoxelGrid g : {grid, room_grid, mesh_grid, loaded}) (void)sturdy_audio_voxel_grid_release(g);
    check(sturdy_audio_voxel_scene_release(scene) == STURDY_OK && sturdy_audio_materials_release(defaults) == STURDY_OK && sturdy_audio_materials_release(custom) == STURDY_OK, "everything releases");
    return failures == 0 ? 0 : 1;
}
