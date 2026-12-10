//! Raw `cxx` bindings for the acoustic scene and the signal-analysis tools of the audio package: acoustic materials, voxel grids
//! (voxelized meshes), the BVH built over them, physically based room responses and the reverb that plays them, and the spectral and
//! musical analysis functions. Safe wrappers live in `sturdy::acoustics`.

#[cxx::bridge(namespace = "sturdy_rs::acoustics")]
pub mod ffi {
    /// An acoustic material. Bands: below 250 Hz, 250 Hz - 4 kHz, above 4 kHz.
    #[derive(Debug, Clone, PartialEq)]
    struct MaterialDesc {
        name: String,
        /// Fraction of incident energy absorbed per band.
        absorption: [f32; 3],
        /// Fraction of amplitude that passes through one surface per band.
        transmission: [f32; 3],
        /// 0 mirror ... 1 fully diffuse.
        scattering: f32,
    }

    #[derive(Debug, Clone, Copy, PartialEq)]
    struct RayHitDesc {
        found: bool,
        distance: f32,
        normal: [f32; 3],
        material: u32,
    }

    #[derive(Debug, Clone, Copy, PartialEq)]
    struct ReverbSettingsDesc {
        rays: u32,
        max_bounces: u32,
        max_seconds: f32,
        sample_rate: u32,
        receiver_radius: f32,
        speed_of_sound: f32,
        early_seconds: f32,
        air_absorption_db_per_meter: [f32; 3],
        seed: u32,
        threads: u32,
        include_direct: bool,
        /// First-order ambisonic output (4 channels) rather than mono.
        ambisonic: bool,
        listener_distance: f32,
        source_offset: f32,
        min_interval_seconds: f32,
        fade_ms: f32,
    }

    #[derive(Debug, Clone, Copy, PartialEq, Default)]
    struct RoomParametersDesc {
        rt60: [f32; 3],
        rt60_broadband: f32,
        early_decay_time: f32,
        clarity_c80_db: f32,
        definition_d50: f32,
        total_energy: f32,
        mean_bounce_interval: f32,
    }

    #[derive(Debug, Clone, Copy, PartialEq, Default)]
    struct RoomInfoDesc {
        channels: u32,
        sample_rate: u32,
        frames: u64,
        early_arrivals: u64,
        rays_traced: u64,
        paths_to_listener: u64,
        solve_seconds: f64,
        direct_distance: f32,
        direct_visible: bool,
    }

    #[derive(Debug, Clone, Copy, PartialEq)]
    struct ArrivalDesc {
        seconds: f32,
        energy: [f32; 3],
        /// Unit vector from the listener toward where the sound comes from.
        direction: [f32; 3],
    }

    #[derive(Debug, Clone, Copy, PartialEq, Default)]
    struct SpectralFeaturesDesc {
        centroid_hz: f32,
        spread_hz: f32,
        rolloff_hz: f32,
        flatness: f32,
        flux: f32,
        crest: f32,
        slope: f32,
        energy: f32,
    }

    #[derive(Debug, Clone, Copy, PartialEq, Default)]
    struct PitchDesc {
        frequency_hz: f32,
        confidence: f32,
    }

    #[derive(Debug, Clone, Copy, PartialEq, Default)]
    struct TempoDesc {
        bpm: f64,
        confidence: f32,
    }

    #[derive(Debug, Clone, Copy, PartialEq, Default)]
    struct DelayDesc {
        seconds: f64,
        peak: f32,
    }

    #[derive(Debug, Clone, Copy, PartialEq)]
    struct StftDesc {
        window_size: u32,
        hop: u32,
        fft_size: u32,
        window_type: u32,
        center: bool,
    }

    unsafe extern "C++" {
        include!("sturdy_rs/acoustics.hpp");
        include!("sturdy_rs/audio.hpp");

        /// The audio system (reused from the audio bridge; the namespace override is required for the alias to match its identity).
        #[namespace = "sturdy_rs::audio"]
        type SystemBox = crate::audio::ffi::SystemBox;

        type MaterialsObj;
        type VoxelGridObj;
        type SceneObj;
        type RoomObj;
        type ReverbObj;
        type SpectrumObj;

        fn reverb_settings_default() -> ReverbSettingsDesc;

        /// A table of materials; with `defaults` it starts with concrete, brick, wood, glass, drywall, carpet, metal, fabric, foliage (ids 0..8).
        fn materials_new(defaults: bool) -> UniquePtr<MaterialsObj>;
        fn materials_add(materials: &MaterialsObj, material: &MaterialDesc) -> Result<u32>;
        /// `u32::MAX` when there is no material of that name.
        fn materials_find(materials: &MaterialsObj, name: &str) -> u32;

        fn grid_new(voxel_size: f32, origin: [f32; 3]) -> Result<UniquePtr<VoxelGridObj>>;
        fn grid_set(grid: &VoxelGridObj, x: i32, y: i32, z: i32, material: u32);
        fn grid_get(grid: &VoxelGridObj, x: i32, y: i32, z: i32) -> u32;
        fn grid_fill_box(grid: &VoxelGridObj, low: [i32; 3], high: [i32; 3], material: u32) -> Result<()>;
        /// `positions` is 3 floats per vertex, `indices` 3 per triangle; `transform` is a column-major 4x4. Returns the voxels newly filled.
        fn grid_voxelize_mesh(grid: &VoxelGridObj, positions: &[f32], indices: &[u32], material: u32, transform: [f32; 16], keep_existing: bool) -> Result<u64>;
        fn grid_count(grid: &VoxelGridObj) -> u64;
        fn grid_serialize(grid: &VoxelGridObj) -> Vec<u8>;
        fn grid_deserialize(bytes: &[u8]) -> Result<UniquePtr<VoxelGridObj>>;
        fn grid_voxel_size(grid: &VoxelGridObj) -> f32;
        /// The world bounds `[low, high]`, false when the grid is empty.
        fn grid_bounds(grid: &VoxelGridObj, low: &mut [f32; 3], high: &mut [f32; 3]) -> bool;

        fn scene_build(grid: &VoxelGridObj) -> UniquePtr<SceneObj>;
        fn scene_boxes(scene: &SceneObj) -> u64;
        fn scene_voxels(scene: &SceneObj) -> u64;
        fn scene_raycast(scene: &SceneObj, origin: [f32; 3], direction: [f32; 3], max_distance: f32) -> Result<RayHitDesc>;

        fn room_solve(scene: &SceneObj, materials: &MaterialsObj, source: [f32; 3], listener: [f32; 3], settings: &ReverbSettingsDesc) -> Result<UniquePtr<RoomObj>>;
        fn room_parameters(room: &RoomObj) -> RoomParametersDesc;
        fn room_info(room: &RoomObj) -> RoomInfoDesc;
        /// Interleaved frames of the response (`info.channels` per frame).
        fn room_impulse(room: &RoomObj) -> Vec<f32>;
        /// The response decoded to loudspeakers: one entry per speaker of azimuth (degrees, positive to the left), elevation and LFE flag.
        fn room_impulse_decoded(room: &RoomObj, azimuths: &[f32], elevations: &[f32], lfe: &[u8]) -> Result<Vec<f32>>;
        fn room_early(room: &RoomObj) -> Vec<ArrivalDesc>;
        fn room_energy_time(room: &RoomObj, band: u32) -> Result<Vec<f32>>;

        /// Makes the audio system trace this scene for occlusion, directionality, propagation delay and bounces (default settings); driven by
        /// `system_update` once a frame.
        fn acoustics_enable(system: &SystemBox, scene: &SceneObj, materials: &MaterialsObj);
        fn acoustics_disable(system: &SystemBox);
        /// Puts a physical reverb on `bus` of the audio system; the system's `system_update` advances it every frame (`reverb_update` also works).
        fn reverb_attach(system: &SystemBox, bus: u32, scene: &SceneObj, materials: &MaterialsObj, settings: &ReverbSettingsDesc) -> Result<UniquePtr<ReverbObj>>;
        fn reverb_update(reverb: &ReverbObj, listener: [f32; 3]);
        fn reverb_set_scene(reverb: &ReverbObj, scene: &SceneObj);
        /// Ties the reverb to one source (`enabled`), or back to the shared listener-centred response.
        fn reverb_set_source(reverb: &ReverbObj, source: [f32; 3], enabled: bool);
        fn reverb_wait(reverb: &ReverbObj);
        fn reverb_parameters(reverb: &ReverbObj) -> RoomParametersDesc;
        fn reverb_solves(reverb: &ReverbObj) -> u64;
        fn reverb_solving(reverb: &ReverbObj) -> bool;

        // ---- analysis ----------------------------------------------------------------------------------------------------------------
        fn analysis_window(window_type: u32, size: u32, periodic: bool, parameter: f32) -> Result<Vec<f32>>;
        /// Real FFT of any length >= 2: `n / 2 + 1` bins into `re` and `im`.
        fn analysis_fft(input: &[f32], re: &mut Vec<f32>, im: &mut Vec<f32>) -> Result<()>;
        fn analysis_ifft(re: &[f32], im: &[f32], n: u32) -> Result<Vec<f32>>;
        /// Magnitude spectrogram, frame-major; returns `[frames, bins]`.
        fn analysis_spectrogram(samples: &[f32], sample_rate: u32, options: &StftDesc, out: &mut Vec<f32>) -> Result<[u32; 2]>;
        fn analysis_features(magnitudes: &[f32], fft_size: u32, sample_rate: u32, previous: &[f32]) -> Result<SpectralFeaturesDesc>;
        fn analysis_pitch(samples: &[f32], sample_rate: u32, min_hz: f32, max_hz: f32, threshold: f32) -> Result<PitchDesc>;
        fn analysis_onsets(samples: &[f32], sample_rate: u32) -> Result<Vec<f64>>;
        fn analysis_tempo(samples: &[f32], sample_rate: u32, min_bpm: f64, max_bpm: f64) -> Result<TempoDesc>;
        fn analysis_beats(samples: &[f32], sample_rate: u32, bpm: f64) -> Result<Vec<f64>>;
        fn analysis_delay(a: &[f32], b: &[f32], sample_rate: u32, max_delay_seconds: f64) -> Result<DelayDesc>;
        fn analysis_autocorrelation(samples: &[f32], max_lag: u64, normalize: bool) -> Vec<f32>;

        fn spectrum_new(fft_size: u32, hop: u32, sample_rate: u32, window_type: u32) -> Result<UniquePtr<SpectrumObj>>;
        fn spectrum_push(spectrum: &SpectrumObj, samples: &[f32]) -> u32;
        fn spectrum_bars(spectrum: &SpectrumObj, count: u32, low_hz: f32, high_hz: f32, floor_db: f32, levels: &mut Vec<f32>, peaks: &mut Vec<f32>) -> Result<()>;
        fn spectrum_magnitudes(spectrum: &SpectrumObj) -> Vec<f32>;
        fn spectrum_features(spectrum: &SpectrumObj) -> SpectralFeaturesDesc;
    }
}
