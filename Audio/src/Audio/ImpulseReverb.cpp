#include <Audio/AcousticReverb.hpp>

#include <Audio/Fft.hpp>
#include <Audio/Resample.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <mutex>

namespace SFT::Audio {

    namespace {
        enum Param : u32 { Gain, Fade };
        const ParameterInfo kParams[] = {{"gain", "dB", -24, 24, 0}, {"fade", "ms", 10, 2000, 250}};

        constexpr u32 kMaxOutputs = 16;
        constexpr f32 kMaxSeconds = 10.0f; // longest response the input history covers

        /// A response transformed for one partition size: `re`/`im` hold [channel][partition][bin].
        struct Prepared {
            u32 channels = 0, partitions = 0, bins = 0;
            u32 frames = 0;
            std::vector<f32> re, im;
            [[nodiscard]] usize offset(u32 channel, u32 partition) const { return (static_cast<usize>(channel) * partitions + partition) * bins; }
        };

        std::shared_ptr<const Prepared> build_prepared(const SampleBuffer &raw, u32 partition, u32 rate, const Fft &fft) {
            if (!raw.samples || raw.channels == 0 || raw.frames() == 0) return nullptr;
            std::shared_ptr<SampleBuffer> converted;
            const SampleBuffer *source = &raw;
            if (raw.sample_rate != rate) {
                converted = resample(raw, rate);
                if (!converted || !converted->samples) return nullptr;
                source = converted.get();
            }
            auto prepared = std::make_shared<Prepared>();
            const u32 channels = std::min(source->channels, kMaxOutputs);
            const u32 cap = static_cast<u32>(kMaxSeconds * static_cast<f32>(rate) / static_cast<f32>(partition));
            prepared->channels = channels;
            prepared->bins = partition + 1;
            prepared->frames = static_cast<u32>(std::min<u64>(source->frames(), static_cast<u64>(cap) * partition));
            prepared->partitions = std::max(1u, std::min(cap, (prepared->frames + partition - 1) / partition));
            prepared->re.assign(static_cast<usize>(channels) * prepared->partitions * prepared->bins, 0.0f);
            prepared->im.assign(prepared->re.size(), 0.0f);
            std::vector<f32> block(partition * 2), scratch(fft.real_scratch_size());
            for (u32 c = 0; c < channels; ++c) {
                for (u32 p = 0; p < prepared->partitions; ++p) {
                    std::fill(block.begin(), block.end(), 0.0f);
                    for (u32 i = 0; i < partition; ++i) {
                        const u64 index = static_cast<u64>(p) * partition + i;
                        if (index < prepared->frames) block[i] = (*source->samples)[index * source->channels + c];
                    }
                    const usize at = prepared->offset(c, p);
                    fft.forward_real(block.data(), prepared->re.data() + at, prepared->im.data() + at, scratch.data());
                }
            }
            return prepared;
        }
    } // namespace

    /// What the effect and whoever feeds it share. The feeder transforms responses on its own thread; the audio thread only ever swaps in a finished one.
    struct ImpulseReverbEffect::State {
        std::mutex mutex;
        std::shared_ptr<const SampleBuffer> raw;
        std::shared_ptr<const Prepared> prepared;
        std::shared_ptr<const Fft> fft;
        std::atomic<u64> generation{0};
        std::atomic<u32> partition{0};
        std::atomic<u32> rate{0};
        std::atomic<u32> tail{0};
    };

    /// Everything the audio thread owns.
    struct ImpulseReverbEffect::Audio {
        u32 partition = 0, bins = 0, history_capacity = 0;
        std::shared_ptr<const Fft> fft;
        std::vector<f32> history_re, history_im; // [slot][bin]
        u32 head = 0;
        std::vector<f32> previous_input, input, frame, scratch, acc_re, acc_im, wet_a, wet_b;
        std::array<std::vector<f32>, kMaxOutputs> ring; // 2 * partition per output channel
        u32 fill = 0, ring_read = 0, ring_count = 0;
        std::shared_ptr<const Prepared> current, previous;
        f32 fade_position = 1.0f;
        u64 seen_generation = 0;
        std::atomic<f32> fade_meter{1.0f};
    };

    ImpulseReverbEffect::ImpulseReverbEffect() : ImpulseReverbEffect(std::make_shared<State>()) {}

    ImpulseReverbEffect::ImpulseReverbEffect(std::shared_ptr<State> state) : ParametricEffect(kParams), state_(std::move(state)), audio_(std::make_unique<Audio>()) {}

    ImpulseReverbEffect::~ImpulseReverbEffect() = default;

    void ImpulseReverbEffect::set_impulse(State &state, std::shared_ptr<const SampleBuffer> impulse) {
        std::scoped_lock lock(state.mutex);
        state.raw = std::move(impulse);
        const u32 partition = state.partition.load(std::memory_order_acquire);
        if (partition != 0 && state.fft) {
            state.prepared = state.raw ? build_prepared(*state.raw, partition, state.rate.load(std::memory_order_acquire), *state.fft) : nullptr;
            state.tail.store(state.prepared ? state.prepared->frames : 0, std::memory_order_release);
        }
        state.generation.fetch_add(1, std::memory_order_acq_rel);
    }

    void ImpulseReverbEffect::set_impulse(std::shared_ptr<const SampleBuffer> impulse) { set_impulse(*state_, std::move(impulse)); }

    std::shared_ptr<const SampleBuffer> ImpulseReverbEffect::impulse() const {
        std::scoped_lock lock(state_->mutex);
        return state_->raw;
    }

    void ImpulseReverbEffect::on_prepare() {
        audio_ = std::make_unique<Audio>();
        Audio &a = *audio_;
        a.partition = 64;
        while (static_cast<f32>(a.partition) * 100.0f < sample_rate_ && a.partition < 4096) a.partition <<= 1;
        a.bins = a.partition + 1;
        a.fft = std::make_shared<Fft>(a.partition * 2);
        a.history_capacity = static_cast<u32>(kMaxSeconds * sample_rate_ / static_cast<f32>(a.partition)) + 2;
        a.history_re.assign(static_cast<usize>(a.history_capacity) * a.bins, 0.0f);
        a.history_im.assign(a.history_re.size(), 0.0f);
        a.previous_input.assign(a.partition, 0.0f);
        a.input.assign(a.partition, 0.0f);
        a.frame.assign(a.partition * 2, 0.0f);
        a.scratch.assign(a.fft->real_scratch_size(), 0.0f);
        a.acc_re.assign(a.bins, 0.0f);
        a.acc_im.assign(a.bins, 0.0f);
        a.wet_a.assign(a.partition, 0.0f);
        a.wet_b.assign(a.partition, 0.0f);
        for (auto &ring : a.ring) ring.assign(static_cast<usize>(a.partition) * 2, 0.0f);
        a.ring_count = a.partition; // one partition of latency: silence first
        {
            std::scoped_lock lock(state_->mutex);
            state_->fft = a.fft;
            state_->rate.store(static_cast<u32>(sample_rate_), std::memory_order_release);
            state_->partition.store(a.partition, std::memory_order_release);
            state_->prepared = state_->raw ? build_prepared(*state_->raw, a.partition, static_cast<u32>(sample_rate_), *a.fft) : nullptr;
            state_->tail.store(state_->prepared ? state_->prepared->frames : 0, std::memory_order_release);
            state_->generation.fetch_add(1, std::memory_order_acq_rel);
        }
    }

    void ImpulseReverbEffect::reset() {
        Audio &a = *audio_;
        std::fill(a.history_re.begin(), a.history_re.end(), 0.0f);
        std::fill(a.history_im.begin(), a.history_im.end(), 0.0f);
        std::fill(a.previous_input.begin(), a.previous_input.end(), 0.0f);
        std::fill(a.input.begin(), a.input.end(), 0.0f);
        for (auto &ring : a.ring) std::fill(ring.begin(), ring.end(), 0.0f);
        a.fill = a.ring_read = 0;
        a.ring_count = a.partition;
        a.head = 0;
    }

    u32 ImpulseReverbEffect::latency_frames() const { return audio_->partition; }
    u32 ImpulseReverbEffect::tail_frames() const { return state_->tail.load(std::memory_order_acquire) + audio_->partition; }

    void ImpulseReverbEffect::meters(std::vector<Property> &out) const {
        const u32 tail = state_->tail.load(std::memory_order_acquire);
        const u32 rate = std::max(state_->rate.load(std::memory_order_acquire), 1u);
        out.push_back(Property::real("response_seconds", static_cast<f64>(tail) / rate, "s"));
        out.push_back(Property::real("crossfade", audio_->fade_meter.load(std::memory_order_relaxed)));
    }

    void ImpulseReverbEffect::process(AudioBuffer &buffer) {
        (void)take_dirty();
        Audio &a = *audio_;
        if (!a.fft) return;
        // Pick up a response the feeder finished (never waits for the lock: try again next block).
        const u64 generation = state_->generation.load(std::memory_order_acquire);
        if (generation != a.seen_generation && state_->mutex.try_lock()) {
            std::shared_ptr<const Prepared> next = state_->prepared;
            state_->mutex.unlock();
            a.seen_generation = generation;
            if (next != a.current) {
                a.previous = std::move(a.current);
                a.current = std::move(next);
                a.fade_position = a.previous && a.current ? 0.0f : 1.0f;
                if (!a.current || !a.previous) a.previous.reset();
            }
        }
        const u32 channels = active_channels(buffer);
        const u32 frames = buffer.frames();
        const f32 gain = std::pow(10.0f, value(Gain) / 20.0f);
        const f32 fade_blocks = std::max(1.0f, value(Fade) * 0.001f * sample_rate_ / static_cast<f32>(a.partition));
        const u32 ring_size = a.partition * 2;
        for (u32 i = 0; i < frames; ++i) {
            f32 mono = 0.0f;
            for (u32 c = 0; c < channels; ++c) mono += buffer.data(c)[i];
            a.input[a.fill++] = mono;
            // Output: what the convolver finished one partition ago.
            for (u32 c = 0; c < channels; ++c) {
                const std::shared_ptr<const Prepared> &p = a.current;
                f32 sample = 0.0f;
                if (a.ring_count > 0 && p && p->channels > 0) {
                    const u32 source = p->channels == 1 ? 0 : (c < p->channels ? c : kMaxOutputs);
                    if (source < kMaxOutputs) sample = a.ring[source][a.ring_read] * gain;
                }
                buffer.data(c)[i] = sample;
            }
            if (a.ring_count > 0) {
                a.ring_read = (a.ring_read + 1) % ring_size;
                --a.ring_count;
            }
            if (a.fill == a.partition) {
                run_block(fade_blocks);
                a.fill = 0;
            }
        }
    }

    void ImpulseReverbEffect::run_block(f32 fade_blocks) {
        Audio &a = *audio_;
        const u32 P = a.partition, bins = a.bins, cap = a.history_capacity;
        std::copy(a.previous_input.begin(), a.previous_input.end(), a.frame.begin());
        std::copy(a.input.begin(), a.input.end(), a.frame.begin() + P);
        std::copy(a.input.begin(), a.input.end(), a.previous_input.begin());
        a.head = (a.head + 1) % cap;
        a.fft->forward_real(a.frame.data(), a.history_re.data() + static_cast<usize>(a.head) * bins, a.history_im.data() + static_cast<usize>(a.head) * bins, a.scratch.data());

        const auto convolve = [&](const Prepared &p, u32 channel, std::vector<f32> &out) {
            std::fill(a.acc_re.begin(), a.acc_re.end(), 0.0f);
            std::fill(a.acc_im.begin(), a.acc_im.end(), 0.0f);
            const u32 count = std::min(p.partitions, cap);
            for (u32 k = 0; k < count; ++k) {
                const u32 slot = (a.head + cap - k) % cap;
                const f32 *xr = a.history_re.data() + static_cast<usize>(slot) * bins, *xi = a.history_im.data() + static_cast<usize>(slot) * bins;
                const usize at = p.offset(channel, k);
                const f32 *hr = p.re.data() + at, *hi = p.im.data() + at;
                for (u32 b = 0; b < bins; ++b) {
                    a.acc_re[b] += xr[b] * hr[b] - xi[b] * hi[b];
                    a.acc_im[b] += xr[b] * hi[b] + xi[b] * hr[b];
                }
            }
            a.fft->inverse_real(a.acc_re.data(), a.acc_im.data(), a.frame.data(), a.scratch.data());
            std::copy(a.frame.begin() + P, a.frame.end(), out.begin());
        };

        const bool fading = a.previous && a.current && a.fade_position < 1.0f;
        const f32 fade_start = a.fade_position, fade_end = std::min(1.0f, a.fade_position + 1.0f / fade_blocks);
        const u32 ring_size = P * 2;
        const u32 outputs = a.current ? a.current->channels : 0;
        for (u32 o = 0; o < outputs; ++o) {
            convolve(*a.current, o, a.wet_a);
            if (fading) {
                // The outgoing response (mono ones feed every channel; otherwise the same channel index).
                const u32 other = a.previous->channels == 1 ? 0 : std::min(o, a.previous->channels - 1);
                convolve(*a.previous, other, a.wet_b);
            }
            for (u32 i = 0; i < P; ++i) {
                f32 sample = a.wet_a[i];
                if (fading) {
                    const f32 g = fade_start + (fade_end - fade_start) * (static_cast<f32>(i) / static_cast<f32>(P));
                    const f32 w = std::sin(g * 1.5707963f); // equal power
                    const f32 v = std::cos(g * 1.5707963f);
                    sample = a.wet_a[i] * w + a.wet_b[i] * v;
                }
                a.ring[o][(a.ring_read + a.ring_count + i) % ring_size] = sample;
            }
        }
        a.ring_count += P;
        if (fading) {
            a.fade_position = fade_end;
            if (a.fade_position >= 1.0f) a.previous.reset();
        }
        a.fade_meter.store(a.fade_position, std::memory_order_relaxed);
    }

    std::unique_ptr<ImpulseReverbEffect> make_impulse_reverb_effect(std::shared_ptr<const SampleBuffer> impulse) {
        auto effect = std::make_unique<ImpulseReverbEffect>();
        if (impulse) effect->set_impulse(std::move(impulse));
        return effect;
    }

    std::span<const ParameterInfo> impulse_reverb_parameters() { return kParams; }

} // namespace SFT::Audio
