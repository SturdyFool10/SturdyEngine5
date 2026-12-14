#include <XR/Session.hpp>

#include <Foundation/Foundation.hpp>

#include <algorithm>
#include <cstring>
#include <format>

namespace SFT::XR {

    namespace {

        [[nodiscard]] SessionState to_session_state(XrSessionState state) noexcept {
            switch (state) {
                case XR_SESSION_STATE_IDLE: return SessionState::Idle;
                case XR_SESSION_STATE_READY: return SessionState::Ready;
                case XR_SESSION_STATE_SYNCHRONIZED: return SessionState::Synchronized;
                case XR_SESSION_STATE_VISIBLE: return SessionState::Visible;
                case XR_SESSION_STATE_FOCUSED: return SessionState::Focused;
                case XR_SESSION_STATE_STOPPING: return SessionState::Stopping;
                case XR_SESSION_STATE_LOSS_PENDING: return SessionState::LossPending;
                case XR_SESSION_STATE_EXITING: return SessionState::Exiting;
                default: return SessionState::Unknown;
            }
        }

        [[nodiscard]] XrPosef to_xr(const Pose &pose) noexcept {
            XrPosef out;
            out.orientation = XrQuaternionf{pose.orientation.x, pose.orientation.y, pose.orientation.z, pose.orientation.w};
            out.position = XrVector3f{pose.position.x, pose.position.y, pose.position.z};
            return out;
        }

        [[nodiscard]] Pose from_xr(const XrPosef &pose) noexcept {
            return Pose{glm::vec3(pose.position.x, pose.position.y, pose.position.z),
                        glm::quat(pose.orientation.w, pose.orientation.x, pose.orientation.y, pose.orientation.z)};
        }

        [[nodiscard]] XrFovf to_xr(const Fov &fov) noexcept { return XrFovf{fov.left, fov.right, fov.up, fov.down}; }

        [[nodiscard]] Fov from_xr(const XrFovf &fov) noexcept { return Fov{fov.angleLeft, fov.angleRight, fov.angleUp, fov.angleDown}; }

        [[nodiscard]] std::optional<Event> poll_one(const OpenXrApi &api, XrInstance instance) {
            XrEventDataBuffer buffer{XR_TYPE_EVENT_DATA_BUFFER};
            const XrResult result = api.xrPollEvent(instance, &buffer);
            if (result != XR_SUCCESS) {
                // XR_EVENT_UNAVAILABLE is the normal "queue is empty" answer; a failure here has nothing useful to report to a caller that is
                // draining a queue, and the next call will see it again.
                if (XR_FAILED(result)) {
                    Foundation::log_warn("xrPollEvent failed: {}", describe_result(api, instance, result));
                }
                return std::nullopt;
            }
            Event event;
            switch (buffer.type) {
                case XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED: {
                    const auto &changed = *reinterpret_cast<const XrEventDataSessionStateChanged *>(&buffer);
                    event.kind = Event::Kind::SessionStateChanged;
                    event.state = to_session_state(changed.state);
                    event.time = changed.time;
                    break;
                }
                case XR_TYPE_EVENT_DATA_INSTANCE_LOSS_PENDING: {
                    const auto &pending = *reinterpret_cast<const XrEventDataInstanceLossPending *>(&buffer);
                    event.kind = Event::Kind::InstanceLossPending;
                    event.time = pending.lossTime;
                    break;
                }
                case XR_TYPE_EVENT_DATA_REFERENCE_SPACE_CHANGE_PENDING:
                    event.kind = Event::Kind::ReferenceSpaceChangePending;
                    break;
                case XR_TYPE_EVENT_DATA_INTERACTION_PROFILE_CHANGED:
                    event.kind = Event::Kind::InteractionProfileChanged;
                    break;
                case XR_TYPE_EVENT_DATA_VISIBILITY_MASK_CHANGED_KHR: {
                    const auto &changed = *reinterpret_cast<const XrEventDataVisibilityMaskChangedKHR *>(&buffer);
                    event.kind = Event::Kind::VisibilityMaskChanged;
                    event.view_index = changed.viewIndex;
                    break;
                }
                case XR_TYPE_EVENT_DATA_PERF_SETTINGS_EXT: {
                    const auto &perf = *reinterpret_cast<const XrEventDataPerfSettingsEXT *>(&buffer);
                    event.kind = Event::Kind::PerfSettings;
                    event.perf_domain = static_cast<i32>(perf.domain);
                    event.perf_from = static_cast<i32>(perf.fromLevel);
                    event.perf_to = static_cast<i32>(perf.toLevel);
                    break;
                }
                case XR_TYPE_EVENT_DATA_INTERACTION_RENDER_MODELS_CHANGED_EXT:
                    event.kind = Event::Kind::InteractionRenderModelsChanged;
                    break;
                case XR_TYPE_EVENT_DATA_USER_PRESENCE_CHANGED_EXT: {
                    const auto &presence = *reinterpret_cast<const XrEventDataUserPresenceChangedEXT *>(&buffer);
                    event.kind = Event::Kind::UserPresenceChanged;
                    event.user_present = presence.isUserPresent == XR_TRUE;
                    break;
                }
                case XR_TYPE_EVENT_DATA_EVENTS_LOST: {
                    const auto &lost = *reinterpret_cast<const XrEventDataEventsLost *>(&buffer);
                    event.kind = Event::Kind::EventsLost;
                    event.lost_count = lost.lostEventCount;
                    break;
                }
                default:
                    event.kind = Event::Kind::Other;
                    break;
            }
            return event;
        }

    } // namespace

    std::vector<std::string> recommended_optional_extensions() {
        return {
            // Khronos and multi-vendor first: these carry the engine's gaze, hand, depth and presence support on any runtime that implements them.
            XR_EXT_EYE_GAZE_INTERACTION_EXTENSION_NAME,
            XR_EXT_USER_PRESENCE_EXTENSION_NAME,
            XR_EXT_HAND_TRACKING_EXTENSION_NAME,
            XR_EXT_HAND_TRACKING_DATA_SOURCE_EXTENSION_NAME,
            XR_KHR_COMPOSITION_LAYER_DEPTH_EXTENSION_NAME,
            XR_KHR_VISIBILITY_MASK_EXTENSION_NAME,
            "XR_KHR_convert_timespec_time",
            // Vendor extensions that add eye-tracked foveation or per-eye gaze on their hardware; a runtime without them simply does not enable them.
            XR_FB_FOVEATION_EXTENSION_NAME,
            "XR_FB_foveation_configuration",
            "XR_FB_swapchain_update_state",
            "XR_FB_foveation_vulkan",
            XR_META_FOVEATION_EYE_TRACKED_EXTENSION_NAME,
            XR_FB_EYE_TRACKING_SOCIAL_EXTENSION_NAME,
            XR_VARJO_QUAD_VIEWS_EXTENSION_NAME,
            XR_VARJO_FOVEATED_RENDERING_EXTENSION_NAME,
            XR_ANDROID_EYE_TRACKING_EXTENSION_NAME,
            "XR_META_vulkan_swapchain_create_info",
            // Valve's Steam Frame controllers (SteamVR falls back to a generic or Oculus Touch binding without it), and the generic controller profile.
            "XR_VALVE_frame_controller_interaction",
            XR_KHR_GENERIC_CONTROLLER_EXTENSION_NAME,
        };
    }

    // ---- Instance ------------------------------------------------------------------------------------------------------------------------------

    Instance::~Instance() { destroy(); }

    Instance::Instance(Instance &&other) noexcept
        : api_(std::move(other.api_)), handle_(other.handle_), runtime_name_(std::move(other.runtime_name_)), runtime_version_(other.runtime_version_),
          enabled_extensions_(std::move(other.enabled_extensions_)), not_offered_(std::move(other.not_offered_)), features_(other.features_) {
        other.handle_ = XR_NULL_HANDLE;
    }

    Instance &Instance::operator=(Instance &&other) noexcept {
        if (this != &other) {
            destroy();
            api_ = std::move(other.api_);
            handle_ = other.handle_;
            runtime_name_ = std::move(other.runtime_name_);
            runtime_version_ = other.runtime_version_;
            enabled_extensions_ = std::move(other.enabled_extensions_);
            not_offered_ = std::move(other.not_offered_);
            features_ = other.features_;
            other.handle_ = XR_NULL_HANDLE;
        }
        return *this;
    }

    void Instance::destroy() noexcept {
        if (handle_ != XR_NULL_HANDLE && api_ != nullptr && api_->xrDestroyInstance != nullptr) {
            (void)api_->xrDestroyInstance(handle_);
        }
        handle_ = XR_NULL_HANDLE;
    }

    Expected<std::vector<std::string>> Instance::available_extensions(PFN_xrGetInstanceProcAddr get_proc_addr) {
        auto api = OpenXrApi::load_global(get_proc_addr);
        if (!api) {
            return std::unexpected(std::move(api.error()));
        }
        u32 count = 0;
        XrResult result = api->xrEnumerateInstanceExtensionProperties(nullptr, 0, &count, nullptr);
        if (XR_FAILED(result)) {
            return std::unexpected(runtime_error(*api, XR_NULL_HANDLE, result, "xrEnumerateInstanceExtensionProperties"));
        }
        std::vector<XrExtensionProperties> properties(count, XrExtensionProperties{XR_TYPE_EXTENSION_PROPERTIES});
        result = api->xrEnumerateInstanceExtensionProperties(nullptr, count, &count, properties.data());
        if (XR_FAILED(result)) {
            return std::unexpected(runtime_error(*api, XR_NULL_HANDLE, result, "xrEnumerateInstanceExtensionProperties"));
        }
        std::vector<std::string> names;
        names.reserve(count);
        for (u32 i = 0; i < count; ++i) {
            names.emplace_back(properties[i].extensionName);
        }
        return names;
    }

    Expected<Instance> Instance::create(PFN_xrGetInstanceProcAddr get_proc_addr, const InstanceDesc &desc) {
        auto global = OpenXrApi::load_global(get_proc_addr);
        if (!global) {
            return std::unexpected(std::move(global.error()));
        }
        auto available = available_extensions(get_proc_addr);
        if (!available) {
            return std::unexpected(std::move(available.error()));
        }
        const auto offered = [&](const std::string &name) { return std::ranges::find(*available, name) != available->end(); };

        std::vector<std::string> enabled;
        for (const std::string &name : desc.required_extensions) {
            if (!offered(name)) {
                return fail(ErrorKind::Unsupported, std::format("the OpenXR runtime does not offer the required extension {}", name));
            }
            enabled.push_back(name);
        }
        // Everything else is "when offered": the engine's defaults (minus what the application turned off), the extensions of requested features, and what the
        // application listed by name or as opt-in. What the runtime does not offer is remembered for the startup log, never an error.
        std::vector<std::string> wanted;
        if (desc.enable_defaults) {
            for (std::string &name : default_extensions()) {
                if (std::ranges::find(desc.disabled_extensions, name) == desc.disabled_extensions.end()) {
                    wanted.push_back(std::move(name));
                }
            }
        }
        for (const Feature feature : desc.features) {
            for (std::string &name : extensions_for(feature)) {
                wanted.push_back(std::move(name));
            }
        }
        wanted.insert(wanted.end(), desc.optional_extensions.begin(), desc.optional_extensions.end());
        wanted.insert(wanted.end(), desc.opt_in_extensions.begin(), desc.opt_in_extensions.end());
        std::vector<std::string> not_offered;
        for (std::string &name : wanted) {
            if (std::ranges::find(enabled, name) != enabled.end()) {
                continue;
            }
            if (offered(name)) {
                enabled.push_back(std::move(name));
            } else if (std::ranges::find(not_offered, name) == not_offered.end()) {
                not_offered.push_back(std::move(name));
            }
        }
        std::vector<const char *> enabled_names;
        enabled_names.reserve(enabled.size());
        for (const std::string &name : enabled) {
            enabled_names.push_back(name.c_str());
        }

        XrInstanceCreateInfo info{XR_TYPE_INSTANCE_CREATE_INFO};
        std::strncpy(info.applicationInfo.applicationName, desc.application_name.c_str(), XR_MAX_APPLICATION_NAME_SIZE - 1);
        info.applicationInfo.applicationVersion = desc.application_version;
        std::strncpy(info.applicationInfo.engineName, desc.engine_name.c_str(), XR_MAX_ENGINE_NAME_SIZE - 1);
        info.applicationInfo.engineVersion = desc.engine_version;
        info.applicationInfo.apiVersion = XR_API_VERSION_1_0;
        info.enabledExtensionCount = static_cast<u32>(enabled_names.size());
        info.enabledExtensionNames = enabled_names.data();

        Instance instance;
        instance.api_ = std::make_unique<OpenXrApi>(*global);
        const XrResult created = instance.api_->xrCreateInstance(&info, &instance.handle_);
        if (XR_FAILED(created)) {
            instance.handle_ = XR_NULL_HANDLE;
            return std::unexpected(runtime_error(*instance.api_, XR_NULL_HANDLE, created, "xrCreateInstance"));
        }
        if (auto bound = instance.api_->bind_instance(instance.handle_); !bound) {
            return std::unexpected(std::move(bound.error())); // the instance is destroyed by ~Instance
        }

        XrInstanceProperties properties{XR_TYPE_INSTANCE_PROPERTIES};
        if (XR_SUCCEEDED(instance.api_->xrGetInstanceProperties(instance.handle_, &properties))) {
            instance.runtime_name_ = properties.runtimeName;
            instance.runtime_version_ = properties.runtimeVersion;
        }
        instance.enabled_extensions_ = std::move(enabled);
        instance.not_offered_ = std::move(not_offered);
        instance.features_ = features_from_extensions(instance.enabled_extensions_);
        Foundation::log_info("OpenXR runtime '{}' (version {}.{}.{}), {} extension(s) enabled", instance.runtime_name_,
                             XR_VERSION_MAJOR(instance.runtime_version_), XR_VERSION_MINOR(instance.runtime_version_),
                             XR_VERSION_PATCH(instance.runtime_version_), instance.enabled_extensions_.size());
        return instance;
    }

    PFN_xrVoidFunction Instance::proc(const char *name) const {
        PFN_xrVoidFunction function = nullptr;
        if (handle_ == XR_NULL_HANDLE || XR_FAILED(api_->xrGetInstanceProcAddr(handle_, name, &function))) {
            return nullptr;
        }
        return function;
    }

    std::string Instance::describe_extensions() const {
        std::string text = std::format("{} extension(s) enabled", enabled_extensions_.size());
        for (const std::string &name : enabled_extensions_) {
            text += std::format("\n  + {}", name);
        }
        for (const std::string &name : not_offered_) {
            text += std::format("\n  - {} (not offered by this runtime)", name);
        }
        return text;
    }

    bool Instance::has_extension(std::string_view name) const noexcept {
        return std::ranges::any_of(enabled_extensions_, [&](const std::string &enabled) { return enabled == name; });
    }

    Expected<SystemInfo> Instance::get_head_mounted_system() const {
        XrSystemGetInfo get_info{XR_TYPE_SYSTEM_GET_INFO};
        get_info.formFactor = XR_FORM_FACTOR_HEAD_MOUNTED_DISPLAY;
        XrSystemId system = XR_NULL_SYSTEM_ID;
        if (const XrResult result = api_->xrGetSystem(handle_, &get_info, &system); XR_FAILED(result)) {
            return std::unexpected(runtime_error(*api_, handle_, result, "xrGetSystem"));
        }
        // Capability structs are chained only for extensions that are enabled: a runtime may reject an unknown struct in the chain.
        XrSystemProperties properties{XR_TYPE_SYSTEM_PROPERTIES};
        XrSystemEyeGazeInteractionPropertiesEXT eye_gaze{XR_TYPE_SYSTEM_EYE_GAZE_INTERACTION_PROPERTIES_EXT};
        XrSystemUserPresencePropertiesEXT presence{XR_TYPE_SYSTEM_USER_PRESENCE_PROPERTIES_EXT};
        const bool has_eye_gaze = has_extension(XR_EXT_EYE_GAZE_INTERACTION_EXTENSION_NAME);
        const bool has_presence = has_extension(XR_EXT_USER_PRESENCE_EXTENSION_NAME);
        XrSystemFoveationEyeTrackedPropertiesMETA foveation_eye_tracked{XR_TYPE_SYSTEM_FOVEATION_EYE_TRACKED_PROPERTIES_META};
        const bool has_foveation_eye_tracked = has_extension(XR_META_FOVEATION_EYE_TRACKED_EXTENSION_NAME);
        XrSystemHandTrackingPropertiesEXT hand_tracking{XR_TYPE_SYSTEM_HAND_TRACKING_PROPERTIES_EXT};
        const bool has_hand_tracking = has_extension(XR_EXT_HAND_TRACKING_EXTENSION_NAME);
        XrSystemHapticParametricPropertiesEXT haptic_parametric{XR_TYPE_SYSTEM_HAPTIC_PARAMETRIC_PROPERTIES_EXT};
        const bool has_haptic_parametric = has_extension("XR_EXT_haptic_parametric");
        void **tail = &properties.next;
        if (has_hand_tracking) {
            *tail = &hand_tracking;
            tail = &hand_tracking.next;
        }
        if (has_haptic_parametric) {
            *tail = &haptic_parametric;
            tail = &haptic_parametric.next;
        }
        if (has_eye_gaze) {
            *tail = &eye_gaze;
            tail = &eye_gaze.next;
        }
        if (has_presence) {
            *tail = &presence;
            tail = &presence.next;
        }
        if (has_foveation_eye_tracked) {
            *tail = &foveation_eye_tracked;
            tail = &foveation_eye_tracked.next;
        }
        if (const XrResult result = api_->xrGetSystemProperties(handle_, system, &properties); XR_FAILED(result)) {
            return std::unexpected(runtime_error(*api_, handle_, result, "xrGetSystemProperties"));
        }
        SystemInfo info;
        info.id = system;
        info.name = properties.systemName;
        info.vendor_id = properties.vendorId;
        info.max_swapchain_width = properties.graphicsProperties.maxSwapchainImageWidth;
        info.max_swapchain_height = properties.graphicsProperties.maxSwapchainImageHeight;
        info.max_layers = properties.graphicsProperties.maxLayerCount;
        info.orientation_tracking = properties.trackingProperties.orientationTracking == XR_TRUE;
        info.position_tracking = properties.trackingProperties.positionTracking == XR_TRUE;
        info.eye_gaze_interaction = has_eye_gaze && eye_gaze.supportsEyeGazeInteraction == XR_TRUE;
        info.user_presence = has_presence && presence.supportsUserPresence == XR_TRUE;
        info.foveation_eye_tracked = has_foveation_eye_tracked && foveation_eye_tracked.supportsFoveationEyeTracked == XR_TRUE;
        info.hand_tracking = has_hand_tracking && hand_tracking.supportsHandTracking == XR_TRUE;
        info.haptic_parametric = has_haptic_parametric && haptic_parametric.supportsParametricHaptics == XR_TRUE;
        return info;
    }

    Expected<ViewConfiguration> Instance::get_view_configuration(XrSystemId system) const {
        u32 type_count = 0;
        if (const XrResult result = api_->xrEnumerateViewConfigurations(handle_, system, 0, &type_count, nullptr); XR_FAILED(result)) {
            return std::unexpected(runtime_error(*api_, handle_, result, "xrEnumerateViewConfigurations"));
        }
        std::vector<XrViewConfigurationType> types(type_count);
        if (const XrResult result = api_->xrEnumerateViewConfigurations(handle_, system, type_count, &type_count, types.data()); XR_FAILED(result)) {
            return std::unexpected(runtime_error(*api_, handle_, result, "xrEnumerateViewConfigurations"));
        }
        if (std::ranges::find(types, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO) == types.end()) {
            return fail(ErrorKind::Unsupported, "the headset does not offer a primary stereo view configuration");
        }

        ViewConfiguration configuration;
        configuration.type = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
        u32 view_count = 0;
        if (const XrResult result = api_->xrEnumerateViewConfigurationViews(handle_, system, configuration.type, 0, &view_count, nullptr); XR_FAILED(result)) {
            return std::unexpected(runtime_error(*api_, handle_, result, "xrEnumerateViewConfigurationViews"));
        }
        std::vector<XrViewConfigurationView> views(view_count, XrViewConfigurationView{XR_TYPE_VIEW_CONFIGURATION_VIEW});
        if (const XrResult result = api_->xrEnumerateViewConfigurationViews(handle_, system, configuration.type, view_count, &view_count, views.data());
            XR_FAILED(result)) {
            return std::unexpected(runtime_error(*api_, handle_, result, "xrEnumerateViewConfigurationViews"));
        }
        if (view_count == 0 || view_count > max_views) {
            return fail(ErrorKind::Unsupported, std::format("the headset reports {} views; between 1 and {} are supported", view_count, max_views));
        }
        for (const XrViewConfigurationView &view : views) {
            configuration.views.push_back(ViewConfigurationView{view.recommendedImageRectWidth, view.recommendedImageRectHeight,
                                                                view.recommendedSwapchainSampleCount, view.maxImageRectWidth, view.maxImageRectHeight,
                                                                view.maxSwapchainSampleCount});
        }
        return configuration;
    }

    Expected<std::vector<XrEnvironmentBlendMode>> Instance::get_blend_modes(XrSystemId system, XrViewConfigurationType view_configuration) const {
        u32 count = 0;
        if (const XrResult result = api_->xrEnumerateEnvironmentBlendModes(handle_, system, view_configuration, 0, &count, nullptr); XR_FAILED(result)) {
            return std::unexpected(runtime_error(*api_, handle_, result, "xrEnumerateEnvironmentBlendModes"));
        }
        std::vector<XrEnvironmentBlendMode> modes(count);
        if (const XrResult result = api_->xrEnumerateEnvironmentBlendModes(handle_, system, view_configuration, count, &count, modes.data());
            XR_FAILED(result)) {
            return std::unexpected(runtime_error(*api_, handle_, result, "xrEnumerateEnvironmentBlendModes"));
        }
        modes.resize(count);
        return modes;
    }

    std::optional<Event> Instance::poll_event() { return handle_ == XR_NULL_HANDLE ? std::nullopt : poll_one(*api_, handle_); }

    // ---- Space ---------------------------------------------------------------------------------------------------------------------------------

    Space::~Space() { destroy(); }

    Space::Space(Space &&other) noexcept : api_(other.api_), instance_(other.instance_), handle_(other.handle_) { other.handle_ = XR_NULL_HANDLE; }

    Space &Space::operator=(Space &&other) noexcept {
        if (this != &other) {
            destroy();
            api_ = other.api_;
            instance_ = other.instance_;
            handle_ = other.handle_;
            other.handle_ = XR_NULL_HANDLE;
        }
        return *this;
    }

    Expected<SpaceLocation> Space::locate(const Space &base, i64 time, bool eye_gaze_sample_time) const {
        XrEyeGazeSampleTimeEXT gaze_time{XR_TYPE_EYE_GAZE_SAMPLE_TIME_EXT};
        XrSpaceLocation location{XR_TYPE_SPACE_LOCATION};
        if (eye_gaze_sample_time) {
            location.next = &gaze_time;
        }
        if (const XrResult result = api_->xrLocateSpace(handle_, base.handle(), time, &location); XR_FAILED(result)) {
            return std::unexpected(runtime_error(*api_, instance_, result, "xrLocateSpace"));
        }
        SpaceLocation out;
        out.pose = from_xr(location.pose);
        out.orientation_valid = (location.locationFlags & XR_SPACE_LOCATION_ORIENTATION_VALID_BIT) != 0;
        out.position_valid = (location.locationFlags & XR_SPACE_LOCATION_POSITION_VALID_BIT) != 0;
        out.orientation_tracked = (location.locationFlags & XR_SPACE_LOCATION_ORIENTATION_TRACKED_BIT) != 0;
        out.position_tracked = (location.locationFlags & XR_SPACE_LOCATION_POSITION_TRACKED_BIT) != 0;
        out.sample_time = eye_gaze_sample_time ? gaze_time.time : 0;
        return out;
    }

    void Space::destroy() noexcept {
        if (handle_ != XR_NULL_HANDLE && api_ != nullptr) {
            (void)api_->xrDestroySpace(handle_);
        }
        handle_ = XR_NULL_HANDLE;
    }

    // ---- Swapchain -----------------------------------------------------------------------------------------------------------------------------

    Swapchain::~Swapchain() { destroy(); }

    Swapchain::Swapchain(Swapchain &&other) noexcept
        : api_(other.api_), instance_(other.instance_), handle_(other.handle_), desc_(other.desc_), images_(std::move(other.images_)),
          density_maps_(std::move(other.density_maps_)) {
        other.handle_ = XR_NULL_HANDLE;
    }

    Swapchain &Swapchain::operator=(Swapchain &&other) noexcept {
        if (this != &other) {
            destroy();
            api_ = other.api_;
            instance_ = other.instance_;
            handle_ = other.handle_;
            desc_ = other.desc_;
            images_ = std::move(other.images_);
            density_maps_ = std::move(other.density_maps_);
            other.handle_ = XR_NULL_HANDLE;
        }
        return *this;
    }

    void Swapchain::destroy() noexcept {
        if (handle_ != XR_NULL_HANDLE && api_ != nullptr) {
            (void)api_->xrDestroySwapchain(handle_);
        }
        handle_ = XR_NULL_HANDLE;
    }

    Expected<u32> Swapchain::acquire() {
        XrSwapchainImageAcquireInfo info{XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO};
        u32 index = 0;
        if (const XrResult result = api_->xrAcquireSwapchainImage(handle_, &info, &index); XR_FAILED(result)) {
            return std::unexpected(runtime_error(*api_, instance_, result, "xrAcquireSwapchainImage"));
        }
        if (index >= images_.size()) {
            return fail(ErrorKind::Runtime, std::format("xrAcquireSwapchainImage returned image {} of {}", index, images_.size()));
        }
        return index;
    }

    Expected<void> Swapchain::wait(i64 timeout_ns) {
        XrSwapchainImageWaitInfo info{XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO};
        info.timeout = timeout_ns < 0 ? XR_INFINITE_DURATION : timeout_ns;
        if (const XrResult result = api_->xrWaitSwapchainImage(handle_, &info); XR_FAILED(result) || result == XR_TIMEOUT_EXPIRED) {
            return std::unexpected(runtime_error(*api_, instance_, result, "xrWaitSwapchainImage"));
        }
        return {};
    }

    Expected<void> Swapchain::release() {
        XrSwapchainImageReleaseInfo info{XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO};
        if (const XrResult result = api_->xrReleaseSwapchainImage(handle_, &info); XR_FAILED(result)) {
            return std::unexpected(runtime_error(*api_, instance_, result, "xrReleaseSwapchainImage"));
        }
        return {};
    }

    // ---- Session -------------------------------------------------------------------------------------------------------------------------------

    Session::~Session() { destroy(); }

    Session::Session(Session &&other) noexcept
        : api_(other.api_), instance_(other.instance_), backend_(other.backend_), handle_(other.handle_), view_type_(other.view_type_),
          view_count_(other.view_count_), state_(other.state_), running_(other.running_), frame_discarded_(other.frame_discarded_), stage_(other.stage_),
          features_(other.features_) {
        other.handle_ = XR_NULL_HANDLE;
        other.running_ = false;
    }

    Session &Session::operator=(Session &&other) noexcept {
        if (this != &other) {
            destroy();
            api_ = other.api_;
            instance_ = other.instance_;
            backend_ = other.backend_;
            handle_ = other.handle_;
            view_type_ = other.view_type_;
            view_count_ = other.view_count_;
            state_ = other.state_;
            running_ = other.running_;
            frame_discarded_ = other.frame_discarded_;
            stage_ = other.stage_;
            features_ = other.features_;
            other.handle_ = XR_NULL_HANDLE;
            other.running_ = false;
        }
        return *this;
    }

    void Session::destroy() noexcept {
        if (handle_ != XR_NULL_HANDLE && api_ != nullptr) {
            if (running_) {
                (void)api_->xrEndSession(handle_);
            }
            (void)api_->xrDestroySession(handle_);
        }
        handle_ = XR_NULL_HANDLE;
        running_ = false;
        stage_ = FrameStage::None;
    }

    Expected<Session> Session::create(const Instance &instance, const SystemInfo &system, const ViewConfiguration &view_configuration,
                                      const GraphicsBackend &backend, const void *graphics_binding) {
        if (!instance.valid()) {
            return fail(ErrorKind::Contract, "Session::create needs a valid instance");
        }
        if (view_configuration.views.empty() || view_configuration.views.size() > max_views) {
            return fail(ErrorKind::Contract, "Session::create needs a view configuration with 1 to 4 views");
        }
        XrSessionCreateInfo info{XR_TYPE_SESSION_CREATE_INFO};
        info.next = graphics_binding;
        info.systemId = system.id;

        Session session;
        session.api_ = &instance.api();
        session.instance_ = instance.handle();
        session.backend_ = &backend;
        session.view_type_ = view_configuration.type;
        session.view_count_ = static_cast<u32>(view_configuration.views.size());
        session.features_ = instance.features();
        if (const XrResult result = session.api_->xrCreateSession(session.instance_, &info, &session.handle_); XR_FAILED(result)) {
            session.handle_ = XR_NULL_HANDLE;
            return std::unexpected(runtime_error(*session.api_, session.instance_, result, "xrCreateSession"));
        }
        return session;
    }

    Expected<void> Session::handle_event(const Event &event, SessionUpdate &update) {
        switch (event.kind) {
            case Event::Kind::InstanceLossPending:
                update.lost = true;
                return {};
            case Event::Kind::EventsLost:
                update.events_lost += event.lost_count;
                return {};
            case Event::Kind::UserPresenceChanged:
                update.user_present_changed = true;
                update.user_present = event.user_present;
                return {};
            case Event::Kind::InteractionProfileChanged:
                update.interaction_profile_changed = true;
                return {};
            case Event::Kind::VisibilityMaskChanged:
                if (event.view_index < 32) {
                    update.visibility_mask_changed_views |= 1u << event.view_index;
                }
                return {};
            case Event::Kind::PerfSettings:
                update.performance_changes.push_back(SessionUpdate::PerfChange{event.perf_domain, event.perf_from, event.perf_to});
                return {};
            case Event::Kind::InteractionRenderModelsChanged:
                update.render_models_changed = true;
                return {};
            case Event::Kind::SessionStateChanged:
                break;
            default:
                return {};
        }

        const SessionState previous = state_;
        state_ = event.state;
        const auto focused = [](SessionState s) { return s == SessionState::Focused; };
        if (focused(previous) != focused(state_)) {
            update.focus_changed = true;
        }
        switch (state_) {
            case SessionState::Ready: {
                if (!running_) {
                    XrSessionBeginInfo begin{XR_TYPE_SESSION_BEGIN_INFO};
                    begin.primaryViewConfigurationType = view_type_;
                    if (const XrResult result = api_->xrBeginSession(handle_, &begin); XR_FAILED(result)) {
                        return std::unexpected(runtime_error(*api_, instance_, result, "xrBeginSession"));
                    }
                    running_ = true;
                    update.started = true;
                }
                break;
            }
            case SessionState::Stopping: {
                if (running_) {
                    // A frame that was waited or begun is abandoned by ending the session; the runtime accepts that.
                    running_ = false;
                    stage_ = FrameStage::None;
                    if (const XrResult result = api_->xrEndSession(handle_); XR_FAILED(result)) {
                        return std::unexpected(runtime_error(*api_, instance_, result, "xrEndSession"));
                    }
                    update.stopped = true;
                }
                break;
            }
            case SessionState::LossPending:
                update.lost = true;
                break;
            case SessionState::Exiting:
                update.exit_requested = true;
                break;
            default:
                break;
        }
        return {};
    }

    Expected<SessionUpdate> Session::update() {
        SessionUpdate update;
        while (const std::optional<Event> event = poll_one(*api_, instance_)) {
            if (auto handled = handle_event(*event, update); !handled) {
                return std::unexpected(std::move(handled.error()));
            }
        }
        return update;
    }

    Expected<void> Session::request_exit() {
        if (const XrResult result = api_->xrRequestExitSession(handle_); XR_FAILED(result)) {
            return std::unexpected(runtime_error(*api_, instance_, result, "xrRequestExitSession"));
        }
        return {};
    }

    Expected<std::vector<i64>> Session::swapchain_formats() const {
        u32 count = 0;
        if (const XrResult result = api_->xrEnumerateSwapchainFormats(handle_, 0, &count, nullptr); XR_FAILED(result)) {
            return std::unexpected(runtime_error(*api_, instance_, result, "xrEnumerateSwapchainFormats"));
        }
        std::vector<i64> formats(count);
        if (const XrResult result = api_->xrEnumerateSwapchainFormats(handle_, count, &count, formats.data()); XR_FAILED(result)) {
            return std::unexpected(runtime_error(*api_, instance_, result, "xrEnumerateSwapchainFormats"));
        }
        formats.resize(count);
        return formats;
    }

    Expected<i64> Session::pick_swapchain_format(std::span<const i64> preferred) const {
        auto formats = swapchain_formats();
        if (!formats) {
            return std::unexpected(std::move(formats.error()));
        }
        for (const i64 wanted : preferred) {
            if (std::ranges::find(*formats, wanted) != formats->end()) {
                return wanted;
            }
        }
        if (formats->empty()) {
            return fail(ErrorKind::Unsupported, "the runtime lists no swapchain formats");
        }
        return formats->front();
    }

    Expected<Swapchain> Session::create_swapchain(const SwapchainDesc &desc) const {
        XrSwapchainCreateInfo info{XR_TYPE_SWAPCHAIN_CREATE_INFO};
        info.usageFlags = (desc.color ? XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT : XR_SWAPCHAIN_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT) |
                          (desc.sampled ? XR_SWAPCHAIN_USAGE_SAMPLED_BIT : 0);
        info.format = desc.format;
        info.sampleCount = desc.sample_count;
        info.width = desc.width;
        info.height = desc.height;
        info.faceCount = desc.face_count == 6 ? 6 : 1;
        info.arraySize = desc.array_size;
        info.mipCount = desc.mip_count;

        // A foveated swapchain asks the runtime for density-map support at creation; the structure is only legal with XR_FB_foveation enabled.
        XrSwapchainCreateInfoFoveationFB foveation_info{XR_TYPE_SWAPCHAIN_CREATE_INFO_FOVEATION_FB};
        foveation_info.flags = XR_SWAPCHAIN_CREATE_FOVEATION_FRAGMENT_DENSITY_MAP_BIT_FB;
        if (desc.foveation_density_map) {
            info.next = &foveation_info;
        }

        Swapchain swapchain;
        swapchain.api_ = api_;
        swapchain.instance_ = instance_;
        swapchain.desc_ = desc;
        if (const XrResult result = api_->xrCreateSwapchain(handle_, &info, &swapchain.handle_); XR_FAILED(result)) {
            swapchain.handle_ = XR_NULL_HANDLE;
            return std::unexpected(runtime_error(*api_, instance_, result, "xrCreateSwapchain"));
        }

        // The image struct is the graphics API's, so it is enumerated as raw bytes of the backend's element size, each tagged with its type.
        u32 image_count = 0;
        if (const XrResult result = api_->xrEnumerateSwapchainImages(swapchain.handle_, 0, &image_count, nullptr); XR_FAILED(result)) {
            return std::unexpected(runtime_error(*api_, instance_, result, "xrEnumerateSwapchainImages"));
        }
        const usize stride = backend_->swapchain_image_size();
        std::vector<std::byte> storage(stride * image_count);
        // With a foveated swapchain the API's density-map structure is chained to each image so the runtime fills it in the same call.
        const usize density_stride = desc.foveation_density_map ? backend_->density_map_struct_size() : 0;
        std::vector<std::byte> density_storage(density_stride * image_count);
        for (u32 i = 0; i < image_count; ++i) {
            auto *header = reinterpret_cast<XrSwapchainImageBaseHeader *>(storage.data() + stride * i);
            header->type = backend_->swapchain_image_type();
            header->next = nullptr;
            if (density_stride != 0) {
                auto *density = reinterpret_cast<XrBaseOutStructure *>(density_storage.data() + density_stride * i);
                density->type = backend_->density_map_struct_type();
                density->next = nullptr;
                header->next = density;
            }
        }
        if (const XrResult result = api_->xrEnumerateSwapchainImages(swapchain.handle_, image_count, &image_count,
                                                                      reinterpret_cast<XrSwapchainImageBaseHeader *>(storage.data()));
            XR_FAILED(result)) {
            return std::unexpected(runtime_error(*api_, instance_, result, "xrEnumerateSwapchainImages"));
        }
        swapchain.images_.reserve(image_count);
        for (u32 i = 0; i < image_count; ++i) {
            swapchain.images_.push_back(backend_->native_image(*reinterpret_cast<const XrSwapchainImageBaseHeader *>(storage.data() + stride * i)));
            if (density_stride != 0) {
                swapchain.density_maps_.push_back(backend_->density_map_image(*reinterpret_cast<const XrBaseInStructure *>(density_storage.data() + density_stride * i)));
            }
        }
        return swapchain;
    }

    Expected<Space> Session::create_reference_space(ReferenceSpace type, const Pose &offset) const {
        XrReferenceSpaceCreateInfo info{XR_TYPE_REFERENCE_SPACE_CREATE_INFO};
        switch (type) {
            case ReferenceSpace::View: info.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_VIEW; break;
            case ReferenceSpace::Local: info.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_LOCAL; break;
            case ReferenceSpace::Stage: info.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_STAGE; break;
            case ReferenceSpace::LocalFloor:
                if (!features_.local_floor) {
                    return fail(ErrorKind::Unsupported, "a local-floor space needs XR_EXT_local_floor, which is not enabled (the runtime does not offer it, or it was disabled)");
                }
                info.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_LOCAL_FLOOR_EXT;
                break;
        }
        info.poseInReferenceSpace = to_xr(offset);
        Space space;
        space.api_ = api_;
        space.instance_ = instance_;
        if (const XrResult result = api_->xrCreateReferenceSpace(handle_, &info, &space.handle_); XR_FAILED(result)) {
            space.handle_ = XR_NULL_HANDLE;
            return std::unexpected(runtime_error(*api_, instance_, result, "xrCreateReferenceSpace"));
        }
        return space;
    }

    Expected<FrameState> Session::wait_frame() {
        if (!running_) {
            return fail(ErrorKind::Contract, "wait_frame called while the session is not running");
        }
        if (stage_ != FrameStage::None) {
            return fail(ErrorKind::Contract, "wait_frame called while the previous frame has not been ended");
        }
        XrFrameWaitInfo wait_info{XR_TYPE_FRAME_WAIT_INFO};
        XrFrameState state{XR_TYPE_FRAME_STATE};
        if (const XrResult result = api_->xrWaitFrame(handle_, &wait_info, &state); XR_FAILED(result)) {
            return std::unexpected(runtime_error(*api_, instance_, result, "xrWaitFrame"));
        }
        stage_ = FrameStage::Waited;
        return FrameState{state.predictedDisplayTime, state.predictedDisplayPeriod, state.shouldRender == XR_TRUE};
    }

    Expected<void> Session::begin_frame() {
        if (stage_ != FrameStage::Waited) {
            return fail(ErrorKind::Contract, "begin_frame called without a preceding wait_frame");
        }
        XrFrameBeginInfo begin_info{XR_TYPE_FRAME_BEGIN_INFO};
        const XrResult result = api_->xrBeginFrame(handle_, &begin_info);
        if (XR_FAILED(result)) {
            return std::unexpected(runtime_error(*api_, instance_, result, "xrBeginFrame"));
        }
        frame_discarded_ = result == XR_FRAME_DISCARDED;
        stage_ = FrameStage::Begun;
        return {};
    }

    Expected<LocatedViews> Session::locate_views(const Space &space, i64 display_time) const {
        XrViewLocateInfo locate{XR_TYPE_VIEW_LOCATE_INFO};
        locate.viewConfigurationType = view_type_;
        locate.displayTime = display_time;
        locate.space = space.handle();
        XrViewState view_state{XR_TYPE_VIEW_STATE};
        std::array<XrView, max_views> views;
        views.fill(XrView{XR_TYPE_VIEW});
        u32 count = 0;
        if (const XrResult result = api_->xrLocateViews(handle_, &locate, &view_state, view_count_, &count, views.data()); XR_FAILED(result)) {
            return std::unexpected(runtime_error(*api_, instance_, result, "xrLocateViews"));
        }
        LocatedViews located;
        located.orientation_valid = (view_state.viewStateFlags & XR_VIEW_STATE_ORIENTATION_VALID_BIT) != 0;
        located.position_valid = (view_state.viewStateFlags & XR_VIEW_STATE_POSITION_VALID_BIT) != 0;
        located.views.count = std::min<u32>(count, max_views);
        for (u32 i = 0; i < located.views.count; ++i) {
            located.views.eyes[i] = EyeView{from_xr(views[i].pose), from_xr(views[i].fov)};
        }
        return located;
    }

    Expected<void> Session::end_frame_raw(const XrFrameEndInfo &info) {
        if (stage_ != FrameStage::Begun) {
            return fail(ErrorKind::Contract, "end_frame called without a preceding begin_frame");
        }
        // The frame is over whether or not the runtime accepted it: leaving it "begun" after a failure would wedge every later call.
        stage_ = FrameStage::None;
        if (const XrResult result = api_->xrEndFrame(handle_, &info); XR_FAILED(result)) {
            return std::unexpected(runtime_error(*api_, instance_, result, "xrEndFrame"));
        }
        return {};
    }

    Expected<std::vector<SpaceLocation>> Session::locate_spaces(const Space &base, i64 time, std::span<const Space *const> spaces) const {
        std::vector<SpaceLocation> out;
        out.reserve(spaces.size());
        if (spaces.empty()) {
            return out;
        }
        // One call where the extension (or OpenXR 1.1's core function) exists; the same answer from a loop where it does not.
        PFN_xrLocateSpacesKHR locate = nullptr;
        if (features_.locate_spaces && api_->xrGetInstanceProcAddr != nullptr) {
            PFN_xrVoidFunction function = nullptr;
            if (XR_SUCCEEDED(api_->xrGetInstanceProcAddr(instance_, "xrLocateSpacesKHR", &function))) {
                locate = reinterpret_cast<PFN_xrLocateSpacesKHR>(function);
            }
        }
        if (locate == nullptr) {
            for (const Space *space : spaces) {
                auto location = space->locate(base, time);
                if (!location) {
                    return std::unexpected(std::move(location.error()));
                }
                out.push_back(*location);
            }
            return out;
        }
        std::vector<XrSpace> handles;
        handles.reserve(spaces.size());
        for (const Space *space : spaces) {
            handles.push_back(space->handle());
        }
        XrSpacesLocateInfo info{XR_TYPE_SPACES_LOCATE_INFO};
        info.baseSpace = base.handle();
        info.time = time;
        info.spaceCount = static_cast<u32>(handles.size());
        info.spaces = handles.data();
        std::vector<XrSpaceLocationData> data(handles.size());
        XrSpaceLocations locations{XR_TYPE_SPACE_LOCATIONS};
        locations.locationCount = static_cast<u32>(data.size());
        locations.locations = data.data();
        if (const XrResult result = locate(handle_, &info, &locations); XR_FAILED(result)) {
            return std::unexpected(runtime_error(*api_, instance_, result, "xrLocateSpacesKHR"));
        }
        for (const XrSpaceLocationData &item : data) {
            SpaceLocation location;
            location.pose = from_xr(item.pose);
            location.orientation_valid = (item.locationFlags & XR_SPACE_LOCATION_ORIENTATION_VALID_BIT) != 0;
            location.position_valid = (item.locationFlags & XR_SPACE_LOCATION_POSITION_VALID_BIT) != 0;
            location.orientation_tracked = (item.locationFlags & XR_SPACE_LOCATION_ORIENTATION_TRACKED_BIT) != 0;
            location.position_tracked = (item.locationFlags & XR_SPACE_LOCATION_POSITION_TRACKED_BIT) != 0;
            out.push_back(location);
        }
        return out;
    }

    Expected<void> Session::end_frame(i64 display_time, XrEnvironmentBlendMode blend_mode, const Space &space, std::span<const ProjectionLayerView> layer) {
        if (stage_ != FrameStage::Begun) {
            return fail(ErrorKind::Contract, "end_frame called without a preceding begin_frame");
        }
        if (layer.size() > max_views) {
            return fail(ErrorKind::Contract, "end_frame given more projection views than max_views");
        }

        std::array<XrCompositionLayerProjectionView, max_views> projection_views;
        for (usize i = 0; i < layer.size(); ++i) {
            const ProjectionLayerView &view = layer[i];
            if (view.swapchain == nullptr || !view.swapchain->valid()) {
                return fail(ErrorKind::Contract, "end_frame given a projection view with no swapchain");
            }
            XrCompositionLayerProjectionView &out = projection_views[i];
            out = XrCompositionLayerProjectionView{XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW};
            out.pose = to_xr(view.eye.pose);
            out.fov = to_xr(view.eye.fov);
            out.subImage.swapchain = view.swapchain->handle();
            out.subImage.imageRect.offset = XrOffset2Di{view.x, view.y};
            out.subImage.imageRect.extent = XrExtent2Di{static_cast<i32>(view.width), static_cast<i32>(view.height)};
            out.subImage.imageArrayIndex = view.array_index;
        }

        XrCompositionLayerProjection projection{XR_TYPE_COMPOSITION_LAYER_PROJECTION};
        projection.space = space.handle();
        projection.viewCount = static_cast<u32>(layer.size());
        projection.views = projection_views.data();
        const XrCompositionLayerBaseHeader *layers[1] = {reinterpret_cast<const XrCompositionLayerBaseHeader *>(&projection)};

        XrFrameEndInfo end_info{XR_TYPE_FRAME_END_INFO};
        end_info.displayTime = display_time;
        end_info.environmentBlendMode = blend_mode;
        end_info.layerCount = layer.empty() ? 0 : 1;
        end_info.layers = layer.empty() ? nullptr : layers;

        // The frame is over whether or not the runtime accepted it: leaving it "begun" after a failure would wedge every later call.
        stage_ = FrameStage::None;
        if (const XrResult result = api_->xrEndFrame(handle_, &end_info); XR_FAILED(result)) {
            return std::unexpected(runtime_error(*api_, instance_, result, "xrEndFrame"));
        }
        return {};
    }

} // namespace SFT::XR
