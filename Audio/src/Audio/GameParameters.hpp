#pragma once

#include <Audio/Graph.hpp>
#include <Audio/Mixer.hpp>
#include <Audio/Patch.hpp>

#include <Foundation/Foundation.hpp>

#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

/// Game-state parameter mappings. The game sets named values (a car's speed, the player's health, wind strength, how close the enemy is); the
/// audio follows through authored curves: speed becomes a patch's pitch, health a low-pass on the music bus, distance a reverb send. Setting a
/// parameter is a lock-free store from any thread; `update` (once a frame, on the game thread) smooths each binding and applies what changed.
namespace SFT::Audio {

    /// A mapping from a game value to an audio value: piecewise through points, with the shape between them chosen per curve.
    class ParameterCurve {
      public:
        enum class Interpolation : u8 {
            Linear,      ///< straight lines between points
            Smooth,      ///< smoothstep between points: no corners
            Step,        ///< holds each point's value until the next
            Logarithmic, ///< geometric between points (equal ratios per step: frequencies, gains), needs positive values
        };
        struct Point {
            f32 x = 0.0f;
            f32 y = 0.0f;
        };

        /// The identity curve over [0, 1].
        ParameterCurve();
        /// `in` mapped linearly onto `out`, clamped at both ends.
        [[nodiscard]] static ParameterCurve linear(f32 in_min, f32 in_max, f32 out_min, f32 out_max);
        /// Frequencies and the like: geometric between `out_min` and `out_max`.
        [[nodiscard]] static ParameterCurve logarithmic(f32 in_min, f32 in_max, f32 out_min, f32 out_max);
        /// Arbitrary points (sorted by x; a single point is a constant).
        [[nodiscard]] static ParameterCurve through(std::vector<Point> points, Interpolation interpolation = Interpolation::Linear);

        [[nodiscard]] f32 evaluate(f32 x) const noexcept;
        [[nodiscard]] const std::vector<Point> &points() const noexcept { return points_; }
        [[nodiscard]] Interpolation interpolation() const noexcept { return interpolation_; }

      private:
        std::vector<Point> points_;
        Interpolation interpolation_ = Interpolation::Linear;
    };

    using GameParameterId = u32;
    using BindingId = u32;
    inline constexpr GameParameterId no_game_parameter = 0xFFFFFFFFu;

    struct BindingInfo {
        BindingId id = 0;
        UString parameter;
        UString target;   ///< "bus 3 volume", "patch 'engine'.rpm", ...
        f32 smoothing_seconds = 0.0f;
        f32 output = 0.0f; ///< the last value applied
        ParameterCurve curve;
    };

    struct GameParameterInfo {
        GameParameterId id = 0;
        UString name;
        f32 minimum = 0.0f, maximum = 1.0f, default_value = 0.0f, value = 0.0f;
        std::vector<BindingInfo> bindings;
    };

    [[nodiscard]] std::string to_json(const GameParameterInfo &info);

    class GameParameters {
      public:
        /// `engine` is where bus and voice targets act; it may be null if only patch, graph and callback targets are used. It must outlive this.
        explicit GameParameters(AudioEngine *engine = nullptr);
        ~GameParameters();
        GameParameters(const GameParameters &) = delete;
        GameParameters &operator=(const GameParameters &) = delete;

        // ---- the values ---------------------------------------------------------------------------------------------------------------
        /// Defines (or finds) a parameter. Values set later are clamped to [minimum, maximum].
        GameParameterId define(const UString &name, f32 minimum = 0.0f, f32 maximum = 1.0f, f32 default_value = 0.0f);
        [[nodiscard]] GameParameterId find(const ustr &name) const;
        /// Lock-free; from any thread. Returns false for an unknown id/name.
        bool set(GameParameterId id, f32 value) noexcept;
        bool set(const ustr &name, f32 value);
        [[nodiscard]] f32 get(GameParameterId id) const noexcept;

        // ---- the bindings (each returns 0 on a bad argument; ids start at 1) -----------------------------------------------------------
        /// `smoothing_seconds` is a time constant: the applied value approaches the curve's output that way (0 follows at once).
        BindingId bind_bus_volume(GameParameterId parameter, BusId bus, ParameterCurve curve, f32 smoothing_seconds = 0.0f);
        /// Effect `effect_index` on `bus`, its parameter by name.
        BindingId bind_bus_effect(GameParameterId parameter, BusId bus, u32 effect_index, const UString &effect_parameter, ParameterCurve curve, f32 smoothing_seconds = 0.0f);
        /// A voice's volume or pitch; the binding drops itself when the voice finishes.
        BindingId bind_voice_volume(GameParameterId parameter, VoiceId voice, ParameterCurve curve, f32 smoothing_seconds = 0.0f);
        BindingId bind_voice_pitch(GameParameterId parameter, VoiceId voice, ParameterCurve curve, f32 smoothing_seconds = 0.0f);
        /// A synthesis patch's named control.
        BindingId bind_patch(GameParameterId parameter, std::shared_ptr<PatchSource> patch, const UString &patch_parameter, ParameterCurve curve, f32 smoothing_seconds = 0.0f);
        /// A graph's parameter ("node.parameter"), or a parameter of any effect you hold through its graph.
        BindingId bind_graph(GameParameterId parameter, std::shared_ptr<DspGraph> graph, const UString &graph_parameter, ParameterCurve curve, f32 smoothing_seconds = 0.0f);
        /// Anything else: your code gets the mapped value.
        BindingId bind_callback(GameParameterId parameter, std::function<void(f32)> apply, ParameterCurve curve, f32 smoothing_seconds = 0.0f, UString description = "callback");
        bool unbind(BindingId binding);

        /// Smooths and applies every binding whose value moved. Call once a frame from the game thread; `dt` is the frame time in seconds.
        void update(f32 dt);

        [[nodiscard]] std::vector<GameParameterInfo> describe() const;
        [[nodiscard]] u32 parameter_count() const;
        [[nodiscard]] u32 binding_count() const;

      private:
        struct Impl;
        std::unique_ptr<Impl> impl_;
    };

} // namespace SFT::Audio
