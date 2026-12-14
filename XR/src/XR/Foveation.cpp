#include <XR/Foveation.hpp>

#include <format>

namespace SFT::XR {

    namespace {

        [[nodiscard]] XrFoveationLevelFB to_xr(FoveationLevel level) noexcept {
            switch (level) {
                case FoveationLevel::None: return XR_FOVEATION_LEVEL_NONE_FB;
                case FoveationLevel::Low: return XR_FOVEATION_LEVEL_LOW_FB;
                case FoveationLevel::Medium: return XR_FOVEATION_LEVEL_MEDIUM_FB;
                case FoveationLevel::High: return XR_FOVEATION_LEVEL_HIGH_FB;
            }
            return XR_FOVEATION_LEVEL_NONE_FB;
        }

    } // namespace

    RuntimeFoveationSupport runtime_foveation_support(const Instance &instance, const SystemInfo &system) noexcept {
        RuntimeFoveationSupport support;
        support.foveation = instance.has_extension("XR_FB_foveation");
        support.configuration = instance.has_extension("XR_FB_foveation_configuration");
        support.swapchain_update_state = instance.has_extension("XR_FB_swapchain_update_state");
        support.vulkan = instance.has_extension("XR_FB_foveation_vulkan");
        support.eye_tracked_extension = instance.has_extension(XR_META_FOVEATION_EYE_TRACKED_EXTENSION_NAME);
        support.eye_tracked = support.eye_tracked_extension && system.foveation_eye_tracked;
        return support;
    }

    RuntimeFoveation::~RuntimeFoveation() { destroy(); }

    RuntimeFoveation::RuntimeFoveation(RuntimeFoveation &&other) noexcept
        : api_(other.api_), instance_(other.instance_), session_(other.session_), support_(other.support_), create_profile_(other.create_profile_),
          destroy_profile_(other.destroy_profile_), update_swapchain_(other.update_swapchain_), get_eye_tracked_(other.get_eye_tracked_),
          profiles_(std::move(other.profiles_)) {
        other.profiles_.clear();
        other.destroy_profile_ = nullptr;
    }

    RuntimeFoveation &RuntimeFoveation::operator=(RuntimeFoveation &&other) noexcept {
        if (this != &other) {
            destroy();
            api_ = other.api_;
            instance_ = other.instance_;
            session_ = other.session_;
            support_ = other.support_;
            create_profile_ = other.create_profile_;
            destroy_profile_ = other.destroy_profile_;
            update_swapchain_ = other.update_swapchain_;
            get_eye_tracked_ = other.get_eye_tracked_;
            profiles_ = std::move(other.profiles_);
            other.profiles_.clear();
            other.destroy_profile_ = nullptr;
        }
        return *this;
    }

    void RuntimeFoveation::destroy() noexcept {
        if (destroy_profile_ != nullptr) {
            for (XrFoveationProfileFB profile : profiles_) {
                (void)destroy_profile_(profile);
            }
        }
        profiles_.clear();
    }

    Expected<RuntimeFoveation> RuntimeFoveation::create(const Instance &instance, const Session &session, const SystemInfo &system) {
        RuntimeFoveation out;
        out.support_ = runtime_foveation_support(instance, system);
        if (!out.support_.profiles_usable()) {
            return fail(ErrorKind::Unsupported,
                        std::format("runtime foveation needs XR_FB_foveation, XR_FB_foveation_configuration and XR_FB_swapchain_update_state enabled (have: {}{}{})",
                                    out.support_.foveation ? "foveation " : "", out.support_.configuration ? "configuration " : "",
                                    out.support_.swapchain_update_state ? "swapchain_update_state" : ""));
        }
        out.create_profile_ = reinterpret_cast<PFN_xrCreateFoveationProfileFB>(instance.proc("xrCreateFoveationProfileFB"));
        out.destroy_profile_ = reinterpret_cast<PFN_xrDestroyFoveationProfileFB>(instance.proc("xrDestroyFoveationProfileFB"));
        out.update_swapchain_ = reinterpret_cast<PFN_xrUpdateSwapchainFB>(instance.proc("xrUpdateSwapchainFB"));
        if (out.create_profile_ == nullptr || out.destroy_profile_ == nullptr || out.update_swapchain_ == nullptr) {
            return fail(ErrorKind::Unsupported, "the runtime enables XR_FB_foveation but does not provide xrCreateFoveationProfileFB / xrDestroyFoveationProfileFB / xrUpdateSwapchainFB");
        }
        if (out.support_.eye_tracked_extension) {
            out.get_eye_tracked_ = reinterpret_cast<PFN_xrGetFoveationEyeTrackedStateMETA>(instance.proc("xrGetFoveationEyeTrackedStateMETA"));
        }
        out.api_ = &session.api();
        out.instance_ = session.instance_handle();
        out.session_ = session.handle();
        return out;
    }

    Expected<FoveationProfileId> RuntimeFoveation::create_profile(const FoveationProfileDesc &desc) {
        const bool want_eye_tracked = desc.eye_tracked && support_.eye_tracked;
        if (desc.eye_tracked && desc.require_eye_tracking && !support_.eye_tracked) {
            return fail(ErrorKind::Unsupported, "eye-tracked foveation was required but this headset/runtime does not offer XR_META_foveation_eye_tracked");
        }

        // The eye-tracked profile rides on the level profile, which rides on the profile create info.
        XrFoveationEyeTrackedProfileCreateInfoMETA eye_tracked{XR_TYPE_FOVEATION_EYE_TRACKED_PROFILE_CREATE_INFO_META};
        XrFoveationLevelProfileCreateInfoFB level{XR_TYPE_FOVEATION_LEVEL_PROFILE_CREATE_INFO_FB};
        level.level = to_xr(desc.level);
        level.verticalOffset = desc.vertical_offset;
        level.dynamic = desc.dynamic ? XR_FOVEATION_DYNAMIC_LEVEL_ENABLED_FB : XR_FOVEATION_DYNAMIC_DISABLED_FB;
        if (want_eye_tracked) {
            level.next = &eye_tracked;
        }
        XrFoveationProfileCreateInfoFB info{XR_TYPE_FOVEATION_PROFILE_CREATE_INFO_FB};
        info.next = &level;

        XrFoveationProfileFB profile = XR_NULL_HANDLE;
        if (const XrResult result = create_profile_(session_, &info, &profile); XR_FAILED(result)) {
            return std::unexpected(runtime_error(*api_, instance_, result, "xrCreateFoveationProfileFB"));
        }
        profiles_.push_back(profile);
        return FoveationProfileId{static_cast<u32>(profiles_.size() - 1)};
    }

    Expected<void> RuntimeFoveation::apply(const Swapchain &swapchain, FoveationProfileId profile) const {
        if (profile.valid() && profile.index >= profiles_.size()) {
            return fail(ErrorKind::Contract, "apply given a profile that is not this object's");
        }
        XrSwapchainStateFoveationFB state{XR_TYPE_SWAPCHAIN_STATE_FOVEATION_FB};
        state.flags = 0;
        state.profile = profile.valid() ? profiles_[profile.index] : XR_NULL_HANDLE;
        if (const XrResult result = update_swapchain_(swapchain.handle(), reinterpret_cast<const XrSwapchainStateBaseHeaderFB *>(&state)); XR_FAILED(result)) {
            return std::unexpected(runtime_error(*api_, instance_, result, "xrUpdateSwapchainFB"));
        }
        return {};
    }

    Expected<EyeTrackedFoveation> RuntimeFoveation::eye_tracked_state() const {
        if (get_eye_tracked_ == nullptr) {
            return fail(ErrorKind::Unsupported, "XR_META_foveation_eye_tracked is not enabled or the runtime does not provide xrGetFoveationEyeTrackedStateMETA");
        }
        XrFoveationEyeTrackedStateMETA state{XR_TYPE_FOVEATION_EYE_TRACKED_STATE_META};
        if (const XrResult result = get_eye_tracked_(session_, &state); XR_FAILED(result)) {
            return std::unexpected(runtime_error(*api_, instance_, result, "xrGetFoveationEyeTrackedStateMETA"));
        }
        EyeTrackedFoveation out;
        out.valid = (state.flags & XR_FOVEATION_EYE_TRACKED_STATE_VALID_BIT_META) != 0;
        for (int eye = 0; eye < 2; ++eye) {
            out.centers[eye] = glm::vec2(state.foveationCenter[eye].x, state.foveationCenter[eye].y);
        }
        return out;
    }

} // namespace SFT::XR
