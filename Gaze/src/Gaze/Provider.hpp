#pragma once

#include <Gaze/Types.hpp>

#include <Async/Mutex.hpp>

#include <deque>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace SFT::Gaze {

    /// A source of gaze samples. The service polls it once per update; a provider that receives samples on its own thread (a device callback) queues them
    /// and hands them over in `poll`. Implementations: the OpenXR provider (XR package), a display tracker, `PushProvider`, `SimulatedProvider`.
    class Provider {
      public:
        virtual ~Provider() = default;

        /// A name for logs and UI ("OpenXR eye gaze", "Tobii EyeChip", "Simulated").
        [[nodiscard]] virtual std::string_view name() const = 0;

        [[nodiscard]] virtual SourceKind kind() const = 0;

        [[nodiscard]] virtual Capabilities capabilities() const = 0;

        [[nodiscard]] virtual ProviderStatus status() const = 0;

        /// Opens the device or subscribes. Safe to call when already started.
        virtual void start() = 0;

        /// Releases the device. Safe to call when stopped.
        virtual void stop() = 0;

        /// Appends the samples that arrived (or were produced) since the last call, oldest first.
        ///
        /// @param now_ns The engine clock now; providers that sample on demand (OpenXR) stamp with it.
        /// @param out Receives the samples.
        virtual void poll(i64 now_ns, std::vector<GazeSample> &out) = 0;
    };

    /// A provider fed from outside: a foreign-language host, a network bridge, a test. Thread-safe; samples may be submitted from any thread.
    class PushProvider final : public Provider {
      public:
        /// Creates the provider.
        ///
        /// @param name Display name.
        /// @param kind Reported source kind (`External` unless imitating another source).
        /// @param capabilities What the submitted samples carry.
        PushProvider(std::string name, SourceKind kind, Capabilities capabilities);

        [[nodiscard]] std::string_view name() const override { return name_; }
        [[nodiscard]] SourceKind kind() const override { return kind_; }
        [[nodiscard]] Capabilities capabilities() const override { return capabilities_; }
        [[nodiscard]] ProviderStatus status() const override;
        void start() override;
        void stop() override;
        void poll(i64 now_ns, std::vector<GazeSample> &out) override;

        /// Queues a sample. Ignored while stopped. The queue keeps the newest 256; older samples are dropped.
        ///
        /// @param sample The measurement; `source` is overwritten with this provider's kind.
        void submit(GazeSample sample);

      private:
        struct State {
            ProviderStatus status = ProviderStatus::Stopped;
            std::deque<GazeSample> queue;
        };

        std::string name_;
        SourceKind kind_;
        Capabilities capabilities_;
        mutable Async::Mutex<State> state_;
    };

    /// A provider that makes its own samples from a function of time, for tests and demos (a gaze that wanders, or follows the mouse).
    class SimulatedProvider final : public Provider {
      public:
        /// A function from engine time to a sample; `valid == false` simulates tracking loss.
        using Script = std::function<GazeSample(i64 now_ns)>;

        /// Creates the provider.
        ///
        /// @param script Produces one sample per poll.
        /// @param capabilities What the script's samples carry.
        explicit SimulatedProvider(Script script, Capabilities capabilities = {});

        [[nodiscard]] std::string_view name() const override { return "Simulated"; }
        [[nodiscard]] SourceKind kind() const override { return SourceKind::Simulated; }
        [[nodiscard]] Capabilities capabilities() const override { return capabilities_; }
        [[nodiscard]] ProviderStatus status() const override { return running_ ? ProviderStatus::Running : ProviderStatus::Stopped; }
        void start() override { running_ = true; }
        void stop() override { running_ = false; }
        void poll(i64 now_ns, std::vector<GazeSample> &out) override;

      private:
        Script script_;
        Capabilities capabilities_;
        bool running_ = false;
    };

} // namespace SFT::Gaze
