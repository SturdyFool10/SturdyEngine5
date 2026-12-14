// The Tobii display-tracker provider against a fake Stream Engine: the call sequence (create the api, find a device, subscribe, process callbacks from the
// polling thread), hot-plug and reconnect, timestamp conversion from the tracker's clock, eye positions turned into a viewing distance, presence, and clean
// teardown. The real library is never touched; a missing one is reported, not fatal.

#include <Gaze/Gaze.hpp>

#include <cmath>
#include <iostream>
#include <string>
#include <vector>

using namespace SFT::Gaze;
using SFT::f32;
using SFT::i32;
using SFT::i64;

namespace {

    int failures = 0;

    void check(bool ok, const char *what) {
        if (!ok) {
            std::cerr << "FAILED: " << what << '\n';
            ++failures;
        }
    }

    constexpr i64 ms = 1'000'000;

    /// What the fake Stream Engine has been asked and what it will answer.
    struct Fake {
        std::vector<std::string> urls;
        int api_create_error = 0;
        int device_create_error = 0;
        int process_error = 0;
        int reconnect_result = 0;
        i64 clock_us = 1'000'000;
        // Pending readings, delivered from inside process_callbacks like the real thing.
        std::vector<SFT::Gaze::TobiiGazePoint> points;
        std::vector<SFT::Gaze::TobiiGazeOrigin> origins;
        std::vector<i32> presences;
        // Registered callbacks.
        TobiiApi::GazePointCallback point_cb = nullptr;
        void *point_user = nullptr;
        TobiiApi::GazeOriginCallback origin_cb = nullptr;
        void *origin_user = nullptr;
        TobiiApi::PresenceCallback presence_cb = nullptr;
        void *presence_user = nullptr;
        // Counters and what was seen.
        int api_creates = 0, api_destroys = 0, device_creates = 0, device_destroys = 0, process_calls = 0, reconnects = 0, timesyncs = 0;
        int point_unsubscribes = 0, origin_unsubscribes = 0, presence_unsubscribes = 0;
        std::string created_url;
        int created_field_of_use = 0;
        int dummy_api = 0;
        int dummy_device = 0;
    } fake;

    int f_api_create(void **api, const void *, const void *) {
        ++fake.api_creates;
        if (fake.api_create_error != 0) return fake.api_create_error;
        *api = &fake.dummy_api;
        return 0;
    }
    int f_api_destroy(void *) {
        ++fake.api_destroys;
        return 0;
    }
    int f_enumerate(void *, TobiiApi::UrlReceiver receiver, void *user) {
        for (const std::string &url : fake.urls) receiver(url.c_str(), user);
        return 0;
    }
    int f_device_create(void *, const char *url, int field_of_use, void **device) {
        ++fake.device_creates;
        if (fake.device_create_error != 0) return fake.device_create_error;
        fake.created_url = url;
        fake.created_field_of_use = field_of_use;
        *device = &fake.dummy_device;
        return 0;
    }
    int f_device_destroy(void *) {
        ++fake.device_destroys;
        return 0;
    }
    int f_process(void *) {
        ++fake.process_calls;
        if (fake.process_error != 0) return fake.process_error;
        // Callbacks run here, on the caller's thread, in the order the readings arrived (origins first so a point sees the latest eye positions).
        for (const auto &origin : fake.origins) {
            if (fake.origin_cb != nullptr) fake.origin_cb(&origin, fake.origin_user);
        }
        for (const i32 presence : fake.presences) {
            if (fake.presence_cb != nullptr) fake.presence_cb(presence, 0, fake.presence_user);
        }
        for (const auto &point : fake.points) {
            if (fake.point_cb != nullptr) fake.point_cb(&point, fake.point_user);
        }
        fake.origins.clear();
        fake.presences.clear();
        fake.points.clear();
        return 0;
    }
    int f_reconnect(void *) {
        ++fake.reconnects;
        if (fake.reconnect_result == 0) fake.process_error = 0;
        return fake.reconnect_result;
    }
    int f_point_subscribe(void *, TobiiApi::GazePointCallback callback, void *user) {
        fake.point_cb = callback;
        fake.point_user = user;
        return 0;
    }
    int f_point_unsubscribe(void *) {
        ++fake.point_unsubscribes;
        fake.point_cb = nullptr;
        return 0;
    }
    int f_origin_subscribe(void *, TobiiApi::GazeOriginCallback callback, void *user) {
        fake.origin_cb = callback;
        fake.origin_user = user;
        return 0;
    }
    int f_origin_unsubscribe(void *) {
        ++fake.origin_unsubscribes;
        fake.origin_cb = nullptr;
        return 0;
    }
    int f_presence_subscribe(void *, TobiiApi::PresenceCallback callback, void *user) {
        fake.presence_cb = callback;
        fake.presence_user = user;
        return 0;
    }
    int f_presence_unsubscribe(void *) {
        ++fake.presence_unsubscribes;
        fake.presence_cb = nullptr;
        return 0;
    }
    int f_clock(void *, i64 *us) {
        *us = fake.clock_us;
        return 0;
    }
    int f_timesync(void *) {
        ++fake.timesyncs;
        return 0;
    }
    const char *f_error_message(int) { return "fake error"; }

    TobiiApi fake_api() {
        TobiiApi api;
        api.api_create = &f_api_create;
        api.api_destroy = &f_api_destroy;
        api.enumerate_local_device_urls = &f_enumerate;
        api.device_create = &f_device_create;
        api.device_destroy = &f_device_destroy;
        api.device_process_callbacks = &f_process;
        api.gaze_point_subscribe = &f_point_subscribe;
        api.gaze_point_unsubscribe = &f_point_unsubscribe;
        api.device_reconnect = &f_reconnect;
        api.gaze_origin_subscribe = &f_origin_subscribe;
        api.gaze_origin_unsubscribe = &f_origin_unsubscribe;
        api.user_presence_subscribe = &f_presence_subscribe;
        api.user_presence_unsubscribe = &f_presence_unsubscribe;
        api.system_clock = &f_clock;
        api.update_timesync = &f_timesync;
        api.error_message = &f_error_message;
        return api;
    }

    TobiiGazePoint point(i64 timestamp_us, f32 x, f32 y, bool valid = true) {
        TobiiGazePoint p;
        p.timestamp_us = timestamp_us;
        p.validity = valid ? 1 : 0;
        p.position_xy[0] = x;
        p.position_xy[1] = y;
        return p;
    }

    TobiiGazeOrigin origin_mm(f32 left_x, f32 right_x, f32 distance_mm, bool left_valid = true, bool right_valid = true) {
        TobiiGazeOrigin o;
        o.left_validity = left_valid ? 1 : 0;
        o.right_validity = right_valid ? 1 : 0;
        o.left_xyz[0] = left_x;
        o.left_xyz[1] = 20.0f;
        o.left_xyz[2] = distance_mm;
        o.right_xyz[0] = right_x;
        o.right_xyz[1] = 20.0f;
        o.right_xyz[2] = distance_mm;
        return o;
    }

} // namespace

int main() {
    // ---- an incomplete api is refused ----
    {
        TobiiApi partial = fake_api();
        partial.gaze_point_subscribe = nullptr;
        check(make_tobii_provider_with_api(partial, nullptr) == nullptr, "an api without the gaze stream is refused");
        check(make_tobii_provider_with_api(fake_api(), nullptr) != nullptr, "a complete api is accepted");
    }

    // ---- the real library, absent here: reported, not fatal ----
    {
        TobiiConfig config;
        config.library_path = "/nonexistent/libtobii_stream_engine.so";
        std::string why;
        check(make_tobii_provider(config, &why) == nullptr && why.find("/nonexistent/libtobii_stream_engine.so") != std::string::npos && why.find("STURDY_TOBII_LIBRARY") != std::string::npos,
              "a missing library is reported with the path tried and how to point at another");
        Service service;
        std::string enable_why;
        check(!enable_tobii_display_tracker(service, config, &enable_why).valid() && !enable_why.empty(), "enabling without the library registers nothing and says why");
    }

    // ---- opening, subscribing, delivering ----
    {
        fake = Fake{};
        fake.urls = {"tobii-ttp://device-a", "tobii-ttp://device-b"};
        TobiiConfig config;
        config.display_id = 2;
        auto provider = make_tobii_provider_with_api(fake_api(), nullptr, config);
        check(provider && provider->kind() == SourceKind::Display && provider->status() == ProviderStatus::Stopped, "a new provider is a stopped display source");
        check(provider->capabilities().screen_point && provider->capabilities().origin_3d && provider->capabilities().user_presence && !provider->capabilities().per_eye,
              "it reports screen points, eye positions and presence, not rays");

        provider->start();
        check(provider->status() == ProviderStatus::Running, "starting opens the first device");
        check(fake.api_creates == 1 && fake.device_creates == 1 && fake.created_url == "tobii-ttp://device-a" && fake.created_field_of_use == 1, "first device, interactive field of use");
        check(fake.point_cb && fake.origin_cb && fake.presence_cb, "gaze, eye position and presence streams are subscribed");

        // The tracker's clock reads 1 000 000 us; the reading was taken 20 ms earlier.
        fake.clock_us = 1'000'000;
        fake.origins.push_back(origin_mm(-32.0f, 32.0f, 650.0f));
        fake.points.push_back(point(980'000, 0.25f, 0.75f));
        std::vector<GazeSample> samples;
        const i64 now = 5'000 * ms;
        provider->poll(now, samples);
        check(fake.process_calls == 1, "polling processes the device's callbacks once");
        check(samples.size() == 1, "one reading becomes one sample");
        if (!samples.empty()) {
            const GazeSample &s = samples[0];
            check(s.valid && s.space == Space::Screen && s.source == SourceKind::Display && s.has_screen_point && s.display_id == 2, "a valid screen-space display sample on display 2");
            check(std::fabs(s.screen_point.x - 0.25f) < 1e-6f && std::fabs(s.screen_point.y - 0.75f) < 1e-6f, "the normalized point comes through");
            check(s.timestamp_ns == now - 20 * ms, "the timestamp is moved from the tracker's clock to the engine's (20 ms old)");
            check(s.left.valid && s.right.valid && std::fabs(s.left.origin.x + 0.032f) < 1e-6f && std::fabs(s.right.origin.x - 0.032f) < 1e-6f, "eye positions arrive in metres");
            check(std::fabs(s.convergence_distance_m - 0.65f) < 1e-6f, "the viewing distance is the eyes' distance from the display");
            check(std::fabs(s.combined.origin.z - 0.65f) < 1e-6f, "the combined origin is the midpoint of the eyes");
        }

        // One eye lost: the viewing distance comes from the other.
        fake.origins.push_back(origin_mm(-30.0f, 0.0f, 700.0f, true, false));
        fake.points.push_back(point(990'000, 0.5f, 0.5f));
        samples.clear();
        provider->poll(now + 8 * ms, samples);
        check(samples.size() == 1 && samples[0].left.valid && !samples[0].right.valid && std::fabs(samples[0].convergence_distance_m - 0.7f) < 1e-6f, "with one eye found, the viewing distance is that eye's");

        // An invalid reading is an invalid sample; its coordinates are not used.
        fake.points.push_back(point(995'000, 0.9f, 0.9f, false));
        samples.clear();
        provider->poll(now + 16 * ms, samples);
        check(samples.size() == 1 && !samples[0].valid && samples[0].screen_point.x == 0.5f, "an invalid reading is an invalid sample");

        // Looking off the screen is valid and unclamped.
        fake.points.push_back(point(996'000, -0.2f, 1.3f));
        samples.clear();
        provider->poll(now + 24 * ms, samples);
        check(samples.size() == 1 && samples[0].valid && samples[0].screen_point.x < 0.0f && samples[0].screen_point.y > 1.0f, "a gaze off the display stays valid and is not clamped");

        // An implausible tracker timestamp falls back to the arrival time.
        fake.points.push_back(point(-99'999'999'999, 0.5f, 0.5f));
        samples.clear();
        provider->poll(now + 32 * ms, samples);
        check(samples.size() == 1 && samples[0].timestamp_ns == now + 32 * ms, "a timestamp that cannot be on the tracker's clock is replaced by the arrival time");

        // The user leaves: samples are invalid until they return.
        fake.presences.push_back(1); // TOBII_USER_PRESENCE_STATUS_AWAY
        fake.points.push_back(point(997'000, 0.5f, 0.5f));
        samples.clear();
        provider->poll(now + 40 * ms, samples);
        check(samples.size() == 1 && !samples[0].valid, "an absent user's gaze is not valid");
        fake.presences.push_back(2); // PRESENT
        fake.points.push_back(point(998'000, 0.5f, 0.5f));
        samples.clear();
        provider->poll(now + 48 * ms, samples);
        check(samples.size() == 1 && samples[0].valid, "and is valid again when they are back");

        // Several readings between polls are all delivered, oldest first.
        fake.points.push_back(point(1'000'000, 0.1f, 0.1f));
        fake.points.push_back(point(1'000'000, 0.2f, 0.2f));
        fake.points.push_back(point(1'000'000, 0.3f, 0.3f));
        samples.clear();
        provider->poll(now + 56 * ms, samples);
        check(samples.size() == 3 && samples[0].screen_point.x < samples[1].screen_point.x && samples[1].screen_point.x < samples[2].screen_point.x, "readings batched between polls keep their order");

        // Timesync is refreshed on its own schedule.
        samples.clear();
        provider->poll(now + 31'000 * ms, samples);
        check(fake.timesyncs >= 1, "the clock synchronisation is refreshed periodically");

        provider->stop();
        check(provider->status() == ProviderStatus::Stopped, "stopping stops");
        check(fake.point_unsubscribes == 1 && fake.origin_unsubscribes == 1 && fake.presence_unsubscribes == 1 && fake.device_destroys == 1 && fake.api_destroys == 1,
              "every stream is unsubscribed, the device and the api are destroyed, once each");
        provider->stop();
        check(fake.device_destroys == 1 && fake.api_destroys == 1, "stopping twice destroys nothing twice");
    }

    // ---- choosing a device, and the field of use ----
    {
        fake = Fake{};
        fake.urls = {"tobii-ttp://device-a", "tobii-ttp://device-b"};
        TobiiConfig config;
        config.device_url = "tobii-ttp://wanted";
        config.field_of_use = 2;
        auto provider = make_tobii_provider_with_api(fake_api(), nullptr, config);
        provider->start();
        check(fake.created_url == "tobii-ttp://wanted" && fake.created_field_of_use == 2, "a configured device URL and field of use are passed to device_create");
        provider->stop();
    }

    // ---- no device yet: hot-plug is picked up later ----
    {
        fake = Fake{};
        TobiiConfig config;
        config.retry_interval_ns = 100 * ms;
        auto provider = make_tobii_provider_with_api(fake_api(), nullptr, config);
        provider->start();
        check(provider->status() == ProviderStatus::Failed && fake.device_creates == 0, "with no device the provider is waiting (Failed), not unavailable forever");
        std::vector<GazeSample> samples;
        provider->poll(50 * ms, samples);
        check(fake.device_creates == 0, "it does not look again before the retry interval");
        fake.urls = {"tobii-ttp://late"};
        provider->poll(150 * ms, samples);
        check(provider->status() == ProviderStatus::Running && fake.created_url == "tobii-ttp://late", "a device plugged in later is found at the next retry");
        provider->stop();
    }

    // ---- the api itself fails, or the firmware is updating ----
    {
        fake = Fake{};
        fake.urls = {"tobii-ttp://a"};
        fake.device_create_error = 20; // TOBII_ERROR_FIRMWARE_UPGRADE_IN_PROGRESS
        TobiiConfig config;
        config.retry_interval_ns = 10 * ms;
        auto provider = make_tobii_provider_with_api(fake_api(), nullptr, config);
        provider->start();
        check(provider->status() == ProviderStatus::Failed, "a device mid-firmware-update is retried, not given up on");
        fake.device_create_error = 0;
        std::vector<GazeSample> samples;
        provider->poll(100 * ms, samples);
        check(provider->status() == ProviderStatus::Running, "and opens once the update is over");
        provider->stop();

        fake = Fake{};
        fake.urls = {"tobii-ttp://a"};
        fake.api_create_error = 8;
        auto failing = make_tobii_provider_with_api(fake_api(), nullptr, config);
        failing->start();
        check(failing->status() == ProviderStatus::Failed && fake.device_creates == 0, "a failing api_create leaves the provider failed and creates no device");
        failing->stop();
        check(fake.api_destroys == 0, "an api that was never created is not destroyed");
    }

    // ---- losing and regaining the connection ----
    {
        fake = Fake{};
        fake.urls = {"tobii-ttp://a"};
        TobiiConfig config;
        config.retry_interval_ns = 100 * ms;
        auto provider = make_tobii_provider_with_api(fake_api(), nullptr, config);
        provider->start();
        std::vector<GazeSample> samples;
        fake.process_error = 5;      // TOBII_ERROR_CONNECTION_FAILED
        fake.reconnect_result = 5;   // still unplugged
        provider->poll(1000 * ms, samples);
        check(provider->status() == ProviderStatus::Failed && samples.empty(), "a lost connection marks the provider failed and delivers nothing");
        check(fake.reconnects == 1, "it tries to reconnect");
        provider->poll(1050 * ms, samples);
        check(fake.reconnects == 1, "but not more often than the retry interval");
        fake.reconnect_result = 0;
        provider->poll(1200 * ms, samples);
        check(fake.reconnects == 2 && provider->status() == ProviderStatus::Running, "when reconnecting works the provider is running again");
        fake.points.push_back(point(1'000'000, 0.4f, 0.4f));
        provider->poll(1300 * ms, samples);
        check(samples.size() == 1, "and delivers again");
        provider->stop();
    }

    // ---- inside a service: the tracker feeds the same API as a headset ----
    {
        fake = Fake{};
        fake.urls = {"tobii-ttp://a"};
        ServiceConfig service_config;
        service_config.smooth = false;
        Service service(service_config);
        auto provider = make_tobii_provider_with_api(fake_api(), nullptr, {});
        const ProviderId id = service.add_provider(provider, display_tracker_priority);
        fake.origins.push_back(origin_mm(-32.0f, 32.0f, 600.0f));
        fake.points.push_back(point(1'000'000, 0.3f, 0.6f));
        service.update(Service::now_ns());
        const GazeState state = service.snapshot();
        check(state.available && state.active == id && state.sample.has_screen_point && std::fabs(state.sample.screen_point.x - 0.3f) < 1e-6f, "the service reports the tracker's gaze");
        check(std::fabs(state.sample.convergence_distance_m - 0.6f) < 1e-6f, "with the viewing distance, so the display's optics can be built from it");
        DisplayGeometry display;
        display.viewing_distance_mm = state.sample.convergence_distance_m * 1000.0f;
        const ViewOptics optics = optics_from_display(display);
        check(pixels_per_degree(optics) > 40.0f, "the optics follow the measured distance");
        service.remove_provider(id);
        check(fake.device_destroys == 1, "removing the provider from the service closes the device");
    }

    if (failures != 0) {
        std::cerr << failures << " check(s) failed\n";
        return 1;
    }
    std::cout << "TobiiTest: ok\n";
    return 0;
}
