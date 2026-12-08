#include <Audio/EchoCancel.hpp>

#include <Audio/Fft.hpp>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>

namespace SFT::Audio {

    namespace {
        enum Param : u32 { Tail, Step, DoubleTalk };

        const ParameterInfo kParams[] = {
            {"tail", "ms", 16, 500, 128},
            {"step", "", 0.01f, 1.0f, 0.5f},
            {"double_talk", "", 0.1f, 4.0f, 1.0f},
        };

        constexpr u32 kHangoverBlocks = 6;
        constexpr u32 kSwapBlocks = 8; // the background filter must be clearly better for this many blocks in a row

        /// A filter in the frequency domain: one weight spectrum per partition of the echo path.
        struct Weights {
            std::vector<f32> re, im; // [partition][bin]
            void assign(usize n) {
                re.assign(n, 0.0f);
                im.assign(n, 0.0f);
            }
            void clear() {
                std::fill(re.begin(), re.end(), 0.0f);
                std::fill(im.begin(), im.end(), 0.0f);
            }
        };

        /// Everything one microphone channel needs: the two filters, the reference history and the block being collected.
        struct Channel {
            u32 block = 0, partitions = 0, bins = 0;
            Weights main, background;        // main: what is subtracted; background: always learning, replaces main when it does better
            std::vector<f32> x_re, x_im;     // ring of reference spectra, [slot][bin]
            std::vector<f32> power;          // sum over partitions of |X|^2 per bin
            std::vector<f32> ref_prev;       // previous reference block
            std::vector<f32> ref_peaks;      // peak of each of the last `partitions` reference blocks
            std::vector<f32> mic_block, ref_block, out_block, background_error;
            std::vector<f32> frame, y_re, y_im, e_re, e_im, scratch, y_time;
            u32 head = 0, position = 0, hangover = 0, wins = 0;
            f32 mic_energy = 1e-9f, err_energy = 1e-9f;
            f32 main_error = 1e-9f, background_error_energy = 1e-9f; // smoothed block energies
            f32 settled_ratio = 1.0f; // main's error over microphone energy on blocks that were allowed to adapt
            bool double_talk = false;
            bool converged = false;
        };
    } // namespace

    class EchoCanceller final : public detail::ParametricEffect {
      public:
        EchoCanceller() : ParametricEffect(kParams) {}

        [[nodiscard]] ustr name() const override { return "Echo canceller"_ustr; }
        [[nodiscard]] bool accepts_sidechain() const override { return true; }
        [[nodiscard]] u32 latency_frames() const override { return block_; }
        [[nodiscard]] u32 tail_frames() const override { return 0; }

        void on_prepare() override {
            block_ = 64;
            while (static_cast<f32>(block_) * 375.0f < sample_rate_) block_ *= 2; // about 2.7 ms
            fft_ = std::make_unique<Fft>(block_ * 2);
            const u32 partitions = std::max<u32>(1, static_cast<u32>(std::ceil(ms_to_samples(value(Tail)) / static_cast<f32>(block_))));
            channel_state_.assign(std::max(channels_, 1u), Channel{});
            for (Channel &c : channel_state_) {
                c.block = block_;
                c.partitions = partitions;
                c.bins = block_ + 1;
                const usize n = static_cast<usize>(partitions) * c.bins;
                c.main.assign(n);
                c.background.assign(n);
                c.x_re.assign(n, 0.0f);
                c.x_im.assign(n, 0.0f);
                c.power.assign(c.bins, 0.0f);
                c.ref_prev.assign(block_, 0.0f);
                c.ref_peaks.assign(partitions, 0.0f);
                c.mic_block.assign(block_, 0.0f);
                c.ref_block.assign(block_, 0.0f);
                c.out_block.assign(block_, 0.0f);
                c.background_error.assign(block_, 0.0f);
                c.frame.assign(block_ * 2, 0.0f);
                c.y_re.assign(c.bins, 0.0f);
                c.y_im.assign(c.bins, 0.0f);
                c.e_re.assign(c.bins, 0.0f);
                c.e_im.assign(c.bins, 0.0f);
                c.scratch.assign(fft_->real_scratch_size(), 0.0f);
                c.y_time.assign(block_ * 2, 0.0f);
            }
        }

        void reset() override {
            for (Channel &c : channel_state_) {
                c.main.clear();
                c.background.clear();
                std::fill(c.x_re.begin(), c.x_re.end(), 0.0f);
                std::fill(c.x_im.begin(), c.x_im.end(), 0.0f);
                std::fill(c.power.begin(), c.power.end(), 0.0f);
                std::fill(c.ref_prev.begin(), c.ref_prev.end(), 0.0f);
                std::fill(c.ref_peaks.begin(), c.ref_peaks.end(), 0.0f);
                std::fill(c.out_block.begin(), c.out_block.end(), 0.0f);
                c.position = c.head = c.hangover = c.wins = 0;
                c.converged = false;
                c.settled_ratio = 1.0f;
                c.mic_energy = c.err_energy = c.main_error = c.background_error_energy = 1e-9f;
            }
            erle_.store(0.0f, std::memory_order_relaxed);
        }

        void process(AudioBuffer &buffer) override {
            (void)take_dirty();
            const u32 channels = std::min(active_channels(buffer), static_cast<u32>(channel_state_.size()));
            const u32 frames = buffer.frames();
            const bool has_reference = sidechain_ != nullptr && sidechain_->channels() > 0 && sidechain_->frames() >= frames;
            const f32 step = value(Step), threshold = value(DoubleTalk);
            for (u32 c = 0; c < channels; ++c) {
                Channel &ch = channel_state_[c];
                f32 *mic = buffer.data(c);
                const f32 *ref = has_reference ? sidechain_->data(std::min(c, sidechain_->channels() - 1)) : nullptr;
                for (u32 i = 0; i < frames; ++i) {
                    const f32 out = ch.out_block[ch.position];
                    ch.mic_block[ch.position] = mic[i];
                    ch.ref_block[ch.position] = ref != nullptr ? ref[i] : 0.0f;
                    mic[i] = out;
                    if (++ch.position == ch.block) {
                        run_block(ch, step, threshold, ref != nullptr);
                        ch.position = 0;
                    }
                }
            }
            if (channels > 0) {
                const Channel &first = channel_state_[0];
                erle_.store(10.0f * std::log10(first.mic_energy / first.err_energy), std::memory_order_relaxed);
                double_talk_.store(first.double_talk, std::memory_order_relaxed);
            }
        }

        void meters(std::vector<Property> &out) const override {
            out.push_back(Property::real("echo_return_loss_enhancement", erle_.load(std::memory_order_relaxed), "dB"));
            out.push_back(Property::boolean("double_talk", double_talk_.load(std::memory_order_relaxed)));
        }

      private:
        // The echo estimate of `weights` for the newest block: every partition's weights times the reference spectrum that many blocks ago.
        void estimate(Channel &ch, const Weights &weights) {
            const u32 bins = ch.bins, P = ch.partitions;
            std::fill(ch.y_re.begin(), ch.y_re.end(), 0.0f);
            std::fill(ch.y_im.begin(), ch.y_im.end(), 0.0f);
            for (u32 p = 0; p < P; ++p) {
                const u32 slot = (ch.head + P - p) % P;
                const f32 *xr = ch.x_re.data() + static_cast<usize>(slot) * bins, *xi = ch.x_im.data() + static_cast<usize>(slot) * bins;
                const f32 *wr = weights.re.data() + static_cast<usize>(p) * bins, *wi = weights.im.data() + static_cast<usize>(p) * bins;
                for (u32 k = 0; k < bins; ++k) {
                    ch.y_re[k] += xr[k] * wr[k] - xi[k] * wi[k];
                    ch.y_im[k] += xr[k] * wi[k] + xi[k] * wr[k];
                }
            }
            fft_->inverse_real(ch.y_re.data(), ch.y_im.data(), ch.y_time.data(), ch.scratch.data());
        }

        // Per-bin normalised LMS on the frequency-domain error `error` (one block, time domain), then the gradient constraint: back to
        // time, keep each partition's first block of taps, forward again.
        void adapt(Channel &ch, Weights &weights, const f32 *error, f32 step) {
            const u32 B = ch.block, bins = ch.bins, P = ch.partitions;
            std::fill(ch.frame.begin(), ch.frame.begin() + B, 0.0f);
            std::memcpy(ch.frame.data() + B, error, B * sizeof(f32));
            fft_->forward_real(ch.frame.data(), ch.e_re.data(), ch.e_im.data(), ch.scratch.data());
            f32 mean_power = 0.0f;
            for (u32 k = 0; k < bins; ++k) mean_power += ch.power[k];
            const f32 floor = 1e-9f + 1e-3f * mean_power / static_cast<f32>(bins);
            for (u32 p = 0; p < P; ++p) {
                const u32 slot = (ch.head + P - p) % P;
                const f32 *xr = ch.x_re.data() + static_cast<usize>(slot) * bins, *xi = ch.x_im.data() + static_cast<usize>(slot) * bins;
                f32 *wr = weights.re.data() + static_cast<usize>(p) * bins, *wi = weights.im.data() + static_cast<usize>(p) * bins;
                for (u32 k = 0; k < bins; ++k) {
                    const f32 scale = step / (ch.power[k] + floor);
                    wr[k] += scale * (xr[k] * ch.e_re[k] + xi[k] * ch.e_im[k]);
                    wi[k] += scale * (xr[k] * ch.e_im[k] - xi[k] * ch.e_re[k]);
                }
                std::copy(wr, wr + bins, ch.y_re.begin());
                std::copy(wi, wi + bins, ch.y_im.begin());
                fft_->inverse_real(ch.y_re.data(), ch.y_im.data(), ch.frame.data(), ch.scratch.data());
                std::fill(ch.frame.begin() + B, ch.frame.end(), 0.0f);
                fft_->forward_real(ch.frame.data(), wr, wi, ch.scratch.data());
            }
        }

        void run_block(Channel &ch, f32 step, f32 threshold, bool has_reference) {
            const u32 B = ch.block, bins = ch.bins, P = ch.partitions;

            // The newest reference spectrum: [previous block, this block].
            std::memcpy(ch.frame.data(), ch.ref_prev.data(), B * sizeof(f32));
            std::memcpy(ch.frame.data() + B, ch.ref_block.data(), B * sizeof(f32));
            std::memcpy(ch.ref_prev.data(), ch.ref_block.data(), B * sizeof(f32));
            ch.head = (ch.head + 1) % P;
            f32 *newest_re = ch.x_re.data() + static_cast<usize>(ch.head) * bins;
            f32 *newest_im = ch.x_im.data() + static_cast<usize>(ch.head) * bins;
            // The slot being overwritten leaves the power sum, the new one joins it.
            for (u32 k = 0; k < bins; ++k) ch.power[k] -= newest_re[k] * newest_re[k] + newest_im[k] * newest_im[k];
            fft_->forward_real(ch.frame.data(), newest_re, newest_im, ch.scratch.data());
            for (u32 k = 0; k < bins; ++k) ch.power[k] = std::max(0.0f, ch.power[k]) + newest_re[k] * newest_re[k] + newest_im[k] * newest_im[k];

            f32 ref_peak = 0.0f, mic_peak = 0.0f, mic_energy = 0.0f;
            for (u32 i = 0; i < B; ++i) {
                ref_peak = std::max(ref_peak, std::fabs(ch.ref_block[i]));
                mic_peak = std::max(mic_peak, std::fabs(ch.mic_block[i]));
                mic_energy += ch.mic_block[i] * ch.mic_block[i];
            }
            ch.ref_peaks[ch.head] = ref_peak;
            f32 history_peak = 0.0f;
            for (const f32 p : ch.ref_peaks) history_peak = std::max(history_peak, p);

            // What the microphone heard minus the echo each filter predicts. Without a reference nothing is subtracted.
            f32 err_energy = 0.0f, background_energy = 0.0f;
            if (has_reference) {
                estimate(ch, ch.main);
                for (u32 i = 0; i < B; ++i) {
                    const f32 e = ch.mic_block[i] - ch.y_time[B + i];
                    ch.out_block[i] = e;
                    err_energy += e * e;
                }
                estimate(ch, ch.background);
                for (u32 i = 0; i < B; ++i) {
                    const f32 e = ch.mic_block[i] - ch.y_time[B + i];
                    ch.background_error[i] = e;
                    background_energy += e * e;
                }
            } else {
                for (u32 i = 0; i < B; ++i) ch.out_block[i] = ch.mic_block[i];
                err_energy = mic_energy;
            }
            ch.mic_energy += (mic_energy + 1e-9f - ch.mic_energy) * 0.05f;
            ch.err_energy += (err_energy + 1e-9f - ch.err_energy) * 0.05f;
            if (!has_reference || history_peak < 1e-4f) return;

            // The background filter always learns, so it follows a room that changed even while the main filter is held. When it is
            // clearly doing better for several blocks it becomes the main filter. (A talker spoils the background filter, not the main
            // one, so the swap does not fire for double talk.)
            ch.main_error += (err_energy - ch.main_error) * 0.2f;
            ch.background_error_energy += (background_energy - ch.background_error_energy) * 0.2f;
            adapt(ch, ch.background, ch.background_error.data(), step);
            if (ch.background_error_energy < 0.1f * ch.main_error && ch.main_error > 1e-9f) {
                if (++ch.wins >= kSwapBlocks) {
                    ch.main.re = ch.background.re;
                    ch.main.im = ch.background.im;
                    ch.wins = 0;
                    ch.converged = false;
                    ch.settled_ratio = 1.0f;
                    ch.hangover = 0;
                    ch.main_error = ch.background_error_energy;
                }
            } else {
                ch.wins = 0;
            }

            // Double talk, two ways. Geigel: the microphone is louder than the far end could explain. Once the main filter has converged:
            // a block whose error is a large part of the microphone signal is the near end talking (an echo-only block leaves a
            // thousandth). Either freezes the main filter, with a hangover, so the talker is not learned away.
            const f32 error_ratio = err_energy / (mic_energy + 1e-9f);
            if (mic_peak > threshold * history_peak || (ch.converged && error_ratio > 0.1f)) ch.hangover = kHangoverBlocks;
            ch.double_talk = ch.hangover > 0;
            if (ch.hangover > 0) --ch.hangover;
            if (ch.double_talk) return;
            ch.settled_ratio += (error_ratio - ch.settled_ratio) * 0.1f;
            ch.converged = ch.settled_ratio < 0.1f;
            adapt(ch, ch.main, ch.out_block.data(), step);
        }

        u32 block_ = 128;
        std::unique_ptr<Fft> fft_;
        std::vector<Channel> channel_state_;
        std::atomic<f32> erle_{0.0f};
        std::atomic<bool> double_talk_{false};
    };

    std::unique_ptr<AudioEffect> make_echo_canceller() { return std::make_unique<EchoCanceller>(); }
    std::span<const ParameterInfo> echo_canceller_parameters() { return kParams; }

} // namespace SFT::Audio
