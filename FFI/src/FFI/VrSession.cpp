/// C ABI for the OpenXR session objects of the engine's VR runtime (`Engine::vr()`): input actions and haptics, spaces, swapchains, layers, visibility masks, render
/// models, and what the runtime and headset are. Thin: the work lives in the XR package (`VrRuntime` keeps the objects and releases them with the session).

#include <Foundation/Foundation.hpp>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <string>
#include <vector>

#include <glm/gtc/quaternion.hpp>

#include <Engine/Engine.hpp>
#include <Engine/VrHost.hpp>

#include <FFI/AbiSupport.hpp>

namespace {

    namespace E = SFT::Engine;
    namespace X = SFT::XR;
    using SFT::Ffi::copy_string_out;
    using SFT::Ffi::guarded;
    using SFT::Ffi::resolve_engine;
    using SFT::Ffi::set_error;

    [[nodiscard]] SturdyResult invalid(const char *what) noexcept { return set_error(STURDY_ERROR_INVALID_ARGUMENT, what); }

    /// An XR error as the ABI's: a mistake by the caller, or the runtime not being able to.
    [[nodiscard]] SturdyResult from_error(const X::Error &error) {
        return set_error(error.kind == X::ErrorKind::Contract ? STURDY_ERROR_INVALID_ARGUMENT : STURDY_ERROR_NOT_AVAILABLE, error.message.cpp_string().c_str());
    }

    template <class Body>
    [[nodiscard]] SturdyResult with_vr(SturdyEngine engine, Body &&body) noexcept {
        return guarded([&]() -> SturdyResult {
            E::Engine *resolved = nullptr;
            if (const SturdyResult result = resolve_engine(engine, &resolved); result != STURDY_OK) return result;
            return body(resolved->vr());
        });
    }

    [[nodiscard]] SturdyResult string_out(const std::string &text, char *buffer, uint64_t capacity, uint64_t *out_length) noexcept {
        SFT::usize length = 0;
        const SturdyResult result = copy_string_out(text, buffer, static_cast<SFT::usize>(capacity), &length);
        if (out_length != nullptr) *out_length = length;
        return result;
    }

    [[nodiscard]] bool finite_all(const float *values, std::size_t count) noexcept {
        for (std::size_t i = 0; i < count; ++i) {
            if (!std::isfinite(values[i])) return false;
        }
        return true;
    }

    [[nodiscard]] SturdyBool to_bool(bool value) noexcept { return value ? STURDY_TRUE : STURDY_FALSE; }

    /// A pose from 7 floats; false when they are not finite or the rotation is zero.
    [[nodiscard]] bool pose_of(const float *values, X::Pose *out) noexcept {
        if (values == nullptr) {
            *out = X::Pose{};
            return true;
        }
        if (!finite_all(values, 7)) return false;
        const float length = std::sqrt(values[3] * values[3] + values[4] * values[4] + values[5] * values[5] + values[6] * values[6]);
        if (length < 1e-6f) return false;
        out->position = {values[0], values[1], values[2]};
        out->orientation = glm::quat(values[6] / length, values[3] / length, values[4] / length, values[5] / length);
        return true;
    }

    void pose_out(const X::Pose &pose, float *position, float *orientation) noexcept {
        position[0] = pose.position.x;
        position[1] = pose.position.y;
        position[2] = pose.position.z;
        orientation[0] = pose.orientation.x;
        orientation[1] = pose.orientation.y;
        orientation[2] = pose.orientation.z;
        orientation[3] = pose.orientation.w;
    }

    void location_out(const X::SpaceLocation &location, SturdyVrSpaceLocation *out) noexcept {
        pose_out(location.pose, out->position, out->orientation);
        out->position_valid = to_bool(location.position_valid);
        out->orientation_valid = to_bool(location.orientation_valid);
        out->position_tracked = to_bool(location.position_tracked);
        out->orientation_tracked = to_bool(location.orientation_tracked);
        out->sample_time_ns = location.sample_time;
    }

    /// The action as the running session knows it, or why not.
    [[nodiscard]] SturdyResult action_of(X::VrRuntime &vr, uint32_t index, X::ActionId *out) {
        if (index >= vr.actions().actions.size()) return set_error(STURDY_ERROR_OUT_OF_RANGE, "no such action: it is beyond the declared actions");
        *out = vr.action(index);
        if (!out->valid() || vr.input() == nullptr) return set_error(STURDY_ERROR_NOT_AVAILABLE, "the action is not attached: VR is not running, or the runtime took no input");
        return STURDY_OK;
    }

    [[nodiscard]] std::string_view sub(const char *subaction) noexcept { return subaction != nullptr ? std::string_view(subaction) : std::string_view{}; }

    [[nodiscard]] SturdyResult no_such(const char *what, X::VrRuntime &vr) {
        return vr.session() == nullptr ? set_error(STURDY_ERROR_NOT_AVAILABLE, "there is no VR session")
                                       : set_error(STURDY_ERROR_INVALID_HANDLE, (std::string(what) + " does not exist (it may belong to an older session)").c_str());
    }

    [[nodiscard]] SturdyResult need_session(X::VrRuntime &vr, X::Session **out) {
        *out = vr.session();
        return *out != nullptr ? STURDY_OK : set_error(STURDY_ERROR_NOT_AVAILABLE, "there is no VR session");
    }

    [[nodiscard]] SturdyResult need_instance(X::VrRuntime &vr, const X::Instance **out) {
        *out = vr.instance();
        return *out != nullptr ? STURDY_OK : set_error(STURDY_ERROR_NOT_AVAILABLE, "there is no OpenXR instance");
    }

    template <class T>
    [[nodiscard]] SturdyResult list_out(const std::vector<T> &values, T *out, uint64_t capacity, uint64_t *out_count) noexcept {
        if (out_count != nullptr) *out_count = values.size();
        if (out == nullptr) return STURDY_OK;
        if (capacity < values.size()) return set_error(STURDY_ERROR_BUFFER_TOO_SMALL, "the supplied buffer is too small");
        std::copy(values.begin(), values.end(), out);
        return STURDY_OK;
    }

} // namespace

extern "C" {

SturdyResult STURDY_ABI_CALL sturdy_vr_set_actions(SturdyEngine engine, const SturdyVrActionSet *sets, uint32_t set_count, const SturdyVrAction *actions, uint32_t action_count,
                                                   const SturdyVrProfile *profiles, uint32_t profile_count) {
    return with_vr(engine, [&](X::VrRuntime &vr) -> SturdyResult {
        if ((sets == nullptr && set_count != 0) || (actions == nullptr && action_count != 0) || (profiles == nullptr && profile_count != 0)) {
            return invalid("an array is NULL but its count is not zero");
        }
        if (set_count > 256 || action_count > 4096 || profile_count > 64) return invalid("too many sets (256), actions (4096) or profiles (64)");
        X::ActionDeclaration declaration;
        for (uint32_t i = 0; i < set_count; ++i) {
            if (sets[i].name == nullptr) return invalid("an action set needs a name");
            declaration.sets.push_back({sets[i].name, sets[i].localized_name != nullptr ? sets[i].localized_name : sets[i].name, sets[i].priority});
        }
        for (uint32_t i = 0; i < action_count; ++i) {
            const SturdyVrAction &a = actions[i];
            if (a.name == nullptr || static_cast<uint32_t>(a.type) > static_cast<uint32_t>(STURDY_VR_ACTION_HAPTIC) || (a.subaction_paths == nullptr && a.subaction_path_count != 0)) {
                return invalid("an action needs a name and a known type");
            }
            X::ActionDeclarationEntry entry;
            entry.set = a.set;
            entry.desc.name = a.name;
            entry.desc.localized_name = a.localized_name != nullptr ? a.localized_name : a.name;
            entry.desc.type = static_cast<X::ActionType>(a.type);
            for (uint32_t s = 0; s < a.subaction_path_count; ++s) {
                if (a.subaction_paths[s] == nullptr) return invalid("a subaction path is NULL");
                entry.desc.subaction_paths.emplace_back(a.subaction_paths[s]);
            }
            declaration.actions.push_back(std::move(entry));
        }
        for (uint32_t i = 0; i < profile_count; ++i) {
            const SturdyVrProfile &p = profiles[i];
            if (p.path == nullptr || (p.bindings == nullptr && p.binding_count != 0) || (p.dpad_bindings == nullptr && p.dpad_binding_count != 0)) return invalid("a profile needs a path");
            X::ProfileDeclaration profile;
            profile.path = p.path;
            if (p.required_extension != nullptr) profile.required_extension = p.required_extension;
            for (uint32_t b = 0; b < p.binding_count; ++b) {
                if (p.bindings[b].path == nullptr) return invalid("a binding needs a path");
                profile.bindings.push_back({p.bindings[b].action, p.bindings[b].path});
            }
            for (uint32_t d = 0; d < p.dpad_binding_count; ++d) {
                const SturdyVrDpadBinding &dp = p.dpad_bindings[d];
                if (dp.binding_path == nullptr || !std::isfinite(dp.force_threshold) || !std::isfinite(dp.force_threshold_released) || !std::isfinite(dp.center_region) ||
                    !std::isfinite(dp.wedge_angle)) {
                    return invalid("a d-pad binding needs a path and finite numbers");
                }
                profile.dpad_bindings.push_back({dp.binding_path, dp.set, dp.force_threshold, dp.force_threshold_released, dp.center_region, dp.wedge_angle, dp.sticky != STURDY_FALSE});
            }
            declaration.profiles.push_back(std::move(profile));
        }
        if (auto ok = vr.set_actions(std::move(declaration)); !ok) return from_error(ok.error());
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_vr_action_ready(SturdyEngine engine, uint32_t action, SturdyBool *out_ready) {
    return with_vr(engine, [&](X::VrRuntime &vr) -> SturdyResult {
        if (out_ready == nullptr) return invalid("out_ready must not be null");
        *out_ready = to_bool(action < vr.actions().actions.size() && vr.action(action).valid() && vr.input() != nullptr);
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_vr_action_report(SturdyEngine engine, char *buffer, uint64_t capacity, uint64_t *out_length) {
    return with_vr(engine, [&](X::VrRuntime &vr) -> SturdyResult {
        std::string text;
        for (const std::string &path : vr.action_report().accepted_profiles) text += "accepted " + path + "\n";
        for (const std::string &path : vr.action_report().skipped_profiles) text += "skipped " + path + "\n";
        return string_out(text, buffer, capacity, out_length);
    });
}

SturdyResult STURDY_ABI_CALL sturdy_vr_sync_actions(SturdyEngine engine, const uint32_t *sets, uint32_t set_count) {
    return with_vr(engine, [&](X::VrRuntime &vr) -> SturdyResult {
        if (vr.input() == nullptr) return set_error(STURDY_ERROR_NOT_AVAILABLE, "there is no VR input");
        if (sets == nullptr && set_count != 0) return invalid("sets is NULL but set_count is not zero");
        std::vector<X::ActionSetId> ids;
        for (uint32_t i = 0; i < set_count; ++i) {
            const X::ActionSetId id = vr.action_set(sets[i]);
            if (!id.valid()) return set_error(STURDY_ERROR_OUT_OF_RANGE, "no such action set");
            ids.push_back(id);
        }
        if (auto ok = vr.input()->sync(ids); !ok) return from_error(ok.error());
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_vr_get_boolean(SturdyEngine engine, uint32_t action, const char *subaction, SturdyVrBooleanState *out_state) {
    return with_vr(engine, [&](X::VrRuntime &vr) -> SturdyResult {
        if (out_state == nullptr) return invalid("out_state must not be null");
        X::ActionId id;
        if (const SturdyResult r = action_of(vr, action, &id); r != STURDY_OK) return r;
        auto state = vr.input()->get_boolean(id, sub(subaction));
        if (!state) return from_error(state.error());
        *out_state = {to_bool(state->active), to_bool(state->value), to_bool(state->changed)};
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_vr_get_float(SturdyEngine engine, uint32_t action, const char *subaction, SturdyVrFloatState *out_state) {
    return with_vr(engine, [&](X::VrRuntime &vr) -> SturdyResult {
        if (out_state == nullptr) return invalid("out_state must not be null");
        X::ActionId id;
        if (const SturdyResult r = action_of(vr, action, &id); r != STURDY_OK) return r;
        auto state = vr.input()->get_float(id, sub(subaction));
        if (!state) return from_error(state.error());
        *out_state = {state->value, to_bool(state->active), to_bool(state->changed)};
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_vr_get_vector2(SturdyEngine engine, uint32_t action, const char *subaction, SturdyVrVector2State *out_state) {
    return with_vr(engine, [&](X::VrRuntime &vr) -> SturdyResult {
        if (out_state == nullptr) return invalid("out_state must not be null");
        X::ActionId id;
        if (const SturdyResult r = action_of(vr, action, &id); r != STURDY_OK) return r;
        auto state = vr.input()->get_vector2(id, sub(subaction));
        if (!state) return from_error(state.error());
        *out_state = {{state->value.x, state->value.y}, to_bool(state->active), to_bool(state->changed)};
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_vr_pose_active(SturdyEngine engine, uint32_t action, const char *subaction, SturdyBool *out_active) {
    return with_vr(engine, [&](X::VrRuntime &vr) -> SturdyResult {
        if (out_active == nullptr) return invalid("out_active must not be null");
        X::ActionId id;
        if (const SturdyResult r = action_of(vr, action, &id); r != STURDY_OK) return r;
        auto active = vr.input()->pose_active(id, sub(subaction));
        if (!active) return from_error(active.error());
        *out_active = to_bool(*active);
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_vr_vibrate(SturdyEngine engine, uint32_t action, const char *subaction, int64_t duration_ns, float frequency_hz, float amplitude) {
    return with_vr(engine, [&](X::VrRuntime &vr) -> SturdyResult {
        if (duration_ns < 0 || !std::isfinite(frequency_hz) || frequency_hz < 0.0f || !std::isfinite(amplitude) || amplitude < 0.0f || amplitude > 1.0f) {
            return invalid("need a non-negative duration and frequency and an amplitude of 0 to 1");
        }
        X::ActionId id;
        if (const SturdyResult r = action_of(vr, action, &id); r != STURDY_OK) return r;
        if (auto ok = vr.input()->vibrate(id, sub(subaction), duration_ns, frequency_hz, amplitude); !ok) return from_error(ok.error());
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_vr_stop_vibration(SturdyEngine engine, uint32_t action, const char *subaction) {
    return with_vr(engine, [&](X::VrRuntime &vr) -> SturdyResult {
        X::ActionId id;
        if (const SturdyResult r = action_of(vr, action, &id); r != STURDY_OK) return r;
        if (auto ok = vr.input()->stop_vibration(id, sub(subaction)); !ok) return from_error(ok.error());
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_vr_current_profile(SturdyEngine engine, const char *user_path, char *buffer, uint64_t capacity, uint64_t *out_length) {
    return with_vr(engine, [&](X::VrRuntime &vr) -> SturdyResult {
        if (user_path == nullptr) return invalid("user_path must not be null");
        if (vr.input() == nullptr) return set_error(STURDY_ERROR_NOT_AVAILABLE, "there is no VR input");
        auto profile = vr.input()->current_profile(user_path);
        if (!profile) return from_error(profile.error());
        return string_out(*profile, buffer, capacity, out_length);
    });
}

SturdyResult STURDY_ABI_CALL sturdy_vr_vibrate_parametric(SturdyEngine engine, uint32_t action, const char *subaction, const SturdyVrParametricHaptic *effect) {
    return with_vr(engine, [&](X::VrRuntime &vr) -> SturdyResult {
        if (effect == nullptr || (effect->amplitude == nullptr && effect->amplitude_count != 0) || (effect->frequency == nullptr && effect->frequency_count != 0) ||
            (effect->transients == nullptr && effect->transient_count != 0) || effect->stream_frame > 3 || !std::isfinite(effect->min_frequency_hz) ||
            !std::isfinite(effect->max_frequency_hz)) {
            return invalid("need an effect with consistent arrays, a stream frame of 0 to 3 and finite frequencies");
        }
        X::ParametricHaptic out;
        for (uint32_t i = 0; i < effect->amplitude_count; ++i) {
            if (!std::isfinite(effect->amplitude[i].value)) return invalid("amplitude points must be finite");
            out.amplitude.push_back({effect->amplitude[i].time_ns, effect->amplitude[i].value});
        }
        for (uint32_t i = 0; i < effect->frequency_count; ++i) {
            if (!std::isfinite(effect->frequency[i].value)) return invalid("frequency points must be finite");
            out.frequency.push_back({effect->frequency[i].time_ns, effect->frequency[i].value});
        }
        for (uint32_t i = 0; i < effect->transient_count; ++i) {
            if (!std::isfinite(effect->transients[i].amplitude) || !std::isfinite(effect->transients[i].frequency)) return invalid("transients must be finite");
            out.transients.push_back({effect->transients[i].time_ns, effect->transients[i].amplitude, effect->transients[i].frequency});
        }
        out.min_frequency_hz = effect->min_frequency_hz;
        out.max_frequency_hz = effect->max_frequency_hz;
        out.stream_frame = static_cast<X::HapticStreamFrame>(effect->stream_frame);
        X::ActionId id;
        if (const SturdyResult r = action_of(vr, action, &id); r != STURDY_OK) return r;
        if (auto ok = vr.input()->vibrate_parametric(id, sub(subaction), out); !ok) return from_error(ok.error());
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_vr_parametric_properties(SturdyEngine engine, uint32_t action, const char *subaction, int64_t *out_ideal_rate_ns,
                                                             int64_t *out_minimum_first_frame_ns, float *out_min_frequency_hz, float *out_max_frequency_hz) {
    return with_vr(engine, [&](X::VrRuntime &vr) -> SturdyResult {
        X::ActionId id;
        if (const SturdyResult r = action_of(vr, action, &id); r != STURDY_OK) return r;
        auto properties = vr.input()->parametric_properties(id, sub(subaction));
        if (!properties) return from_error(properties.error());
        if (out_ideal_rate_ns != nullptr) *out_ideal_rate_ns = properties->ideal_frame_submission_rate_ns;
        if (out_minimum_first_frame_ns != nullptr) *out_minimum_first_frame_ns = properties->minimum_first_frame_duration_ns;
        if (out_min_frequency_hz != nullptr) *out_min_frequency_hz = properties->min_frequency_hz;
        if (out_max_frequency_hz != nullptr) *out_max_frequency_hz = properties->max_frequency_hz;
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_vr_system_info(SturdyEngine engine, SturdyVrSystemInfo *out_info) {
    return with_vr(engine, [&](X::VrRuntime &vr) -> SturdyResult {
        if (out_info == nullptr) return invalid("out_info must not be null");
        if (out_info->struct_size < sizeof(SturdyVrSystemInfo)) return set_error(STURDY_ERROR_UNSUPPORTED_STRUCT_SIZE, "out_info->struct_size is too small");
        const X::Instance *instance = nullptr;
        if (const SturdyResult r = need_instance(vr, &instance); r != STURDY_OK) return r;
        const X::SystemInfo &s = vr.system();
        std::memset(out_info, 0, sizeof(*out_info));
        out_info->struct_size = static_cast<uint32_t>(sizeof(SturdyVrSystemInfo));
        out_info->vendor_id = s.vendor_id;
        out_info->max_swapchain_width = s.max_swapchain_width;
        out_info->max_swapchain_height = s.max_swapchain_height;
        out_info->max_layers = s.max_layers;
        out_info->session_state = vr.session() != nullptr ? static_cast<uint32_t>(vr.session()->state()) : 0;
        out_info->view_count = static_cast<uint32_t>(vr.view_configuration().views.size());
        out_info->runtime_version = instance->runtime_version();
        out_info->orientation_tracking = to_bool(s.orientation_tracking);
        out_info->position_tracking = to_bool(s.position_tracking);
        out_info->eye_gaze_interaction = to_bool(s.eye_gaze_interaction);
        out_info->user_presence = to_bool(s.user_presence);
        out_info->foveation_eye_tracked = to_bool(s.foveation_eye_tracked);
        out_info->hand_tracking = to_bool(s.hand_tracking);
        out_info->haptic_parametric = to_bool(s.haptic_parametric);
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_vr_system_name(SturdyEngine engine, char *buffer, uint64_t capacity, uint64_t *out_length) {
    return with_vr(engine, [&](X::VrRuntime &vr) -> SturdyResult {
        const X::Instance *instance = nullptr;
        if (const SturdyResult r = need_instance(vr, &instance); r != STURDY_OK) return r;
        return string_out(vr.system().name, buffer, capacity, out_length);
    });
}

SturdyResult STURDY_ABI_CALL sturdy_vr_runtime_name(SturdyEngine engine, char *buffer, uint64_t capacity, uint64_t *out_length) {
    return with_vr(engine, [&](X::VrRuntime &vr) -> SturdyResult {
        const X::Instance *instance = nullptr;
        if (const SturdyResult r = need_instance(vr, &instance); r != STURDY_OK) return r;
        return string_out(instance->runtime_name(), buffer, capacity, out_length);
    });
}

SturdyResult STURDY_ABI_CALL sturdy_vr_enabled_extensions(SturdyEngine engine, char *buffer, uint64_t capacity, uint64_t *out_length) {
    return with_vr(engine, [&](X::VrRuntime &vr) -> SturdyResult {
        const X::Instance *instance = nullptr;
        if (const SturdyResult r = need_instance(vr, &instance); r != STURDY_OK) return r;
        std::string text;
        for (const std::string &name : instance->enabled_extensions()) text += name + "\n";
        return string_out(text, buffer, capacity, out_length);
    });
}

SturdyResult STURDY_ABI_CALL sturdy_vr_view_config_view(SturdyEngine engine, uint32_t index, SturdyVrViewConfigView *out_view) {
    return with_vr(engine, [&](X::VrRuntime &vr) -> SturdyResult {
        if (out_view == nullptr) return invalid("out_view must not be null");
        const X::Instance *instance = nullptr;
        if (const SturdyResult r = need_instance(vr, &instance); r != STURDY_OK) return r;
        if (index >= vr.view_configuration().views.size()) return set_error(STURDY_ERROR_OUT_OF_RANGE, "view index out of range");
        const X::ViewConfigurationView &v = vr.view_configuration().views[index];
        *out_view = {v.recommended_width, v.recommended_height, v.recommended_samples, v.max_width, v.max_height, v.max_samples};
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_vr_blend_modes(SturdyEngine engine, uint32_t *out, uint64_t capacity, uint64_t *out_count) {
    return with_vr(engine, [&](X::VrRuntime &vr) -> SturdyResult {
        const X::Instance *instance = nullptr;
        if (const SturdyResult r = need_instance(vr, &instance); r != STURDY_OK) return r;
        auto modes = instance->get_blend_modes(vr.system().id, vr.view_configuration().type);
        if (!modes) return from_error(modes.error());
        std::vector<uint32_t> list;
        for (const XrEnvironmentBlendMode mode : *modes) list.push_back(static_cast<uint32_t>(mode));
        return list_out(list, out, capacity, out_count);
    });
}

SturdyResult STURDY_ABI_CALL sturdy_vr_last_update(SturdyEngine engine, SturdyVrUpdate *out_update) {
    return with_vr(engine, [&](X::VrRuntime &vr) -> SturdyResult {
        if (out_update == nullptr) return invalid("out_update must not be null");
        const X::VrUpdate &u = vr.last_update();
        *out_update = {to_bool(u.started), to_bool(u.stopped), to_bool(u.rebuilt), to_bool(u.focus_changed), to_bool(u.user_present_changed), to_bool(u.user_present),
                       u.visibility_mask_changed_views, static_cast<uint32_t>(u.performance_changes.size())};
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_vr_performance_change(SturdyEngine engine, uint32_t index, int32_t *out_domain, int32_t *out_from, int32_t *out_to) {
    return with_vr(engine, [&](X::VrRuntime &vr) -> SturdyResult {
        const auto &changes = vr.last_update().performance_changes;
        if (index >= changes.size()) return set_error(STURDY_ERROR_OUT_OF_RANGE, "no such performance change");
        if (out_domain != nullptr) *out_domain = changes[index].domain;
        if (out_from != nullptr) *out_from = changes[index].from;
        if (out_to != nullptr) *out_to = changes[index].to;
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_vr_session_generation(SturdyEngine engine, uint32_t *out_generation) {
    return with_vr(engine, [&](X::VrRuntime &vr) -> SturdyResult {
        if (out_generation == nullptr) return invalid("out_generation must not be null");
        *out_generation = vr.session_generation();
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_vr_request_exit(SturdyEngine engine) {
    return with_vr(engine, [&](X::VrRuntime &vr) -> SturdyResult {
        X::Session *session = nullptr;
        if (const SturdyResult r = need_session(vr, &session); r != STURDY_OK) return r;
        if (auto ok = session->request_exit(); !ok) return from_error(ok.error());
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_vr_space_create_reference(SturdyEngine engine, uint32_t type, const float *offset, uint32_t *out_id) {
    return with_vr(engine, [&](X::VrRuntime &vr) -> SturdyResult {
        if (out_id == nullptr || type > static_cast<uint32_t>(X::ReferenceSpace::LocalFloor)) return invalid("need out_id and a reference space type of 0 to 3");
        X::Pose pose;
        if (!pose_of(offset, &pose)) return invalid("the offset must be finite with a non-zero rotation");
        X::Session *session = nullptr;
        if (const SturdyResult r = need_session(vr, &session); r != STURDY_OK) return r;
        auto id = vr.create_reference_space(static_cast<X::ReferenceSpace>(type), pose);
        if (!id) return from_error(id.error());
        *out_id = *id;
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_vr_space_create_action(SturdyEngine engine, uint32_t action, const char *subaction, const float *offset, uint32_t *out_id) {
    return with_vr(engine, [&](X::VrRuntime &vr) -> SturdyResult {
        if (out_id == nullptr) return invalid("out_id must not be null");
        X::Pose pose;
        if (!pose_of(offset, &pose)) return invalid("the offset must be finite with a non-zero rotation");
        X::ActionId id;
        if (const SturdyResult r = action_of(vr, action, &id); r != STURDY_OK) return r;
        auto space = vr.create_action_space(id, sub(subaction), pose);
        if (!space) return from_error(space.error());
        *out_id = *space;
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_vr_space_destroy(SturdyEngine engine, uint32_t id) {
    return with_vr(engine, [&](X::VrRuntime &vr) -> SturdyResult {
        if (id == 0 || vr.find_space(id) == nullptr) return no_such("the space", vr);
        vr.destroy_space(id);
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_vr_space_locate(SturdyEngine engine, uint32_t space, uint32_t base, int64_t time_ns, SturdyBool eye_gaze_sample_time,
                                                    SturdyVrSpaceLocation *out_location) {
    return with_vr(engine, [&](X::VrRuntime &vr) -> SturdyResult {
        if (out_location == nullptr) return invalid("out_location must not be null");
        const X::Space *target = vr.find_space(space);
        const X::Space *relative_to = vr.find_space(base);
        if (target == nullptr) return no_such("the space", vr);
        if (relative_to == nullptr) return no_such("the base space", vr);
        auto location = target->locate(*relative_to, time_ns, eye_gaze_sample_time != STURDY_FALSE);
        if (!location) return from_error(location.error());
        location_out(*location, out_location);
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_vr_spaces_locate(SturdyEngine engine, const uint32_t *spaces, uint32_t count, uint32_t base, int64_t time_ns, SturdyVrSpaceLocation *out_locations) {
    return with_vr(engine, [&](X::VrRuntime &vr) -> SturdyResult {
        if (spaces == nullptr || out_locations == nullptr || count == 0 || count > 1024) return invalid("need spaces, out_locations and 1 to 1024 spaces");
        X::Session *session = nullptr;
        if (const SturdyResult r = need_session(vr, &session); r != STURDY_OK) return r;
        const X::Space *relative_to = vr.find_space(base);
        if (relative_to == nullptr) return no_such("the base space", vr);
        std::vector<const X::Space *> list;
        for (uint32_t i = 0; i < count; ++i) {
            const X::Space *space = vr.find_space(spaces[i]);
            if (space == nullptr) return no_such("a space", vr);
            list.push_back(space);
        }
        auto located = session->locate_spaces(*relative_to, time_ns, list);
        if (!located) return from_error(located.error());
        for (uint32_t i = 0; i < count && i < located->size(); ++i) location_out((*located)[i], &out_locations[i]);
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_vr_locate_views(SturdyEngine engine, uint32_t space, int64_t time_ns, SturdyVrEyeView *out_views, uint32_t *out_count, SturdyBool *out_usable) {
    return with_vr(engine, [&](X::VrRuntime &vr) -> SturdyResult {
        if (out_views == nullptr || out_count == nullptr) return invalid("out_views and out_count must not be null");
        X::Session *session = nullptr;
        if (const SturdyResult r = need_session(vr, &session); r != STURDY_OK) return r;
        const X::Space *target = vr.find_space(space);
        if (target == nullptr) return no_such("the space", vr);
        auto views = session->locate_views(*target, time_ns);
        if (!views) return from_error(views.error());
        *out_count = std::min<uint32_t>(views->views.count, STURDY_VR_MAX_VIEWS);
        for (uint32_t i = 0; i < *out_count; ++i) {
            const X::EyeView &eye = views->views.eyes[i];
            pose_out(eye.pose, out_views[i].position, out_views[i].orientation);
            out_views[i].angle_left = eye.fov.left;
            out_views[i].angle_right = eye.fov.right;
            out_views[i].angle_up = eye.fov.up;
            out_views[i].angle_down = eye.fov.down;
        }
        if (out_usable != nullptr) *out_usable = to_bool(views->usable());
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_vr_swapchain_desc_init(SturdyVrSwapchainDesc *desc) {
    return guarded([&]() -> SturdyResult {
        if (desc == nullptr) return invalid("desc must not be null");
        *desc = {};
        desc->struct_size = static_cast<uint32_t>(sizeof(SturdyVrSwapchainDesc));
        desc->array_size = 1;
        desc->sample_count = 1;
        desc->mip_count = 1;
        desc->face_count = 1;
        desc->color = STURDY_TRUE;
        desc->sampled = STURDY_TRUE;
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_vr_swapchain_formats(SturdyEngine engine, int64_t *out, uint64_t capacity, uint64_t *out_count) {
    return with_vr(engine, [&](X::VrRuntime &vr) -> SturdyResult {
        X::Session *session = nullptr;
        if (const SturdyResult r = need_session(vr, &session); r != STURDY_OK) return r;
        auto formats = session->swapchain_formats();
        if (!formats) return from_error(formats.error());
        return list_out(*formats, out, capacity, out_count);
    });
}

SturdyResult STURDY_ABI_CALL sturdy_vr_swapchain_create(SturdyEngine engine, const SturdyVrSwapchainDesc *desc, uint32_t *out_id) {
    return with_vr(engine, [&](X::VrRuntime &vr) -> SturdyResult {
        if (desc == nullptr || out_id == nullptr) return invalid("desc and out_id must not be null");
        if (desc->struct_size < sizeof(SturdyVrSwapchainDesc)) return set_error(STURDY_ERROR_UNSUPPORTED_STRUCT_SIZE, "desc->struct_size is too small");
        if (desc->width == 0 || desc->height == 0 || desc->width > 65536 || desc->height > 65536 || desc->array_size == 0 || desc->array_size > 256 || desc->sample_count == 0 ||
            desc->mip_count == 0 || (desc->face_count != 1 && desc->face_count != 6)) {
            return invalid("need a size of 1 to 65536, 1 to 256 array layers, samples, mips, and 1 or 6 faces");
        }
        X::Session *session = nullptr;
        if (const SturdyResult r = need_session(vr, &session); r != STURDY_OK) return r;
        X::SwapchainDesc native;
        native.format = desc->format;
        native.width = desc->width;
        native.height = desc->height;
        native.array_size = desc->array_size;
        native.sample_count = desc->sample_count;
        native.mip_count = desc->mip_count;
        native.face_count = desc->face_count;
        native.color = desc->color != STURDY_FALSE;
        native.sampled = desc->sampled != STURDY_FALSE;
        native.foveation_density_map = desc->foveation_density_map != STURDY_FALSE;
        auto id = vr.create_swapchain(native);
        if (!id) return from_error(id.error());
        *out_id = *id;
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_vr_swapchain_destroy(SturdyEngine engine, uint32_t id) {
    return with_vr(engine, [&](X::VrRuntime &vr) -> SturdyResult {
        if (vr.find_swapchain(id) == nullptr) return no_such("the swapchain", vr);
        vr.destroy_swapchain(id);
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_vr_swapchain_images(SturdyEngine engine, uint32_t id, uint64_t *out, uint64_t capacity, uint64_t *out_count) {
    return with_vr(engine, [&](X::VrRuntime &vr) -> SturdyResult {
        X::Swapchain *swapchain = vr.find_swapchain(id);
        if (swapchain == nullptr) return no_such("the swapchain", vr);
        const auto images = swapchain->images();
        return list_out(std::vector<uint64_t>(images.begin(), images.end()), out, capacity, out_count);
    });
}

SturdyResult STURDY_ABI_CALL sturdy_vr_swapchain_acquire(SturdyEngine engine, uint32_t id, uint32_t *out_index) {
    return with_vr(engine, [&](X::VrRuntime &vr) -> SturdyResult {
        if (out_index == nullptr) return invalid("out_index must not be null");
        X::Swapchain *swapchain = vr.find_swapchain(id);
        if (swapchain == nullptr) return no_such("the swapchain", vr);
        auto index = swapchain->acquire();
        if (!index) return from_error(index.error());
        *out_index = *index;
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_vr_swapchain_wait(SturdyEngine engine, uint32_t id, int64_t timeout_ns) {
    return with_vr(engine, [&](X::VrRuntime &vr) -> SturdyResult {
        X::Swapchain *swapchain = vr.find_swapchain(id);
        if (swapchain == nullptr) return no_such("the swapchain", vr);
        if (auto ok = swapchain->wait(timeout_ns); !ok) return from_error(ok.error());
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_vr_swapchain_release(SturdyEngine engine, uint32_t id) {
    return with_vr(engine, [&](X::VrRuntime &vr) -> SturdyResult {
        X::Swapchain *swapchain = vr.find_swapchain(id);
        if (swapchain == nullptr) return no_such("the swapchain", vr);
        if (auto ok = swapchain->release(); !ok) return from_error(ok.error());
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_vr_layer_init(SturdyVrLayer *layer) {
    return guarded([&]() -> SturdyResult {
        if (layer == nullptr) return invalid("layer must not be null");
        *layer = {};
        layer->struct_size = static_cast<uint32_t>(sizeof(SturdyVrLayer));
        layer->pose[6] = 1.0f;
        layer->size[0] = layer->size[1] = 1.0f;
        layer->radius = 1.0f;
        layer->central_angle = 1.0f;
        layer->aspect_ratio = 1.0f;
        layer->upper_vertical_angle = 1.5707963f;
        layer->lower_vertical_angle = -1.5707963f;
        for (float &c : layer->color_scale) c = 1.0f;
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_vr_end_frame_layers(SturdyEngine engine, float near_z, float far_z, SturdyBool reverse_z, const SturdyVrLayer *layers, uint32_t layer_count) {
    return with_vr(engine, [&](X::VrRuntime &vr) -> SturdyResult {
        if (!std::isfinite(near_z) || !std::isfinite(far_z) || !(near_z > 0.0f) || !(far_z > near_z)) return invalid("the depth planes must be finite with 0 < near_z < far_z");
        if (layers == nullptr && layer_count != 0) return invalid("layers is NULL but layer_count is not zero");
        if (layer_count > 64) return invalid("at most 64 layers");
        std::vector<X::UserLayer> list;
        for (uint32_t i = 0; i < layer_count; ++i) {
            const SturdyVrLayer &l = layers[i];
            if (l.struct_size < sizeof(SturdyVrLayer)) return set_error(STURDY_ERROR_UNSUPPORTED_STRUCT_SIZE, "a layer's struct_size is too small");
            if (static_cast<uint32_t>(l.kind) > static_cast<uint32_t>(STURDY_VR_LAYER_CUBE) || l.eyes > 2) return invalid("an unknown layer kind or eye visibility");
            X::UserLayer out;
            if (!pose_of(l.pose, &out.pose)) return invalid("a layer's pose must be finite with a non-zero rotation");
            if (!finite_all(l.size, 2) || !finite_all(l.bias, 2) || !finite_all(&l.radius, 1) || !finite_all(&l.central_angle, 1) || !finite_all(&l.aspect_ratio, 1) ||
                !finite_all(&l.upper_vertical_angle, 1) || !finite_all(&l.lower_vertical_angle, 1) || !finite_all(l.color_scale, 4) || !finite_all(l.color_bias, 4)) {
                return invalid("a layer's numbers must be finite");
            }
            out.kind = static_cast<X::UserLayer::Kind>(l.kind);
            out.space = l.space;
            out.eyes = static_cast<X::EyeVisibility>(l.eyes);
            out.swapchain = l.swapchain;
            out.array_index = l.array_index;
            out.x = l.x;
            out.y = l.y;
            out.width = l.width;
            out.height = l.height;
            out.size = {l.size[0], l.size[1]};
            out.bias = {l.bias[0], l.bias[1]};
            out.radius = l.radius;
            out.central_angle = l.central_angle;
            out.aspect_ratio = l.aspect_ratio;
            out.upper_vertical_angle = l.upper_vertical_angle;
            out.lower_vertical_angle = l.lower_vertical_angle;
            out.flags = {l.correct_chromatic_aberration != STURDY_FALSE, l.blend_texture_source_alpha != STURDY_FALSE, l.unpremultiplied_alpha != STURDY_FALSE,
                         l.inverted_alpha != STURDY_FALSE};
            if (l.use_color_scale_bias != STURDY_FALSE) {
                out.color_scale_bias = X::ColorScaleBias{{l.color_scale[0], l.color_scale[1], l.color_scale[2], l.color_scale[3]},
                                                         {l.color_bias[0], l.color_bias[1], l.color_bias[2], l.color_bias[3]}};
            }
            list.push_back(std::move(out));
        }
        X::VrRuntime::EndInfo info;
        info.near_z = near_z;
        info.far_z = far_z;
        info.reverse_z = reverse_z != STURDY_FALSE;
        if (auto ok = vr.end_frame_with_layers(info, list); !ok) {
            // A layer naming an id that is gone is the caller's (it is a contract error); anything else is the runtime's.
            return from_error(ok.error());
        }
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_vr_visibility_mask(SturdyEngine engine, uint32_t view, uint32_t type, float *out_vertices, uint64_t vertex_capacity, uint32_t *out_indices,
                                                       uint64_t index_capacity, uint64_t *out_vertex_count, uint64_t *out_index_count) {
    return with_vr(engine, [&](X::VrRuntime &vr) -> SturdyResult {
        if (type > static_cast<uint32_t>(X::VisibilityMaskType::LineLoop)) return invalid("unknown mask type");
        X::VisibilityMasks *masks = vr.visibility_masks();
        if (masks == nullptr) return set_error(STURDY_ERROR_NOT_AVAILABLE, "the runtime has no visibility masks");
        if (view >= masks->view_count()) return set_error(STURDY_ERROR_OUT_OF_RANGE, "view index out of range");
        auto mask = masks->get(view, static_cast<X::VisibilityMaskType>(type));
        if (!mask) return from_error(mask.error());
        const X::VisibilityMask *m = *mask;
        const uint64_t vertices = m != nullptr ? m->vertices.size() : 0;
        const uint64_t indices = m != nullptr ? m->indices.size() : 0;
        if (out_vertex_count != nullptr) *out_vertex_count = vertices;
        if (out_index_count != nullptr) *out_index_count = indices;
        if (m == nullptr || m->empty()) return set_error(STURDY_ERROR_NOT_AVAILABLE, "the runtime has no such mask for this view");
        if (out_vertices != nullptr) {
            if (vertex_capacity < vertices) return set_error(STURDY_ERROR_BUFFER_TOO_SMALL, "out_vertices is too small");
            for (uint64_t i = 0; i < vertices; ++i) {
                out_vertices[i * 2] = m->vertices[i].x;
                out_vertices[i * 2 + 1] = m->vertices[i].y;
            }
        }
        if (out_indices != nullptr) {
            if (index_capacity < indices) return set_error(STURDY_ERROR_BUFFER_TOO_SMALL, "out_indices is too small");
            std::copy(m->indices.begin(), m->indices.end(), out_indices);
        }
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_vr_render_model_ids(SturdyEngine engine, uint64_t *out, uint64_t capacity, uint64_t *out_count) {
    return with_vr(engine, [&](X::VrRuntime &vr) -> SturdyResult {
        X::Session *session = nullptr;
        if (const SturdyResult r = need_session(vr, &session); r != STURDY_OK) return r;
        auto ids = vr.render_model_ids();
        if (!ids) return from_error(ids.error());
        return list_out(std::vector<uint64_t>(ids->begin(), ids->end()), out, capacity, out_count);
    });
}

SturdyResult STURDY_ABI_CALL sturdy_vr_render_model_create(SturdyEngine engine, uint64_t runtime_id, const char *const *gltf_extensions, uint32_t extension_count, uint32_t *out_model) {
    return with_vr(engine, [&](X::VrRuntime &vr) -> SturdyResult {
        if (out_model == nullptr || (gltf_extensions == nullptr && extension_count != 0)) return invalid("out_model must not be null, nor gltf_extensions when extension_count is not zero");
        std::vector<std::string> extensions;
        for (uint32_t i = 0; i < extension_count; ++i) {
            if (gltf_extensions[i] == nullptr) return invalid("a glTF extension name is NULL");
            extensions.emplace_back(gltf_extensions[i]);
        }
        X::Session *session = nullptr;
        if (const SturdyResult r = need_session(vr, &session); r != STURDY_OK) return r;
        auto model = vr.create_render_model(runtime_id, extensions);
        if (!model) return from_error(model.error());
        *out_model = *model;
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_vr_render_model_destroy(SturdyEngine engine, uint32_t model) {
    return with_vr(engine, [&](X::VrRuntime &vr) -> SturdyResult {
        if (vr.find_render_model(model) == nullptr) return no_such("the render model", vr);
        vr.destroy_render_model(model);
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_vr_render_model_info(SturdyEngine engine, uint32_t model, uint32_t *out_animatable_nodes, uint8_t *out_cache_id) {
    return with_vr(engine, [&](X::VrRuntime &vr) -> SturdyResult {
        const X::RenderModel *found = vr.find_render_model(model);
        if (found == nullptr) return no_such("the render model", vr);
        if (out_animatable_nodes != nullptr) *out_animatable_nodes = found->animatable_node_count();
        if (out_cache_id != nullptr) std::memcpy(out_cache_id, found->cache_id().data.data(), 16);
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_vr_render_model_asset(SturdyEngine engine, const uint8_t *cache_id, uint8_t *out_gltf, uint64_t gltf_capacity, uint64_t *out_gltf_size,
                                                          char *out_node_names, uint64_t names_capacity, uint64_t *out_names_length) {
    return with_vr(engine, [&](X::VrRuntime &vr) -> SturdyResult {
        if (cache_id == nullptr) return invalid("cache_id must not be null");
        X::RenderModelCacheId id;
        std::memcpy(id.data.data(), cache_id, 16);
        X::Session *session = nullptr;
        if (const SturdyResult r = need_session(vr, &session); r != STURDY_OK) return r;
        auto asset = vr.load_render_model_asset(id);
        if (!asset) return from_error(asset.error());
        if (out_gltf_size != nullptr) *out_gltf_size = asset->gltf.size();
        std::string names;
        for (const std::string &name : asset->animatable_node_names) names += name + "\n";
        SturdyResult result = string_out(names, out_node_names, names_capacity, out_names_length);
        if (out_gltf != nullptr) {
            if (gltf_capacity < asset->gltf.size()) return set_error(STURDY_ERROR_BUFFER_TOO_SMALL, "out_gltf is too small");
            std::copy(asset->gltf.begin(), asset->gltf.end(), out_gltf);
        }
        return result;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_vr_render_model_node_states(SturdyEngine engine, uint32_t model, int64_t time_ns, float *out_poses, SturdyBool *out_visible, uint64_t capacity,
                                                                uint64_t *out_count) {
    return with_vr(engine, [&](X::VrRuntime &vr) -> SturdyResult {
        const X::RenderModel *found = vr.find_render_model(model);
        if (found == nullptr) return no_such("the render model", vr);
        auto states = found->node_states(time_ns);
        if (!states) return from_error(states.error());
        if (out_count != nullptr) *out_count = states->size();
        if (out_poses == nullptr && out_visible == nullptr) return STURDY_OK;
        if (capacity < states->size()) return set_error(STURDY_ERROR_BUFFER_TOO_SMALL, "the supplied buffers are too small");
        for (std::size_t i = 0; i < states->size(); ++i) {
            if (out_poses != nullptr) pose_out((*states)[i].pose, out_poses + i * 7, out_poses + i * 7 + 3);
            if (out_visible != nullptr) out_visible[i] = to_bool((*states)[i].visible);
        }
        return STURDY_OK;
    });
}

SturdyResult STURDY_ABI_CALL sturdy_vr_render_model_user_paths(SturdyEngine engine, uint32_t model, char *buffer, uint64_t capacity, uint64_t *out_length) {
    return with_vr(engine, [&](X::VrRuntime &vr) -> SturdyResult {
        const X::RenderModel *found = vr.find_render_model(model);
        if (found == nullptr) return no_such("the render model", vr);
        auto paths = found->user_paths();
        if (!paths) return from_error(paths.error());
        std::string text;
        for (const std::string &path : *paths) text += path + "\n";
        return string_out(text, buffer, capacity, out_length);
    });
}

SturdyResult STURDY_ABI_CALL sturdy_vr_render_model_space(SturdyEngine engine, uint32_t model, uint32_t *out_space) {
    return with_vr(engine, [&](X::VrRuntime &vr) -> SturdyResult {
        if (out_space == nullptr) return invalid("out_space must not be null");
        if (vr.find_render_model(model) == nullptr) return no_such("the render model", vr);
        auto id = vr.create_render_model_space(model);
        if (!id) return from_error(id.error());
        *out_space = *id;
        return STURDY_OK;
    });
}

} // extern "C"
