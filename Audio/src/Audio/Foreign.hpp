#pragma once

#include <Audio/Effects.hpp>
#include <Audio/Source.hpp>

#include <Foundation/Foundation.hpp>

#include <atomic>
#include <cstdint>
#include <memory>
#include <vector>

/// Effects and sources written in other languages. A program in C, Rust, C#, Java, Python (anything that can pass function pointers) supplies a
/// table of callbacks and a description of its parameters; the engine treats the result like any built-in node: it goes on a bus or a voice, into
/// a graph, shows up in introspection with its parameters, and can be driven by game-parameter mappings and automation.
///
/// The callbacks run on the audio thread: they must not allocate, lock, do I/O, call back into the engine or throw. That is the contract of every
/// node in this engine, and it is the node author's to keep.
namespace SFT::Audio {

    /// Watches a foreign node's real-time behaviour. The engine cannot stop a callback that allocates or locks, but it can see what that does:
    /// every call is timed against its block's duration, and a node that goes over budget block after block is bypassed (an effect passes its
    /// input through, a source plays silence) instead of dragging the whole mix into underruns. Readings are meters in introspection.
    class RealtimeWatch {
      public:
        /// Time one call: `begin` before, `end` after, with the audio the call covered.
        void begin() noexcept;
        void end(u32 frames, u32 sample_rate) noexcept;
        /// True once the node has overrun its budget `limit` blocks in a row; it stays bypassed until `reset`.
        [[nodiscard]] bool bypassed() const noexcept { return bypassed_.load(std::memory_order_relaxed); }
        void reset() noexcept;
        void describe(std::vector<Property> &out) const;

        /// Consecutive over-budget calls that trigger the bypass.
        static constexpr u32 limit = 32;

      private:
        std::int64_t started_ = 0;
        u32 consecutive_ = 0;
        std::atomic<bool> bypassed_{false};
        std::atomic<f32> last_ms_{0.0f}, peak_ms_{0.0f}, budget_ms_{0.0f};
        std::atomic<u64> calls_{0}, overruns_{0};
    };

    /// Callbacks of an effect. `user` is passed back to each. Only `process` is required.
    struct ForeignEffectCallbacks {
        void *user = nullptr;
        /// Called on the game thread before the effect goes live, and again if the format changes: allocate here, not in `process`.
        void (*prepare)(void *user, float sample_rate, std::uint32_t channels, std::uint32_t max_frames) = nullptr;
        /// Processes `frames` samples of each of `channels` channels in place: `planes[c]` points at channel `c`.
        void (*process)(void *user, float *const *planes, std::uint32_t channels, std::uint32_t frames) = nullptr;
        /// The same with a sidechain key (`key_planes`, `key_channels` channels of `frames` samples); set `accepts_sidechain` to use it. Called
        /// instead of `process` when a key is connected.
        void (*process_keyed)(void *user, float *const *planes, std::uint32_t channels, std::uint32_t frames, const float *const *key_planes,
                              std::uint32_t key_channels) = nullptr;
        bool accepts_sidechain = false;
        /// Forget all history (filter state, delay lines).
        void (*reset)(void *user) = nullptr;
        /// A parameter changed (always a value inside the parameter's range). Called on the audio thread, between blocks.
        void (*set_parameter)(void *user, std::uint32_t index, float value) = nullptr;
        /// How far the output lags the input, and how long it keeps sounding after the input stops (frames).
        std::uint32_t (*latency_frames)(void *user) = nullptr;
        std::uint32_t (*tail_frames)(void *user) = nullptr;
        /// Called once when the effect is destroyed.
        void (*destroy)(void *user) = nullptr;
    };

    struct ForeignParameter {
        UString name;
        UString unit;
        f32 minimum = 0.0f;
        f32 maximum = 1.0f;
        f32 default_value = 0.0f;
        bool logarithmic = false;
    };

    class ForeignEffect final : public AudioEffect {
      public:
        ForeignEffect(UString name, const ForeignEffectCallbacks &callbacks, std::vector<ForeignParameter> parameters);
        ~ForeignEffect() override;

        void process(AudioBuffer &buffer) override;
        void prepare(f32 sample_rate, u32 channels, u32 max_frames) override;
        void reset() override;
        [[nodiscard]] u32 latency_frames() const override;
        [[nodiscard]] u32 tail_frames() const override;
        [[nodiscard]] ustr name() const override { return name_.cpp_string_view(); }
        [[nodiscard]] std::span<const ParameterInfo> parameters() const override { return infos_; }
        void set_parameter(u32 index, f32 value) override;
        using AudioEffect::set_parameter;
        [[nodiscard]] f32 parameter(u32 index) const override { return index < values_.size() ? values_[index] : 0.0f; }
        [[nodiscard]] bool accepts_sidechain() const override { return callbacks_.accepts_sidechain && callbacks_.process_keyed != nullptr; }
        void set_sidechain(const AudioBuffer *key) override { key_ = key; }
        [[nodiscard]] Format format() const override { return format_; }
        void meters(std::vector<Property> &out) const override { watch_.describe(out); }

      private:
        UString name_;
        mutable RealtimeWatch watch_;
        ForeignEffectCallbacks callbacks_;
        std::vector<ParameterInfo> infos_;
        std::vector<f32> values_;
        Format format_;
        const AudioBuffer *key_ = nullptr;
        std::vector<float *> planes_;
        std::vector<const float *> key_planes_;
    };

    /// Callbacks of a generator. `read` and the format are required.
    struct ForeignSourceCallbacks {
        void *user = nullptr;
        std::uint32_t channels = 1;
        std::uint32_t sample_rate = 48000;
        /// Fills `frames` samples of each channel (`planes[c]` is channel `c`) and returns how many it wrote; fewer than asked ends the source
        /// unless `live` is set (then it is starved and the engine plays silence and asks again).
        std::uint32_t (*read)(void *user, float *const *planes, std::uint32_t channels, std::uint32_t frames) = nullptr;
        bool live = false;
        /// Optional: non-zero once nothing more will come.
        std::uint8_t (*finished)(void *user) = nullptr;
        void (*destroy)(void *user) = nullptr;
    };

    class ForeignSource final : public DataSource {
      public:
        explicit ForeignSource(const ForeignSourceCallbacks &callbacks);
        ~ForeignSource() override;

        u32 channel_count() const override { return std::max(callbacks_.channels, 1u); }
        u32 sample_rate() const override { return callbacks_.sample_rate; }
        u32 read(AudioBuffer &out, u32 frames) override;
        bool finished() const override { return callbacks_.finished != nullptr && callbacks_.finished(callbacks_.user) != 0; }
        bool live() const override { return callbacks_.live; }
        UString kind() const override { return "foreign"; }
        void describe(SourceInfo &info) const override { watch_.describe(info.details); }

      private:
        mutable RealtimeWatch watch_;
        ForeignSourceCallbacks callbacks_;
        std::vector<float *> planes_;
    };

} // namespace SFT::Audio
