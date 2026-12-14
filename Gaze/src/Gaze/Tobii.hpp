#pragma once

// A flat-display eye tracker through Tobii's Stream Engine, for apps that have Tobii's runtime installed.
//
// Tobii's SDK is proprietary and licence-gated, so nothing of it is built into, bundled with, or compiled against by the engine. The provider opens Tobii's
// shared library at run time (`tobii_stream_engine.dll`, `libtobii_stream_engine.so`, ...) and calls the small part of its C API listed in `Api`, with the few
// plain-data struct layouts that part uses declared here (checked against two independent re-declarations of the 4.x headers). A machine without the library
// simply has no provider: `make_tobii_provider` returns null and says why.
//
// Using it from an app:
//
//     Gaze::TobiiConfig config;                       // defaults: first device, interactive field of use
//     std::string why;
//     if (!Gaze::enable_tobii_display_tracker(Gaze::global_service(), config, &why).valid()) log_info("no Tobii tracker: {}", why);
//
// From another language: `sturdy_gaze_enable_tobii`. An app that wants a different device, SDK version or transport (Tobii Pro, a vendor bridge) either fills
// an `Api` itself and calls `make_tobii_provider_with_api`, or feeds samples through `sturdy_gaze_submit` / `PushProvider`.
//
// What the tracker reports: gaze as normalized coordinates of the display it is mounted to (0,0 top-left, 1,1 bottom-right, unclamped: looking off the screen
// falls outside 0..1), each eye's position relative to the display in millimetres (converted to metres here; x right, y up, z toward the user), and presence.
// The sample's `convergence_distance_m` is the eyes' distance from the display plane, which is what turns the screen into `ViewOptics` for foveation.

#include <Gaze/Provider.hpp>
#include <Gaze/Service.hpp>

#include <memory>
#include <string>

namespace SFT::Gaze {

    /// Plain-data layouts the provider reads, matching Stream Engine's `tobii_gaze_point_t` and `tobii_gaze_origin_t`. Timestamps are microseconds on Tobii's clock.
    struct TobiiGazePoint {
        i64 timestamp_us = 0;
        /// `tobii_validity_t`: 0 invalid, 1 valid.
        i32 validity = 0;
        f32 position_xy[2] = {0.5f, 0.5f};
    };

    struct TobiiGazeOrigin {
        i64 timestamp_us = 0;
        i32 left_validity = 0;
        f32 left_xyz[3] = {0.0f, 0.0f, 0.0f};
        i32 right_validity = 0;
        f32 right_xyz[3] = {0.0f, 0.0f, 0.0f};
    };

    /// The part of Stream Engine's C API the provider calls: the same names and signatures as `tobii.h` / `tobii_streams.h`, with handles as `void *`. A null
    /// entry marked optional is simply not used. Errors are `tobii_error_t` values (0 is success).
    struct TobiiApi {
        using GazePointCallback = void (*)(const TobiiGazePoint *, void *user);
        using GazeOriginCallback = void (*)(const TobiiGazeOrigin *, void *user);
        using PresenceCallback = void (*)(i32 status, i64 timestamp_us, void *user);
        using UrlReceiver = void (*)(const char *url, void *user);

        int (*api_create)(void **api, const void *custom_alloc, const void *custom_log) = nullptr;
        int (*api_destroy)(void *api) = nullptr;
        int (*enumerate_local_device_urls)(void *api, UrlReceiver receiver, void *user) = nullptr;
        int (*device_create)(void *api, const char *url, int field_of_use, void **device) = nullptr;
        int (*device_destroy)(void *device) = nullptr;
        int (*device_process_callbacks)(void *device) = nullptr;
        int (*gaze_point_subscribe)(void *device, GazePointCallback callback, void *user) = nullptr;
        int (*gaze_point_unsubscribe)(void *device) = nullptr;
        // Optional below.
        int (*device_reconnect)(void *device) = nullptr;
        int (*gaze_origin_subscribe)(void *device, GazeOriginCallback callback, void *user) = nullptr;
        int (*gaze_origin_unsubscribe)(void *device) = nullptr;
        int (*user_presence_subscribe)(void *device, PresenceCallback callback, void *user) = nullptr;
        int (*user_presence_unsubscribe)(void *device) = nullptr;
        int (*system_clock)(void *api, i64 *timestamp_us) = nullptr;
        int (*update_timesync)(void *device) = nullptr;
        const char *(*error_message)(int error) = nullptr;

        /// Whether the entries every use needs are present.
        [[nodiscard]] bool complete() const noexcept {
            return api_create && api_destroy && enumerate_local_device_urls && device_create && device_destroy && device_process_callbacks && gaze_point_subscribe &&
                   gaze_point_unsubscribe;
        }
    };

    struct TobiiConfig {
        /// The library to open; empty tries `STURDY_TOBII_LIBRARY`, then the usual names and install locations.
        std::string library_path;
        /// A device URL from Stream Engine's enumeration (`tobii-ttp://...`); empty takes the first device.
        std::string device_url;
        /// Which display (`GazeSample::display_id`) the tracker is mounted to; the tracker itself cannot say.
        u32 display_id = 0;
        /// `tobii_field_of_use_t`: 1 interactive (games, apps), 2 analytical (research, needs a licence).
        int field_of_use = 1;
        /// How long to wait before looking for the device again after it failed or was absent (hot-plug, driver restart).
        i64 retry_interval_ns = 3'000'000'000;
        /// How often to ask the runtime to refresh its clock synchronisation.
        i64 timesync_interval_ns = 30'000'000'000;
    };

    /// Opens Tobii's library and returns a provider for it.
    ///
    /// @param config Library, device and field of use.
    /// @param error Receives why there is no provider (library missing, entry points missing); may be null.
    ///
    /// @return The provider, or null when the library is not installed or lacks entry points the provider needs. Not started: `Service::add_provider` starts it.
    [[nodiscard]] std::shared_ptr<Provider> make_tobii_provider(const TobiiConfig &config = {}, std::string *error = nullptr);

    /// A provider over an `Api` the caller supplies (another SDK version, a bridge, a test double).
    ///
    /// @param api The entry points; must be `complete()`.
    /// @param keep_alive Anything that must outlive the provider (the loaded library); may be empty.
    /// @param config Device and field of use (the library path is ignored).
    ///
    /// @return The provider, or null when `api` is incomplete.
    [[nodiscard]] std::shared_ptr<Provider> make_tobii_provider_with_api(const TobiiApi &api, std::shared_ptr<void> keep_alive, const TobiiConfig &config = {});

    /// Opens Tobii's library and registers the tracker with `service` at display-tracker priority.
    ///
    /// @param service Usually `global_service()`.
    /// @param config See `TobiiConfig`.
    /// @param error Receives why nothing was registered; may be null.
    ///
    /// @return The provider's id, or an invalid id when the library is not available.
    ProviderId enable_tobii_display_tracker(Service &service, const TobiiConfig &config = {}, std::string *error = nullptr);

} // namespace SFT::Gaze
