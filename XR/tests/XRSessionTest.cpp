// The OpenXR object model against a hand-written fake runtime: instance creation and extension selection, headset and view queries, the session state
// machine (begin on READY, end on STOPPING, loss and exit), the frame loop's call-order contract, swapchain image enumeration through a graphics backend,
// the layers submitted at the end of a frame, error mapping, and the order things are destroyed in.
//
// There is no OpenXR runtime on the development machine, so this fake is what stands in for one. It follows the spec's rules where the engine depends on
// them (call order, the two-call enumeration idiom, XR_FRAME_DISCARDED, XR_EVENT_UNAVAILABLE) and records every call it receives.

#include "FakeOpenXr.hpp"

#include <iostream>

namespace {

    int failures = 0;

    void check(bool ok, const char *what) {
        if (!ok) {
            std::cerr << "FAILED: " << what << '\n';
            ++failures;
        }
    }

    // ---- helpers ----

    InstanceDesc default_desc() {
        InstanceDesc desc;
        desc.application_name = "XRSessionTest";
        desc.required_extensions = {"XR_FAKE_graphics"};
        desc.optional_extensions = {"XR_EXT_hand_tracking", "XR_FB_not_offered"};
        return desc;
    }

    /// Instance + system + view configuration + session, already running (events pumped through READY).
    struct Rig {
        FakeBackend backend;
        Instance instance;
        SystemInfo system;
        ViewConfiguration views;
        Session session;
        int binding_marker = 0;

        bool build(bool run = true) {
            auto created = Instance::create(&f_GetInstanceProcAddr, default_desc());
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
            auto made = Session::create(instance, system, views, backend, &binding_marker);
            if (!made) {
                std::cerr << "Session::create: " << made.error().message << '\n';
                return false;
            }
            session = std::move(*made);
            if (run) {
                g.push_state(XR_SESSION_STATE_IDLE);
                g.push_state(XR_SESSION_STATE_READY);
                auto update = session.update();
                return update && update->started && session.running();
            }
            return true;
        }
    };

} // namespace

int main() {
    // ---- the real loader, if present: opening it must never crash, and a machine with no runtime must report "unavailable", not abort ----
    {
        auto loader = OpenXrLoader::open();
        if (loader) {
            auto instance = Instance::create(loader->get_proc_addr(), default_desc());
            check(instance.has_value() || !instance.error().message.empty(), "creating an instance on the real loader either works or explains why not");
            std::cout << "real OpenXR loader: " << loader->path() << " -> " << (instance ? "instance created" : instance.error().message) << '\n';
        } else {
            check(loader.error().kind == ErrorKind::Unavailable, "a missing loader is reported as Unavailable");
            std::cout << "no OpenXR loader on this machine: " << loader.error().message << '\n';
        }
    }

    // ---- extension discovery and selection ----
    {
        g.reset();
        auto extensions = Instance::available_extensions(&f_GetInstanceProcAddr);
        check(extensions && extensions->size() == 2, "the runtime's extensions are listed (two-call idiom)");

        auto instance = Instance::create(&f_GetInstanceProcAddr, default_desc());
        check(instance.has_value(), "an instance is created when the required extension is offered");
        if (instance) {
            check(instance->has_extension("XR_FAKE_graphics"), "the required extension is enabled");
            check(instance->has_extension("XR_EXT_hand_tracking"), "an offered optional extension is enabled");
            check(!instance->has_extension("XR_FB_not_offered"), "an optional extension the runtime lacks is simply not enabled");
            check(g.enabled_extensions.size() == 2, "only offered extensions reach xrCreateInstance");
            check(instance->runtime_name() == "FakeRuntime", "the runtime name is read");
            check(XR_VERSION_MAJOR(instance->runtime_version()) == 1 && XR_VERSION_MINOR(instance->runtime_version()) == 2, "the runtime version is read");
            check(instance->proc("xrWaitFrame") != nullptr && instance->proc("xrNotAThing") == nullptr, "extension functions resolve through the instance");
        }

        g.reset();
        g.offered_extensions = {"XR_EXT_hand_tracking"};
        auto missing = Instance::create(&f_GetInstanceProcAddr, default_desc());
        check(!missing && missing.error().kind == ErrorKind::Unsupported && missing.error().message.cpp_string_view().find("XR_FAKE_graphics") != std::string::npos,
              "a missing required extension is Unsupported and names the extension");
        check(g.count("xrCreateInstance") == 0, "the runtime is not asked to create an instance it cannot satisfy");
    }

    // ---- moving an instance keeps it alive exactly once ----
    {
        g.reset();
        {
            auto created = Instance::create(&f_GetInstanceProcAddr, default_desc());
            Instance moved = std::move(*created);
            Instance again = std::move(moved);
            check(!moved.valid() && again.valid(), "a moved-from instance is empty");
        }
        check(g.count("xrDestroyInstance") == 1, "a moved instance is destroyed exactly once");
    }

    // ---- headset and view queries ----
    {
        g.reset();
        auto instance = Instance::create(&f_GetInstanceProcAddr, default_desc());
        auto hmd = instance->get_head_mounted_system();
        check(hmd && hmd->name == "Fake HMD" && hmd->vendor_id == 0xBEEF && hmd->position_tracking && hmd->orientation_tracking && hmd->max_layers == 16,
              "the headset's properties are read");
        auto views = instance->get_view_configuration(hmd->id);
        check(views && views->views.size() == 2 && views->views[0].recommended_width == 1832 && views->views[0].recommended_height == 1920 &&
                  views->views[0].max_samples == 4,
              "the stereo view configuration lists two views with their sizes");
        auto blends = instance->get_blend_modes(hmd->id, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO);
        check(blends && blends->size() == 2 && (*blends)[0] == XR_ENVIRONMENT_BLEND_MODE_OPAQUE, "blend modes are listed in the runtime's order");

        g.view_count = 6;
        check(!instance->get_view_configuration(hmd->id) && instance->get_view_configuration(hmd->id).error().kind == ErrorKind::Unsupported,
              "more views than the engine supports is Unsupported, not a buffer overrun");

        g.hmd_present = false;
        auto none = instance->get_head_mounted_system();
        check(!none && none.error().kind == ErrorKind::Unsupported && none.error().result == XR_ERROR_FORM_FACTOR_UNAVAILABLE,
              "no headset connected is Unsupported with the runtime's result");
        check(none.error().message.cpp_string_view().find("FAKE_RESULT") != std::string::npos, "the failure message carries the runtime's own text (xrResultToString)");
    }

    // ---- session creation: the binding is chained through; runtime refusals are errors ----
    {
        g.reset();
        Rig rig;
        check(rig.build(false), "a session is created");
        check(g.seen_binding == &rig.binding_marker, "the graphics binding is chained into XrSessionCreateInfo::next");
        check(rig.session.state() == SessionState::Unknown && !rig.session.running(), "a new session has not started");

        g.reset();
        g.create_session_result = XR_ERROR_GRAPHICS_DEVICE_INVALID;
        FakeBackend backend;
        auto instance = Instance::create(&f_GetInstanceProcAddr, default_desc());
        auto hmd = instance->get_head_mounted_system();
        auto views = instance->get_view_configuration(hmd->id);
        auto session = Session::create(*instance, *hmd, *views, backend, nullptr);
        check(!session && session.error().kind == ErrorKind::Runtime && session.error().result == XR_ERROR_GRAPHICS_DEVICE_INVALID,
              "a refused device is a Runtime error carrying the XrResult");
        check(session.error().message.cpp_string_view().find("xrCreateSession") != std::string::npos, "the error says which call failed");
    }

    // ---- the state machine: begin on READY, end on STOPPING ----
    {
        g.reset();
        Rig rig;
        check(rig.build(false), "rig builds");
        check(!rig.session.wait_frame() && rig.session.wait_frame().error().kind == ErrorKind::Contract, "wait_frame before the session runs is a Contract error");
        check(g.count("xrWaitFrame") == 0, "the runtime is not called for a misordered wait_frame");

        g.push_state(XR_SESSION_STATE_IDLE);
        auto idle = rig.session.update();
        check(idle && !idle->started && rig.session.state() == SessionState::Idle, "IDLE does not begin the session");
        check(g.count("xrBeginSession") == 0, "xrBeginSession is not called before READY");

        g.push_state(XR_SESSION_STATE_READY);
        auto ready = rig.session.update();
        check(ready && ready->started && rig.session.running() && rig.session.state() == SessionState::Ready, "READY begins the session");
        check(g.count("xrBeginSession") == 1 && g.begin_view_type == XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO, "xrBeginSession is called once, for primary stereo");

        g.push_state(XR_SESSION_STATE_SYNCHRONIZED);
        g.push_state(XR_SESSION_STATE_VISIBLE);
        auto visible = rig.session.update();
        check(visible && !visible->focus_changed && rig.session.state() == SessionState::Visible, "SYNCHRONIZED then VISIBLE is not a focus change");
        g.push_state(XR_SESSION_STATE_FOCUSED);
        auto focused = rig.session.update();
        check(focused && focused->focus_changed && rig.session.state() == SessionState::Focused, "FOCUSED is reported as a focus change");
        g.push_state(XR_SESSION_STATE_VISIBLE);
        auto lost_focus = rig.session.update();
        check(lost_focus && lost_focus->focus_changed, "leaving FOCUSED is reported as a focus change");

        g.push_state(XR_SESSION_STATE_READY); // a duplicate READY must not begin twice (the runtime would answer XR_ERROR_SESSION_RUNNING)
        auto again = rig.session.update();
        check(again && !again->started && g.count("xrBeginSession") == 1, "a repeated READY does not call xrBeginSession again");

        g.push_events_lost(3);
        auto lost_events = rig.session.update();
        check(lost_events && lost_events->events_lost == 3, "lost events are counted");

        g.push_state(XR_SESSION_STATE_STOPPING);
        auto stopping = rig.session.update();
        check(stopping && stopping->stopped && !rig.session.running(), "STOPPING ends the session");
        check(g.count("xrEndSession") == 1, "xrEndSession is called once");
        check(!rig.session.wait_frame() && rig.session.wait_frame().error().kind == ErrorKind::Contract, "the frame loop is closed again after STOPPING");

        g.push_state(XR_SESSION_STATE_IDLE);
        g.push_state(XR_SESSION_STATE_READY);
        auto restarted = rig.session.update();
        check(restarted && restarted->started && rig.session.running(), "a session can start again after stopping");

        g.push_state(XR_SESSION_STATE_LOSS_PENDING);
        auto loss = rig.session.update();
        check(loss && loss->lost, "LOSS_PENDING is reported as lost");
        g.push_state(XR_SESSION_STATE_EXITING);
        auto exiting = rig.session.update();
        check(exiting && exiting->exit_requested, "EXITING is reported as an exit request");
        g.push_instance_loss();
        auto instance_loss = rig.session.update();
        check(instance_loss && instance_loss->lost, "an instance loss is reported as lost");
    }

    // ---- request_exit goes through the runtime and comes back as STOPPING ----
    {
        g.reset();
        Rig rig;
        check(rig.build(), "rig builds and runs");
        check(rig.session.request_exit().has_value() && g.count("xrRequestExitSession") == 1, "request_exit calls the runtime");
        auto update = rig.session.update();
        check(update && update->stopped && !rig.session.running(), "the runtime's STOPPING answer ends the session");
    }

    // ---- the frame loop's call-order contract ----
    {
        g.reset();
        Rig rig;
        check(rig.build(), "rig builds and runs");
        auto space = rig.session.create_reference_space(ReferenceSpace::Local);
        check(space.has_value() && space->valid(), "a local reference space is created");

        auto early_begin = rig.session.begin_frame();
        check(!early_begin && early_begin.error().kind == ErrorKind::Contract, "begin_frame without wait_frame is a Contract error");
        auto early_end = rig.session.end_frame(0, XR_ENVIRONMENT_BLEND_MODE_OPAQUE, *space, {});
        check(!early_end && early_end.error().kind == ErrorKind::Contract, "end_frame without begin_frame is a Contract error");
        check(g.count("xrBeginFrame") == 0 && g.count("xrEndFrame") == 0, "the runtime sees none of the misordered calls");

        auto frame = rig.session.wait_frame();
        check(frame.has_value() && frame->should_render && frame->predicted_display_period == 11'111'111 && frame->predicted_display_time > 0,
              "wait_frame returns the predicted display time and period");
        auto second_wait = rig.session.wait_frame();
        check(!second_wait && second_wait.error().kind == ErrorKind::Contract, "a second wait_frame before the frame ends is a Contract error");
        check(rig.session.begin_frame().has_value() && !rig.session.frame_discarded(), "begin_frame follows wait_frame");
        auto double_begin = rig.session.begin_frame();
        check(!double_begin && double_begin.error().kind == ErrorKind::Contract, "a second begin_frame is a Contract error");

        auto views = rig.session.locate_views(*space, frame->predicted_display_time);
        check(views && views->usable() && views->views.count == 2, "two views are located");
        if (views) {
            check(views->position_valid && views->orientation_valid, "the view state flags are reported");
            check(std::fabs(views->views.interpupillary_distance() - 0.064f) < 1e-4f, "the eyes are one IPD apart");
            check(views->views.eyes[0].pose.position.x < 0.0f && views->views.eyes[1].pose.position.x > 0.0f, "the first view is the left eye");
            check(std::fabs(views->views.eyes[0].fov.left + 0.9f) < 1e-6f && std::fabs(views->views.eyes[0].fov.up - 0.85f) < 1e-6f, "the field of view is read per eye");
        }

        auto ended = rig.session.end_frame(frame->predicted_display_time, XR_ENVIRONMENT_BLEND_MODE_OPAQUE, *space, {});
        check(ended.has_value() && g.last_layer_count == 0, "an empty layer list submits a frame with no layers");
        auto next = rig.session.wait_frame();
        check(next.has_value(), "the next frame can start after end_frame");
        (void)rig.session.begin_frame();
        (void)rig.session.end_frame(next->predicted_display_time, XR_ENVIRONMENT_BLEND_MODE_OPAQUE, *space, {});

        // Tracking lost: the runtime reports no valid orientation; the engine must not render from it.
        g.view_state_flags = 0;
        auto lost_frame = rig.session.wait_frame();
        (void)rig.session.begin_frame();
        auto lost_views = rig.session.locate_views(*space, lost_frame->predicted_display_time);
        check(lost_views && !lost_views->usable(), "views with no valid orientation are not usable");
        (void)rig.session.end_frame(lost_frame->predicted_display_time, XR_ENVIRONMENT_BLEND_MODE_OPAQUE, *space, {});

        // A frame the runtime discards still has to be ended.
        g.view_state_flags = XR_VIEW_STATE_ORIENTATION_VALID_BIT | XR_VIEW_STATE_POSITION_VALID_BIT;
        g.discard_next_begin = true;
        auto discarded = rig.session.wait_frame();
        check(rig.session.begin_frame().has_value() && rig.session.frame_discarded(), "XR_FRAME_DISCARDED is reported, not treated as a failure");
        check(rig.session.end_frame(discarded->predicted_display_time, XR_ENVIRONMENT_BLEND_MODE_OPAQUE, *space, {}).has_value(), "a discarded frame is ended normally");

        // A headset that is not visible asks the application to skip rendering.
        g.should_render = false;
        auto idle_frame = rig.session.wait_frame();
        check(idle_frame && !idle_frame->should_render, "should_render false is passed through");
        (void)rig.session.begin_frame();
        (void)rig.session.end_frame(idle_frame->predicted_display_time, XR_ENVIRONMENT_BLEND_MODE_OPAQUE, *space, {});
        g.should_render = true;

        // A failed xrEndFrame must not wedge the loop.
        g.end_frame_result = XR_ERROR_POSE_INVALID;
        auto failing = rig.session.wait_frame();
        (void)rig.session.begin_frame();
        auto failed_end = rig.session.end_frame(failing->predicted_display_time, XR_ENVIRONMENT_BLEND_MODE_OPAQUE, *space, {});
        check(!failed_end && failed_end.error().kind == ErrorKind::Runtime && failed_end.error().result == XR_ERROR_POSE_INVALID, "a failed xrEndFrame is a Runtime error");
        g.end_frame_result = XR_SUCCESS;
        check(rig.session.wait_frame().has_value(), "after a failed end_frame the next wait_frame is accepted");
    }

    // ---- swapchains: images come through the backend; the projection layer carries each eye's image, rect and pose ----
    {
        g.reset();
        Rig rig;
        check(rig.build(), "rig builds and runs");

        auto formats = rig.session.swapchain_formats();
        check(formats && formats->size() == 3 && (*formats)[0] == 50, "swapchain formats are listed in the runtime's order");
        const i64 wanted[] = {99, 43, 50};
        auto picked = rig.session.pick_swapchain_format(wanted);
        check(picked && *picked == 43, "the first preferred format the runtime supports is picked");
        const i64 none_wanted[] = {1, 2};
        auto fallback = rig.session.pick_swapchain_format(none_wanted);
        check(fallback && *fallback == 50, "with no preferred format supported, the runtime's first is used");

        SwapchainDesc desc;
        desc.format = *picked;
        desc.width = 1832;
        desc.height = 1920;
        desc.array_size = 2;
        auto swapchain = rig.session.create_swapchain(desc);
        check(swapchain.has_value(), "a swapchain is created");
        if (swapchain) {
            check(swapchain->images().size() == 3 && swapchain->images()[0] == 0xA000 && swapchain->images()[2] == 0xA002,
                  "the backend reads each native image from its own struct (and every element was tagged with the backend's type)");
            auto first = swapchain->acquire();
            auto second = swapchain->acquire();
            check(first && second && *first == 0 && *second == 1, "acquire returns indices into images()");
            check(swapchain->wait().has_value() && swapchain->release().has_value(), "wait and release reach the runtime");
            check(g.count("xrWaitSwapchainImage") == 1 && g.count("xrReleaseSwapchainImage") == 1, "wait and release are one call each");
        }

        SwapchainDesc bad = desc;
        bad.width = 0;
        auto refused = rig.session.create_swapchain(bad);
        check(!refused && refused.error().message.cpp_string_view().find("xrCreateSwapchain") != std::string::npos, "a refused swapchain reports the failing call");

        auto space = rig.session.create_reference_space(ReferenceSpace::Local);
        auto stage = rig.session.create_reference_space(ReferenceSpace::Stage);
        check(!stage && stage.error().result == XR_ERROR_REFERENCE_SPACE_UNSUPPORTED, "an unsupported reference space is the runtime's error");

        // One multiview swapchain, both eyes as array layers 0 and 1.
        auto frame = rig.session.wait_frame();
        (void)rig.session.begin_frame();
        auto located = rig.session.locate_views(*space, frame->predicted_display_time);
        check(located.has_value(), "views are located");
        if (swapchain && located) {
            std::vector<ProjectionLayerView> layer;
            for (u32 i = 0; i < located->views.count; ++i) {
                ProjectionLayerView view;
                view.swapchain = &*swapchain;
                view.array_index = i;
                view.width = desc.width;
                view.height = desc.height;
                view.eye = located->views.eyes[i];
                layer.push_back(view);
            }
            auto ended = rig.session.end_frame(frame->predicted_display_time, XR_ENVIRONMENT_BLEND_MODE_OPAQUE, *space, layer);
            check(ended.has_value() && g.last_layer_count == 1 && g.last_view_count == 2, "one projection layer with two views is submitted");
            check(g.last_view_swapchains.size() == 2 && g.last_view_swapchains[0] == swapchain->handle() && g.last_view_swapchains[1] == swapchain->handle(),
                  "both views point at the shared swapchain");
            check(g.last_view_array_index.size() == 2 && g.last_view_array_index[0] == 0 && g.last_view_array_index[1] == 1, "the eyes are array layers 0 and 1");
            check(g.last_blend == XR_ENVIRONMENT_BLEND_MODE_OPAQUE, "the blend mode is passed through");
        }

        // A projection view with no swapchain is refused before the runtime sees it.
        auto frame2 = rig.session.wait_frame();
        (void)rig.session.begin_frame();
        ProjectionLayerView bad_view;
        auto refused_layer = rig.session.end_frame(frame2->predicted_display_time, XR_ENVIRONMENT_BLEND_MODE_OPAQUE, *space, std::span<const ProjectionLayerView>(&bad_view, 1));
        check(!refused_layer && refused_layer.error().kind == ErrorKind::Contract, "a projection view with no swapchain is a Contract error");
    }

    // ---- destruction order: swapchains and spaces, then the session (ended if still running), then the instance ----
    {
        g.reset();
        {
            Rig rig;
            check(rig.build(), "rig builds and runs");
            auto space = rig.session.create_reference_space(ReferenceSpace::Local);
            SwapchainDesc desc;
            desc.format = 50;
            desc.width = 64;
            desc.height = 64;
            auto swapchain = rig.session.create_swapchain(desc);
            check(space.has_value() && swapchain.has_value(), "objects to destroy exist");
            // Locals (swapchain, space) go first, then the rig's session and instance.
        }
        const int swapchain_destroyed = g.index_of("xrDestroySwapchain");
        const int space_destroyed = g.index_of("xrDestroySpace");
        const int session_ended = g.index_of("xrEndSession");
        const int session_destroyed = g.index_of("xrDestroySession");
        const int instance_destroyed = g.index_of("xrDestroyInstance");
        check(swapchain_destroyed >= 0 && space_destroyed >= 0 && session_destroyed >= 0 && instance_destroyed >= 0, "everything is destroyed");
        check(swapchain_destroyed < session_destroyed && space_destroyed < session_destroyed, "swapchains and spaces are destroyed before their session");
        check(session_ended >= 0 && session_ended < session_destroyed, "a still-running session is ended before it is destroyed");
        check(session_destroyed < instance_destroyed, "the session is destroyed before the instance");
        check(g.count("xrDestroySession") == 1 && g.count("xrDestroyInstance") == 1, "nothing is destroyed twice");
    }

    // ---- a moved session is not destroyed twice ----
    {
        g.reset();
        {
            Rig rig;
            check(rig.build(false), "rig builds");
            Session moved = std::move(rig.session);
            check(moved.valid() && !rig.session.valid(), "a moved-from session is empty");
        }
        check(g.count("xrDestroySession") == 1, "a moved session is destroyed exactly once");
    }

    if (failures != 0) {
        std::cerr << failures << " check(s) failed\n";
        return 1;
    }
    std::cout << "XRSessionTest: ok\n";
    return 0;
}
