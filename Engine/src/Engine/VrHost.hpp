#pragma once

// VR inside the engine: an `XR::VrRuntime` wired to the engine's live device switching and to its gaze service, so a game turns VR on, off and re-configures it
// while it runs. Reach it with `Engine::vr()`; everything about it is a setting (`XR::VrSettings`), and none needs a restart.
//
// What happens when VR is turned on with a headset present: the OpenXR instance is created, the runtime names the GPU and the Vulkan version it needs, and the
// engine replaces its running graphics device with one the runtime takes part in creating (`Engine::switch_device` with the runtime's hooks), keeping every asset,
// window and handle (see `Engine::switch_device`). When VR is turned off the device is switched back to the engine's ordinary choice the same way.
//
// Status: the session, tracking, input, gaze, hands and the frame loop all work through this. Drawing the scene into the runtime's swapchain images needs the
// renderer to import foreign textures and render the two views (multiview), which it does not do yet: see plans/vr-support.md.

#include <XR/Vr.hpp>

#include <memory>

namespace SFT::Engine {

    class Engine;

    /// Owns the VR runtime and the graphics host it talks to. Created by `Engine::vr()`.
    class EngineVr {
      public:
        explicit EngineVr(Engine &engine);
        ~EngineVr();
        EngineVr(const EngineVr &) = delete;
        EngineVr &operator=(const EngineVr &) = delete;

        [[nodiscard]] XR::VrRuntime &runtime() noexcept { return *runtime_; }

        /// Advances the runtime; the engine calls this once per update when VR was ever touched.
        void update(i64 now_ns);

      private:
        std::unique_ptr<XR::VrGraphicsHost> host_;
        std::unique_ptr<XR::VrRuntime> runtime_;
    };

} // namespace SFT::Engine
