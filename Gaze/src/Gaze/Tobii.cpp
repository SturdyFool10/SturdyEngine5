#include <Gaze/Global.hpp>
#include <Gaze/Tobii.hpp>

#include <Foundation/DynamicLibrary.hpp>
#include <Foundation/Foundation.hpp>

#include <cstdlib>
#include <format>
#include <vector>

namespace SFT::Gaze {

    namespace {

        // tobii_error_t values the provider reacts to.
        constexpr int tobii_ok = 0;
        constexpr int tobii_error_connection_failed = 5;
        constexpr int tobii_error_timed_out = 6;
        constexpr int tobii_error_firmware_upgrade_in_progress = 20;
        // tobii_user_presence_status_t.
        constexpr i32 tobii_presence_away = 1;

        /// A reading older than this relative to the tracker's clock is not trusted to be on the same clock; it is stamped with its arrival instead.
        constexpr i64 max_plausible_age_us = 5'000'000;

        class TobiiProvider final : public Provider {
          public:
            TobiiProvider(const TobiiApi &api, std::shared_ptr<void> keep_alive, const TobiiConfig &config) : api_(api), keep_alive_(std::move(keep_alive)), config_(config) {}

            ~TobiiProvider() override { stop(); }

            [[nodiscard]] std::string_view name() const override { return "Tobii eye tracker"; }
            [[nodiscard]] SourceKind kind() const override { return SourceKind::Display; }

            [[nodiscard]] Capabilities capabilities() const override {
                Capabilities capabilities;
                capabilities.screen_point = true;
                capabilities.origin_3d = true;
                capabilities.convergence_distance = true;
                capabilities.user_presence = api_.user_presence_subscribe != nullptr;
                return capabilities;
            }

            [[nodiscard]] ProviderStatus status() const override { return status_; }

            void start() override {
                if (status_ == ProviderStatus::Running || status_ == ProviderStatus::Starting) {
                    return;
                }
                started_ = true;
                next_retry_ns_ = 0;
                (void)try_open(0);
            }

            void stop() override {
                started_ = false;
                close_device();
                status_ = ProviderStatus::Stopped;
            }

            void poll(i64 now_ns, std::vector<GazeSample> &out) override {
                if (!started_) {
                    return;
                }
                if (device_ == nullptr) {
                    if (now_ns >= next_retry_ns_) {
                        (void)try_open(now_ns);
                    }
                    if (device_ == nullptr) {
                        return;
                    }
                }

                i64 now_us = 0;
                const bool have_clock = api_.system_clock != nullptr && api_.system_clock(api_handle_, &now_us) == tobii_ok;

                // Stream Engine delivers every callback from inside this call, on this thread, one at a time.
                const int result = api_.device_process_callbacks(device_);
                if (result == tobii_error_connection_failed) {
                    // The device went away (unplugged, service restarted). Keep asking to reconnect; until it works nothing is delivered.
                    if (status_ == ProviderStatus::Running) {
                        Foundation::log_warn("Tobii eye tracker: connection lost; will keep trying to reconnect");
                    }
                    status_ = ProviderStatus::Failed;
                    if (api_.device_reconnect != nullptr && now_ns >= next_retry_ns_) {
                        next_retry_ns_ = now_ns + config_.retry_interval_ns;
                        if (api_.device_reconnect(device_) == tobii_ok) {
                            Foundation::log_info("Tobii eye tracker: reconnected");
                            status_ = ProviderStatus::Running;
                        }
                    }
                } else if (result != tobii_ok && result != tobii_error_timed_out) {
                    log_error_once(result, "device_process_callbacks");
                } else if (status_ == ProviderStatus::Failed) {
                    status_ = ProviderStatus::Running;
                }

                if (api_.update_timesync != nullptr && now_ns - last_timesync_ns_ >= config_.timesync_interval_ns) {
                    last_timesync_ns_ = now_ns;
                    (void)api_.update_timesync(device_);
                }

                for (const TobiiGazePoint &point : pending_points_) {
                    out.push_back(to_sample(point, now_ns, now_us, have_clock));
                }
                pending_points_.clear();
            }

          private:
            static void on_gaze_point(const TobiiGazePoint *point, void *user) {
                if (point != nullptr) {
                    static_cast<TobiiProvider *>(user)->pending_points_.push_back(*point);
                }
            }

            static void on_gaze_origin(const TobiiGazeOrigin *origin, void *user) {
                if (origin != nullptr) {
                    auto *self = static_cast<TobiiProvider *>(user);
                    self->origin_ = *origin;
                    self->have_origin_ = true;
                }
            }

            static void on_presence(i32 status, i64, void *user) { static_cast<TobiiProvider *>(user)->away_ = status == tobii_presence_away; }

            static void on_url(const char *url, void *user) {
                if (url != nullptr) {
                    static_cast<std::vector<std::string> *>(user)->emplace_back(url);
                }
            }

            [[nodiscard]] GazeSample to_sample(const TobiiGazePoint &point, i64 now_ns, i64 now_us, bool have_clock) const {
                GazeSample sample;
                sample.source = SourceKind::Display;
                sample.space = Space::Screen;
                sample.display_id = config_.display_id;
                sample.has_screen_point = true;
                sample.valid = point.validity == 1 && !away_;
                sample.combined.valid = sample.valid;
                if (sample.valid) {
                    sample.screen_point = glm::vec2(point.position_xy[0], point.position_xy[1]);
                }

                // The tracker timestamps on its own clock; the age against its "now" gives the engine-clock time of the reading.
                sample.timestamp_ns = now_ns;
                if (have_clock) {
                    const i64 age_us = now_us - point.timestamp_us;
                    if (age_us >= 0 && age_us <= max_plausible_age_us) {
                        sample.timestamp_ns = now_ns - age_us * 1000;
                    }
                }

                // Eye positions (millimetres, display frame, z toward the user) give the viewing distance and which eyes were found.
                if (have_origin_) {
                    const auto to_metres = [](const f32 *mm) { return glm::vec3(mm[0], mm[1], mm[2]) * 0.001f; };
                    sample.left.valid = origin_.left_validity == 1;
                    sample.right.valid = origin_.right_validity == 1;
                    sample.left.origin = to_metres(origin_.left_xyz);
                    sample.right.origin = to_metres(origin_.right_xyz);
                    glm::vec3 centre(0.0f);
                    int found = 0;
                    if (sample.left.valid) {
                        centre += sample.left.origin;
                        ++found;
                    }
                    if (sample.right.valid) {
                        centre += sample.right.origin;
                        ++found;
                    }
                    if (found > 0) {
                        centre /= static_cast<f32>(found);
                        sample.combined.origin = centre;
                        if (centre.z > 0.0f) {
                            sample.convergence_distance_m = centre.z;
                        }
                    }
                }
                return sample;
            }

            void log_error_once(int result, const char *what) {
                if (result == last_logged_error_) {
                    return;
                }
                last_logged_error_ = result;
                Foundation::log_warn("Tobii eye tracker: {} failed: {} ({})", what, api_.error_message != nullptr ? api_.error_message(result) : "error", result);
            }

            /// Creates the api, finds the device, subscribes. Leaves `device_` null and schedules a retry on failure.
            bool try_open(i64 now_ns) {
                next_retry_ns_ = now_ns + config_.retry_interval_ns;
                status_ = ProviderStatus::Starting;

                if (api_handle_ == nullptr) {
                    if (const int result = api_.api_create(&api_handle_, nullptr, nullptr); result != tobii_ok) {
                        api_handle_ = nullptr;
                        log_error_once(result, "api_create");
                        status_ = ProviderStatus::Failed;
                        return false;
                    }
                }

                std::string url = config_.device_url;
                if (url.empty()) {
                    std::vector<std::string> urls;
                    if (const int result = api_.enumerate_local_device_urls(api_handle_, &TobiiProvider::on_url, &urls); result != tobii_ok) {
                        log_error_once(result, "enumerate_local_device_urls");
                        status_ = ProviderStatus::Failed;
                        return false;
                    }
                    if (urls.empty()) {
                        // Not plugged in, or the driver service is not running; looked for again after the retry interval.
                        status_ = ProviderStatus::Failed;
                        return false;
                    }
                    url = urls.front();
                }

                void *device = nullptr;
                if (const int result = api_.device_create(api_handle_, url.c_str(), config_.field_of_use, &device); result != tobii_ok) {
                    if (result != tobii_error_firmware_upgrade_in_progress) {
                        log_error_once(result, "device_create");
                    }
                    status_ = ProviderStatus::Failed;
                    return false;
                }
                if (const int result = api_.gaze_point_subscribe(device, &TobiiProvider::on_gaze_point, this); result != tobii_ok) {
                    log_error_once(result, "gaze_point_subscribe");
                    api_.device_destroy(device);
                    status_ = ProviderStatus::Failed;
                    return false;
                }
                device_ = device;
                // The rest is a bonus: a tracker that cannot report eye positions or presence still gives gaze.
                origin_subscribed_ = api_.gaze_origin_subscribe != nullptr && api_.gaze_origin_subscribe(device_, &TobiiProvider::on_gaze_origin, this) == tobii_ok;
                presence_subscribed_ = api_.user_presence_subscribe != nullptr && api_.user_presence_subscribe(device_, &TobiiProvider::on_presence, this) == tobii_ok;
                have_origin_ = false;
                away_ = false;
                last_logged_error_ = tobii_ok;
                Foundation::log_info("Tobii eye tracker opened: {}", url);
                status_ = ProviderStatus::Running;
                return true;
            }

            void close_device() {
                if (device_ != nullptr) {
                    if (presence_subscribed_) {
                        (void)api_.user_presence_unsubscribe(device_);
                    }
                    if (origin_subscribed_) {
                        (void)api_.gaze_origin_unsubscribe(device_);
                    }
                    (void)api_.gaze_point_unsubscribe(device_);
                    (void)api_.device_destroy(device_);
                    device_ = nullptr;
                }
                origin_subscribed_ = false;
                presence_subscribed_ = false;
                pending_points_.clear();
                if (api_handle_ != nullptr) {
                    (void)api_.api_destroy(api_handle_);
                    api_handle_ = nullptr;
                }
            }

            TobiiApi api_;
            std::shared_ptr<void> keep_alive_;
            TobiiConfig config_;
            ProviderStatus status_ = ProviderStatus::Stopped;
            bool started_ = false;
            void *api_handle_ = nullptr;
            void *device_ = nullptr;
            bool origin_subscribed_ = false;
            bool presence_subscribed_ = false;
            std::vector<TobiiGazePoint> pending_points_;
            TobiiGazeOrigin origin_;
            bool have_origin_ = false;
            bool away_ = false;
            i64 next_retry_ns_ = 0;
            i64 last_timesync_ns_ = 0;
            int last_logged_error_ = tobii_ok;
        };

        /// The names Tobii's runtime installs under, and where a distribution may put it.
        std::vector<std::string> library_candidates(const TobiiConfig &config) {
            std::vector<std::string> names;
            if (!config.library_path.empty()) {
                names.push_back(config.library_path);
                return names;
            }
            if (const char *override_path = std::getenv("STURDY_TOBII_LIBRARY"); override_path != nullptr && *override_path != '\0') {
                names.emplace_back(override_path);
            }
#if defined(_WIN32)
            names.emplace_back("tobii_stream_engine.dll");
#elif defined(__APPLE__)
            names.emplace_back("libtobii_stream_engine.dylib");
#else
            names.emplace_back("libtobii_stream_engine.so");
            names.emplace_back("/usr/lib/tobii/libtobii_stream_engine.so");
            // Community drop-in builds name the library without the suffix.
            names.emplace_back("libtobii.so");
#endif
            return names;
        }

        template <class Fn>
        void bind(const Foundation::DynamicLibrary &library, const char *name, Fn &out) {
            out = library.symbol_as<Fn>(name);
        }

    } // namespace

    std::shared_ptr<Provider> make_tobii_provider_with_api(const TobiiApi &api, std::shared_ptr<void> keep_alive, const TobiiConfig &config) {
        if (!api.complete()) {
            return nullptr;
        }
        return std::make_shared<TobiiProvider>(api, std::move(keep_alive), config);
    }

    std::shared_ptr<Provider> make_tobii_provider(const TobiiConfig &config, std::string *error) {
        auto library = std::make_shared<Foundation::DynamicLibrary>();
        std::string tried;
        bool loaded = false;
        for (const std::string &candidate : library_candidates(config)) {
            if (library->load(candidate)) {
                loaded = true;
                break;
            }
            tried += (tried.empty() ? "" : ", ") + candidate;
        }
        if (!loaded) {
            if (error != nullptr) {
                *error = std::format("Tobii's Stream Engine library was not found (tried {}); install Tobii's runtime or set STURDY_TOBII_LIBRARY", tried);
            }
            return nullptr;
        }

        TobiiApi api;
        bind(*library, "tobii_api_create", api.api_create);
        bind(*library, "tobii_api_destroy", api.api_destroy);
        bind(*library, "tobii_enumerate_local_device_urls", api.enumerate_local_device_urls);
        bind(*library, "tobii_device_create", api.device_create);
        bind(*library, "tobii_device_destroy", api.device_destroy);
        bind(*library, "tobii_device_process_callbacks", api.device_process_callbacks);
        bind(*library, "tobii_gaze_point_subscribe", api.gaze_point_subscribe);
        bind(*library, "tobii_gaze_point_unsubscribe", api.gaze_point_unsubscribe);
        bind(*library, "tobii_device_reconnect", api.device_reconnect);
        bind(*library, "tobii_gaze_origin_subscribe", api.gaze_origin_subscribe);
        bind(*library, "tobii_gaze_origin_unsubscribe", api.gaze_origin_unsubscribe);
        bind(*library, "tobii_user_presence_subscribe", api.user_presence_subscribe);
        bind(*library, "tobii_user_presence_unsubscribe", api.user_presence_unsubscribe);
        bind(*library, "tobii_system_clock", api.system_clock);
        bind(*library, "tobii_update_timesync", api.update_timesync);
        bind(*library, "tobii_error_message", api.error_message);
        // Unsubscribing is only called for streams that subscribed, so a library with half of a pair is treated as lacking the stream.
        if (api.gaze_origin_subscribe == nullptr || api.gaze_origin_unsubscribe == nullptr) {
            api.gaze_origin_subscribe = nullptr;
            api.gaze_origin_unsubscribe = nullptr;
        }
        if (api.user_presence_subscribe == nullptr || api.user_presence_unsubscribe == nullptr) {
            api.user_presence_subscribe = nullptr;
            api.user_presence_unsubscribe = nullptr;
        }
        if (!api.complete()) {
            if (error != nullptr) {
                *error = "the library loaded but does not export the Stream Engine entry points the provider needs (tobii_api_create, tobii_device_create, "
                         "tobii_gaze_point_subscribe, ...); is it Tobii's Stream Engine?";
            }
            return nullptr;
        }
        return std::make_shared<TobiiProvider>(api, std::move(library), config);
    }

    ProviderId enable_tobii_display_tracker(Service &service, const TobiiConfig &config, std::string *error) {
        std::shared_ptr<Provider> provider = make_tobii_provider(config, error);
        if (!provider) {
            return {};
        }
        return service.add_provider(std::move(provider), display_tracker_priority);
    }

} // namespace SFT::Gaze
