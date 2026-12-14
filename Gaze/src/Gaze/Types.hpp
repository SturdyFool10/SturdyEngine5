#pragma once

// What a gaze tracker reports, in one vocabulary for every source: a headset's eye tracker (OpenXR eye gaze interaction, Meta's per-eye tracking, ...), an
// eye tracker mounted on a flat display, or a simulated one. Consumers (foveated rendering, gaze-driven gameplay, UI focus) read `GazeSample`s from a
// `GazeService` and never need to know which hardware produced them.

#include <Foundation/Types.hpp>

#include <glm/glm.hpp>

namespace SFT::Gaze {

    /// What produced a sample.
    enum class SourceKind : u32 {
        /// No source (an empty sample).
        None,
        /// Generated or scripted, for tests and demos.
        Simulated,
        /// An eye tracker looking at a flat display (a USB bar, a laptop's built-in tracker).
        Display,
        /// A headset's tracker through OpenXR (`XR_EXT_eye_gaze_interaction`).
        HeadsetOpenXr,
        /// A headset's tracker through a vendor extension or SDK (Meta per-eye tracking, Android XR, Varjo, ...).
        HeadsetVendor,
        /// No eye tracker: the head's forward direction stands in for gaze.
        HeadForward,
        /// Samples handed in by a host (a foreign-language binding, a network bridge).
        External,
    };

    /// The coordinate frame a sample's rays are in.
    enum class Space : u32 {
        /// Rays are meaningless; only `screen_point` is set (a display tracker).
        Screen,
        /// Relative to the head (the view space of a "view" reference space): +X right, +Y up, -Z forward.
        Head,
        /// The headset's tracking space (an OpenXR reference space, usually local or stage); use `to_world` with the rig pose.
        Tracking,
        /// Already in world space.
        World,
    };

    /// One eye, or the combined gaze when only one ray is available.
    struct EyeGaze {
        /// A usable measurement: the eye was found and the ray is meaningful.
        bool valid = false;
        /// Where the ray starts, in the sample's `Space`, metres. Zero for sources that report none.
        glm::vec3 origin{0.0f};
        /// A unit vector; -Z (straight ahead) when invalid.
        glm::vec3 direction{0.0f, 0.0f, -1.0f};
        /// How open the eye is, 0 (closed) to 1 (wide open); 1 when the source does not report it.
        f32 openness = 1.0f;
        /// Pupil diameter in millimetres; 0 when the source does not report it.
        f32 pupil_diameter_mm = 0.0f;
    };

    /// One gaze measurement.
    struct GazeSample {
        SourceKind source = SourceKind::None;
        Space space = Space::Head;
        /// When the eyes looked there, in nanoseconds on the engine's monotonic clock (`GazeService::now_ns`); 0 lets the service stamp the arrival time.
        i64 timestamp_ns = 0;
        /// The measurement is usable at all (tracking, calibrated, user present).
        bool valid = false;
        /// 0 (unreliable) to 1 (excellent); 1 when the source does not report it.
        f32 confidence = 1.0f;
        /// Per-eye rays; only meaningful where `capabilities().per_eye`.
        EyeGaze left;
        EyeGaze right;
        /// The combined (cyclopean) gaze: always filled when `valid`, from the two eyes where there are two.
        EyeGaze combined;
        /// Where the user looks on a flat display: normalized, (0,0) the top-left and (1,1) the bottom-right of display `display_id`. Meaningful when
        /// `has_screen_point`.
        glm::vec2 screen_point{0.5f, 0.5f};
        bool has_screen_point = false;
        u32 display_id = 0;
        /// How far away the eyes converge, metres; 0 when unknown.
        f32 convergence_distance_m = 0.0f;
        /// Both eyes closed (a blink), as reported by the source.
        bool blink = false;
    };

    /// What a source can report.
    struct Capabilities {
        bool per_eye = false;
        bool eye_openness = false;
        bool pupil_diameter = false;
        /// Rays with a real origin (rather than directions from the head's centre).
        bool origin_3d = false;
        bool screen_point = false;
        bool convergence_distance = false;
        /// The source knows whether the user is wearing it / sitting in front of it.
        bool user_presence = false;
        /// Nominal sample rate in hertz; 0 when unknown.
        f32 nominal_rate_hz = 0.0f;
    };

    /// Where a provider stands.
    enum class ProviderStatus : u32 {
        /// Not started.
        Stopped,
        /// Starting up (opening a device, waiting for a session).
        Starting,
        /// Delivering samples.
        Running,
        /// The device or extension is not available here; will not recover without a change in setup.
        Unavailable,
        /// Was running and failed; the service may restart it.
        Failed,
    };

    /// What the eyes are doing, from velocity thresholds on the filtered gaze.
    enum class EyeState : u32 {
        /// No usable gaze.
        Lost,
        /// Eyes closed.
        Blink,
        /// Eyes at rest on a point: the time to resolve detail.
        Fixation,
        /// A fast jump between fixations (vision is suppressed during it).
        Saccade,
        /// Following a moving target slowly.
        Pursuit,
    };

    /// A ray in a stated space (for picking and foveation).
    struct GazeRay {
        glm::vec3 origin{0.0f};
        glm::vec3 direction{0.0f, 0.0f, -1.0f};
    };

} // namespace SFT::Gaze
