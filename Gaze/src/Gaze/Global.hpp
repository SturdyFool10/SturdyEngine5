#pragma once

#include <Gaze/Provider.hpp>
#include <Gaze/Service.hpp>

#include <memory>

namespace SFT::Gaze {

    /// The process-wide gaze service: what game code, the renderer and the foreign-language bindings read. `Engine::update` advances it once per frame, so a
    /// snapshot taken from an update system or a hook is as fresh as the frame. Created on first use.
    ///
    /// Providers: the engine registers the headset's (when a VR session runs) and a display tracker's (when one is found); anything else a host has
    /// (a foreign-language bridge, a network tracker) feeds `external_provider()`.
    ///
    /// @return The service.
    [[nodiscard]] Service &global_service();

    /// The provider foreign code and bridges submit samples to (`sturdy_gaze_submit`). Registered with `global_service()` at priority `external_priority`.
    ///
    /// @return The provider.
    [[nodiscard]] std::shared_ptr<PushProvider> external_provider();

    /// Priorities the engine uses when registering providers with the global service, so every registration orders the same way.
    inline constexpr int headset_priority = 30;
    inline constexpr int display_tracker_priority = 20;
    inline constexpr int external_priority = 10;
    inline constexpr int simulated_priority = 0;

} // namespace SFT::Gaze
