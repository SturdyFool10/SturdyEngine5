// The extension front end against the fake runtime: the registry and its policy (what is on by default, what is opt-in), and a module per extension: time
// conversion, visibility mask, batch space location, local floor, every composition layer type and its per-layer features, hand tracking, performance and
// thermal, futures, debug utils, render models, parametric haptics and dpad bindings. Each also checks the failure shape a title will meet: the extension is
// off, the headset lacks the hardware, the runtime refuses.

#include "FakeOpenXr.hpp"

#include <iostream>
#include <set>

namespace {

    int failures = 0;

    void check(bool ok, const char *what) {
        if (!ok) {
            std::cerr << "FAILED: " << what << '\n';
            ++failures;
        }
    }

    bool contains(const std::vector<std::string> &haystack, const std::string &needle) { return std::ranges::find(haystack, needle) != haystack.end(); }

    /// What to ask the instance for.
    struct Options {
        std::vector<std::string> disabled;
        std::vector<std::string> opt_in;
        std::vector<Feature> features;
        bool defaults = true;
    };

    /// Everything the engine knows how to enable, offered by the fake runtime.
    void fake_offers_everything() {
        g.offered_extensions = {"XR_FAKE_graphics"};
        for (const ExtensionInfo &info : known_extensions()) {
            if (info.category != ExtensionCategory::Graphics) {
                g.offered_extensions.emplace_back(info.name);
            }
        }
    }

    struct Rig {
        FakeBackend backend;
        Instance instance;
        SystemInfo system;
        ViewConfiguration views;
        Session session;
        Space space;

        bool build(const Options &options = {}) {
            InstanceDesc desc;
            desc.application_name = "XRExtensionsTest";
            desc.required_extensions = {"XR_FAKE_graphics"};
            desc.enable_defaults = options.defaults;
            desc.disabled_extensions = options.disabled;
            desc.opt_in_extensions = options.opt_in;
            desc.features = options.features;
            auto created = Instance::create(&f_GetInstanceProcAddr, desc);
            if (!created) {
                std::cerr << "Instance::create: " << created.error().message << '\n';
                return false;
            }
            instance = std::move(*created);
            auto hmd = instance.get_head_mounted_system();
            auto configuration = hmd ? instance.get_view_configuration(hmd->id) : Expected<ViewConfiguration>(fail(ErrorKind::Contract, "no system"));
            if (!hmd || !configuration) {
                return false;
            }
            system = *hmd;
            views = *configuration;
            auto made = Session::create(instance, system, views, backend, nullptr);
            if (!made) {
                return false;
            }
            session = std::move(*made);
            g.push_state(XR_SESSION_STATE_IDLE);
            g.push_state(XR_SESSION_STATE_READY);
            auto update = session.update();
            if (!update || !update->started) {
                return false;
            }
            auto local = session.create_reference_space(ReferenceSpace::Local);
            if (!local) {
                return false;
            }
            space = std::move(*local);
            return true;
        }

        SubImage image_of(const Swapchain &swapchain, u32 array_index = 0) const { return SubImage{&swapchain, array_index, 0, 0, 64, 64}; }
    };

    Swapchain make_swapchain(Rig &rig, u32 array_size = 1) {
        SwapchainDesc desc;
        desc.format = 50;
        desc.width = 64;
        desc.height = 64;
        desc.array_size = array_size;
        auto swapchain = rig.session.create_swapchain(desc);
        return swapchain ? std::move(*swapchain) : Swapchain{};
    }

    /// A frame ready to submit: waited and begun.
    bool begin_frame(Rig &rig, i64 &display_time) {
        auto frame = rig.session.wait_frame();
        if (!frame || !rig.session.begin_frame()) {
            return false;
        }
        display_time = frame->predicted_display_time;
        return true;
    }

} // namespace

int main() {
    // ---- the registry ----
    {
        std::set<std::string> names;
        bool all_known = true;
        for (const ExtensionInfo &info : known_extensions()) {
            names.insert(std::string(info.name));
            all_known = all_known && !info.name.empty() && !info.purpose.empty() && find_extension(info.name) == &info;
        }
        check(all_known && names.size() == known_extensions().size(), "every known extension has a purpose, is findable and appears once");
        check(find_extension("XR_NOT_A_THING") == nullptr, "an unknown extension has no entry");

        const auto defaults = default_extensions();
        check(!defaults.empty() && defaults.front() == "XR_EXT_eye_gaze_interaction", "defaults start with eye gaze");
        for (const char *wanted : {"XR_KHR_composition_layer_depth", "XR_KHR_visibility_mask", "XR_KHR_convert_timespec_time", "XR_KHR_win32_convert_performance_counter_time",
                                   "XR_KHR_locate_spaces", "XR_EXT_hand_tracking", "XR_EXT_hand_tracking_data_source", "XR_EXT_hand_joints_motion_range", "XR_EXT_hand_interaction",
                                   "XR_EXT_palm_pose", "XR_EXT_user_presence", "XR_EXT_performance_settings", "XR_EXT_thermal_query", "XR_EXT_local_floor",
                                   "XR_EXT_hp_mixed_reality_controller", "XR_EXT_samsung_odyssey_controller", "XR_EXT_haptic_parametric", "XR_EXT_dpad_binding",
                                   "XR_EXT_interaction_profile_battery_state_display", "XR_EXT_render_model", "XR_EXT_interaction_render_model", "XR_EXT_future",
                                   "XR_KHR_generic_controller", "XR_KHR_binding_modification", "XR_KHR_maintenance1", "XR_EXT_composition_layer_inverted_alpha",
                                   "XR_KHR_composition_layer_cube", "XR_KHR_composition_layer_cylinder", "XR_KHR_composition_layer_equirect", "XR_KHR_composition_layer_equirect2",
                                   "XR_KHR_composition_layer_color_scale_bias"}) {
            check(contains(defaults, wanted), (std::string("on by default: ") + wanted).c_str());
        }
        check(!contains(defaults, "XR_EXT_debug_utils") && !contains(defaults, "XR_EXT_frame_synthesis"), "debug utils and frame synthesis are opt-in, not default");
        check(!contains(defaults, "XR_KHR_vulkan_enable2") && !contains(defaults, "XR_KHR_D3D12_enable") && !contains(defaults, "XR_KHR_metal_enable"),
              "graphics bindings are never on by default (the backend chooses)");
        check(contains(defaults, "XR_FB_foveation") && contains(defaults, "XR_META_foveation_eye_tracked") && contains(defaults, "XR_FB_foveation_vulkan"),
              "the passive runtime-foveation extensions are on by default, so the foveation mode can change live without rebuilding the instance");
        check(extensions_for(Feature::DebugUtils) == std::vector<std::string>{"XR_EXT_debug_utils"} && contains(extensions_for(Feature::RuntimeFoveation), "XR_META_foveation_eye_tracked") &&
                  contains(extensions_for(Feature::FrameSynthesis), "XR_EXT_frame_synthesis"),
              "a feature names its extensions");

        const std::vector<std::string> some{"XR_KHR_visibility_mask", "XR_EXT_future"};
        const Features features = features_from_extensions(some);
        check(features.visibility_mask && features.future && !features.hand_tracking && !features.debug_utils, "features reflect exactly the enabled extensions");
    }

    // ---- enabling by policy ----
    {
        g.reset();
        fake_offers_everything();
        Rig all;
        check(all.build(), "rig builds with defaults");
        const Features &f = all.instance.features();
        check(f.convert_timespec_time && f.layer_depth && f.visibility_mask && f.locate_spaces && f.local_floor && f.hand_tracking && f.hand_tracking_data_source && f.user_presence &&
                  f.performance_settings && f.thermal_query && f.render_model && f.interaction_render_model && f.future && f.haptic_parametric && f.dpad_binding &&
                  f.binding_modification && f.eye_gaze_interaction && f.layer_cube && f.layer_cylinder && f.layer_equirect && f.layer_equirect2 && f.layer_inverted_alpha &&
                  f.layer_color_scale_bias,
              "every default is enabled when the runtime offers it");
        check(!f.debug_utils && !f.frame_synthesis, "opt-in extensions stay off unless asked");
        check(f.foveation && f.foveation_eye_tracked, "runtime foveation is available by default");
        check(all.instance.describe_extensions().find("+ XR_KHR_visibility_mask") != std::string::npos, "the startup summary lists what was enabled");

        g.reset();
        fake_offers_everything();
        Options off;
        off.defaults = false;
        Rig none;
        check(none.build(off), "rig builds with defaults off");
        check(!none.instance.features().visibility_mask && !none.instance.features().hand_tracking && none.instance.has_extension("XR_FAKE_graphics"),
              "with defaults off only required extensions are enabled");

        g.reset();
        fake_offers_everything();
        Options minus;
        minus.disabled = {"XR_EXT_hand_tracking", "XR_KHR_locate_spaces"};
        Rig partial;
        check(partial.build(minus), "rig builds with some defaults disabled");
        check(!partial.instance.features().hand_tracking && !partial.instance.features().locate_spaces && partial.instance.features().visibility_mask, "a disabled default is left off and the rest stay on");

        g.reset();
        fake_offers_everything();
        Options asked;
        asked.opt_in = {"XR_EXT_debug_utils"};
        asked.features = {Feature::FrameSynthesis, Feature::RuntimeFoveation};
        Rig opted;
        check(opted.build(asked), "rig builds with opt-ins and features");
        check(opted.instance.features().debug_utils && opted.instance.features().frame_synthesis && opted.instance.features().foveation && opted.instance.features().foveation_eye_tracked,
              "opt-in names and features enable their extensions");

        g.reset();
        g.offered_extensions = {"XR_FAKE_graphics"};
        Options wants;
        wants.features = {Feature::DebugUtils};
        Rig sparse;
        check(sparse.build(wants), "rig builds on a runtime that offers almost nothing");
        check(!sparse.instance.features().debug_utils && sparse.instance.describe_extensions().find("- XR_EXT_debug_utils (not offered") != std::string::npos,
              "a wanted extension the runtime lacks is simply not enabled, and the summary says so");
    }

    // ---- time conversion ----
    {
        g.reset();
        fake_offers_everything();
        Rig rig;
        check(rig.build(), "rig builds");
        auto converter = TimeConverter::create(rig.instance);
        check(converter.has_value(), "the converter is created");
        if (converter) {
            auto xr = converter->to_xr_time(7'250'000'000);
            check(xr && *xr == 7'250'000'000 + g.x.time_offset_ns, "engine time becomes OpenXR time through the runtime's own mapping");
            auto back = converter->to_engine_ns(*xr);
            check(back && *back == 7'250'000'000, "and back");
            auto now = converter->now();
            check(now && *now > g.x.time_offset_ns, "now() is the current moment on the runtime's clock");
            g.x.time_result = XR_ERROR_TIME_INVALID;
            auto failed = converter->to_xr_time(1);
            check(!failed && failed.error().result == XR_ERROR_TIME_INVALID && failed.error().message.cpp_string_view().find("xrConvert") != std::string::npos, "a conversion failure is the runtime's error naming the call");
            g.x.time_result = XR_SUCCESS;
        }
        g.reset();
        fake_offers_everything();
        Options off;
        off.disabled = {"XR_KHR_convert_timespec_time", "XR_KHR_win32_convert_performance_counter_time"};
        Rig without;
        check(without.build(off), "rig builds without time conversion");
        check(!TimeConverter::create(without.instance) && TimeConverter::create(without.instance).error().kind == ErrorKind::Unsupported, "no conversion extension is Unsupported");
    }

    // ---- visibility masks ----
    {
        g.reset();
        fake_offers_everything();
        Rig rig;
        check(rig.build(), "rig builds");
        auto masks = VisibilityMasks::create(rig.instance, rig.session, rig.views);
        check(masks.has_value() && masks->view_count() == 2, "masks are created for both views");
        if (masks) {
            auto hidden = masks->get(0, VisibilityMaskType::HiddenTriangles);
            check(hidden && (*hidden)->vertices.size() == 3 && (*hidden)->indices.size() == 3, "the hidden-area mesh is fetched");
            check(hidden && std::fabs((*hidden)->vertices[2].y - 1.0f) < 1e-6f, "the left eye's vertices are the left eye's");
            auto right = masks->get(1, VisibilityMaskType::HiddenTriangles);
            check(right && std::fabs((*right)->vertices[2].y - 2.0f) < 1e-6f, "the right eye's mesh is its own");
            const u32 calls = g.x.mask_calls;
            check(masks->get(0, VisibilityMaskType::HiddenTriangles).has_value() && g.x.mask_calls == calls, "a mask fetched once is served from the cache");
            auto visible = masks->get(0, VisibilityMaskType::VisibleTriangles);
            check(visible && std::fabs((*visible)->vertices[0].x - 9.0f) < 1e-6f, "another mask type is another fetch");
            check(!masks->get(5, VisibilityMaskType::HiddenTriangles) && masks->get(5, VisibilityMaskType::HiddenTriangles).error().kind == ErrorKind::Contract, "a view that does not exist is a Contract error");

            // The runtime says the right eye's mask changed: only that view is dropped.
            push_visibility_mask_changed(1);
            auto update = rig.session.update();
            check(update && update->visibility_mask_changed_views == 0b10, "the event names the view");
            const u32 before = g.x.mask_calls;
            masks->invalidate_views(update->visibility_mask_changed_views);
            check(masks->get(0, VisibilityMaskType::HiddenTriangles).has_value() && g.x.mask_calls == before, "the unchanged view stays cached");
            check(masks->get(1, VisibilityMaskType::HiddenTriangles).has_value() && g.x.mask_calls > before, "the changed view is fetched again");

            g.x.mask_vertices.clear();
            g.x.mask_indices.clear();
            masks->invalidate(0);
            auto empty = masks->get(0, VisibilityMaskType::HiddenTriangles);
            check(empty && (*empty)->empty(), "a runtime with no mask for a view yields an empty mask, not an error");
        }
        g.reset();
        fake_offers_everything();
        Options off;
        off.disabled = {"XR_KHR_visibility_mask"};
        Rig without;
        check(without.build(off), "rig builds without the visibility mask");
        auto refused = VisibilityMasks::create(without.instance, without.session, without.views);
        check(!refused && refused.error().kind == ErrorKind::Unsupported && refused.error().message.cpp_string_view().find("XR_KHR_visibility_mask") != std::string::npos, "without the extension it is Unsupported and names it");
    }

    // ---- locating many spaces, local floor ----
    {
        g.reset();
        fake_offers_everything();
        Rig rig;
        check(rig.build(), "rig builds");
        auto floor = rig.session.create_reference_space(ReferenceSpace::LocalFloor);
        check(floor.has_value(), "a local-floor space is created");
        auto view = rig.session.create_reference_space(ReferenceSpace::View);
        check(floor && view, "more spaces exist");
        if (floor && view) {
            const std::array<const Space *, 3> spaces{&*floor, &*view, &rig.space};
            auto located = rig.session.locate_spaces(rig.space, 1000, spaces);
            check(located && located->size() == 3 && g.x.locate_spaces_calls == 1, "three spaces are located in one call");
            check(located && std::fabs((*located)[2].pose.position.x - 2.0f) < 1e-6f && (*located)[0].position_valid, "in order, with valid flags");
            check(rig.session.locate_spaces(rig.space, 1000, {}).has_value() && g.x.locate_spaces_calls == 1, "locating nothing calls nothing");
        }
        g.reset();
        fake_offers_everything();
        Options off;
        off.disabled = {"XR_KHR_locate_spaces", "XR_EXT_local_floor"};
        Rig without;
        check(without.build(off), "rig builds without batch locate and local floor");
        auto other = without.session.create_reference_space(ReferenceSpace::View);
        const std::array<const Space *, 2> pair{&without.space, &*other};
        auto fallback = without.session.locate_spaces(without.space, 1000, pair);
        check(fallback && fallback->size() == 2 && g.x.locate_spaces_calls == 0, "without the extension the same answer comes from one call per space");
        auto no_floor = without.session.create_reference_space(ReferenceSpace::LocalFloor);
        check(!no_floor && no_floor.error().kind == ErrorKind::Unsupported && no_floor.error().message.cpp_string_view().find("XR_EXT_local_floor") != std::string::npos, "a local-floor space without the extension is Unsupported and names it");
    }

    // ---- composition layers ----
    {
        g.reset();
        fake_offers_everything();
        Options asked;
        asked.features = {Feature::FrameSynthesis};
        Rig rig;
        check(rig.build(asked), "rig builds with frame synthesis");
        Swapchain color = make_swapchain(rig, 2);
        Swapchain depth = make_swapchain(rig, 2);
        Swapchain panel = make_swapchain(rig);
        Swapchain motion = make_swapchain(rig, 2);
        i64 time = 0;
        check(begin_frame(rig, time), "a frame is begun");

        ProjectionLayer projection;
        projection.space = &rig.space;
        projection.flags.inverted_alpha = true;
        projection.flags.correct_chromatic_aberration = true;
        projection.color_scale_bias = ColorScaleBias{glm::vec4(0.5f), glm::vec4(0.1f)};
        for (u32 eye = 0; eye < 2; ++eye) {
            LayerView view;
            view.image = rig.image_of(color, eye);
            view.depth = DepthInfo{rig.image_of(depth, eye), 0.0f, 1.0f, 0.1f, 500.0f};
            FrameSynthesisInfo synthesis;
            synthesis.motion_vectors = rig.image_of(motion, eye);
            synthesis.depth = *view.depth;
            view.frame_synthesis = synthesis;
            projection.views.push_back(view);
        }
        QuadLayer quad;
        quad.space = &rig.space;
        quad.image = rig.image_of(panel);
        quad.eyes = EyeVisibility::Left;
        quad.size = glm::vec2(1.6f, 0.9f);
        CylinderLayer cylinder;
        cylinder.space = &rig.space;
        cylinder.image = rig.image_of(panel);
        EquirectLayer equirect;
        equirect.space = &rig.space;
        equirect.image = rig.image_of(panel);
        Equirect2Layer equirect2;
        equirect2.space = &rig.space;
        equirect2.image = rig.image_of(panel);
        CubeLayer cube;
        cube.space = &rig.space;
        cube.swapchain = &panel;
        const std::vector<Layer> layers{equirect2, cube, equirect, projection, cylinder, quad};
        auto submitted = submit_frame(rig.session, time, XR_ENVIRONMENT_BLEND_MODE_OPAQUE, layers);
        check(submitted.has_value(), "a frame with every layer type is submitted");
        check(g.x.layers.size() == 6, "all six layers reached the runtime");
        if (g.x.layers.size() == 6) {
            check(g.x.layers[0].type == XR_TYPE_COMPOSITION_LAYER_EQUIRECT2_KHR && g.x.layers[1].type == XR_TYPE_COMPOSITION_LAYER_CUBE_KHR &&
                      g.x.layers[2].type == XR_TYPE_COMPOSITION_LAYER_EQUIRECT_KHR && g.x.layers[3].type == XR_TYPE_COMPOSITION_LAYER_PROJECTION &&
                      g.x.layers[4].type == XR_TYPE_COMPOSITION_LAYER_CYLINDER_KHR && g.x.layers[5].type == XR_TYPE_COMPOSITION_LAYER_QUAD,
                  "in the order given (the first is at the back)");
            check(g.x.layers[3].views == 2 && g.x.layers[3].depth && g.x.layers[3].frame_synthesis && g.x.layers[3].color_scale_bias, "the projection layer carries depth, frame synthesis and a colour bias per the chain");
            check((g.x.layers[3].flags & XR_COMPOSITION_LAYER_INVERTED_ALPHA_BIT_EXT) != 0 && (g.x.layers[3].flags & XR_COMPOSITION_LAYER_CORRECT_CHROMATIC_ABERRATION_BIT) != 0,
                  "layer flags are translated");
            check(g.x.layers[5].eyes == XR_EYE_VISIBILITY_LEFT, "eye visibility is passed through");
            check(!g.x.layers[0].color_scale_bias && !g.x.layers[3].frame_synthesis == false, "a layer without a colour bias has none chained");
        }

        // The frame is over; a second submit without a new frame is a Contract error and the runtime is not called.
        const usize recorded = g.calls.size();
        auto again = submit_frame(rig.session, time, XR_ENVIRONMENT_BLEND_MODE_OPAQUE, {});
        check(!again && again.error().kind == ErrorKind::Contract && g.calls.size() == recorded, "submitting again without begin_frame is a Contract error");

        // Malformed layers are caught before the runtime sees them, and leave the frame submittable.
        check(begin_frame(rig, time), "next frame");
        ProjectionLayer no_space;
        check(!submit_frame(rig.session, time, XR_ENVIRONMENT_BLEND_MODE_OPAQUE, std::vector<Layer>{no_space}) &&
                  submit_frame(rig.session, time, XR_ENVIRONMENT_BLEND_MODE_OPAQUE, std::vector<Layer>{}).has_value(),
              "a projection layer with no space is refused, and the frame can still be ended");
        check(begin_frame(rig, time), "next frame");
        QuadLayer no_image;
        no_image.space = &rig.space;
        auto bad_image = submit_frame(rig.session, time, XR_ENVIRONMENT_BLEND_MODE_OPAQUE, std::vector<Layer>{no_image});
        check(!bad_image && bad_image.error().kind == ErrorKind::Contract && bad_image.error().message.cpp_string_view().find("swapchain") != std::string::npos, "a layer with no swapchain says so");
        (void)submit_frame(rig.session, time, XR_ENVIRONMENT_BLEND_MODE_OPAQUE, {});
    }

    // ---- layer features the runtime lacks ----
    {
        g.reset();
        fake_offers_everything();
        Options off;
        off.disabled = {"XR_KHR_composition_layer_cylinder", "XR_KHR_composition_layer_depth", "XR_EXT_composition_layer_inverted_alpha", "XR_KHR_composition_layer_color_scale_bias"};
        Rig rig;
        check(rig.build(off), "rig builds without some layer extensions");
        Swapchain panel = make_swapchain(rig);
        i64 time = 0;
        check(begin_frame(rig, time), "a frame is begun");
        const auto refused = [&](const Layer &layer, const char *extension) {
            auto result = submit_frame(rig.session, time, XR_ENVIRONMENT_BLEND_MODE_OPAQUE, std::vector<Layer>{layer});
            return !result && result.error().kind == ErrorKind::Unsupported && result.error().message.cpp_string_view().find(extension) != std::string::npos;
        };
        CylinderLayer cylinder;
        cylinder.space = &rig.space;
        cylinder.image = rig.image_of(panel);
        check(refused(cylinder, "XR_KHR_composition_layer_cylinder"), "a cylinder layer without its extension is Unsupported and names it");
        QuadLayer inverted;
        inverted.space = &rig.space;
        inverted.image = rig.image_of(panel);
        inverted.flags.inverted_alpha = true;
        check(refused(inverted, "XR_EXT_composition_layer_inverted_alpha"), "inverted alpha without its extension is refused");
        QuadLayer tinted = inverted;
        tinted.flags.inverted_alpha = false;
        tinted.color_scale_bias = ColorScaleBias{};
        check(refused(tinted, "XR_KHR_composition_layer_color_scale_bias"), "a colour bias without its extension is refused");
        ProjectionLayer with_depth;
        with_depth.space = &rig.space;
        LayerView view;
        view.image = rig.image_of(panel);
        view.depth = DepthInfo{rig.image_of(panel), 0, 1, 0.1f, 100.0f};
        with_depth.views = {view, view};
        check(refused(with_depth, "XR_KHR_composition_layer_depth"), "depth without its extension is refused");
        ProjectionLayer with_synthesis;
        with_synthesis.space = &rig.space;
        LayerView synthesized;
        synthesized.image = rig.image_of(panel);
        synthesized.frame_synthesis = FrameSynthesisInfo{};
        with_synthesis.views = {synthesized};
        check(refused(with_synthesis, "XR_EXT_frame_synthesis"), "frame synthesis without opting in is refused");
        check(g.x.layers.empty(), "the runtime saw none of the refused layers");
        // A plain quad still works, so a title can fall back.
        QuadLayer plain;
        plain.space = &rig.space;
        plain.image = rig.image_of(panel);
        check(submit_frame(rig.session, time, XR_ENVIRONMENT_BLEND_MODE_OPAQUE, std::vector<Layer>{plain}).has_value() && g.x.layers.size() == 1, "the fallback layer is submitted");
    }

    // ---- hand tracking ----
    {
        g.reset();
        fake_offers_everything();
        Rig rig;
        check(rig.build(), "rig builds");
        check(rig.system.hand_tracking, "the headset reports hand tracking");
        HandTrackerDesc desc;
        desc.hand = Hand::Left;
        desc.motion_range = HandMotionRange::ConformingToController;
        desc.sources = {HandDataSource::Controller, HandDataSource::Unobstructed};
        {
            auto tracker = HandTracker::create(rig.instance, rig.session, rig.system, desc);
            check(tracker.has_value() && tracker->valid(), "a left-hand tracker is created");
            check(g.x.hand_sources_requested == 2, "the preferred data sources are requested at creation");
            if (tracker) {
                g.x.hand_source = XR_HAND_TRACKING_DATA_SOURCE_CONTROLLER_EXT;
                auto hand = tracker->locate(rig.space, 1000);
                check(hand && hand->active && hand->source == HandDataSource::Controller, "an active hand reports where its data comes from");
                check(g.x.last_motion_range == XR_HAND_JOINTS_MOTION_RANGE_CONFORMING_TO_CONTROLLER_EXT, "the motion range is passed to the runtime");
                check(g.x.hand_velocities_requested, "velocities were asked for");
                if (hand) {
                    check(hand->joint(HandJoint::IndexTip).position_valid && hand->joint(HandJoint::IndexTip).orientation_tracked && std::fabs(hand->joint(HandJoint::IndexTip).radius - 0.005f) < 1e-6f,
                          "joint flags and radius are read");
                    check(hand->joint(HandJoint::IndexTip).velocity_valid && std::fabs(hand->joint(HandJoint::IndexTip).linear_velocity.y - 10.0f) < 1e-6f, "velocities are read for the right joint");
                    check(std::fabs(hand->pinch_distance() - 0.05f) < 1e-5f, "pinch distance is thumb tip to index tip (5 cm in the fake)");
                    check(static_cast<u32>(HandJoint::LittleTip) == hand_joint_count - 1, "26 joints, the last is the little fingertip");
                }
                g.x.hand_source = XR_HAND_TRACKING_DATA_SOURCE_UNOBSTRUCTED_EXT;
                auto free_hand = tracker->locate(rig.space, 1000);
                check(free_hand && free_hand->source == HandDataSource::Unobstructed, "camera-tracked data is reported as unobstructed");
            }
            HandTrackerDesc right;
            right.hand = Hand::Right;
            right.velocities = false;
            auto right_tracker = HandTracker::create(rig.instance, rig.session, rig.system, right);
            check(right_tracker.has_value(), "a right-hand tracker is created");
            g.x.hand_active[2] = false;
            auto lost = right_tracker ? right_tracker->locate(rig.space, 1000) : Expected<HandState>(fail(ErrorKind::Contract, "none"));
            check(lost && !lost->active && lost->pinch_distance() < 0.0f && !g.x.hand_velocities_requested, "an untracked hand is inactive (not an error), has no pinch, and no velocities were asked for");
        }
        check(g.x.hand_trackers_created == 2 && g.x.hand_trackers_destroyed == 2, "trackers are destroyed with their owners");

        g.x.hand_tracking_supported = false;
        Rig no_hands;
        g.reset();
        fake_offers_everything();
        g.x.hand_tracking_supported = false;
        check(no_hands.build(), "rig builds on a controller-only headset");
        auto refused = HandTracker::create(no_hands.instance, no_hands.session, no_hands.system, {});
        check(!no_hands.system.hand_tracking && !refused && refused.error().kind == ErrorKind::Unsupported && refused.error().message.cpp_string_view().find("no hand tracking") != std::string::npos,
              "the extension being on is not the headset having hands: a tracker is refused with the reason");

        g.reset();
        fake_offers_everything();
        Options off;
        off.disabled = {"XR_EXT_hand_tracking"};
        Rig without;
        check(without.build(off), "rig builds without the extension");
        auto missing = HandTracker::create(without.instance, without.session, without.system, {});
        check(!missing && missing.error().message.cpp_string_view().find("XR_EXT_hand_tracking") != std::string::npos, "and says which extension is missing");
    }

    // ---- performance and thermal ----
    {
        g.reset();
        fake_offers_everything();
        Rig rig;
        check(rig.build(), "rig builds");
        auto performance = Performance::create(rig.instance, rig.session);
        check(performance && performance->can_set_levels() && performance->can_query_thermal(), "both halves are available");
        if (performance) {
            check(performance->set_level(PerfDomain::Gpu, PerfLevel::SustainedHigh).has_value() && g.x.last_perf_domain == XR_PERF_SETTINGS_DOMAIN_GPU_EXT &&
                      g.x.last_perf_level == XR_PERF_SETTINGS_LEVEL_SUSTAINED_HIGH_EXT,
                  "a performance level reaches the runtime for the right domain");
            check(performance->set_level(PerfDomain::Cpu, PerfLevel::Boost).has_value() && g.x.last_perf_level == XR_PERF_SETTINGS_LEVEL_BOOST_EXT, "boost maps to boost");
            g.x.perf_result = XR_ERROR_FEATURE_UNSUPPORTED;
            auto refused = performance->set_level(PerfDomain::Cpu, PerfLevel::Boost);
            check(!refused && refused.error().kind == ErrorKind::Unsupported, "a level the runtime cannot give is its error");
            g.x.perf_result = XR_SUCCESS;
            auto trend = performance->thermal_trend(PerfDomain::Gpu);
            check(trend && trend->level == ThermalLevel::Warning && std::fabs(trend->headroom - 0.25f) < 1e-6f && trend->slope < 0.0f, "the thermal trend is read and the level classified");
            g.x.thermal_level = XR_PERF_SETTINGS_NOTIF_LEVEL_IMPAIRED_EXT;
            check(performance->thermal_trend(PerfDomain::Cpu)->level == ThermalLevel::Impaired, "impaired is impaired");
            g.x.thermal_headroom = std::nanf("");
            check(performance->thermal_trend(PerfDomain::Cpu)->headroom == 0.0f, "a NaN from a runtime does not reach the application");
        }
        push_perf_settings(XR_PERF_SETTINGS_DOMAIN_GPU_EXT, XR_PERF_SETTINGS_NOTIF_LEVEL_NORMAL_EXT, XR_PERF_SETTINGS_NOTIF_LEVEL_WARNING_EXT);
        auto update = rig.session.update();
        check(update && update->performance_changes.size() == 1 && update->performance_changes[0].domain == XR_PERF_SETTINGS_DOMAIN_GPU_EXT &&
                  thermal_level_from_xr(update->performance_changes[0].to) == ThermalLevel::Warning,
              "a thermal notification arrives as a session update");

        g.reset();
        fake_offers_everything();
        Options off;
        off.disabled = {"XR_EXT_performance_settings", "XR_EXT_thermal_query"};
        Rig without;
        check(without.build(off), "rig builds without them");
        check(!Performance::create(without.instance, without.session) && Performance::create(without.instance, without.session).error().kind == ErrorKind::Unsupported, "neither extension is Unsupported");
    }

    // ---- futures ----
    {
        g.reset();
        fake_offers_everything();
        Rig rig;
        check(rig.build(), "rig builds");
        auto futures = Futures::create(rig.instance);
        check(futures.has_value(), "futures are available");
        if (futures) {
            const XrFutureEXT pending = reinterpret_cast<XrFutureEXT>(std::uint64_t{7});
            g.x.futures[7] = XR_FUTURE_STATE_PENDING_EXT;
            check(futures->poll(pending).value() == FutureState::Pending, "a pending future polls pending");
            g.x.futures[7] = XR_FUTURE_STATE_READY_EXT;
            check(futures->poll(pending).value() == FutureState::Ready, "and ready when it is");
            check(!futures->poll(reinterpret_cast<XrFutureEXT>(std::uint64_t{99})), "an unknown future is the runtime's error");
            g.x.futures[8] = XR_FUTURE_STATE_PENDING_EXT;
            int idles = 0;
            auto waited = futures->wait(reinterpret_cast<XrFutureEXT>(std::uint64_t{8}), [&] {
                if (++idles == 3) g.x.futures[8] = XR_FUTURE_STATE_READY_EXT;
                return true;
            });
            check(waited && *waited == FutureState::Ready && idles == 3, "wait polls between idles until the future is ready");
            g.x.futures[9] = XR_FUTURE_STATE_PENDING_EXT;
            auto stuck = futures->wait(reinterpret_cast<XrFutureEXT>(std::uint64_t{9}), [] { return true; }, 5);
            check(stuck && *stuck == FutureState::Pending, "a future that never completes does not hang the caller");
            auto stopped = futures->wait(reinterpret_cast<XrFutureEXT>(std::uint64_t{9}), [] { return false; });
            check(stopped && *stopped == FutureState::Pending, "an idle callback can stop the wait");
            check(futures->cancel(reinterpret_cast<XrFutureEXT>(std::uint64_t{9})).has_value() && g.x.futures_cancelled.size() == 1, "a future can be cancelled");
            check(!futures->cancel(reinterpret_cast<XrFutureEXT>(std::uint64_t{9})), "cancelling twice is the runtime's error");
        }
    }

    // ---- debug utils ----
    {
        g.reset();
        fake_offers_everything();
        Rig plain;
        check(plain.build(), "rig builds without debug utils");
        auto refused = DebugMessenger::create(plain.instance, DebugSeverity::Info, [](const DebugMessage &) {});
        check(!refused && refused.error().kind == ErrorKind::Unsupported && refused.error().message.cpp_string_view().find("opt-in") != std::string::npos, "debug utils are off unless asked, and the error says how to ask");
        const DebugNames inactive = DebugNames::create(plain.instance, &plain.session);
        inactive.name_object(XR_OBJECT_TYPE_SESSION, 1, "ignored");
        {
            DebugRegion region(inactive, "ignored");
        }
        check(!inactive.active() && g.x.object_names.empty() && g.x.labels.empty(), "naming and labels are harmless no-ops when off");

        g.reset();
        fake_offers_everything();
        Options asked;
        asked.opt_in = {"XR_EXT_debug_utils"};
        Rig rig;
        check(rig.build(asked), "rig builds with debug utils opted in");
        std::vector<DebugMessage> seen;
        {
            auto messenger = DebugMessenger::create(rig.instance, DebugSeverity::Warning, [&](const DebugMessage &message) { seen.push_back(message); });
            check(messenger.has_value() && messenger->valid() && g.x.messengers_created == 1, "a messenger is registered");
            check((g.x.messenger_severities & XR_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT) != 0 && (g.x.messenger_severities & XR_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT) != 0 &&
                      (g.x.messenger_severities & XR_DEBUG_UTILS_MESSAGE_SEVERITY_INFO_BIT_EXT) == 0,
                  "the minimum severity becomes the right mask");
            fire_debug_message(XR_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT, XR_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT | XR_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT, "VUID-1",
                               "xrEndFrame", "layer 2 has no swapchain");
            check(seen.size() == 1 && seen[0].severity == DebugSeverity::Error && seen[0].types == "VALIDATION|PERFORMANCE" && seen[0].message_id == "VUID-1" && seen[0].function == "xrEndFrame" &&
                      seen[0].text == "layer 2 has no swapchain" && seen[0].object_names == std::vector<std::string>{"left-swapchain"},
                  "a runtime message arrives with severity, types, ids, text and object names");

            // A throwing callback must not unwind into the runtime.
            auto thrower = DebugMessenger::create(rig.instance, DebugSeverity::Verbose, [](const DebugMessage &) { throw 1; });
            fire_debug_message(XR_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT, XR_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT, "x", "y", "z");
            check(thrower.has_value(), "a callback that throws is contained");
            auto logging = DebugMessenger::create_logging(rig.instance);
            check(logging.has_value(), "a messenger that logs is available");
        }
        check(g.x.messengers_destroyed == 3, "messengers are destroyed with their owners");

        const DebugNames names = DebugNames::create(rig.instance, &rig.session);
        check(names.active(), "naming is active");
        names.name_object(XR_OBJECT_TYPE_SPACE, 0x40, "local-space");
        {
            DebugRegion region(names, "render eyes");
            names.insert_label("after left");
        }
        check(g.x.object_names == std::vector<std::string>{"local-space#64"} && g.x.labels == std::vector<std::string>{"begin:render eyes", "insert:after left", "end"},
              "objects are named and a region begins, marks and ends in order");
    }

    // ---- render models ----
    {
        g.reset();
        fake_offers_everything();
        Rig rig;
        check(rig.build(), "rig builds");
        auto models = RenderModels::create(rig.instance, rig.session);
        check(models.has_value() && models->can_enumerate_interaction_models(), "render models are available");
        if (models) {
            auto ids = models->interaction_model_ids();
            check(ids && *ids == std::vector<RenderModelId>{101, 102}, "the models of the devices in use are listed");
            RenderModelCacheId cache_id;
            {
                auto model = models->create_model(101, {"KHR_materials_unlit"});
                check(model.has_value() && model->valid() && model->animatable_node_count() == 2, "a model is created with its animatable node count");
                check(g.x.gltf_extensions_requested == std::vector<std::string>{"KHR_materials_unlit"}, "the glTF extensions the renderer can load are passed on");
                if (model) {
                    cache_id = model->cache_id();
                    check(cache_id.data[0] == 1 && cache_id.data[15] == 16, "the cache id is read");
                    auto nodes = model->node_states(1000);
                    check(nodes && nodes->size() == 2 && (*nodes)[0].visible && !(*nodes)[1].visible && std::fabs((*nodes)[1].pose.position.x - 1.0f) < 1e-6f, "node poses and visibility are read");
                    auto paths = model->user_paths();
                    check(paths && *paths == std::vector<std::string>{"/user/hand/left"}, "the model says which hand it belongs to");
                    auto space = model->create_space(rig.session);
                    check(space.has_value() && space->valid(), "the model's space is created");
                }
            }
            check(g.x.render_models_created == 1 && g.x.render_models_destroyed == 1, "a model is destroyed with its owner");
            auto asset = models->load_asset(cache_id);
            check(asset && asset->gltf == g.x.asset_bytes && asset->animatable_node_names == std::vector<std::string>{"trigger", "grip"}, "the glTF and its node names are downloaded");
            check(g.x.assets_created == 1 && g.x.assets_destroyed == 1, "the asset handle is released as soon as the data is copied out");
            RenderModelCacheId wrong;
            auto missing = models->load_asset(wrong);
            check(!missing && missing.error().message.cpp_string_view().find("xrCreateRenderModelAssetEXT") != std::string::npos && g.x.assets_destroyed == 1, "an unknown cache id is the runtime's error naming the call");
        }
        push_render_models_changed();
        auto update = rig.session.update();
        check(update && update->render_models_changed, "a change of devices is a session update");

        g.reset();
        fake_offers_everything();
        Options off;
        off.disabled = {"XR_EXT_render_model", "XR_EXT_interaction_render_model"};
        Rig without;
        check(without.build(off), "rig builds without render models");
        auto refused = RenderModels::create(without.instance, without.session);
        check(!refused && refused.error().kind == ErrorKind::Unsupported && refused.error().message.cpp_string_view().find("XR_EXT_render_model") != std::string::npos, "without the extension it is Unsupported and names it");
    }

    // ---- parametric haptics and dpad bindings ----
    {
        g.reset();
        fake_offers_everything();
        Rig rig;
        check(rig.build(), "rig builds");
        check(rig.system.haptic_parametric, "the headset reports parametric haptics");
        InputBuilder builder;
        const ActionSetId set = builder.add_action_set("play", "Play");
        ActionDesc buzz;
        buzz.name = "buzz";
        buzz.localized_name = "Buzz";
        buzz.type = ActionType::Haptic;
        buzz.subaction_paths = {"/user/hand/left", "/user/hand/right"};
        const ActionId buzz_action = builder.add_action(set, buzz);
        ActionDesc jump;
        jump.name = "jump";
        jump.localized_name = "Jump";
        jump.type = ActionType::Boolean;
        const ActionId jump_action = builder.add_action(set, jump);

        InteractionProfile touch;
        touch.path = profiles::oculus_touch_controller;
        touch.bindings = {{jump_action, "/user/hand/left/input/thumbstick/dpad_up"}, {buzz_action, "/user/hand/left/output/haptic"}};
        touch.dpad_bindings = {DpadBinding{"/user/hand/left/input/thumbstick", set, 0.6f, 0.4f, 0.15f, 1.5f, true}};
        builder.add_profile(touch);
        AttachReport report;
        auto input = builder.attach(rig.instance, rig.session, &report);
        check(input.has_value() && report.accepted_profiles.size() == 1, "the profile with a dpad modification is accepted");
        check(g.dpad_modifications[profiles::oculus_touch_controller] == 1, "the dpad binding reached the runtime as a binding modification");
        if (input) {
            ParametricHaptic effect;
            effect.amplitude = {{0, 0.0f}, {50'000'000, 1.7f}, {100'000'000, 0.0f}};
            effect.frequency = {{0, 0.5f}};
            effect.transients = {{25'000'000, 1.0f, 0.8f}};
            effect.stream_frame = HapticStreamFrame::First;
            check(input->vibrate_parametric(buzz_action, "/user/hand/left", effect).has_value(), "a parametric effect is played");
            check(g.x.parametric_amplitude_points == 3 && g.x.parametric_frequency_points == 1 && g.x.parametric_transients == 1 && g.x.parametric_frame == XR_HAPTIC_PARAMETRIC_STREAM_FRAME_TYPE_FIRST_FRAME_EXT,
                  "the curves, the transient and the stream frame type arrive");
            auto properties = input->parametric_properties(buzz_action, "/user/hand/left");
            check(properties && properties->ideal_frame_submission_rate_ns == 8'000'000 && properties->min_frequency_hz == 40.0f && properties->max_frequency_hz == 300.0f, "the actuator's properties are read");
            check(!input->vibrate_parametric(ActionId{77}, "", effect) && input->vibrate_parametric(ActionId{77}, "", effect).error().kind == ErrorKind::Contract, "an unknown action is a Contract error");
        }

        g.reset();
        fake_offers_everything();
        Options off;
        off.disabled = {"XR_EXT_haptic_parametric", "XR_KHR_binding_modification"};
        Rig without;
        check(without.build(off), "rig builds without them");
        AttachReport without_report;
        auto plain_input = builder.attach(without.instance, without.session, &without_report);
        check(plain_input.has_value() && g.dpad_modifications.empty() && !without_report.skipped_profiles.empty() &&
                  without_report.skipped_profiles[0].find("XR_KHR_binding_modification") != std::string::npos,
              "without binding modification the bindings are still suggested and the dpad part is reported skipped");
        if (plain_input) {
            ParametricHaptic effect;
            auto refused = plain_input->vibrate_parametric(buzz_action, "", effect);
            check(!refused && refused.error().kind == ErrorKind::Unsupported && refused.error().message.cpp_string_view().find("XR_EXT_haptic_parametric") != std::string::npos, "parametric haptics without the extension are Unsupported and name it");
        }
    }

    // ---- profile constants ----
    {
        check(std::string(profiles::khr_generic_controller) == "/interaction_profiles/khr/generic_controller" && std::string(profiles::hp_mixed_reality_controller) == "/interaction_profiles/hp/mixed_reality_controller" &&
                  std::string(profiles::samsung_odyssey_controller) == "/interaction_profiles/samsung/odyssey_controller" && std::string(profiles::ext_hand_interaction) == "/interaction_profiles/ext/hand_interaction_ext" &&
                  std::string(profiles::palm_pose_left) == "/user/hand/left/input/palm_ext/pose",
              "the controller and hand profile paths are the registry's");
        check(find_extension(profiles::khr_generic_controller_extension) != nullptr && find_extension(profiles::hp_mixed_reality_controller_extension) != nullptr &&
                  find_extension(profiles::samsung_odyssey_controller_extension) != nullptr && find_extension(profiles::ext_hand_interaction_extension) != nullptr,
              "and the extensions they need are in the registry");
    }

    if (failures != 0) {
        std::cerr << failures << " check(s) failed\n";
        return 1;
    }
    std::cout << "XRExtensionsTest: ok\n";
    return 0;
}
