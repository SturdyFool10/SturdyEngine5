#pragma once

#include <RHI/RHI.hpp>

namespace SFT::Renderer {

    /// Face culling for one draw: which faces are dropped and which winding is the front.
    struct CullState {
        RHI::CullMode cull_mode = RHI::CullMode::Back;
        RHI::FrontFace front_face = RHI::FrontFace::CounterClockwise;

        friend constexpr bool operator==(const CullState &, const CullState &) noexcept = default;
    };

    /// Cull mode and front face reach a pipeline one of two ways, chosen once per device and invisible to the draw items that carry them:
    ///  - baked in: one pipeline variant per combination, which is the only way where the device lacks extended dynamic state;
    ///  - dynamic (`RHI::Feature::ExtendedDynamicState`): one pipeline serves every combination and the draw sets the state, so there are
    ///    fewer pipelines to build, cache and bind.
    ///
    /// Three small pieces keep the two apart from everything else. A pipeline factory asks `pipeline_cull_state` which state to key and
    /// build its variant with, and marks it `cull_state_dynamic`; whoever draws calls `bind_cull_state` after binding the pipeline.
    [[nodiscard]] inline bool cull_state_is_dynamic(const RHI::RhiDevice *device) noexcept {
        return device != nullptr && device->is_enabled(RHI::Feature::ExtendedDynamicState);
    }

    /// The state a pipeline variant is keyed and built with: the draw's own when it is baked in, one fixed value when it is dynamic, so that
    /// every draw finds the same variant.
    [[nodiscard]] constexpr CullState pipeline_cull_state(bool dynamic, CullState wanted) noexcept { return dynamic ? CullState{} : wanted; }

    /// Tracks the cull state a recording has set, so a run of draws with one state sets it once.
    struct CullStateBinding {
        /// What is set on the pass. Binding a dynamic pipeline resets it to the default, so `pipeline_changed` must be called then.
        CullState bound{};

        void pipeline_changed() noexcept { bound = CullState{}; }
    };

    /// After the pipeline for a draw is bound: sets the draw's cull state if the pipeline takes it dynamically (and it is not already set).
    /// Works on a pass encoder and on a render bundle encoder alike.
    template <class Encoder>
    void bind_cull_state(Encoder &encoder, CullStateBinding &binding, bool dynamic, CullState wanted) {
        if (dynamic && !(binding.bound == wanted)) {
            encoder.set_cull_state(wanted.cull_mode, wanted.front_face);
            binding.bound = wanted;
        }
    }

} // namespace SFT::Renderer
