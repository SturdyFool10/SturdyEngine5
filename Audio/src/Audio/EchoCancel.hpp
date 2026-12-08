#pragma once

#include <Audio/EffectBase.hpp>

#include <memory>
#include <span>

/// Acoustic echo cancellation for calls: the far end's voice comes out of the speakers, the microphone hears it again, and the
/// far end would hear itself. This effect sits on the microphone signal and takes the far-end signal (what the speakers play) as
/// its sidechain; it learns the room's echo path with a partitioned-block frequency-domain adaptive filter (the MDF algorithm:
/// per-bin normalised LMS over `tail` milliseconds of impulse response) and subtracts the echo it predicts.
///
///  - Wire it with a graph (`connect(far_end, 1, canceller)`) or `set_sidechain` on a bus effect or a hand-run effect.
///  - Without a sidechain it passes the microphone through unchanged.
///  - `tail` (how long an echo path it can model; 16..500 ms) is read when the effect is prepared; the other parameters are live.
///  - Adaptation freezes while the near end talks over the far end (a Geigel detector: the microphone is louder than the far
///    end could explain), so the talker is not learned away.
///  - Latency is one block (2.7 ms at 48 kHz); the far end's signal is expected to be what the speakers actually play.
///  - It removes the linear echo only. Pair it with `NoiseReduction` or a gate if a residual remains on cheap hardware.
namespace SFT::Audio {

    [[nodiscard]] std::unique_ptr<AudioEffect> make_echo_canceller();
    [[nodiscard]] std::span<const ParameterInfo> echo_canceller_parameters();

} // namespace SFT::Audio
