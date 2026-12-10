// The analysis toolkit (Spectral.hpp) against known signals: the FFT at awkward lengths against a direct DFT, windows, STFT resynthesis, spectral
// features, mel/chroma, correlation and time-delay estimation, pitch, onsets, tempo, beats, and the streaming visualizer.

#include <Audio/Spectral.hpp>

#include <cmath>
#include <iostream>
#include <numbers>
#include <random>
#include <string>

using namespace SFT::Audio;
using SFT::f32;
using SFT::f64;
using SFT::u32;
using SFT::usize;

namespace {
    int failures = 0;
    void check(bool ok, const std::string &what) {
        if (!ok) {
            std::cerr << "FAILED: " << what << '\n';
            ++failures;
        }
    }
    bool near(double a, double b, double tolerance) { return std::fabs(a - b) <= tolerance; }

    std::vector<f32> sine(f32 hz, f32 amplitude, u32 rate, usize frames, f32 phase = 0.0f) {
        std::vector<f32> s(frames);
        for (usize i = 0; i < frames; ++i) s[i] = amplitude * static_cast<f32>(std::sin(2.0 * std::numbers::pi * hz * static_cast<double>(i) / rate + phase));
        return s;
    }
    std::vector<f32> noise(usize frames, u32 seed, f32 sigma = 1.0f) {
        std::mt19937 rng(seed);
        std::normal_distribution<f32> n(0.0f, sigma);
        std::vector<f32> s(frames);
        for (f32 &v : s) v = n(rng);
        return s;
    }
} // namespace

int main() {
    constexpr u32 kRate = 48000;

    // ---- the FFT at any length ------------------------------------------------------------------------------------------------------
    for (const u32 n : {2u, 3u, 5u, 7u, 12u, 100u, 441u, 1000u, 1024u, 4096u, 4410u}) {
        RealFft fft(n);
        const std::vector<f32> x = noise(n, 100 + n);
        std::vector<f32> re(fft.bins()), im(fft.bins());
        fft.forward(x.data(), re.data(), im.data());
        double worst = 0.0, scale = 0.0;
        for (u32 k = 0; k < fft.bins(); ++k) {
            double sr = 0.0, si = 0.0;
            for (u32 t = 0; t < n; ++t) {
                const double angle = -2.0 * std::numbers::pi * static_cast<double>(k) * t / n;
                sr += x[t] * std::cos(angle);
                si += x[t] * std::sin(angle);
            }
            worst = std::max({worst, std::fabs(sr - re[k]), std::fabs(si - im[k])});
            scale = std::max(scale, std::hypot(sr, si));
        }
        check(worst < 2e-4 * std::max(scale, 1.0) + 1e-4, "RealFft of length " + std::to_string(n) + " matches the DFT (worst " + std::to_string(worst) + ")");
        std::vector<f32> back(n);
        fft.inverse(re.data(), im.data(), back.data());
        double roundtrip = 0.0;
        for (u32 t = 0; t < n; ++t) roundtrip = std::max(roundtrip, static_cast<double>(std::fabs(back[t] - x[t])));
        check(roundtrip < 1e-4, "and the inverse restores it (length " + std::to_string(n) + ", error " + std::to_string(roundtrip) + ")");
    }

    // ---- windows ----------------------------------------------------------------------------------------------------------------------
    {
        const auto hann = make_window(WindowType::Hann, 1024);
        const WindowProperties p = window_properties(hann);
        check(near(p.coherent_gain, 0.5, 1e-3) && near(p.noise_bandwidth_bins, 1.5, 0.01), "the Hann window has coherent gain 0.5 and a noise bandwidth of 1.5 bins");
        double worst = 0.0;
        for (u32 n = 0; n < 256; ++n) {
            double sum = 0.0;
            for (u32 shift = 0; shift < 4; ++shift) sum += hann[(n + shift * 256) % 1024];
            worst = std::max(worst, std::fabs(sum - 2.0));
        }
        check(worst < 1e-5, "periodic Hann at a quarter hop overlap-adds to a constant");
        const auto symmetric = make_window(WindowType::Blackman, 129, false);
        bool mirrored = true;
        for (u32 i = 0; i < 129; ++i) mirrored = mirrored && near(symmetric[i], symmetric[128 - i], 1e-6);
        check(mirrored && near(symmetric[64], 1.0, 1e-5), "a symmetric window mirrors and peaks at one");
        const auto kaiser = make_window(WindowType::Kaiser, 256, false, 10.0f);
        check(kaiser[0] < 0.01f && near(kaiser[127], 1.0, 0.01), "a Kaiser window tapers to nearly zero at the ends");
        for (const WindowType t : {WindowType::Rectangular, WindowType::Hamming, WindowType::BlackmanHarris, WindowType::Nuttall, WindowType::FlatTop, WindowType::Gaussian, WindowType::Tukey, WindowType::Sine}) {
            const auto w = make_window(t, 64);
            check(w.size() == 64 && std::isfinite(w[10]), "every window type builds");
        }
    }

    // ---- STFT and the spectrum's peaks -----------------------------------------------------------------------------------------------------
    {
        Stft stft({.window_size = 4096, .hop = 1024});
        const auto tone = sine(1000.0f, 0.8f, kRate, kRate);
        const SpectrumFrames s = stft.magnitude(tone, kRate);
        const u32 frame = s.frames / 2;
        const auto spectrum = s.frame(frame);
        u32 peak_bin = 0;
        for (u32 k = 0; k < s.bins; ++k) {
            if (spectrum[k] > spectrum[peak_bin]) peak_bin = k;
        }
        check(near(s.bin_frequency(peak_bin), 1000.0, 12.0), "the STFT peak sits at the tone's frequency");
        check(near(spectrum[peak_bin], 0.8, 0.8 * 0.2), "a sine of 0.8 reads about 0.8 (" + std::to_string(spectrum[peak_bin]) + ") within the window's scalloping");
        const auto peaks = find_spectral_peaks(spectrum, s.fft_size, kRate, 4);
        check(!peaks.empty() && near(peaks[0].frequency_hz, 1000.0, 1.0), "interpolation finds the frequency to within a hertz (" + std::to_string(peaks.empty() ? 0.0f : peaks[0].frequency_hz) + ")");
        const auto odd = sine(1234.5f, 0.5f, kRate, kRate);
        Stft small({.window_size = 2048, .hop = 512});
        const SpectrumFrames o = small.magnitude(odd, kRate);
        const auto odd_peaks = find_spectral_peaks(o.frame(o.frames / 2), o.fft_size, kRate, 1);
        check(!odd_peaks.empty() && near(odd_peaks[0].frequency_hz, 1234.5, 1.5), "an off-bin tone is found too (" + std::to_string(odd_peaks.empty() ? 0.0f : odd_peaks[0].frequency_hz) + ")");

        // Resynthesis: exact for a window and hop that overlap-add flat, at a non-power-of-two FFT size too.
        const auto x = noise(10000, 5);
        for (const auto &settings : {StftSettings{.window_size = 1024, .hop = 256}, StftSettings{.window_size = 1000, .hop = 250, .fft_size = 1000}, StftSettings{.window_size = 512, .hop = 128, .fft_size = 768}}) {
            Stft t(settings);
            const auto round = t.synthesize(t.analyze(x, kRate), x.size());
            double worst = 0.0;
            for (usize i = 0; i < x.size(); ++i) worst = std::max(worst, static_cast<double>(std::fabs(round[i] - x[i])));
            check(worst < 2e-4, "STFT then inverse returns the signal (window " + std::to_string(settings.window_size) + ", fft " + std::to_string(settings.fft_size) + ", error " + std::to_string(worst) + ")");
        }
    }

    // ---- features ------------------------------------------------------------------------------------------------------------------------
    {
        Stft stft({.window_size = 2048, .hop = 1024});
        const SpectrumFrames tone = stft.magnitude(sine(3000.0f, 0.5f, kRate, kRate), kRate);
        const SpectrumFrames hiss = stft.magnitude(noise(kRate, 8, 0.2f), kRate);
        const SpectralFeatures ft = spectral_features(tone.frame(10), tone.fft_size, kRate), fn = spectral_features(hiss.frame(10), hiss.fft_size, kRate);
        check(near(ft.centroid_hz, 3000.0, 150.0) && ft.flatness < 0.1f && ft.crest > 10.0f, "a tone is bright where it is, peaky, not flat (centroid " + std::to_string(ft.centroid_hz) + ")");
        check(fn.flatness > 0.4f && fn.crest < 8.0f && near(fn.centroid_hz, 12000.0, 2500.0), "noise is flat and its centroid is mid-spectrum");
        check(fn.rolloff_hz > 17000.0f && ft.rolloff_hz < 3300.0f, "rolloff separates them");
        const SpectralFeatures flux = spectral_features(tone.frame(11), tone.fft_size, kRate, tone.frame(10));
        check(flux.flux < 0.05f, "a steady tone has no flux");
        const SpectralFeatures burst = spectral_features(hiss.frame(11), hiss.fft_size, kRate, tone.frame(10));
        check(burst.flux > 1.0f, "a change of spectrum has plenty");

        const MelFilterbank bank(40, 2048, kRate, 0.0f, 0.0f);
        check(bank.bands() == 40 && bank.center_hz(0) < bank.center_hz(39) && near(MelFilterbank::mel_to_hz(MelFilterbank::hz_to_mel(1234.0f)), 1234.0, 0.5), "mel filters run low to high and the scale inverts");
        const SpectrumFrames mel = mel_spectrogram(tone, 40);
        const auto row = mel.frame(10);
        u32 loudest = 0;
        for (u32 b = 0; b < 40; ++b) {
            if (row[b] > row[loudest]) loudest = b;
        }
        check(near(bank.center_hz(loudest), 3000.0, 400.0), "a 3 kHz tone lights the mel band near 3 kHz");
        SpectrumFrames log_mel = mel;
        to_decibels(log_mel.data, -100.0f);
        for (f32 &v : log_mel.data) v = 10.0f * std::log10(std::pow(10.0f, v / 20.0f) + 1e-9f); // power dB
        const SpectrumFrames coefficients = mfcc(log_mel, 13);
        check(coefficients.bins == 13 && coefficients.frames == mel.frames && std::isfinite(coefficients.at(5, 3)), "MFCCs come out for every frame");

        // Chroma: A440 is pitch class 9; a C major triad lights C, E and G.
        Stft chroma_stft({.window_size = 8192, .hop = 4096});
        std::vector<f32> a = sine(440.0f, 0.5f, kRate, kRate);
        const SpectrumFrames chroma = chromagram(chroma_stft.magnitude(a, kRate));
        u32 best = 0;
        for (u32 c = 0; c < 12; ++c) {
            if (chroma.at(3, c) > chroma.at(3, best)) best = c;
        }
        check(best == 9, "A440 is pitch class A");
        std::vector<f32> triad = sine(261.63f, 0.3f, kRate, kRate);
        for (const f32 hz : {329.63f, 392.0f}) {
            const auto t = sine(hz, 0.3f, kRate, kRate);
            for (usize i = 0; i < triad.size(); ++i) triad[i] += t[i];
        }
        const SpectrumFrames triad_chroma = chromagram(chroma_stft.magnitude(triad, kRate));
        check(triad_chroma.at(3, 0) > 0.5f && triad_chroma.at(3, 4) > 0.5f && triad_chroma.at(3, 7) > 0.5f && triad_chroma.at(3, 1) < 0.2f, "a C major chord lights C, E and G");

        const auto thirds = octave_bands(tone.frame(10), tone.fft_size, kRate, 3);
        f32 loud = -200.0f, quiet = 200.0f;
        for (const BandLevel &b : thirds) {
            if (near(b.center_hz, 3175.0, 15.0)) loud = b.level_db; // 1 kHz * 2^(5/3)
            if (near(b.center_hz, 500.0, 20.0)) quiet = b.level_db;
        }
        check(loud > -12.0f && quiet < -40.0f, "third-octave bands put the tone in the 3.15 kHz band (" + std::to_string(loud) + " dB, 500 Hz: " + std::to_string(quiet) + ")");

        const auto white = noise(kRate * 4, 3, 0.5f);
        const PowerSpectrum psd = welch_psd(white, kRate, 2048);
        double mean = 0.0;
        for (usize k = 8; k + 8 < psd.density.size(); ++k) mean += psd.density[k];
        mean /= static_cast<double>(psd.density.size() - 16);
        const double expected = 2.0 * 0.25 / kRate;
        check(near(mean / expected, 1.0, 0.05), "Welch's density of white noise is 2 sigma^2 / fs (ratio " + std::to_string(mean / expected) + ")");
    }

    // ---- correlation, convolution, delay -----------------------------------------------------------------------------------------------------
    {
        const auto s = sine(480.0f, 1.0f, kRate, 4800);
        const auto ac = autocorrelation(s, 400);
        usize peak = 60;
        for (usize lag = 60; lag < 160; ++lag) {
            if (ac[lag] > ac[peak]) peak = lag;
        }
        check(near(ac[0], 1.0, 1e-6) && peak == 100, "autocorrelation of a 480 Hz sine peaks at a 100-sample lag");

        const std::vector<f32> a = {1, 2, 3, 4}, b = {0, 1, 0.5f};
        const auto conv = fast_convolve(a, b);
        const std::vector<f32> expected = {0, 1, 2.5f, 4, 5.5f, 2};
        bool same = conv.size() == expected.size();
        for (usize i = 0; same && i < conv.size(); ++i) same = near(conv[i], expected[i], 1e-4);
        check(same, "FFT convolution matches the direct sum");
        const auto big_a = noise(3000, 1), big_b = noise(700, 2);
        const auto big = fast_convolve(big_a, big_b);
        double worst = 0.0;
        for (const usize i : {usize{0}, usize{1}, usize{500}, usize{1500}, usize{3000}, usize{3600}, usize{3698}}) {
            double sum = 0.0;
            for (usize j = 0; j < big_b.size(); ++j) {
                if (i >= j && i - j < big_a.size()) sum += static_cast<double>(big_a[i - j]) * big_b[j];
            }
            worst = std::max(worst, std::fabs(sum - big[i]));
        }
        check(worst < 1e-2, "and for long signals");
        const std::vector<f32> impulse_a = {1, 0, 0}, impulse_b = {0, 0, 1};
        const auto xc = cross_correlation(impulse_a, impulse_b);
        check(xc.size() == 5 && near(xc[4], 1.0, 1e-4), "cross-correlation puts a delay of 2 samples at lag +2 (index " + std::to_string(xc.size()) + ")");

        // A delayed, filtered, noisy copy: GCC-PHAT finds the delay.
        const auto source = noise(kRate, 17, 0.5f);
        const usize delay = 1234;
        std::vector<f32> copy(source.size(), 0.0f);
        for (usize i = 0; i < source.size(); ++i) {
            if (i >= delay) copy[i] += 0.6f * source[i - delay];
            if (i >= delay + 700) copy[i] += 0.3f * source[i - delay - 700]; // an echo
        }
        const auto hiss = noise(copy.size(), 18, 0.05f);
        for (usize i = 0; i < copy.size(); ++i) copy[i] += hiss[i];
        const TimeDelay found = estimate_delay_gcc_phat(source, copy, kRate);
        check(near(found.seconds, static_cast<double>(delay) / kRate, 2e-5) && found.peak > 0.05f, "GCC-PHAT finds a 1234-sample delay through an echo and noise (" + std::to_string(found.seconds * kRate) + " samples)");
        const TimeDelay earlier = estimate_delay_gcc_phat(copy, source, kRate);
        check(near(earlier.seconds, -static_cast<double>(delay) / kRate, 2e-5), "and the sign flips when the signals swap");
        const TimeDelay limited = estimate_delay_gcc_phat(source, copy, kRate, 0.01);
        check(std::fabs(limited.seconds) <= 0.0101, "a delay limit bounds the search");

        // The envelope of an amplitude-modulated carrier is its modulation.
        std::vector<f32> am(kRate / 2);
        for (usize i = 0; i < am.size(); ++i) {
            const double t = static_cast<double>(i) / kRate;
            am[i] = static_cast<f32>((1.0 + 0.5 * std::sin(2.0 * std::numbers::pi * 10.0 * t)) * std::sin(2.0 * std::numbers::pi * 2000.0 * t));
        }
        const auto envelope = analytic_envelope(am);
        double worst_envelope = 0.0;
        for (usize i = 2000; i < am.size() - 2000; ++i) {
            const double t = static_cast<double>(i) / kRate;
            worst_envelope = std::max(worst_envelope, std::fabs(envelope[i] - (1.0 + 0.5 * std::sin(2.0 * std::numbers::pi * 10.0 * t))));
        }
        check(worst_envelope < 0.03, "the analytic envelope follows the modulation (error " + std::to_string(worst_envelope) + ")");

        // The cepstrum of a harmonic tone peaks at its period.
        std::vector<f32> buzz(4096, 0.0f);
        for (u32 h = 1; h <= 20; ++h) {
            const auto part = sine(200.0f * h, 1.0f / h, kRate, 4096);
            for (usize i = 0; i < buzz.size(); ++i) buzz[i] += part[i];
        }
        const auto cepstrum = real_cepstrum(buzz);
        usize best_quefrency = 60;
        for (usize q = 60; q < 600; ++q) {
            if (cepstrum[q] > cepstrum[best_quefrency]) best_quefrency = q;
        }
        check(near(static_cast<double>(best_quefrency), 240.0, 3.0), "the cepstrum peaks at the 240-sample period of a 200 Hz buzz (" + std::to_string(best_quefrency) + ")");
    }

    // ---- the DCT -----------------------------------------------------------------------------------------------------------------------------
    for (const u32 n : {2u, 7u, 16u, 40u}) {
        const auto x = noise(n, 50 + n);
        const auto c = dct2(x);
        double worst = 0.0, energy_x = 0.0, energy_c = 0.0;
        for (u32 k = 0; k < n; ++k) {
            double sum = 0.0;
            for (u32 t = 0; t < n; ++t) sum += x[t] * std::cos(std::numbers::pi * (2.0 * t + 1.0) * k / (2.0 * n));
            sum *= k == 0 ? std::sqrt(1.0 / n) : std::sqrt(2.0 / n);
            worst = std::max(worst, std::fabs(sum - c[k]));
        }
        for (u32 t = 0; t < n; ++t) {
            energy_x += static_cast<double>(x[t]) * x[t];
            energy_c += static_cast<double>(c[t]) * c[t];
        }
        check(worst < 1e-4 && near(energy_x, energy_c, 1e-3 * energy_x), "dct2 matches the definition and preserves energy (n = " + std::to_string(n) + ")");
        const auto back = idct2(c);
        double roundtrip = 0.0;
        for (u32 t = 0; t < n; ++t) roundtrip = std::max(roundtrip, static_cast<double>(std::fabs(back[t] - x[t])));
        check(roundtrip < 1e-4, "idct2 undoes it (n = " + std::to_string(n) + ")");
    }

    // ---- pitch ------------------------------------------------------------------------------------------------------------------------
    {
        const auto a3 = sine(220.0f, 0.5f, 44100, 4096);
        const PitchEstimate p = estimate_pitch(a3, 44100);
        check(near(p.frequency_hz, 220.0, 0.6) && p.confidence > 0.9f, "YIN finds 220 Hz (" + std::to_string(p.frequency_hz) + ")");
        // A sawtooth at 110 Hz has strong harmonics; the pitch is still the fundamental.
        std::vector<f32> saw(4096);
        for (usize i = 0; i < saw.size(); ++i) saw[i] = static_cast<f32>(2.0 * std::fmod(110.0 * static_cast<double>(i) / 44100.0, 1.0) - 1.0);
        const PitchEstimate sp = estimate_pitch(saw, 44100);
        check(near(sp.frequency_hz, 110.0, 0.8), "and the fundamental of a sawtooth (" + std::to_string(sp.frequency_hz) + ")");
        const PitchEstimate none = estimate_pitch(noise(4096, 2), 44100);
        check(none.frequency_hz == 0.0f || none.confidence < 0.7f, "noise has no clear pitch");
        // Two notes in a row, tracked.
        std::vector<f32> melody = sine(220.0f, 0.5f, 44100, 22050);
        const auto second = sine(330.0f, 0.5f, 44100, 22050);
        melody.insert(melody.end(), second.begin(), second.end());
        const auto track = track_pitch(melody, 44100);
        usize first_ok = 0, second_ok = 0, first_total = 0, second_total = 0;
        for (const PitchFrame &f : track) {
            if (f.seconds < 0.45) {
                ++first_total;
                first_ok += near(f.frequency_hz, 220.0, 1.0) ? 1 : 0;
            } else if (f.seconds > 0.55) {
                ++second_total;
                second_ok += near(f.frequency_hz, 330.0, 1.5) ? 1 : 0;
            }
        }
        check(first_total > 20 && first_ok == first_total && second_total > 20 && second_ok == second_total, "a two-note melody is tracked frame by frame");
        check(near(frequency_to_midi(440.0f), 69.0, 1e-4) && near(midi_to_frequency(60.0f), 261.626, 0.01), "MIDI note conversion");
    }

    // ---- onsets, tempo, beats --------------------------------------------------------------------------------------------------------------------
    {
        const f64 period = 60.0 / 128.0;
        const usize frames = static_cast<usize>(20.0 * kRate);
        std::vector<f32> drums(frames, 0.0f);
        const auto hiss = noise(frames, 77, 0.01f);
        std::mt19937 rng(4);
        std::normal_distribution<f32> burst(0.0f, 1.0f);
        std::vector<f64> truth;
        for (f64 t = 0.5; t < 19.5; t += period) {
            truth.push_back(t);
            const usize start = static_cast<usize>(t * kRate);
            for (usize i = 0; i < 3000 && start + i < frames; ++i) drums[start + i] += burst(rng) * 0.8f * std::exp(-static_cast<f32>(i) / 400.0f);
        }
        for (usize i = 0; i < frames; ++i) drums[i] += hiss[i];
        const auto onsets = detect_onsets(drums, kRate);
        usize matched = 0;
        for (const f64 t : truth) {
            for (const f64 o : onsets) {
                if (std::fabs(o - t) < 0.03) {
                    ++matched;
                    break;
                }
            }
        }
        check(matched >= truth.size() - 1 && onsets.size() <= truth.size() + 2, "every drum hit is found once (" + std::to_string(matched) + " of " + std::to_string(truth.size()) + ", " + std::to_string(onsets.size()) + " reported)");
        f64 hop_seconds = 0.0;
        const auto novelty = onset_strength(drums, kRate, {}, &hop_seconds);
        const TempoEstimate tempo = estimate_tempo(novelty, hop_seconds);
        check(near(tempo.bpm, 128.0, 1.5) && tempo.confidence > 0.2f, "the tempo is 128 bpm (" + std::to_string(tempo.bpm) + ", confidence " + std::to_string(tempo.confidence) + ")");
        const auto beats = track_beats(novelty, hop_seconds, tempo.bpm);
        double worst_gap = 0.0;
        for (usize i = 1; i < beats.size(); ++i) worst_gap = std::max(worst_gap, std::fabs(beats[i] - beats[i - 1] - period));
        usize on_beat = 0;
        for (const f64 b : beats) {
            for (const f64 t : truth) {
                if (std::fabs(b - t) < 0.05) {
                    ++on_beat;
                    break;
                }
            }
        }
        check(beats.size() >= truth.size() - 2 && worst_gap < 0.03 && on_beat + 3 >= beats.size(), "beats keep the tempo and sit on the hits (" + std::to_string(on_beat) + " of " + std::to_string(beats.size()) + ", worst gap error " + std::to_string(worst_gap) + ")");
        check(estimate_tempo({}, 0.01).bpm == 0.0 && detect_onsets({}, kRate).empty(), "empty input is handled");
    }

    // ---- the live visualizer ---------------------------------------------------------------------------------------------------------------------
    {
        StreamingSpectrumSettings settings;
        settings.sample_rate = kRate;
        StreamingSpectrum live(settings);
        const auto tone = sine(1000.0f, 0.8f, kRate, kRate / 2);
        u32 spectra = 0;
        for (usize at = 0; at < tone.size(); at += 333) spectra += live.push(std::span<const f32>(tone).subspan(at, std::min<usize>(333, tone.size() - at)));
        check(spectra > 30, "pushing in odd blocks yields a spectrum every hop (" + std::to_string(spectra) + ")");
        std::vector<f32> levels, peaks;
        live.bars(32, levels, peaks);
        usize loudest = 0;
        for (usize i = 0; i < levels.size(); ++i) {
            if (levels[i] > levels[loudest]) loudest = i;
        }
        // 32 log-spaced bars from 40 Hz to 16 kHz: 1 kHz is at 40 * 400^(i/32).
        const double expected_bar = 32.0 * std::log(1000.0 / 40.0) / std::log(16000.0 / 40.0);
        check(near(static_cast<double>(loudest), expected_bar, 1.5) && levels[loudest] > 0.8f, "the bar for 1 kHz is the tallest (bar " + std::to_string(loudest) + ", expected " + std::to_string(expected_bar) + ")");
        check(live.features().centroid_hz > 800.0f && live.features().centroid_hz < 1300.0f, "its centroid is the tone");
        const std::vector<f32> silence(kRate / 4, 0.0f);
        (void)live.push(silence);
        std::vector<f32> after, held;
        live.bars(32, after, held);
        check(after[loudest] < levels[loudest] && held[loudest] >= after[loudest], "the bar falls after the tone stops while its peak marker holds");
    }

    return failures == 0 ? 0 : 1;
}
