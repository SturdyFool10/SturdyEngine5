// The OpenXR action layer and the headset eye tracker, against the fake runtime: capability structs chained only for enabled extensions, declaring and attaching
// actions (once), profiles skipped or refused without failing the rest, action state reads (active, changed, unfocused), action spaces, haptics, the current
// profile, user presence, and the eye gaze provider feeding the same Gaze::Service as a display tracker.

#include "FakeOpenXr.hpp"

#include <Gaze/Gaze.hpp>

#include <glm/gtc/constants.hpp>

#include <algorithm>
#include <iostream>
#include <set>

namespace Gaze = SFT::Gaze;

namespace {

    int failures = 0;

    void check(bool ok, const char *what) {
        if (!ok) {
            std::cerr << "FAILED: " << what << '\n';
            ++failures;
        }
    }

    bool contains(const std::vector<std::string> &haystack, const std::string &needle) { return std::ranges::find(haystack, needle) != haystack.end(); }

    bool contains_text(const std::vector<std::string> &haystack, const std::string &needle) {
        return std::ranges::any_of(haystack, [&](const std::string &s) { return s.find(needle) != std::string::npos; });
    }

    InstanceDesc desc_with(std::vector<std::string> optional) {
        InstanceDesc desc;
        desc.application_name = "XRInputTest";
        desc.required_extensions = {"XR_FAKE_graphics"};
        desc.optional_extensions = std::move(optional);
        return desc;
    }

    /// An instance and a running session, with the gaze extensions offered.
    struct Rig {
        FakeBackend backend;
        Instance instance;
        SystemInfo system;
        ViewConfiguration views;
        Session session;
        Space space;

        bool build(std::vector<std::string> optional = {"XR_EXT_eye_gaze_interaction", "XR_EXT_user_presence"}) {
            auto created = Instance::create(&f_GetInstanceProcAddr, desc_with(std::move(optional)));
            if (!created) {
                std::cerr << "Instance::create: " << created.error().message << '\n';
                return false;
            }
            instance = std::move(*created);
            auto hmd = instance.get_head_mounted_system();
            if (!hmd) {
                return false;
            }
            system = *hmd;
            auto configuration = instance.get_view_configuration(system.id);
            if (!configuration) {
                return false;
            }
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
    };

    void fake_offers_gaze() { g.offered_extensions = {"XR_FAKE_graphics", "XR_EXT_eye_gaze_interaction", "XR_EXT_user_presence", "XR_EXT_hand_tracking"}; }

} // namespace

int main() {
    // ---- the recommended extension list ----
    {
        const auto recommended = recommended_optional_extensions();
        check(contains(recommended, "XR_EXT_eye_gaze_interaction") && contains(recommended, "XR_EXT_user_presence") && contains(recommended, "XR_EXT_hand_tracking"),
              "the Khronos/EXT gaze, presence and hand extensions are recommended");
        check(contains(recommended, "XR_META_foveation_eye_tracked") && contains(recommended, "XR_FB_foveation") && contains(recommended, "XR_VARJO_foveated_rendering") &&
                  contains(recommended, "XR_ANDROID_eye_tracking") && contains(recommended, "XR_FB_eye_tracking_social"),
              "the vendor eye-tracking and foveation extensions are recommended too");
        check(std::set<std::string>(recommended.begin(), recommended.end()).size() == recommended.size(), "the list has no duplicates");
        check(recommended.front() == "XR_EXT_eye_gaze_interaction", "multi-vendor extensions come first");
    }

    // ---- capability structs are chained only for enabled extensions, and 'enabled' is not 'supported' ----
    {
        g.reset();
        fake_offers_gaze();
        Rig rig;
        check(rig.build(), "rig builds with both extensions");
        check(rig.system.eye_gaze_interaction && rig.system.user_presence, "the headset reports gaze interaction and user presence");
        const auto chained = [](XrStructureType type) { return std::ranges::find(g.chained_system_structs, type) != g.chained_system_structs.end(); };
        check(chained(XR_TYPE_SYSTEM_EYE_GAZE_INTERACTION_PROPERTIES_EXT) && chained(XR_TYPE_SYSTEM_USER_PRESENCE_PROPERTIES_EXT),
              "both gaze and presence capability structs were chained to the system properties query (hand tracking, on by default, is chained too)");
        check(!chained(XR_TYPE_SYSTEM_HAPTIC_PARAMETRIC_PROPERTIES_EXT), "a capability struct for an extension the runtime did not offer is not chained");

        g.reset();
        fake_offers_gaze();
        g.eye_gaze_supported = false;
        Rig honest;
        check(honest.build(), "rig builds");
        check(honest.instance.has_extension("XR_EXT_eye_gaze_interaction") && !honest.system.eye_gaze_interaction,
              "an enabled extension on a headset without eye tracking is not reported as supported");

        g.reset();
        Rig plain; // the default fake offers neither gaze extension (only hand tracking)
        check(plain.build(), "rig builds without the gaze extensions");
        check(!plain.system.eye_gaze_interaction && !plain.system.user_presence, "with the gaze extensions absent nothing is claimed");
        check(std::ranges::find(g.chained_system_structs, XR_TYPE_SYSTEM_EYE_GAZE_INTERACTION_PROPERTIES_EXT) == g.chained_system_structs.end() &&
                  std::ranges::find(g.chained_system_structs, XR_TYPE_SYSTEM_USER_PRESENCE_PROPERTIES_EXT) == g.chained_system_structs.end(),
              "and their capability structs are not chained");
    }

    // ---- declaring and attaching actions ----
    {
        g.reset();
        fake_offers_gaze();
        Rig rig;
        check(rig.build(), "rig builds");

        InputBuilder builder;
        const ActionSetId gameplay = builder.add_action_set("gameplay", "Gameplay", 0);
        const ActionSetId menu = builder.add_action_set("menu", "Menu", 5);
        ActionDesc trigger;
        trigger.name = "trigger";
        trigger.localized_name = "Trigger";
        trigger.type = ActionType::Float;
        trigger.subaction_paths = {"/user/hand/left", "/user/hand/right"};
        const ActionId trigger_action = builder.add_action(gameplay, trigger);
        ActionDesc jump;
        jump.name = "jump";
        jump.localized_name = "Jump";
        jump.type = ActionType::Boolean;
        const ActionId jump_action = builder.add_action(gameplay, jump);
        ActionDesc stick;
        stick.name = "move";
        stick.localized_name = "Move";
        stick.type = ActionType::Vector2;
        const ActionId stick_action = builder.add_action(gameplay, stick);
        ActionDesc grip;
        grip.name = "grip-pose";
        grip.localized_name = "Grip";
        grip.type = ActionType::Pose;
        grip.subaction_paths = {"/user/hand/left"};
        const ActionId grip_action = builder.add_action(gameplay, grip);
        ActionDesc buzz;
        buzz.name = "buzz";
        buzz.localized_name = "Buzz";
        buzz.type = ActionType::Haptic;
        buzz.subaction_paths = {"/user/hand/left", "/user/hand/right"};
        const ActionId buzz_action = builder.add_action(menu, buzz);
        check(!builder.add_action(ActionSetId{99}, jump).valid(), "an action in an unknown set is refused");
        check(builder.action_set_count() == 2 && builder.action_count() == 5, "the builder counts what it was given");

        InteractionProfile simple;
        simple.path = "/interaction_profiles/khr/simple_controller";
        simple.bindings = {{jump_action, "/user/hand/right/input/select/click"}, {buzz_action, "/user/hand/right/output/haptic"}};
        builder.add_profile(simple);
        InteractionProfile more;
        more.path = "/interaction_profiles/khr/simple_controller"; // merged with the first
        more.bindings = {{grip_action, "/user/hand/left/input/grip/pose"}};
        builder.add_profile(more);
        InteractionProfile vendor;
        vendor.path = "/interaction_profiles/valve/frame_controller";
        vendor.required_extension = "XR_VALVE_frame_controller_interaction"; // not offered by the fake
        vendor.bindings = {{jump_action, "/user/hand/right/input/a/click"}};
        builder.add_profile(vendor);
        InteractionProfile refused;
        refused.path = "/interaction_profiles/oculus/touch_controller";
        refused.bindings = {{trigger_action, "/user/hand/left/input/trigger/value"}, {stick_action, "/user/hand/left/input/thumbstick"}};
        builder.add_profile(refused);
        g.rejected_profiles = {"/interaction_profiles/oculus/touch_controller"};

        AttachReport report;
        auto attached = builder.attach(rig.instance, rig.session, &report);
        check(attached.has_value(), "attach succeeds even though one profile is skipped and one refused");
        check(g.action_set_names.size() == 2 && g.actions.size() == 5, "every declared set and action was created");
        check(g.attached, "the sets were attached to the session");
        check(contains(report.accepted_profiles, "/interaction_profiles/khr/simple_controller") && report.accepted_profiles.size() == 1, "only the accepted profile is reported accepted");
        check(contains_text(report.skipped_profiles, "valve/frame_controller") && contains_text(report.skipped_profiles, "XR_VALVE_frame_controller_interaction"),
              "a profile whose extension is not enabled is skipped with the reason");
        check(contains_text(report.skipped_profiles, "oculus/touch_controller"), "a profile the runtime refuses is skipped and reported");
        check(g.count("xrSuggestInteractionProfileBindings(/interaction_profiles/valve/frame_controller)") == 0, "a skipped profile never reaches the runtime");
        const auto &bindings = g.profile_bindings["/interaction_profiles/khr/simple_controller"];
        check(bindings.size() == 3, "bindings of a profile declared twice are merged into one suggestion");

        check(attached.has_value() && attached->valid(), "the input is valid");
        if (attached) {
            Input input = std::move(*attached);

            // Unfocused: syncing is fine, actions read inactive.
            g.session_focused = false;
            check(input.sync().has_value(), "syncing an unfocused session is not an error (XR_SESSION_NOT_FOCUSED is a success code)");
            auto idle = input.get_boolean(jump_action);
            check(idle && !idle->active, "an unfocused session's actions read inactive");
            g.session_focused = true;

            g.values["jump"] = Fake::ActionValue{true, true, 0.0f, 0.0f, 0.0f, true};
            g.values["trigger"] = Fake::ActionValue{true, false, 0.75f, 0.0f, 0.0f, false};
            g.values["move"] = Fake::ActionValue{true, false, 0.0f, -0.5f, 0.25f, true};
            g.values["grip-pose"] = Fake::ActionValue{false, false, 0.0f, 0.0f, 0.0f, false};
            check(input.sync().has_value() && g.synced_sets.size() == 2, "sync with no list activates every set");
            const ActionSetId only_menu[] = {menu};
            check(input.sync(only_menu).has_value() && g.synced_sets.size() == 1 && g.synced_sets[0] == "menu", "sync with a list activates only those sets");

            auto jumped = input.get_boolean(jump_action);
            check(jumped && jumped->active && jumped->value && jumped->changed, "a pressed boolean reads active, true and changed");
            auto pulled = input.get_float(trigger_action, "/user/hand/left");
            check(pulled && pulled->active && std::fabs(pulled->value - 0.75f) < 1e-6f, "a float action reads its value (with a subaction path)");
            auto moved = input.get_vector2(stick_action);
            check(moved && moved->active && std::fabs(moved->value.x + 0.5f) < 1e-6f && std::fabs(moved->value.y - 0.25f) < 1e-6f && moved->changed, "a vector2 action reads both axes");
            auto pose = input.pose_active(grip_action, "/user/hand/left");
            check(pose && !*pose, "a pose action with no tracked source reads inactive");
            check(!input.get_boolean(ActionId{77}) && input.get_boolean(ActionId{77}).error().kind == ErrorKind::Contract, "an unknown action is a Contract error");

            auto grip_space = input.create_action_space(grip_action, "/user/hand/left");
            check(grip_space.has_value() && grip_space->valid(), "a pose action's space is created");
            auto bad_space = input.create_action_space(jump_action);
            check(!bad_space && bad_space.error().result == XR_ERROR_ACTION_TYPE_MISMATCH, "a space for a non-pose action is the runtime's type-mismatch error");

            check(input.vibrate(buzz_action, "/user/hand/right", 50'000'000, 160.0f, 1.5f).has_value(), "a haptic pulse is sent");
            check(!g.haptic_calls.empty() && g.haptic_calls.back().find(":1.0") != std::string::npos && g.haptic_calls.back().find("/user/hand/right") != std::string::npos,
                  "the amplitude is clamped to 1 and the hand is passed through");
            check(input.stop_vibration(buzz_action).has_value() && g.haptic_calls.back() == "stop:buzz", "vibration can be stopped");

            auto none = input.current_profile("/user/hand/left");
            check(none && none->empty(), "with no controller the current profile is empty");
            g.current_profile["/user/hand/left"] = "/interaction_profiles/khr/simple_controller";
            auto current = input.current_profile("/user/hand/left");
            check(current && *current == "/interaction_profiles/khr/simple_controller", "the current profile's path is read back");
            check(!input.current_profile("not a path") && input.current_profile("not a path").error().kind == ErrorKind::Contract, "an invalid user path is a Contract error");

            // A second attach of the same declaration to the same session cannot work: OpenXR attaches once.
            auto second = builder.attach(rig.instance, rig.session);
            check(!second, "a session accepts its action sets only once");
        }
        check(g.actions.empty() && g.action_set_names.empty(), "destroying the input destroys its actions, then its sets");
        check(g.index_of("xrDestroyAction") < g.index_of("xrDestroyActionSet"), "actions are destroyed before their sets");
    }

    // ---- the headset eye tracker ----
    {
        g.reset();
        fake_offers_gaze();
        Rig rig;
        check(rig.build(), "rig builds");

        InputBuilder builder;
        const EyeGazeActions gaze_actions = declare_eye_gaze(builder);
        check(gaze_actions.declared(), "the gaze action is declared");
        AttachReport report;
        auto attached = builder.attach(rig.instance, rig.session, &report);
        check(attached.has_value(), "the gaze action attaches");
        const auto &bound = g.profile_bindings["/interaction_profiles/ext/eye_gaze_interaction"];
        check(bound.size() == 1 && bound[0].first == "gaze" && bound[0].second == "/user/eyes_ext/input/gaze_ext/pose", "the gaze pose is bound to the eye tracker's gaze_ext/pose path");
        if (attached) {
            Input input = std::move(*attached);
            OpenXrGazeProvider provider(input, gaze_actions, rig.space, rig.system.eye_gaze_interaction);
            check(provider.kind() == Gaze::SourceKind::HeadsetOpenXr && provider.capabilities().origin_3d && !provider.capabilities().per_eye, "the provider describes itself as a headset source with a 3D origin");
            check(provider.status() == Gaze::ProviderStatus::Stopped, "a provider is stopped until started");
            provider.start();
            check(provider.status() == Gaze::ProviderStatus::Running, "starting creates the gaze space");
            check(g.count("xrCreateActionSpace") == 1, "one action space is created for the gaze");

            std::vector<Gaze::GazeSample> samples;
            provider.poll(1000, samples);
            check(samples.empty(), "without a frame time nothing is located");

            // Looking 30 degrees to the left of straight ahead, from a point 1.6 m up.
            const f32 half = glm::radians(30.0f) * 0.5f;
            g.gaze_pose = XrPosef{XrQuaternionf{0.0f, std::sin(half), 0.0f, std::cos(half)}, XrVector3f{0.0f, 1.6f, 0.05f}};
            g.gaze_sample_time = 123456789;
            provider.set_frame_time(5'000'000);
            provider.poll(2000, samples);
            check(samples.size() == 1 && samples[0].valid && samples[0].combined.valid, "a located gaze becomes a valid sample");
            if (!samples.empty()) {
                const Gaze::GazeSample &sample = samples[0];
                check(sample.source == Gaze::SourceKind::HeadsetOpenXr && sample.space == Gaze::Space::Tracking, "it is a headset sample in tracking space");
                const glm::vec3 expected(-std::sin(glm::radians(30.0f)), 0.0f, -std::cos(glm::radians(30.0f)));
                check(glm::length(sample.combined.direction - expected) < 1e-4f, "the direction is the pose's -Z axis, 30 degrees to the left");
                check(std::fabs(sample.combined.origin.y - 1.6f) < 1e-6f && std::fabs(sample.combined.origin.z - 0.05f) < 1e-6f, "the origin is the pose's position");
                check(sample.timestamp_ns == 2000, "the sample is stamped with the engine time it was polled at");
            }
            check(g.eye_gaze_time_chained >= 1 && provider.last_sample_time() == 123456789, "the sample time is requested and kept (XrEyeGazeSampleTimeEXT)");

            samples.clear();
            provider.poll(2100, samples);
            check(samples.empty(), "a second poll for the same frame repeats nothing");
            provider.set_frame_time(16'000'000);
            provider.poll(3000, samples);
            check(samples.size() == 1, "a new frame time yields a new sample");

            // The eyes are not tracked (headset off, user absent, not calibrated): an invalid sample, not a stale one.
            samples.clear();
            g.values["gaze"] = Fake::ActionValue{false, false, 0.0f, 0.0f, 0.0f, false};
            provider.set_frame_time(27'000'000);
            provider.poll(4000, samples);
            check(samples.size() == 1 && !samples[0].valid, "an inactive gaze action yields an invalid sample");
            g.values["gaze"] = Fake::ActionValue{};

            // Located but with no valid orientation.
            samples.clear();
            g.gaze_flags = 0;
            provider.set_frame_time(38'000'000);
            provider.poll(5000, samples);
            check(samples.size() == 1 && !samples[0].valid, "a gaze located without a valid orientation is invalid");
            g.gaze_flags = XR_SPACE_LOCATION_ORIENTATION_VALID_BIT;
            samples.clear();
            provider.set_frame_time(49'000'000);
            provider.poll(6000, samples);
            check(samples.size() == 1 && samples[0].valid && samples[0].confidence < 1.0f && samples[0].combined.origin == glm::vec3(0.0f),
                  "a valid but untracked orientation is usable at reduced confidence, with no origin when position is invalid");

            provider.stop();
            check(provider.status() == Gaze::ProviderStatus::Stopped, "stopping releases the gaze space");
        }
    }

    // ---- a headset without eye tracking leaves the provider unavailable ----
    {
        g.reset();
        fake_offers_gaze();
        g.eye_gaze_supported = false;
        Rig rig;
        check(rig.build(), "rig builds");
        InputBuilder builder;
        const EyeGazeActions gaze_actions = declare_eye_gaze(builder);
        auto attached = builder.attach(rig.instance, rig.session);
        check(attached.has_value(), "attach works on a headset without eye tracking");
        if (attached) {
            Input input = std::move(*attached);
            OpenXrGazeProvider provider(input, gaze_actions, rig.space, rig.system.eye_gaze_interaction);
            provider.start();
            check(provider.status() == Gaze::ProviderStatus::Unavailable, "the provider reports Unavailable when the runtime says there is no usable eye tracking");
            std::vector<Gaze::GazeSample> samples;
            provider.set_frame_time(1);
            provider.poll(1, samples);
            check(samples.empty() && g.count("xrCreateActionSpace") == 0, "an unavailable provider creates nothing and produces nothing");
        }

        // The extension is not even offered: the gaze profile is skipped, nothing is suggested, the rest of the declaration still attaches.
        g.reset();
        Rig bare;
        check(bare.build({}), "rig builds with no optional extensions");
        InputBuilder bare_builder;
        (void)declare_eye_gaze(bare_builder);
        AttachReport bare_report;
        auto bare_attached = bare_builder.attach(bare.instance, bare.session, &bare_report);
        check(bare_attached.has_value() && contains_text(bare_report.skipped_profiles, "eye_gaze_interaction"), "without the extension the gaze profile is skipped and attach still succeeds");
        check(g.suggested_profiles.empty(), "nothing is suggested to a runtime that cannot accept it");
    }

    // ---- headset gaze and a display tracker behind one service ----
    {
        g.reset();
        fake_offers_gaze();
        Rig rig;
        check(rig.build(), "rig builds");
        InputBuilder builder;
        const EyeGazeActions gaze_actions = declare_eye_gaze(builder);
        auto attached = builder.attach(rig.instance, rig.session);
        check(attached.has_value(), "gaze attaches");
        if (attached) {
            Input input = std::move(*attached);
            auto headset = std::make_shared<OpenXrGazeProvider>(input, gaze_actions, rig.space, rig.system.eye_gaze_interaction);
            Gaze::Capabilities display_caps;
            display_caps.screen_point = true;
            auto display = std::make_shared<Gaze::PushProvider>("Display tracker", Gaze::SourceKind::Display, display_caps);

            Gaze::ServiceConfig config;
            config.smooth = false;
            Gaze::Service service(config);
            const Gaze::ProviderId headset_id = service.add_provider(headset, 20);
            const Gaze::ProviderId display_id = service.add_provider(display, 10);

            g.gaze_flags = XR_SPACE_LOCATION_ORIENTATION_VALID_BIT | XR_SPACE_LOCATION_POSITION_VALID_BIT;
            g.gaze_pose = XrPosef{XrQuaternionf{0, 0, 0, 1}, XrVector3f{0, 1.6f, 0}};
            Gaze::GazeSample screen;
            screen.space = Gaze::Space::Screen;
            screen.valid = true;
            screen.has_screen_point = true;
            screen.screen_point = {0.5f, 0.5f};

            i64 now = 1'000'000'000;
            headset->set_frame_time(10'000'000);
            screen.timestamp_ns = now;
            display->submit(screen);
            service.update(now);
            check(service.snapshot().active == headset_id && service.snapshot().sample.source == Gaze::SourceKind::HeadsetOpenXr,
                  "with the headset tracking the eyes, the headset is the active gaze source");

            // The user takes the headset off: the eyes stop being tracked and the display tracker takes over.
            now += 20'000'000;
            g.values["gaze"] = Fake::ActionValue{false, false, 0.0f, 0.0f, 0.0f, false};
            headset->set_frame_time(21'000'000);
            screen.timestamp_ns = now;
            display->submit(screen);
            service.update(now);
            check(service.snapshot().active == display_id && service.snapshot().sample.has_screen_point, "when the headset loses the eyes, gaze falls back to the display tracker");

            // And back.
            now += 20'000'000;
            g.values.erase("gaze");
            headset->set_frame_time(32'000'000);
            screen.timestamp_ns = now;
            display->submit(screen);
            service.update(now);
            check(service.snapshot().active == headset_id, "when the headset finds the eyes again it resumes as the active source");
        }
    }

    // ---- user presence and profile-change events ----
    {
        g.reset();
        fake_offers_gaze();
        Rig rig;
        check(rig.build(), "rig builds");
        XrEventDataUserPresenceChangedEXT presence{XR_TYPE_EVENT_DATA_USER_PRESENCE_CHANGED_EXT};
        presence.isUserPresent = XR_FALSE;
        XrEventDataBuffer buffer{XR_TYPE_EVENT_DATA_BUFFER};
        std::memcpy(&buffer, &presence, sizeof(presence));
        g.events.push_back(buffer);
        auto removed = rig.session.update();
        check(removed && removed->user_present_changed && !removed->user_present, "taking the headset off is reported as user presence lost");
        presence.isUserPresent = XR_TRUE;
        std::memcpy(&buffer, &presence, sizeof(presence));
        g.events.push_back(buffer);
        auto worn = rig.session.update();
        check(worn && worn->user_present_changed && worn->user_present, "putting it back on is reported as user present");

        XrEventDataInteractionProfileChanged changed{XR_TYPE_EVENT_DATA_INTERACTION_PROFILE_CHANGED};
        XrEventDataBuffer profile_buffer{XR_TYPE_EVENT_DATA_BUFFER};
        std::memcpy(&profile_buffer, &changed, sizeof(changed));
        g.events.push_back(profile_buffer);
        auto profile = rig.session.update();
        check(profile && profile->interaction_profile_changed && !profile->user_present_changed, "a controller change is reported separately from presence");
    }

    if (failures != 0) {
        std::cerr << failures << " check(s) failed\n";
        return 1;
    }
    std::cout << "XRInputTest: ok\n";
    return 0;
}
