//! `sturdy::acoustics` against the statically bundled engine, headless: voxel grids and meshes, the BVH, a solved room against Eyring's
//! formula, the physical reverb on an audio bus, and the analysis tools.

use glam::{Mat4, Vec3};
use std::f32::consts::PI;
use sturdy::acoustics::analysis::{self, StftOptions, WindowType};
use sturdy::acoustics::{Material, Materials, PhysicalReverb, ReverbSettings, RoomResponse, Scene, Speaker, VoxelGrid, NO_MATERIAL};
use sturdy::audio::{Audio, OutputLayout};

fn sine(hz: f32, amplitude: f32, rate: u32, frames: usize) -> Vec<f32> {
    (0..frames).map(|i| amplitude * (2.0 * PI * hz * i as f32 / rate as f32).sin()).collect()
}

/// A hand-rolled generator so the test needs no `rand`.
struct Lcg(u64);
impl Lcg {
    fn next(&mut self) -> f32 {
        self.0 = self.0.wrapping_mul(6364136223846793005).wrapping_add(1442695040888963407);
        ((self.0 >> 40) as f32 / (1u64 << 24) as f32) * 2.0 - 1.0
    }
}

/// An 8 x 6 x 3 m room of 0.25 m voxels whose walls absorb 20% in every band.
fn room() -> (Materials, VoxelGrid, u32) {
    let mut materials = Materials::new();
    let wall = materials.add(&Material { name: "wall".into(), absorption: [0.2; 3], transmission: [0.0; 3], scattering: 0.5 }).unwrap();
    let mut grid = VoxelGrid::new(0.25, Vec3::ZERO).unwrap();
    grid.fill_box([-1, -1, -1], [32, 24, 12], wall).unwrap();
    grid.fill_box([0, 0, 0], [31, 23, 11], NO_MATERIAL).unwrap();
    (materials, grid, wall)
}

#[test]
fn materials_and_voxels() {
    let mut materials = Materials::with_defaults();
    assert_eq!(materials.find("carpet"), Some(5));
    assert_eq!(materials.find("unobtainium"), None);
    let id = materials.add(&Material { name: "plaster".into(), absorption: [0.1; 3], transmission: [0.1; 3], scattering: 0.3 }).unwrap();
    assert_eq!(materials.find("plaster"), Some(id));
    assert!(materials.add(&Material { name: String::new(), absorption: [0.0; 3], transmission: [0.0; 3], scattering: 0.0 }).is_err(), "a nameless material is refused");

    let mut grid = VoxelGrid::new(0.5, Vec3::new(1.0, 0.0, 0.0)).unwrap();
    assert!(VoxelGrid::new(-1.0, Vec3::ZERO).is_err());
    grid.set(3, -4, 5, 7);
    assert_eq!((grid.get(3, -4, 5), grid.get(0, 0, 0)), (7, NO_MATERIAL));
    assert_eq!(grid.len(), 1);
    assert!(grid.fill_box([0, 0, 0], [100_000, 100_000, 100_000], 1).is_err(), "an absurd box is refused");

    // A quad on a voxel-centre plane voxelizes into one layer.
    let mut floor = VoxelGrid::new(0.25, Vec3::ZERO).unwrap();
    let quad = [Vec3::new(0.0, 0.125, 0.0), Vec3::new(2.0, 0.125, 0.0), Vec3::new(2.0, 0.125, 2.0), Vec3::new(0.0, 0.125, 2.0)];
    let added = floor.voxelize_mesh(&quad, &[0, 1, 2, 0, 2, 3], 0, Mat4::IDENTITY, false).unwrap();
    assert!((64..=81).contains(&added), "a 2 x 2 m quad is about 64 voxels, got {added}");
    assert!(floor.voxelize_mesh(&quad, &[0, 1], 0, Mat4::IDENTITY, false).is_err(), "indices must be whole triangles");
    let (low, high) = floor.bounds().expect("bounds");
    assert!((high.y - low.y - 0.25).abs() < 1e-4);

    // Saved and loaded.
    let bytes = grid.to_bytes();
    let loaded = VoxelGrid::from_bytes(&bytes).unwrap();
    assert_eq!((loaded.len(), loaded.get(3, -4, 5), loaded.voxel_size()), (1, 7, 0.5));
    assert!(VoxelGrid::from_bytes(&bytes[..bytes.len() / 2]).is_err(), "a damaged grid is refused");
}

#[test]
fn the_scene_answers_rays() {
    let (_, grid, wall) = room();
    let scene = Scene::build(&grid);
    assert!(scene.box_count() > 0 && scene.box_count() < 20, "the shell merges into a handful of boxes ({})", scene.box_count());
    assert_eq!(scene.voxel_count(), grid.len());
    let hit = scene.raycast(Vec3::new(2.0, 1.5, 1.5), Vec3::X, 100.0).unwrap().expect("a hit");
    assert!((hit.distance - 6.0).abs() < 1e-3 && hit.normal == -Vec3::X && hit.material == wall);
    assert!(scene.raycast(Vec3::new(2.0, 1.5, 1.5), Vec3::X, 3.0).unwrap().is_none(), "nothing within 3 m");
    assert!(scene.raycast(Vec3::ZERO, Vec3::ZERO, 1.0).is_err(), "a zero direction is refused");
}

#[test]
fn a_solved_room_matches_eyring() {
    let (materials, grid, _) = room();
    let scene = Scene::build(&grid);
    let settings = ReverbSettings { rays: 20_000, max_seconds: 2.5, air_absorption_db_per_meter: [0.0; 3], ..Default::default() };
    let response = RoomResponse::solve(&scene, &materials, Vec3::new(2.0, 1.5, 1.5), Vec3::new(5.5, 3.5, 1.5), &settings).unwrap();
    let (volume, surface) = (8.0 * 6.0 * 3.0, 2.0 * (8.0 * 6.0 + 8.0 * 3.0 + 6.0 * 3.0));
    let eyring = 0.161 * volume / (-surface * (0.8f64).ln());
    let parameters = response.parameters();
    assert!(
        (f64::from(parameters.rt60_broadband) - eyring).abs() < 0.15 * eyring,
        "RT60 {} against Eyring {eyring}",
        parameters.rt60_broadband
    );
    let info = response.info();
    assert_eq!((info.channels, info.sample_rate), (4, 48_000));
    assert!(info.frames > 4800 && info.early_arrivals > 0);
    assert_eq!(response.impulse().len() as u64, info.frames * 4);
    let early = response.early();
    assert!((early[0].direction.length() - 1.0).abs() < 1e-3, "arrivals carry unit directions");
    assert!(response.energy_time(1).unwrap().len() > 1000 && response.energy_time(3).is_err());

    // Decoded to stereo: left and right differ in how they hear the room's early reflections, but both carry energy.
    let stereo = response.impulse_decoded(&[Speaker { azimuth_degrees: 30.0, elevation_degrees: 0.0, lfe: false }, Speaker { azimuth_degrees: -30.0, elevation_degrees: 0.0, lfe: false }]).unwrap();
    assert_eq!(stereo.len() as u64, info.frames * 2);
    assert!(stereo.iter().any(|v| v.abs() > 1e-6));
    let mono_settings = ReverbSettings { ambisonic: false, rays: 2000, ..settings };
    let mono = RoomResponse::solve(&scene, &materials, Vec3::new(2.0, 1.5, 1.5), Vec3::new(5.5, 3.5, 1.5), &mono_settings).unwrap();
    assert!(mono.impulse_decoded(&[Speaker { azimuth_degrees: 0.0, elevation_degrees: 0.0, lfe: false }]).is_err(), "a mono response cannot be decoded");
}

#[test]
fn the_physical_reverb_follows_the_listener() {
    let (materials, grid, _) = room();
    let scene = Scene::build(&grid);
    let audio = Audio::headless(OutputLayout::Stereo, 48_000, 256).expect("engine");
    let bus = audio.create_bus("room", None, 1.0).expect("a bus");
    let settings = ReverbSettings { rays: 4000, max_seconds: 1.5, min_interval_seconds: 0.0, listener_distance: 1.0, ..Default::default() };
    let reverb = PhysicalReverb::attach(&audio, bus, &scene, &materials, &settings).expect("reverb");
    reverb.update(Vec3::new(3.0, 2.0, 1.5));
    reverb.wait();
    assert_eq!(reverb.solves(), 1);
    reverb.update(Vec3::new(3.2, 2.0, 1.5));
    reverb.wait();
    assert_eq!(reverb.solves(), 1, "a small move does not solve again");
    reverb.update(Vec3::new(6.5, 4.0, 1.5));
    reverb.wait();
    assert_eq!(reverb.solves(), 2);
    assert!(reverb.parameters().rt60_broadband > 0.2);
    assert!(!reverb.is_solving());
}

#[test]
fn analysis_tools() {
    // An FFT of 1000 samples (not a power of two).
    let tone = sine(960.0, 0.5, 48_000, 1000);
    let (re, im) = analysis::fft(&tone).unwrap();
    assert_eq!(re.len(), 501);
    let peak = (0..501).max_by(|&a, &b| re[a].hypot(im[a]).total_cmp(&re[b].hypot(im[b]))).unwrap();
    assert_eq!(peak, 20);
    let back = analysis::ifft(&re, &im, 1000).unwrap();
    assert!((back[137] - tone[137]).abs() < 1e-4);
    assert!(analysis::fft(&[1.0]).is_err());

    let hann = analysis::window(WindowType::Hann, 1024, true, 0.0).unwrap();
    assert!((hann[512] - 1.0).abs() < 1e-4 && hann[0] == 0.0);

    let three_khz = sine(3000.0, 0.5, 48_000, 48_000);
    let spectrogram = analysis::spectrogram(&three_khz, 48_000, &StftOptions::default()).unwrap();
    assert_eq!(spectrogram.bins, 1025);
    let features = analysis::spectral_features(spectrogram.frame(spectrogram.frames / 2), 2048, 48_000, &[]).unwrap();
    assert!((features.centroid_hz - 3000.0).abs() < 200.0 && features.flatness < 0.1);

    let pitch = analysis::estimate_pitch(&sine(220.0, 0.5, 44_100, 4096), 44_100, 50.0, 1500.0).unwrap();
    assert!((pitch.frequency_hz - 220.0).abs() < 0.6 && pitch.confidence > 0.9);

    // Drums at 128 bpm.
    let rate = 22_050u32;
    let period = 60.0 / 128.0;
    let mut drums = vec![0.0f32; (rate as f64 * 12.0) as usize];
    let mut rng = Lcg(4);
    let mut hits = 0;
    let mut t = 0.4;
    while t < 11.5 {
        let start = (t * rate as f64) as usize;
        for i in 0..1500 {
            if start + i < drums.len() {
                drums[start + i] += rng.next() * 0.8 * (-(i as f32) / 200.0).exp();
            }
        }
        hits += 1;
        t += period;
    }
    let onsets = analysis::detect_onsets(&drums, rate).unwrap();
    assert!(onsets.len() + 1 >= hits && onsets.len() <= hits + 1, "{} onsets for {hits} hits", onsets.len());
    let tempo = analysis::estimate_tempo(&drums, rate, 60.0, 200.0).unwrap();
    assert!((tempo.bpm - 128.0).abs() < 2.0, "tempo {}", tempo.bpm);
    assert!(analysis::track_beats(&drums, rate, 0.0).unwrap().len() + 2 >= hits);

    // A delay hidden in noise.
    let mut rng = Lcg(8);
    let reference: Vec<f32> = (0..48_000).map(|_| rng.next() * 0.5).collect();
    let mut delayed = vec![0.0f32; 48_000];
    for i in 777..48_000 {
        delayed[i] = 0.7 * reference[i - 777];
    }
    let delay = analysis::estimate_delay(&reference, &delayed, 48_000, 0.0).unwrap();
    assert!((delay.seconds - 777.0 / 48_000.0).abs() < 2e-5);

    // The live spectrum.
    let mut spectrum = analysis::Spectrum::new(2048, 512, 48_000, WindowType::Hann).unwrap();
    assert!(spectrum.push(&sine(1000.0, 0.8, 48_000, 24_000)) > 30);
    let (levels, peaks) = spectrum.bars(32, 40.0, 16_000.0, -80.0).unwrap();
    let loudest = (0..32).max_by(|&a, &b| levels[a].total_cmp(&levels[b])).unwrap() as f32;
    let expected = 32.0 * (1000.0f32 / 40.0).ln() / (16_000.0f32 / 40.0).ln();
    assert!((loudest - expected).abs() < 1.6 && levels[loudest as usize] > 0.8 && peaks[loudest as usize] >= levels[loudest as usize]);
    assert_eq!(spectrum.magnitudes().len(), 1025);
    assert!(spectrum.features().centroid_hz > 800.0);
}
