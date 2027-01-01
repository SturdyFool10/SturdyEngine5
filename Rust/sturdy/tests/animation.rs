//! `sturdy::animation` against the statically bundled engine: CPU only, no engine handle, window or GPU.

use glam::{Mat4, Quat, Vec3};
use sturdy::animation::{apply_additive, blend_poses, normalize_joint_name, skin_vertices, Bvh, Clip, Graph, Interpolation, JointTransform, MorphSet, Pose, Property, Skeleton, TwoBoneIk};

fn at(x: f32, y: f32, z: f32) -> JointTransform {
    JointTransform { translation: Vec3::new(x, y, z), ..Default::default() }
}

/// A three-joint limb pointing up: root at the origin, two bones one unit long.
fn limb() -> (Skeleton, Pose) {
    let rest = Pose::new(vec![at(0.0, 0.0, 0.0), at(0.0, 1.0, 0.0), at(0.0, 1.0, 0.0)]);
    (Skeleton::new(&[("Root", None), ("Upper", Some(0)), ("Lower", Some(1))], &rest, None).expect("skeleton"), rest)
}

fn slide() -> Clip {
    let mut clip = Clip::new("Slide", 3).expect("clip");
    clip.set_track(0, Some("Root"), Property::Translation, Interpolation::Linear, &[0.0, 1.0], &[0.0, 0.0, 0.0, 0.0, 0.0, 2.0]).expect("track");
    clip.add_event(0.25, "step").expect("event");
    clip.recompute_duration();
    clip
}

#[test]
fn a_skeleton_knows_its_joints_and_places_them_in_model_space() {
    let (skeleton, rest) = limb();
    assert_eq!(skeleton.joint_count(), 3);
    assert_eq!(skeleton.find_joint("Lower"), Some(2));
    assert_eq!(skeleton.find_joint("Nope"), None);
    assert_eq!(skeleton.joint_parent(0).unwrap(), None);
    assert_eq!(skeleton.joint_parent(2).unwrap(), Some(1));
    assert_eq!(skeleton.joint_name(1).unwrap(), "Upper");
    assert!(skeleton.joint_name(9).is_err());
    assert_eq!(skeleton.rest_pose(), rest);

    let model = skeleton.local_to_model(&rest).unwrap();
    assert!((model[2].w_axis.y - 2.0).abs() < 1e-4, "the tip sits two units up");

    let backwards = Skeleton::new(&[("A", Some(1)), ("B", Some(0))], &Pose::new(vec![at(0.0, 0.0, 0.0); 2]), None);
    assert!(backwards.is_err(), "a child listed before its parent is refused");
    let mut bad = rest.clone();
    bad.joints[0].translation.x = f32::NAN;
    assert!(skeleton.local_to_model(&bad).is_err(), "a NaN pose is refused");
}

#[test]
fn a_clip_is_sampled_and_its_tracks_are_checked() {
    let (skeleton, _) = limb();
    let mut clip = slide();
    assert!((clip.duration() - 1.0).abs() < 1e-5 && clip.joint_count() == 3 && clip.event_count() == 1);
    let halfway = clip.sample(&skeleton, 0.5, false).unwrap();
    assert!((halfway.joints[0].translation.z - 1.0).abs() < 1e-4);
    assert!((halfway.joints[2].translation.y - 1.0).abs() < 1e-4, "joints without tracks keep their rest value");
    assert!((clip.wrap_time(1.25, true) - 0.25).abs() < 1e-4 && (clip.wrap_time(1.25, false) - 1.0).abs() < 1e-4);

    assert!(clip.set_track(0, None, Property::Translation, Interpolation::Linear, &[0.0, 1.0], &[0.0; 5]).is_err(), "a wrong value count");
    assert!(clip.set_track(0, None, Property::Translation, Interpolation::Linear, &[1.0, 0.0], &[0.0; 6]).is_err(), "unordered keys");
    assert!(clip.set_track(9, None, Property::Translation, Interpolation::Linear, &[0.0, 1.0], &[0.0; 6]).is_err(), "a missing joint");

    let wrong = Clip::new("Wrong", 5).unwrap();
    assert!(wrong.sample(&skeleton, 0.0, false).is_err(), "a clip for a different joint count");

    let rebound = clip.remap_by_name(&skeleton).unwrap();
    assert!((rebound.sample(&skeleton, 0.5, false).unwrap().joints[0].translation.z - 1.0).abs() < 1e-4);
}

#[test]
fn poses_blend_and_inverse_kinematics_reaches() {
    let (skeleton, rest) = limb();
    let mut far = rest.clone();
    far.joints[0].translation.z = 4.0;
    let quarter = blend_poses(&rest, &far, 0.25).unwrap();
    assert!((quarter.joints[0].translation.z - 1.0).abs() < 1e-4);
    assert!(blend_poses(&rest, &Pose::new(vec![JointTransform::default()]), 0.5).is_err(), "poses of different sizes");
    let added = apply_additive(&rest, &far, &rest, 1.0).unwrap();
    assert!((added.joints[0].translation.z - 4.0).abs() < 1e-3);

    let mut pose = rest.clone();
    let ik = TwoBoneIk { root: 0, mid: 1, tip: 2, target: Vec3::new(1.0, 1.0, 0.0), pole: Some(Vec3::Z), weight: 1.0 };
    assert!(skeleton.solve_two_bone(&mut pose, &ik).unwrap(), "in reach");
    let tip = skeleton.local_to_model(&pose).unwrap()[2].w_axis.truncate();
    assert!(tip.distance(Vec3::new(1.0, 1.0, 0.0)) < 0.02, "the tip lands on the target: {tip}");
    assert!(skeleton.solve_two_bone(&mut pose, &TwoBoneIk { root: 0, mid: 2, tip: 1, ..ik }).is_err(), "joints that are not parent and child");

    let mut chain = rest.clone();
    skeleton.solve_chain(&mut chain, &[0, 1, 2], Vec3::new(1.0, 1.0, 0.0), 1.0, 16, 1e-3).unwrap();
    skeleton.solve_look_at(&mut chain, 1, Vec3::Z, Vec3::new(1.0, 1.0, 0.0), 1.0, 180.0).unwrap();
}

#[test]
fn skinning_morphing_and_names() {
    let shift = Mat4::from_translation(Vec3::X);
    let skinned = skin_vertices(&[Mat4::IDENTITY, shift], &[0, 1, 0, 0], &[0.5, 0.5, 0.0, 0.0], &[0.0, 0.0, 0.0], &[], &[]).unwrap();
    assert!((skinned.positions[0] - 0.5).abs() < 1e-4 && skinned.normals.is_empty());

    let morph = MorphSet::new(2, &["Smile"], &[0.0, 0.0, 0.0, 0.0, 2.0, 0.0], &[], &[]).unwrap();
    assert_eq!((morph.vertex_count(), morph.target_count(), morph.entry_count()), (2, 1, 1));
    let (position, _) = morph.apply(1, &[0.5], Vec3::ZERO, Vec3::Y).unwrap();
    assert!((position.y - 1.0).abs() < 1e-4);
    assert!(morph.apply(5, &[0.5], Vec3::ZERO, Vec3::Y).is_err());

    assert_eq!(normalize_joint_name("mixamorig:LeftArm"), "leftarm");
    let (skeleton, _) = limb();
    assert!(!skeleton.guess_humanoid_map().usable, "a limb is not a humanoid");
}

#[test]
fn a_bvh_file_loads_and_a_graph_plays_a_clip() {
    let bvh = "HIERARCHY\nROOT Hips\n{\n OFFSET 0 0 0\n CHANNELS 6 Xposition Yposition Zposition Zrotation Xrotation Yrotation\n JOINT Spine\n {\n  OFFSET 0 10 0\n  CHANNELS 3 Zrotation Xrotation Yrotation\n  End Site\n  {\n   OFFSET 0 10 0\n  }\n }\n}\nMOTION\nFrames: 2\nFrame Time: 0.033333\n0 0 0 0 0 0 0 0 0\n0 1 0 0 0 0 0 0 0\n";
    let parsed = Bvh::parse(bvh, 0.0, false).unwrap();
    assert_eq!(parsed.skeleton.joint_count(), 2);
    assert!((parsed.frame_time - 0.033333).abs() < 1e-4);
    assert!(Bvh::parse("not a bvh file", 0.0, false).is_err());

    let (skeleton, _) = limb();
    let clip = slide();
    let json = r#"{"nodes": [{"id": "slide", "type": "clip", "clip": "Slide", "loop": true}], "layers": [{"node": "slide"}]}"#;
    let graph = Graph::from_json(json, &[&clip], &skeleton).unwrap();
    assert!(Graph::from_json(r#"{"nodes":[{"id":"x","type":"clip","clip":"Nope"}]}"#, &[&clip], &skeleton).is_err(), "a missing clip");
    let mut instance = graph.instance(&skeleton).unwrap();
    let pose = instance.update(0.5).unwrap();
    assert!((pose.joints[0].translation.z - 1.0).abs() < 0.05, "the instance plays the clip");
    let events = instance.events();
    assert_eq!(events.len(), 1);
    assert_eq!(events[0].name, "step");
    assert!((events[0].clip_time - 0.25).abs() < 1e-4);
    assert_eq!(instance.root_motion().rotation, Quat::IDENTITY);
    instance.set_float("speed", 2.0);
    instance.reset();
    assert!(instance.update(-1.0).is_err(), "a negative step is refused");
}
