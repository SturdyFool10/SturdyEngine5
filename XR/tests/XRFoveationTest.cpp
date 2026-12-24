// Runtime-driven foveation (the Steam Frame / Quest path): capability detection from the enabled extensions and the headset, profile creation with the level and
// eye-tracked structures chained the way the extensions define, applying and clearing a profile on a swapchain, density-map swapchain creation, the eye-tracked
// centres, the Valve controller profile constants, and teardown. Against the fake runtime; real behaviour on a Steam Frame is unverified.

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

    InstanceDesc desc_with(std::vector<std::string> optional) {
        InstanceDesc desc;
        desc.application_name = "XRFoveationTest";
        desc.required_extensions = {"XR_FAKE_graphics"};
        desc.optional_extensions = std::move(optional);
        return desc;
    }

    void fake_offers_foveation() {
        g.offered_extensions = {"XR_FAKE_graphics", "XR_FB_foveation", "XR_FB_foveation_configuration", "XR_FB_swapchain_update_state", "XR_FB_foveation_vulkan",
                                "XR_META_foveation_eye_tracked"};
    }

    struct Rig {
        FakeBackend backend;
        Instance instance;
        SystemInfo system;
        ViewConfiguration views;
        Session session;

        bool build(std::vector<std::string> optional) {
            auto created = Instance::create(&f_GetInstanceProcAddr, desc_with(std::move(optional)));
            if (!created) {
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
            return true;
        }
    };

} // namespace

int main() {
    const std::vector<std::string> all = {"XR_FB_foveation", "XR_FB_foveation_configuration", "XR_FB_swapchain_update_state", "XR_FB_foveation_vulkan",
                                          "XR_META_foveation_eye_tracked"};

    // ---- what the runtime offers ----
    {
        g.reset();
        fake_offers_foveation();
        Rig rig;
        check(rig.build(all), "rig builds with the foveation extensions");
        const RuntimeFoveationSupport support = runtime_foveation_support(rig.instance, rig.system);
        check(support.profiles_usable() && support.vulkan && support.eye_tracked_extension && support.eye_tracked, "everything is detected, including the headset's eye-tracked capability");
        check(rig.system.foveation_eye_tracked, "the capability struct was chained and read");

        g.reset();
        fake_offers_foveation();
        g.foveation_eye_tracked_supported = false;
        Rig no_eyes;
        check(no_eyes.build(all), "rig builds on a headset without eye tracking");
        const RuntimeFoveationSupport fixed_only = runtime_foveation_support(no_eyes.instance, no_eyes.system);
        check(fixed_only.profiles_usable() && fixed_only.eye_tracked_extension && !fixed_only.eye_tracked, "the extension without hardware support is not claimed as eye-tracked");

        g.reset();
        g.offered_extensions = {"XR_FAKE_graphics", "XR_FB_foveation"};
        Rig partial;
        check(partial.build(all), "rig builds with only XR_FB_foveation");
        check(!runtime_foveation_support(partial.instance, partial.system).profiles_usable(), "profiles need the configuration and swapchain-update extensions too");
        auto refused = RuntimeFoveation::create(partial.instance, partial.session, partial.system);
        check(!refused && refused.error().kind == ErrorKind::Unsupported && refused.error().message.cpp_string_view().find("XR_FB_foveation_configuration") != std::string::npos,
              "creating without the full set is Unsupported and names what is needed");
    }

    // ---- profiles, swapchains, eye-tracked state ----
    {
        g.reset();
        fake_offers_foveation();
        Rig rig;
        check(rig.build(all), "rig builds");
        g.push_state(XR_SESSION_STATE_IDLE);
        g.push_state(XR_SESSION_STATE_READY);
        check(rig.session.update().has_value(), "session starts");

        auto foveation = RuntimeFoveation::create(rig.instance, rig.session, rig.system);
        check(foveation.has_value(), "runtime foveation is created");
        if (foveation) {
            // A dynamic, eye-tracked, high-level profile: the level structure carries level, offset and dynamic; the eye-tracked one rides on it.
            FoveationProfileDesc wanted;
            wanted.level = FoveationLevel::Medium;
            wanted.vertical_offset = -0.25f;
            wanted.dynamic = true;
            wanted.eye_tracked = true;
            auto profile = foveation->create_profile(wanted);
            check(profile && profile->valid(), "a profile is created");
            check(g.foveation_profiles.size() == 1, "one profile reached the runtime");
            if (!g.foveation_profiles.empty()) {
                const Fake::FoveationProfileSeen &seen = g.foveation_profiles.begin()->second;
                check(seen.level == XR_FOVEATION_LEVEL_MEDIUM_FB && std::fabs(seen.vertical_offset + 0.25f) < 1e-6f && seen.dynamic && seen.eye_tracked_chained,
                      "level, vertical offset, dynamic and the eye-tracked structure are all chained");
            }

            // A fixed profile has no eye-tracked structure.
            FoveationProfileDesc fixed;
            fixed.level = FoveationLevel::Low;
            auto fixed_profile = foveation->create_profile(fixed);
            check(fixed_profile && g.foveation_profiles.size() == 2, "a second profile is created");
            bool saw_plain = false;
            for (const auto &[handle, seen] : g.foveation_profiles) {
                saw_plain = saw_plain || (seen.level == XR_FOVEATION_LEVEL_LOW_FB && !seen.eye_tracked_chained && !seen.dynamic);
            }
            check(saw_plain, "a fixed profile carries no eye-tracked structure");

            // Swapchains that can carry the profile are created with the density-map flag; others are not.
            SwapchainDesc desc;
            desc.format = 50;
            desc.width = 64;
            desc.height = 64;
            desc.foveation_density_map = true;
            auto swapchain = rig.session.create_swapchain(desc);
            check(swapchain.has_value() && g.swapchain_created_with_density_map, "a foveated swapchain is created with the fragment-density-map flag chained");
            SwapchainDesc plain = desc;
            plain.foveation_density_map = false;
            auto plain_swapchain = rig.session.create_swapchain(plain);
            check(plain_swapchain.has_value() && !g.swapchain_created_with_density_map, "an ordinary swapchain has no foveation structure");

            check(swapchain && swapchain->density_maps().size() == swapchain->images().size() && swapchain->density_maps()[1].image == 0xD001 &&
                      swapchain->density_maps()[1].width == 32 && swapchain->density_maps()[1].height == 24,
                  "each image of a foveated swapchain comes with the runtime's density map (read from the chained structure)");
            check(plain_swapchain && plain_swapchain->density_maps().empty(), "an ordinary swapchain has none");

            if (swapchain && profile) {
                check(foveation->apply(*swapchain, *profile).has_value(), "a profile is applied to the swapchain");
                check(g.swapchain_profile.size() == 1 && g.swapchain_profile.begin()->second != 0, "the runtime saw the profile on the swapchain");
                check(foveation->apply(*swapchain, FoveationProfileId{}).has_value() && g.swapchain_profile.begin()->second == 0, "an invalid id clears foveation");
                check(!foveation->apply(*swapchain, FoveationProfileId{99}) && foveation->apply(*swapchain, FoveationProfileId{99}).error().kind == ErrorKind::Contract,
                      "a profile that is not this object's is a Contract error");
            }

            // Eye-tracked state: the runtime's per-eye centres.
            auto state = foveation->eye_tracked_state();
            check(state && state->valid && std::fabs(state->centers[0].x + 0.25f) < 1e-6f && std::fabs(state->centers[1].x - 0.25f) < 1e-6f, "the per-eye foveation centres are read");
            g.eye_tracked_state_flags = 0;
            auto lost = foveation->eye_tracked_state();
            check(lost && !lost->valid, "centres the runtime marks invalid are reported invalid");

            // Eye tracking required but missing.
            g.foveation_eye_tracked_supported = false;
            Rig bare;
            // (a second rig on a headset without eye tracking)
            g.reset();
            fake_offers_foveation();
            g.foveation_eye_tracked_supported = false;
            Rig no_eyes;
            check(no_eyes.build(all), "second rig builds");
            auto no_eye_foveation = RuntimeFoveation::create(no_eyes.instance, no_eyes.session, no_eyes.system);
            check(no_eye_foveation.has_value(), "runtime foveation works without eye tracking");
            if (no_eye_foveation) {
                FoveationProfileDesc strict = wanted;
                strict.require_eye_tracking = true;
                auto refused_profile = no_eye_foveation->create_profile(strict);
                check(!refused_profile && refused_profile.error().kind == ErrorKind::Unsupported, "requiring eye tracking where it is absent is Unsupported");
                auto soft = no_eye_foveation->create_profile(wanted);
                check(soft.has_value() && !g.foveation_profiles.begin()->second.eye_tracked_chained, "otherwise the profile quietly falls back to fixed foveation");
            }
        }
        check(g.foveation_profiles.empty() || [&] {
            for (const auto &[handle, seen] : g.foveation_profiles) {
                if (seen.alive) return false;
            }
            return true;
        }(), "every profile was destroyed with its owner");
    }

    // ---- a runtime refusing a profile ----
    {
        g.reset();
        fake_offers_foveation();
        Rig rig;
        check(rig.build(all), "rig builds");
        auto foveation = RuntimeFoveation::create(rig.instance, rig.session, rig.system);
        g.create_foveation_profile_result = XR_ERROR_FEATURE_UNSUPPORTED;
        auto profile = foveation ? foveation->create_profile({}) : Expected<FoveationProfileId>(fail(ErrorKind::Contract, "no foveation"));
        check(!profile && profile.error().result == XR_ERROR_FEATURE_UNSUPPORTED && profile.error().message.cpp_string_view().find("xrCreateFoveationProfileFB") != std::string::npos,
              "a refused profile is the runtime's error naming the call");
    }

    // ---- Steam Frame controller constants and defaults ----
    {
        check(std::string(profiles::valve_frame_controller) == "/interaction_profiles/valve/frame_controller_valve", "the Frame controller profile path is Valve's");
        check(std::string(profiles::valve_frame_controller_extension) == "XR_VALVE_frame_controller_interaction", "and its extension");
        const InteractionProfile profile = profiles::valve_frame_controller_profile();
        check(profile.path == profiles::valve_frame_controller && profile.required_extension == "XR_VALVE_frame_controller_interaction" && profile.bindings.empty(),
              "the ready-made profile has the path and extension requirement and no bindings yet");
        const auto recommended = recommended_optional_extensions();
        check(std::ranges::find(recommended, "XR_META_vulkan_swapchain_create_info") != recommended.end() && std::ranges::find(recommended, "XR_KHR_generic_controller") != recommended.end() &&
                  std::ranges::find(recommended, "XR_VALVE_frame_controller_interaction") != recommended.end(),
              "the Steam Frame's extensions are in the recommended list");

        // Declared with the engine's other actions, the Frame profile is skipped on a runtime that lacks the extension and kept on one that has it.
        g.reset();
        g.offered_extensions = {"XR_FAKE_graphics"};
        Rig without;
        check(without.build({"XR_VALVE_frame_controller_interaction"}), "rig builds without the Valve extension");
        InputBuilder builder;
        const ActionSetId set = builder.add_action_set("play", "Play");
        ActionDesc trigger;
        trigger.name = "fire";
        trigger.localized_name = "Fire";
        trigger.type = ActionType::Float;
        const ActionId fire = builder.add_action(set, trigger);
        InteractionProfile frame = profiles::valve_frame_controller_profile();
        frame.bindings.push_back(Binding{fire, "/user/hand/right/input/trigger/value"});
        builder.add_profile(frame);
        AttachReport report;
        check(builder.attach(without.instance, without.session, &report).has_value() && report.accepted_profiles.empty() && report.skipped_profiles.size() == 1, "without the extension the Frame profile is skipped");

        g.reset();
        g.offered_extensions = {"XR_FAKE_graphics", "XR_VALVE_frame_controller_interaction"};
        Rig with;
        check(with.build({"XR_VALVE_frame_controller_interaction"}), "rig builds with the Valve extension");
        AttachReport accepted;
        check(builder.attach(with.instance, with.session, &accepted).has_value() && accepted.accepted_profiles.size() == 1 &&
                  accepted.accepted_profiles[0] == profiles::valve_frame_controller,
              "with the extension it is suggested to the runtime");
    }

    if (failures != 0) {
        std::cerr << failures << " check(s) failed\n";
        return 1;
    }
    std::cout << "XRFoveationTest: ok\n";
    return 0;
}
