#pragma once

#include <Audio/Fft.hpp>

#include <Foundation/Foundation.hpp>

#include <array>
#include <memory>
#include <optional>
#include <span>
#include <utility>
#include <vector>

/// Signal analysis for audio editors, visualizers and audio-reactive games, built on one fast FFT. Everything here is plain functions and small
/// value types over spans of samples (mono; mix or pick a channel first), pure CPU, no allocation in the per-frame calls that say so, and
/// thread-safe unless a class says otherwise.
///
///  - `RealFft`: a real FFT of *any* length (powers of two take the fast radix-2 path, other lengths use Bluestein's chirp-z algorithm in
///    O(n log n)), so a 44100-sample second or a 1000-sample frame needs no padding.
///  - Windows (`make_window`), the short-time Fourier transform with exact overlap-add resynthesis (`Stft`), and spectrograms.
///  - Spectral features (centroid, spread, rolloff, flatness, flux, crest, slope), mel filterbanks and mel spectrograms, MFCCs, chromagrams,
///    third-octave levels, spectral peaks with sub-bin frequency, Welch power spectra.
///  - Time-domain tools by FFT: autocorrelation, cross-correlation, convolution, GCC-PHAT time-delay estimation, the analytic-signal envelope,
///    the DCT.
///  - Musical analysis: YIN pitch tracking, onset detection, tempo estimation and beat tracking.
///  - `StreamingSpectrum`, the engine of a live visualizer: push audio as it arrives, read smoothed log-spaced bars with peak hold.
namespace SFT::Audio {

    // ---- the FFT ----------------------------------------------------------------------------------------------------------------------

    /// A real FFT of any size >= 2. Not thread safe (it owns scratch memory); give each thread its own, they are cheap to make once per size.
    class RealFft {
      public:
        explicit RealFft(u32 size);

        [[nodiscard]] u32 size() const noexcept { return size_; }
        /// Number of frequency bins, `size / 2 + 1`.
        [[nodiscard]] u32 bins() const noexcept { return size_ / 2 + 1; }

        /// `size()` samples to `bins()` complex values, unscaled (a sine of amplitude A at a bin gives magnitude A * size / 2).
        void forward(const f32 *input, f32 *re, f32 *im);
        /// The inverse: `bins()` values (Hermitian-completed) to `size()` samples, scaled so `inverse(forward(x)) == x`. Inputs are not modified.
        void inverse(const f32 *re, const f32 *im, f32 *output);

      private:
        void bluestein(f32 *re, f32 *im); // in place complex DFT of length size_
        u32 size_;
        bool radix2_ = false;
        std::unique_ptr<Fft> fast_;                // size_ for powers of two, else the chirp-z convolution size
        std::vector<f32> chirp_re_, chirp_im_;     // exp(-i pi n^2 / N)
        std::vector<f32> kernel_re_, kernel_im_;   // FFT of the conjugate chirp, padded to the convolution size
        std::vector<f32> work_re_, work_im_, work2_re_, work2_im_, scratch_;
    };

    // ---- windows -----------------------------------------------------------------------------------------------------------------------

    enum class WindowType : u8 {
        Rectangular, Hann, Hamming, Blackman, BlackmanHarris, Nuttall, FlatTop, Kaiser, Gaussian, Tukey, Sine,
    };

    /// A window of `size` points. `periodic` windows (the default) are the right ones for spectral analysis and overlap-add; symmetric ones
    /// (periodic = false) for filter design. `parameter`: Kaiser's beta (default 8.6), the Gaussian's sigma as a fraction of the half width
    /// (default 0.4), Tukey's taper fraction (default 0.5); ignored by the others.
    [[nodiscard]] std::vector<f32> make_window(WindowType type, u32 size, bool periodic = true, f32 parameter = 0.0f);

    struct WindowProperties {
        f32 coherent_gain = 1.0f;      ///< mean of the window: the amplitude a windowed sine reads at its bin
        f32 power_gain = 1.0f;         ///< mean of the squares
        f32 noise_bandwidth_bins = 1.0f; ///< equivalent noise bandwidth in bins
    };
    [[nodiscard]] WindowProperties window_properties(std::span<const f32> window);

    // ---- spectrograms ------------------------------------------------------------------------------------------------------------------------

    /// Frames of spectra: `data[frame * bins + bin]`.
    struct SpectrumFrames {
        u32 bins = 0;
        u32 frames = 0;
        u32 fft_size = 0;
        u32 hop = 0;
        u32 sample_rate = 0;
        std::vector<f32> data;

        [[nodiscard]] f32 at(u32 frame, u32 bin) const noexcept { return data[static_cast<usize>(frame) * bins + bin]; }
        [[nodiscard]] std::span<const f32> frame(u32 index) const noexcept { return {data.data() + static_cast<usize>(index) * bins, bins}; }
        /// Frequency of a bin (for spectra of an FFT; mel and chroma spectrograms use their own axes).
        [[nodiscard]] f32 bin_frequency(u32 bin) const noexcept { return static_cast<f32>(bin) * static_cast<f32>(sample_rate) / static_cast<f32>(fft_size); }
        /// Time (seconds) of the center of a frame.
        [[nodiscard]] f64 frame_time(u32 index) const noexcept { return static_cast<f64>(index) * hop / std::max(sample_rate, 1u); }
    };

    struct ComplexSpectrumFrames {
        u32 bins = 0;
        u32 frames = 0;
        u32 fft_size = 0;
        u32 hop = 0;
        u32 window_size = 0;
        u32 sample_rate = 0;
        std::vector<f32> re, im; ///< [frame][bin]
    };

    struct StftSettings {
        u32 window_size = 2048;
        u32 hop = 512;
        /// FFT length; 0 uses `window_size`. A larger value zero-pads each frame (finer frequency interpolation); any length is allowed.
        u32 fft_size = 0;
        WindowType window = WindowType::Hann;
        f32 window_parameter = 0.0f;
        /// Pad the signal by half a window on both sides so frame `i` is centred on sample `i * hop`.
        bool center = true;
    };

    /// The short-time Fourier transform and its inverse. With a window and hop that overlap-add to a constant (Hann at hop <= window/4, for one)
    /// `synthesize(analyze(x))` returns `x` to float precision.
    class Stft {
      public:
        explicit Stft(const StftSettings &settings = {});
        [[nodiscard]] const StftSettings &settings() const noexcept { return settings_; }
        [[nodiscard]] u32 frame_count(usize samples) const noexcept;

        [[nodiscard]] ComplexSpectrumFrames analyze(std::span<const f32> signal, u32 sample_rate = 48000);
        /// Magnitudes scaled so a full-scale sine reads about 1 at its bin.
        [[nodiscard]] SpectrumFrames magnitude(std::span<const f32> signal, u32 sample_rate = 48000);
        /// Overlap-adds the frames back into `length` samples (windowed, normalised by the window's summed squares).
        [[nodiscard]] std::vector<f32> synthesize(const ComplexSpectrumFrames &spectrogram, usize length);

      private:
        StftSettings settings_;
        RealFft fft_;
        std::vector<f32> window_;
    };

    /// Magnitudes to decibels in place (20 log10), floored at `floor_db`.
    void to_decibels(std::span<f32> magnitudes, f32 floor_db = -120.0f);
    /// Power spectrum (magnitude squared) in place.
    void to_power(std::span<f32> magnitudes);

    // ---- features ------------------------------------------------------------------------------------------------------------------------

    struct SpectralFeatures {
        f32 centroid_hz = 0.0f;   ///< the spectrum's centre of mass: brightness
        f32 spread_hz = 0.0f;     ///< its standard deviation around the centroid
        f32 rolloff_hz = 0.0f;    ///< below which `rolloff_fraction` of the energy lies
        f32 flatness = 0.0f;      ///< geometric over arithmetic mean: 1 for noise, near 0 for a pure tone
        f32 flux = 0.0f;          ///< positive change from the previous frame (0 without one)
        f32 crest = 0.0f;         ///< peak over mean: how tonal
        f32 slope = 0.0f;         ///< linear fit of magnitude against frequency (per Hz)
        f32 energy = 0.0f;        ///< sum of squared magnitudes
    };

    /// Features of one magnitude spectrum (`fft_size / 2 + 1` bins).
    [[nodiscard]] SpectralFeatures spectral_features(std::span<const f32> magnitudes, u32 fft_size, u32 sample_rate, std::span<const f32> previous = {}, f32 rolloff_fraction = 0.85f);

    /// Triangular filters spaced evenly on the mel scale, each normalised to unit area (Slaney).
    class MelFilterbank {
      public:
        MelFilterbank(u32 bands, u32 fft_size, u32 sample_rate, f32 low_hz = 0.0f, f32 high_hz = 0.0f);
        [[nodiscard]] u32 bands() const noexcept { return bands_; }
        [[nodiscard]] f32 center_hz(u32 band) const noexcept { return centers_[band]; }
        /// One spectrum (`fft_size / 2 + 1` powers) to `bands()` energies.
        void apply(std::span<const f32> power, std::span<f32> out) const;
        [[nodiscard]] static f32 hz_to_mel(f32 hz) noexcept;
        [[nodiscard]] static f32 mel_to_hz(f32 mel) noexcept;

      private:
        u32 bands_;
        std::vector<f32> centers_;
        struct Filter {
            u32 first = 0;
            std::vector<f32> weights;
        };
        std::vector<Filter> filters_;
    };

    /// The mel spectrogram (power, then log-compressed with `to_decibels` if you want) of a magnitude spectrogram.
    [[nodiscard]] SpectrumFrames mel_spectrogram(const SpectrumFrames &magnitudes, u32 bands = 64, f32 low_hz = 0.0f, f32 high_hz = 0.0f);
    /// Mel-frequency cepstral coefficients: the orthonormal DCT-II of each frame of a log mel spectrogram (in decibels).
    [[nodiscard]] SpectrumFrames mfcc(const SpectrumFrames &log_mel, u32 coefficients = 13);
    /// Energy per pitch class (C, C#, ... B) per frame, each frame normalised to a peak of 1.
    [[nodiscard]] SpectrumFrames chromagram(const SpectrumFrames &magnitudes, f32 low_hz = 55.0f, f32 high_hz = 5000.0f);

    struct BandLevel {
        f32 center_hz = 0.0f;
        f32 low_hz = 0.0f;
        f32 high_hz = 0.0f;
        f32 level_db = -120.0f;
    };
    /// Fractional-octave band levels of a magnitude spectrum (3 = third-octave, centred on 1 kHz, 2^(1/3) apart), dB relative to full scale.
    [[nodiscard]] std::vector<BandLevel> octave_bands(std::span<const f32> magnitudes, u32 fft_size, u32 sample_rate, u32 bands_per_octave = 3, f32 low_hz = 25.0f, f32 high_hz = 20000.0f);

    struct SpectralPeak {
        f32 frequency_hz = 0.0f;  ///< interpolated between bins (parabola through the log magnitudes)
        f32 magnitude = 0.0f;
    };
    /// The strongest local maxima, strongest first.
    [[nodiscard]] std::vector<SpectralPeak> find_spectral_peaks(std::span<const f32> magnitudes, u32 fft_size, u32 sample_rate, u32 max_peaks = 16, f32 min_magnitude = 1e-4f);

    struct PowerSpectrum {
        std::vector<f32> frequencies; ///< Hz
        std::vector<f32> density;     ///< power per Hz
    };
    /// Welch's averaged periodogram: the power spectral density of a long signal with the variance of a single FFT averaged away.
    [[nodiscard]] PowerSpectrum welch_psd(std::span<const f32> signal, u32 sample_rate, u32 segment = 2048, f32 overlap = 0.5f, WindowType window = WindowType::Hann);

    // ---- time-domain tools by FFT ---------------------------------------------------------------------------------------------------------------

    /// Autocorrelation at lags 0..max_lag (0: all), normalised so lag 0 is 1 when `normalize`.
    [[nodiscard]] std::vector<f32> autocorrelation(std::span<const f32> signal, usize max_lag = 0, bool normalize = true);
    /// Full cross-correlation `c[k] = sum a[n] b[n + k - (a.size() - 1)]`: `a.size() + b.size() - 1` lags, the zero lag at index `a.size() - 1`.
    [[nodiscard]] std::vector<f32> cross_correlation(std::span<const f32> a, std::span<const f32> b);
    /// Linear convolution by FFT.
    [[nodiscard]] std::vector<f32> fast_convolve(std::span<const f32> a, std::span<const f32> b);

    struct TimeDelay {
        f64 seconds = 0.0;   ///< how much later `b` is than `a` (negative: earlier)
        f32 peak = 0.0f;     ///< height of the correlation peak, 0..1 (1: a clean delayed copy)
    };
    /// Generalised cross-correlation with phase transform: the delay between two recordings of the same sound (microphone arrays, echo and latency
    /// measurement), robust to reverberation and to differences in level and tone. `max_delay_seconds` limits the search (0: all).
    [[nodiscard]] TimeDelay estimate_delay_gcc_phat(std::span<const f32> a, std::span<const f32> b, u32 sample_rate, f64 max_delay_seconds = 0.0);

    /// The envelope of a signal: the magnitude of its analytic signal (Hilbert transform), by FFT.
    [[nodiscard]] std::vector<f32> analytic_envelope(std::span<const f32> signal);
    /// Real cepstrum (inverse FFT of the log magnitude spectrum): peaks at the pitch period and the vocal-tract shape low down.
    [[nodiscard]] std::vector<f32> real_cepstrum(std::span<const f32> signal);
    /// Orthonormal DCT-II and its inverse (DCT-III), any length.
    [[nodiscard]] std::vector<f32> dct2(std::span<const f32> signal);
    [[nodiscard]] std::vector<f32> idct2(std::span<const f32> coefficients);

    // ---- pitch, onsets, tempo, beats ---------------------------------------------------------------------------------------------------------------

    struct PitchEstimate {
        f32 frequency_hz = 0.0f; ///< 0 when the frame has no clear pitch
        f32 confidence = 0.0f;   ///< 0..1
    };
    /// YIN: the fundamental frequency of one frame (a few periods of the lowest pitch wanted; 2048 samples at 44.1 kHz covers 50 Hz).
    [[nodiscard]] PitchEstimate estimate_pitch(std::span<const f32> frame, u32 sample_rate, f32 min_hz = 50.0f, f32 max_hz = 1500.0f, f32 threshold = 0.15f);

    struct PitchFrame {
        f64 seconds = 0.0;
        f32 frequency_hz = 0.0f;
        f32 confidence = 0.0f;
    };
    [[nodiscard]] std::vector<PitchFrame> track_pitch(std::span<const f32> signal, u32 sample_rate, u32 window = 2048, u32 hop = 512, f32 min_hz = 50.0f, f32 max_hz = 1500.0f, f32 threshold = 0.15f);

    /// MIDI note number (fractional) of a frequency, A4 = 440 Hz = 69, and back.
    [[nodiscard]] f32 frequency_to_midi(f32 hz) noexcept;
    [[nodiscard]] f32 midi_to_frequency(f32 note) noexcept;

    struct OnsetSettings {
        u32 fft_size = 1024;
        u32 hop = 256;
        /// How far above the local average the novelty must rise to count (in units of the novelty's standard deviation).
        f32 sensitivity = 0.6f;
        /// Onsets closer than this are merged into the stronger one.
        f32 min_gap_seconds = 0.03f;
        /// Window of the adaptive threshold.
        f32 average_seconds = 0.2f;
    };

    /// The novelty curve of a signal, one value per hop: positive change of the log-compressed spectrum (spectral flux), the raw material of onset
    /// and beat detection. `hop_seconds` receives the spacing.
    [[nodiscard]] std::vector<f32> onset_strength(std::span<const f32> signal, u32 sample_rate, const OnsetSettings &settings = {}, f64 *hop_seconds = nullptr);
    /// Times (seconds) of note and drum onsets.
    [[nodiscard]] std::vector<f64> detect_onsets(std::span<const f32> signal, u32 sample_rate, const OnsetSettings &settings = {});

    struct TempoEstimate {
        f64 bpm = 0.0;
        f32 confidence = 0.0f; ///< 0..1: how much of the novelty's periodicity sits at this tempo
    };
    /// Tempo from a novelty curve (autocorrelation weighted by a prior favouring 120 bpm), searched between `min_bpm` and `max_bpm`.
    [[nodiscard]] TempoEstimate estimate_tempo(std::span<const f32> novelty, f64 hop_seconds, f64 min_bpm = 60.0, f64 max_bpm = 200.0);
    /// Beat times by dynamic programming (Ellis 2007): the beat sequence that sits on strong novelty while keeping to the tempo.
    [[nodiscard]] std::vector<f64> track_beats(std::span<const f32> novelty, f64 hop_seconds, f64 bpm, f32 tightness = 100.0f);

    // ---- a live visualizer ----------------------------------------------------------------------------------------------------------------------------

    struct StreamingSpectrumSettings {
        u32 fft_size = 2048;
        u32 hop = 512;
        u32 sample_rate = 48000;
        WindowType window = WindowType::Hann;
        /// Smoothing of the bars: how fast they rise and fall (seconds to cover 63% of the gap).
        f32 attack_seconds = 0.02f;
        f32 release_seconds = 0.25f;
        /// How long a peak marker holds before it falls.
        f32 peak_hold_seconds = 0.8f;
    };

    /// Feed it audio as it arrives (any block size); it analyses every `hop` samples. Read `bars` once per video frame.
    class StreamingSpectrum {
      public:
        explicit StreamingSpectrum(const StreamingSpectrumSettings &settings = {});
        /// Adds mono samples; returns how many new spectra were computed.
        u32 push(std::span<const f32> samples);
        /// The latest magnitude spectrum (`fft_size / 2 + 1` bins; a full-scale sine reads about 1).
        [[nodiscard]] std::span<const f32> magnitudes() const noexcept { return magnitudes_; }
        /// `count` log-spaced bars between `low_hz` and `high_hz`, each 0..1 on a decibel scale from `floor_db` to 0, smoothed with attack and
        /// release; `peaks` (same size) receives the held peak markers.
        void bars(u32 count, std::vector<f32> &levels, std::vector<f32> &peaks, f32 low_hz = 40.0f, f32 high_hz = 16000.0f, f32 floor_db = -80.0f);
        [[nodiscard]] SpectralFeatures features() const;

      private:
        StreamingSpectrumSettings settings_;
        RealFft fft_;
        std::vector<f32> window_, ring_, frame_, re_, im_, magnitudes_, previous_;
        std::vector<f32> bar_levels_, bar_peaks_, peak_age_;
        usize written_ = 0;
        u32 since_ = 0;
        f64 pending_seconds_ = 0.0; // audio analysed since `bars` was last read: the smoothing's time step
    };

} // namespace SFT::Audio
