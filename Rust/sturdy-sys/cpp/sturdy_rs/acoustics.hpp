// Rust <-> SturdyEngine 5 shim for the acoustic scene (voxels, BVH, physical reverb) and the signal-analysis tools. See src/acoustics.rs.
#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include <rust/cxx.h>

#include <Audio/AcousticReverb.hpp>
#include <Audio/AcousticVoxels.hpp>
#include <Audio/Acoustics.hpp>
#include <Audio/Spectral.hpp>

#include "sturdy_rs/audio.hpp"

namespace sturdy_rs::acoustics {

    struct MaterialDesc;
    struct RayHitDesc;
    struct ReverbSettingsDesc;
    struct RoomParametersDesc;
    struct RoomInfoDesc;
    struct ArrivalDesc;
    struct SpectralFeaturesDesc;
    struct PitchDesc;
    struct TempoDesc;
    struct DelayDesc;
    struct StftDesc;

    struct MaterialsObj {
        std::shared_ptr<SFT::Audio::AcousticMaterialTable> table;
    };
    struct VoxelGridObj {
        std::unique_ptr<SFT::Audio::AcousticVoxelGrid> grid;
    };
    struct SceneObj {
        std::shared_ptr<SFT::Audio::VoxelBvh> bvh;
    };
    struct RoomObj {
        SFT::Audio::RoomImpulseResponse response;
    };
    struct ReverbObj {
        std::shared_ptr<SFT::Audio::PhysicalReverb> reverb;
    };
    struct SpectrumObj {
        std::unique_ptr<SFT::Audio::StreamingSpectrum> spectrum;
    };

    ReverbSettingsDesc reverb_settings_default();

    std::unique_ptr<MaterialsObj> materials_new(bool defaults);
    std::uint32_t materials_add(const MaterialsObj &materials, const MaterialDesc &material);
    std::uint32_t materials_find(const MaterialsObj &materials, rust::Str name);

    std::unique_ptr<VoxelGridObj> grid_new(float voxel_size, std::array<float, 3> origin);
    void grid_set(const VoxelGridObj &grid, std::int32_t x, std::int32_t y, std::int32_t z, std::uint32_t material);
    std::uint32_t grid_get(const VoxelGridObj &grid, std::int32_t x, std::int32_t y, std::int32_t z);
    void grid_fill_box(const VoxelGridObj &grid, std::array<std::int32_t, 3> low, std::array<std::int32_t, 3> high, std::uint32_t material);
    std::uint64_t grid_voxelize_mesh(const VoxelGridObj &grid, rust::Slice<const float> positions, rust::Slice<const std::uint32_t> indices, std::uint32_t material,
                                     std::array<float, 16> transform, bool keep_existing);
    std::uint64_t grid_count(const VoxelGridObj &grid);
    rust::Vec<std::uint8_t> grid_serialize(const VoxelGridObj &grid);
    std::unique_ptr<VoxelGridObj> grid_deserialize(rust::Slice<const std::uint8_t> bytes);
    float grid_voxel_size(const VoxelGridObj &grid);
    bool grid_bounds(const VoxelGridObj &grid, std::array<float, 3> &low, std::array<float, 3> &high);

    std::unique_ptr<SceneObj> scene_build(const VoxelGridObj &grid);
    std::uint64_t scene_boxes(const SceneObj &scene);
    std::uint64_t scene_voxels(const SceneObj &scene);
    RayHitDesc scene_raycast(const SceneObj &scene, std::array<float, 3> origin, std::array<float, 3> direction, float max_distance);

    std::unique_ptr<RoomObj> room_solve(const SceneObj &scene, const MaterialsObj &materials, std::array<float, 3> source, std::array<float, 3> listener,
                                        const ReverbSettingsDesc &settings);
    RoomParametersDesc room_parameters(const RoomObj &room);
    RoomInfoDesc room_info(const RoomObj &room);
    rust::Vec<float> room_impulse(const RoomObj &room);
    rust::Vec<float> room_impulse_decoded(const RoomObj &room, rust::Slice<const float> azimuths, rust::Slice<const float> elevations, rust::Slice<const std::uint8_t> lfe);
    rust::Vec<ArrivalDesc> room_early(const RoomObj &room);
    rust::Vec<float> room_energy_time(const RoomObj &room, std::uint32_t band);

    void acoustics_enable(const sturdy_rs::audio::SystemBox &system, const SceneObj &scene, const MaterialsObj &materials);
    void acoustics_disable(const sturdy_rs::audio::SystemBox &system);
    std::unique_ptr<ReverbObj> reverb_attach(const sturdy_rs::audio::SystemBox &system, std::uint32_t bus, const SceneObj &scene, const MaterialsObj &materials,
                                             const ReverbSettingsDesc &settings);
    void reverb_update(const ReverbObj &reverb, std::array<float, 3> listener);
    void reverb_set_scene(const ReverbObj &reverb, const SceneObj &scene);
    void reverb_set_source(const ReverbObj &reverb, std::array<float, 3> source, bool enabled);
    void reverb_wait(const ReverbObj &reverb);
    RoomParametersDesc reverb_parameters(const ReverbObj &reverb);
    std::uint64_t reverb_solves(const ReverbObj &reverb);
    bool reverb_solving(const ReverbObj &reverb);

    rust::Vec<float> analysis_window(std::uint32_t window_type, std::uint32_t size, bool periodic, float parameter);
    void analysis_fft(rust::Slice<const float> input, rust::Vec<float> &re, rust::Vec<float> &im);
    rust::Vec<float> analysis_ifft(rust::Slice<const float> re, rust::Slice<const float> im, std::uint32_t n);
    std::array<std::uint32_t, 2> analysis_spectrogram(rust::Slice<const float> samples, std::uint32_t sample_rate, const StftDesc &options, rust::Vec<float> &out);
    SpectralFeaturesDesc analysis_features(rust::Slice<const float> magnitudes, std::uint32_t fft_size, std::uint32_t sample_rate, rust::Slice<const float> previous);
    PitchDesc analysis_pitch(rust::Slice<const float> samples, std::uint32_t sample_rate, float min_hz, float max_hz, float threshold);
    rust::Vec<double> analysis_onsets(rust::Slice<const float> samples, std::uint32_t sample_rate);
    TempoDesc analysis_tempo(rust::Slice<const float> samples, std::uint32_t sample_rate, double min_bpm, double max_bpm);
    rust::Vec<double> analysis_beats(rust::Slice<const float> samples, std::uint32_t sample_rate, double bpm);
    DelayDesc analysis_delay(rust::Slice<const float> a, rust::Slice<const float> b, std::uint32_t sample_rate, double max_delay_seconds);
    rust::Vec<float> analysis_autocorrelation(rust::Slice<const float> samples, std::uint64_t max_lag, bool normalize);

    std::unique_ptr<SpectrumObj> spectrum_new(std::uint32_t fft_size, std::uint32_t hop, std::uint32_t sample_rate, std::uint32_t window_type);
    std::uint32_t spectrum_push(const SpectrumObj &spectrum, rust::Slice<const float> samples);
    void spectrum_bars(const SpectrumObj &spectrum, std::uint32_t count, float low_hz, float high_hz, float floor_db, rust::Vec<float> &levels, rust::Vec<float> &peaks);
    rust::Vec<float> spectrum_magnitudes(const SpectrumObj &spectrum);
    SpectralFeaturesDesc spectrum_features(const SpectrumObj &spectrum);

} // namespace sturdy_rs::acoustics
