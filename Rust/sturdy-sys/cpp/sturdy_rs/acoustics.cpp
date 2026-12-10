#include "sturdy_rs/acoustics.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <stdexcept>
#include <string>

#include <glm/geometric.hpp>
#include <glm/mat4x4.hpp>

// Generated from src/acoustics.rs.
#include "sturdy_rs/acoustics_bridge.h"

namespace sturdy_rs::acoustics {
    namespace {

        namespace A = SFT::Audio;

        glm::vec3 vec3(const std::array<float, 3> &a) { return {a[0], a[1], a[2]}; }

        A::PhysicalReverbSettings to_settings(const ReverbSettingsDesc &d) {
            A::PhysicalReverbSettings out;
            A::ReverbSolverSettings &s = out.solver;
            s.rays = d.rays;
            s.max_bounces = d.max_bounces;
            s.max_seconds = d.max_seconds;
            s.sample_rate = d.sample_rate;
            s.receiver_radius = d.receiver_radius;
            s.speed_of_sound = d.speed_of_sound;
            s.early_seconds = d.early_seconds;
            for (int i = 0; i < 3; ++i) s.air_absorption_db_per_meter[i] = d.air_absorption_db_per_meter[i];
            s.seed = d.seed;
            s.threads = d.threads;
            s.include_direct = d.include_direct;
            s.output = d.ambisonic ? A::ReverbOutput::FirstOrderAmbisonic : A::ReverbOutput::Mono;
            out.listener_distance = d.listener_distance;
            out.source_offset = d.source_offset;
            out.min_interval_seconds = d.min_interval_seconds;
            out.fade_ms = d.fade_ms;
            if (s.rays == 0 || s.sample_rate < 8000 || s.sample_rate > 384000 || !(s.max_seconds > 0.0f) || s.max_seconds > 30.0f || !(s.receiver_radius > 0.0f) || !(s.speed_of_sound > 50.0f)) {
                throw std::invalid_argument("reverb settings out of range (rays > 0, 8000 <= sample_rate <= 384000, 0 < max_seconds <= 30, positive radius and speed of sound)");
            }
            return out;
        }

        RoomParametersDesc to_desc(const A::RoomAcousticParameters &p) {
            RoomParametersDesc d{};
            for (int i = 0; i < 3; ++i) d.rt60[i] = p.rt60[i];
            d.rt60_broadband = p.rt60_broadband;
            d.early_decay_time = p.early_decay_time;
            d.clarity_c80_db = p.clarity_c80;
            d.definition_d50 = p.definition_d50;
            d.total_energy = p.total_energy;
            d.mean_bounce_interval = p.mean_bounce_interval;
            return d;
        }

        SpectralFeaturesDesc to_desc(const A::SpectralFeatures &f) {
            return SpectralFeaturesDesc{f.centroid_hz, f.spread_hz, f.rolloff_hz, f.flatness, f.flux, f.crest, f.slope, f.energy};
        }

        template <class T>
        rust::Vec<T> to_rust(const std::vector<T> &v) {
            rust::Vec<T> out;
            out.reserve(v.size());
            for (const T &x : v) out.push_back(x);
            return out;
        }

        std::span<const float> span_of(rust::Slice<const float> s) { return {s.data(), s.size()}; }

    } // namespace

    ReverbSettingsDesc reverb_settings_default() {
        const A::PhysicalReverbSettings d;
        ReverbSettingsDesc out{};
        out.rays = d.solver.rays;
        out.max_bounces = d.solver.max_bounces;
        out.max_seconds = d.solver.max_seconds;
        out.sample_rate = d.solver.sample_rate;
        out.receiver_radius = d.solver.receiver_radius;
        out.speed_of_sound = d.solver.speed_of_sound;
        out.early_seconds = d.solver.early_seconds;
        for (int i = 0; i < 3; ++i) out.air_absorption_db_per_meter[i] = d.solver.air_absorption_db_per_meter[i];
        out.seed = d.solver.seed;
        out.threads = d.solver.threads;
        out.include_direct = d.solver.include_direct;
        out.ambisonic = d.solver.output == A::ReverbOutput::FirstOrderAmbisonic;
        out.listener_distance = d.listener_distance;
        out.source_offset = d.source_offset;
        out.min_interval_seconds = d.min_interval_seconds;
        out.fade_ms = d.fade_ms;
        return out;
    }

    std::unique_ptr<MaterialsObj> materials_new(bool defaults) {
        auto obj = std::make_unique<MaterialsObj>();
        obj->table = std::make_shared<A::AcousticMaterialTable>(defaults ? A::AcousticMaterialTable::with_defaults() : A::AcousticMaterialTable{});
        return obj;
    }

    std::uint32_t materials_add(const MaterialsObj &materials, const MaterialDesc &material) {
        if (material.name.empty()) throw std::invalid_argument("a material needs a name");
        A::AcousticMaterial m;
        m.name = SFT::UString::try_from_utf8(std::string_view{material.name.data(), material.name.size()}).value_or(SFT::UString{});
        for (int i = 0; i < 3; ++i) {
            m.absorption[i] = std::clamp(material.absorption[i], 0.0f, 1.0f);
            m.transmission[i] = std::clamp(material.transmission[i], 0.0f, 1.0f);
        }
        m.scattering = std::clamp(material.scattering, 0.0f, 1.0f);
        return materials.table->add(std::move(m));
    }

    std::uint32_t materials_find(const MaterialsObj &materials, rust::Str name) {
        const SFT::UString key = SFT::UString::try_from_utf8(std::string_view{name.data(), name.size()}).value_or(SFT::UString{});
        return materials.table->find(key);
    }

    std::unique_ptr<VoxelGridObj> grid_new(float voxel_size, std::array<float, 3> origin) {
        if (!(voxel_size > 1e-3f) || !std::isfinite(voxel_size)) throw std::invalid_argument("voxel_size must be a positive number of meters");
        auto obj = std::make_unique<VoxelGridObj>();
        obj->grid = std::make_unique<A::AcousticVoxelGrid>(voxel_size, vec3(origin));
        return obj;
    }

    void grid_set(const VoxelGridObj &grid, std::int32_t x, std::int32_t y, std::int32_t z, std::uint32_t material) {
        if (std::abs(x) < (1 << 23) && std::abs(y) < (1 << 23) && std::abs(z) < (1 << 23)) grid.grid->set({x, y, z}, material);
    }

    std::uint32_t grid_get(const VoxelGridObj &grid, std::int32_t x, std::int32_t y, std::int32_t z) { return grid.grid->get({x, y, z}); }

    void grid_fill_box(const VoxelGridObj &grid, std::array<std::int32_t, 3> low, std::array<std::int32_t, 3> high, std::uint32_t material) {
        const std::int64_t cells = (static_cast<std::int64_t>(high[0]) - low[0] + 1) * (static_cast<std::int64_t>(high[1]) - low[1] + 1) * (static_cast<std::int64_t>(high[2]) - low[2] + 1);
        if (cells > (std::int64_t{1} << 28)) throw std::out_of_range("that box holds too many voxels");
        for (int i = 0; i < 3; ++i) {
            if (std::abs(low[i]) >= (1 << 23) || std::abs(high[i]) >= (1 << 23)) throw std::out_of_range("voxel coordinate out of range");
        }
        grid.grid->fill_box({low[0], low[1], low[2]}, {high[0], high[1], high[2]}, material);
    }

    std::uint64_t grid_voxelize_mesh(const VoxelGridObj &grid, rust::Slice<const float> positions, rust::Slice<const std::uint32_t> indices, std::uint32_t material,
                                     std::array<float, 16> transform, bool keep_existing) {
        if (positions.size() % 3 != 0 || indices.size() % 3 != 0) throw std::invalid_argument("positions and indices must hold whole vertices and triangles");
        std::vector<glm::vec3> points(positions.size() / 3);
        for (std::size_t i = 0; i < points.size(); ++i) points[i] = {positions[i * 3], positions[i * 3 + 1], positions[i * 3 + 2]};
        glm::mat4 matrix(1.0f);
        std::memcpy(&matrix[0][0], transform.data(), sizeof(float) * 16);
        return grid.grid->voxelize_mesh(points, std::span<const std::uint32_t>(indices.data(), indices.size()), material, matrix,
                                        keep_existing ? A::AcousticVoxelGrid::Overwrite::KeepExisting : A::AcousticVoxelGrid::Overwrite::Replace);
    }

    std::uint64_t grid_count(const VoxelGridObj &grid) { return grid.grid->voxel_count(); }

    rust::Vec<std::uint8_t> grid_serialize(const VoxelGridObj &grid) {
        const std::vector<std::byte> bytes = grid.grid->serialize();
        rust::Vec<std::uint8_t> out;
        out.reserve(bytes.size());
        for (const std::byte b : bytes) out.push_back(static_cast<std::uint8_t>(b));
        return out;
    }

    std::unique_ptr<VoxelGridObj> grid_deserialize(rust::Slice<const std::uint8_t> bytes) {
        auto loaded = A::AcousticVoxelGrid::deserialize(std::span<const std::byte>(reinterpret_cast<const std::byte *>(bytes.data()), bytes.size()));
        if (!loaded) throw std::invalid_argument(std::string(loaded.error().cpp_string_view()));
        auto obj = std::make_unique<VoxelGridObj>();
        obj->grid = std::make_unique<A::AcousticVoxelGrid>(std::move(*loaded));
        return obj;
    }

    float grid_voxel_size(const VoxelGridObj &grid) { return grid.grid->voxel_size(); }

    bool grid_bounds(const VoxelGridObj &grid, std::array<float, 3> &low, std::array<float, 3> &high) {
        glm::vec3 a, b;
        if (!grid.grid->world_bounds(a, b)) return false;
        low = {a.x, a.y, a.z};
        high = {b.x, b.y, b.z};
        return true;
    }

    std::unique_ptr<SceneObj> scene_build(const VoxelGridObj &grid) {
        auto obj = std::make_unique<SceneObj>();
        obj->bvh = A::VoxelBvh::build(*grid.grid);
        return obj;
    }

    std::uint64_t scene_boxes(const SceneObj &scene) { return scene.bvh->box_count(); }
    std::uint64_t scene_voxels(const SceneObj &scene) { return scene.bvh->voxel_count(); }

    RayHitDesc scene_raycast(const SceneObj &scene, std::array<float, 3> origin, std::array<float, 3> direction, float max_distance) {
        glm::vec3 d = vec3(direction);
        const float length = glm::length(d);
        if (!(length > 1e-6f) || !std::isfinite(length)) throw std::invalid_argument("direction must be a non-zero vector");
        A::AudioRayHit hit;
        RayHitDesc out{};
        out.found = scene.bvh->closest_hit(vec3(origin), d / length, max_distance, hit);
        if (out.found) {
            out.distance = hit.distance;
            out.normal = {hit.normal.x, hit.normal.y, hit.normal.z};
            out.material = hit.material;
        }
        return out;
    }

    std::unique_ptr<RoomObj> room_solve(const SceneObj &scene, const MaterialsObj &materials, std::array<float, 3> source, std::array<float, 3> listener,
                                        const ReverbSettingsDesc &settings) {
        const A::PhysicalReverbSettings parsed = to_settings(settings);
        A::ReverbSolver solver(scene.bvh, std::make_shared<A::AcousticMaterialTable>(*materials.table));
        auto obj = std::make_unique<RoomObj>();
        obj->response = solver.solve(vec3(source), vec3(listener), parsed.solver);
        return obj;
    }

    RoomParametersDesc room_parameters(const RoomObj &room) { return to_desc(room.response.parameters); }

    RoomInfoDesc room_info(const RoomObj &room) {
        const A::RoomImpulseResponse &r = room.response;
        RoomInfoDesc d{};
        d.channels = r.impulse ? r.impulse->channels : 0;
        d.sample_rate = r.impulse ? r.impulse->sample_rate : 0;
        d.frames = r.impulse ? r.impulse->frames() : 0;
        d.early_arrivals = r.early.size();
        d.rays_traced = r.rays_traced;
        d.paths_to_listener = r.paths_to_listener;
        d.solve_seconds = r.solve_seconds;
        d.direct_distance = r.direct_distance;
        d.direct_visible = r.direct_visible;
        return d;
    }

    rust::Vec<float> room_impulse(const RoomObj &room) {
        rust::Vec<float> out;
        if (room.response.impulse && room.response.impulse->samples) {
            const auto &s = *room.response.impulse->samples;
            out.reserve(s.size());
            for (const float v : s) out.push_back(v);
        }
        return out;
    }

    rust::Vec<float> room_impulse_decoded(const RoomObj &room, rust::Slice<const float> azimuths, rust::Slice<const float> elevations, rust::Slice<const std::uint8_t> lfe) {
        if (azimuths.size() == 0 || azimuths.size() > 64 || azimuths.size() != elevations.size() || (lfe.size() != 0 && lfe.size() != azimuths.size())) {
            throw std::invalid_argument("describe 1..64 speakers with matching azimuths, elevations and (optionally) LFE flags");
        }
        if (!room.response.impulse || room.response.impulse->channels != 4) throw std::runtime_error("the response is not first-order ambisonic (solve with ambisonic = true)");
        A::SpeakerLayout layout;
        for (std::size_t i = 0; i < azimuths.size(); ++i) {
            const bool is_lfe = lfe.size() != 0 && lfe[i] != 0;
            layout.speakers.push_back({is_lfe ? A::ChannelRole::Lfe : A::ChannelRole::Mono, azimuths[i], elevations[i]});
        }
        const auto decoded = A::decode_ambisonic_impulse(*room.response.impulse, layout);
        rust::Vec<float> out;
        if (decoded && decoded->samples) {
            out.reserve(decoded->samples->size());
            for (const float v : *decoded->samples) out.push_back(v);
        }
        return out;
    }

    rust::Vec<ArrivalDesc> room_early(const RoomObj &room) {
        rust::Vec<ArrivalDesc> out;
        out.reserve(room.response.early.size());
        for (const A::ReverbArrival &a : room.response.early) {
            out.push_back(ArrivalDesc{a.seconds, {a.energy[0], a.energy[1], a.energy[2]}, {a.direction.x, a.direction.y, a.direction.z}});
        }
        return out;
    }

    rust::Vec<float> room_energy_time(const RoomObj &room, std::uint32_t band) {
        if (band >= 3) throw std::out_of_range("band must be 0, 1 or 2");
        return to_rust(room.response.energy_time[band]);
    }

    void acoustics_enable(const sturdy_rs::audio::SystemBox &system, const SceneObj &scene, const MaterialsObj &materials) {
        // The provider gets a snapshot of the table, so later edits cannot race the tracing thread.
        system.world->set_acoustics(std::make_shared<A::RaycastAcoustics>(scene.bvh, std::make_shared<A::AcousticMaterialTable>(*materials.table)));
    }

    void acoustics_disable(const sturdy_rs::audio::SystemBox &system) { system.world->set_acoustics(nullptr); }

    std::unique_ptr<ReverbObj> reverb_attach(const sturdy_rs::audio::SystemBox &system, std::uint32_t bus, const SceneObj &scene, const MaterialsObj &materials,
                                             const ReverbSettingsDesc &settings) {
        A::PhysicalReverbSettings parsed = to_settings(settings);
        parsed.solver.include_direct = false; // the mixer plays the direct path
        const auto bus_info = system.engine->describe_bus(bus);
        if (!bus_info) throw std::out_of_range("no such bus");
        const auto output_info = system.engine->describe_output(bus_info->output);
        if (!output_info) throw std::runtime_error("the bus's output is unknown");
        A::SpeakerLayout layout;
        for (const A::ChannelDescription &c : output_info->layout.speakers) {
            const std::string_view role = c.role.cpp_string_view();
            layout.speakers.push_back({role == "lfe" || role == "lfe2" ? A::ChannelRole::Lfe : A::ChannelRole::Mono, c.azimuth_degrees, c.elevation_degrees});
        }
        if (layout.speakers.empty()) throw std::runtime_error("the bus's output has no speakers");
        auto reverb = std::make_shared<A::PhysicalReverb>(scene.bvh, std::make_shared<A::AcousticMaterialTable>(*materials.table), parsed, layout);
        system.engine->add_effect(bus, reverb->effect());
        system.world->add_physical_reverb(reverb); // advanced by `system_update`, like the engine's
        auto obj = std::make_unique<ReverbObj>();
        obj->reverb = std::move(reverb);
        return obj;
    }

    void reverb_update(const ReverbObj &reverb, std::array<float, 3> listener) { reverb.reverb->update(vec3(listener)); }
    void reverb_set_scene(const ReverbObj &reverb, const SceneObj &scene) { reverb.reverb->set_scene(scene.bvh); }
    void reverb_set_source(const ReverbObj &reverb, std::array<float, 3> source, bool enabled) {
        if (enabled) reverb.reverb->set_source(vec3(source));
        else reverb.reverb->set_source(std::nullopt);
    }
    void reverb_wait(const ReverbObj &reverb) { reverb.reverb->wait(); }
    RoomParametersDesc reverb_parameters(const ReverbObj &reverb) { return to_desc(reverb.reverb->parameters()); }
    std::uint64_t reverb_solves(const ReverbObj &reverb) { return reverb.reverb->solves(); }
    bool reverb_solving(const ReverbObj &reverb) { return reverb.reverb->solving(); }

    rust::Vec<float> analysis_window(std::uint32_t window_type, std::uint32_t size, bool periodic, float parameter) {
        if (window_type > 10 || size == 0 || size > (1u << 26)) throw std::invalid_argument("a window needs a type 0..10 and a size");
        return to_rust(A::make_window(static_cast<A::WindowType>(window_type), size, periodic, parameter));
    }

    void analysis_fft(rust::Slice<const float> input, rust::Vec<float> &re, rust::Vec<float> &im) {
        if (input.size() < 2 || input.size() > (1u << 26)) throw std::invalid_argument("an FFT needs 2 to 2^26 samples");
        A::RealFft fft(static_cast<std::uint32_t>(input.size()));
        std::vector<float> r(fft.bins()), i(fft.bins());
        fft.forward(input.data(), r.data(), i.data());
        re = to_rust(r);
        im = to_rust(i);
    }

    rust::Vec<float> analysis_ifft(rust::Slice<const float> re, rust::Slice<const float> im, std::uint32_t n) {
        if (n < 2 || n > (1u << 26) || re.size() < n / 2 + 1 || im.size() < n / 2 + 1) throw std::invalid_argument("an inverse FFT needs n / 2 + 1 bins for n samples");
        A::RealFft fft(n);
        std::vector<float> out(n);
        fft.inverse(re.data(), im.data(), out.data());
        return to_rust(out);
    }

    std::array<std::uint32_t, 2> analysis_spectrogram(rust::Slice<const float> samples, std::uint32_t sample_rate, const StftDesc &options, rust::Vec<float> &out) {
        if (samples.size() == 0) throw std::invalid_argument("no samples");
        if (options.window_type > 10 || options.window_size < 2 || options.window_size > (1u << 22) || options.hop == 0) throw std::invalid_argument("invalid STFT options");
        A::StftSettings settings;
        settings.window_size = options.window_size;
        settings.hop = options.hop;
        settings.fft_size = options.fft_size;
        settings.window = static_cast<A::WindowType>(options.window_type);
        settings.center = options.center;
        A::Stft stft(settings);
        const A::SpectrumFrames frames = stft.magnitude(span_of(samples), sample_rate);
        out = to_rust(frames.data);
        return {frames.frames, frames.bins};
    }

    SpectralFeaturesDesc analysis_features(rust::Slice<const float> magnitudes, std::uint32_t fft_size, std::uint32_t sample_rate, rust::Slice<const float> previous) {
        if (magnitudes.size() < 2 || fft_size < 2) throw std::invalid_argument("features need a magnitude spectrum and its FFT size");
        return to_desc(A::spectral_features(span_of(magnitudes), fft_size, sample_rate, previous.size() == magnitudes.size() ? span_of(previous) : std::span<const float>{}));
    }

    PitchDesc analysis_pitch(rust::Slice<const float> samples, std::uint32_t sample_rate, float min_hz, float max_hz, float threshold) {
        if (sample_rate == 0 || !(min_hz > 0.0f) || !(max_hz > min_hz)) throw std::invalid_argument("pitch: need a sample rate and 0 < min_hz < max_hz");
        const A::PitchEstimate p = A::estimate_pitch(span_of(samples), sample_rate, min_hz, max_hz, threshold > 0.0f ? threshold : 0.15f);
        return PitchDesc{p.frequency_hz, p.confidence};
    }

    rust::Vec<double> analysis_onsets(rust::Slice<const float> samples, std::uint32_t sample_rate) {
        if (sample_rate == 0) throw std::invalid_argument("sample_rate must not be 0");
        return to_rust(A::detect_onsets(span_of(samples), sample_rate));
    }

    TempoDesc analysis_tempo(rust::Slice<const float> samples, std::uint32_t sample_rate, double min_bpm, double max_bpm) {
        if (sample_rate == 0) throw std::invalid_argument("sample_rate must not be 0");
        double hop = 0.0;
        const auto novelty = A::onset_strength(span_of(samples), sample_rate, {}, &hop);
        const A::TempoEstimate t = A::estimate_tempo(novelty, hop, min_bpm > 0.0 ? min_bpm : 60.0, max_bpm > min_bpm ? max_bpm : 200.0);
        return TempoDesc{t.bpm, t.confidence};
    }

    rust::Vec<double> analysis_beats(rust::Slice<const float> samples, std::uint32_t sample_rate, double bpm) {
        if (sample_rate == 0) throw std::invalid_argument("sample_rate must not be 0");
        double hop = 0.0;
        const auto novelty = A::onset_strength(span_of(samples), sample_rate, {}, &hop);
        if (!(bpm > 0.0)) bpm = A::estimate_tempo(novelty, hop).bpm;
        return to_rust(A::track_beats(novelty, hop, bpm));
    }

    DelayDesc analysis_delay(rust::Slice<const float> a, rust::Slice<const float> b, std::uint32_t sample_rate, double max_delay_seconds) {
        if (a.size() == 0 || b.size() == 0 || sample_rate == 0) throw std::invalid_argument("delay: two non-empty signals and a sample rate are required");
        const A::TimeDelay d = A::estimate_delay_gcc_phat(span_of(a), span_of(b), sample_rate, max_delay_seconds);
        return DelayDesc{d.seconds, d.peak};
    }

    rust::Vec<float> analysis_autocorrelation(rust::Slice<const float> samples, std::uint64_t max_lag, bool normalize) {
        return to_rust(A::autocorrelation(span_of(samples), static_cast<std::size_t>(max_lag), normalize));
    }

    std::unique_ptr<SpectrumObj> spectrum_new(std::uint32_t fft_size, std::uint32_t hop, std::uint32_t sample_rate, std::uint32_t window_type) {
        if (fft_size < 16 || fft_size > (1u << 22) || hop == 0 || sample_rate == 0 || window_type > 10) {
            throw std::invalid_argument("spectrum: fft_size 16..2^22, a hop, a sample rate and a window type 0..10 are required");
        }
        A::StreamingSpectrumSettings settings;
        settings.fft_size = fft_size;
        settings.hop = hop;
        settings.sample_rate = sample_rate;
        settings.window = static_cast<A::WindowType>(window_type);
        auto obj = std::make_unique<SpectrumObj>();
        obj->spectrum = std::make_unique<A::StreamingSpectrum>(settings);
        return obj;
    }

    std::uint32_t spectrum_push(const SpectrumObj &spectrum, rust::Slice<const float> samples) { return spectrum.spectrum->push(span_of(samples)); }

    void spectrum_bars(const SpectrumObj &spectrum, std::uint32_t count, float low_hz, float high_hz, float floor_db, rust::Vec<float> &levels, rust::Vec<float> &peaks) {
        if (count == 0 || count > 4096 || !(low_hz > 0.0f) || !(high_hz > low_hz) || !(floor_db < 0.0f)) throw std::invalid_argument("bars: 1..4096 bars, 0 < low_hz < high_hz and a negative floor_db are required");
        std::vector<float> l, p;
        spectrum.spectrum->bars(count, l, p, low_hz, high_hz, floor_db);
        levels = to_rust(l);
        peaks = to_rust(p);
    }

    rust::Vec<float> spectrum_magnitudes(const SpectrumObj &spectrum) {
        const auto m = spectrum.spectrum->magnitudes();
        rust::Vec<float> out;
        out.reserve(m.size());
        for (const float v : m) out.push_back(v);
        return out;
    }

    SpectralFeaturesDesc spectrum_features(const SpectrumObj &spectrum) { return to_desc(spectrum.spectrum->features()); }

} // namespace sturdy_rs::acoustics
