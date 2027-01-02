#pragma once

// A hand-written OpenXR runtime for the XR tests: the entry points the engine calls, following the spec's rules where the engine depends on them (call
// order, the two-call enumeration idiom, XR_FRAME_DISCARDED, XR_EVENT_UNAVAILABLE), recording every call it receives. Shared by XRSessionTest and
// XRInputTest. Each test includes this once; the state lives in an anonymous namespace.

#include <XR/XR.hpp>

#include <cmath>
#include <cstdint>
#include <cstring>
#include <ctime>
#include <deque>
#include <map>
#include <string>
#include <vector>

namespace {

    using namespace SFT::XR;
    using SFT::f32;
    using SFT::i64;
    using SFT::u32;
    using SFT::u64;
    using SFT::usize;

    // ---- the fake graphics API: an image struct of its own, as Vulkan's and D3D12's are ----

    constexpr XrStructureType fake_image_type = static_cast<XrStructureType>(1000999001);

    struct FakeSwapchainImage {
        XrStructureType type;
        void *next;
        u64 native;
    };

    // The fake API's foveation structure (what XrSwapchainImageFoveationVulkanFB is for Vulkan).
    constexpr XrStructureType fake_density_type = static_cast<XrStructureType>(1000999002);

    struct FakeDensityImage {
        XrStructureType type;
        void *next;
        u64 image;
        u32 width;
        u32 height;
    };

    class FakeBackend final : public GraphicsBackend {
      public:
        [[nodiscard]] std::string_view extension_name() const override { return "XR_FAKE_graphics"; }
        [[nodiscard]] XrStructureType swapchain_image_type() const override { return fake_image_type; }
        [[nodiscard]] SFT::usize swapchain_image_size() const override { return sizeof(FakeSwapchainImage); }
        [[nodiscard]] u64 native_image(const XrSwapchainImageBaseHeader &image) const override { return reinterpret_cast<const FakeSwapchainImage &>(image).native; }
        [[nodiscard]] usize density_map_struct_size() const override { return sizeof(FakeDensityImage); }
        [[nodiscard]] XrStructureType density_map_struct_type() const override { return fake_density_type; }
        [[nodiscard]] DensityMapImage density_map_image(const XrBaseInStructure &structure) const override {
            const auto &density = reinterpret_cast<const FakeDensityImage &>(structure);
            return DensityMapImage{density.image, density.width, density.height};
        }
    };

    // ---- the fake runtime ----

    struct Fake {
        std::vector<std::string> offered_extensions{"XR_FAKE_graphics", "XR_EXT_hand_tracking"};
        std::vector<std::string> enabled_extensions;
        bool hmd_present = true;
        u32 view_count = 2;
        XrResult create_session_result = XR_SUCCESS;
        XrResult end_frame_result = XR_SUCCESS;
        bool discard_next_begin = false;
        bool should_render = true;
        XrViewStateFlags view_state_flags = XR_VIEW_STATE_ORIENTATION_VALID_BIT | XR_VIEW_STATE_POSITION_VALID_BIT;
        const void *seen_binding = nullptr;

        // Capabilities reported through chained system-property structs, and which structs the engine chained.
        bool foveation_eye_tracked_supported = true;
        // Runtime foveation (XR_FB_foveation family): what the engine asked for.
        struct FoveationProfileSeen {
            XrFoveationLevelFB level = XR_FOVEATION_LEVEL_NONE_FB;
            float vertical_offset = 0.0f;
            bool dynamic = false;
            bool eye_tracked_chained = false;
            bool alive = true;
        };
        std::map<std::uintptr_t, FoveationProfileSeen> foveation_profiles;
        std::map<std::uintptr_t, std::uintptr_t> swapchain_profile; // swapchain handle -> profile handle (0 = cleared)
        bool swapchain_created_with_density_map = false;
        u32 density_map_swapchains = 0; // how many swapchains were ever created with the density-map flag
        XrFoveationEyeTrackedStateFlagsMETA eye_tracked_state_flags = XR_FOVEATION_EYE_TRACKED_STATE_VALID_BIT_META;
        XrVector2f eye_tracked_centers[2] = {{-0.25f, 0.1f}, {0.25f, 0.1f}};
        XrResult create_foveation_profile_result = XR_SUCCESS;
        // State of the extension fakes (time, visibility mask, hands, performance, debug utils, render models, futures, parametric haptics, layers).
        struct ExtState {
            // Time conversion: XR time = timespec nanoseconds + offset.
            i64 time_offset_ns = 5'000'000'000'000;
            XrResult time_result = XR_SUCCESS;
            // Visibility mask.
            std::vector<XrVector2f> mask_vertices{{-1.0f, -1.0f}, {1.0f, -1.0f}, {0.0f, 1.0f}};
            std::vector<u32> mask_indices{0, 1, 2};
            u32 mask_calls = 0;
            // locate_spaces: calls of the batch function.
            u32 locate_spaces_calls = 0;
            // Hand tracking.
            bool hand_tracking_supported = true;
            bool hand_active[3] = {false, true, true}; // index by XrHandEXT (1 left, 2 right)
            XrHandTrackingDataSourceEXT hand_source = XR_HAND_TRACKING_DATA_SOURCE_UNOBSTRUCTED_EXT;
            u32 hand_trackers_created = 0;
            u32 hand_trackers_destroyed = 0;
            u32 hand_sources_requested = 0;
            XrHandJointsMotionRangeEXT last_motion_range = XR_HAND_JOINTS_MOTION_RANGE_MAX_ENUM_EXT;
            bool hand_velocities_requested = false;
            // Performance and thermal.
            XrPerfSettingsDomainEXT last_perf_domain = XR_PERF_SETTINGS_DOMAIN_MAX_ENUM_EXT;
            XrPerfSettingsLevelEXT last_perf_level = XR_PERF_SETTINGS_LEVEL_MAX_ENUM_EXT;
            XrResult perf_result = XR_SUCCESS;
            XrPerfSettingsNotificationLevelEXT thermal_level = XR_PERF_SETTINGS_NOTIF_LEVEL_WARNING_EXT;
            float thermal_headroom = 0.25f;
            float thermal_slope = -0.01f;
            // Debug utils.
            PFN_xrDebugUtilsMessengerCallbackEXT messenger_callback = nullptr;
            void *messenger_user = nullptr;
            u32 messengers_created = 0;
            u32 messengers_destroyed = 0;
            XrDebugUtilsMessageSeverityFlagsEXT messenger_severities = 0;
            std::vector<std::string> object_names;
            std::vector<std::string> labels; // "begin:x", "end", "insert:x"
            // Render models.
            std::vector<XrRenderModelIdEXT> render_model_ids{101, 102};
            std::vector<std::uint8_t> asset_bytes{'g', 'l', 'T', 'F', 2, 0, 0, 0};
            std::vector<std::string> asset_nodes{"trigger", "grip"};
            std::uint8_t cache_id[16] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};
            u32 render_models_created = 0;
            u32 render_models_destroyed = 0;
            u32 assets_created = 0;
            u32 assets_destroyed = 0;
            std::vector<std::string> gltf_extensions_requested;
            std::vector<std::string> model_user_paths{"/user/hand/left"};
            // Futures: handle -> state; cancelled handles.
            std::map<std::uint64_t, XrFutureStateEXT> futures;
            std::vector<std::uint64_t> futures_cancelled;
            // Parametric haptics.
            bool haptic_parametric_supported = true;
            u32 parametric_amplitude_points = 0;
            u32 parametric_frequency_points = 0;
            u32 parametric_transients = 0;
            XrHapticParametricStreamFrameTypeEXT parametric_frame = XR_HAPTIC_PARAMETRIC_STREAM_FRAME_TYPE_NONE_EXT;
            float parametric_amplitude_value = -1.0f;
            // What the last xrEndFrame carried.
            struct SeenLayer {
                XrStructureType type = XR_TYPE_UNKNOWN;
                XrCompositionLayerFlags flags = 0;
                bool color_scale_bias = false;
                bool depth = false;
                bool frame_synthesis = false;
                u32 views = 0;
                XrEyeVisibility eyes = XR_EYE_VISIBILITY_BOTH;
            };
            std::vector<SeenLayer> layers;
        } x;
        // Dpad binding modifications the runtime saw on suggested bindings, by profile.
        std::map<std::string, u32> dpad_modifications;
        bool eye_gaze_supported = true;
        bool user_presence_supported = true;
        std::vector<XrStructureType> chained_system_structs;

        // The action system. Paths are interned: XrPath = index + 1.
        std::vector<std::string> path_strings;
        struct FakeAction {
            XrActionType type = XR_ACTION_TYPE_BOOLEAN_INPUT;
            std::string name;
            std::uintptr_t set = 0;
            std::vector<XrPath> subactions;
        };
        std::map<std::uintptr_t, std::string> action_set_names;
        std::map<std::uintptr_t, FakeAction> actions;
        std::uintptr_t next_object = 0x1000;
        std::vector<std::string> suggested_profiles;
        std::map<std::string, std::vector<std::pair<std::string, std::string>>> profile_bindings; // profile -> (action name, binding path)
        std::vector<std::string> rejected_profiles;                                              // profiles the runtime refuses
        bool attached = false;
        std::vector<std::string> synced_sets;
        bool session_focused = true;
        struct ActionValue {
            bool active = true;
            bool boolean = false;
            f32 scalar = 0.0f;
            f32 x = 0.0f;
            f32 y = 0.0f;
            bool changed = false;
        };
        std::map<std::string, ActionValue> values; // by action name
        std::map<std::uintptr_t, std::string> action_space_action; // action space handle -> action name
        std::vector<std::string> haptic_calls;
        std::map<std::string, std::string> current_profile; // user path -> profile path
        // The gaze the fake eye tracker reports through its action space.
        XrPosef gaze_pose{XrQuaternionf{0, 0, 0, 1}, XrVector3f{0, 1.6f, 0}};
        XrSpaceLocationFlags gaze_flags = XR_SPACE_LOCATION_ORIENTATION_VALID_BIT | XR_SPACE_LOCATION_POSITION_VALID_BIT |
                                          XR_SPACE_LOCATION_ORIENTATION_TRACKED_BIT | XR_SPACE_LOCATION_POSITION_TRACKED_BIT;
        i64 gaze_sample_time = 0;
        u32 locate_space_calls = 0;
        u32 eye_gaze_time_chained = 0;

        bool session_running = false;
        bool waited = false;
        bool begun = false;
        i64 clock = 1'000'000'000;
        u32 next_image = 0;
        u32 image_count = 3;

        std::deque<XrEventDataBuffer> events;
        std::vector<std::string> calls;

        // The last submitted frame.
        u32 last_layer_count = 0;
        u32 last_view_count = 0;
        std::vector<XrSwapchain> last_view_swapchains;
        std::vector<u32> last_view_array_index;
        XrEnvironmentBlendMode last_blend = XR_ENVIRONMENT_BLEND_MODE_OPAQUE;
        XrViewConfigurationType begin_view_type = XR_VIEW_CONFIGURATION_TYPE_MAX_ENUM;

        void reset() { *this = Fake{}; }

        void push_state(XrSessionState state) {
            XrEventDataSessionStateChanged changed{XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED};
            changed.state = state;
            changed.time = clock;
            XrEventDataBuffer buffer{XR_TYPE_EVENT_DATA_BUFFER};
            std::memcpy(&buffer, &changed, sizeof(changed));
            events.push_back(buffer);
        }
        void push_events_lost(u32 count) {
            XrEventDataEventsLost lost{XR_TYPE_EVENT_DATA_EVENTS_LOST};
            lost.lostEventCount = count;
            XrEventDataBuffer buffer{XR_TYPE_EVENT_DATA_BUFFER};
            std::memcpy(&buffer, &lost, sizeof(lost));
            events.push_back(buffer);
        }
        void push_instance_loss() {
            XrEventDataInstanceLossPending pending{XR_TYPE_EVENT_DATA_INSTANCE_LOSS_PENDING};
            pending.lossTime = clock;
            XrEventDataBuffer buffer{XR_TYPE_EVENT_DATA_BUFFER};
            std::memcpy(&buffer, &pending, sizeof(pending));
            events.push_back(buffer);
        }
        [[nodiscard]] int count(const std::string &name) const {
            int n = 0;
            for (const std::string &call : calls) {
                n += call == name ? 1 : 0;
            }
            return n;
        }
        [[nodiscard]] int index_of(const std::string &name) const {
            for (usize i = 0; i < calls.size(); ++i) {
                if (calls[i] == name) {
                    return static_cast<int>(i);
                }
            }
            return -1;
        }
    };

    Fake g;

    XrInstance fake_instance() { return reinterpret_cast<XrInstance>(std::uintptr_t{0x10}); }
    XrSession fake_session() { return reinterpret_cast<XrSession>(std::uintptr_t{0x20}); }
    XrSwapchain fake_swapchain(std::uintptr_t n) { return reinterpret_cast<XrSwapchain>(0x30 + n); }
    XrSpace fake_space() { return reinterpret_cast<XrSpace>(std::uintptr_t{0x40}); }

    /// The OpenXR two-call idiom: report the count, or fill up to `capacity` elements.
    template <class T>
    XrResult two_call(const std::vector<T> &values, u32 capacity, u32 *count_out, T *out) {
        *count_out = static_cast<u32>(values.size());
        if (capacity == 0) {
            return XR_SUCCESS;
        }
        if (capacity < values.size()) {
            return XR_ERROR_SIZE_INSUFFICIENT;
        }
        for (usize i = 0; i < values.size(); ++i) {
            out[i] = values[i];
        }
        return XR_SUCCESS;
    }

    XRAPI_ATTR XrResult XRAPI_CALL f_EnumerateInstanceExtensionProperties(const char *, u32 capacity, u32 *count, XrExtensionProperties *out) {
        *count = static_cast<u32>(g.offered_extensions.size());
        if (capacity == 0) {
            return XR_SUCCESS;
        }
        if (capacity < *count) {
            return XR_ERROR_SIZE_INSUFFICIENT;
        }
        for (u32 i = 0; i < *count; ++i) {
            std::strncpy(out[i].extensionName, g.offered_extensions[i].c_str(), XR_MAX_EXTENSION_NAME_SIZE - 1);
        }
        return XR_SUCCESS;
    }

    XRAPI_ATTR XrResult XRAPI_CALL f_CreateInstance(const XrInstanceCreateInfo *info, XrInstance *instance) {
        g.calls.push_back("xrCreateInstance");
        g.enabled_extensions.clear();
        for (u32 i = 0; i < info->enabledExtensionCount; ++i) {
            g.enabled_extensions.emplace_back(info->enabledExtensionNames[i]);
        }
        *instance = fake_instance();
        return XR_SUCCESS;
    }

    XRAPI_ATTR XrResult XRAPI_CALL f_DestroyInstance(XrInstance) {
        g.calls.push_back("xrDestroyInstance");
        return XR_SUCCESS;
    }

    XRAPI_ATTR XrResult XRAPI_CALL f_GetInstanceProperties(XrInstance, XrInstanceProperties *properties) {
        std::strncpy(properties->runtimeName, "FakeRuntime", XR_MAX_RUNTIME_NAME_SIZE - 1);
        properties->runtimeVersion = XR_MAKE_VERSION(1, 2, 3);
        return XR_SUCCESS;
    }

    XRAPI_ATTR XrResult XRAPI_CALL f_ResultToString(XrInstance, XrResult result, char buffer[XR_MAX_RESULT_STRING_SIZE]) {
        std::snprintf(buffer, XR_MAX_RESULT_STRING_SIZE, "FAKE_RESULT_%d", static_cast<int>(result));
        return XR_SUCCESS;
    }

    XRAPI_ATTR XrResult XRAPI_CALL f_PollEvent(XrInstance, XrEventDataBuffer *out) {
        if (g.events.empty()) {
            return XR_EVENT_UNAVAILABLE;
        }
        *out = g.events.front();
        g.events.pop_front();
        return XR_SUCCESS;
    }

    XRAPI_ATTR XrResult XRAPI_CALL f_GetSystem(XrInstance, const XrSystemGetInfo *info, XrSystemId *system) {
        if (!g.hmd_present || info->formFactor != XR_FORM_FACTOR_HEAD_MOUNTED_DISPLAY) {
            return XR_ERROR_FORM_FACTOR_UNAVAILABLE;
        }
        *system = 7;
        return XR_SUCCESS;
    }

    XRAPI_ATTR XrResult XRAPI_CALL f_GetSystemProperties(XrInstance, XrSystemId, XrSystemProperties *properties) {
        std::strncpy(properties->systemName, "Fake HMD", XR_MAX_SYSTEM_NAME_SIZE - 1);
        properties->vendorId = 0xBEEF;
        properties->graphicsProperties.maxSwapchainImageWidth = 4096;
        properties->graphicsProperties.maxSwapchainImageHeight = 4096;
        properties->graphicsProperties.maxLayerCount = 16;
        properties->trackingProperties.orientationTracking = XR_TRUE;
        properties->trackingProperties.positionTracking = XR_TRUE;
        // Walk the chain the way a runtime does: fill the structs it knows, ignore the rest.
        g.chained_system_structs.clear();
        for (auto *next = static_cast<XrBaseOutStructure *>(properties->next); next != nullptr; next = next->next) {
            g.chained_system_structs.push_back(next->type);
            if (next->type == XR_TYPE_SYSTEM_EYE_GAZE_INTERACTION_PROPERTIES_EXT) {
                reinterpret_cast<XrSystemEyeGazeInteractionPropertiesEXT *>(next)->supportsEyeGazeInteraction = g.eye_gaze_supported ? XR_TRUE : XR_FALSE;
            } else if (next->type == XR_TYPE_SYSTEM_HAND_TRACKING_PROPERTIES_EXT) {
                reinterpret_cast<XrSystemHandTrackingPropertiesEXT *>(next)->supportsHandTracking = g.x.hand_tracking_supported ? XR_TRUE : XR_FALSE;
            } else if (next->type == XR_TYPE_SYSTEM_HAPTIC_PARAMETRIC_PROPERTIES_EXT) {
                reinterpret_cast<XrSystemHapticParametricPropertiesEXT *>(next)->supportsParametricHaptics = g.x.haptic_parametric_supported ? XR_TRUE : XR_FALSE;
            } else if (next->type == XR_TYPE_SYSTEM_FOVEATION_EYE_TRACKED_PROPERTIES_META) {
                reinterpret_cast<XrSystemFoveationEyeTrackedPropertiesMETA *>(next)->supportsFoveationEyeTracked = g.foveation_eye_tracked_supported ? XR_TRUE : XR_FALSE;
            } else if (next->type == XR_TYPE_SYSTEM_USER_PRESENCE_PROPERTIES_EXT) {
                reinterpret_cast<XrSystemUserPresencePropertiesEXT *>(next)->supportsUserPresence = g.user_presence_supported ? XR_TRUE : XR_FALSE;
            }
        }
        return XR_SUCCESS;
    }

    XRAPI_ATTR XrResult XRAPI_CALL f_EnumerateViewConfigurations(XrInstance, XrSystemId, u32 capacity, u32 *count, XrViewConfigurationType *out) {
        return two_call<XrViewConfigurationType>({XR_VIEW_CONFIGURATION_TYPE_PRIMARY_MONO, XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO}, capacity, count, out);
    }

    XRAPI_ATTR XrResult XRAPI_CALL f_EnumerateViewConfigurationViews(XrInstance, XrSystemId, XrViewConfigurationType type, u32 capacity, u32 *count,
                                                                     XrViewConfigurationView *out) {
        if (type != XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO) {
            return XR_ERROR_VIEW_CONFIGURATION_TYPE_UNSUPPORTED;
        }
        *count = g.view_count;
        if (capacity == 0) {
            return XR_SUCCESS;
        }
        for (u32 i = 0; i < g.view_count; ++i) {
            out[i].recommendedImageRectWidth = 1832;
            out[i].recommendedImageRectHeight = 1920;
            out[i].recommendedSwapchainSampleCount = 1;
            out[i].maxImageRectWidth = 4096;
            out[i].maxImageRectHeight = 4096;
            out[i].maxSwapchainSampleCount = 4;
        }
        return XR_SUCCESS;
    }

    XRAPI_ATTR XrResult XRAPI_CALL f_EnumerateEnvironmentBlendModes(XrInstance, XrSystemId, XrViewConfigurationType, u32 capacity, u32 *count,
                                                                    XrEnvironmentBlendMode *out) {
        return two_call<XrEnvironmentBlendMode>({XR_ENVIRONMENT_BLEND_MODE_OPAQUE, XR_ENVIRONMENT_BLEND_MODE_ADDITIVE}, capacity, count, out);
    }

    XRAPI_ATTR XrResult XRAPI_CALL f_CreateSession(XrInstance, const XrSessionCreateInfo *info, XrSession *session) {
        g.calls.push_back("xrCreateSession");
        g.seen_binding = info->next;
        if (g.create_session_result != XR_SUCCESS) {
            return g.create_session_result;
        }
        *session = fake_session();
        return XR_SUCCESS;
    }

    XRAPI_ATTR XrResult XRAPI_CALL f_DestroySession(XrSession) {
        g.calls.push_back("xrDestroySession");
        // Attached action sets belong to the session: a new session on the same instance attaches afresh.
        g.attached = false;
        return XR_SUCCESS;
    }

    XRAPI_ATTR XrResult XRAPI_CALL f_EnumerateReferenceSpaces(XrSession, u32 capacity, u32 *count, XrReferenceSpaceType *out) {
        return two_call<XrReferenceSpaceType>({XR_REFERENCE_SPACE_TYPE_VIEW, XR_REFERENCE_SPACE_TYPE_LOCAL}, capacity, count, out);
    }

    XRAPI_ATTR XrResult XRAPI_CALL f_CreateReferenceSpace(XrSession, const XrReferenceSpaceCreateInfo *info, XrSpace *space) {
        g.calls.push_back(info->referenceSpaceType == XR_REFERENCE_SPACE_TYPE_STAGE ? "xrCreateReferenceSpace(stage)" : "xrCreateReferenceSpace");
        if (info->referenceSpaceType == XR_REFERENCE_SPACE_TYPE_STAGE) {
            return XR_ERROR_REFERENCE_SPACE_UNSUPPORTED;
        }
        *space = fake_space();
        return XR_SUCCESS;
    }

    XRAPI_ATTR XrResult XRAPI_CALL f_DestroySpace(XrSpace) {
        g.calls.push_back("xrDestroySpace");
        return XR_SUCCESS;
    }

    XRAPI_ATTR XrResult XRAPI_CALL f_EnumerateSwapchainFormats(XrSession, u32 capacity, u32 *count, i64 *out) {
        return two_call<i64>({50, 43, 37}, capacity, count, out);
    }

    XRAPI_ATTR XrResult XRAPI_CALL f_CreateSwapchain(XrSession, const XrSwapchainCreateInfo *info, XrSwapchain *swapchain) {
        g.calls.push_back("xrCreateSwapchain");
        if (info->width == 0 || info->height == 0) {
            return XR_ERROR_SWAPCHAIN_FORMAT_UNSUPPORTED;
        }
        g.swapchain_created_with_density_map = false;
        for (auto *next = static_cast<const XrBaseInStructure *>(info->next); next != nullptr; next = next->next) {
            if (next->type == XR_TYPE_SWAPCHAIN_CREATE_INFO_FOVEATION_FB) {
                g.swapchain_created_with_density_map =
                    (reinterpret_cast<const XrSwapchainCreateInfoFoveationFB *>(next)->flags & XR_SWAPCHAIN_CREATE_FOVEATION_FRAGMENT_DENSITY_MAP_BIT_FB) != 0;
                g.density_map_swapchains += g.swapchain_created_with_density_map ? 1u : 0u;
            }
        }
        *swapchain = fake_swapchain(1);
        return XR_SUCCESS;
    }

    XRAPI_ATTR XrResult XRAPI_CALL f_DestroySwapchain(XrSwapchain) {
        g.calls.push_back("xrDestroySwapchain");
        return XR_SUCCESS;
    }

    XRAPI_ATTR XrResult XRAPI_CALL f_EnumerateSwapchainImages(XrSwapchain, u32 capacity, u32 *count, XrSwapchainImageBaseHeader *out) {
        *count = g.image_count;
        if (capacity == 0) {
            return XR_SUCCESS;
        }
        auto *images = reinterpret_cast<FakeSwapchainImage *>(out);
        for (u32 i = 0; i < g.image_count; ++i) {
            if (images[i].type != fake_image_type) {
                return XR_ERROR_VALIDATION_FAILURE; // the engine must tag each element with the backend's struct type
            }
            images[i].native = 0xA000 + i;
            // A foveated swapchain's images carry a chained density-map structure; fill it like the extension does.
            for (auto *next = static_cast<XrBaseOutStructure *>(images[i].next); next != nullptr; next = next->next) {
                if (next->type == fake_density_type) {
                    auto *density = reinterpret_cast<FakeDensityImage *>(next);
                    density->image = 0xD000 + i;
                    density->width = 32;
                    density->height = 24;
                }
            }
        }
        return XR_SUCCESS;
    }

    XRAPI_ATTR XrResult XRAPI_CALL f_AcquireSwapchainImage(XrSwapchain, const XrSwapchainImageAcquireInfo *, u32 *index) {
        g.calls.push_back("xrAcquireSwapchainImage");
        *index = g.next_image++ % g.image_count;
        return XR_SUCCESS;
    }

    XRAPI_ATTR XrResult XRAPI_CALL f_WaitSwapchainImage(XrSwapchain, const XrSwapchainImageWaitInfo *) {
        g.calls.push_back("xrWaitSwapchainImage");
        return XR_SUCCESS;
    }

    XRAPI_ATTR XrResult XRAPI_CALL f_ReleaseSwapchainImage(XrSwapchain, const XrSwapchainImageReleaseInfo *) {
        g.calls.push_back("xrReleaseSwapchainImage");
        return XR_SUCCESS;
    }

    XRAPI_ATTR XrResult XRAPI_CALL f_BeginSession(XrSession, const XrSessionBeginInfo *info) {
        g.calls.push_back("xrBeginSession");
        if (g.session_running) {
            return XR_ERROR_SESSION_RUNNING;
        }
        g.session_running = true;
        g.begin_view_type = info->primaryViewConfigurationType;
        return XR_SUCCESS;
    }

    XRAPI_ATTR XrResult XRAPI_CALL f_EndSession(XrSession) {
        g.calls.push_back("xrEndSession");
        if (!g.session_running) {
            return XR_ERROR_SESSION_NOT_RUNNING;
        }
        g.session_running = false;
        g.waited = false;
        g.begun = false;
        return XR_SUCCESS;
    }

    XRAPI_ATTR XrResult XRAPI_CALL f_RequestExitSession(XrSession) {
        g.calls.push_back("xrRequestExitSession");
        g.push_state(XR_SESSION_STATE_STOPPING);
        return XR_SUCCESS;
    }

    XRAPI_ATTR XrResult XRAPI_CALL f_WaitFrame(XrSession, const XrFrameWaitInfo *, XrFrameState *state) {
        g.calls.push_back("xrWaitFrame");
        if (!g.session_running) {
            return XR_ERROR_SESSION_NOT_RUNNING;
        }
        g.waited = true;
        g.clock += 11'111'111;
        state->predictedDisplayTime = g.clock;
        state->predictedDisplayPeriod = 11'111'111;
        state->shouldRender = g.should_render ? XR_TRUE : XR_FALSE;
        return XR_SUCCESS;
    }

    XRAPI_ATTR XrResult XRAPI_CALL f_BeginFrame(XrSession, const XrFrameBeginInfo *) {
        g.calls.push_back("xrBeginFrame");
        if (!g.waited) {
            return XR_ERROR_CALL_ORDER_INVALID;
        }
        g.waited = false;
        g.begun = true;
        if (g.discard_next_begin) {
            g.discard_next_begin = false;
            return XR_FRAME_DISCARDED;
        }
        return XR_SUCCESS;
    }

    XRAPI_ATTR XrResult XRAPI_CALL f_EndFrame(XrSession, const XrFrameEndInfo *info) {
        g.calls.push_back("xrEndFrame");
        if (!g.begun) {
            return XR_ERROR_CALL_ORDER_INVALID;
        }
        g.begun = false;
        g.last_layer_count = info->layerCount;
        g.x.layers.clear();
        for (u32 i = 0; i < info->layerCount; ++i) {
            const XrCompositionLayerBaseHeader *header = info->layers[i];
            Fake::ExtState::SeenLayer seen;
            seen.type = header->type;
            seen.flags = header->layerFlags;
            seen.eyes = XR_EYE_VISIBILITY_BOTH;
            for (auto *next = static_cast<const XrBaseInStructure *>(header->next); next != nullptr; next = next->next) {
                seen.color_scale_bias = seen.color_scale_bias || next->type == XR_TYPE_COMPOSITION_LAYER_COLOR_SCALE_BIAS_KHR;
            }
            if (header->type == XR_TYPE_COMPOSITION_LAYER_PROJECTION) {
                const auto *projection = reinterpret_cast<const XrCompositionLayerProjection *>(header);
                seen.views = projection->viewCount;
                for (u32 v = 0; v < projection->viewCount; ++v) {
                    for (auto *next = static_cast<const XrBaseInStructure *>(projection->views[v].next); next != nullptr; next = next->next) {
                        seen.depth = seen.depth || next->type == XR_TYPE_COMPOSITION_LAYER_DEPTH_INFO_KHR;
                        seen.frame_synthesis = seen.frame_synthesis || next->type == XR_TYPE_FRAME_SYNTHESIS_INFO_EXT;
                    }
                }
            } else if (header->type == XR_TYPE_COMPOSITION_LAYER_QUAD) {
                seen.eyes = reinterpret_cast<const XrCompositionLayerQuad *>(header)->eyeVisibility;
            }
            g.x.layers.push_back(seen);
        }
        g.last_blend = info->environmentBlendMode;
        g.last_view_count = 0;
        g.last_view_swapchains.clear();
        g.last_view_array_index.clear();
        if (info->layerCount > 0) {
            const auto *projection = reinterpret_cast<const XrCompositionLayerProjection *>(info->layers[0]);
            g.last_view_count = projection->viewCount;
            for (u32 i = 0; i < projection->viewCount; ++i) {
                g.last_view_swapchains.push_back(projection->views[i].subImage.swapchain);
                g.last_view_array_index.push_back(projection->views[i].subImage.imageArrayIndex);
            }
        }
        return g.end_frame_result;
    }

    XRAPI_ATTR XrResult XRAPI_CALL f_LocateViews(XrSession, const XrViewLocateInfo *, XrViewState *state, u32 capacity, u32 *count, XrView *views) {
        *count = g.view_count;
        if (capacity < g.view_count) {
            return XR_ERROR_SIZE_INSUFFICIENT;
        }
        state->viewStateFlags = g.view_state_flags;
        for (u32 i = 0; i < g.view_count; ++i) {
            const f32 side = g.view_count == 2 ? (i == 0 ? -1.0f : 1.0f) : 0.0f;
            views[i].pose.orientation = XrQuaternionf{0.0f, 0.0f, 0.0f, 1.0f};
            views[i].pose.position = XrVector3f{side * 0.032f, 1.6f, 0.0f};
            views[i].fov = XrFovf{-0.9f, 0.9f, 0.85f, -0.85f};
        }
        return XR_SUCCESS;
    }

    XRAPI_ATTR XrResult XRAPI_CALL f_LocateSpace(XrSpace space, XrSpace, XrTime, XrSpaceLocation *location) {
        ++g.locate_space_calls;
        const auto action_space = g.action_space_action.find(reinterpret_cast<std::uintptr_t>(space));
        if (action_space != g.action_space_action.end() && action_space->second == "gaze") {
            location->pose = g.gaze_pose;
            location->locationFlags = g.gaze_flags;
            for (auto *next = static_cast<XrBaseOutStructure *>(location->next); next != nullptr; next = next->next) {
                if (next->type == XR_TYPE_EYE_GAZE_SAMPLE_TIME_EXT) {
                    reinterpret_cast<XrEyeGazeSampleTimeEXT *>(next)->time = g.gaze_sample_time;
                    ++g.eye_gaze_time_chained;
                }
            }
            return XR_SUCCESS;
        }
        location->pose = XrPosef{XrQuaternionf{0, 0, 0, 1}, XrVector3f{0, 0, 0}};
        location->locationFlags = XR_SPACE_LOCATION_ORIENTATION_VALID_BIT | XR_SPACE_LOCATION_POSITION_VALID_BIT;
        return XR_SUCCESS;
    }

    // ---- the action system ----

    XRAPI_ATTR XrResult XRAPI_CALL f_StringToPath(XrInstance, const char *text, XrPath *path) {
        if (text == nullptr || text[0] != '/') {
            return XR_ERROR_PATH_FORMAT_INVALID;
        }
        for (usize i = 0; i < g.path_strings.size(); ++i) {
            if (g.path_strings[i] == text) {
                *path = static_cast<XrPath>(i + 1);
                return XR_SUCCESS;
            }
        }
        g.path_strings.emplace_back(text);
        *path = static_cast<XrPath>(g.path_strings.size());
        return XR_SUCCESS;
    }

    XRAPI_ATTR XrResult XRAPI_CALL f_PathToString(XrInstance, XrPath path, u32 capacity, u32 *count, char *buffer) {
        if (path == XR_NULL_PATH || path > g.path_strings.size()) {
            return XR_ERROR_PATH_INVALID;
        }
        const std::string &text = g.path_strings[path - 1];
        *count = static_cast<u32>(text.size() + 1);
        if (capacity == 0) {
            return XR_SUCCESS;
        }
        if (capacity < *count) {
            return XR_ERROR_SIZE_INSUFFICIENT;
        }
        std::memcpy(buffer, text.c_str(), text.size() + 1);
        return XR_SUCCESS;
    }

    std::string path_text(XrPath path) { return path == XR_NULL_PATH || path > g.path_strings.size() ? std::string{} : g.path_strings[path - 1]; }

    XRAPI_ATTR XrResult XRAPI_CALL f_CreateActionSet(XrInstance, const XrActionSetCreateInfo *info, XrActionSet *set) {
        g.calls.push_back("xrCreateActionSet");
        for (const auto &[handle, name] : g.action_set_names) {
            if (name == info->actionSetName) {
                return XR_ERROR_NAME_DUPLICATED;
            }
        }
        const std::uintptr_t handle = g.next_object++;
        g.action_set_names[handle] = info->actionSetName;
        *set = reinterpret_cast<XrActionSet>(handle);
        return XR_SUCCESS;
    }

    XRAPI_ATTR XrResult XRAPI_CALL f_DestroyActionSet(XrActionSet set) {
        g.calls.push_back("xrDestroyActionSet");
        g.action_set_names.erase(reinterpret_cast<std::uintptr_t>(set));
        return XR_SUCCESS;
    }

    XRAPI_ATTR XrResult XRAPI_CALL f_CreateAction(XrActionSet set, const XrActionCreateInfo *info, XrAction *action) {
        g.calls.push_back("xrCreateAction");
        if (g.attached) {
            return XR_ERROR_ACTIONSETS_ALREADY_ATTACHED;
        }
        for (const auto &[handle, existing] : g.actions) {
            if (existing.name == info->actionName) {
                return XR_ERROR_NAME_DUPLICATED;
            }
        }
        Fake::FakeAction fake;
        fake.type = info->actionType;
        fake.name = info->actionName;
        fake.set = reinterpret_cast<std::uintptr_t>(set);
        for (u32 i = 0; i < info->countSubactionPaths; ++i) {
            fake.subactions.push_back(info->subactionPaths[i]);
        }
        const std::uintptr_t handle = g.next_object++;
        g.actions[handle] = fake;
        *action = reinterpret_cast<XrAction>(handle);
        return XR_SUCCESS;
    }

    XRAPI_ATTR XrResult XRAPI_CALL f_DestroyAction(XrAction action) {
        g.calls.push_back("xrDestroyAction");
        g.actions.erase(reinterpret_cast<std::uintptr_t>(action));
        return XR_SUCCESS;
    }

    XRAPI_ATTR XrResult XRAPI_CALL f_SuggestInteractionProfileBindings(XrInstance, const XrInteractionProfileSuggestedBinding *info) {
        const std::string profile = path_text(info->interactionProfile);
        g.calls.push_back("xrSuggestInteractionProfileBindings(" + profile + ")");
        for (auto *next = static_cast<const XrBaseInStructure *>(info->next); next != nullptr; next = next->next) {
            if (next->type == XR_TYPE_BINDING_MODIFICATIONS_KHR) {
                const auto *modifications = reinterpret_cast<const XrBindingModificationsKHR *>(next);
                for (u32 i = 0; i < modifications->bindingModificationCount; ++i) {
                    if (modifications->bindingModifications[i]->type == XR_TYPE_INTERACTION_PROFILE_DPAD_BINDING_EXT) {
                        ++g.dpad_modifications[profile];
                    }
                }
            }
        }
        for (const std::string &rejected : g.rejected_profiles) {
            if (rejected == profile) {
                return XR_ERROR_PATH_UNSUPPORTED;
            }
        }
        g.suggested_profiles.push_back(profile);
        for (u32 i = 0; i < info->countSuggestedBindings; ++i) {
            const auto action = g.actions.find(reinterpret_cast<std::uintptr_t>(info->suggestedBindings[i].action));
            if (action == g.actions.end()) {
                return XR_ERROR_HANDLE_INVALID;
            }
            g.profile_bindings[profile].emplace_back(action->second.name, path_text(info->suggestedBindings[i].binding));
        }
        return XR_SUCCESS;
    }

    XRAPI_ATTR XrResult XRAPI_CALL f_AttachSessionActionSets(XrSession, const XrSessionActionSetsAttachInfo *info) {
        g.calls.push_back("xrAttachSessionActionSets");
        if (g.attached) {
            return XR_ERROR_ACTIONSETS_ALREADY_ATTACHED;
        }
        g.attached = true;
        (void)info;
        return XR_SUCCESS;
    }

    XRAPI_ATTR XrResult XRAPI_CALL f_SyncActions(XrSession, const XrActionsSyncInfo *info) {
        g.calls.push_back("xrSyncActions");
        if (!g.attached) {
            return XR_ERROR_ACTIONSET_NOT_ATTACHED;
        }
        g.synced_sets.clear();
        for (u32 i = 0; i < info->countActiveActionSets; ++i) {
            g.synced_sets.push_back(g.action_set_names[reinterpret_cast<std::uintptr_t>(info->activeActionSets[i].actionSet)]);
        }
        return g.session_focused ? XR_SUCCESS : XR_SESSION_NOT_FOCUSED;
    }

    const Fake::ActionValue &value_of(XrAction action) {
        static const Fake::ActionValue none{false, false, 0.0f, 0.0f, 0.0f, false};
        const auto found = g.actions.find(reinterpret_cast<std::uintptr_t>(action));
        if (found == g.actions.end()) {
            return none;
        }
        const auto value = g.values.find(found->second.name);
        static Fake::ActionValue active_default;
        return value == g.values.end() ? active_default : value->second;
    }

    XRAPI_ATTR XrResult XRAPI_CALL f_GetActionStateBoolean(XrSession, const XrActionStateGetInfo *info, XrActionStateBoolean *state) {
        const Fake::ActionValue &value = value_of(info->action);
        state->isActive = (value.active && g.session_focused) ? XR_TRUE : XR_FALSE;
        state->currentState = value.boolean ? XR_TRUE : XR_FALSE;
        state->changedSinceLastSync = value.changed ? XR_TRUE : XR_FALSE;
        return XR_SUCCESS;
    }

    XRAPI_ATTR XrResult XRAPI_CALL f_GetActionStateFloat(XrSession, const XrActionStateGetInfo *info, XrActionStateFloat *state) {
        const Fake::ActionValue &value = value_of(info->action);
        state->isActive = (value.active && g.session_focused) ? XR_TRUE : XR_FALSE;
        state->currentState = value.scalar;
        state->changedSinceLastSync = value.changed ? XR_TRUE : XR_FALSE;
        return XR_SUCCESS;
    }

    XRAPI_ATTR XrResult XRAPI_CALL f_GetActionStateVector2f(XrSession, const XrActionStateGetInfo *info, XrActionStateVector2f *state) {
        const Fake::ActionValue &value = value_of(info->action);
        state->isActive = (value.active && g.session_focused) ? XR_TRUE : XR_FALSE;
        state->currentState = XrVector2f{value.x, value.y};
        state->changedSinceLastSync = value.changed ? XR_TRUE : XR_FALSE;
        return XR_SUCCESS;
    }

    XRAPI_ATTR XrResult XRAPI_CALL f_GetActionStatePose(XrSession, const XrActionStateGetInfo *info, XrActionStatePose *state) {
        const Fake::ActionValue &value = value_of(info->action);
        state->isActive = (value.active && g.session_focused) ? XR_TRUE : XR_FALSE;
        return XR_SUCCESS;
    }

    XRAPI_ATTR XrResult XRAPI_CALL f_CreateActionSpace(XrSession, const XrActionSpaceCreateInfo *info, XrSpace *space) {
        g.calls.push_back("xrCreateActionSpace");
        const auto action = g.actions.find(reinterpret_cast<std::uintptr_t>(info->action));
        if (action == g.actions.end() || action->second.type != XR_ACTION_TYPE_POSE_INPUT) {
            return XR_ERROR_ACTION_TYPE_MISMATCH;
        }
        const std::uintptr_t handle = g.next_object++;
        g.action_space_action[handle] = action->second.name;
        *space = reinterpret_cast<XrSpace>(handle);
        return XR_SUCCESS;
    }

    XRAPI_ATTR XrResult XRAPI_CALL f_GetCurrentInteractionProfile(XrSession, XrPath top_level, XrInteractionProfileState *state) {
        const auto found = g.current_profile.find(path_text(top_level));
        state->interactionProfile = XR_NULL_PATH;
        if (found != g.current_profile.end()) {
            XrPath path = XR_NULL_PATH;
            (void)f_StringToPath(nullptr, found->second.c_str(), &path);
            state->interactionProfile = path;
        }
        return XR_SUCCESS;
    }

    XRAPI_ATTR XrResult XRAPI_CALL f_ApplyHapticFeedback(XrSession, const XrHapticActionInfo *info, const XrHapticBaseHeader *feedback) {
        if (feedback->type == XR_TYPE_HAPTIC_PARAMETRIC_VIBRATION_EXT) {
            const auto *parametric = reinterpret_cast<const XrHapticParametricVibrationEXT *>(feedback);
            g.x.parametric_amplitude_points = parametric->amplitudePointCount;
            g.x.parametric_frequency_points = parametric->frequencyPointCount;
            g.x.parametric_transients = parametric->transientCount;
            g.x.parametric_frame = parametric->streamFrameType;
            g.x.parametric_amplitude_value = parametric->amplitudePointCount > 0 ? parametric->amplitudePoints[0].value : -1.0f;
            g.haptic_calls.push_back("parametric");
            return XR_SUCCESS;
        }
        const auto *vibration = reinterpret_cast<const XrHapticVibration *>(feedback);
        const auto action = g.actions.find(reinterpret_cast<std::uintptr_t>(info->action));
        g.haptic_calls.push_back((action == g.actions.end() ? std::string("?") : action->second.name) + ":" + path_text(info->subactionPath) + ":" +
                                 std::to_string(vibration->amplitude));
        return XR_SUCCESS;
    }

    XRAPI_ATTR XrResult XRAPI_CALL f_StopHapticFeedback(XrSession, const XrHapticActionInfo *info) {
        const auto action = g.actions.find(reinterpret_cast<std::uintptr_t>(info->action));
        g.haptic_calls.push_back("stop:" + (action == g.actions.end() ? std::string("?") : action->second.name));
        return XR_SUCCESS;
    }

    // ---- XR_FB_foveation / XR_META_foveation_eye_tracked ----

    XRAPI_ATTR XrResult XRAPI_CALL x_CreateFoveationProfile(XrSession, const XrFoveationProfileCreateInfoFB *info, XrFoveationProfileFB *profile) {
        g.calls.push_back("xrCreateFoveationProfileFB");
        if (g.create_foveation_profile_result != XR_SUCCESS) {
            return g.create_foveation_profile_result;
        }
        Fake::FoveationProfileSeen seen;
        for (auto *next = static_cast<const XrBaseInStructure *>(info->next); next != nullptr; next = next->next) {
            if (next->type == XR_TYPE_FOVEATION_LEVEL_PROFILE_CREATE_INFO_FB) {
                const auto *level = reinterpret_cast<const XrFoveationLevelProfileCreateInfoFB *>(next);
                seen.level = level->level;
                seen.vertical_offset = level->verticalOffset;
                seen.dynamic = level->dynamic == XR_FOVEATION_DYNAMIC_LEVEL_ENABLED_FB;
                for (auto *inner = static_cast<const XrBaseInStructure *>(level->next); inner != nullptr; inner = inner->next) {
                    seen.eye_tracked_chained = seen.eye_tracked_chained || inner->type == XR_TYPE_FOVEATION_EYE_TRACKED_PROFILE_CREATE_INFO_META;
                }
            } else if (next->type == XR_TYPE_FOVEATION_EYE_TRACKED_PROFILE_CREATE_INFO_META) {
                seen.eye_tracked_chained = true;
            }
        }
        const std::uintptr_t handle = g.next_object++;
        g.foveation_profiles[handle] = seen;
        *profile = reinterpret_cast<XrFoveationProfileFB>(handle);
        return XR_SUCCESS;
    }

    XRAPI_ATTR XrResult XRAPI_CALL x_DestroyFoveationProfile(XrFoveationProfileFB profile) {
        g.calls.push_back("xrDestroyFoveationProfileFB");
        g.foveation_profiles[reinterpret_cast<std::uintptr_t>(profile)].alive = false;
        return XR_SUCCESS;
    }

    XRAPI_ATTR XrResult XRAPI_CALL x_UpdateSwapchain(XrSwapchain swapchain, const XrSwapchainStateBaseHeaderFB *state) {
        g.calls.push_back("xrUpdateSwapchainFB");
        if (state->type != XR_TYPE_SWAPCHAIN_STATE_FOVEATION_FB) {
            return XR_ERROR_VALIDATION_FAILURE;
        }
        g.swapchain_profile[reinterpret_cast<std::uintptr_t>(swapchain)] =
            reinterpret_cast<std::uintptr_t>(reinterpret_cast<const XrSwapchainStateFoveationFB *>(state)->profile);
        return XR_SUCCESS;
    }

    XRAPI_ATTR XrResult XRAPI_CALL x_GetFoveationEyeTrackedState(XrSession, XrFoveationEyeTrackedStateMETA *state) {
        g.calls.push_back("xrGetFoveationEyeTrackedStateMETA");
        state->flags = g.eye_tracked_state_flags;
        state->foveationCenter[0] = g.eye_tracked_centers[0];
        state->foveationCenter[1] = g.eye_tracked_centers[1];
        return XR_SUCCESS;
    }

    // ---- the extension fakes: time, visibility mask, locate spaces, hands, performance, debug utils, render models, futures, parametric haptics ----

    XRAPI_ATTR XrResult XRAPI_CALL x_TimespecToTime(XrInstance, const timespec *spec, XrTime *time) {
        if (g.x.time_result != XR_SUCCESS) return g.x.time_result;
        *time = static_cast<XrTime>(spec->tv_sec) * 1'000'000'000 + spec->tv_nsec + g.x.time_offset_ns;
        return XR_SUCCESS;
    }

    XRAPI_ATTR XrResult XRAPI_CALL x_TimeToTimespec(XrInstance, XrTime time, timespec *spec) {
        if (g.x.time_result != XR_SUCCESS) return g.x.time_result;
        const i64 ns = time - g.x.time_offset_ns;
        spec->tv_sec = static_cast<time_t>(ns / 1'000'000'000);
        spec->tv_nsec = static_cast<long>(ns % 1'000'000'000);
        return XR_SUCCESS;
    }

    XRAPI_ATTR XrResult XRAPI_CALL x_GetVisibilityMask(XrSession, XrViewConfigurationType, u32 view_index, XrVisibilityMaskTypeKHR type, XrVisibilityMaskKHR *mask) {
        ++g.x.mask_calls;
        if (view_index >= g.view_count) return XR_ERROR_VALIDATION_FAILURE;
        // A visible-area mesh is the complement; the fake just offsets it so the types are distinguishable.
        const u32 shift = type == XR_VISIBILITY_MASK_TYPE_VISIBLE_TRIANGLE_MESH_KHR ? 1 : 0;
        mask->vertexCountOutput = static_cast<u32>(g.x.mask_vertices.size());
        mask->indexCountOutput = static_cast<u32>(g.x.mask_indices.size());
        if (mask->vertexCapacityInput == 0 && mask->indexCapacityInput == 0) return XR_SUCCESS;
        if (mask->vertexCapacityInput < g.x.mask_vertices.size() || mask->indexCapacityInput < g.x.mask_indices.size()) return XR_ERROR_SIZE_INSUFFICIENT;
        for (usize i = 0; i < g.x.mask_vertices.size(); ++i) {
            mask->vertices[i] = XrVector2f{g.x.mask_vertices[i].x + static_cast<float>(shift) * 10.0f, g.x.mask_vertices[i].y + static_cast<float>(view_index)};
        }
        for (usize i = 0; i < g.x.mask_indices.size(); ++i) mask->indices[i] = g.x.mask_indices[i];
        return XR_SUCCESS;
    }

    XRAPI_ATTR XrResult XRAPI_CALL x_LocateSpacesBatch(XrSession, const XrSpacesLocateInfo *info, XrSpaceLocations *locations) {
        ++g.x.locate_spaces_calls;
        if (locations->locationCount != info->spaceCount) return XR_ERROR_VALIDATION_FAILURE;
        for (u32 i = 0; i < info->spaceCount; ++i) {
            locations->locations[i].locationFlags = XR_SPACE_LOCATION_ORIENTATION_VALID_BIT | XR_SPACE_LOCATION_POSITION_VALID_BIT;
            locations->locations[i].pose = XrPosef{XrQuaternionf{0, 0, 0, 1}, XrVector3f{static_cast<float>(i), 0.0f, 0.0f}}; // x = index: order is checkable
        }
        return XR_SUCCESS;
    }

    XRAPI_ATTR XrResult XRAPI_CALL x_CreateHandTracker(XrSession, const XrHandTrackerCreateInfoEXT *info, XrHandTrackerEXT *tracker) {
        g.calls.push_back("xrCreateHandTrackerEXT");
        ++g.x.hand_trackers_created;
        for (auto *next = static_cast<const XrBaseInStructure *>(info->next); next != nullptr; next = next->next) {
            if (next->type == XR_TYPE_HAND_TRACKING_DATA_SOURCE_INFO_EXT) {
                g.x.hand_sources_requested = reinterpret_cast<const XrHandTrackingDataSourceInfoEXT *>(next)->requestedDataSourceCount;
            }
        }
        *tracker = reinterpret_cast<XrHandTrackerEXT>(static_cast<std::uintptr_t>(0x9000 + static_cast<std::uintptr_t>(info->hand)));
        return XR_SUCCESS;
    }

    XRAPI_ATTR XrResult XRAPI_CALL x_DestroyHandTracker(XrHandTrackerEXT) {
        ++g.x.hand_trackers_destroyed;
        return XR_SUCCESS;
    }

    XRAPI_ATTR XrResult XRAPI_CALL x_LocateHandJoints(XrHandTrackerEXT tracker, const XrHandJointsLocateInfoEXT *info, XrHandJointLocationsEXT *locations) {
        const auto hand = static_cast<u32>(reinterpret_cast<std::uintptr_t>(tracker) - 0x9000);
        g.x.last_motion_range = XR_HAND_JOINTS_MOTION_RANGE_MAX_ENUM_EXT;
        for (auto *next = static_cast<const XrBaseInStructure *>(info->next); next != nullptr; next = next->next) {
            if (next->type == XR_TYPE_HAND_JOINTS_MOTION_RANGE_INFO_EXT) {
                g.x.last_motion_range = reinterpret_cast<const XrHandJointsMotionRangeInfoEXT *>(next)->handJointsMotionRange;
            }
        }
        locations->isActive = hand < 3 && g.x.hand_active[hand] ? XR_TRUE : XR_FALSE;
        g.x.hand_velocities_requested = false;
        for (auto *next = static_cast<XrBaseOutStructure *>(locations->next); next != nullptr; next = next->next) {
            if (next->type == XR_TYPE_HAND_JOINT_VELOCITIES_EXT) {
                g.x.hand_velocities_requested = true;
                auto *velocities = reinterpret_cast<XrHandJointVelocitiesEXT *>(next);
                for (u32 i = 0; i < velocities->jointCount; ++i) {
                    velocities->jointVelocities[i].velocityFlags = XR_SPACE_VELOCITY_LINEAR_VALID_BIT | XR_SPACE_VELOCITY_ANGULAR_VALID_BIT;
                    velocities->jointVelocities[i].linearVelocity = XrVector3f{0.0f, static_cast<float>(i), 0.0f};
                    velocities->jointVelocities[i].angularVelocity = XrVector3f{0.0f, 0.0f, 1.0f};
                }
            } else if (next->type == XR_TYPE_HAND_TRACKING_DATA_SOURCE_STATE_EXT) {
                auto *state = reinterpret_cast<XrHandTrackingDataSourceStateEXT *>(next);
                state->isActive = locations->isActive;
                state->dataSource = g.x.hand_source;
            }
        }
        if (locations->isActive == XR_TRUE) {
            for (u32 i = 0; i < locations->jointCount; ++i) {
                locations->jointLocations[i].locationFlags = XR_SPACE_LOCATION_POSITION_VALID_BIT | XR_SPACE_LOCATION_ORIENTATION_VALID_BIT |
                                                              XR_SPACE_LOCATION_POSITION_TRACKED_BIT | XR_SPACE_LOCATION_ORIENTATION_TRACKED_BIT;
                // Joint i sits at x = i/100 for the left hand and -i/100 for the right; the thumb tip (5) and index tip (10) are 5 cm apart.
                const float side = hand == 1 ? 1.0f : -1.0f;
                locations->jointLocations[i].pose = XrPosef{XrQuaternionf{0, 0, 0, 1}, XrVector3f{side * static_cast<float>(i) * 0.01f, 1.0f, -0.3f}};
                locations->jointLocations[i].radius = 0.005f;
            }
        }
        return XR_SUCCESS;
    }

    XRAPI_ATTR XrResult XRAPI_CALL x_PerfSetLevel(XrSession, XrPerfSettingsDomainEXT domain, XrPerfSettingsLevelEXT level) {
        g.x.last_perf_domain = domain;
        g.x.last_perf_level = level;
        return g.x.perf_result;
    }

    XRAPI_ATTR XrResult XRAPI_CALL x_ThermalTrend(XrSession, XrPerfSettingsDomainEXT, XrPerfSettingsNotificationLevelEXT *level, float *headroom, float *slope) {
        *level = g.x.thermal_level;
        *headroom = g.x.thermal_headroom;
        *slope = g.x.thermal_slope;
        return XR_SUCCESS;
    }

    XRAPI_ATTR XrResult XRAPI_CALL x_CreateMessenger(XrInstance, const XrDebugUtilsMessengerCreateInfoEXT *info, XrDebugUtilsMessengerEXT *messenger) {
        ++g.x.messengers_created;
        g.x.messenger_callback = info->userCallback;
        g.x.messenger_user = info->userData;
        g.x.messenger_severities = info->messageSeverities;
        *messenger = reinterpret_cast<XrDebugUtilsMessengerEXT>(std::uintptr_t{0xA100});
        return XR_SUCCESS;
    }

    XRAPI_ATTR XrResult XRAPI_CALL x_DestroyMessenger(XrDebugUtilsMessengerEXT) {
        ++g.x.messengers_destroyed;
        g.x.messenger_callback = nullptr;
        return XR_SUCCESS;
    }

    XRAPI_ATTR XrResult XRAPI_CALL x_SetObjectName(XrInstance, const XrDebugUtilsObjectNameInfoEXT *info) {
        g.x.object_names.emplace_back(std::string(info->objectName) + "#" + std::to_string(info->objectHandle));
        return XR_SUCCESS;
    }

    XRAPI_ATTR XrResult XRAPI_CALL x_BeginLabel(XrSession, const XrDebugUtilsLabelEXT *label) {
        g.x.labels.push_back(std::string("begin:") + label->labelName);
        return XR_SUCCESS;
    }

    XRAPI_ATTR XrResult XRAPI_CALL x_EndLabel(XrSession) {
        g.x.labels.emplace_back("end");
        return XR_SUCCESS;
    }

    XRAPI_ATTR XrResult XRAPI_CALL x_InsertLabel(XrSession, const XrDebugUtilsLabelEXT *label) {
        g.x.labels.push_back(std::string("insert:") + label->labelName);
        return XR_SUCCESS;
    }

    /// Fires a message through the callback the engine registered, like a runtime would.
    inline void fire_debug_message(XrDebugUtilsMessageSeverityFlagsEXT severity, XrDebugUtilsMessageTypeFlagsEXT types, const char *id, const char *function, const char *text) {
        if (g.x.messenger_callback == nullptr) return;
        XrDebugUtilsObjectNameInfoEXT object{XR_TYPE_DEBUG_UTILS_OBJECT_NAME_INFO_EXT};
        object.objectName = "left-swapchain";
        XrDebugUtilsMessengerCallbackDataEXT data{XR_TYPE_DEBUG_UTILS_MESSENGER_CALLBACK_DATA_EXT};
        data.messageId = id;
        data.functionName = function;
        data.message = text;
        data.objectCount = 1;
        data.objects = &object;
        (void)g.x.messenger_callback(severity, types, &data, g.x.messenger_user);
    }

    XRAPI_ATTR XrResult XRAPI_CALL x_EnumerateInteractionRenderModelIds(XrSession, const XrInteractionRenderModelIdsEnumerateInfoEXT *, u32 capacity, u32 *count, XrRenderModelIdEXT *ids) {
        return two_call<XrRenderModelIdEXT>(g.x.render_model_ids, capacity, count, ids);
    }

    XRAPI_ATTR XrResult XRAPI_CALL x_CreateRenderModel(XrSession, const XrRenderModelCreateInfoEXT *info, XrRenderModelEXT *model) {
        ++g.x.render_models_created;
        g.x.gltf_extensions_requested.clear();
        for (u32 i = 0; i < info->gltfExtensionCount; ++i) g.x.gltf_extensions_requested.emplace_back(info->gltfExtensions[i]);
        *model = reinterpret_cast<XrRenderModelEXT>(static_cast<std::uintptr_t>(0xB000 + info->renderModelId));
        return XR_SUCCESS;
    }

    XRAPI_ATTR XrResult XRAPI_CALL x_DestroyRenderModel(XrRenderModelEXT) {
        ++g.x.render_models_destroyed;
        return XR_SUCCESS;
    }

    XRAPI_ATTR XrResult XRAPI_CALL x_GetRenderModelProperties(XrRenderModelEXT, const XrRenderModelPropertiesGetInfoEXT *, XrRenderModelPropertiesEXT *properties) {
        std::memcpy(properties->cacheId.data, g.x.cache_id, 16);
        properties->animatableNodeCount = static_cast<u32>(g.x.asset_nodes.size());
        return XR_SUCCESS;
    }

    XRAPI_ATTR XrResult XRAPI_CALL x_CreateRenderModelSpace(XrSession, const XrRenderModelSpaceCreateInfoEXT *, XrSpace *space) {
        g.calls.push_back("xrCreateRenderModelSpaceEXT");
        *space = fake_space();
        return XR_SUCCESS;
    }

    XRAPI_ATTR XrResult XRAPI_CALL x_GetRenderModelState(XrRenderModelEXT, const XrRenderModelStateGetInfoEXT *, XrRenderModelStateEXT *state) {
        if (state->nodeStateCount < g.x.asset_nodes.size()) return XR_ERROR_SIZE_INSUFFICIENT;
        for (usize i = 0; i < g.x.asset_nodes.size(); ++i) {
            state->nodeStates[i].nodePose = XrPosef{XrQuaternionf{0, 0, 0, 1}, XrVector3f{static_cast<float>(i), 0.0f, 0.0f}};
            state->nodeStates[i].isVisible = i == 0 ? XR_TRUE : XR_FALSE;
        }
        state->nodeStateCount = static_cast<u32>(g.x.asset_nodes.size());
        return XR_SUCCESS;
    }

    XRAPI_ATTR XrResult XRAPI_CALL x_EnumerateRenderModelSubactionPaths(XrRenderModelEXT, const XrInteractionRenderModelSubactionPathInfoEXT *, u32 capacity, u32 *count, XrPath *paths) {
        std::vector<XrPath> out;
        for (const std::string &text : g.x.model_user_paths) {
            XrPath path = XR_NULL_PATH;
            (void)f_StringToPath(nullptr, text.c_str(), &path);
            out.push_back(path);
        }
        return two_call<XrPath>(out, capacity, count, paths);
    }

    XRAPI_ATTR XrResult XRAPI_CALL x_CreateRenderModelAsset(XrSession, const XrRenderModelAssetCreateInfoEXT *info, XrRenderModelAssetEXT *asset) {
        ++g.x.assets_created;
        if (std::memcmp(info->cacheId.data, g.x.cache_id, 16) != 0) return XR_ERROR_VALIDATION_FAILURE;
        *asset = reinterpret_cast<XrRenderModelAssetEXT>(std::uintptr_t{0xC000});
        return XR_SUCCESS;
    }

    XRAPI_ATTR XrResult XRAPI_CALL x_DestroyRenderModelAsset(XrRenderModelAssetEXT) {
        ++g.x.assets_destroyed;
        return XR_SUCCESS;
    }

    XRAPI_ATTR XrResult XRAPI_CALL x_GetRenderModelAssetData(XrRenderModelAssetEXT, const XrRenderModelAssetDataGetInfoEXT *, XrRenderModelAssetDataEXT *data) {
        data->bufferCountOutput = static_cast<u32>(g.x.asset_bytes.size());
        if (data->bufferCapacityInput == 0) return XR_SUCCESS;
        if (data->bufferCapacityInput < g.x.asset_bytes.size()) return XR_ERROR_SIZE_INSUFFICIENT;
        std::memcpy(data->buffer, g.x.asset_bytes.data(), g.x.asset_bytes.size());
        return XR_SUCCESS;
    }

    XRAPI_ATTR XrResult XRAPI_CALL x_GetRenderModelAssetProperties(XrRenderModelAssetEXT, const XrRenderModelAssetPropertiesGetInfoEXT *, XrRenderModelAssetPropertiesEXT *properties) {
        properties->nodePropertyCount = static_cast<u32>(g.x.asset_nodes.size());
        if (properties->nodeProperties == nullptr) return XR_SUCCESS;
        for (usize i = 0; i < g.x.asset_nodes.size(); ++i) {
            std::strncpy(properties->nodeProperties[i].uniqueName, g.x.asset_nodes[i].c_str(), XR_MAX_RENDER_MODEL_ASSET_NODE_NAME_SIZE_EXT - 1);
        }
        return XR_SUCCESS;
    }

    XRAPI_ATTR XrResult XRAPI_CALL x_PollFuture(XrInstance, const XrFuturePollInfoEXT *info, XrFuturePollResultEXT *result) {
        const auto found = g.x.futures.find(reinterpret_cast<std::uint64_t>(info->future));
        if (found == g.x.futures.end()) return XR_ERROR_FUTURE_INVALID_EXT;
        result->state = found->second;
        return XR_SUCCESS;
    }

    XRAPI_ATTR XrResult XRAPI_CALL x_CancelFuture(XrInstance, const XrFutureCancelInfoEXT *info) {
        const auto key = reinterpret_cast<std::uint64_t>(info->future);
        if (g.x.futures.erase(key) == 0) return XR_ERROR_FUTURE_INVALID_EXT;
        g.x.futures_cancelled.push_back(key);
        return XR_SUCCESS;
    }

    XRAPI_ATTR XrResult XRAPI_CALL x_ParametricProperties(XrSession, const XrHapticActionInfo *, XrHapticParametricPropertiesEXT *properties) {
        properties->idealFrameSubmissionRate = 8'000'000;
        properties->minimumFirstFrameDuration = 16'000'000;
        properties->minFrequencyHz = 40.0f;
        properties->maxFrequencyHz = 300.0f;
        return XR_SUCCESS;
    }

    inline void push_visibility_mask_changed(u32 view) {
        XrEventDataVisibilityMaskChangedKHR changed{XR_TYPE_EVENT_DATA_VISIBILITY_MASK_CHANGED_KHR};
        changed.viewIndex = view;
        XrEventDataBuffer buffer{XR_TYPE_EVENT_DATA_BUFFER};
        std::memcpy(&buffer, &changed, sizeof(changed));
        g.events.push_back(buffer);
    }

    inline void push_perf_settings(XrPerfSettingsDomainEXT domain, XrPerfSettingsNotificationLevelEXT from, XrPerfSettingsNotificationLevelEXT to) {
        XrEventDataPerfSettingsEXT perf{XR_TYPE_EVENT_DATA_PERF_SETTINGS_EXT};
        perf.domain = domain;
        perf.fromLevel = from;
        perf.toLevel = to;
        XrEventDataBuffer buffer{XR_TYPE_EVENT_DATA_BUFFER};
        std::memcpy(&buffer, &perf, sizeof(perf));
        g.events.push_back(buffer);
    }

    inline void push_render_models_changed() {
        XrEventDataInteractionRenderModelsChangedEXT changed{XR_TYPE_EVENT_DATA_INTERACTION_RENDER_MODELS_CHANGED_EXT};
        XrEventDataBuffer buffer{XR_TYPE_EVENT_DATA_BUFFER};
        std::memcpy(&buffer, &changed, sizeof(changed));
        g.events.push_back(buffer);
    }

    /// The fake runtime's `xrGetInstanceProcAddr` plus the foveation extension functions; tests that use foveation pass this to `Instance::create`.
    XRAPI_ATTR XrResult XRAPI_CALL f_GetInstanceProcAddr(XrInstance, const char *name, PFN_xrVoidFunction *function) {
        struct Entry {
            const char *name;
            PFN_xrVoidFunction function;
        };
#define E(n, f) Entry{n, reinterpret_cast<PFN_xrVoidFunction>(&f)}
        static const Entry table[] = {
            E("xrEnumerateInstanceExtensionProperties", f_EnumerateInstanceExtensionProperties),
            E("xrCreateInstance", f_CreateInstance),
            E("xrDestroyInstance", f_DestroyInstance),
            E("xrGetInstanceProperties", f_GetInstanceProperties),
            E("xrPollEvent", f_PollEvent),
            E("xrResultToString", f_ResultToString),
            E("xrGetSystem", f_GetSystem),
            E("xrGetSystemProperties", f_GetSystemProperties),
            E("xrEnumerateViewConfigurations", f_EnumerateViewConfigurations),
            E("xrEnumerateViewConfigurationViews", f_EnumerateViewConfigurationViews),
            E("xrEnumerateEnvironmentBlendModes", f_EnumerateEnvironmentBlendModes),
            E("xrCreateSession", f_CreateSession),
            E("xrDestroySession", f_DestroySession),
            E("xrEnumerateReferenceSpaces", f_EnumerateReferenceSpaces),
            E("xrCreateReferenceSpace", f_CreateReferenceSpace),
            E("xrDestroySpace", f_DestroySpace),
            E("xrEnumerateSwapchainFormats", f_EnumerateSwapchainFormats),
            E("xrCreateSwapchain", f_CreateSwapchain),
            E("xrDestroySwapchain", f_DestroySwapchain),
            E("xrEnumerateSwapchainImages", f_EnumerateSwapchainImages),
            E("xrAcquireSwapchainImage", f_AcquireSwapchainImage),
            E("xrWaitSwapchainImage", f_WaitSwapchainImage),
            E("xrReleaseSwapchainImage", f_ReleaseSwapchainImage),
            E("xrBeginSession", f_BeginSession),
            E("xrEndSession", f_EndSession),
            E("xrRequestExitSession", f_RequestExitSession),
            E("xrWaitFrame", f_WaitFrame),
            E("xrBeginFrame", f_BeginFrame),
            E("xrEndFrame", f_EndFrame),
            E("xrLocateViews", f_LocateViews),
            E("xrLocateSpace", f_LocateSpace),
            E("xrStringToPath", f_StringToPath),
            E("xrPathToString", f_PathToString),
            E("xrCreateActionSet", f_CreateActionSet),
            E("xrDestroyActionSet", f_DestroyActionSet),
            E("xrCreateAction", f_CreateAction),
            E("xrDestroyAction", f_DestroyAction),
            E("xrSuggestInteractionProfileBindings", f_SuggestInteractionProfileBindings),
            E("xrAttachSessionActionSets", f_AttachSessionActionSets),
            E("xrSyncActions", f_SyncActions),
            E("xrGetActionStateBoolean", f_GetActionStateBoolean),
            E("xrGetActionStateFloat", f_GetActionStateFloat),
            E("xrGetActionStateVector2f", f_GetActionStateVector2f),
            E("xrGetActionStatePose", f_GetActionStatePose),
            E("xrCreateActionSpace", f_CreateActionSpace),
            E("xrGetCurrentInteractionProfile", f_GetCurrentInteractionProfile),
            E("xrApplyHapticFeedback", f_ApplyHapticFeedback),
            E("xrStopHapticFeedback", f_StopHapticFeedback),
            E("xrCreateFoveationProfileFB", x_CreateFoveationProfile),
            E("xrDestroyFoveationProfileFB", x_DestroyFoveationProfile),
            E("xrUpdateSwapchainFB", x_UpdateSwapchain),
            E("xrGetFoveationEyeTrackedStateMETA", x_GetFoveationEyeTrackedState),
            E("xrConvertTimespecTimeToTimeKHR", x_TimespecToTime),
            E("xrConvertTimeToTimespecTimeKHR", x_TimeToTimespec),
            E("xrGetVisibilityMaskKHR", x_GetVisibilityMask),
            E("xrLocateSpacesKHR", x_LocateSpacesBatch),
            E("xrCreateHandTrackerEXT", x_CreateHandTracker),
            E("xrDestroyHandTrackerEXT", x_DestroyHandTracker),
            E("xrLocateHandJointsEXT", x_LocateHandJoints),
            E("xrPerfSettingsSetPerformanceLevelEXT", x_PerfSetLevel),
            E("xrThermalGetTemperatureTrendEXT", x_ThermalTrend),
            E("xrCreateDebugUtilsMessengerEXT", x_CreateMessenger),
            E("xrDestroyDebugUtilsMessengerEXT", x_DestroyMessenger),
            E("xrSetDebugUtilsObjectNameEXT", x_SetObjectName),
            E("xrSessionBeginDebugUtilsLabelRegionEXT", x_BeginLabel),
            E("xrSessionEndDebugUtilsLabelRegionEXT", x_EndLabel),
            E("xrSessionInsertDebugUtilsLabelEXT", x_InsertLabel),
            E("xrEnumerateInteractionRenderModelIdsEXT", x_EnumerateInteractionRenderModelIds),
            E("xrCreateRenderModelEXT", x_CreateRenderModel),
            E("xrDestroyRenderModelEXT", x_DestroyRenderModel),
            E("xrGetRenderModelPropertiesEXT", x_GetRenderModelProperties),
            E("xrCreateRenderModelSpaceEXT", x_CreateRenderModelSpace),
            E("xrGetRenderModelStateEXT", x_GetRenderModelState),
            E("xrEnumerateRenderModelSubactionPathsEXT", x_EnumerateRenderModelSubactionPaths),
            E("xrCreateRenderModelAssetEXT", x_CreateRenderModelAsset),
            E("xrDestroyRenderModelAssetEXT", x_DestroyRenderModelAsset),
            E("xrGetRenderModelAssetDataEXT", x_GetRenderModelAssetData),
            E("xrGetRenderModelAssetPropertiesEXT", x_GetRenderModelAssetProperties),
            E("xrPollFutureEXT", x_PollFuture),
            E("xrCancelFutureEXT", x_CancelFuture),
            E("xrHapticParametricGetPropertiesEXT", x_ParametricProperties),
        };
#undef E
        for (const Entry &entry : table) {
            if (std::strcmp(entry.name, name) == 0) {
                *function = entry.function;
                return XR_SUCCESS;
            }
        }
        *function = nullptr;
        return XR_ERROR_FUNCTION_UNSUPPORTED;
    }


} // namespace
