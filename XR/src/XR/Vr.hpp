#pragma once

// VR as a live service. `VrRuntime` owns the whole OpenXR lifecycle (loader, instance, session, spaces, input, swapchains, trackers) and keeps it matching a
// `VrSettings` the application may change at any moment. Nothing about VR needs the application restarted:
//
//  * turning VR on or off, plugging the headset in or out, the runtime restarting, the session being lost, the user taking the headset off, and the graphics
//    device being replaced under the session are all things the runtime recovers from by itself, between frames;
//  * every field of `VrSettings` applies either in place or by an automatic internal rebuild (a new session, or a new instance for the few settings OpenXR
//    fixes at instance creation). `ApplyMode` has no "restart required" value on purpose: a setting that cannot apply live is a bug in this class, and the test
//    that changes every field in turn is what keeps that true.
//
// The graphics API sits behind `VrGraphicsHost`, which the engine implements per API: it puts the engine's device where the runtime needs it (for Vulkan that is a
// live device switch through the engine's own `switch_device`, so the app keeps running), hands over the session binding, and gives the device back when VR stops.

#include <XR/EyeGaze.hpp>
#include <XR/Foveation.hpp>
#include <XR/Hands.hpp>
#include <XR/Input.hpp>
#include <XR/Layers.hpp>
#include <XR/Performance.hpp>
#include <XR/Session.hpp>
#include <XR/Time.hpp>
#include <XR/VisibilityMask.hpp>

#include <Gaze/Service.hpp>

#include <functional>
#include <memory>
#include <optional>

namespace SFT::XR {

    enum class VrState : u32 {
        /// VR is off (never asked for, or turned off).
        Off,
        /// VR is on but there is no runtime or headset right now (not installed, not running, not plugged in, device refused). Looked for again on a timer: plugging
        /// in or starting the runtime is enough.
        WaitingForRuntime,
        /// A session exists and is being brought up (waiting for the runtime to say READY).
        Starting,
        /// Frames can be rendered.
        Running,
        /// Being rebuilt (a setting changed, the session was lost, the device was replaced); returns to Running by itself.
        Rebuilding,
    };

    /// How the foveation of the VR views is produced.
    enum class VrFoveationMode : u32 {
        /// Full resolution everywhere.
        Off,
        /// The engine shades the periphery coarser from the user's gaze (`Gaze::plan_view_rate_maps`); works on any runtime with variable rate shading.
        Engine,
        /// The runtime drives it (`XR_FB_foveation` family, eye-tracked where the headset has it): the Steam Frame's and Quest's own path. Where the runtime lacks
        /// it, the engine's own shading takes over (`Engine`): `VrRuntime::effective_foveation` says which is in effect.
        Runtime,
    };

    /// Everything about VR an application can change while it runs.
    struct VrSettings {
        bool enabled = false;
        std::string application_name = "Sturdy application";

        // ---- extension policy: fixed by OpenXR per instance, so a change rebuilds the instance (automatically, between frames) ----
        bool enable_default_extensions = true;
        std::vector<std::string> disabled_extensions;
        std::vector<std::string> opt_in_extensions;
        std::vector<Feature> features;

        // ---- everything below applies in place ----
        /// Scales the recommended per-eye resolution (0.25 to 2): the swapchains are re-created at the new size before the next frame.
        f32 render_scale = 1.0f;
        /// Submit depth with the projection layer where the runtime can use it (`XR_KHR_composition_layer_depth`).
        bool submit_depth = true;
        ReferenceSpace reference_space = ReferenceSpace::Local;
        /// `XR_ENVIRONMENT_BLEND_MODE_*`: opaque for VR, additive or alpha-blend for passthrough where the headset offers it (falls back to the first it has).
        XrEnvironmentBlendMode blend_mode = XR_ENVIRONMENT_BLEND_MODE_OPAQUE;
        std::optional<PerfLevel> cpu_level;
        std::optional<PerfLevel> gpu_level;
        VrFoveationMode foveation = VrFoveationMode::Runtime;
        FoveationLevel foveation_level = FoveationLevel::High;
        bool foveation_dynamic = false;
        bool foveation_eye_tracked = true;
        /// Feed the headset's eye tracker into the engine's gaze service.
        bool eye_gaze = true;
        bool track_left_hand = true;
        bool track_right_hand = true;
        HandMotionRange hand_motion_range = HandMotionRange::Unobstructed;
    };

    /// What `VrRuntime::set_settings` did. There is deliberately no "restart required".
    enum class ApplyMode : u32 {
        /// Nothing differed.
        NoChange,
        /// Applied to the running session without interrupting it.
        InPlace,
        /// Applied by rebuilding the session (or the instance) internally; VR came back by itself.
        Rebuilt,
    };

    struct ApplyReport {
        ApplyMode mode = ApplyMode::NoChange;
        /// One line per thing that changed, saying how, for a settings screen or a log.
        std::vector<std::string> changes;
    };

    /// The graphics API's side, implemented by the engine. All calls happen on the thread that drives `VrRuntime`, between frames.
    class VrGraphicsHost {
      public:
        virtual ~VrGraphicsHost() = default;

        /// The instance extension to require (`XR_KHR_vulkan_enable2`, ...).
        [[nodiscard]] virtual std::string_view extension_name() const = 0;

        /// How this API's swapchain images are described to the OpenXR layer.
        [[nodiscard]] virtual const GraphicsBackend &images() const = 0;

        /// Swapchain formats in order of preference (API format values); the first the runtime lists is used.
        [[nodiscard]] virtual std::span<const i64> preferred_color_formats() const = 0;
        /// Depth swapchain formats in order of preference, used when `VrSettings` asks for submitted depth (reprojection, `XR_KHR_composition_layer_depth`).
        [[nodiscard]] virtual std::span<const i64> preferred_depth_formats() const = 0;

        /// Puts the engine's graphics device where the runtime needs it for this instance and system: queries the runtime's requirements and replaces the live device
        /// through the engine (a device switch: the app keeps running and its assets are re-created on the new device). Called again, and must be idempotent, when the
        /// device may have been replaced since (it then just re-reads the handles).
        ///
        /// @param instance The OpenXR instance (extensions enabled, function table bound).
        /// @param system The headset.
        ///
        /// @return Success, or why the device could not be placed (the previous device is left running).
        [[nodiscard]] virtual Expected<void> attach(const Instance &instance, const SystemInfo &system) = 0;

        /// The `XrGraphicsBinding*` for `Session::create`, valid after a successful `attach` until the device changes again.
        [[nodiscard]] virtual const void *session_binding() const = 0;

        /// Gives the device back to ordinary selection (a device switch without the runtime's hooks). Safe when nothing is attached.
        virtual void detach() = 0;

        /// Changes whenever the graphics device was replaced (a switch, a device-loss recovery): the session bound to the old one is dead and is rebuilt.
        [[nodiscard]] virtual u64 device_generation() const = 0;
    };

    struct VrRuntimeDesc {
        /// The graphics side; must outlive the runtime.
        VrGraphicsHost *host = nullptr;
        /// Where the headset's eye tracker is registered while a session runs; null for none. Must outlive the runtime.
        Gaze::Service *gaze = nullptr;
        /// `xrGetInstanceProcAddr` to use instead of opening the system's OpenXR loader (tests, a bundled runtime).
        PFN_xrGetInstanceProcAddr get_proc_addr = nullptr;
        /// Called every time a session is (re)built, before the action sets are attached: declare the application's actions and bindings here. It must declare the
        /// same actions in the same order each time so `ActionId`s stay valid across rebuilds.
        std::function<void(InputBuilder &)> declare_actions;
        /// How long to wait between looks for a runtime or headset that is not there, nanoseconds.
        i64 retry_interval_ns = 2'000'000'000;
        /// Formats and sizes: the swapchain's sample count.
        u32 sample_count = 1;
    };

    /// One frame's worth of what the renderer needs.
    struct VrFrame {
        /// When this frame will be shown (runtime time).
        i64 display_time = 0;
        /// False while the headset is not visible: skip rendering and call `end_frame` (which then submits no layers).
        bool should_render = false;
        /// Where each eye is, in the settings' reference space, and what it sees. Usable when `should_render`.
        LocatedViews views;
        /// The acquired colour image (a native handle: `VkImage` ...) and its layout: one array layer per view.
        u64 color_image = 0;
        /// The acquired depth image, 0 when no depth is submitted.
        u64 depth_image = 0;
        u32 width = 0;
        u32 height = 0;
        u32 array_layers = 0;
        i64 color_format = 0;
        i64 depth_format = 0;
        /// The runtime's fragment density map for this image when foveation is in `Runtime` mode (the Vulkan density map), else empty.
        DensityMapImage density_map;
        /// Tracked hands, by `Hand` (inactive when untracked or not enabled).
        std::array<HandState, 2> hands;
        /// The runtime's eye-tracked foveation centres when `Runtime` foveation with eye tracking is active.
        std::optional<EyeTrackedFoveation> eye_tracked_foveation;
    };

    /// What happened during `VrRuntime::update`.
    struct VrUpdate {
        bool started = false;
        bool stopped = false;
        /// The session or instance was rebuilt (a setting, a loss, a device replacement).
        bool rebuilt = false;
        bool focus_changed = false;
        bool user_present_changed = false;
        bool user_present = true;
        u32 visibility_mask_changed_views = 0;
        /// Thermal levels that moved (see `Performance`).
        std::vector<SessionUpdate::PerfChange> performance_changes;
    };

    class VrRuntime {
      public:
        ~VrRuntime();
        VrRuntime(const VrRuntime &) = delete;
        VrRuntime &operator=(const VrRuntime &) = delete;

        /// @param desc The graphics host and options.
        ///
        /// @return The runtime (VR off), or `Contract` without a host.
        [[nodiscard]] static Expected<std::unique_ptr<VrRuntime>> create(VrRuntimeDesc desc);

        /// Makes VR match `settings`, now. Turning VR on with no headset is not an error: the state becomes `WaitingForRuntime` and the headset is looked for until it
        /// appears.
        ///
        /// @return What was done, or an error only for a malformed settings value (a render scale outside 0.25 to 2, ...).
        [[nodiscard]] Expected<ApplyReport> set_settings(const VrSettings &settings);

        [[nodiscard]] const VrSettings &settings() const noexcept { return settings_; }
        [[nodiscard]] VrState state() const noexcept { return state_; }

        /// Why VR is not running, in words for a settings screen ("no OpenXR runtime found", "no headset connected", ...); empty while Running or Off.
        [[nodiscard]] const std::string &status() const noexcept { return status_; }

        /// Call once per frame (or more often) from the thread that drives frames, before `begin_frame`: looks for a missing runtime, pumps events, recovers from
        /// losses and device replacement, registers and removes the gaze provider.
        ///
        /// @param now_ns The engine clock now.
        [[nodiscard]] Expected<VrUpdate> update(i64 now_ns);

        /// Starts a frame. Returns nothing (not an error) when VR is not running right now, so the render loop can just skip.
        [[nodiscard]] Expected<std::optional<VrFrame>> begin_frame();

        /// What the depth submitted with the frame was rendered with.
        struct EndInfo {
            f32 near_z = 0.05f;
            f32 far_z = 1000.0f;
            /// Depth was rendered reverse-Z (near maps to 1): the runtime is told the planes swapped.
            bool reverse_z = false;
        };

        /// Ends the frame begun by `begin_frame`: releases the images and submits a projection layer built from this frame's views (plus `extra_layers`, which go on
        /// top of it in order).
        [[nodiscard]] Expected<void> end_frame(const EndInfo &info, std::span<const Layer> extra_layers = {});
        /// `end_frame` with default `EndInfo` (forward-Z depth, no extra flags).
        [[nodiscard]] Expected<void> end_frame(std::span<const Layer> extra_layers = {}) { return end_frame(EndInfo{}, extra_layers); }

        /// What foveation is actually in effect after `VrSettings::foveation` met what the runtime offers.
        [[nodiscard]] VrFoveationMode effective_foveation() const noexcept { return effective_foveation_; }

        // ---- the objects of the running session, for the application's own use (null when not running) ----
        [[nodiscard]] const Instance *instance() const noexcept { return instance_.valid() ? &instance_ : nullptr; }
        [[nodiscard]] Session *session() noexcept { return session_.valid() ? &session_ : nullptr; }
        [[nodiscard]] Input *input() noexcept { return input_.valid() ? &input_ : nullptr; }
        [[nodiscard]] const Space *reference_space() const noexcept { return space_.valid() ? &space_ : nullptr; }
        [[nodiscard]] VisibilityMasks *visibility_masks() noexcept { return masks_ ? &*masks_ : nullptr; }
        [[nodiscard]] const SystemInfo &system() const noexcept { return system_; }
        [[nodiscard]] const ViewConfiguration &view_configuration() const noexcept { return views_; }
        /// How many sessions have been created (rebuilds included), and instances: for diagnostics and tests.
        [[nodiscard]] u32 sessions_created() const noexcept { return sessions_created_; }
        [[nodiscard]] u32 instances_created() const noexcept { return instances_created_; }

      private:
        struct Swapchains {
            Swapchain color;
            Swapchain depth;
            i64 color_format = 0;
            i64 depth_format = 0;
            u32 width = 0;
            u32 height = 0;
            bool foveated = false;
            /// Whether a depth swapchain exists (granted), and whether one was asked for (so a runtime that offers no depth format is not asked again every frame).
            bool has_depth = false;
            bool depth_requested = false;
            bool image_held = false;
            u32 held_index = 0;
        };

        explicit VrRuntime(VrRuntimeDesc desc);

        /// Changing any of these needs a different instance; everything else is applied to the running session.
        std::vector<XrEnvironmentBlendMode> blend_modes_;
        ReferenceSpace space_type_ = ReferenceSpace::Local;
        XrViewConfigurationType view_type_ = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;

        enum class Level { Session, Instance };

        void stop(const char *why);
        bool start(i64 now_ns);
        bool build_instance();
        bool build_session();
        void teardown_session();
        void teardown_instance();
        void rebuild(Level level, i64 now_ns, VrUpdate *update);
        void apply_in_place(const VrSettings &next, ApplyReport &report);
        bool ensure_swapchains();
        void wait_for(std::string status, i64 now_ns);
        void register_gaze();
        void unregister_gaze();
        void update_trackers();
        void update_foveation();
        [[nodiscard]] bool instance_policy_differs(const VrSettings &a, const VrSettings &b) const;
        [[nodiscard]] Expected<void> validate(const VrSettings &settings) const;

        VrRuntimeDesc desc_;
        VrSettings settings_;
        VrState state_ = VrState::Off;
        std::string status_;
        i64 next_retry_ns_ = 0;
        i64 now_ns_ = 0;

        std::optional<OpenXrLoader> loader_;
        PFN_xrGetInstanceProcAddr get_proc_addr_ = nullptr;
        Instance instance_;
        SystemInfo system_;
        ViewConfiguration views_;
        Session session_;
        Space space_;
        Input input_;
        EyeGazeActions gaze_actions_;
        std::optional<TimeConverter> time_;
        std::shared_ptr<OpenXrGazeProvider> gaze_provider_;
        Gaze::ProviderId gaze_id_;
        std::optional<VisibilityMasks> masks_;
        std::optional<Performance> performance_;
        std::optional<RuntimeFoveation> runtime_foveation_;
        FoveationProfileId foveation_profile_;
        std::array<std::optional<HandTracker>, 2> hands_;
        std::optional<Swapchains> swapchains_;
        VrFoveationMode effective_foveation_ = VrFoveationMode::Off;
        XrEnvironmentBlendMode blend_mode_ = XR_ENVIRONMENT_BLEND_MODE_OPAQUE;
        bool host_attached_ = false;
        u64 host_generation_ = 0;
        bool frame_begun_ = false;
        bool frame_should_render_ = false;
        bool pending_rebuild_ = false;
        Level pending_level_ = Level::Session;
        /// What `end_frame` needs of the frame `begin_frame` returned (not the whole `VrFrame`, which is a few kilobytes of hand joints).
        struct CurrentFrame {
            i64 display_time = 0;
            bool should_render = false;
            u64 depth_image = 0;
            LocatedViews views;
        } current_;
        /// The projection layer, refilled every frame so submitting a frame allocates nothing.
        ProjectionLayer projection_;
        u32 sessions_created_ = 0;
        u32 instances_created_ = 0;
    };

} // namespace SFT::XR
