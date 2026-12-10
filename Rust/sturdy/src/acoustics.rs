//! The acoustic scene as voxels, physically based room reverb, and signal analysis.
//!
//! Raytraced acoustics works on a voxelized copy of the world rather than its triangles: a [`VoxelGrid`] is a sparse grid of cubes, each empty
//! or holding one acoustic material from a [`Materials`] table. Fill it from meshes ([`VoxelGrid::voxelize_mesh`]) or voxel by voxel, save it with the
//! level ([`VoxelGrid::to_bytes`]), and [`Scene::build`] turns it into a bounding-volume hierarchy the engine traces.
//!
//! The reverb is the room's own impulse response, not a filter with a decay knob: [`RoomResponse::solve`] traces energy from a source through
//! the scene (each material absorbing and scattering per frequency band, air absorbing the highs) and records every path that reaches the
//! listener with its arrival time and direction; [`PhysicalReverb`] keeps such a response playing on an [`Audio`] bus as the listener moves.
//! The [`analysis`] module holds the spectral and musical analysis tools (FFT at any length, STFT, pitch, onsets, tempo, beats, GCC-PHAT delay,
//! a live visualizer feed).
//!
//! ```no_run
//! use glam::Vec3;
//! use sturdy::acoustics::{Materials, Scene, VoxelGrid, RoomResponse, ReverbSettings};
//!
//! let mut materials = Materials::with_defaults();
//! let concrete = materials.find("concrete").unwrap();
//! let mut grid = VoxelGrid::new(0.25, Vec3::ZERO)?;
//! grid.fill_box([-1, -1, -1], [32, 24, 12], concrete)?;           // a solid block ...
//! grid.fill_box([0, 0, 0], [31, 23, 11], sturdy::acoustics::NO_MATERIAL)?; // ... hollowed into an 8 x 6 x 3 m room
//! let scene = Scene::build(&grid);
//! let room = RoomResponse::solve(&scene, &materials, Vec3::new(2.0, 1.5, 1.5), Vec3::new(5.5, 3.5, 1.5), &ReverbSettings::default())?;
//! println!("RT60 {:.2} s", room.parameters().rt60_broadband);
//! # Ok::<(), sturdy::acoustics::AcousticsError>(())
//! ```

use cxx::UniquePtr;
use glam::{Mat4, Vec3};
use sturdy_sys::acoustics::ffi;

use crate::audio::{Audio, Bus};

/// What went wrong.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct AcousticsError(pub String);

impl std::fmt::Display for AcousticsError {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        f.write_str(&self.0)
    }
}

impl std::error::Error for AcousticsError {}

impl From<cxx::Exception> for AcousticsError {
    fn from(e: cxx::Exception) -> Self {
        Self(e.what().to_string())
    }
}

/// The material id of an empty voxel.
pub const NO_MATERIAL: u32 = u32::MAX;

/// An acoustic material. Bands: below 250 Hz, 250 Hz - 4 kHz, above 4 kHz.
#[derive(Debug, Clone, PartialEq)]
pub struct Material {
    pub name: String,
    /// Fraction of incident energy absorbed per band (reverb decay).
    pub absorption: [f32; 3],
    /// Fraction of amplitude that passes through one surface per band (occlusion).
    pub transmission: [f32; 3],
    /// 0 is a mirror, 1 scatters evenly like a rough wall.
    pub scattering: f32,
}

/// A table of acoustic materials; a voxel holds an id from it.
pub struct Materials(UniquePtr<ffi::MaterialsObj>);

unsafe impl Send for Materials {}

impl Materials {
    /// An empty table.
    pub fn new() -> Self {
        Self(ffi::materials_new(false))
    }

    /// Starts with concrete, brick, wood, glass, drywall, carpet, metal, fabric and foliage (ids 0..8 in that order).
    pub fn with_defaults() -> Self {
        Self(ffi::materials_new(true))
    }

    /// Adds a material (or replaces the one of the same name) and returns its id.
    pub fn add(&mut self, material: &Material) -> Result<u32, AcousticsError> {
        let desc = ffi::MaterialDesc { name: material.name.clone(), absorption: material.absorption, transmission: material.transmission, scattering: material.scattering };
        Ok(ffi::materials_add(&self.0, &desc)?)
    }

    pub fn find(&self, name: &str) -> Option<u32> {
        let id = ffi::materials_find(&self.0, name);
        (id != NO_MATERIAL).then_some(id)
    }
}

impl Default for Materials {
    fn default() -> Self {
        Self::new()
    }
}

/// A sparse grid of cubes, each empty or holding one material. A voxel's lowest corner is at `origin + coordinate * voxel_size`.
pub struct VoxelGrid(UniquePtr<ffi::VoxelGridObj>);

unsafe impl Send for VoxelGrid {}

impl VoxelGrid {
    pub fn new(voxel_size: f32, origin: Vec3) -> Result<Self, AcousticsError> {
        Ok(Self(ffi::grid_new(voxel_size, origin.to_array())?))
    }

    /// Puts `material` in a voxel ([`NO_MATERIAL`] empties it).
    pub fn set(&mut self, x: i32, y: i32, z: i32, material: u32) {
        ffi::grid_set(&self.0, x, y, z, material);
    }

    pub fn get(&self, x: i32, y: i32, z: i32) -> u32 {
        ffi::grid_get(&self.0, x, y, z)
    }

    /// Fills the box of voxels between two corners, both inclusive.
    pub fn fill_box(&mut self, low: [i32; 3], high: [i32; 3], material: u32) -> Result<(), AcousticsError> {
        Ok(ffi::grid_fill_box(&self.0, low, high, material)?)
    }

    /// Voxelizes a triangle mesh: every voxel a triangle touches gets `material`. `indices` are three per triangle. With `keep_existing` voxels
    /// that already hold a material keep it. Returns the voxels newly filled.
    pub fn voxelize_mesh(&mut self, positions: &[Vec3], indices: &[u32], material: u32, transform: Mat4, keep_existing: bool) -> Result<u64, AcousticsError> {
        let flat: Vec<f32> = positions.iter().flat_map(|p| p.to_array()).collect();
        Ok(ffi::grid_voxelize_mesh(&self.0, &flat, indices, material, transform.to_cols_array(), keep_existing)?)
    }

    /// The number of filled voxels.
    pub fn len(&self) -> u64 {
        ffi::grid_count(&self.0)
    }

    pub fn is_empty(&self) -> bool {
        self.len() == 0
    }

    pub fn voxel_size(&self) -> f32 {
        ffi::grid_voxel_size(&self.0)
    }

    /// The world bounds of the filled voxels; `None` when empty.
    pub fn bounds(&self) -> Option<(Vec3, Vec3)> {
        let (mut low, mut high) = ([0.0f32; 3], [0.0f32; 3]);
        ffi::grid_bounds(&self.0, &mut low, &mut high).then(|| (Vec3::from(low), Vec3::from(high)))
    }

    /// A compact saved form to ship with a level.
    pub fn to_bytes(&self) -> Vec<u8> {
        ffi::grid_serialize(&self.0)
    }

    /// Loads a saved grid; damaged data is refused.
    pub fn from_bytes(bytes: &[u8]) -> Result<Self, AcousticsError> {
        Ok(Self(ffi::grid_deserialize(bytes)?))
    }
}

/// What a ray found.
#[derive(Debug, Clone, Copy, PartialEq)]
pub struct RayHit {
    pub distance: f32,
    /// The face of the voxel box that was entered (axis-aligned).
    pub normal: Vec3,
    pub material: u32,
}

/// The bounding-volume hierarchy over a grid's voxels (neighbours of one material merged into boxes): what the engine traces. A snapshot of
/// the grid at the time it was built.
pub struct Scene(UniquePtr<ffi::SceneObj>);

unsafe impl Send for Scene {}
unsafe impl Sync for Scene {}

impl Scene {
    pub fn build(grid: &VoxelGrid) -> Self {
        Self(ffi::scene_build(&grid.0))
    }

    /// Boxes in the hierarchy (a wall of a thousand voxels is a handful of boxes).
    pub fn box_count(&self) -> u64 {
        ffi::scene_boxes(&self.0)
    }

    pub fn voxel_count(&self) -> u64 {
        ffi::scene_voxels(&self.0)
    }

    /// The nearest surface along `direction` within `max_distance`; a ray that starts inside solid voxels first leaves them.
    pub fn raycast(&self, origin: Vec3, direction: Vec3, max_distance: f32) -> Result<Option<RayHit>, AcousticsError> {
        let hit = ffi::scene_raycast(&self.0, origin.to_array(), direction.to_array(), max_distance)?;
        Ok(hit.found.then(|| RayHit { distance: hit.distance, normal: Vec3::from(hit.normal), material: hit.material }))
    }
}

/// How a room is traced and how the engine's reverb follows the listener.
#[derive(Debug, Clone, Copy, PartialEq)]
pub struct ReverbSettings {
    /// Rays traced per solve (noise falls with its square root): 5000 draft, 20000 clean.
    pub rays: u32,
    /// Safety limit on bounces per ray.
    pub max_bounces: u32,
    /// Length of the response and the longest path traced.
    pub max_seconds: f32,
    pub sample_rate: u32,
    /// The listener is a sphere this big (meters).
    pub receiver_radius: f32,
    pub speed_of_sound: f32,
    /// Reflections before this are individual arrivals; later energy is rendered from the energy-time curve.
    pub early_seconds: f32,
    /// Air absorption per band in dB per meter (zeros turn it off).
    pub air_absorption_db_per_meter: [f32; 3],
    pub seed: u32,
    /// Worker threads (0: all but a couple of cores).
    pub threads: u32,
    /// Include the direct sound (offline solves; the engine's reverb leaves it to the mixer).
    pub include_direct: bool,
    /// First-order ambisonic output (4 channels) rather than mono.
    pub ambisonic: bool,
    /// For [`PhysicalReverb`]: how far the listener may move before the room is solved again, how far from the listener the response's source is
    /// placed, the shortest time between solves, and the crossfade time (ms).
    pub listener_distance: f32,
    pub source_offset: f32,
    pub min_interval_seconds: f32,
    pub fade_ms: f32,
}

impl Default for ReverbSettings {
    fn default() -> Self {
        let d = ffi::reverb_settings_default();
        Self {
            rays: d.rays,
            max_bounces: d.max_bounces,
            max_seconds: d.max_seconds,
            sample_rate: d.sample_rate,
            receiver_radius: d.receiver_radius,
            speed_of_sound: d.speed_of_sound,
            early_seconds: d.early_seconds,
            air_absorption_db_per_meter: d.air_absorption_db_per_meter,
            seed: d.seed,
            threads: d.threads,
            include_direct: d.include_direct,
            ambisonic: d.ambisonic,
            listener_distance: d.listener_distance,
            source_offset: d.source_offset,
            min_interval_seconds: d.min_interval_seconds,
            fade_ms: d.fade_ms,
        }
    }
}

impl ReverbSettings {
    fn to_ffi(self) -> ffi::ReverbSettingsDesc {
        ffi::ReverbSettingsDesc {
            rays: self.rays,
            max_bounces: self.max_bounces,
            max_seconds: self.max_seconds,
            sample_rate: self.sample_rate,
            receiver_radius: self.receiver_radius,
            speed_of_sound: self.speed_of_sound,
            early_seconds: self.early_seconds,
            air_absorption_db_per_meter: self.air_absorption_db_per_meter,
            seed: self.seed,
            threads: self.threads,
            include_direct: self.include_direct,
            ambisonic: self.ambisonic,
            listener_distance: self.listener_distance,
            source_offset: self.source_offset,
            min_interval_seconds: self.min_interval_seconds,
            fade_ms: self.fade_ms,
        }
    }
}

/// What the room measured (ISO 3382 style, from the energy-time curve).
#[derive(Debug, Clone, Copy, PartialEq, Default)]
pub struct RoomParameters {
    /// Reverberation time per band; 0 when the response ends before it falls far enough.
    pub rt60: [f32; 3],
    pub rt60_broadband: f32,
    /// Early decay time: the first 10 dB of the decay, extrapolated.
    pub early_decay_time: f32,
    /// Clarity: early (first 80 ms) to late energy in dB.
    pub clarity_c80_db: f32,
    /// Definition: the fraction of the energy within 50 ms of the first arrival.
    pub definition_d50: f32,
    pub total_energy: f32,
    pub mean_bounce_interval: f32,
}

impl From<ffi::RoomParametersDesc> for RoomParameters {
    fn from(d: ffi::RoomParametersDesc) -> Self {
        Self {
            rt60: d.rt60,
            rt60_broadband: d.rt60_broadband,
            early_decay_time: d.early_decay_time,
            clarity_c80_db: d.clarity_c80_db,
            definition_d50: d.definition_d50,
            total_energy: d.total_energy,
            mean_bounce_interval: d.mean_bounce_interval,
        }
    }
}

/// The size of a solved response.
#[derive(Debug, Clone, Copy, PartialEq, Default)]
pub struct RoomInfo {
    pub channels: u32,
    pub sample_rate: u32,
    pub frames: u64,
    pub early_arrivals: u64,
    pub rays_traced: u64,
    pub paths_to_listener: u64,
    pub solve_seconds: f64,
    pub direct_distance: f32,
    pub direct_visible: bool,
}

/// One early reflection.
#[derive(Debug, Clone, Copy, PartialEq)]
pub struct Arrival {
    pub seconds: f32,
    /// Energy per band relative to the direct sound at 1 m.
    pub energy: [f32; 3],
    /// Unit vector from the listener toward where the sound comes from.
    pub direction: Vec3,
}

/// A loudspeaker of a layout the response is decoded to.
#[derive(Debug, Clone, Copy, PartialEq)]
pub struct Speaker {
    /// Degrees, positive to the left of forward.
    pub azimuth_degrees: f32,
    pub elevation_degrees: f32,
    pub lfe: bool,
}

/// A room's impulse response between a source and a listener.
pub struct RoomResponse(UniquePtr<ffi::RoomObj>);

unsafe impl Send for RoomResponse {}
unsafe impl Sync for RoomResponse {}

impl RoomResponse {
    /// Solves the room: blocks for the duration of the solve (tens of milliseconds to a second).
    pub fn solve(scene: &Scene, materials: &Materials, source: Vec3, listener: Vec3, settings: &ReverbSettings) -> Result<Self, AcousticsError> {
        Ok(Self(ffi::room_solve(&scene.0, &materials.0, source.to_array(), listener.to_array(), &settings.to_ffi())?))
    }

    pub fn parameters(&self) -> RoomParameters {
        ffi::room_parameters(&self.0).into()
    }

    pub fn info(&self) -> RoomInfo {
        let d = ffi::room_info(&self.0);
        RoomInfo {
            channels: d.channels,
            sample_rate: d.sample_rate,
            frames: d.frames,
            early_arrivals: d.early_arrivals,
            rays_traced: d.rays_traced,
            paths_to_listener: d.paths_to_listener,
            solve_seconds: d.solve_seconds,
            direct_distance: d.direct_distance,
            direct_visible: d.direct_visible,
        }
    }

    /// The response, interleaved (`info().channels` per frame: 1, or 4 for first-order ambisonics in the order W, Y, Z, X).
    pub fn impulse(&self) -> Vec<f32> {
        ffi::room_impulse(&self.0)
    }

    /// The response decoded to loudspeakers, interleaved with one channel per speaker. Needs an ambisonic response.
    pub fn impulse_decoded(&self, speakers: &[Speaker]) -> Result<Vec<f32>, AcousticsError> {
        let azimuths: Vec<f32> = speakers.iter().map(|s| s.azimuth_degrees).collect();
        let elevations: Vec<f32> = speakers.iter().map(|s| s.elevation_degrees).collect();
        let lfe: Vec<u8> = speakers.iter().map(|s| u8::from(s.lfe)).collect();
        Ok(ffi::room_impulse_decoded(&self.0, &azimuths, &elevations, &lfe)?)
    }

    /// The early reflections as traced, each with its delay, colour and direction.
    pub fn early(&self) -> Vec<Arrival> {
        ffi::room_early(&self.0).into_iter().map(|a| Arrival { seconds: a.seconds, energy: a.energy, direction: Vec3::from(a.direction) }).collect()
    }

    /// The energy-time curve of a band (0..2): energy per millisecond relative to the direct sound at 1 m.
    pub fn energy_time(&self, band: u32) -> Result<Vec<f32>, AcousticsError> {
        Ok(ffi::room_energy_time(&self.0, band)?)
    }
}

impl Audio {
    /// Makes the audio system trace `scene` for occlusion, directionality, propagation delay and bounces. Evaluated by [`Audio::update`], which
    /// must be called once a frame.
    pub fn enable_acoustics(&self, scene: &Scene, materials: &Materials) {
        ffi::acoustics_enable(self.system(), &scene.0, &materials.0);
    }

    /// Back to plain distance attenuation.
    pub fn disable_acoustics(&self) {
        ffi::acoustics_disable(self.system());
    }
}

/// A physical reverb on a bus of an [`Audio`] system: a convolution reverb whose response is the room the listener stands in, solved in the
/// background and refreshed as the listener moves. Send sounds to the bus to hear it; call [`update`](Self::update) every frame.
pub struct PhysicalReverb(UniquePtr<ffi::ReverbObj>);

unsafe impl Send for PhysicalReverb {}

impl PhysicalReverb {
    pub fn attach(audio: &Audio, bus: Bus, scene: &Scene, materials: &Materials, settings: &ReverbSettings) -> Result<Self, AcousticsError> {
        Ok(Self(ffi::reverb_attach(audio.system(), bus.id(), &scene.0, &materials.0, &settings.to_ffi())?))
    }

    /// Call every frame from one thread with the listener's position: starts a solve when it has moved far enough and installs finished ones.
    pub fn update(&self, listener: Vec3) {
        ffi::reverb_update(&self.0, listener.to_array());
    }

    /// Replaces the geometry (the level changed); the room is solved again at the next update.
    pub fn set_scene(&self, scene: &Scene) {
        ffi::reverb_set_scene(&self.0, &scene.0);
    }

    /// Ties the reverb to one sound source: the room is solved from `source` instead of from a point near the listener, and again whenever the source
    /// or the listener has moved far enough. One reverb per important source, each on its own bus that the source sends to, gives every one of them the
    /// reflections of its own position (a footstep in the next room rings differently from one at your feet); the cost is one convolution per source.
    /// `None` goes back to the shared, listener-centred response.
    pub fn set_source(&self, source: Option<Vec3>) {
        ffi::reverb_set_source(&self.0, source.unwrap_or(Vec3::ZERO).to_array(), source.is_some());
    }

    /// Blocks until the running solve (if any) has been installed.
    pub fn wait(&self) {
        ffi::reverb_wait(&self.0);
    }

    /// The measurements of the response currently playing.
    pub fn parameters(&self) -> RoomParameters {
        ffi::reverb_parameters(&self.0).into()
    }

    pub fn solves(&self) -> u64 {
        ffi::reverb_solves(&self.0)
    }

    pub fn is_solving(&self) -> bool {
        ffi::reverb_solving(&self.0)
    }
}

/// Spectral and musical analysis of mono sample buffers.
pub mod analysis {
    use super::{ffi, AcousticsError, UniquePtr};

    /// Window shapes (see [`window`]).
    #[derive(Debug, Clone, Copy, PartialEq, Eq)]
    #[repr(u32)]
    pub enum WindowType {
        Rectangular = 0,
        Hann = 1,
        Hamming = 2,
        Blackman = 3,
        BlackmanHarris = 4,
        Nuttall = 5,
        FlatTop = 6,
        Kaiser = 7,
        Gaussian = 8,
        Tukey = 9,
        Sine = 10,
    }

    /// A window of `size` points; `periodic` ones suit spectral analysis. `parameter`: Kaiser's beta, the Gaussian's sigma or Tukey's taper (0: default).
    pub fn window(kind: WindowType, size: u32, periodic: bool, parameter: f32) -> Result<Vec<f32>, AcousticsError> {
        Ok(ffi::analysis_window(kind as u32, size, periodic, parameter)?)
    }

    /// Real FFT of any length >= 2: `(re, im)` with `len / 2 + 1` bins each, unscaled.
    pub fn fft(input: &[f32]) -> Result<(Vec<f32>, Vec<f32>), AcousticsError> {
        let (mut re, mut im) = (Vec::new(), Vec::new());
        ffi::analysis_fft(input, &mut re, &mut im)?;
        Ok((re, im))
    }

    /// The inverse of [`fft`] for `n` samples (scaled: the round trip is exact).
    pub fn ifft(re: &[f32], im: &[f32], n: u32) -> Result<Vec<f32>, AcousticsError> {
        Ok(ffi::analysis_ifft(re, im, n)?)
    }

    #[derive(Debug, Clone, Copy, PartialEq)]
    pub struct StftOptions {
        pub window_size: u32,
        pub hop: u32,
        /// 0 uses the window size; larger zero-pads each frame.
        pub fft_size: u32,
        pub window: WindowType,
        /// Frame `i` is centred on sample `i * hop`.
        pub center: bool,
    }

    impl Default for StftOptions {
        fn default() -> Self {
            Self { window_size: 2048, hop: 512, fft_size: 0, window: WindowType::Hann, center: true }
        }
    }

    /// Frames of magnitudes (a full-scale sine reads about 1 at its bin), frame-major.
    #[derive(Debug, Clone, PartialEq)]
    pub struct Spectrogram {
        pub frames: u32,
        pub bins: u32,
        pub data: Vec<f32>,
    }

    impl Spectrogram {
        pub fn frame(&self, index: u32) -> &[f32] {
            &self.data[index as usize * self.bins as usize..(index as usize + 1) * self.bins as usize]
        }
    }

    pub fn spectrogram(samples: &[f32], sample_rate: u32, options: &StftOptions) -> Result<Spectrogram, AcousticsError> {
        let desc = ffi::StftDesc { window_size: options.window_size, hop: options.hop, fft_size: options.fft_size, window_type: options.window as u32, center: options.center };
        let mut data = Vec::new();
        let [frames, bins] = ffi::analysis_spectrogram(samples, sample_rate, &desc, &mut data)?;
        Ok(Spectrogram { frames, bins, data })
    }

    #[derive(Debug, Clone, Copy, PartialEq, Default)]
    pub struct SpectralFeatures {
        /// The spectrum's centre of mass: brightness.
        pub centroid_hz: f32,
        pub spread_hz: f32,
        /// Below which 85% of the energy lies.
        pub rolloff_hz: f32,
        /// Geometric over arithmetic mean: 1 for noise, near 0 for a pure tone.
        pub flatness: f32,
        /// Positive change from the previous frame.
        pub flux: f32,
        pub crest: f32,
        pub slope: f32,
        pub energy: f32,
    }

    impl From<ffi::SpectralFeaturesDesc> for SpectralFeatures {
        fn from(d: ffi::SpectralFeaturesDesc) -> Self {
            Self { centroid_hz: d.centroid_hz, spread_hz: d.spread_hz, rolloff_hz: d.rolloff_hz, flatness: d.flatness, flux: d.flux, crest: d.crest, slope: d.slope, energy: d.energy }
        }
    }

    /// Features of one magnitude spectrum of an FFT of `fft_size` (`previous` is the frame before, for the flux; may be empty).
    pub fn spectral_features(magnitudes: &[f32], fft_size: u32, sample_rate: u32, previous: &[f32]) -> Result<SpectralFeatures, AcousticsError> {
        Ok(ffi::analysis_features(magnitudes, fft_size, sample_rate, previous)?.into())
    }

    #[derive(Debug, Clone, Copy, PartialEq)]
    pub struct Pitch {
        /// 0 when there is no clear pitch.
        pub frequency_hz: f32,
        pub confidence: f32,
    }

    /// YIN fundamental frequency of one frame (a few periods of the lowest pitch wanted; 2048 samples at 44.1 kHz covers 50 Hz).
    pub fn estimate_pitch(frame: &[f32], sample_rate: u32, min_hz: f32, max_hz: f32) -> Result<Pitch, AcousticsError> {
        let p = ffi::analysis_pitch(frame, sample_rate, min_hz, max_hz, 0.0)?;
        Ok(Pitch { frequency_hz: p.frequency_hz, confidence: p.confidence })
    }

    /// Times (seconds) of note and drum onsets.
    pub fn detect_onsets(samples: &[f32], sample_rate: u32) -> Result<Vec<f64>, AcousticsError> {
        Ok(ffi::analysis_onsets(samples, sample_rate)?)
    }

    #[derive(Debug, Clone, Copy, PartialEq)]
    pub struct Tempo {
        pub bpm: f64,
        pub confidence: f32,
    }

    pub fn estimate_tempo(samples: &[f32], sample_rate: u32, min_bpm: f64, max_bpm: f64) -> Result<Tempo, AcousticsError> {
        let t = ffi::analysis_tempo(samples, sample_rate, min_bpm, max_bpm)?;
        Ok(Tempo { bpm: t.bpm, confidence: t.confidence })
    }

    /// Beat times in seconds for a tempo (0 estimates it first).
    pub fn track_beats(samples: &[f32], sample_rate: u32, bpm: f64) -> Result<Vec<f64>, AcousticsError> {
        Ok(ffi::analysis_beats(samples, sample_rate, bpm)?)
    }

    #[derive(Debug, Clone, Copy, PartialEq)]
    pub struct Delay {
        /// How much later `b` is than `a` (negative: earlier).
        pub seconds: f64,
        /// 0..1: 1 is a clean delayed copy.
        pub peak: f32,
    }

    /// GCC-PHAT time-delay estimation between two recordings of the same sound (microphone arrays, echo and latency measurement).
    pub fn estimate_delay(a: &[f32], b: &[f32], sample_rate: u32, max_delay_seconds: f64) -> Result<Delay, AcousticsError> {
        let d = ffi::analysis_delay(a, b, sample_rate, max_delay_seconds)?;
        Ok(Delay { seconds: d.seconds, peak: d.peak })
    }

    /// Autocorrelation at lags `0..=max_lag` (0: all), normalised so lag 0 is 1 when `normalize`.
    pub fn autocorrelation(samples: &[f32], max_lag: u64, normalize: bool) -> Vec<f32> {
        ffi::analysis_autocorrelation(samples, max_lag, normalize)
    }

    /// A live visualizer: push audio as it arrives, read smoothed log-spaced bars with peak hold.
    pub struct Spectrum(UniquePtr<ffi::SpectrumObj>);

    unsafe impl Send for Spectrum {}

    impl Spectrum {
        pub fn new(fft_size: u32, hop: u32, sample_rate: u32, window: WindowType) -> Result<Self, AcousticsError> {
            Ok(Self(ffi::spectrum_new(fft_size, hop, sample_rate, window as u32)?))
        }

        /// Adds mono samples (any block size); returns how many new spectra were computed.
        pub fn push(&mut self, samples: &[f32]) -> u32 {
            ffi::spectrum_push(&self.0, samples)
        }

        /// `count` bars between `low_hz` and `high_hz`, each 0..1 on a decibel scale from `floor_db` to 0: `(levels, held_peaks)`.
        pub fn bars(&mut self, count: u32, low_hz: f32, high_hz: f32, floor_db: f32) -> Result<(Vec<f32>, Vec<f32>), AcousticsError> {
            let (mut levels, mut peaks) = (Vec::new(), Vec::new());
            ffi::spectrum_bars(&self.0, count, low_hz, high_hz, floor_db, &mut levels, &mut peaks)?;
            Ok((levels, peaks))
        }

        /// The latest magnitude spectrum (`fft_size / 2 + 1` bins).
        pub fn magnitudes(&self) -> Vec<f32> {
            ffi::spectrum_magnitudes(&self.0)
        }

        pub fn features(&self) -> SpectralFeatures {
            ffi::spectrum_features(&self.0).into()
        }
    }
}
