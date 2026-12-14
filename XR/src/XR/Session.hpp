#pragma once

// The OpenXR object model, backend-neutral: an `Instance` (the runtime and the headset it exposes), a `Session` (one running experience, with its state
// machine and frame loop), `Swapchain`s of runtime-owned images and reference `Space`s. A graphics backend plugs in through `GraphicsBackend`: it names the
// extension, supplies the session binding, and says how to read its swapchain image struct. Nothing here includes a graphics API header.
//
// The frame loop is wait -> begin -> (locate views, render, release images) -> end, strictly one frame at a time; the order is checked here and a
// violation is an `ErrorKind::Contract` error before the runtime is called. See plans/vr-support.md.

#include <XR/Extensions.hpp>
#include <XR/OpenXrApi.hpp>
#include <XR/Stereo.hpp>

#include <cstddef>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace SFT::XR {

    /// A fragment density map the runtime supplies for one swapchain image when its swapchain was created with `SwapchainDesc::foveation_density_map`.
    struct DensityMapImage {
        /// The API's native image handle as an integer (a `VkImage`); 0 when the runtime gave none.
        u64 image = 0;
        u32 width = 0;
        u32 height = 0;
    };

    /// How a graphics API takes part in an OpenXR session. One implementation per API (Vulkan, D3D12, ...), living with that backend.
    class GraphicsBackend {
      public:
        virtual ~GraphicsBackend() = default;

        /// The instance extension to enable (`XR_KHR_vulkan_enable2`, `XR_KHR_D3D12_enable`, ...).
        [[nodiscard]] virtual std::string_view extension_name() const = 0;

        /// `type` of this API's `XrSwapchainImage*` struct.
        [[nodiscard]] virtual XrStructureType swapchain_image_type() const = 0;

        /// `sizeof` this API's `XrSwapchainImage*` struct.
        [[nodiscard]] virtual usize swapchain_image_size() const = 0;

        /// The native image in one enumerated struct (a `VkImage`, an `ID3D12Resource*`), as an opaque integer.
        ///
        /// @param image One element of the enumerated array.
        [[nodiscard]] virtual u64 native_image(const XrSwapchainImageBaseHeader &image) const = 0;

        /// `sizeof` the structure this API's foveation extension chains to each enumerated image to return its density map (`XrSwapchainImageFoveationVulkanFB`), or
        /// 0 for an API with none. Only used for swapchains created with `foveation_density_map`.
        [[nodiscard]] virtual usize density_map_struct_size() const { return 0; }

        /// `type` of that structure.
        [[nodiscard]] virtual XrStructureType density_map_struct_type() const { return XR_TYPE_UNKNOWN; }

        /// Reads the density map out of the structure the runtime filled.
        ///
        /// @param structure The chained structure after `xrEnumerateSwapchainImages`.
        [[nodiscard]] virtual DensityMapImage density_map_image(const XrBaseInStructure &structure) const { (void)structure; return {}; }
    };

    /// What to ask of the runtime when creating an `Instance`.
    struct InstanceDesc {
        std::string application_name = "Sturdy application";
        u32 application_version = 1;
        std::string engine_name = "SturdyEngine";
        u32 engine_version = 1;
        /// Extensions that must be available (the graphics API's, always); creation fails without them.
        std::vector<std::string> required_extensions;
        /// Extensions enabled when the runtime has them, by name; see `Instance::has_extension`.
        std::vector<std::string> optional_extensions;
        /// Also enable every default-on extension (`known_extensions()` with `ExtensionPolicy::DefaultOn`) the runtime offers: composition layer types, time
        /// conversion, hand and gaze tracking, controller profiles, visibility mask, render models, performance settings, futures. Nothing is required.
        bool enable_defaults = true;
        /// Default-on extensions to leave off (a title that wants to prove it works without hand tracking, say).
        std::vector<std::string> disabled_extensions;
        /// Opt-in extensions to enable when offered (`ExtensionPolicy::OptIn`: debug utils, frame synthesis), by name.
        std::vector<std::string> opt_in_extensions;
        /// Features to enable the extensions of (runtime foveation, debug utils, frame synthesis).
        std::vector<Feature> features;
    };

    /// The headset the runtime reports.
    struct SystemInfo {
        XrSystemId id = XR_NULL_SYSTEM_ID;
        std::string name;
        u32 vendor_id = 0;
        u32 max_swapchain_width = 0;
        u32 max_swapchain_height = 0;
        u32 max_layers = 0;
        bool orientation_tracking = false;
        bool position_tracking = false;
        /// The runtime says its eye tracking is good enough to aim with (`XR_EXT_eye_gaze_interaction`, and only when that extension is enabled).
        /// Extension presence alone proves nothing: runtimes without the hardware still list it.
        bool eye_gaze_interaction = false;
        /// The headset can tell whether it is being worn (`XR_EXT_user_presence`, and only when enabled).
        bool user_presence = false;
        /// The runtime can drive foveation from the eyes itself (`XR_META_foveation_eye_tracked`, and only when enabled): the application renders into the
        /// fragment-density-map swapchains the runtime provides and the runtime positions the fine region. The Steam Frame's recommended path.
        bool foveation_eye_tracked = false;
        /// The headset has hand tracking (`XR_EXT_hand_tracking`, and only when enabled). Enabled-but-unsupported is common: a controller-only headset lists it.
        bool hand_tracking = false;
        /// The runtime supports parametric haptics (`XR_EXT_haptic_parametric`, and only when enabled).
        bool haptic_parametric = false;
    };

    /// The OpenXR extensions the engine uses when a runtime offers them: pass as `InstanceDesc::optional_extensions`. Each is optional and only ever
    /// enables extra capability (gaze, hand tracking, foveation, depth submission); nothing in the core path depends on one. Vendor-specific entries
    /// (`XR_FB_*`, `XR_META_*`, `XR_VARJO_*`, `XR_ANDROID_*`) are listed so a runtime that has them can be used fully; the Khronos/EXT ones come first.
    ///
    /// @return The extension names.
    [[nodiscard]] std::vector<std::string> recommended_optional_extensions();

    /// One view's recommended and maximum render-target sizes.
    struct ViewConfigurationView {
        u32 recommended_width = 0;
        u32 recommended_height = 0;
        u32 recommended_samples = 1;
        u32 max_width = 0;
        u32 max_height = 0;
        u32 max_samples = 1;
    };

    /// How many views the headset has and how large to render each.
    struct ViewConfiguration {
        XrViewConfigurationType type = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
        std::vector<ViewConfigurationView> views;
    };

    /// The session lifecycle as the runtime reports it (`XrSessionState`).
    enum class SessionState : u32 {
        Unknown,
        Idle,
        Ready,
        Synchronized,
        Visible,
        Focused,
        Stopping,
        LossPending,
        Exiting,
    };

    /// Something the runtime told the application, reduced to what the engine reacts to.
    struct Event {
        enum class Kind : u32 {
            SessionStateChanged,
            InstanceLossPending,
            ReferenceSpaceChangePending,
            InteractionProfileChanged,
            EventsLost,
            /// `XR_EXT_user_presence`: the headset was put on or taken off (`user_present`).
            UserPresenceChanged,
            /// `XR_KHR_visibility_mask`: the mesh of view `view_index` changed; fetch it again.
            VisibilityMaskChanged,
            /// `XR_EXT_performance_settings`: a thermal level moved (`perf_domain`, `perf_from`, `perf_to`).
            PerfSettings,
            /// `XR_EXT_interaction_render_model`: the devices in the user's hands changed; list the models again.
            InteractionRenderModelsChanged,
            Other,
        };
        Kind kind = Kind::Other;
        /// For `SessionStateChanged`: the new state.
        SessionState state = SessionState::Unknown;
        /// For `SessionStateChanged` and `InstanceLossPending`: when it takes effect (runtime time, nanoseconds).
        i64 time = 0;
        /// For `EventsLost`: how many events the application missed.
        u32 lost_count = 0;
        /// For `UserPresenceChanged`: whether someone is wearing the headset now.
        bool user_present = false;
        /// For `VisibilityMaskChanged`: which view.
        u32 view_index = 0;
        /// For `PerfSettings`: the domain (1 CPU, 2 GPU as OpenXR numbers them) and the notification levels (`XrPerfSettingsNotificationLevelEXT` values).
        i32 perf_domain = 0;
        i32 perf_from = 0;
        i32 perf_to = 0;
    };

    /// A connection to an OpenXR runtime. Move-only; destroy it after everything created from it.
    class Instance {
      public:
        Instance() noexcept = default;
        ~Instance();
        Instance(const Instance &) = delete;
        Instance &operator=(const Instance &) = delete;
        Instance(Instance &&other) noexcept;
        Instance &operator=(Instance &&other) noexcept;

        /// The extensions the runtime offers.
        ///
        /// @param get_proc_addr `xrGetInstanceProcAddr` of the loader (or a fake).
        ///
        /// @return The extension names, or why they could not be listed.
        [[nodiscard]] static Expected<std::vector<std::string>> available_extensions(PFN_xrGetInstanceProcAddr get_proc_addr);

        /// Creates the instance: checks the required extensions are offered, enables them and every offered optional one, and binds the functions.
        ///
        /// @param get_proc_addr `xrGetInstanceProcAddr` of the loader (or a fake).
        /// @param desc Application identity and extensions.
        ///
        /// @return The instance, `Unsupported` when a required extension is missing, or the runtime's error.
        [[nodiscard]] static Expected<Instance> create(PFN_xrGetInstanceProcAddr get_proc_addr, const InstanceDesc &desc);

        /// Whether this is a live instance.
        ///
        /// @note This function does not throw exceptions.
        [[nodiscard]] bool valid() const noexcept { return handle_ != XR_NULL_HANDLE; }

        /// The function table (stable for the instance's life, even if the `Instance` is moved).
        ///
        /// @note This function does not throw exceptions.
        [[nodiscard]] const OpenXrApi &api() const noexcept { return *api_; }

        /// The raw handle, for backend code that calls extension functions.
        ///
        /// @note This function does not throw exceptions.
        [[nodiscard]] XrInstance handle() const noexcept { return handle_; }

        /// Resolves an extension function by name (`xrGetVulkanGraphicsRequirements2KHR`, ...).
        ///
        /// @param name Function name.
        ///
        /// @return The function, or null when the runtime does not have it.
        [[nodiscard]] PFN_xrVoidFunction proc(const char *name) const;

        /// The runtime's name and version, as it reports them.
        ///
        /// @note This function does not throw exceptions.
        [[nodiscard]] const std::string &runtime_name() const noexcept { return runtime_name_; }
        [[nodiscard]] u64 runtime_version() const noexcept { return runtime_version_; }

        /// The extensions that were enabled.
        ///
        /// @note This function does not throw exceptions.
        [[nodiscard]] const std::vector<std::string> &enabled_extensions() const noexcept { return enabled_extensions_; }

        /// Whether `name` was enabled.
        ///
        /// @param name Extension name.
        /// @note This function does not throw exceptions.
        [[nodiscard]] bool has_extension(std::string_view name) const noexcept;

        /// What the enabled extensions make available. Hardware-dependent capabilities (hand tracking, eye gaze, parametric haptics) are *enabled* here and
        /// *supported* in `SystemInfo`: check both.
        ///
        /// @note This function does not throw exceptions.
        [[nodiscard]] const Features &features() const noexcept { return features_; }

        /// One line per category summarising what was enabled and what the runtime did not offer, for the startup log.
        [[nodiscard]] std::string describe_extensions() const;

        /// Resolves an extension function as `Fn`.
        ///
        /// @tparam Fn The function pointer type (`PFN_xr...`).
        /// @param name Function name.
        ///
        /// @return The function, or null when the runtime does not provide it.
        template <class Fn>
        [[nodiscard]] Fn function(const char *name) const {
            return reinterpret_cast<Fn>(proc(name));
        }

        /// The head-mounted display.
        ///
        /// @return The system, `Unsupported` when no headset is connected (`XR_ERROR_FORM_FACTOR_UNAVAILABLE`), or the runtime's error.
        [[nodiscard]] Expected<SystemInfo> get_head_mounted_system() const;

        /// The primary stereo view configuration of `system` (or quad-view where the runtime offers only that).
        ///
        /// @param system A system from `get_head_mounted_system`.
        ///
        /// @return The view sizes, or the runtime's error.
        [[nodiscard]] Expected<ViewConfiguration> get_view_configuration(XrSystemId system) const;

        /// The environment blend modes `system` supports for `view_configuration` (opaque for VR, additive/alpha for AR passthrough).
        ///
        /// @param system A system.
        /// @param view_configuration The view configuration type.
        ///
        /// @return The modes in the runtime's order of preference.
        [[nodiscard]] Expected<std::vector<XrEnvironmentBlendMode>> get_blend_modes(XrSystemId system, XrViewConfigurationType view_configuration) const;

        /// Takes the next pending runtime event, if any. Call until empty once per frame.
        ///
        /// @return The event, or empty when the queue is empty.
        [[nodiscard]] std::optional<Event> poll_event();

      private:
        void destroy() noexcept;

        std::unique_ptr<OpenXrApi> api_;
        XrInstance handle_ = XR_NULL_HANDLE;
        std::string runtime_name_;
        u64 runtime_version_ = 0;
        std::vector<std::string> enabled_extensions_;
        std::vector<std::string> not_offered_;
        Features features_;
    };

    /// Where a space is relative to another, as the runtime located it.
    struct SpaceLocation {
        Pose pose;
        bool orientation_valid = false;
        bool position_valid = false;
        bool orientation_tracked = false;
        bool position_tracked = false;
        /// For an eye gaze space located with `eye_gaze_sample_time`: when the eyes were actually measured (runtime time, nanoseconds); 0 otherwise.
        i64 sample_time = 0;
        /// Orientation is valid: a ray or direction can be built from it.
        [[nodiscard]] bool usable() const noexcept { return orientation_valid; }
    };

    /// A pose-tracking coordinate frame. Move-only.
    class Space {
      public:
        Space() noexcept = default;
        ~Space();
        Space(const Space &) = delete;
        Space &operator=(const Space &) = delete;
        Space(Space &&other) noexcept;
        Space &operator=(Space &&other) noexcept;

        [[nodiscard]] XrSpace handle() const noexcept { return handle_; }
        [[nodiscard]] bool valid() const noexcept { return handle_ != XR_NULL_HANDLE; }

        /// Where this space is, relative to `base`, at `time`.
        ///
        /// @param base The space the pose is expressed in.
        /// @param time Runtime time (`FrameState::predicted_display_time`).
        /// @param eye_gaze_sample_time Chain `XrEyeGazeSampleTimeEXT` so `SpaceLocation::sample_time` reports when the eyes were measured (only for an
        ///        eye gaze action space, and only with `XR_EXT_eye_gaze_interaction` enabled).
        ///
        /// @return The location, or the runtime's error.
        [[nodiscard]] Expected<SpaceLocation> locate(const Space &base, i64 time, bool eye_gaze_sample_time = false) const;

      private:
        friend class Session;
        friend class Input;
        friend class RenderModel;
        void destroy() noexcept;

        const OpenXrApi *api_ = nullptr;
        XrInstance instance_ = XR_NULL_HANDLE;
        XrSpace handle_ = XR_NULL_HANDLE;
    };

    /// Which tracked origin a reference space is anchored to.
    enum class ReferenceSpace : u32 {
        /// Follows the head (HMD-locked content).
        View,
        /// Seated: origin near where the session started; may drift, never needs a floor.
        Local,
        /// Standing: origin on the floor in the middle of the play area.
        Stage,
        /// Like `Local` but with the origin on the floor under where the user started (`XR_EXT_local_floor`): standing and seated experiences without a stage setup.
        LocalFloor,
    };

    /// What a swapchain is for.
    struct SwapchainDesc {
        /// A graphics API format value (`VkFormat`, `DXGI_FORMAT`), one of the formats the session reports.
        i64 format = 0;
        u32 width = 0;
        u32 height = 0;
        /// 2 for a single image holding both eyes as array layers (the multiview layout); 1 for one swapchain per eye.
        u32 array_size = 1;
        u32 sample_count = 1;
        u32 mip_count = 1;
        /// Colour targets (rendered into), versus depth targets.
        bool color = true;
        bool sampled = true;
        /// 6 for a cube map (`XR_KHR_composition_layer_cube`'s `CubeLayer`), 1 otherwise.
        u32 face_count = 1;
        /// Create the swapchain able to carry a runtime foveation profile as a fragment density map (`XR_FB_foveation`: `XrSwapchainCreateInfoFoveationFB` with the
        /// density-map bit). Needs `XR_FB_foveation` enabled; ignored otherwise.
        bool foveation_density_map = false;
    };

    /// A ring of runtime-owned images. Move-only; destroy before the session.
    class Swapchain {
      public:
        Swapchain() noexcept = default;
        ~Swapchain();
        Swapchain(const Swapchain &) = delete;
        Swapchain &operator=(const Swapchain &) = delete;
        Swapchain(Swapchain &&other) noexcept;
        Swapchain &operator=(Swapchain &&other) noexcept;

        [[nodiscard]] XrSwapchain handle() const noexcept { return handle_; }
        [[nodiscard]] bool valid() const noexcept { return handle_ != XR_NULL_HANDLE; }
        [[nodiscard]] const SwapchainDesc &desc() const noexcept { return desc_; }

        /// The native images, indexed by what `acquire` returns.
        [[nodiscard]] std::span<const u64> images() const noexcept { return images_; }

        /// The runtime's fragment density map for each image (same indices as `images()`), when the swapchain was created with `foveation_density_map` on a
        /// backend that supports it; empty otherwise.
        [[nodiscard]] std::span<const DensityMapImage> density_maps() const noexcept { return density_maps_; }

        /// Takes the next image to render into.
        ///
        /// @return The index into `images()`.
        [[nodiscard]] Expected<u32> acquire();

        /// Waits until the acquired image may be written (the compositor has finished reading it).
        ///
        /// @param timeout_ns How long to wait, in nanoseconds; negative waits indefinitely.
        ///
        /// @return Success, or the runtime's error; a timeout is reported as an error too (`XR_TIMEOUT_EXPIRED`).
        [[nodiscard]] Expected<void> wait(i64 timeout_ns = -1);

        /// Hands the image back to the compositor. It must have been acquired and waited on.
        ///
        /// @return Success or the runtime's error.
        [[nodiscard]] Expected<void> release();

      private:
        friend class Session;
        void destroy() noexcept;

        const OpenXrApi *api_ = nullptr;
        XrInstance instance_ = XR_NULL_HANDLE;
        XrSwapchain handle_ = XR_NULL_HANDLE;
        SwapchainDesc desc_;
        std::vector<u64> images_;
        std::vector<DensityMapImage> density_maps_;
    };

    /// What `Session::wait_frame` learned.
    struct FrameState {
        /// When this frame will be displayed (runtime time, nanoseconds); poses are located for this moment.
        i64 predicted_display_time = 0;
        i64 predicted_display_period = 0;
        /// False while the headset is not visible: skip rendering and submit no layers.
        bool should_render = false;
    };

    /// The views located for a frame.
    struct LocatedViews {
        StereoViews views;
        bool position_valid = false;
        bool orientation_valid = false;
        /// False when the runtime could not locate the views this frame (tracking lost): do not render from stale poses.
        bool usable() const noexcept { return orientation_valid && views.count > 0; }
    };

    /// One eye's contribution to the projection layer submitted at the end of a frame.
    struct ProjectionLayerView {
        const Swapchain *swapchain = nullptr;
        u32 array_index = 0;
        /// The part of the swapchain image the eye was rendered into.
        i32 x = 0;
        i32 y = 0;
        u32 width = 0;
        u32 height = 0;
        /// The pose and field of view the image was rendered with (the located views of this frame).
        EyeView eye;
    };

    /// What changed in one `Session::update`.
    struct SessionUpdate {
        /// The session began running (`xrBeginSession`): start the frame loop.
        bool started = false;
        /// The session stopped running (`xrEndSession`): stop the frame loop.
        bool stopped = false;
        /// The user asked to leave (or the runtime is shutting down): destroy the session.
        bool exit_requested = false;
        /// The session or instance was lost: tear down and start again.
        bool lost = false;
        /// The input focus changed.
        bool focus_changed = false;
        u32 events_lost = 0;
        /// The headset was put on or taken off (`XR_EXT_user_presence`); `user_present` is the new state.
        bool user_present_changed = false;
        bool user_present = true;
        /// The active interaction profile of some user path changed (a controller was switched on, or swapped): re-read `Input::current_profile`.
        bool interaction_profile_changed = false;
        /// Bit i set: view i's visibility mask changed (`VisibilityMasks::invalidate_views`).
        u32 visibility_mask_changed_views = 0;
        /// The thermal levels that moved since the last update.
        struct PerfChange {
            i32 domain = 0;
            i32 from = 0;
            i32 to = 0;
        };
        std::vector<PerfChange> performance_changes;
        /// The controllers or hands in use changed: ask `RenderModels::interaction_model_ids` again.
        bool render_models_changed = false;
    };

    /// One running VR experience. Move-only. The `Instance` it was created from must outlive it.
    class Session {
      public:
        Session() noexcept = default;
        ~Session();
        Session(const Session &) = delete;
        Session &operator=(const Session &) = delete;
        Session(Session &&other) noexcept;
        Session &operator=(Session &&other) noexcept;

        /// Creates the session.
        ///
        /// @param instance The instance; it must stay alive (it may be moved) until the session is destroyed.
        /// @param system The headset.
        /// @param view_configuration From `Instance::get_view_configuration`; decides how many views `locate_views` returns.
        /// @param backend The graphics API's swapchain image description; must outlive the session.
        /// @param graphics_binding The API's `XrGraphicsBinding*` struct, chained into `XrSessionCreateInfo`; must stay valid for the call.
        ///
        /// @return The session, or the runtime's error (for example `XR_ERROR_GRAPHICS_DEVICE_INVALID`).
        [[nodiscard]] static Expected<Session> create(const Instance &instance, const SystemInfo &system, const ViewConfiguration &view_configuration,
                                                      const GraphicsBackend &backend, const void *graphics_binding);

        [[nodiscard]] bool valid() const noexcept { return handle_ != XR_NULL_HANDLE; }
        [[nodiscard]] XrSession handle() const noexcept { return handle_; }
        [[nodiscard]] SessionState state() const noexcept { return state_; }
        /// The function table and instance this session was created from, for extension code that calls its own functions.
        [[nodiscard]] const OpenXrApi &api() const noexcept { return *api_; }
        [[nodiscard]] XrInstance instance_handle() const noexcept { return instance_; }

        /// Whether `xrBeginSession` has been called and `xrEndSession` has not: the only time the frame loop may run.
        [[nodiscard]] bool running() const noexcept { return running_; }

        /// Handles one runtime event for this session: begins the session on `Ready`, ends it on `Stopping`, and records loss and exit.
        ///
        /// @param event An event from `Instance::poll_event`.
        /// @param update Accumulates what changed; may be untouched.
        ///
        /// @return Success, or the runtime's error from `xrBeginSession` / `xrEndSession`.
        [[nodiscard]] Expected<void> handle_event(const Event &event, SessionUpdate &update);

        /// Drains the instance's event queue through `handle_event`.
        ///
        /// @return What changed since the last call.
        [[nodiscard]] Expected<SessionUpdate> update();

        /// Asks the runtime to end the session (the user chose to quit from inside the application).
        ///
        /// @return Success or the runtime's error.
        [[nodiscard]] Expected<void> request_exit();

        /// The swapchain formats the runtime accepts, in its order of preference.
        ///
        /// @return The graphics API's format values.
        [[nodiscard]] Expected<std::vector<i64>> swapchain_formats() const;

        /// Picks the first of `preferred` the runtime supports, else the runtime's own first choice.
        ///
        /// @param preferred Formats in order of preference.
        ///
        /// @return The format, or `Unsupported` when the runtime lists none.
        [[nodiscard]] Expected<i64> pick_swapchain_format(std::span<const i64> preferred) const;

        /// Creates a swapchain and enumerates its images.
        ///
        /// @param desc Size, format and usage.
        ///
        /// @return The swapchain, or the runtime's error.
        [[nodiscard]] Expected<Swapchain> create_swapchain(const SwapchainDesc &desc) const;

        /// Creates a reference space.
        ///
        /// @param type The origin.
        /// @param offset Where the space sits relative to that origin.
        ///
        /// @return The space, or the runtime's error (`Stage` is unsupported on some runtimes).
        [[nodiscard]] Expected<Space> create_reference_space(ReferenceSpace type, const Pose &offset = {}) const;

        /// Blocks until the runtime wants the next frame, and says when it will be shown.
        ///
        /// @return The timing, or `Contract` when a frame is already in flight (waited or begun but not ended) or the session is not running.
        [[nodiscard]] Expected<FrameState> wait_frame();

        /// Starts the frame. Must follow `wait_frame`.
        ///
        /// @return Success, or `Contract` without a prior `wait_frame`. A frame the runtime discarded still has to be ended; see `frame_discarded`.
        [[nodiscard]] Expected<void> begin_frame();

        /// Whether the last `begin_frame` was discarded by the runtime (the previous frame had not been ended in time). Such a frame should not be rendered.
        [[nodiscard]] bool frame_discarded() const noexcept { return frame_discarded_; }

        /// Where each view is, in `space`, at `display_time`.
        ///
        /// @param space The space the poses are expressed in.
        /// @param display_time `FrameState::predicted_display_time`.
        ///
        /// @return The views (one per view of the configuration), or the runtime's error.
        [[nodiscard]] Expected<LocatedViews> locate_views(const Space &space, i64 display_time) const;

        /// Submits the frame. Must follow `begin_frame`.
        ///
        /// @param display_time The `predicted_display_time` of this frame.
        /// @param blend_mode How the image composites with the real world (`XR_ENVIRONMENT_BLEND_MODE_OPAQUE` for VR).
        /// @param space The space the views were located in.
        /// @param layer Each view's rendered image; empty submits a frame with no layers (nothing was rendered).
        ///
        /// @return Success, `Contract` without a prior `begin_frame`, or the runtime's error.
        [[nodiscard]] Expected<void> end_frame(i64 display_time, XrEnvironmentBlendMode blend_mode, const Space &space,
                                               std::span<const ProjectionLayerView> layer);

        /// Ends the frame with a `XrFrameEndInfo` the caller built (see `submit_frame` in Layers.hpp, which is what applications use for anything beyond a single
        /// projection layer). Does the call-order check and leaves the frame loop ready for the next frame whether or not the runtime accepted it.
        [[nodiscard]] Expected<void> end_frame_raw(const XrFrameEndInfo &info);

        /// Where many spaces are, relative to `base`, at `time`: one call with `XR_KHR_locate_spaces`, a loop of `Space::locate` without it.
        ///
        /// @param base The space the poses are expressed in.
        /// @param time Runtime time.
        /// @param spaces The spaces to locate.
        ///
        /// @return One location per space in order, or the runtime's error.
        [[nodiscard]] Expected<std::vector<SpaceLocation>> locate_spaces(const Space &base, i64 time, std::span<const Space *const> spaces) const;

        /// What the instance this session was created from made available.
        [[nodiscard]] const Features &features() const noexcept { return features_; }

      private:
        enum class FrameStage : u32 { None, Waited, Begun };

        void destroy() noexcept;

        // The table and handle rather than the Instance object, so moving the Instance does not leave the session pointing at nothing.
        const OpenXrApi *api_ = nullptr;
        XrInstance instance_ = XR_NULL_HANDLE;
        const GraphicsBackend *backend_ = nullptr;
        XrSession handle_ = XR_NULL_HANDLE;
        XrViewConfigurationType view_type_ = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
        u32 view_count_ = 0;
        SessionState state_ = SessionState::Unknown;
        bool running_ = false;
        bool frame_discarded_ = false;
        FrameStage stage_ = FrameStage::None;
        Features features_;
    };

} // namespace SFT::XR
