//! The gaze service, its providers and foveation through the Rust API. Pure CPU: no engine, window or GPU.

use glam::{Mat4, Vec3};
use sturdy::gaze::foveation::{build_rate_map, merge_finest, plan_views, FoveationConfig, PlanOptions, RateMap, Target};
use sturdy::gaze::{self, Capabilities, EyeState, GazeSample, PushProvider, SourceKind, Space, ViewOptics};

fn optics() -> ViewOptics {
    ViewOptics::from_fov(-0.785398, 0.785398, 0.785398, -0.785398, 640, 640)
}

#[test]
fn a_provider_is_listed_accepts_samples_and_goes_away() {
    let before = gaze::providers().len();
    let caps = Capabilities { per_eye: true, ..Capabilities::default() };
    let provider = PushProvider::new("Rust test tracker", SourceKind::External, 7, caps).expect("the service takes the provider");
    let rows = gaze::providers();
    assert_eq!(rows.len(), before + 1);
    let row = rows.iter().find(|row| row.id == provider.id()).expect("listed");
    assert_eq!(row.name, "Rust test tracker");
    assert_eq!(row.priority, 7);
    assert!(row.capabilities.per_eye);

    assert!(provider.submit(&GazeSample::looking(Space::Head, Vec3::NEG_Z)));
    let mut bad = GazeSample::looking(Space::Head, Vec3::NEG_Z);
    bad.combined.origin = [f32::NAN, 0.0, 0.0];
    assert!(!provider.submit(&bad), "a NaN sample is refused");

    drop(provider);
    assert_eq!(gaze::providers().len(), before);
}

#[test]
fn the_service_config_has_sane_defaults() {
    let config = gaze::service_config();
    assert!(config.stale_after_ns > 0);
    assert!(config.smooth);
    assert!(gaze::now_ns() > 0);
    assert!(!gaze::state().available || gaze::state().sequence > 0);
}

#[test]
fn a_gaze_ray_converts_to_world_and_into_a_view() {
    let sample = GazeSample::looking(Space::Head, Vec3::NEG_Z);
    let lifted = Mat4::from_translation(Vec3::new(0.0, 1.6, 0.0));
    let ray = gaze::to_world(&sample, &lifted).expect("a head-space sample has a world ray");
    assert!((ray.origin[1] - 1.6).abs() < 1e-4);
    assert!((ray.direction[2] + 1.0).abs() < 1e-4);

    let mut screen = sample;
    screen.space = Space::Screen;
    assert!(gaze::to_world(&screen, &lifted).is_none(), "a screen-space sample has no ray");

    let direction = gaze::direction_in_view(&sample, &Mat4::IDENTITY, 0.0);
    assert!((direction[2] + 1.0).abs() < 1e-4);
}

#[test]
fn foveation_is_finest_where_the_gaze_lands() {
    let optics = optics();
    let config = FoveationConfig::default();
    let centred = build_rate_map(&optics, 16, 16, Some([0.0, 0.0, -1.0]), EyeState::Fixation, 0.0, &config);
    assert_eq!((centred.tiles_x, centred.tiles_y), (40, 40));
    assert_eq!(centred.texels.len(), 1600);
    let middle = centred.texel(20, 20).unwrap();
    let corner = centred.texel(0, 0).unwrap();
    assert_eq!(RateMap::log2_width_of(middle), 0, "the fixation point is shaded at full rate");
    assert!(RateMap::log2_width_of(corner) > 0, "the periphery is coarser");
    assert!(centred.relative_cost() < 1.0);
    assert!(centred.texel(40, 0).is_none());

    let off = build_rate_map(&optics, 16, 16, None, EyeState::Lost, 0.0, &config);
    assert_eq!(off.texels.len(), 1600, "no gaze still gives a fixed profile");
    assert!(build_rate_map(&optics, 0, 16, None, EyeState::Lost, 0.0, &config).texels.is_empty(), "a zero tile size gives an empty map");
}

#[test]
fn merging_keeps_the_finest_rate_and_a_plan_covers_every_eye() {
    let optics = optics();
    let config = FoveationConfig::default();
    let left = build_rate_map(&optics, 16, 16, Some([-0.3, 0.0, -1.0]), EyeState::Fixation, 0.0, &config);
    let right = build_rate_map(&optics, 16, 16, Some([0.3, 0.0, -1.0]), EyeState::Fixation, 0.0, &config);
    let merged = merge_finest(&[left.clone(), right.clone()]);
    assert_eq!(merged.texels.len(), left.texels.len());
    assert!(merged.relative_cost() >= left.relative_cost().max(right.relative_cost()) - 1e-6);
    assert!(merge_finest(&[]).texels.is_empty());

    let sample = GazeSample::looking(Space::Tracking, Vec3::NEG_Z);
    let targets = [Target { optics, space_to_view: Mat4::IDENTITY }, Target { optics, space_to_view: Mat4::IDENTITY }];
    let layered = plan_views(&targets, &sample, EyeState::Fixation, 0.0, &config, &PlanOptions::default());
    assert_eq!(layered.maps.len(), 2);
    assert!(!layered.merged);
    assert_eq!(layered.gaze_directions.len(), 2);

    let single = plan_views(&targets, &sample, EyeState::Fixation, 0.0, &config, &PlanOptions { layered_rate_images: false, ..PlanOptions::default() });
    assert!(single.merged);
    assert_eq!(single.maps.len(), 1);
}
