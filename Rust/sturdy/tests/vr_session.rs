//! `sturdy::vr_session` on an engine with VR off (no headset, no window, no GPU): what can be declared and checked without a running OpenXR session, and that
//! everything that needs one says so. The session-running paths are tested against a fake OpenXR runtime in the C++ `XRVrRuntimeTest`.

use glam::{Quat, Vec3};
use sturdy::vr_session::*;
use sturdy::engine_control::{VrFeature, VrSettings};
use sturdy::with_detached_engine;

#[test]
fn actions_are_declared_and_checked() {
    with_detached_engine(|engine| {
        let mut vr = engine.vr_session();
        let sets = [ActionSet::new("play", "Play")];
        let actions = [Action::new(0, ActionType::Boolean, "jump", "Jump").subaction("/user/hand/left").subaction("/user/hand/right"), Action::new(0, ActionType::Float, "trigger", "Trigger")];
        let profiles = [Profile::new("/interaction_profiles/khr/simple_controller").bind(0, "/user/hand/right/input/select/click")];
        vr.set_actions(&sets, &actions, &profiles).unwrap();

        assert!(vr.set_actions(&sets, &[Action::new(5, ActionType::Boolean, "x", "X")], &[]).is_err(), "an action naming a set that does not exist");
        assert!(vr.set_actions(&sets, &actions, &[Profile::new("/interaction_profiles/khr/simple_controller").bind(9, "/user/hand/right/input/select/click")]).is_err(), "a binding naming a missing action");
        assert!(vr.set_actions(&[ActionSet::new("", "")], &[], &[]).is_err(), "an action set needs a name");

        assert!(!vr.action_ready(0), "declared, but there is no session yet");
        assert!(vr.boolean(0, None).is_err(), "so it cannot be read");
        assert!(vr.boolean(7, None).unwrap_err().0.contains("no such action"), "and one beyond the declaration says so");
        assert!(vr.vibrate(0, None, 1000, 100.0, 2.0).is_err(), "an amplitude above 1");
        assert!(vr.sync_actions(&[]).is_err());
        assert_eq!(vr.action_report(), (vec![], vec![]));

        vr.set_actions(&[], &[], &[]).unwrap();
        assert!(vr.boolean(0, None).is_err(), "declaring nothing clears the actions");
    });
}

#[test]
fn everything_about_a_session_says_there_is_none() {
    with_detached_engine(|engine| {
        let mut vr = engine.vr_session();
        assert!(vr.system_info().is_err() && vr.view_config_views().is_err() && vr.blend_modes().is_err());
        assert_eq!(vr.session_generation(), 0);
        assert!(!vr.last_update().started);
        assert!(vr.request_exit().is_err());

        assert!(vr.create_reference_space(ReferenceSpaceKind::Local, Pose::default()).unwrap_err().0.contains("no VR session"));
        assert!(vr.create_reference_space(ReferenceSpaceKind::Local, Pose::new(Vec3::ZERO, Quat::from_xyzw(0.0, 0.0, 0.0, 0.0))).is_err(), "an offset with no rotation");
        assert!(vr.locate(SpaceId(3), SpaceId::REFERENCE, 0, false).is_err());
        assert!(vr.destroy_space(SpaceId(3)).is_err());
        assert!(vr.swapchain_formats().is_err());
        assert!(vr.create_swapchain(&SwapchainDesc::new(50, 64, 64)).is_err());
        assert!(vr.create_swapchain(&SwapchainDesc::new(50, 0, 64)).is_err(), "a zero width");
        assert!(vr.swapchain_acquire(SwapchainId(1)).is_err());

        let quad = Layer::quad(SpaceId::REFERENCE, SwapchainId(1), Pose::new(Vec3::new(0.0, 0.0, -2.0), Quat::IDENTITY), 1.0, 1.0);
        assert!(vr.end_frame_with_layers(0.0, 100.0, false, &[quad]).is_err(), "a zero near plane");
        assert!(vr.end_frame_with_layers(0.1, 100.0, false, &[quad]).is_err(), "no frame was begun");
        assert!(vr.visibility_mask(0, VisibilityMaskKind::HiddenTriangles).is_err());
        assert!(vr.render_model_ids().is_err());
        assert!(vr.destroy_render_model(RenderModelHandle(3)).is_err());
    });
}

#[test]
fn vr_features_are_part_of_the_settings() {
    with_detached_engine(|engine| {
        let mut settings = engine.vr_settings();
        assert!(settings.features.is_empty());
        settings = VrSettings { features: vec![VrFeature::DebugUtils, VrFeature::FrameSynthesis], ..settings };
        engine.vr_set_settings(&settings).unwrap();
        assert_eq!(engine.vr_settings().features, vec![VrFeature::DebugUtils, VrFeature::FrameSynthesis], "the features read back");
        engine.vr_set_settings(&VrSettings { features: vec![], ..settings }).unwrap();
        assert!(engine.vr_settings().features.is_empty(), "and can be cleared");
    });
}
