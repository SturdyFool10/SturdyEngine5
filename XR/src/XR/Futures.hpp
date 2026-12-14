#pragma once

// `XR_EXT_future`: the runtime's non-blocking request mechanism. Extensions that can take a long time (spatial anchors, scene capture, permission dialogs, large
// model loads) return a future instead of blocking `xrWaitFrame`'s thread; the application polls it until it is ready and then calls the extension's `complete`
// function. This wrapper is the poll and the cancel, kept separate from any one extension so each can build on it.

#include <XR/Session.hpp>

namespace SFT::XR {

    enum class FutureState : u32 { Pending, Ready };

    class Futures {
      public:
        Futures() noexcept = default;

        /// @param instance Instance with `XR_EXT_future` enabled.
        ///
        /// @return The poller, or `Unsupported`.
        [[nodiscard]] static Expected<Futures> create(const Instance &instance);

        /// @param future A future handle returned by some extension's async function.
        /// @return Pending or Ready (a failed operation is Ready; the extension's completion call carries the failure), or the runtime's error.
        [[nodiscard]] Expected<FutureState> poll(XrFutureEXT future) const;

        /// Abandons a future; its result is discarded and the handle becomes invalid.
        [[nodiscard]] Expected<void> cancel(XrFutureEXT future) const;

        /// Polls until Ready, calling `idle` between polls (frame loop work, a sleep).
        ///
        /// @param future The future.
        /// @param idle Called between polls; return false to stop waiting.
        /// @param max_polls Gives up (and returns Pending) after this many polls, so a stuck runtime cannot hang the caller.
        ///
        /// @return Ready or Pending, or the runtime's error.
        template <class Idle>
        [[nodiscard]] Expected<FutureState> wait(XrFutureEXT future, Idle &&idle, u32 max_polls = 1000) const {
            for (u32 i = 0; i < max_polls; ++i) {
                auto state = poll(future);
                if (!state || *state == FutureState::Ready) {
                    return state;
                }
                if (!idle()) {
                    break;
                }
            }
            return FutureState::Pending;
        }

      private:
        const OpenXrApi *api_ = nullptr;
        XrInstance instance_ = XR_NULL_HANDLE;
        PFN_xrPollFutureEXT poll_ = nullptr;
        PFN_xrCancelFutureEXT cancel_ = nullptr;
    };

} // namespace SFT::XR
