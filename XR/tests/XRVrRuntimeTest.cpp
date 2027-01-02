// VR as a live service, against the fake runtime and a fake graphics host. The point of these tests is the engine's "no restart" rule: VR turns on and off, the
// headset comes and goes, the session is lost, the device is replaced, and EVERY field of VrSettings changes while the app keeps running, with VR returning by
// itself each time. `ApplyMode` has no restart value; the loop over all settings is what keeps that honest.

#include "FakeOpenXr.hpp"

#include <Gaze/Gaze.hpp>

#include <iostream>

namespace Gaze = SFT::Gaze;

namespace {

    int failures = 0;

    void check(bool ok, const char *what) {
        if (!ok) {
            std::cerr << "FAILED: " << what << '\n';
            ++failures;
        }
    }

    constexpr i64 second = 1'000'000'000;

    /// The engine's side, faked: counts what the runtime asked of the device.
    class FakeHost final : public VrGraphicsHost {
      public:
        [[nodiscard]] std::string_view extension_name() const override { return "XR_FAKE_graphics"; }
        [[nodiscard]] const GraphicsBackend &images() const override { return backend_; }
        [[nodiscard]] std::span<const i64> preferred_color_formats() const override { return color_formats_; }
        [[nodiscard]] std::span<const i64> preferred_depth_formats() const override { return depth_formats_; }
        [[nodiscard]] Expected<void> attach(const Instance &, const SystemInfo &) override {
            ++attaches;
            if (fail_attach) return fail(ErrorKind::Runtime, "the device could not be moved to the headset's GPU");
            attached = true;
            return {};
        }
        [[nodiscard]] const void *session_binding() const override { return &binding; }
        void detach() override {
            ++detaches;
            attached = false;
        }
        [[nodiscard]] u64 device_generation() const override { return generation; }

        FakeBackend backend_;
        std::vector<i64> color_formats_{50, 43};
        std::vector<i64> depth_formats_{100, 37};
        int binding = 0;
        int attaches = 0;
        int detaches = 0;
        bool attached = false;
        bool fail_attach = false;
        u64 generation = 1;
    };

    /// An OpenXR entry point whose runtime is "not running": xrCreateInstance fails like a loader with no active runtime.
    XRAPI_ATTR XrResult XRAPI_CALL runtime_down_create(const XrInstanceCreateInfo *, XrInstance *) { return XR_ERROR_RUNTIME_UNAVAILABLE; }
    bool runtime_up = true;
    XRAPI_ATTR XrResult XRAPI_CALL maybe_down_gipa(XrInstance instance, const char *name, PFN_xrVoidFunction *function) {
        if (!runtime_up && std::string(name) == "xrCreateInstance") {
            *function = reinterpret_cast<PFN_xrVoidFunction>(&runtime_down_create);
            return XR_SUCCESS;
        }
        return f_GetInstanceProcAddr(instance, name, function);
    }

    struct Setup {
        FakeHost host;
        Gaze::Service gaze_service;
        std::unique_ptr<VrRuntime> vr;
        i64 now = 10 * second;
        int action_declarations = 0;

        bool create() {
            VrRuntimeDesc desc;
            desc.host = &host;
            desc.gaze = &gaze_service;
            desc.get_proc_addr = &maybe_down_gipa;
            desc.declare_actions = [this](InputBuilder &builder) {
                ++action_declarations;
                const ActionSetId set = builder.add_action_set("game", "Game");
                ActionDesc fire;
                fire.name = "fire";
                fire.localized_name = "Fire";
                fire.type = ActionType::Float;
                (void)builder.add_action(set, fire);
            };
            auto created = VrRuntime::create(std::move(desc));
            if (!created) return false;
            vr = std::move(*created);
            return true;
        }

        /// Runs updates (advancing time) until the runtime reports Running, with the headset reporting READY when asked to start.
        bool settle(int max_updates = 20) {
            for (int i = 0; i < max_updates; ++i) {
                now += 3 * second;
                if (vr->state() == VrState::Starting && g.events.empty()) {
                    g.push_state(XR_SESSION_STATE_IDLE);
                    g.push_state(XR_SESSION_STATE_READY);
                }
                auto update = vr->update(now);
                if (!update) return false;
                if (vr->state() == VrState::Running) return true;
            }
            return vr->state() == VrState::Running;
        }
    };

    void fake_offers_everything() {
        g.offered_extensions = {"XR_FAKE_graphics"};
        for (const ExtensionInfo &info : known_extensions()) {
            if (info.category != ExtensionCategory::Graphics) g.offered_extensions.emplace_back(info.name);
        }
    }

    VrSettings on() {
        VrSettings settings;
        settings.enabled = true;
        settings.application_name = "XRVrRuntimeTest";
        return settings;
    }

    /// One frame through the real API; returns the frame (nullopt when VR is not running).
    std::optional<VrFrame> frame(Setup &setup, bool end = true) {
        auto begun = setup.vr->begin_frame();
        if (!begun || !*begun) return std::nullopt;
        std::optional<VrFrame> out = **begun;
        if (end) check(setup.vr->end_frame().has_value(), "a frame ends");
        return out;
    }

} // namespace

int main() {
    // ---- off until asked; on with nothing there waits instead of failing ----
    {
        g.reset();
        fake_offers_everything();
        runtime_up = true;
        Setup setup;
        check(setup.create(), "the runtime is created");
        check(setup.vr->state() == VrState::Off && !frame(setup).has_value(), "VR starts off, and frames are simply absent (not an error)");
        check(!VrRuntime::create(VrRuntimeDesc{}).has_value(), "a runtime needs a graphics host");

        g.hmd_present = false;
        auto report = setup.vr->set_settings(on());
        check(report && report->mode == ApplyMode::InPlace, "turning VR on with no headset is accepted");
        check(setup.vr->state() == VrState::WaitingForRuntime && setup.vr->status().find("no headset") != std::string::npos, "it waits and says why in words");
        check(setup.host.attaches == 0, "the engine's device is not touched until there is a headset to place it for");

        // The headset is plugged in: found at the next retry, no restart, no call from the app.
        g.hmd_present = true;
        check(setup.settle(), "when the headset appears VR starts by itself");
        check(setup.host.attaches == 1 && setup.vr->sessions_created() == 1 && setup.vr->status().empty(), "the device was placed once and a session created");

        // And the runtime itself coming and going.
        runtime_up = false;
        auto down = setup.vr->set_settings([&] { VrSettings s = on(); s.application_name = "renamed"; return s; }());
        check(down && down->mode == ApplyMode::Rebuilt, "a change that needs a new instance rebuilds it");
        check(setup.vr->state() == VrState::WaitingForRuntime && setup.vr->status().find("RUNTIME_UNAVAILABLE") != std::string::npos || setup.vr->status().find("xrCreateInstance") != std::string::npos,
              "with the runtime gone the rebuild waits and names the failing call");
        check(setup.host.detaches >= 1, "the engine's device was given back while there was no runtime");
        runtime_up = true;
        check(setup.settle(), "the runtime coming back is enough for VR to return");
    }

    // ---- a failing device placement is a wait, not a crash ----
    {
        g.reset();
        fake_offers_everything();
        runtime_up = true;
        Setup setup;
        check(setup.create(), "created");
        setup.host.fail_attach = true;
        check(setup.vr->set_settings(on()).has_value() && setup.vr->state() == VrState::WaitingForRuntime &&
                  setup.vr->status().find("graphics device could not be prepared") != std::string::npos,
              "a device that cannot be placed leaves VR waiting with the reason");
        setup.host.fail_attach = false;
        check(setup.settle(), "and it recovers when the device can be placed");
    }

    // ---- the frame API ----
    {
        g.reset();
        fake_offers_everything();
        runtime_up = true;
        Setup setup;
        check(setup.create() && setup.vr->set_settings(on()).has_value() && setup.settle(), "VR is running");
        auto first = frame(setup);
        check(first && first->should_render && first->views.views.count == 2, "a frame has two located views");
        if (first) {
            check(first->color_image >= 0xA000 && first->width == 1832 && first->height == 1920 && first->array_layers == 2, "colour image, size and layers come from the swapchain");
            check(first->depth_image != 0 && first->depth_format == 37, "depth is submitted where the runtime allows it");
            check(g.last_layer_count == 1 && g.x.layers.size() == 1 && g.x.layers[0].type == XR_TYPE_COMPOSITION_LAYER_PROJECTION && g.x.layers[0].views == 2 && g.x.layers[0].depth,
                  "the frame submitted one projection layer with two views and depth");
            check(g.last_view_array_index.size() == 2 && g.last_view_array_index[0] == 0 && g.last_view_array_index[1] == 1, "the eyes are array layers 0 and 1 of the one swapchain");
        }
        auto twice = setup.vr->begin_frame();
        check(twice && twice->has_value() && !setup.vr->begin_frame().has_value(), "begin twice without end is a Contract error");
        (void)setup.vr->end_frame();

        // Not visible: skip rendering, still end the frame, submit nothing.
        g.should_render = false;
        auto idle = setup.vr->begin_frame();
        check(idle && idle->has_value() && !(*idle)->should_render, "an invisible headset says to skip rendering");
        check(setup.vr->end_frame().has_value() && g.last_layer_count == 0, "and the frame still ends, with no layers");
        g.should_render = true;

        // Tracking lost: not rendered from stale poses.
        g.view_state_flags = 0;
        auto lost = setup.vr->begin_frame();
        check(lost && lost->has_value() && !(*lost)->should_render, "views with no valid orientation are not rendered from");
        (void)setup.vr->end_frame();
        g.view_state_flags = XR_VIEW_STATE_ORIENTATION_VALID_BIT | XR_VIEW_STATE_POSITION_VALID_BIT;

        check(!setup.vr->end_frame().has_value(), "ending a frame that was not begun is an error");

        // Extra layers go on top of the projection layer, in order.
        auto with_extras = setup.vr->begin_frame();
        check(with_extras && with_extras->has_value(), "a frame");
        QuadLayer quad;
        quad.space = setup.vr->reference_space();
        SwapchainDesc panel_desc;
        panel_desc.format = 50;
        panel_desc.width = 64;
        panel_desc.height = 64;
        auto panel = setup.vr->session()->create_swapchain(panel_desc);
        check(panel.has_value(), "the application can make its own swapchains from the session");
        if (panel) {
            quad.image = SubImage{&*panel, 0, 0, 0, 64, 64};
            const std::vector<Layer> extras{quad};
            check(setup.vr->end_frame(extras).has_value() && g.x.layers.size() == 2 && g.x.layers[0].type == XR_TYPE_COMPOSITION_LAYER_PROJECTION && g.x.layers[1].type == XR_TYPE_COMPOSITION_LAYER_QUAD,
                  "an extra layer is submitted above the projection layer");
        }

        // Actions: the app's, plus the engine's gaze action, attached once per session.
        check(setup.vr->input() != nullptr && setup.action_declarations == 1, "the application's actions were declared for this session");
        check(g.actions.size() == 2, "the app's action and the engine's gaze action exist (the engine's attach happens before the app's)");
    }

    // ---- gaze joins the service while a session runs, and leaves with it ----
    {
        g.reset();
        fake_offers_everything();
        runtime_up = true;
        Setup setup;
        check(setup.create() && setup.vr->set_settings(on()).has_value() && setup.settle(), "VR is running");
        const auto providers = setup.gaze_service.providers();
        check(providers.size() == 1 && providers[0].kind == Gaze::SourceKind::HeadsetOpenXr && providers[0].priority == Gaze::headset_priority, "the headset's eye tracker is registered at headset priority");
        (void)frame(setup, false);
        g.gaze_flags = XR_SPACE_LOCATION_ORIENTATION_VALID_BIT | XR_SPACE_LOCATION_POSITION_VALID_BIT;
        setup.gaze_service.update(setup.now);
        check(setup.gaze_service.snapshot().available && setup.gaze_service.snapshot().sample.source == Gaze::SourceKind::HeadsetOpenXr, "the service reads the headset's gaze");
        (void)setup.vr->end_frame();

        auto off = setup.vr->set_settings([&] { VrSettings s = on(); s.eye_gaze = false; return s; }());
        check(off && off->mode == ApplyMode::InPlace && setup.gaze_service.providers().empty(), "turning eye gaze off removes it, in place");
        auto again = setup.vr->set_settings(on());
        check(again && again->mode == ApplyMode::InPlace && setup.gaze_service.providers().size() == 1, "and back on");
        check(setup.vr->set_settings([&] { VrSettings s = on(); s.enabled = false; return s; }()).has_value() && setup.gaze_service.providers().empty(), "turning VR off removes the headset's gaze with it");
    }

    // ---- every setting applies live ----
    {
        g.reset();
        fake_offers_everything();
        runtime_up = true;
        Setup setup;
        check(setup.create() && setup.vr->set_settings(on()).has_value() && setup.settle(), "VR is running");
        (void)frame(setup);
        const u32 sessions_at_start = setup.vr->sessions_created();

        struct Case {
            const char *field;
            std::function<void(VrSettings &)> change;
            ApplyMode expected;
        };
        const std::vector<Case> cases{
            {"render_scale", [](VrSettings &s) { s.render_scale = 1.5f; }, ApplyMode::InPlace},
            {"submit_depth", [](VrSettings &s) { s.submit_depth = false; }, ApplyMode::InPlace},
            {"reference_space", [](VrSettings &s) { s.reference_space = ReferenceSpace::LocalFloor; }, ApplyMode::InPlace},
            {"blend_mode", [](VrSettings &s) { s.blend_mode = XR_ENVIRONMENT_BLEND_MODE_ADDITIVE; }, ApplyMode::InPlace},
            {"cpu_level", [](VrSettings &s) { s.cpu_level = PerfLevel::SustainedHigh; }, ApplyMode::InPlace},
            {"gpu_level", [](VrSettings &s) { s.gpu_level = PerfLevel::Boost; }, ApplyMode::InPlace},
            {"foveation", [](VrSettings &s) { s.foveation = VrFoveationMode::Engine; }, ApplyMode::InPlace},
            {"foveation (back to runtime)", [](VrSettings &s) { s.foveation = VrFoveationMode::Runtime; }, ApplyMode::InPlace},
            {"foveation_level", [](VrSettings &s) { s.foveation_level = FoveationLevel::Low; }, ApplyMode::InPlace},
            {"foveation_dynamic", [](VrSettings &s) { s.foveation_dynamic = true; }, ApplyMode::InPlace},
            {"foveation_eye_tracked", [](VrSettings &s) { s.foveation_eye_tracked = false; }, ApplyMode::InPlace},
            {"eye_gaze", [](VrSettings &s) { s.eye_gaze = false; }, ApplyMode::InPlace},
            {"track_left_hand", [](VrSettings &s) { s.track_left_hand = false; }, ApplyMode::InPlace},
            {"track_right_hand", [](VrSettings &s) { s.track_right_hand = false; }, ApplyMode::InPlace},
            {"hand_motion_range", [](VrSettings &s) { s.hand_motion_range = HandMotionRange::ConformingToController; }, ApplyMode::InPlace},
            {"enable_default_extensions", [](VrSettings &s) { s.enable_default_extensions = false; }, ApplyMode::Rebuilt},
            {"disabled_extensions", [](VrSettings &s) { s.enable_default_extensions = true; s.disabled_extensions = {"XR_EXT_hand_tracking"}; }, ApplyMode::Rebuilt},
            {"opt_in_extensions", [](VrSettings &s) { s.opt_in_extensions = {"XR_EXT_debug_utils"}; }, ApplyMode::Rebuilt},
            {"features", [](VrSettings &s) { s.features = {Feature::FrameSynthesis}; }, ApplyMode::Rebuilt},
            {"application_name", [](VrSettings &s) { s.application_name = "another name"; }, ApplyMode::Rebuilt},
        };
        VrSettings current = setup.vr->settings();
        for (const Case &c : cases) {
            c.change(current);
            auto report = setup.vr->set_settings(current);
            const std::string label = std::string("changing ") + c.field;
            check(report.has_value() && report->mode == c.expected, (label + " applies " + (c.expected == ApplyMode::InPlace ? "in place" : "by an internal rebuild")).c_str());
            check(report && !report->changes.empty(), (label + " is described").c_str());
            check(setup.settle(), (label + " leaves VR running by itself").c_str());
            auto rendered = frame(setup);
            check(rendered.has_value() && rendered->should_render, (label + " and frames keep rendering").c_str());
        }
        // An in-place change never creates a session; the rebuilds did.
        check(setup.vr->sessions_created() > sessions_at_start && setup.vr->instances_created() > 1, "the settings that need a new instance got one, internally");
        const u32 instance_after_policy = setup.vr->instances_created();
        const u32 sessions_after_policy = setup.vr->sessions_created();
        VrSettings quiet = setup.vr->settings();
        quiet.render_scale = 0.75f;
        quiet.gpu_level = PerfLevel::SustainedLow;
        check(setup.vr->set_settings(quiet).has_value() && setup.vr->sessions_created() == sessions_after_policy && setup.vr->instances_created() == instance_after_policy,
              "an in-place change creates no session and no instance");

        // The same value again changes nothing.
        auto nothing = setup.vr->set_settings(setup.vr->settings());
        check(nothing && nothing->mode == ApplyMode::NoChange && nothing->changes.empty(), "applying the same settings is a no-op");
        // A malformed value is refused without touching anything.
        VrSettings bad = setup.vr->settings();
        bad.render_scale = 9.0f;
        check(!setup.vr->set_settings(bad) && setup.vr->settings().render_scale == 0.75f && setup.vr->state() == VrState::Running, "an out-of-range value is refused and nothing changes");
    }

    // ---- what those settings did, observed at the runtime ----
    {
        g.reset();
        fake_offers_everything();
        runtime_up = true;
        Setup setup;
        VrSettings settings = on();
        settings.cpu_level = PerfLevel::SustainedLow;
        check(setup.create() && setup.vr->set_settings(settings).has_value() && setup.settle(), "VR is running");
        check(g.x.last_perf_level == XR_PERF_SETTINGS_LEVEL_SUSTAINED_LOW_EXT && g.x.last_perf_domain == XR_PERF_SETTINGS_DOMAIN_CPU_EXT, "performance levels set before start reach the runtime");
        check(g.x.hand_trackers_created == 2, "both hands are tracked");
        auto first = frame(setup);
        check(first && first->hands[0].active && first->hands[1].active && first->hands[0].pinch_distance() > 0.0f, "tracked hands arrive with the frame");
        check(first && first->eye_tracked_foveation && first->eye_tracked_foveation->valid, "the runtime's eye-tracked foveation centres arrive with the frame");
        check(g.density_map_swapchains >= 1 && first && first->density_map.image >= 0xD000, "runtime foveation creates a density-map swapchain and hands over its map");
        check(!g.foveation_profiles.empty() && !g.swapchain_profile.empty(), "a foveation profile exists and is applied to the swapchain");
        check(setup.vr->effective_foveation() == VrFoveationMode::Runtime, "runtime foveation is in effect");

        VrSettings scaled = setup.vr->settings();
        scaled.render_scale = 0.5f;
        check(setup.vr->set_settings(scaled).has_value(), "render scale changes");
        auto smaller = frame(setup);
        check(smaller && smaller->width == 916 && smaller->height == 960, "the swapchain is re-created at the new size before the next frame");

        VrSettings no_hands = setup.vr->settings();
        no_hands.track_left_hand = false;
        (void)setup.vr->set_settings(no_hands);
        auto one_hand = frame(setup);
        check(one_hand && !one_hand->hands[0].active && one_hand->hands[1].active && g.x.hand_trackers_destroyed == 1, "turning a hand off destroys its tracker and the frame shows it inactive");

        const u32 density_swapchains_before = g.density_map_swapchains;
        VrSettings engine_foveation = setup.vr->settings();
        engine_foveation.foveation = VrFoveationMode::Engine;
        (void)setup.vr->set_settings(engine_foveation);
        auto engine_frame = frame(setup);
        check(setup.vr->effective_foveation() == VrFoveationMode::Engine && engine_frame && engine_frame->density_map.image == 0 && g.density_map_swapchains == density_swapchains_before,
              "switching to the engine's foveation drops the runtime's density-map swapchain");

        // Where the runtime has no foveation, "runtime" quietly becomes the engine's own.
        g.reset();
        g.offered_extensions = {"XR_FAKE_graphics"};
        Setup plain;
        VrSettings wants_runtime = on();
        wants_runtime.foveation = VrFoveationMode::Runtime;
        check(plain.create() && plain.vr->set_settings(wants_runtime).has_value() && plain.settle(), "VR runs on a runtime that offers nothing");
        check(plain.vr->effective_foveation() == VrFoveationMode::Engine, "asking for runtime foveation where there is none falls back to the engine's");
        auto bare = frame(plain);
        check(bare && bare->should_render && bare->depth_image == 0, "frames still render, without depth where the runtime has no depth layer");
    }

    // ---- loss, exit, device replacement, and turning off ----
    {
        g.reset();
        fake_offers_everything();
        runtime_up = true;
        Setup setup;
        check(setup.create() && setup.vr->set_settings(on()).has_value() && setup.settle(), "VR is running");
        const u32 instances = setup.vr->instances_created();
        const u32 sessions = setup.vr->sessions_created();

        // The runtime reports the session lost: the instance and session come back by themselves.
        g.push_state(XR_SESSION_STATE_LOSS_PENDING);
        (void)setup.vr->update(setup.now += second);
        (void)setup.vr->update(setup.now += second);
        check(setup.settle() && setup.vr->instances_created() == instances + 1 && setup.vr->sessions_created() == sessions + 1, "a lost session is rebuilt, instance included, with no app involvement");
        check(setup.action_declarations == 2, "the application's actions were declared again for the new session");

        // The device is replaced by something else (a switch, a loss recovery): the old session is dead, a new one is built on the new device.
        const u32 sessions_before_device = setup.vr->sessions_created();
        const int attaches_before = setup.host.attaches;
        ++setup.host.generation;
        (void)setup.vr->update(setup.now += second);
        check(setup.settle() && setup.vr->sessions_created() == sessions_before_device + 1 && setup.host.attaches == attaches_before + 1, "a replaced graphics device rebuilds the session on the new one");
        check(setup.vr->instances_created() == instances + 1, "without needing a new OpenXR instance");

        // The user exits from the runtime's own menu: VR goes off and the app sees it.
        g.push_state(XR_SESSION_STATE_EXITING);
        auto exiting = setup.vr->update(setup.now += second);
        check(exiting && exiting->stopped && setup.vr->state() == VrState::Off && !setup.vr->settings().enabled, "an exit from the runtime turns VR off, visibly in the settings");
        check(!frame(setup).has_value(), "and frames are absent");
        check(setup.vr->set_settings(on()).has_value() && setup.settle(), "turning VR on again just works");

        // Off releases everything.
        const int detaches = setup.host.detaches;
        VrSettings off = on();
        off.enabled = false;
        check(setup.vr->set_settings(off).has_value() && setup.vr->state() == VrState::Off, "VR turns off");
        check(setup.host.detaches == detaches + 1 && !setup.host.attached, "the engine's device is given back");
        check(g.calls.back().find("xrDestroyInstance") != std::string::npos || g.count("xrDestroyInstance") >= 1, "and the OpenXR instance is destroyed");
    }

    // ---- actions as data, spaces, swapchains and layers of the application ----
    {
        g.reset();
        fake_offers_everything();
        runtime_up = true;
        Setup setup;
        check(setup.create(), "created");

        // Mistakes are refused and change nothing.
        ActionDeclaration bad;
        bad.sets.push_back({"play", "Play", 0});
        ActionDeclarationEntry orphan;
        orphan.set = 3;
        orphan.desc.name = "jump";
        bad.actions.push_back(orphan);
        check(!setup.vr->set_actions(bad).has_value() && setup.vr->actions().sets.empty(), "an action naming a set that does not exist is refused");
        ActionDeclaration nameless;
        nameless.sets.push_back({"", "x", 0});
        check(!setup.vr->set_actions(nameless).has_value(), "an action set needs a name");

        ActionDeclaration declaration;
        declaration.sets.push_back({"play", "Play", 0});
        ActionDeclarationEntry jump;
        jump.set = 0;
        jump.desc.name = "jump";
        jump.desc.localized_name = "Jump";
        jump.desc.type = ActionType::Boolean;
        declaration.actions.push_back(jump);
        ProfileDeclaration profile;
        profile.path = "/interaction_profiles/khr/simple_controller";
        profile.bindings.push_back({0, "/user/hand/right/input/select/click"});
        declaration.profiles.push_back(profile);
        check(setup.vr->set_actions(declaration).has_value() && setup.vr->actions().actions.size() == 1, "valid actions are stored");
        check(!setup.vr->action(0).valid(), "and have no ids until a session exists");

        check(setup.vr->set_settings(on()).has_value() && setup.settle(), "VR starts");
        check(setup.vr->action(0).valid() && setup.vr->action_set(0).valid() && !setup.vr->action(1).valid(), "the declared action has an id in the session's input");
        check(setup.vr->input() != nullptr && setup.vr->input()->get_boolean(setup.vr->action(0)).has_value(), "and its state can be read");

        // Spaces and swapchains.
        auto local = setup.vr->create_reference_space(ReferenceSpace::Local);
        check(local && *local != 0 && setup.vr->find_space(*local) != nullptr && setup.vr->find_space(0) != nullptr, "a reference space is created, and 0 is the runtime's own");
        SwapchainDesc desc;
        desc.format = 50;
        desc.width = 64;
        desc.height = 64;
        auto swapchain = setup.vr->create_swapchain(desc);
        check(swapchain && setup.vr->find_swapchain(*swapchain) != nullptr, "a swapchain is created");

        // A layer submitted with the frame; an id that does not exist is an error.
        auto begun = setup.vr->begin_frame();
        check(begun && *begun, "a frame begins");
        UserLayer quad;
        quad.kind = UserLayer::Kind::Quad;
        quad.space = *local;
        quad.swapchain = *swapchain;
        quad.pose.position = {0.0f, 0.0f, -2.0f};
        quad.size = {1.0f, 1.0f};
        UserLayer missing = quad;
        missing.swapchain = 999;
        check(!setup.vr->end_frame_with_layers({}, std::span<const UserLayer>(&missing, 1)).has_value(), "a layer naming a missing swapchain is refused");
        check(setup.vr->end_frame_with_layers({}, std::span<const UserLayer>(&quad, 1)).has_value(), "a quad layer goes out with the frame");
        check(g.count("xrEndFrame") >= 1, "the runtime received the frame");

        // A different declaration rebuilds the session by itself; old ids stop working, the new actions are attached.
        const u32 sessions = setup.vr->sessions_created();
        ActionDeclaration more = declaration;
        ActionDeclarationEntry crouch = jump;
        crouch.desc.name = "crouch";
        crouch.desc.localized_name = "Crouch";
        more.actions.push_back(crouch);
        check(setup.vr->set_actions(more).has_value(), "a new declaration is accepted while running");
        (void)setup.vr->update(setup.now += second);
        check(setup.settle() && setup.vr->sessions_created() == sessions + 1, "the session is rebuilt for it");
        check(setup.vr->action(1).valid(), "the new action exists");
        check(setup.vr->find_space(*local) == nullptr && setup.vr->find_swapchain(*swapchain) == nullptr, "spaces and swapchains of the old session are gone");

        // Render models, a reference space freed by hand, and what the last update said.
        auto models = setup.vr->render_model_ids();
        check(models.has_value(), "render model ids can be asked for");
        auto again = setup.vr->create_reference_space(ReferenceSpace::View);
        check(again.has_value(), "a space in the new session");
        setup.vr->destroy_space(*again);
        check(setup.vr->find_space(*again) == nullptr, "destroying a space forgets it");
        check(setup.vr->session_generation() == setup.vr->sessions_created(), "the generation is the number of sessions built");
    }

    if (failures != 0) {
        std::cerr << failures << " check(s) failed\n";
        return 1;
    }
    std::cout << "XRVrRuntimeTest: ok\n";
    return 0;
}
