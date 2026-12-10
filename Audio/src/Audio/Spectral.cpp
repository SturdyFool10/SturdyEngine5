#include <Audio/Spectral.hpp>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <numbers>
#include <numeric>

namespace SFT::Audio {

    namespace {
        constexpr double kPi = std::numbers::pi;

        u32 next_power_of_two(u64 n) {
            u32 p = 4;
            while (p < n) p <<= 1;
            return p;
        }

        double bessel_i0(double x) {
            double sum = 1.0, term = 1.0;
            const double q = x * x * 0.25;
            for (int k = 1; k < 60; ++k) {
                term *= q / (static_cast<double>(k) * k);
                sum += term;
                if (term < sum * 1e-16) break;
            }
            return sum;
        }
    } // namespace

    // ---- RealFft -----------------------------------------------------------------------------------------------------------------------------

    RealFft::RealFft(u32 size) : size_(std::max(size, 2u)) {
        if (size_ >= 4 && (size_ & (size_ - 1)) == 0) {
            radix2_ = true;
            fast_ = std::make_unique<Fft>(size_);
            scratch_.assign(fast_->real_scratch_size(), 0.0f);
            work_re_.assign(size_ / 2 + 1, 0.0f);
            work_im_.assign(size_ / 2 + 1, 0.0f);
            return;
        }
        // Bluestein: a length-N DFT as a convolution with a chirp, done with power-of-two FFTs of size M >= 2N - 1.
        const u32 m = next_power_of_two(static_cast<u64>(size_) * 2);
        fast_ = std::make_unique<Fft>(m);
        chirp_re_.resize(size_);
        chirp_im_.resize(size_);
        for (u32 n = 0; n < size_; ++n) {
            const double angle = kPi * static_cast<double>((static_cast<u64>(n) * n) % (2ull * size_)) / size_;
            chirp_re_[n] = static_cast<f32>(std::cos(angle));
            chirp_im_[n] = static_cast<f32>(-std::sin(angle));
        }
        kernel_re_.assign(m, 0.0f);
        kernel_im_.assign(m, 0.0f);
        for (u32 n = 0; n < size_; ++n) {
            kernel_re_[n] = chirp_re_[n];
            kernel_im_[n] = -chirp_im_[n];
            if (n > 0) {
                kernel_re_[m - n] = chirp_re_[n];
                kernel_im_[m - n] = -chirp_im_[n];
            }
        }
        fast_->forward(kernel_re_.data(), kernel_im_.data());
        work_re_.assign(m, 0.0f);
        work_im_.assign(m, 0.0f);
        work2_re_.assign(size_, 0.0f);
        work2_im_.assign(size_, 0.0f);
    }

    void RealFft::bluestein(f32 *re, f32 *im) {
        const u32 m = fast_->size();
        std::fill(work_re_.begin(), work_re_.end(), 0.0f);
        std::fill(work_im_.begin(), work_im_.end(), 0.0f);
        for (u32 n = 0; n < size_; ++n) {
            work_re_[n] = re[n] * chirp_re_[n] - im[n] * chirp_im_[n];
            work_im_[n] = re[n] * chirp_im_[n] + im[n] * chirp_re_[n];
        }
        fast_->forward(work_re_.data(), work_im_.data());
        for (u32 k = 0; k < m; ++k) {
            const f32 a = work_re_[k], b = work_im_[k];
            work_re_[k] = a * kernel_re_[k] - b * kernel_im_[k];
            work_im_[k] = a * kernel_im_[k] + b * kernel_re_[k];
        }
        fast_->inverse(work_re_.data(), work_im_.data());
        for (u32 k = 0; k < size_; ++k) {
            re[k] = work_re_[k] * chirp_re_[k] - work_im_[k] * chirp_im_[k];
            im[k] = work_re_[k] * chirp_im_[k] + work_im_[k] * chirp_re_[k];
        }
    }

    void RealFft::forward(const f32 *input, f32 *re, f32 *im) {
        if (radix2_) {
            fast_->forward_real(input, re, im, scratch_.data());
            return;
        }
        std::memcpy(work2_re_.data(), input, size_ * sizeof(f32));
        std::fill(work2_im_.begin(), work2_im_.end(), 0.0f);
        bluestein(work2_re_.data(), work2_im_.data());
        const u32 count = bins();
        std::memcpy(re, work2_re_.data(), count * sizeof(f32));
        std::memcpy(im, work2_im_.data(), count * sizeof(f32));
    }

    void RealFft::inverse(const f32 *re, const f32 *im, f32 *output) {
        const u32 count = bins();
        if (radix2_) {
            std::memcpy(work_re_.data(), re, count * sizeof(f32));
            std::memcpy(work_im_.data(), im, count * sizeof(f32));
            fast_->inverse_real(work_re_.data(), work_im_.data(), output, scratch_.data());
            return;
        }
        // x = Re(DFT(conj(X))) / N for a Hermitian X: complete the spectrum from its first half and conjugate.
        for (u32 k = 0; k < size_; ++k) {
            if (k < count) {
                work2_re_[k] = re[k];
                work2_im_[k] = -im[k];
            } else {
                work2_re_[k] = re[size_ - k];
                work2_im_[k] = im[size_ - k];
            }
        }
        bluestein(work2_re_.data(), work2_im_.data());
        const f32 scale = 1.0f / static_cast<f32>(size_);
        for (u32 n = 0; n < size_; ++n) output[n] = work2_re_[n] * scale;
    }

    // ---- windows -----------------------------------------------------------------------------------------------------------------------------

    std::vector<f32> make_window(WindowType type, u32 size, bool periodic, f32 parameter) {
        std::vector<f32> w(size, 1.0f);
        if (size < 2) return w;
        const double denominator = periodic ? size : size - 1;
        const double center = (size - 1) * 0.5;
        for (u32 n = 0; n < size; ++n) {
            const double x = n / denominator; // 0..1
            const double c1 = std::cos(2.0 * kPi * x), c2 = std::cos(4.0 * kPi * x), c3 = std::cos(6.0 * kPi * x), c4 = std::cos(8.0 * kPi * x);
            double v = 1.0;
            switch (type) {
                case WindowType::Rectangular: v = 1.0; break;
                case WindowType::Hann: v = 0.5 - 0.5 * c1; break;
                case WindowType::Hamming: v = 0.54 - 0.46 * c1; break;
                case WindowType::Blackman: v = 0.42 - 0.5 * c1 + 0.08 * c2; break;
                case WindowType::BlackmanHarris: v = 0.35875 - 0.48829 * c1 + 0.14128 * c2 - 0.01168 * c3; break;
                case WindowType::Nuttall: v = 0.3635819 - 0.4891775 * c1 + 0.1365995 * c2 - 0.0106411 * c3; break;
                case WindowType::FlatTop: v = 0.21557895 - 0.41663158 * c1 + 0.277263158 * c2 - 0.083578947 * c3 + 0.006947368 * c4; break;
                case WindowType::Kaiser: {
                    const double beta = parameter > 0.0f ? parameter : 8.6;
                    const double r = (2.0 * n / (size - 1.0)) - 1.0;
                    v = bessel_i0(beta * std::sqrt(std::max(0.0, 1.0 - r * r))) / bessel_i0(beta);
                    break;
                }
                case WindowType::Gaussian: {
                    const double sigma = parameter > 0.0f ? parameter : 0.4;
                    const double t = (n - center) / (sigma * std::max(center, 1.0));
                    v = std::exp(-0.5 * t * t);
                    break;
                }
                case WindowType::Tukey: {
                    const double alpha = parameter > 0.0f ? std::min(parameter, 1.0f) : 0.5;
                    if (x < alpha / 2.0) v = 0.5 * (1.0 + std::cos(kPi * (2.0 * x / alpha - 1.0)));
                    else if (x > 1.0 - alpha / 2.0) v = 0.5 * (1.0 + std::cos(kPi * (2.0 * x / alpha - 2.0 / alpha + 1.0)));
                    break;
                }
                case WindowType::Sine: v = std::sin(kPi * x); break;
            }
            w[n] = static_cast<f32>(v);
        }
        return w;
    }

    WindowProperties window_properties(std::span<const f32> window) {
        WindowProperties p;
        if (window.empty()) return p;
        double sum = 0.0, sum_squares = 0.0;
        for (const f32 v : window) {
            sum += v;
            sum_squares += static_cast<double>(v) * v;
        }
        const double n = static_cast<double>(window.size());
        p.coherent_gain = static_cast<f32>(sum / n);
        p.power_gain = static_cast<f32>(sum_squares / n);
        p.noise_bandwidth_bins = sum > 0.0 ? static_cast<f32>(n * sum_squares / (sum * sum)) : 1.0f;
        return p;
    }

    // ---- STFT --------------------------------------------------------------------------------------------------------------------------------

    Stft::Stft(const StftSettings &settings)
        : settings_([&] {
              StftSettings s = settings;
              s.window_size = std::max(s.window_size, 2u);
              s.hop = std::max(s.hop, 1u);
              s.fft_size = std::max(s.fft_size == 0 ? s.window_size : s.fft_size, s.window_size);
              return s;
          }()),
          fft_(settings_.fft_size), window_(make_window(settings_.window, settings_.window_size, true, settings_.window_parameter)) {}

    u32 Stft::frame_count(usize samples) const noexcept {
        if (samples == 0) return 0;
        const usize padded = samples + (settings_.center ? settings_.window_size : 0);
        if (padded <= settings_.window_size) return 1;
        return static_cast<u32>(1 + (padded - settings_.window_size) / settings_.hop);
    }

    ComplexSpectrumFrames Stft::analyze(std::span<const f32> signal, u32 sample_rate) {
        ComplexSpectrumFrames out;
        out.bins = fft_.bins();
        out.frames = frame_count(signal.size());
        out.fft_size = settings_.fft_size;
        out.hop = settings_.hop;
        out.window_size = settings_.window_size;
        out.sample_rate = sample_rate;
        out.re.assign(static_cast<usize>(out.frames) * out.bins, 0.0f);
        out.im.assign(out.re.size(), 0.0f);
        std::vector<f32> buffer(settings_.fft_size);
        const i64 pad = settings_.center ? settings_.window_size / 2 : 0;
        for (u32 f = 0; f < out.frames; ++f) {
            std::fill(buffer.begin(), buffer.end(), 0.0f);
            const i64 start = static_cast<i64>(f) * settings_.hop - pad;
            for (u32 i = 0; i < settings_.window_size; ++i) {
                const i64 index = start + i;
                if (index >= 0 && static_cast<usize>(index) < signal.size()) buffer[i] = signal[static_cast<usize>(index)] * window_[i];
            }
            fft_.forward(buffer.data(), out.re.data() + static_cast<usize>(f) * out.bins, out.im.data() + static_cast<usize>(f) * out.bins);
        }
        return out;
    }

    SpectrumFrames Stft::magnitude(std::span<const f32> signal, u32 sample_rate) {
        const ComplexSpectrumFrames c = analyze(signal, sample_rate);
        SpectrumFrames out;
        out.bins = c.bins;
        out.frames = c.frames;
        out.fft_size = c.fft_size;
        out.hop = c.hop;
        out.sample_rate = sample_rate;
        out.data.resize(c.re.size());
        double window_sum = 0.0;
        for (const f32 v : window_) window_sum += v;
        const f32 scale = window_sum > 0.0 ? static_cast<f32>(2.0 / window_sum) : 1.0f;
        for (u32 f = 0; f < c.frames; ++f) {
            for (u32 k = 0; k < c.bins; ++k) {
                const usize i = static_cast<usize>(f) * c.bins + k;
                const f32 edge = (k == 0 || (c.fft_size % 2 == 0 && k == c.bins - 1)) ? 0.5f : 1.0f; // DC and Nyquist have no mirror image
                out.data[i] = std::sqrt(c.re[i] * c.re[i] + c.im[i] * c.im[i]) * scale * edge;
            }
        }
        return out;
    }

    std::vector<f32> Stft::synthesize(const ComplexSpectrumFrames &s, usize length) {
        const i64 pad = settings_.center ? settings_.window_size / 2 : 0;
        const usize total = length + settings_.window_size * 2 + static_cast<usize>(s.frames) * 0;
        std::vector<f32> out(total, 0.0f), weight(total, 0.0f), buffer(settings_.fft_size);
        for (u32 f = 0; f < s.frames && f < ~0u; ++f) {
            if (s.bins != fft_.bins()) break;
            fft_.inverse(s.re.data() + static_cast<usize>(f) * s.bins, s.im.data() + static_cast<usize>(f) * s.bins, buffer.data());
            const i64 start = static_cast<i64>(f) * settings_.hop - pad + settings_.window_size; // shifted so the padding is addressable
            for (u32 i = 0; i < settings_.window_size; ++i) {
                const i64 index = start + i;
                if (index < 0 || static_cast<usize>(index) >= total) continue;
                out[static_cast<usize>(index)] += buffer[i] * window_[i];
                weight[static_cast<usize>(index)] += window_[i] * window_[i];
            }
        }
        std::vector<f32> result(length);
        for (usize i = 0; i < length; ++i) {
            const usize at = i + settings_.window_size;
            result[i] = weight[at] > 1e-6f ? out[at] / weight[at] : 0.0f;
        }
        return result;
    }

    void to_decibels(std::span<f32> magnitudes, f32 floor_db) {
        for (f32 &m : magnitudes) m = std::max(floor_db, 20.0f * std::log10(std::max(m, 1e-12f)));
    }

    void to_power(std::span<f32> magnitudes) {
        for (f32 &m : magnitudes) m *= m;
    }

    // ---- features ----------------------------------------------------------------------------------------------------------------------------

    SpectralFeatures spectral_features(std::span<const f32> magnitudes, u32 fft_size, u32 sample_rate, std::span<const f32> previous, f32 rolloff_fraction) {
        SpectralFeatures f;
        const usize n = magnitudes.size();
        if (n < 2 || fft_size == 0) return f;
        const double bin_hz = static_cast<double>(sample_rate) / fft_size;
        double sum = 0.0, weighted = 0.0, energy = 0.0, peak = 0.0, log_sum = 0.0;
        for (usize k = 0; k < n; ++k) {
            const double m = magnitudes[k];
            sum += m;
            weighted += m * k * bin_hz;
            energy += m * m;
            peak = std::max(peak, m);
            log_sum += std::log(m + 1e-12);
        }
        f.energy = static_cast<f32>(energy);
        if (sum <= 1e-12) return f;
        const double centroid = weighted / sum;
        f.centroid_hz = static_cast<f32>(centroid);
        double variance = 0.0, running = 0.0;
        const double target = rolloff_fraction * energy;
        bool rolled = false;
        for (usize k = 0; k < n; ++k) {
            const double m = magnitudes[k];
            const double d = k * bin_hz - centroid;
            variance += m * d * d;
            running += m * m;
            if (!rolled && running >= target) {
                f.rolloff_hz = static_cast<f32>(k * bin_hz);
                rolled = true;
            }
        }
        f.spread_hz = static_cast<f32>(std::sqrt(variance / sum));
        const double arithmetic = sum / static_cast<double>(n);
        f.flatness = static_cast<f32>(std::exp(log_sum / static_cast<double>(n)) / (arithmetic + 1e-12));
        f.crest = static_cast<f32>(peak / (arithmetic + 1e-12));
        double sf = 0, sm = 0, sff = 0, sfm = 0;
        for (usize k = 0; k < n; ++k) {
            const double fr = k * bin_hz, m = magnitudes[k];
            sf += fr;
            sm += m;
            sff += fr * fr;
            sfm += fr * m;
        }
        const double denominator = static_cast<double>(n) * sff - sf * sf;
        if (std::fabs(denominator) > 1e-9) f.slope = static_cast<f32>((static_cast<double>(n) * sfm - sf * sm) / denominator);
        if (previous.size() == n) {
            double flux = 0.0;
            for (usize k = 0; k < n; ++k) flux += std::max(0.0f, magnitudes[k] - previous[k]);
            f.flux = static_cast<f32>(flux);
        }
        return f;
    }

    f32 MelFilterbank::hz_to_mel(f32 hz) noexcept { return 2595.0f * std::log10(1.0f + hz / 700.0f); }
    f32 MelFilterbank::mel_to_hz(f32 mel) noexcept { return 700.0f * (std::pow(10.0f, mel / 2595.0f) - 1.0f); }

    MelFilterbank::MelFilterbank(u32 bands, u32 fft_size, u32 sample_rate, f32 low_hz, f32 high_hz) : bands_(std::max(bands, 1u)) {
        const f32 nyquist = static_cast<f32>(sample_rate) * 0.5f;
        const f32 high = high_hz > 0.0f ? std::min(high_hz, nyquist) : nyquist;
        const f32 low = std::clamp(low_hz, 0.0f, high * 0.5f);
        const f32 mel_low = hz_to_mel(low), mel_high = hz_to_mel(high);
        std::vector<f32> edges(bands_ + 2);
        for (u32 i = 0; i < bands_ + 2; ++i) edges[i] = mel_to_hz(mel_low + (mel_high - mel_low) * static_cast<f32>(i) / static_cast<f32>(bands_ + 1));
        const u32 bins = fft_size / 2 + 1;
        const f32 bin_hz = static_cast<f32>(sample_rate) / static_cast<f32>(fft_size);
        centers_.resize(bands_);
        filters_.resize(bands_);
        for (u32 b = 0; b < bands_; ++b) {
            const f32 lower = edges[b], center = edges[b + 1], upper = edges[b + 2];
            centers_[b] = center;
            Filter &filter = filters_[b];
            u32 first = bins, last = 0;
            for (u32 k = 0; k < bins; ++k) {
                const f32 hz = static_cast<f32>(k) * bin_hz;
                if (hz > lower && hz < upper) {
                    first = std::min(first, k);
                    last = std::max(last, k);
                }
            }
            if (first > last) {
                // A band narrower than a bin: give it the nearest bin so no band is silent.
                first = last = std::min(bins - 1, static_cast<u32>(std::lround(center / bin_hz)));
            }
            filter.first = first;
            filter.weights.assign(last - first + 1, 0.0f);
            const f32 area = 2.0f / std::max(upper - lower, 1e-3f);
            for (u32 k = first; k <= last; ++k) {
                const f32 hz = static_cast<f32>(k) * bin_hz;
                const f32 w = hz <= center ? (hz - lower) / std::max(center - lower, 1e-3f) : (upper - hz) / std::max(upper - center, 1e-3f);
                filter.weights[k - first] = std::max(w, 0.0f) * area;
            }
            if (std::all_of(filter.weights.begin(), filter.weights.end(), [](f32 w) { return w <= 0.0f; })) filter.weights[0] = area;
        }
    }

    void MelFilterbank::apply(std::span<const f32> power, std::span<f32> out) const {
        for (u32 b = 0; b < bands_ && b < out.size(); ++b) {
            const Filter &filter = filters_[b];
            f32 sum = 0.0f;
            for (usize i = 0; i < filter.weights.size() && filter.first + i < power.size(); ++i) sum += filter.weights[i] * power[filter.first + i];
            out[b] = sum;
        }
    }

    SpectrumFrames mel_spectrogram(const SpectrumFrames &magnitudes, u32 bands, f32 low_hz, f32 high_hz) {
        MelFilterbank bank(bands, magnitudes.fft_size, magnitudes.sample_rate, low_hz, high_hz);
        SpectrumFrames out;
        out.bins = bank.bands();
        out.frames = magnitudes.frames;
        out.fft_size = magnitudes.fft_size;
        out.hop = magnitudes.hop;
        out.sample_rate = magnitudes.sample_rate;
        out.data.assign(static_cast<usize>(out.bins) * out.frames, 0.0f);
        std::vector<f32> power(magnitudes.bins);
        for (u32 f = 0; f < magnitudes.frames; ++f) {
            const auto frame = magnitudes.frame(f);
            for (u32 k = 0; k < magnitudes.bins; ++k) power[k] = frame[k] * frame[k];
            bank.apply(power, std::span<f32>(out.data.data() + static_cast<usize>(f) * out.bins, out.bins));
        }
        return out;
    }

    SpectrumFrames mfcc(const SpectrumFrames &log_mel, u32 coefficients) {
        SpectrumFrames out;
        out.bins = std::min(coefficients, log_mel.bins);
        out.frames = log_mel.frames;
        out.fft_size = log_mel.fft_size;
        out.hop = log_mel.hop;
        out.sample_rate = log_mel.sample_rate;
        out.data.assign(static_cast<usize>(out.bins) * out.frames, 0.0f);
        for (u32 f = 0; f < log_mel.frames; ++f) {
            const std::vector<f32> c = dct2(log_mel.frame(f));
            std::copy(c.begin(), c.begin() + out.bins, out.data.begin() + static_cast<usize>(f) * out.bins);
        }
        return out;
    }

    SpectrumFrames chromagram(const SpectrumFrames &magnitudes, f32 low_hz, f32 high_hz) {
        SpectrumFrames out;
        out.bins = 12;
        out.frames = magnitudes.frames;
        out.fft_size = magnitudes.fft_size;
        out.hop = magnitudes.hop;
        out.sample_rate = magnitudes.sample_rate;
        out.data.assign(12ull * out.frames, 0.0f);
        std::vector<int> pitch_class(magnitudes.bins, -1);
        for (u32 k = 1; k < magnitudes.bins; ++k) {
            const f32 hz = magnitudes.bin_frequency(k);
            if (hz < low_hz || hz > high_hz) continue;
            const int note = static_cast<int>(std::lround(frequency_to_midi(hz)));
            pitch_class[k] = ((note % 12) + 12) % 12; // 0 = C
        }
        for (u32 f = 0; f < magnitudes.frames; ++f) {
            f32 *c = out.data.data() + static_cast<usize>(f) * 12;
            const auto frame = magnitudes.frame(f);
            for (u32 k = 1; k < magnitudes.bins; ++k) {
                if (pitch_class[k] >= 0) c[pitch_class[k]] += frame[k] * frame[k];
            }
            const f32 peak = *std::max_element(c, c + 12);
            if (peak > 0.0f) {
                for (int i = 0; i < 12; ++i) c[i] /= peak;
            }
        }
        return out;
    }

    std::vector<BandLevel> octave_bands(std::span<const f32> magnitudes, u32 fft_size, u32 sample_rate, u32 bands_per_octave, f32 low_hz, f32 high_hz) {
        std::vector<BandLevel> out;
        bands_per_octave = std::max(bands_per_octave, 1u);
        const double ratio = std::pow(2.0, 1.0 / bands_per_octave);
        const double bin_hz = static_cast<double>(sample_rate) / std::max(fft_size, 1u);
        // Centres at 1 kHz * ratio^n.
        const int first = static_cast<int>(std::ceil(std::log(low_hz / 1000.0) / std::log(ratio)));
        const int last = static_cast<int>(std::floor(std::log(high_hz / 1000.0) / std::log(ratio)));
        for (int n = first; n <= last; ++n) {
            BandLevel band;
            const double center = 1000.0 * std::pow(ratio, n);
            band.center_hz = static_cast<f32>(center);
            band.low_hz = static_cast<f32>(center / std::sqrt(ratio));
            band.high_hz = static_cast<f32>(center * std::sqrt(ratio));
            if (band.low_hz >= static_cast<f32>(sample_rate) * 0.5f) break;
            double power = 0.0;
            const usize k0 = static_cast<usize>(std::max(0.0, std::ceil(band.low_hz / bin_hz))), k1 = std::min(magnitudes.size(), static_cast<usize>(std::floor(band.high_hz / bin_hz)) + 1);
            for (usize k = k0; k < k1; ++k) power += static_cast<double>(magnitudes[k]) * magnitudes[k];
            // A full-scale sine has magnitude 1 at its bin: power 1 reads 0 dB.
            band.level_db = static_cast<f32>(10.0 * std::log10(std::max(power, 1e-12)));
            out.push_back(band);
        }
        return out;
    }

    std::vector<SpectralPeak> find_spectral_peaks(std::span<const f32> magnitudes, u32 fft_size, u32 sample_rate, u32 max_peaks, f32 min_magnitude) {
        std::vector<SpectralPeak> peaks;
        const double bin_hz = static_cast<double>(sample_rate) / std::max(fft_size, 1u);
        for (usize k = 1; k + 1 < magnitudes.size(); ++k) {
            const f32 m = magnitudes[k];
            if (m < min_magnitude || m <= magnitudes[k - 1] || m < magnitudes[k + 1]) continue;
            // Parabola through the log magnitudes of the bin and its neighbours.
            const double a = std::log(magnitudes[k - 1] + 1e-12), b = std::log(static_cast<double>(m) + 1e-12), c = std::log(magnitudes[k + 1] + 1e-12);
            const double denominator = a - 2.0 * b + c;
            const double offset = std::fabs(denominator) > 1e-12 ? 0.5 * (a - c) / denominator : 0.0;
            peaks.push_back({static_cast<f32>((static_cast<double>(k) + std::clamp(offset, -0.5, 0.5)) * bin_hz), static_cast<f32>(std::exp(b - 0.25 * (a - c) * offset))});
        }
        std::sort(peaks.begin(), peaks.end(), [](const SpectralPeak &x, const SpectralPeak &y) { return x.magnitude > y.magnitude; });
        if (peaks.size() > max_peaks) peaks.resize(max_peaks);
        return peaks;
    }

    PowerSpectrum welch_psd(std::span<const f32> signal, u32 sample_rate, u32 segment, f32 overlap, WindowType window_type) {
        PowerSpectrum out;
        segment = std::max(segment, 8u);
        const std::vector<f32> window = make_window(window_type, segment);
        double window_power = 0.0;
        for (const f32 w : window) window_power += static_cast<double>(w) * w;
        RealFft fft(segment);
        const u32 bins = fft.bins();
        std::vector<f32> buffer(segment), re(bins), im(bins);
        std::vector<double> sum(bins, 0.0);
        const usize step = std::max<usize>(1, static_cast<usize>(segment * (1.0f - std::clamp(overlap, 0.0f, 0.95f))));
        u32 count = 0;
        for (usize start = 0; start + segment <= signal.size(); start += step) {
            for (u32 i = 0; i < segment; ++i) buffer[i] = signal[start + i] * window[i];
            fft.forward(buffer.data(), re.data(), im.data());
            for (u32 k = 0; k < bins; ++k) sum[k] += static_cast<double>(re[k]) * re[k] + static_cast<double>(im[k]) * im[k];
            ++count;
        }
        out.frequencies.resize(bins);
        out.density.assign(bins, 0.0f);
        for (u32 k = 0; k < bins; ++k) {
            out.frequencies[k] = static_cast<f32>(k) * static_cast<f32>(sample_rate) / static_cast<f32>(segment);
            if (count > 0) {
                const double scale = (k == 0 || (segment % 2 == 0 && k == bins - 1)) ? 1.0 : 2.0; // one-sided
                out.density[k] = static_cast<f32>(scale * sum[k] / (count * static_cast<double>(sample_rate) * window_power));
            }
        }
        return out;
    }

    // ---- time-domain tools ----------------------------------------------------------------------------------------------------------------------

    std::vector<f32> autocorrelation(std::span<const f32> signal, usize max_lag, bool normalize) {
        const usize n = signal.size();
        if (n == 0) return {};
        const usize lags = (max_lag == 0 ? n - 1 : std::min(max_lag, n - 1)) + 1;
        const u32 size = next_power_of_two(n * 2);
        RealFft fft(size);
        std::vector<f32> buffer(size, 0.0f), re(fft.bins()), im(fft.bins());
        std::copy(signal.begin(), signal.end(), buffer.begin());
        fft.forward(buffer.data(), re.data(), im.data());
        for (u32 k = 0; k < fft.bins(); ++k) {
            re[k] = re[k] * re[k] + im[k] * im[k];
            im[k] = 0.0f;
        }
        fft.inverse(re.data(), im.data(), buffer.data());
        std::vector<f32> out(buffer.begin(), buffer.begin() + lags);
        if (normalize && out[0] > 0.0f) {
            const f32 zero = out[0];
            for (f32 &v : out) v /= zero;
        }
        return out;
    }

    std::vector<f32> cross_correlation(std::span<const f32> a, std::span<const f32> b) {
        if (a.empty() || b.empty()) return {};
        const usize lags = a.size() + b.size() - 1;
        const u32 size = next_power_of_two(lags);
        RealFft fft(size);
        const u32 bins = fft.bins();
        std::vector<f32> ta(size, 0.0f), tb(size, 0.0f), ar(bins), ai(bins), br(bins), bi(bins);
        std::copy(a.begin(), a.end(), ta.begin());
        std::copy(b.begin(), b.end(), tb.begin());
        fft.forward(ta.data(), ar.data(), ai.data());
        fft.forward(tb.data(), br.data(), bi.data());
        for (u32 k = 0; k < bins; ++k) { // conj(A) * B
            const f32 re = ar[k] * br[k] + ai[k] * bi[k], im = ar[k] * bi[k] - ai[k] * br[k];
            ar[k] = re;
            ai[k] = im;
        }
        fft.inverse(ar.data(), ai.data(), ta.data());
        std::vector<f32> out(lags);
        for (usize k = 0; k < lags; ++k) {
            const i64 tau = static_cast<i64>(k) - static_cast<i64>(a.size() - 1);
            out[k] = ta[static_cast<usize>((tau + static_cast<i64>(size)) % static_cast<i64>(size))];
        }
        return out;
    }

    std::vector<f32> fast_convolve(std::span<const f32> a, std::span<const f32> b) {
        if (a.empty() || b.empty()) return {};
        const usize length = a.size() + b.size() - 1;
        const u32 size = next_power_of_two(length);
        RealFft fft(size);
        const u32 bins = fft.bins();
        std::vector<f32> ta(size, 0.0f), tb(size, 0.0f), ar(bins), ai(bins), br(bins), bi(bins);
        std::copy(a.begin(), a.end(), ta.begin());
        std::copy(b.begin(), b.end(), tb.begin());
        fft.forward(ta.data(), ar.data(), ai.data());
        fft.forward(tb.data(), br.data(), bi.data());
        for (u32 k = 0; k < bins; ++k) {
            const f32 re = ar[k] * br[k] - ai[k] * bi[k], im = ar[k] * bi[k] + ai[k] * br[k];
            ar[k] = re;
            ai[k] = im;
        }
        fft.inverse(ar.data(), ai.data(), ta.data());
        ta.resize(length);
        return ta;
    }

    TimeDelay estimate_delay_gcc_phat(std::span<const f32> a, std::span<const f32> b, u32 sample_rate, f64 max_delay_seconds) {
        TimeDelay result;
        if (a.empty() || b.empty() || sample_rate == 0) return result;
        const u32 size = next_power_of_two((a.size() + b.size()) * 1);
        RealFft fft(size);
        const u32 bins = fft.bins();
        std::vector<f32> ta(size, 0.0f), tb(size, 0.0f), ar(bins), ai(bins), br(bins), bi(bins);
        std::copy(a.begin(), a.end(), ta.begin());
        std::copy(b.begin(), b.end(), tb.begin());
        fft.forward(ta.data(), ar.data(), ai.data());
        fft.forward(tb.data(), br.data(), bi.data());
        f32 loudest = 0.0f;
        std::vector<f32> cross_re(bins), cross_im(bins), magnitude(bins);
        for (u32 k = 0; k < bins; ++k) {
            cross_re[k] = ar[k] * br[k] + ai[k] * bi[k];
            cross_im[k] = ar[k] * bi[k] - ai[k] * br[k];
            magnitude[k] = std::sqrt(cross_re[k] * cross_re[k] + cross_im[k] * cross_im[k]);
            loudest = std::max(loudest, magnitude[k]);
        }
        if (loudest <= 0.0f) return result;
        // Phase transform: keep only the phase of the cross-spectrum; bins that carry nothing stay at zero instead of becoming noise.
        const f32 floor = loudest * 1e-4f;
        for (u32 k = 0; k < bins; ++k) {
            if (magnitude[k] > floor) {
                cross_re[k] /= magnitude[k];
                cross_im[k] /= magnitude[k];
            } else {
                cross_re[k] = cross_im[k] = 0.0f;
            }
        }
        fft.inverse(cross_re.data(), cross_im.data(), ta.data());
        i64 limit = static_cast<i64>(size / 2) - 1;
        if (max_delay_seconds > 0.0) limit = std::min<i64>(limit, static_cast<i64>(std::ceil(max_delay_seconds * sample_rate)));
        const auto at = [&](i64 tau) { return ta[static_cast<usize>((tau + static_cast<i64>(size)) % static_cast<i64>(size))]; };
        i64 best = 0;
        f32 best_value = -1e30f;
        for (i64 tau = -limit; tau <= limit; ++tau) {
            if (at(tau) > best_value) {
                best_value = at(tau);
                best = tau;
            }
        }
        // Parabolic interpolation for a delay between samples.
        const f64 y0 = at(best - 1), y1 = at(best), y2 = at(best + 1);
        const f64 denominator = y0 - 2.0 * y1 + y2;
        const f64 offset = std::fabs(denominator) > 1e-12 ? std::clamp(0.5 * (y0 - y2) / denominator, -0.5, 0.5) : 0.0;
        result.seconds = (static_cast<f64>(best) + offset) / sample_rate;
        // The peak of a perfect copy is the fraction of bins that carry energy.
        u32 active = 0;
        for (u32 k = 0; k < bins; ++k) active += magnitude[k] > floor ? 1u : 0u;
        result.peak = active > 0 ? std::clamp(best_value * static_cast<f32>(size) / (2.0f * static_cast<f32>(active)), 0.0f, 1.0f) : 0.0f;
        return result;
    }

    std::vector<f32> analytic_envelope(std::span<const f32> signal) {
        const usize n = signal.size();
        if (n == 0) return {};
        const u32 size = next_power_of_two(n);
        Fft fft(size);
        std::vector<f32> re(size, 0.0f), im(size, 0.0f);
        std::copy(signal.begin(), signal.end(), re.begin());
        fft.forward(re.data(), im.data());
        // The analytic signal: keep the positive frequencies (doubled), drop the negative ones.
        for (u32 k = 1; k < size / 2; ++k) {
            re[k] *= 2.0f;
            im[k] *= 2.0f;
        }
        for (u32 k = size / 2 + 1; k < size; ++k) re[k] = im[k] = 0.0f;
        fft.inverse(re.data(), im.data());
        std::vector<f32> out(n);
        for (usize i = 0; i < n; ++i) out[i] = std::sqrt(re[i] * re[i] + im[i] * im[i]);
        return out;
    }

    std::vector<f32> real_cepstrum(std::span<const f32> signal) {
        const usize n = signal.size();
        if (n < 2) return {};
        RealFft fft(static_cast<u32>(n));
        const u32 bins = fft.bins();
        std::vector<f32> buffer(signal.begin(), signal.end()), re(bins), im(bins);
        fft.forward(buffer.data(), re.data(), im.data());
        for (u32 k = 0; k < bins; ++k) {
            re[k] = std::log(std::sqrt(re[k] * re[k] + im[k] * im[k]) + 1e-9f);
            im[k] = 0.0f;
        }
        fft.inverse(re.data(), im.data(), buffer.data());
        return buffer;
    }

    std::vector<f32> dct2(std::span<const f32> signal) {
        const u32 n = static_cast<u32>(signal.size());
        if (n == 0) return {};
        if (n == 1) return {signal[0]};
        // Makhoul's algorithm: reorder, one real FFT, rotate.
        std::vector<f32> v(n);
        for (u32 i = 0; i < (n + 1) / 2; ++i) v[i] = signal[2 * i];
        for (u32 i = 0; i < n / 2; ++i) v[n - 1 - i] = signal[2 * i + 1];
        RealFft fft(n);
        const u32 bins = fft.bins();
        std::vector<f32> re(bins), im(bins);
        fft.forward(v.data(), re.data(), im.data());
        std::vector<f32> out(n);
        for (u32 k = 0; k < n; ++k) {
            const f32 vr = k < bins ? re[k] : re[n - k], vi = k < bins ? im[k] : -im[n - k];
            const double angle = -kPi * k / (2.0 * n);
            const double c = vr * std::cos(angle) - vi * std::sin(angle);
            out[k] = static_cast<f32>(c * (k == 0 ? std::sqrt(1.0 / n) : std::sqrt(2.0 / n)));
        }
        return out;
    }

    std::vector<f32> idct2(std::span<const f32> coefficients) {
        const u32 n = static_cast<u32>(coefficients.size());
        if (n == 0) return {};
        if (n == 1) return {coefficients[0]};
        std::vector<double> c(n + 1, 0.0); // unscaled cosine sums; c[n] = 0
        for (u32 k = 0; k < n; ++k) c[k] = coefficients[k] / (k == 0 ? std::sqrt(1.0 / n) : std::sqrt(2.0 / n));
        RealFft fft(n);
        const u32 bins = fft.bins();
        std::vector<f32> re(bins), im(bins), v(n);
        for (u32 k = 0; k < bins; ++k) {
            // V_k = e^{i pi k / 2N} (C_k - i C_{N-k})
            const double angle = kPi * k / (2.0 * n);
            const double a = c[k], b = -c[n - k];
            re[k] = static_cast<f32>(a * std::cos(angle) - b * std::sin(angle));
            im[k] = static_cast<f32>(a * std::sin(angle) + b * std::cos(angle));
        }
        im[0] = 0.0f;
        if (n % 2 == 0) im[bins - 1] = 0.0f;
        fft.inverse(re.data(), im.data(), v.data());
        std::vector<f32> out(n);
        for (u32 i = 0; i < (n + 1) / 2; ++i) out[2 * i] = v[i];
        for (u32 i = 0; i < n / 2; ++i) out[2 * i + 1] = v[n - 1 - i];
        return out;
    }

    // ---- pitch -------------------------------------------------------------------------------------------------------------------------------

    f32 frequency_to_midi(f32 hz) noexcept { return 69.0f + 12.0f * std::log2(std::max(hz, 1e-6f) / 440.0f); }
    f32 midi_to_frequency(f32 note) noexcept { return 440.0f * std::pow(2.0f, (note - 69.0f) / 12.0f); }

    PitchEstimate estimate_pitch(std::span<const f32> frame, u32 sample_rate, f32 min_hz, f32 max_hz, f32 threshold) {
        PitchEstimate none;
        if (frame.size() < 64 || sample_rate == 0 || min_hz <= 0.0f || max_hz <= min_hz) return none;
        u32 tau_max = std::min<u32>(static_cast<u32>(sample_rate / min_hz), static_cast<u32>(frame.size() / 2));
        const u32 tau_min = std::max<u32>(2, static_cast<u32>(sample_rate / max_hz));
        if (tau_max <= tau_min + 2) return none;
        const u32 w = static_cast<u32>(frame.size()) - tau_max; // integration window
        // d(tau) = e0 + e(tau) - 2 r(tau), with r by FFT.
        const u32 size = next_power_of_two(static_cast<u64>(w) + w + tau_max);
        RealFft fft(size);
        const u32 bins = fft.bins();
        std::vector<f32> a(size, 0.0f), b(size, 0.0f), ar(bins), ai(bins), br(bins), bi(bins);
        std::copy(frame.begin(), frame.begin() + w, a.begin());
        std::copy(frame.begin(), frame.begin() + w + tau_max, b.begin());
        fft.forward(a.data(), ar.data(), ai.data());
        fft.forward(b.data(), br.data(), bi.data());
        for (u32 k = 0; k < bins; ++k) {
            const f32 re = ar[k] * br[k] + ai[k] * bi[k], im = ar[k] * bi[k] - ai[k] * br[k];
            ar[k] = re;
            ai[k] = im;
        }
        fft.inverse(ar.data(), ai.data(), a.data());
        std::vector<double> prefix(frame.size() + 1, 0.0);
        for (usize i = 0; i < frame.size(); ++i) prefix[i + 1] = prefix[i] + static_cast<double>(frame[i]) * frame[i];
        const double e0 = prefix[w];
        std::vector<double> d(tau_max + 1, 0.0), cmnd(tau_max + 1, 1.0);
        for (u32 tau = 1; tau <= tau_max; ++tau) d[tau] = std::max(0.0, e0 + (prefix[tau + w] - prefix[tau]) - 2.0 * a[tau]);
        double running = 0.0;
        for (u32 tau = 1; tau <= tau_max; ++tau) {
            running += d[tau];
            cmnd[tau] = running > 1e-12 ? d[tau] * tau / running : 1.0;
        }
        u32 best = 0;
        for (u32 tau = tau_min; tau < tau_max; ++tau) {
            if (cmnd[tau] < threshold) {
                while (tau + 1 < tau_max && cmnd[tau + 1] < cmnd[tau]) ++tau;
                best = tau;
                break;
            }
        }
        if (best == 0) {
            best = tau_min;
            for (u32 tau = tau_min; tau < tau_max; ++tau) {
                if (cmnd[tau] < cmnd[best]) best = tau;
            }
            if (cmnd[best] > 0.4) return {0.0f, static_cast<f32>(std::clamp(1.0 - cmnd[best], 0.0, 1.0))};
        }
        // Parabolic interpolation of the minimum.
        double tau_refined = best;
        if (best > 1 && best + 1 <= tau_max) {
            const double y0 = cmnd[best - 1], y1 = cmnd[best], y2 = cmnd[best + 1];
            const double denominator = y0 - 2.0 * y1 + y2;
            if (std::fabs(denominator) > 1e-12) tau_refined += std::clamp(0.5 * (y0 - y2) / denominator, -0.5, 0.5);
        }
        PitchEstimate result;
        result.frequency_hz = static_cast<f32>(sample_rate / tau_refined);
        result.confidence = static_cast<f32>(std::clamp(1.0 - cmnd[best], 0.0, 1.0));
        return result;
    }

    std::vector<PitchFrame> track_pitch(std::span<const f32> signal, u32 sample_rate, u32 window, u32 hop, f32 min_hz, f32 max_hz, f32 threshold) {
        std::vector<PitchFrame> out;
        hop = std::max(hop, 1u);
        for (usize start = 0; start + window <= signal.size(); start += hop) {
            const PitchEstimate p = estimate_pitch(signal.subspan(start, window), sample_rate, min_hz, max_hz, threshold);
            out.push_back({(static_cast<f64>(start) + window * 0.5) / sample_rate, p.frequency_hz, p.confidence});
        }
        return out;
    }

    // ---- onsets, tempo, beats ------------------------------------------------------------------------------------------------------------------------

    std::vector<f32> onset_strength(std::span<const f32> signal, u32 sample_rate, const OnsetSettings &settings, f64 *hop_seconds) {
        if (hop_seconds != nullptr) *hop_seconds = static_cast<f64>(settings.hop) / std::max(sample_rate, 1u);
        StftSettings stft_settings;
        stft_settings.window_size = settings.fft_size;
        stft_settings.hop = settings.hop;
        Stft stft(stft_settings);
        const SpectrumFrames spectrogram = stft.magnitude(signal, sample_rate);
        std::vector<f32> novelty(spectrogram.frames, 0.0f);
        std::vector<f32> previous(spectrogram.bins, 0.0f), current(spectrogram.bins);
        for (u32 f = 0; f < spectrogram.frames; ++f) {
            const auto frame = spectrogram.frame(f);
            double flux = 0.0;
            for (u32 k = 0; k < spectrogram.bins; ++k) {
                current[k] = std::log1p(1000.0f * frame[k]); // loudness-like compression: quiet onsets count as much as loud ones
                if (f > 0) flux += std::max(0.0f, current[k] - previous[k]);
            }
            novelty[f] = static_cast<f32>(flux / spectrogram.bins);
            previous = current;
        }
        return novelty;
    }

    std::vector<f64> detect_onsets(std::span<const f32> signal, u32 sample_rate, const OnsetSettings &settings) {
        f64 hop_seconds = 0.0;
        const std::vector<f32> novelty = onset_strength(signal, sample_rate, settings, &hop_seconds);
        std::vector<f64> onsets;
        const usize n = novelty.size();
        if (n < 3) return onsets;
        double mean = 0.0;
        for (const f32 v : novelty) mean += v;
        mean /= n;
        double variance = 0.0;
        for (const f32 v : novelty) variance += (v - mean) * (v - mean);
        const double deviation = std::sqrt(variance / n);
        const usize half = std::max<usize>(1, static_cast<usize>(settings.average_seconds / hop_seconds / 2.0));
        const usize gap = std::max<usize>(1, static_cast<usize>(settings.min_gap_seconds / hop_seconds));
        std::vector<usize> picked;
        for (usize i = 1; i + 1 < n; ++i) {
            const usize lo = i > half ? i - half : 0, hi = std::min(n, i + half + 1);
            double local = 0.0;
            for (usize j = lo; j < hi; ++j) local += novelty[j];
            local /= static_cast<double>(hi - lo);
            if (novelty[i] < local + settings.sensitivity * deviation) continue;
            // Local maximum within the minimum gap.
            bool is_peak = true;
            for (usize j = i > gap ? i - gap : 0; j < std::min(n, i + gap + 1); ++j) {
                if (novelty[j] > novelty[i] || (novelty[j] == novelty[i] && j < i)) {
                    is_peak = false;
                    break;
                }
            }
            if (is_peak) picked.push_back(i);
        }
        for (const usize i : picked) onsets.push_back(static_cast<f64>(i) * hop_seconds);
        return onsets;
    }

    TempoEstimate estimate_tempo(std::span<const f32> novelty, f64 hop_seconds, f64 min_bpm, f64 max_bpm) {
        TempoEstimate result;
        if (novelty.size() < 16 || hop_seconds <= 0.0) return result;
        std::vector<f32> centered(novelty.begin(), novelty.end());
        double mean = 0.0;
        for (const f32 v : centered) mean += v;
        mean /= static_cast<double>(centered.size());
        for (f32 &v : centered) v -= static_cast<f32>(mean);
        const usize min_lag = std::max<usize>(1, static_cast<usize>(std::floor(60.0 / max_bpm / hop_seconds)));
        const usize max_lag = std::min<usize>(centered.size() - 1, static_cast<usize>(std::ceil(60.0 / min_bpm / hop_seconds)));
        if (max_lag <= min_lag + 2) return result;
        const std::vector<f32> ac = autocorrelation(centered, max_lag + 1, true);
        double best_score = -1e30;
        usize best = 0;
        for (usize lag = min_lag; lag <= max_lag && lag + 1 < ac.size(); ++lag) {
            const double bpm = 60.0 / (static_cast<double>(lag) * hop_seconds);
            const double octaves = std::log2(bpm / 120.0);
            const double score = ac[lag] * std::exp(-0.5 * octaves * octaves); // prior: one octave of standard deviation around 120
            if (score > best_score) {
                best_score = score;
                best = lag;
            }
        }
        if (best == 0) return result;
        double lag = static_cast<double>(best);
        if (best > 0 && best + 1 < ac.size()) {
            const double y0 = ac[best - 1], y1 = ac[best], y2 = ac[best + 1];
            const double denominator = y0 - 2.0 * y1 + y2;
            if (std::fabs(denominator) > 1e-12) lag += std::clamp(0.5 * (y0 - y2) / denominator, -0.5, 0.5);
        }
        result.bpm = 60.0 / (lag * hop_seconds);
        result.confidence = std::clamp(ac[best], 0.0f, 1.0f);
        return result;
    }

    std::vector<f64> track_beats(std::span<const f32> novelty, f64 hop_seconds, f64 bpm, f32 tightness) {
        std::vector<f64> beats;
        const usize n = novelty.size();
        if (n < 4 || bpm <= 0.0 || hop_seconds <= 0.0) return beats;
        const double period = 60.0 / bpm / hop_seconds; // frames per beat
        if (period < 2.0) return beats;
        double mean = 0.0, variance = 0.0;
        for (const f32 v : novelty) mean += v;
        mean /= n;
        for (const f32 v : novelty) variance += (v - mean) * (v - mean);
        const double deviation = std::sqrt(variance / n) + 1e-9;
        std::vector<double> local(n);
        for (usize i = 0; i < n; ++i) local[i] = (novelty[i] - mean) / deviation;
        std::vector<double> score(n, 0.0);
        std::vector<i64> from(n, -1);
        const usize lo = std::max<usize>(1, static_cast<usize>(std::round(period / 2.0))), hi = static_cast<usize>(std::round(period * 2.0));
        for (usize t = 0; t < n; ++t) {
            double best = 0.0;
            i64 best_from = -1;
            for (usize tau = lo; tau <= hi && tau <= t; ++tau) {
                const double ratio = std::log(static_cast<double>(tau) / period);
                const double candidate = score[t - tau] - tightness * ratio * ratio;
                if (best_from < 0 || candidate > best) {
                    best = candidate;
                    best_from = static_cast<i64>(t - tau);
                }
            }
            score[t] = local[t] + (best_from >= 0 ? best : 0.0);
            from[t] = best_from;
        }
        // The best final beat is the strongest of the last period, then follow the links back.
        usize last = n - 1;
        for (usize t = n > static_cast<usize>(period) ? n - static_cast<usize>(period) : 0; t < n; ++t) {
            if (score[t] > score[last]) last = t;
        }
        for (i64 t = static_cast<i64>(last); t >= 0; t = from[static_cast<usize>(t)]) {
            beats.push_back(static_cast<f64>(t) * hop_seconds);
            if (from[static_cast<usize>(t)] < 0) break;
        }
        std::reverse(beats.begin(), beats.end());
        return beats;
    }

    // ---- streaming visualizer ------------------------------------------------------------------------------------------------------------------------

    StreamingSpectrum::StreamingSpectrum(const StreamingSpectrumSettings &settings)
        : settings_([&] {
              StreamingSpectrumSettings s = settings;
              s.fft_size = std::max(s.fft_size, 16u);
              s.hop = std::max(s.hop, 1u);
              return s;
          }()),
          fft_(settings_.fft_size), window_(make_window(settings_.window, settings_.fft_size)) {
        ring_.assign(settings_.fft_size, 0.0f);
        frame_.assign(settings_.fft_size, 0.0f);
        re_.assign(fft_.bins(), 0.0f);
        im_.assign(fft_.bins(), 0.0f);
        magnitudes_.assign(fft_.bins(), 0.0f);
        previous_.assign(fft_.bins(), 0.0f);
    }

    u32 StreamingSpectrum::push(std::span<const f32> samples) {
        u32 computed = 0;
        double window_sum = 0.0;
        for (const f32 w : window_) window_sum += w;
        const f32 scale = window_sum > 0.0 ? static_cast<f32>(2.0 / window_sum) : 1.0f;
        for (const f32 s : samples) {
            ring_[written_ % settings_.fft_size] = s;
            ++written_;
            if (++since_ < settings_.hop || written_ < settings_.fft_size) continue;
            since_ = 0;
            for (u32 i = 0; i < settings_.fft_size; ++i) frame_[i] = ring_[(written_ - settings_.fft_size + i) % settings_.fft_size] * window_[i];
            fft_.forward(frame_.data(), re_.data(), im_.data());
            previous_ = magnitudes_;
            for (u32 k = 0; k < fft_.bins(); ++k) magnitudes_[k] = std::sqrt(re_[k] * re_[k] + im_[k] * im_[k]) * scale;
            ++computed;
        }
        pending_seconds_ += static_cast<f64>(computed) * settings_.hop / settings_.sample_rate;
        return computed;
    }

    SpectralFeatures StreamingSpectrum::features() const {
        return spectral_features(magnitudes_, settings_.fft_size, settings_.sample_rate, previous_);
    }

    void StreamingSpectrum::bars(u32 count, std::vector<f32> &levels, std::vector<f32> &peaks, f32 low_hz, f32 high_hz, f32 floor_db) {
        count = std::max(count, 1u);
        if (bar_levels_.size() != count) {
            bar_levels_.assign(count, 0.0f);
            bar_peaks_.assign(count, 0.0f);
            peak_age_.assign(count, 0.0f);
        }
        const f32 dt = static_cast<f32>(std::max(pending_seconds_, 1.0 / 240.0));
        pending_seconds_ = 0.0;
        const f32 up = 1.0f - std::exp(-dt / std::max(settings_.attack_seconds, 1e-4f)), down = 1.0f - std::exp(-dt / std::max(settings_.release_seconds, 1e-4f));
        const f32 bin_hz = static_cast<f32>(settings_.sample_rate) / static_cast<f32>(settings_.fft_size);
        const f32 high = std::min(high_hz, static_cast<f32>(settings_.sample_rate) * 0.5f);
        const f32 ratio = std::pow(high / std::max(low_hz, 1.0f), 1.0f / static_cast<f32>(count));
        f32 edge = low_hz;
        for (u32 i = 0; i < count; ++i) {
            const f32 next = edge * ratio;
            const u32 k0 = std::min(fft_.bins() - 1, static_cast<u32>(edge / bin_hz)), k1 = std::min(fft_.bins() - 1, std::max(k0, static_cast<u32>(next / bin_hz)));
            f32 peak = 0.0f;
            for (u32 k = k0; k <= k1; ++k) peak = std::max(peak, magnitudes_[k]);
            const f32 db = 20.0f * std::log10(std::max(peak, 1e-9f));
            const f32 target = std::clamp((db - floor_db) / -floor_db, 0.0f, 1.0f);
            bar_levels_[i] += (target - bar_levels_[i]) * (target > bar_levels_[i] ? up : down);
            if (bar_levels_[i] >= bar_peaks_[i]) {
                bar_peaks_[i] = bar_levels_[i];
                peak_age_[i] = 0.0f;
            } else {
                peak_age_[i] += dt;
                if (peak_age_[i] > settings_.peak_hold_seconds) bar_peaks_[i] = std::max(bar_levels_[i], bar_peaks_[i] - dt * 0.6f);
            }
            edge = next;
        }
        levels = bar_levels_;
        peaks = bar_peaks_;
    }

} // namespace SFT::Audio
