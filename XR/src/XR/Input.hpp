#pragma once

// OpenXR actions: controllers, buttons, sticks, haptics, and eye gaze, behind one small model.
//
// OpenXR's rules shape it. Actions live in action sets, bindings to physical inputs are *suggested* per interaction profile, and the sets are attached to
// the session exactly once, after which no action or binding can be added. So everything is declared first on an `InputBuilder` (the engine's own gaze
// action, the game's actions, a rebinding screen's profiles), and `attach` turns the whole declaration into an `Input` in one step.

#include <XR/Session.hpp>

#include <string>
#include <string_view>
#include <vector>

namespace SFT::XR {

    enum class ActionType : u32 {
        /// A button or a touch: pressed or not.
        Boolean,
        /// A trigger or grip: 0 to 1.
        Float,
        /// A thumbstick or trackpad: -1 to 1 on each axis.
        Vector2,
        /// A tracked pose (a controller grip or aim, the eyes' gaze).
        Pose,
        /// Vibration output.
        Haptic,
    };

    struct ActionSetId {
        u32 index = ~0u;
        [[nodiscard]] bool valid() const noexcept { return index != ~0u; }
    };

    struct ActionId {
        u32 index = ~0u;
        [[nodiscard]] bool valid() const noexcept { return index != ~0u; }
    };

    /// One action to declare.
    struct ActionDesc {
        /// Unique within the session: lowercase letters, digits, '-', '_' and '.' only (an OpenXR rule).
        std::string name;
        /// Shown to the user in the runtime's binding UI.
        std::string localized_name;
        ActionType type = ActionType::Boolean;
        /// Subaction paths this action distinguishes, typically `/user/hand/left` and `/user/hand/right`; empty for an action with none.
        std::vector<std::string> subaction_paths;
    };

    /// One binding: an action to a physical input path (`/user/hand/right/input/trigger/value`).
    struct Binding {
        ActionId action;
        std::string path;
    };

    /// `XR_EXT_dpad_binding`: makes a thumbstick or trackpad act as four buttons (up, down, left, right) with a force threshold and a dead centre. The runtime then
    /// provides `<binding_path>/dpad_up`, `/dpad_down`, `/dpad_left` and `/dpad_right` as boolean inputs to bind actions to in the same profile.
    struct DpadBinding {
        /// The stick or trackpad: `/user/hand/left/input/thumbstick`.
        std::string binding_path;
        /// The action set whose bindings may use the dpad paths (`XrInteractionProfileDpadBindingEXT::actionSet`).
        ActionSetId action_set;
        /// Force (0 to 1) at which a direction presses and below which it releases (hysteresis).
        f32 force_threshold = 0.5f;
        f32 force_threshold_released = 0.4f;
        /// The dead zone at the centre, as a fraction of travel.
        f32 center_region = 0.1f;
        /// The angular width of each direction, radians (pi/2 for four equal wedges).
        f32 wedge_angle = 1.5707964f;
        /// Once pressed, a direction stays until the stick returns to rest.
        bool sticky = false;
    };

    /// The bindings suggested for one kind of controller.
    struct InteractionProfile {
        /// `/interaction_profiles/khr/simple_controller`, `/interaction_profiles/ext/eye_gaze_interaction`, ...
        std::string path;
        std::vector<Binding> bindings;
        /// The profile is only suggested when this instance extension is enabled (vendor controller profiles need theirs); empty for core profiles.
        std::string required_extension;
        /// Dpad modifications to attach (`XR_KHR_binding_modification` + `XR_EXT_dpad_binding`); reported as skipped, with the bindings still suggested, when either
        /// extension is missing.
        std::vector<DpadBinding> dpad_bindings;
    };

    /// One point of a parametric curve: `time_ns` from the start of the effect, `value` 0 to 1 (amplitude) or 0 to 1 across the device's frequency range.
    struct ParametricPoint {
        i64 time_ns = 0;
        f32 value = 0.0f;
    };

    /// A short click on top of the curves.
    struct ParametricTransient {
        i64 time_ns = 0;
        f32 amplitude = 1.0f;
        f32 frequency = 0.5f;
    };

    /// Where in a streamed effect this frame sits (a long effect is submitted in frames).
    enum class HapticStreamFrame : u32 { None, First, Intermediate, Last };

    /// `XR_EXT_haptic_parametric`: a vibration described by amplitude and frequency curves and transients instead of a constant buzz, so a bow string, an engine or
    /// a heartbeat can be authored once and played on any actuator.
    struct ParametricHaptic {
        std::vector<ParametricPoint> amplitude;
        std::vector<ParametricPoint> frequency;
        std::vector<ParametricTransient> transients;
        /// The frequency range the 0..1 frequency values map onto, hertz; 0 uses the device's range.
        f32 min_frequency_hz = 0.0f;
        f32 max_frequency_hz = 0.0f;
        HapticStreamFrame stream_frame = HapticStreamFrame::None;
    };

    /// What an actuator can do with parametric effects.
    struct ParametricHapticProperties {
        /// How often to submit frames of a streamed effect, and the minimum length of the first.
        i64 ideal_frame_submission_rate_ns = 0;
        i64 minimum_first_frame_duration_ns = 0;
        f32 min_frequency_hz = 0.0f;
        f32 max_frequency_hz = 0.0f;
    };

    /// Result of reading a boolean action.
    struct BooleanState {
        /// The action is bound and its source is usable right now.
        bool active = false;
        bool value = false;
        /// The value changed since the previous `sync`.
        bool changed = false;
    };

    struct FloatState {
        f32 value = 0.0f;
        bool active = false;
        bool changed = false;
    };

    struct Vector2State {
        bool active = false;
        glm::vec2 value{0.0f};
        bool changed = false;
    };

    /// What a successful `InputBuilder::attach` did with each suggestion, for diagnostics (a runtime may legitimately refuse a profile it does not know).
    struct AttachReport {
        std::vector<std::string> accepted_profiles;
        /// `path: reason`, for profiles skipped (extension not enabled) or refused by the runtime.
        std::vector<std::string> skipped_profiles;
    };

    class Input;

    /// Collects action sets, actions and suggested bindings; `attach` makes them real.
    class InputBuilder {
      public:
        /// Declares an action set.
        ///
        /// @param name Unique, lowercase with '-', '_', '.', digits.
        /// @param localized_name Shown to the user.
        /// @param priority Higher-priority sets win when two sets bind the same input and both are active.
        ///
        /// @return The set's id.
        ActionSetId add_action_set(std::string name, std::string localized_name, u32 priority = 0);

        /// Declares an action in `set`.
        ///
        /// @param set A set from `add_action_set`.
        /// @param desc The action.
        ///
        /// @return The action's id; invalid when `set` is not a set of this builder.
        ActionId add_action(ActionSetId set, ActionDesc desc);

        /// Declares the bindings for one interaction profile. Declaring the same profile twice merges the bindings.
        ///
        /// @param profile The profile.
        void add_profile(InteractionProfile profile);

        /// Creates every declared set and action, suggests the bindings (skipping profiles whose extension is not enabled, and tolerating a runtime that
        /// refuses one profile), and attaches the sets to the session. Nothing can be added afterwards.
        ///
        /// @param instance The instance the session came from.
        /// @param session The running or created session.
        /// @param report Receives which profiles were suggested and which skipped (may be null).
        ///
        /// @return The input, or the runtime's error from creating or attaching.
        [[nodiscard]] Expected<Input> attach(const Instance &instance, const Session &session, AttachReport *report = nullptr) const;

        [[nodiscard]] usize action_set_count() const noexcept { return sets_.size(); }
        [[nodiscard]] usize action_count() const noexcept { return actions_.size(); }

      private:
        struct SetDecl {
            std::string name;
            std::string localized_name;
            u32 priority = 0;
        };
        struct ActionDecl {
            u32 set = 0;
            ActionDesc desc;
        };

        std::vector<SetDecl> sets_;
        std::vector<ActionDecl> actions_;
        std::vector<InteractionProfile> profiles_;
    };

    /// The attached actions of one session. Move-only; destroy before the session.
    class Input {
      public:
        Input() noexcept = default;
        ~Input();
        Input(const Input &) = delete;
        Input &operator=(const Input &) = delete;
        Input(Input &&other) noexcept;
        Input &operator=(Input &&other) noexcept;

        [[nodiscard]] bool valid() const noexcept { return session_ != XR_NULL_HANDLE; }

        /// Updates every action from the devices. Call once per frame, after `wait_frame`, before reading states. The session must be focused for
        /// actions to be active (an unfocused session reads inactive, not an error).
        ///
        /// @param sets The sets to make active; empty activates all of them.
        ///
        /// @return Success or the runtime's error.
        [[nodiscard]] Expected<void> sync(std::span<const ActionSetId> sets = {});

        /// Reads a boolean action.
        ///
        /// @param action An action of type `Boolean`.
        /// @param subaction One of the action's subaction paths, or empty for all.
        [[nodiscard]] Expected<BooleanState> get_boolean(ActionId action, std::string_view subaction = {}) const;
        /// Reads a float action (trigger, grip squeeze). Same parameters as `get_boolean`; `FloatState` also says whether the value changed since the last `sync`.
        [[nodiscard]] Expected<FloatState> get_float(ActionId action, std::string_view subaction = {}) const;
        /// Reads a 2D action (thumbstick, trackpad). Same parameters as `get_boolean`.
        [[nodiscard]] Expected<Vector2State> get_vector2(ActionId action, std::string_view subaction = {}) const;

        /// Whether a pose action has a tracked source right now.
        ///
        /// @param action An action of type `Pose`.
        /// @param subaction One of its subaction paths, or empty.
        [[nodiscard]] Expected<bool> pose_active(ActionId action, std::string_view subaction = {}) const;

        /// Creates the space that follows a pose action's source. Locate it with `Space::locate`.
        ///
        /// @param action An action of type `Pose`.
        /// @param subaction One of its subaction paths, or empty.
        /// @param offset Where the space sits relative to the source.
        ///
        /// @return The space, or the runtime's error.
        [[nodiscard]] Expected<Space> create_action_space(ActionId action, std::string_view subaction = {}, const Pose &offset = {}) const;

        /// Starts vibration.
        ///
        /// @param action An action of type `Haptic`.
        /// @param subaction The hand, or empty for all.
        /// @param duration_ns How long; `XR_MIN_HAPTIC_DURATION` (-1) lets the runtime choose its shortest pulse.
        /// @param frequency_hz 0 lets the runtime choose.
        /// @param amplitude 0 to 1.
        [[nodiscard]] Expected<void> vibrate(ActionId action, std::string_view subaction, i64 duration_ns, f32 frequency_hz, f32 amplitude) const;

        /// Stops vibration.
        [[nodiscard]] Expected<void> stop_vibration(ActionId action, std::string_view subaction = {}) const;

        /// Plays a parametric effect (`XR_EXT_haptic_parametric`).
        ///
        /// @param action An action of type `Haptic`.
        /// @param subaction The hand, or empty for all.
        /// @param effect The curves and transients.
        ///
        /// @return Success, `Unsupported` where the extension is not enabled or the headset says it has no parametric haptics, or the runtime's error.
        [[nodiscard]] Expected<void> vibrate_parametric(ActionId action, std::string_view subaction, const ParametricHaptic &effect) const;

        /// What the actuator behind a haptic action can do with parametric effects.
        [[nodiscard]] Expected<ParametricHapticProperties> parametric_properties(ActionId action, std::string_view subaction = {}) const;

        /// The interaction profile the runtime currently has for a top-level user path (`/user/hand/left`), for showing the right controller model.
        ///
        /// @param user_path The user path.
        ///
        /// @return The profile path, empty when nothing is bound (no controller), or the runtime's error.
        [[nodiscard]] Expected<std::string> current_profile(std::string_view user_path) const;

      private:
        friend class InputBuilder;
        void destroy() noexcept;
        [[nodiscard]] XrPath path_of(std::string_view path) const;

        const OpenXrApi *api_ = nullptr;
        XrInstance instance_ = XR_NULL_HANDLE;
        XrSession session_ = XR_NULL_HANDLE;
        // Per-frame reads reuse these: a path is looked up in the runtime once per distinct string, and `sync` fills one persistent buffer. An `Input` is used from
        // one thread (the one that drives frames), so neither needs a lock.
        mutable std::vector<std::pair<std::string, XrPath>> path_cache_;
        std::vector<XrActiveActionSet> sync_scratch_;
        bool parametric_haptics_ = false;
        PFN_xrHapticParametricGetPropertiesEXT parametric_properties_ = nullptr;
        std::vector<XrActionSet> sets_;
        std::vector<XrAction> actions_;
        std::vector<u32> action_set_of_;
    };

} // namespace SFT::XR
