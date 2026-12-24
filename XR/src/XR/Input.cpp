#include <XR/Input.hpp>

#include <algorithm>
#include <cstring>
#include <format>

namespace SFT::XR {

    namespace {

        [[nodiscard]] XrActionType to_xr(ActionType type) noexcept {
            switch (type) {
                case ActionType::Boolean: return XR_ACTION_TYPE_BOOLEAN_INPUT;
                case ActionType::Float: return XR_ACTION_TYPE_FLOAT_INPUT;
                case ActionType::Vector2: return XR_ACTION_TYPE_VECTOR2F_INPUT;
                case ActionType::Pose: return XR_ACTION_TYPE_POSE_INPUT;
                case ActionType::Haptic: return XR_ACTION_TYPE_VIBRATION_OUTPUT;
            }
            return XR_ACTION_TYPE_BOOLEAN_INPUT;
        }

        template <usize N>
        void copy_name(char (&destination)[N], const std::string &source) {
            std::strncpy(destination, source.c_str(), N - 1);
            destination[N - 1] = '\0';
        }

    } // namespace

    // ---- InputBuilder --------------------------------------------------------------------------------------------------------------------------

    ActionSetId InputBuilder::add_action_set(std::string name, std::string localized_name, u32 priority) {
        sets_.push_back(SetDecl{std::move(name), std::move(localized_name), priority});
        return ActionSetId{static_cast<u32>(sets_.size() - 1)};
    }

    ActionId InputBuilder::add_action(ActionSetId set, ActionDesc desc) {
        if (!set.valid() || set.index >= sets_.size()) {
            return {};
        }
        actions_.push_back(ActionDecl{set.index, std::move(desc)});
        return ActionId{static_cast<u32>(actions_.size() - 1)};
    }

    void InputBuilder::add_profile(InteractionProfile profile) {
        const auto existing = std::ranges::find_if(profiles_, [&](const InteractionProfile &p) { return p.path == profile.path; });
        if (existing == profiles_.end()) {
            profiles_.push_back(std::move(profile));
            return;
        }
        for (Binding &binding : profile.bindings) {
            existing->bindings.push_back(std::move(binding));
        }
        if (existing->required_extension.empty()) {
            existing->required_extension = std::move(profile.required_extension);
        }
    }

    Expected<Input> InputBuilder::attach(const Instance &instance, const Session &session, AttachReport *report) const {
        if (!instance.valid() || !session.valid()) {
            return fail(ErrorKind::Contract, "InputBuilder::attach needs a valid instance and session");
        }
        Input input;
        input.api_ = &instance.api();
        input.parametric_haptics_ = instance.features().haptic_parametric;
        if (input.parametric_haptics_) {
            input.parametric_properties_ = instance.function<PFN_xrHapticParametricGetPropertiesEXT>("xrHapticParametricGetPropertiesEXT");
        }
        input.instance_ = instance.handle();
        input.session_ = session.handle();
        const OpenXrApi &api = *input.api_;

        const auto string_to_path = [&](const std::string &text, XrPath &out) -> Expected<void> {
            if (const XrResult result = api.xrStringToPath(input.instance_, text.c_str(), &out); XR_FAILED(result)) {
                return std::unexpected(runtime_error(api, input.instance_, result, std::format("xrStringToPath(\"{}\")", text)));
            }
            return {};
        };

        for (const SetDecl &decl : sets_) {
            XrActionSetCreateInfo info{XR_TYPE_ACTION_SET_CREATE_INFO};
            copy_name(info.actionSetName, decl.name);
            copy_name(info.localizedActionSetName, decl.localized_name);
            info.priority = decl.priority;
            XrActionSet set = XR_NULL_HANDLE;
            if (const XrResult result = api.xrCreateActionSet(input.instance_, &info, &set); XR_FAILED(result)) {
                return std::unexpected(runtime_error(api, input.instance_, result, std::format("xrCreateActionSet(\"{}\")", decl.name)));
            }
            input.sets_.push_back(set);
        }

        for (const ActionDecl &decl : actions_) {
            std::vector<XrPath> subaction_paths(decl.desc.subaction_paths.size(), XR_NULL_PATH);
            for (usize i = 0; i < subaction_paths.size(); ++i) {
                if (auto converted = string_to_path(decl.desc.subaction_paths[i], subaction_paths[i]); !converted) {
                    return std::unexpected(std::move(converted.error()));
                }
            }
            XrActionCreateInfo info{XR_TYPE_ACTION_CREATE_INFO};
            copy_name(info.actionName, decl.desc.name);
            copy_name(info.localizedActionName, decl.desc.localized_name);
            info.actionType = to_xr(decl.desc.type);
            info.countSubactionPaths = static_cast<u32>(subaction_paths.size());
            info.subactionPaths = subaction_paths.empty() ? nullptr : subaction_paths.data();
            XrAction action = XR_NULL_HANDLE;
            if (const XrResult result = api.xrCreateAction(input.sets_[decl.set], &info, &action); XR_FAILED(result)) {
                return std::unexpected(runtime_error(api, input.instance_, result, std::format("xrCreateAction(\"{}\")", decl.desc.name)));
            }
            input.actions_.push_back(action);
            input.action_set_of_.push_back(decl.set);
        }

        for (const InteractionProfile &profile : profiles_) {
            if (!profile.required_extension.empty() && !instance.has_extension(profile.required_extension)) {
                if (report != nullptr) {
                    report->skipped_profiles.push_back(std::format("{}: extension {} is not enabled", profile.path, profile.required_extension));
                }
                continue;
            }
            XrPath profile_path = XR_NULL_PATH;
            if (auto converted = string_to_path(profile.path, profile_path); !converted) {
                if (report != nullptr) {
                    report->skipped_profiles.push_back(std::format("{}: {}", profile.path, converted.error().message));
                }
                continue;
            }
            std::vector<XrActionSuggestedBinding> suggested;
            bool valid_paths = true;
            for (const Binding &binding : profile.bindings) {
                if (!binding.action.valid() || binding.action.index >= input.actions_.size()) {
                    continue;
                }
                XrPath binding_path = XR_NULL_PATH;
                if (auto converted = string_to_path(binding.path, binding_path); !converted) {
                    if (report != nullptr) {
                        report->skipped_profiles.push_back(std::format("{}: {}", profile.path, converted.error().message));
                    }
                    valid_paths = false;
                    break;
                }
                suggested.push_back(XrActionSuggestedBinding{input.actions_[binding.action.index], binding_path});
            }
            if (!valid_paths || suggested.empty()) {
                continue;
            }
            // Dpad modifications ride on the suggestion through the binding-modification list.
            std::vector<XrInteractionProfileDpadBindingEXT> dpads;
            std::vector<const XrBindingModificationBaseHeaderKHR *> modification_headers;
            XrBindingModificationsKHR modifications{XR_TYPE_BINDING_MODIFICATIONS_KHR};
            if (!profile.dpad_bindings.empty()) {
                if (!instance.features().binding_modification || !instance.features().dpad_binding) {
                    if (report != nullptr) {
                        report->skipped_profiles.push_back(
                            std::format("{}: dpad bindings need XR_KHR_binding_modification and XR_EXT_dpad_binding (bindings suggested without them)", profile.path));
                    }
                } else {
                    for (const DpadBinding &dpad : profile.dpad_bindings) {
                        XrInteractionProfileDpadBindingEXT out{XR_TYPE_INTERACTION_PROFILE_DPAD_BINDING_EXT};
                        if (!dpad.action_set.valid() || dpad.action_set.index >= input.sets_.size() || !string_to_path(dpad.binding_path, out.binding)) {
                            continue;
                        }
                        out.actionSet = input.sets_[dpad.action_set.index];
                        out.forceThreshold = dpad.force_threshold;
                        out.forceThresholdReleased = dpad.force_threshold_released;
                        out.centerRegion = dpad.center_region;
                        out.wedgeAngle = dpad.wedge_angle;
                        out.isSticky = dpad.sticky ? XR_TRUE : XR_FALSE;
                        dpads.push_back(out);
                    }
                    for (const XrInteractionProfileDpadBindingEXT &dpad : dpads) {
                        modification_headers.push_back(reinterpret_cast<const XrBindingModificationBaseHeaderKHR *>(&dpad));
                    }
                    modifications.bindingModificationCount = static_cast<u32>(modification_headers.size());
                    modifications.bindingModifications = modification_headers.data();
                }
            }

            XrInteractionProfileSuggestedBinding info{XR_TYPE_INTERACTION_PROFILE_SUGGESTED_BINDING};
            if (!modification_headers.empty()) {
                info.next = &modifications;
            }
            info.interactionProfile = profile_path;
            info.countSuggestedBindings = static_cast<u32>(suggested.size());
            info.suggestedBindings = suggested.data();
            // A runtime refuses a profile (or one binding of it) it does not implement; that must not stop the others from being used.
            if (const XrResult result = api.xrSuggestInteractionProfileBindings(input.instance_, &info); XR_FAILED(result)) {
                if (report != nullptr) {
                    report->skipped_profiles.push_back(std::format("{}: {}", profile.path, describe_result(api, input.instance_, result)));
                }
                continue;
            }
            if (report != nullptr) {
                report->accepted_profiles.push_back(profile.path);
            }
        }

        XrSessionActionSetsAttachInfo attach{XR_TYPE_SESSION_ACTION_SETS_ATTACH_INFO};
        attach.countActionSets = static_cast<u32>(input.sets_.size());
        attach.actionSets = input.sets_.data();
        if (const XrResult result = api.xrAttachSessionActionSets(input.session_, &attach); XR_FAILED(result)) {
            return std::unexpected(runtime_error(api, input.instance_, result, "xrAttachSessionActionSets"));
        }
        return input;
    }

    // ---- Input ---------------------------------------------------------------------------------------------------------------------------------

    Input::~Input() { destroy(); }

    Input::Input(Input &&other) noexcept
        : api_(other.api_), instance_(other.instance_), session_(other.session_), parametric_haptics_(other.parametric_haptics_),
          parametric_properties_(other.parametric_properties_), sets_(std::move(other.sets_)), actions_(std::move(other.actions_)),
          action_set_of_(std::move(other.action_set_of_)) {
        other.session_ = XR_NULL_HANDLE;
        other.sets_.clear();
        other.actions_.clear();
    }

    Input &Input::operator=(Input &&other) noexcept {
        if (this != &other) {
            destroy();
            path_cache_.clear(); // paths belong to an instance; the new contents may come from another
            api_ = other.api_;
            instance_ = other.instance_;
            session_ = other.session_;
            parametric_haptics_ = other.parametric_haptics_;
            parametric_properties_ = other.parametric_properties_;
            sets_ = std::move(other.sets_);
            actions_ = std::move(other.actions_);
            action_set_of_ = std::move(other.action_set_of_);
            other.session_ = XR_NULL_HANDLE;
            other.sets_.clear();
            other.actions_.clear();
        }
        return *this;
    }

    void Input::destroy() noexcept {
        if (api_ != nullptr) {
            for (XrAction action : actions_) {
                (void)api_->xrDestroyAction(action);
            }
            for (XrActionSet set : sets_) {
                (void)api_->xrDestroyActionSet(set);
            }
        }
        actions_.clear();
        sets_.clear();
        session_ = XR_NULL_HANDLE;
    }

    XrPath Input::path_of(std::string_view path) const {
        if (path.empty()) {
            return XR_NULL_PATH;
        }
        for (const auto &[cached, value] : path_cache_) {
            if (cached == path) {
                return value;
            }
        }
        XrPath out = XR_NULL_PATH;
        const std::string text(path);
        if (XR_FAILED(api_->xrStringToPath(instance_, text.c_str(), &out))) {
            return XR_NULL_PATH;
        }
        path_cache_.emplace_back(text, out);
        return out;
    }

    Expected<void> Input::sync(std::span<const ActionSetId> sets) {
        std::vector<XrActiveActionSet> &active = sync_scratch_;
        active.clear();
        if (sets.empty()) {
            for (XrActionSet set : sets_) {
                active.push_back(XrActiveActionSet{set, XR_NULL_PATH});
            }
        } else {
            for (const ActionSetId id : sets) {
                if (id.valid() && id.index < sets_.size()) {
                    active.push_back(XrActiveActionSet{sets_[id.index], XR_NULL_PATH});
                }
            }
        }
        XrActionsSyncInfo info{XR_TYPE_ACTIONS_SYNC_INFO};
        info.countActiveActionSets = static_cast<u32>(active.size());
        info.activeActionSets = active.data();
        // XR_SESSION_NOT_FOCUSED is a success code: the actions simply read inactive until the session has focus.
        if (const XrResult result = api_->xrSyncActions(session_, &info); XR_FAILED(result)) {
            return std::unexpected(runtime_error(*api_, instance_, result, "xrSyncActions"));
        }
        return {};
    }

    Expected<BooleanState> Input::get_boolean(ActionId action, std::string_view subaction) const {
        if (!action.valid() || action.index >= actions_.size()) {
            return fail(ErrorKind::Contract, "get_boolean given an unknown action");
        }
        XrActionStateGetInfo info{XR_TYPE_ACTION_STATE_GET_INFO};
        info.action = actions_[action.index];
        info.subactionPath = path_of(subaction);
        XrActionStateBoolean state{XR_TYPE_ACTION_STATE_BOOLEAN};
        if (const XrResult result = api_->xrGetActionStateBoolean(session_, &info, &state); XR_FAILED(result)) {
            return std::unexpected(runtime_error(*api_, instance_, result, "xrGetActionStateBoolean"));
        }
        return BooleanState{state.isActive == XR_TRUE, state.currentState == XR_TRUE, state.changedSinceLastSync == XR_TRUE};
    }

    Expected<FloatState> Input::get_float(ActionId action, std::string_view subaction) const {
        if (!action.valid() || action.index >= actions_.size()) {
            return fail(ErrorKind::Contract, "get_float given an unknown action");
        }
        XrActionStateGetInfo info{XR_TYPE_ACTION_STATE_GET_INFO};
        info.action = actions_[action.index];
        info.subactionPath = path_of(subaction);
        XrActionStateFloat state{XR_TYPE_ACTION_STATE_FLOAT};
        if (const XrResult result = api_->xrGetActionStateFloat(session_, &info, &state); XR_FAILED(result)) {
            return std::unexpected(runtime_error(*api_, instance_, result, "xrGetActionStateFloat"));
        }
        return FloatState{.value = state.currentState, .active = state.isActive == XR_TRUE, .changed = state.changedSinceLastSync == XR_TRUE};
    }

    Expected<Vector2State> Input::get_vector2(ActionId action, std::string_view subaction) const {
        if (!action.valid() || action.index >= actions_.size()) {
            return fail(ErrorKind::Contract, "get_vector2 given an unknown action");
        }
        XrActionStateGetInfo info{XR_TYPE_ACTION_STATE_GET_INFO};
        info.action = actions_[action.index];
        info.subactionPath = path_of(subaction);
        XrActionStateVector2f state{XR_TYPE_ACTION_STATE_VECTOR2F};
        if (const XrResult result = api_->xrGetActionStateVector2f(session_, &info, &state); XR_FAILED(result)) {
            return std::unexpected(runtime_error(*api_, instance_, result, "xrGetActionStateVector2f"));
        }
        return Vector2State{state.isActive == XR_TRUE, glm::vec2(state.currentState.x, state.currentState.y), state.changedSinceLastSync == XR_TRUE};
    }

    Expected<bool> Input::pose_active(ActionId action, std::string_view subaction) const {
        if (!action.valid() || action.index >= actions_.size()) {
            return fail(ErrorKind::Contract, "pose_active given an unknown action");
        }
        XrActionStateGetInfo info{XR_TYPE_ACTION_STATE_GET_INFO};
        info.action = actions_[action.index];
        info.subactionPath = path_of(subaction);
        XrActionStatePose state{XR_TYPE_ACTION_STATE_POSE};
        if (const XrResult result = api_->xrGetActionStatePose(session_, &info, &state); XR_FAILED(result)) {
            return std::unexpected(runtime_error(*api_, instance_, result, "xrGetActionStatePose"));
        }
        return state.isActive == XR_TRUE;
    }

    Expected<Space> Input::create_action_space(ActionId action, std::string_view subaction, const Pose &offset) const {
        if (!action.valid() || action.index >= actions_.size()) {
            return fail(ErrorKind::Contract, "create_action_space given an unknown action");
        }
        XrActionSpaceCreateInfo info{XR_TYPE_ACTION_SPACE_CREATE_INFO};
        info.action = actions_[action.index];
        info.subactionPath = path_of(subaction);
        info.poseInActionSpace.orientation = XrQuaternionf{offset.orientation.x, offset.orientation.y, offset.orientation.z, offset.orientation.w};
        info.poseInActionSpace.position = XrVector3f{offset.position.x, offset.position.y, offset.position.z};
        Space space;
        space.api_ = api_;
        space.instance_ = instance_;
        if (const XrResult result = api_->xrCreateActionSpace(session_, &info, &space.handle_); XR_FAILED(result)) {
            space.handle_ = XR_NULL_HANDLE;
            return std::unexpected(runtime_error(*api_, instance_, result, "xrCreateActionSpace"));
        }
        return space;
    }

    Expected<void> Input::vibrate(ActionId action, std::string_view subaction, i64 duration_ns, f32 frequency_hz, f32 amplitude) const {
        if (!action.valid() || action.index >= actions_.size()) {
            return fail(ErrorKind::Contract, "vibrate given an unknown action");
        }
        XrHapticActionInfo info{XR_TYPE_HAPTIC_ACTION_INFO};
        info.action = actions_[action.index];
        info.subactionPath = path_of(subaction);
        XrHapticVibration vibration{XR_TYPE_HAPTIC_VIBRATION};
        vibration.duration = duration_ns;
        vibration.frequency = frequency_hz;
        vibration.amplitude = std::clamp(amplitude, 0.0f, 1.0f);
        if (const XrResult result = api_->xrApplyHapticFeedback(session_, &info, reinterpret_cast<const XrHapticBaseHeader *>(&vibration)); XR_FAILED(result)) {
            return std::unexpected(runtime_error(*api_, instance_, result, "xrApplyHapticFeedback"));
        }
        return {};
    }

    Expected<void> Input::stop_vibration(ActionId action, std::string_view subaction) const {
        if (!action.valid() || action.index >= actions_.size()) {
            return fail(ErrorKind::Contract, "stop_vibration given an unknown action");
        }
        XrHapticActionInfo info{XR_TYPE_HAPTIC_ACTION_INFO};
        info.action = actions_[action.index];
        info.subactionPath = path_of(subaction);
        if (const XrResult result = api_->xrStopHapticFeedback(session_, &info); XR_FAILED(result)) {
            return std::unexpected(runtime_error(*api_, instance_, result, "xrStopHapticFeedback"));
        }
        return {};
    }

    Expected<void> Input::vibrate_parametric(ActionId action, std::string_view subaction, const ParametricHaptic &effect) const {
        if (!parametric_haptics_) {
            return fail(ErrorKind::Unsupported, "parametric haptics need XR_EXT_haptic_parametric, which is not enabled");
        }
        if (!action.valid() || action.index >= actions_.size()) {
            return fail(ErrorKind::Contract, "vibrate_parametric given an unknown action");
        }
        const auto points = [](const std::vector<ParametricPoint> &in) {
            std::vector<XrHapticParametricPointEXT> out;
            out.reserve(in.size());
            for (const ParametricPoint &p : in) {
                out.push_back(XrHapticParametricPointEXT{p.time_ns, std::clamp(p.value, 0.0f, 1.0f)});
            }
            return out;
        };
        const std::vector<XrHapticParametricPointEXT> amplitude = points(effect.amplitude);
        const std::vector<XrHapticParametricPointEXT> frequency = points(effect.frequency);
        std::vector<XrHapticParametricTransientEXT> transients;
        transients.reserve(effect.transients.size());
        for (const ParametricTransient &t : effect.transients) {
            transients.push_back(XrHapticParametricTransientEXT{t.time_ns, std::clamp(t.amplitude, 0.0f, 1.0f), std::clamp(t.frequency, 0.0f, 1.0f)});
        }
        XrHapticParametricVibrationEXT vibration{XR_TYPE_HAPTIC_PARAMETRIC_VIBRATION_EXT};
        vibration.amplitudePointCount = static_cast<u32>(amplitude.size());
        vibration.amplitudePoints = amplitude.empty() ? nullptr : amplitude.data();
        vibration.frequencyPointCount = static_cast<u32>(frequency.size());
        vibration.frequencyPoints = frequency.empty() ? nullptr : frequency.data();
        vibration.transientCount = static_cast<u32>(transients.size());
        vibration.transients = transients.empty() ? nullptr : transients.data();
        vibration.minFrequencyHz = effect.min_frequency_hz;
        vibration.maxFrequencyHz = effect.max_frequency_hz;
        switch (effect.stream_frame) {
            case HapticStreamFrame::None: vibration.streamFrameType = XR_HAPTIC_PARAMETRIC_STREAM_FRAME_TYPE_NONE_EXT; break;
            case HapticStreamFrame::First: vibration.streamFrameType = XR_HAPTIC_PARAMETRIC_STREAM_FRAME_TYPE_FIRST_FRAME_EXT; break;
            case HapticStreamFrame::Intermediate: vibration.streamFrameType = XR_HAPTIC_PARAMETRIC_STREAM_FRAME_TYPE_INTERMEDIATE_FRAME_EXT; break;
            case HapticStreamFrame::Last: vibration.streamFrameType = XR_HAPTIC_PARAMETRIC_STREAM_FRAME_TYPE_LAST_FRAME_EXT; break;
        }
        XrHapticActionInfo info{XR_TYPE_HAPTIC_ACTION_INFO};
        info.action = actions_[action.index];
        info.subactionPath = path_of(subaction);
        if (const XrResult result = api_->xrApplyHapticFeedback(session_, &info, reinterpret_cast<const XrHapticBaseHeader *>(&vibration)); XR_FAILED(result)) {
            return std::unexpected(runtime_error(*api_, instance_, result, "xrApplyHapticFeedback (parametric)"));
        }
        return {};
    }

    Expected<ParametricHapticProperties> Input::parametric_properties(ActionId action, std::string_view subaction) const {
        if (!parametric_haptics_ || parametric_properties_ == nullptr) {
            return fail(ErrorKind::Unsupported, "parametric haptics need XR_EXT_haptic_parametric, which is not enabled");
        }
        if (!action.valid() || action.index >= actions_.size()) {
            return fail(ErrorKind::Contract, "parametric_properties given an unknown action");
        }
        XrHapticActionInfo info{XR_TYPE_HAPTIC_ACTION_INFO};
        info.action = actions_[action.index];
        info.subactionPath = path_of(subaction);
        XrHapticParametricPropertiesEXT properties{XR_TYPE_HAPTIC_PARAMETRIC_PROPERTIES_EXT};
        if (const XrResult result = parametric_properties_(session_, &info, &properties); XR_FAILED(result)) {
            return std::unexpected(runtime_error(*api_, instance_, result, "xrHapticParametricGetPropertiesEXT"));
        }
        return ParametricHapticProperties{properties.idealFrameSubmissionRate, properties.minimumFirstFrameDuration, properties.minFrequencyHz, properties.maxFrequencyHz};
    }

    Expected<std::string> Input::current_profile(std::string_view user_path) const {
        const XrPath path = path_of(user_path);
        if (path == XR_NULL_PATH) {
            return fail(ErrorKind::Contract, std::format("current_profile: \"{}\" is not a valid path", user_path));
        }
        XrInteractionProfileState state{XR_TYPE_INTERACTION_PROFILE_STATE};
        if (const XrResult result = api_->xrGetCurrentInteractionProfile(session_, path, &state); XR_FAILED(result)) {
            return std::unexpected(runtime_error(*api_, instance_, result, "xrGetCurrentInteractionProfile"));
        }
        if (state.interactionProfile == XR_NULL_PATH) {
            return std::string{};
        }
        u32 length = 0;
        if (const XrResult result = api_->xrPathToString(instance_, state.interactionProfile, 0, &length, nullptr); XR_FAILED(result)) {
            return std::unexpected(runtime_error(*api_, instance_, result, "xrPathToString"));
        }
        std::string text(length, '\0');
        if (const XrResult result = api_->xrPathToString(instance_, state.interactionProfile, length, &length, text.data()); XR_FAILED(result)) {
            return std::unexpected(runtime_error(*api_, instance_, result, "xrPathToString"));
        }
        while (!text.empty() && text.back() == '\0') {
            text.pop_back();
        }
        return text;
    }

} // namespace SFT::XR
