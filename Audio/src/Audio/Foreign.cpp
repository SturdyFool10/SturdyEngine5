#include <Audio/Foreign.hpp>

#include <algorithm>
#include <chrono>

namespace SFT::Audio {

    ForeignEffect::ForeignEffect(UString name, const ForeignEffectCallbacks &callbacks, std::vector<ForeignParameter> parameters)
        : name_(name.empty() ? UString{"Custom effect"} : std::move(name)), callbacks_(callbacks) {
        for (ForeignParameter &p : parameters) {
            ParameterInfo info;
            info.name = std::move(p.name);
            info.unit = std::move(p.unit);
            info.minimum = std::min(p.minimum, p.maximum);
            info.maximum = std::max(p.minimum, p.maximum);
            info.default_value = std::clamp(p.default_value, info.minimum, info.maximum);
            info.logarithmic = p.logarithmic;
            values_.push_back(info.default_value);
            infos_.push_back(std::move(info));
        }
    }

    ForeignEffect::~ForeignEffect() {
        if (callbacks_.destroy != nullptr) {
            callbacks_.destroy(callbacks_.user);
        }
    }

    void ForeignEffect::prepare(f32 sample_rate, u32 channels, u32 max_frames) {
        format_ = Format{static_cast<u32>(sample_rate), channels, max_frames};
        planes_.assign(std::max(channels, 1u), nullptr);
        key_planes_.assign(max_channels, nullptr);
        if (callbacks_.prepare != nullptr) {
            callbacks_.prepare(callbacks_.user, sample_rate, channels, max_frames);
        }
        // The effect starts from its parameters as the host holds them.
        if (callbacks_.set_parameter != nullptr) {
            for (u32 i = 0; i < values_.size(); ++i) callbacks_.set_parameter(callbacks_.user, i, values_[i]);
        }
    }

    void ForeignEffect::reset() {
        watch_.reset(); // a reset is a fresh start: a bypassed node gets another chance
        if (callbacks_.reset != nullptr) callbacks_.reset(callbacks_.user);
    }

    u32 ForeignEffect::latency_frames() const { return callbacks_.latency_frames != nullptr ? callbacks_.latency_frames(callbacks_.user) : 0; }
    u32 ForeignEffect::tail_frames() const { return callbacks_.tail_frames != nullptr ? callbacks_.tail_frames(callbacks_.user) : 0; }

    void ForeignEffect::set_parameter(u32 index, f32 value) {
        if (index >= values_.size()) return;
        values_[index] = std::clamp(value, infos_[index].minimum, infos_[index].maximum);
        if (callbacks_.set_parameter != nullptr) callbacks_.set_parameter(callbacks_.user, index, values_[index]);
    }

    void ForeignEffect::process(AudioBuffer &buffer) {
        if (callbacks_.process == nullptr || watch_.bypassed()) return; // a bypassed node passes its input through
        const u32 channels = std::min<u32>(buffer.channels(), static_cast<u32>(planes_.size()));
        for (u32 c = 0; c < channels; ++c) planes_[c] = buffer.data(c);
        watch_.begin();
        if (key_ != nullptr && callbacks_.process_keyed != nullptr && key_->channels() > 0 && key_->frames() >= buffer.frames()) {
            const u32 key_channels = std::min<u32>(key_->channels(), static_cast<u32>(key_planes_.size()));
            for (u32 c = 0; c < key_channels; ++c) key_planes_[c] = key_->data(c);
            callbacks_.process_keyed(callbacks_.user, planes_.data(), channels, buffer.frames(), key_planes_.data(), key_channels);
        } else {
            callbacks_.process(callbacks_.user, planes_.data(), channels, buffer.frames());
        }
        watch_.end(buffer.frames(), std::max(format_.sample_rate, 1u));
    }

    // ---- RealtimeWatch ---------------------------------------------------------------------------------------------------------------

    namespace {
        std::int64_t now_ns() noexcept {
            return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
        }
    } // namespace

    void RealtimeWatch::begin() noexcept { started_ = now_ns(); }

    void RealtimeWatch::end(u32 frames, u32 sample_rate) noexcept {
        const f32 elapsed_ms = static_cast<f32>(static_cast<f64>(now_ns() - started_) * 1e-6);
        const f32 budget_ms = static_cast<f32>(static_cast<f64>(frames) / static_cast<f64>(std::max(sample_rate, 1u)) * 1000.0);
        last_ms_.store(elapsed_ms, std::memory_order_relaxed);
        budget_ms_.store(budget_ms, std::memory_order_relaxed);
        if (elapsed_ms > peak_ms_.load(std::memory_order_relaxed)) peak_ms_.store(elapsed_ms, std::memory_order_relaxed);
        calls_.fetch_add(1, std::memory_order_relaxed);
        if (elapsed_ms > budget_ms) {
            overruns_.fetch_add(1, std::memory_order_relaxed);
            if (++consecutive_ >= limit) {
                bypassed_.store(true, std::memory_order_relaxed);
            }
        } else {
            consecutive_ = 0;
        }
    }

    void RealtimeWatch::reset() noexcept {
        consecutive_ = 0;
        bypassed_.store(false, std::memory_order_relaxed);
    }

    void RealtimeWatch::describe(std::vector<Property> &out) const {
        out.push_back(Property::real("callback_time", last_ms_.load(std::memory_order_relaxed), "ms"));
        out.push_back(Property::real("callback_peak_time", peak_ms_.load(std::memory_order_relaxed), "ms"));
        out.push_back(Property::real("block_budget", budget_ms_.load(std::memory_order_relaxed), "ms"));
        out.push_back(Property::integer("callback_calls", static_cast<i64>(calls_.load(std::memory_order_relaxed))));
        out.push_back(Property::integer("overruns", static_cast<i64>(overruns_.load(std::memory_order_relaxed))));
        out.push_back(Property::boolean("bypassed", bypassed_.load(std::memory_order_relaxed)));
    }

    ForeignSource::ForeignSource(const ForeignSourceCallbacks &callbacks) : callbacks_(callbacks) { planes_.assign(std::max(callbacks.channels, 1u), nullptr); }

    ForeignSource::~ForeignSource() {
        if (callbacks_.destroy != nullptr) {
            callbacks_.destroy(callbacks_.user);
        }
    }

    u32 ForeignSource::read(AudioBuffer &out, u32 frames) {
        if (callbacks_.read == nullptr) return 0;
        if (watch_.bypassed()) {
            return frames; // silence (the caller cleared the buffer): a runaway source is held back, not allowed to end the voice
        }
        const u32 channels = std::min<u32>(out.channels(), static_cast<u32>(planes_.size()));
        for (u32 c = 0; c < channels; ++c) planes_[c] = out.data(c);
        watch_.begin();
        const u32 produced = std::min(callbacks_.read(callbacks_.user, planes_.data(), channels, frames), frames);
        watch_.end(frames, callbacks_.sample_rate);
        return produced;
    }

} // namespace SFT::Audio
