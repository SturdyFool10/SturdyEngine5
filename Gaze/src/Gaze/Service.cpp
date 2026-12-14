#include <Gaze/Service.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>

namespace SFT::Gaze {

    namespace {

        [[nodiscard]] glm::vec3 normalized_or_forward(glm::vec3 v) noexcept {
            const f32 length = glm::length(v);
            return length > 1e-6f ? v / length : glm::vec3(0.0f, 0.0f, -1.0f);
        }

        /// The tangent-plane velocity (radians per second) taking `from` to `to` over `dt_s`: perpendicular to `from`, length equal to the angle rate.
        [[nodiscard]] glm::vec3 sphere_rate(glm::vec3 from, glm::vec3 to, f32 dt_s) noexcept {
            const glm::vec3 axis = glm::cross(from, to);
            const f32 sin_angle = glm::length(axis);
            const f32 cos_angle = glm::dot(from, to);
            const f32 angle = std::atan2(sin_angle, cos_angle);
            if (!(sin_angle > 1e-8f) || !(dt_s > 1e-6f)) {
                return glm::vec3(0.0f);
            }
            return glm::cross(axis / sin_angle, from) * (angle / dt_s);
        }

    } // namespace

    glm::vec3 GazeState::predicted_direction(f32 seconds) const noexcept {
        const f32 t = std::clamp(seconds, 0.0f, 0.1f);
        return normalized_or_forward(sample.combined.direction + direction_rate * t);
    }

    Service::Service(ServiceConfig config)
        : config_(config), direction_filter_(config.filter), screen_filter_(config.filter), classifier_(config.classifier) {}

    i64 Service::now_ns() noexcept {
        return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
    }

    ProviderId Service::add_provider(std::shared_ptr<Provider> provider, int priority) {
        if (!provider) {
            return {};
        }
        provider->start();
        auto entries = entries_.lock();
        Entry entry;
        entry.id = ProviderId{next_id_++};
        entry.provider = std::move(provider);
        entry.priority = priority;
        // The listing reflects membership at once; ages and activity are filled in by the next update.
        ProviderInfo info;
        info.id = entry.id;
        info.name = std::string(entry.provider->name());
        info.kind = entry.provider->kind();
        info.capabilities = entry.provider->capabilities();
        info.status = entry.provider->status();
        info.priority = priority;
        infos_.lock()->push_back(std::move(info));
        entries->push_back(std::move(entry));
        return entries->back().id;
    }

    void Service::remove_provider(ProviderId id) {
        std::shared_ptr<Provider> removed;
        {
            auto entries = entries_.lock();
            const auto it = std::ranges::find_if(*entries, [&](const Entry &e) { return e.id == id; });
            if (it == entries->end()) {
                return;
            }
            removed = std::move(it->provider);
            entries->erase(it);
        }
        std::erase_if(*infos_.lock(), [&](const ProviderInfo &info) { return info.id == id; });
        removed->stop();
    }

    void Service::update(i64 now_ns) {
        // Poll without holding the lock across provider code (a provider may take its own locks or block on a device).
        std::vector<std::pair<ProviderId, std::shared_ptr<Provider>>> to_poll;
        {
            auto entries = entries_.lock();
            for (Entry &entry : *entries) {
                to_poll.emplace_back(entry.id, entry.provider);
            }
        }
        std::vector<std::pair<ProviderId, std::vector<GazeSample>>> polled;
        std::vector<GazeSample> batch;
        for (auto &[id, provider] : to_poll) {
            batch.clear();
            provider->poll(now_ns, batch);
            polled.emplace_back(id, batch);
        }

        // Record each provider's newest sample, then choose the best live one.
        struct Choice {
            ProviderId id;
            std::string name;
            int priority = 0;
            std::vector<GazeSample> fresh;
            GazeSample latest;
        };
        std::vector<ProviderInfo> infos;
        Choice best;
        bool have_best = false;
        {
            auto entries = entries_.lock();
            for (Entry &entry : *entries) {
                std::vector<GazeSample> fresh;
                for (auto &[id, samples] : polled) {
                    if (id == entry.id) {
                        fresh = std::move(samples);
                    }
                }
                for (GazeSample &sample : fresh) {
                    if (sample.timestamp_ns == 0) {
                        sample.timestamp_ns = now_ns;
                    }
                    entry.latest = sample;
                    entry.has_latest = true;
                }
                const bool live = entry.has_latest && entry.latest.valid && (now_ns - entry.latest.timestamp_ns) <= config_.stale_after_ns;

                ProviderInfo info;
                info.id = entry.id;
                info.name = std::string(entry.provider->name());
                info.kind = entry.provider->kind();
                info.capabilities = entry.provider->capabilities();
                info.status = entry.provider->status();
                info.priority = entry.priority;
                info.age_ns = entry.has_latest ? now_ns - entry.latest.timestamp_ns : -1;
                infos.push_back(std::move(info));

                // Ties go to the earlier registration, so the choice does not flip between equals.
                if (live && (!have_best || entry.priority > best.priority)) {
                    best.id = entry.id;
                    best.name = std::string(entry.provider->name());
                    best.priority = entry.priority;
                    best.fresh = std::move(fresh);
                    best.latest = entry.latest;
                    have_best = true;
                }
            }
        }

        GazeState state = *state_.lock();

        if (!have_best) {
            // Nothing live: keep reporting the last gaze for diagnostics, but flag it unavailable and let the classifier see the gap.
            state.available = false;
            state.age_ns = state.sample_time_ns != 0 ? now_ns - state.sample_time_ns : 0;
            const EyeMotion motion = classifier_.update(false, false, glm::vec3(0.0f, 0.0f, -1.0f), now_ns);
            state.eye_state = motion.state;
            state.angular_velocity_dps = 0.0f;
            state.fixation_duration_s = 0.0f;
            state.sample.valid = false;
            active_ = {};
            state.active = {};
            state.active_name.clear();
            for (ProviderInfo &info : infos) {
                info.active = false;
            }
            *state_.lock() = state;
            *infos_.lock() = std::move(infos);
            return;
        }

        if (!(active_ == best.id)) {
            // A different source takes over: its history is unrelated to the old filter state.
            direction_filter_.reset();
            screen_filter_.reset();
            classifier_.reset();
            previous_filtered_time_ns_ = 0;
            active_ = best.id;
        }

        // Fresh samples of the chosen provider go through the filter in order; with none this update, the latest one is held.
        std::vector<GazeSample> to_process = std::move(best.fresh);
        if (to_process.empty()) {
            state.age_ns = now_ns - best.latest.timestamp_ns;
        }
        for (const GazeSample &raw : to_process) {
            GazeSample sample = raw;
            glm::vec3 direction = normalized_or_forward(sample.combined.direction);
            if (config_.smooth && sample.valid) {
                direction = normalized_or_forward(direction_filter_.filter(direction, sample.timestamp_ns));
                sample.combined.direction = direction;
                if (sample.left.valid) {
                    sample.left.direction = normalized_or_forward(sample.left.direction);
                }
                if (sample.right.valid) {
                    sample.right.direction = normalized_or_forward(sample.right.direction);
                }
                if (sample.has_screen_point) {
                    const glm::vec3 filtered = screen_filter_.filter(glm::vec3(sample.screen_point, 0.0f), sample.timestamp_ns);
                    sample.screen_point = glm::vec2(filtered);
                }
            }
            const bool uses_direction = sample.space != Space::Screen;
            const bool blink = sample.blink || (sample.combined.valid && sample.combined.openness < 0.2f);
            // A display tracker has no ray: its screen point stands in for direction when classifying (a point on the unit plane, scaled to an angle-ish).
            const glm::vec3 motion_direction =
                uses_direction ? direction : normalized_or_forward(glm::vec3((sample.screen_point.x - 0.5f) * 0.6f, (0.5f - sample.screen_point.y) * 0.4f, -1.0f));
            const EyeMotion motion = classifier_.update(sample.valid, blink, motion_direction, sample.timestamp_ns);

            if (sample.valid && uses_direction && previous_filtered_time_ns_ != 0 && sample.timestamp_ns > previous_filtered_time_ns_) {
                state.direction_rate = sphere_rate(previous_filtered_direction_, direction, static_cast<f32>(sample.timestamp_ns - previous_filtered_time_ns_) * 1e-9f);
            }
            if (sample.valid) {
                previous_filtered_direction_ = direction;
                previous_filtered_time_ns_ = sample.timestamp_ns;
            }
            state.sample = sample;
            state.eye_state = motion.state;
            state.angular_velocity_dps = motion.velocity_dps;
            state.fixation_duration_s = motion.fixation_duration_s;
            state.sample_time_ns = sample.timestamp_ns;
            state.age_ns = now_ns - sample.timestamp_ns;
            ++sequence_;
        }
        state.available = best.latest.valid;
        state.active = best.id;
        state.active_name = best.name;
        state.sequence = sequence_;
        for (ProviderInfo &info : infos) {
            info.active = info.id == best.id;
        }
        *state_.lock() = state;
        *infos_.lock() = std::move(infos);
    }

    GazeState Service::snapshot() const { return *state_.lock(); }

    std::vector<Service::ProviderInfo> Service::providers() const { return *infos_.lock(); }

    WorldRay to_world(const GazeSample &sample, const glm::mat4 &space_to_world) noexcept {
        WorldRay result;
        if (!sample.valid || !sample.combined.valid || sample.space == Space::Screen) {
            return result;
        }
        if (sample.space == Space::World) {
            result.ray = GazeRay{sample.combined.origin, normalized_or_forward(sample.combined.direction)};
        } else {
            result.ray = GazeRay{glm::vec3(space_to_world * glm::vec4(sample.combined.origin, 1.0f)),
                                 normalized_or_forward(glm::vec3(space_to_world * glm::vec4(sample.combined.direction, 0.0f)))};
        }
        result.ok = true;
        return result;
    }

} // namespace SFT::Gaze
