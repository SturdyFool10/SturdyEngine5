#pragma once

#include <Gaze/Filter.hpp>
#include <Gaze/Provider.hpp>
#include <Gaze/Types.hpp>

#include <Async/Mutex.hpp>

#include <memory>
#include <string>
#include <vector>

namespace SFT::Gaze {

    /// Identifies a registered provider.
    struct ProviderId {
        u32 value = 0;
        [[nodiscard]] bool valid() const noexcept { return value != 0; }
        friend bool operator==(ProviderId, ProviderId) = default;
    };

    struct ServiceConfig {
        /// A provider whose newest sample is older than this is passed over for a lower-priority one.
        i64 stale_after_ns = 150'000'000;
        OneEuroParams filter;
        ClassifierParams classifier;
        /// Filter and classify; false passes samples through untouched (a host that does its own smoothing).
        bool smooth = true;
    };

    /// The gaze right now, as the service last resolved it.
    struct GazeState {
        /// Whether any provider delivered a usable gaze recently.
        bool available = false;
        /// The filtered sample of the active provider. Its rays and `screen_point` are smoothed; flags are the source's own.
        GazeSample sample;
        ProviderId active;
        std::string active_name;
        EyeState eye_state = EyeState::Lost;
        /// Angular speed of the gaze, degrees per second.
        f32 angular_velocity_dps = 0.0f;
        f32 fixation_duration_s = 0.0f;
        /// The time of the newest sample, engine clock.
        i64 sample_time_ns = 0;
        /// How old the sample was at the last update.
        i64 age_ns = 0;
        /// Counts samples taken in; lets a reader tell a new sample from a re-read.
        u64 sequence = 0;
        /// Rate of change of the combined direction (radians per second, along the sphere), for `predicted_direction`.
        glm::vec3 direction_rate{0.0f};

        /// The combined gaze direction extrapolated forward by `seconds` (latency compensation, up to 100 ms), unit length.
        ///
        /// @param seconds How far ahead; clamped to [0, 0.1].
        ///
        /// @return The predicted direction in the sample's space.
        [[nodiscard]] glm::vec3 predicted_direction(f32 seconds) const noexcept;
    };

    /// Combines every gaze source into one: polls the providers, drops stale ones, takes the best live source by priority, smooths it, and says what the eyes
    /// are doing. Thread-safe: `update` from the thread that owns the frame, `snapshot` from any thread.
    class Service {
      public:
        /// Creates an empty service: no providers, so `snapshot().available` is false until `add_provider` and `update`.
        explicit Service(ServiceConfig config = {});

        /// The engine's monotonic clock in nanoseconds (what samples and `update` use).
        ///
        /// @note This function does not throw exceptions.
        [[nodiscard]] static i64 now_ns() noexcept;

        /// Registers a provider and starts it.
        ///
        /// @param provider The source.
        /// @param priority Higher wins when several are live (a headset tracker above a display tracker above a simulation).
        ///
        /// @return Its id, for `remove_provider`.
        ProviderId add_provider(std::shared_ptr<Provider> provider, int priority);

        /// Stops and forgets a provider.
        ///
        /// @param id An id from `add_provider`.
        void remove_provider(ProviderId id);

        /// Polls every provider, picks the active one, filters and classifies. Call once per frame (or faster).
        ///
        /// @param now_ns The current engine time.
        void update(i64 now_ns);

        /// A copy of the current state.
        [[nodiscard]] GazeState snapshot() const;

        /// The configuration the service was constructed with (stale timeout, filter and classifier tuning, smoothing on/off).
        [[nodiscard]] const ServiceConfig &config() const noexcept { return config_; }

        /// The providers and where each stands, for a settings screen.
        struct ProviderInfo {
            ProviderId id;
            std::string name;
            SourceKind kind = SourceKind::None;
            Capabilities capabilities;
            ProviderStatus status = ProviderStatus::Stopped;
            int priority = 0;
            bool active = false;
            /// Age of its newest sample at the last update; negative if it never delivered.
            i64 age_ns = -1;
        };
        /// One row per registered provider (id, name, kind, capabilities, status, priority, whether it is the active one and
        /// how old its newest sample is). Membership is current immediately after `add_provider` / `remove_provider`; the
        /// `active` and `age_ns` columns refresh on `update`. Allocates a fresh vector: use for UI/diagnostics, not per frame.
        [[nodiscard]] std::vector<ProviderInfo> providers() const;

      private:
        struct Entry {
            ProviderId id;
            std::shared_ptr<Provider> provider;
            int priority = 0;
            GazeSample latest;
            bool has_latest = false;
        };

        ServiceConfig config_;
        mutable Async::Mutex<std::vector<Entry>> entries_;
        u32 next_id_ = 1;

        // Frame-thread state (only `update` touches it), published through `state_`.
        ProviderId active_;
        OneEuroFilter3 direction_filter_;
        OneEuroFilter3 screen_filter_;
        MotionClassifier classifier_;
        glm::vec3 previous_filtered_direction_{0.0f, 0.0f, -1.0f};
        i64 previous_filtered_time_ns_ = 0;
        u64 sequence_ = 0;
        mutable Async::Mutex<GazeState> state_;
        mutable Async::Mutex<std::vector<ProviderInfo>> infos_;
    };

    /// A sample's combined ray in world space.
    ///
    /// @param sample A sample in `Head`, `Tracking` or `World` space.
    /// @param space_to_world Takes the sample's space to the world (the rig pose for `Tracking`, the head pose for `Head`); ignored for `World`.
    ///
    /// @return The ray, or an invalid-direction default (-Z) with `ok == false` for a `Screen`-space or invalid sample.
    struct WorldRay {
        GazeRay ray;
        bool ok = false;
    };
    /// Converts a gaze sample (in its own reference space) to a world-space ray with `space_to_world`.
    /// `ok` is false when the sample is invalid, has no valid combined ray, or is in `Space::Screen` (a screen point: turn
    /// it into a direction with `direction_from_pixel` first). World-space samples ignore `space_to_world`.
    [[nodiscard]] WorldRay to_world(const GazeSample &sample, const glm::mat4 &space_to_world) noexcept;

} // namespace SFT::Gaze
