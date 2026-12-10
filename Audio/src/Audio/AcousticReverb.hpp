#pragma once

#include <Audio/Acoustics.hpp>
#include <Audio/EffectBase.hpp>
#include <Audio/Source.hpp>
#include <Audio/Spatial.hpp>

#include <Foundation/Foundation.hpp>

#include <glm/vec3.hpp>

#include <array>
#include <atomic>
#include <chrono>
#include <memory>
#include <optional>
#include <span>
#include <thread>
#include <vector>

/// Physically based room acoustics: the reverb is not a filter with a decay-time knob but the response of the actual space. Sound energy is
/// traced from the source as rays through the scene (usually a `VoxelBvh`, see AcousticVoxels.hpp); every bounce loses the energy the
/// surface's material absorbs in each frequency band, scatters part of it diffusely and reflects the rest like a mirror, and the air
/// absorbs the highs along the way. Every path that reaches the listener is recorded with its arrival time, per-band energy and the direction
/// it comes from. The result is a real impulse response for this source and this listener in this room:
///
///  - the early reflections are individual arrivals, each with its own delay, colour and direction (first-order ambisonics), so a wall to the
///    left really does return an echo from the left, later than the direct sound by exactly the extra path;
///  - the late field is the measured energy-time curve of the room, rendered as band-limited noise, so a carpeted room's highs die first and a
///    concrete hall rings in every band, and the decay is the room's own, not a parameter;
///  - the response changes as source and listener move, because the paths do.
///
/// `RoomImpulseResponse::parameters` reports what the room measured (RT60 per band, EDT, clarity C80, definition D50), which is how the
/// solver is checked against Sabine/Eyring in the tests and how a game can show a room's character. Render the response with
/// `make_impulse_reverb_effect` on a reverb bus, or with `PhysicalReverb`, which keeps it current as the listener moves.
///
/// Limits: geometric acoustics, so wavelengths longer than the voxel size (low frequencies around small features) are not modelled — diffraction
/// is only approximated elsewhere; sound that passes through a wall leaves the room instead of reaching the next one; surfaces are locally
/// reacting with real-valued reflection. These are the same simplifications every game-grade room simulator makes.
namespace SFT::Audio {

    enum class ReverbOutput : u8 {
        Mono,                 ///< omnidirectional pressure only
        FirstOrderAmbisonic,  ///< 4 channels, ACN order (W, Y, Z, X), SN3D: decodable to any speaker layout or to headphones
    };

    struct ReverbSolverSettings {
        /// Rays traced from the source. Noise in the late field falls with the square root of this; 5000 is a good draft, 20000 a clean room.
        u32 rays = 8000;
        /// Bounces a ray may make before it is dropped: only a safety limit (a ray trapped in a corner), the path length is bounded by
        /// `max_seconds`. Too low a value drains the late field of a reflective room.
        u32 max_bounces = 4096;
        /// Length of the response and the longest path traced.
        f32 max_seconds = 3.0f;
        u32 sample_rate = 48000;
        /// The listener is a sphere this big (meters); paths closer than that count as at its surface.
        f32 receiver_radius = 0.4f;
        f32 speed_of_sound = 343.0f;
        /// A ray is dropped once it carries less than this fraction of its starting energy in every band.
        f32 min_energy = 1e-7f;
        /// Reflections arriving before this are kept as individual impulses; later energy is rendered from the energy-time curve.
        f32 early_seconds = 0.08f;
        /// Put the direct sound in the response (when the listener can see the source). Leave off when the mixer plays the direct path with its
        /// own occlusion, distance and Doppler, which is the engine's arrangement.
        bool include_direct = false;
        /// Absorption of air per band in dB per meter (20 C, 50% humidity: the lows are nearly free, the highs cost). Zero turns it off.
        std::array<f32, acoustic_bands> air_absorption_db_per_meter{0.0005f, 0.012f, 0.12f};
        ReverbOutput output = ReverbOutput::FirstOrderAmbisonic;
        /// Seeds the random rays: the same scene and seed give the same response.
        u32 seed = 1;
        /// Worker threads (0: all but a couple of the cores).
        u32 threads = 0;
        /// Loudness of the response relative to a pressure of 1 at 1 m from the source.
        f32 gain = 1.0f;
    };

    /// What the room measured, from the energy-time curve (Schroeder backward integration), in the ISO 3382 sense.
    struct RoomAcousticParameters {
        /// Reverberation time per band (T20 extrapolated to 60 dB), 0 when the response ends before it falls far enough to tell.
        std::array<f32, acoustic_bands> rt60{0.0f, 0.0f, 0.0f};
        f32 rt60_broadband = 0.0f;
        /// Early decay time (the first 10 dB, extrapolated), which is what the ear tracks in running speech and music.
        f32 early_decay_time = 0.0f;
        /// Clarity: early (first 80 ms) to late energy in dB; positive sounds clear, negative sounds washed out.
        f32 clarity_c80 = 0.0f;
        /// Definition: the fraction of the energy that arrives within 50 ms of the first arrival.
        f32 definition_d50 = 0.0f;
        /// Total reverberant energy at the listener relative to the direct sound at 1 m.
        f32 total_energy = 0.0f;
        /// Mean time between bounces, the room's mean free path over the speed of sound.
        f32 mean_bounce_interval = 0.0f;
    };

    struct ReverbArrival {
        f32 seconds = 0.0f;
        std::array<f32, acoustic_bands> energy{0.0f, 0.0f, 0.0f}; ///< pressure squared per band, relative to the direct sound at 1 m
        glm::vec3 direction{0.0f, 0.0f, 1.0f};                     ///< unit vector from the listener toward where the sound comes from
    };

    struct RoomImpulseResponse {
        /// The response: 1 channel (mono) or 4 (W, Y, Z, X ambisonics), at `sample_rate`. Null when nothing reached the listener.
        std::shared_ptr<SampleBuffer> impulse;
        RoomAcousticParameters parameters;
        /// The early arrivals (before `early_seconds`) as traced.
        std::vector<ReverbArrival> early;
        /// Energy per millisecond per band over the whole response.
        std::array<std::vector<f32>, acoustic_bands> energy_time;
        u64 rays_traced = 0;
        u64 paths_to_listener = 0; ///< arrivals recorded (diffuse next-event connections and specular hits)
        f64 solve_seconds = 0.0;
        bool direct_visible = false;
        f32 direct_distance = 0.0f;
    };

    /// Traces a scene for room impulse responses. Safe to call from any thread, concurrently, while the scene stays alive.
    class ReverbSolver {
      public:
        ReverbSolver(std::shared_ptr<const AudioRayScene> scene, std::shared_ptr<const AcousticMaterialTable> materials);

        [[nodiscard]] RoomImpulseResponse solve(const glm::vec3 &source, const glm::vec3 &listener, const ReverbSolverSettings &settings = {}) const;

      private:
        std::shared_ptr<const AudioRayScene> scene_;
        std::shared_ptr<const AcousticMaterialTable> materials_;
    };

    /// Decodes a first-order ambisonic response (W, Y, Z, X) to the channels of a speaker layout: each speaker hears the field through a virtual
    /// cardioid microphone aimed at it, scaled so a diffuse field has the same power as in the ambisonic response. LFE channels stay silent.
    [[nodiscard]] std::shared_ptr<SampleBuffer> decode_ambisonic_impulse(const SampleBuffer &first_order, const SpeakerLayout &layout);

    /// A reverb effect for a bus whose input is the signal to reverberate (all channels are summed to one) and whose output has one channel per
    /// impulse-response channel (so decode the response to the bus's layout first). Partitioned FFT convolution, with the response swappable at run time:
    /// `set_impulse` may be called from any thread while audio runs, and the new response crossfades in over `fade_ms` without clicks. The effect is
    /// the reverb of a room; a new room (the listener walked through a door) just arrives as a new response.
    class ImpulseReverbEffect : public detail::ParametricEffect {
      public:
        ImpulseReverbEffect();
        ~ImpulseReverbEffect() override;

        [[nodiscard]] ustr name() const override { return "Room reverb"_ustr; }
        void reset() override;
        void process(AudioBuffer &buffer) override;
        [[nodiscard]] u32 latency_frames() const override;
        [[nodiscard]] u32 tail_frames() const override;
        void meters(std::vector<Property> &out) const override;

        /// Installs a new response (any sample rate; resampled and transformed on the calling thread, never on the audio thread). Thread safe.
        void set_impulse(std::shared_ptr<const SampleBuffer> impulse);
        [[nodiscard]] std::shared_ptr<const SampleBuffer> impulse() const;

        /// What a controller keeps to feed the effect after the engine took ownership: it shares the effect's state, so it stays valid
        /// (and harmless) even when the engine has destroyed the effect.
        struct State;
        [[nodiscard]] std::shared_ptr<State> state() const noexcept { return state_; }
        explicit ImpulseReverbEffect(std::shared_ptr<State> state);
        static void set_impulse(State &state, std::shared_ptr<const SampleBuffer> impulse);

      protected:
        void on_prepare() override;

      private:
        struct Audio;
        void run_block(f32 fade_blocks);
        std::shared_ptr<State> state_;
        std::unique_ptr<Audio> audio_;
    };

    [[nodiscard]] std::unique_ptr<ImpulseReverbEffect> make_impulse_reverb_effect(std::shared_ptr<const SampleBuffer> impulse = nullptr);
    [[nodiscard]] std::span<const ParameterInfo> impulse_reverb_parameters();

    class AudioEngine;

    struct PhysicalReverbSettings {
        ReverbSolverSettings solver;
        /// The listener may move this far (meters) before the room is solved again.
        f32 listener_distance = 1.5f;
        /// Where the reverberated sound is assumed to be relative to the listener when the response is solved. Late reverberation is nearly the
        /// same everywhere in a room, so one shared response serves every source: it is solved for a source this far in front of the listener
        /// (a person speaking in the room), and the mixer's per-source reverb send scales it by how reverberant each source is.
        f32 source_offset = 2.0f;
        /// Solve at most this often (seconds), however fast the listener moves.
        f32 min_interval_seconds = 0.5f;
        /// Crossfade time when a new response replaces the current one.
        f32 fade_ms = 250.0f;
    };

    /// Keeps a reverb bus tuned to the room the listener is in: it solves the room off the audio thread whenever the listener has moved far enough,
    /// and swaps the response in. Create the bus with `AudioEngine::add_bus` and hand it the effect; call `update` every frame from the game thread.
    ///
    ///     auto reverb = std::make_unique<PhysicalReverb>(scene, materials, settings);
    ///     engine.add_effect(bus, reverb->effect());           // the engine owns the effect; `reverb` keeps feeding it
    ///     ...
    ///     reverb->update(listener_position);
    class PhysicalReverb {
      public:
        PhysicalReverb(std::shared_ptr<const AudioRayScene> scene, std::shared_ptr<const AcousticMaterialTable> materials, const PhysicalReverbSettings &settings,
                       const SpeakerLayout &bus_layout);
        ~PhysicalReverb();
        PhysicalReverb(const PhysicalReverb &) = delete;
        PhysicalReverb &operator=(const PhysicalReverb &) = delete;

        /// The effect to put on the reverb bus (`AudioEngine::add_effect`); the engine owns it, and this object keeps feeding it through shared
        /// state, so either may be destroyed first.
        [[nodiscard]] std::unique_ptr<AudioEffect> effect();

        /// Call regularly from the game thread: starts a solve when the listener has moved or the scene changed, installs finished ones.
        void update(const glm::vec3 &listener);
        /// Replaces the geometry (the level changed); the room is solved again at the next update.
        void set_scene(std::shared_ptr<const AudioRayScene> scene);
        /// Makes this reverb the response of one particular sound source: the room is solved from `source` (not from a point near the listener) and
        /// again whenever the source or the listener has moved far enough. One reverb per important source, each on its own bus the source sends to,
        /// gives every one of them the early reflections and tail of its own position (a footstep in the next room rings differently from one at your
        /// feet); the cost is one convolution per source. `std::nullopt` goes back to the shared, listener-centred response.
        void set_source(const std::optional<glm::vec3> &source);
        /// Blocks until the running solve (if any) has been installed.
        void wait();

        /// The room parameters of the response currently playing.
        [[nodiscard]] RoomAcousticParameters parameters() const;
        [[nodiscard]] u64 solves() const noexcept { return solves_.load(std::memory_order_relaxed); }
        [[nodiscard]] bool solving() const noexcept { return solving_.load(std::memory_order_acquire); }

      private:
        struct Shared;
        std::shared_ptr<Shared> shared_;
        std::unique_ptr<ImpulseReverbEffect> pending_effect_; // handed out by `effect()`
        PhysicalReverbSettings settings_;
        SpeakerLayout layout_;
        std::shared_ptr<const AudioRayScene> scene_;
        std::shared_ptr<const AcousticMaterialTable> materials_;
        glm::vec3 solved_at_{0.0f};
        glm::vec3 solved_source_{0.0f};
        std::optional<glm::vec3> fixed_source_;
        bool have_solved_ = false;
        bool scene_dirty_ = true;
        std::atomic<u64> solves_{0};
        std::atomic<bool> solving_{false};
        std::jthread worker_;
        std::chrono::steady_clock::time_point last_start_{};
    };

} // namespace SFT::Audio
