#include <Audio/Source.hpp>

#include <Audio/Kernels.hpp>

#include <Async/SpscRingBuffer.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>

namespace SFT::Audio {

    // ---- BufferSource ----------------------------------------------------------------------------------------

    BufferSource::BufferSource(std::shared_ptr<const SampleBuffer> buffer, u32 output_rate, bool loop)
        : buffer_(std::move(buffer)), output_rate_(output_rate), loop_(loop) {
        finished_ = !buffer_ || buffer_->frames() == 0;
    }

    f32 BufferSource::sample_at(i64 frame, u32 channel) const noexcept {
        const i64 frames = static_cast<i64>(buffer_->frames());
        if (loop_) {
            frame %= frames;
            if (frame < 0) {
                frame += frames;
            }
        } else if (frame < 0 || frame >= frames) {
            return 0.0f;
        }
        return (*buffer_->samples)[static_cast<usize>(frame) * buffer_->channels + channel];
    }

    u32 BufferSource::read(AudioBuffer &out, u32 frames) {
        if (finished_) {
            return 0;
        }
        const i64 length = static_cast<i64>(buffer_->frames());
        const f64 step = static_cast<f64>(rate_) * static_cast<f64>(buffer_->sample_rate) / static_cast<f64>(output_rate_);
        const u32 channels = std::min(buffer_->channels, out.channels());
        const u32 stride = buffer_->channels;
        const f32 *base = buffer_->samples->data();
        u32 produced = 0;

        // The common case by far: the sound plays at its own rate from a whole-frame position. There is nothing to
        // interpolate, so copy straight out of the interleaved data (wrapping for loops).
        if (std::fabs(step - 1.0) < 1e-9 && position_ == std::floor(position_)) {
            i64 position = static_cast<i64>(position_);
            while (produced < frames) {
                if (position >= length) {
                    if (!loop_) {
                        finished_ = true;
                        break;
                    }
                    position %= length;
                }
                const u32 n = static_cast<u32>(std::min<i64>(frames - produced, length - position));
                out.load_interleaved(std::span<const f32>{base + static_cast<usize>(position) * stride, static_cast<usize>(n) * stride}, stride, produced);
                position += n;
                produced += n;
            }
            position_ = static_cast<f64>(position);
            if (loop_ && position_ >= static_cast<f64>(length)) {
                position_ = std::fmod(position_, static_cast<f64>(length));
            }
            return produced;
        }

        const f64 length_f = static_cast<f64>(length);
        for (; produced < frames; ++produced) {
            if (!loop_ && position_ >= length_f) {
                finished_ = true;
                break;
            }
            const i64 i1 = static_cast<i64>(position_); // position_ is never negative, so this is the floor
            const f32 t = static_cast<f32>(position_ - static_cast<f64>(i1));
            if (i1 >= 1 && i1 + 2 < length) {
                // Interior: all four neighbors are in range, so index the data directly.
                const f32 *p = base + static_cast<usize>(i1 - 1) * stride;
                for (u32 c = 0; c < channels; ++c) {
                    // Catmull-Rom cubic through the four neighboring frames.
                    const f32 p0 = p[c], p1 = p[stride + c], p2 = p[2 * static_cast<usize>(stride) + c], p3 = p[3 * static_cast<usize>(stride) + c];
                    out.data(c)[produced] = Kernels::catmull_rom(p0, p1, p2, p3, t);
                }
            } else {
                for (u32 c = 0; c < channels; ++c) {
                    const f32 p0 = sample_at(i1 - 1, c), p1 = sample_at(i1, c), p2 = sample_at(i1 + 1, c), p3 = sample_at(i1 + 2, c);
                    out.data(c)[produced] = Kernels::catmull_rom(p0, p1, p2, p3, t);
                }
            }
            position_ += step;
            if (loop_ && position_ >= length_f) {
                position_ -= length_f;
                if (position_ >= length_f) {
                    position_ = std::fmod(position_, length_f);
                }
            }
        }
        return produced;
    }

    BufferSource::BlockPlan BufferSource::plan_block(u32 frames) {
        BlockPlan plan;
        plan.loop = loop_;
        if (finished_ || frames == 0) {
            return plan;
        }
        const f64 length = static_cast<f64>(buffer_->frames());
        const f64 step = static_cast<f64>(rate_) * static_cast<f64>(buffer_->sample_rate) / static_cast<f64>(output_rate_);
        const f64 whole = std::floor(position_);
        plan.base = static_cast<i64>(whole);
        plan.frac = static_cast<f32>(position_ - whole);
        plan.step = static_cast<f32>(step);
        plan.valid_frames = frames;
        if (!loop_ && position_ + step * static_cast<f64>(frames - 1) >= length) {
            // The sound ends inside this block: count the frames that start before the end.
            const f64 remaining = length - position_;
            const f64 count = step > 0.0 ? std::ceil(remaining / step) : 0.0;
            plan.valid_frames = static_cast<u32>(std::clamp(count, 0.0, static_cast<f64>(frames)));
            finished_ = true;
        }
        position_ += step * static_cast<f64>(plan.valid_frames);
        if (loop_ && position_ >= length) {
            position_ = std::fmod(position_, length);
        }
        return plan;
    }

    bool BufferSource::skip(u64 frames) {
        const f64 step = static_cast<f64>(rate_) * static_cast<f64>(buffer_->sample_rate) / static_cast<f64>(output_rate_);
        position_ += step * static_cast<f64>(frames);
        const f64 length = static_cast<f64>(buffer_->frames());
        if (length <= 0.0) {
            finished_ = true;
        } else if (loop_) {
            position_ = std::fmod(position_, length);
        } else if (position_ >= length) {
            finished_ = true;
        }
        return true;
    }

    bool BufferSource::seek_frames(u64 frame) {
        position_ = static_cast<f64>(frame);
        finished_ = !loop_ && frame >= buffer_->frames();
        return true;
    }

    void BufferSource::seek_seconds(f64 seconds) noexcept {
        position_ = std::max(0.0, seconds * static_cast<f64>(buffer_->sample_rate));
        finished_ = !loop_ && position_ >= static_cast<f64>(buffer_->frames());
    }

    SourceInfo DataSource::inspect() const {
        SourceInfo info;
        info.kind = kind();
        info.channels = channel_count();
        info.sample_rate = sample_rate();
        info.native_rate = native_rate();
        info.layout = describe_layout(channel_layout());
        info.seekable = seekable();
        info.live = live();
        info.supports_rate = supports_rate();
        info.finished = finished();
        info.position_frames = position_frames();
        info.length_frames = length_frames();
        const f64 rate = static_cast<f64>(std::max(info.native_rate, 1u));
        info.position_seconds = static_cast<f64>(info.position_frames) / rate;
        info.duration_seconds = static_cast<f64>(info.length_frames) / rate;
        describe(info);
        return info;
    }

    void BufferSource::describe(SourceInfo &info) const {
        info.details.push_back(Property::boolean("looping", loop_));
        info.details.push_back(Property::real("playback_rate", rate_));
        info.details.push_back(Property::integer("data_sample_rate", buffer_->sample_rate, "Hz"));
        info.details.push_back(Property::integer("markers", static_cast<i64>(buffer_->markers.size())));
        info.details.push_back(Property::boolean("has_loop_region", buffer_->loop.has_value()));
        if (buffer_->loop) {
            info.details.push_back(Property::integer("loop_start_frames", static_cast<i64>(buffer_->loop->start)));
            info.details.push_back(Property::integer("loop_end_frames", static_cast<i64>(buffer_->loop->end)));
        }
        info.details.push_back(Property::integer("memory_bytes", buffer_->samples ? static_cast<i64>(buffer_->samples->size() * sizeof(f32)) : 0, "bytes"));
    }

    void RateConverter::describe(SourceInfo &info) const {
        info.details.push_back(Property::real("playback_rate", rate_));
        info.details.push_back(Property::real("rate_ratio", ratio_));
        info.details.push_back(Property::integer("buffered_input_frames", static_cast<i64>(input_length_ > static_cast<u64>(input_position_) ? input_length_ - static_cast<u64>(input_position_) : 0)));
        info.details.push_back(Property::integer("interpolator_taps", 16));
        info.inputs.push_back(inner_->inspect());
    }

    f64 BufferSource::position_seconds() const noexcept {
        return position_ / static_cast<f64>(buffer_->sample_rate);
    }

    // ---- fractional-delay interpolation ----------------------------------------------------------------------------
    //
    // Reading a stream at a position between its frames (a different rate, a pitch change, clock-drift correction) needs an
    // interpolator whose frequency response is flat up to nearly the Nyquist frequency, or the top of the spectrum droops:
    // exactly where ultra-high-rate material keeps its ultrasonic content. A 4-point cubic loses several dB well below
    // Nyquist; this one is a 16-tap Kaiser-windowed sinc in a 512-phase table (linear between phases), flat to about 0.9 of
    // Nyquist and down to about -60 dB at it.

    namespace {
        constexpr int kSincTaps = 16;
        constexpr int kSincHistory = 7;                     // frames needed before the base frame
        constexpr int kSincAhead = kSincTaps - kSincHistory - 1; // frames needed after it (8: base + 8 is the last tap)
        constexpr int kSincPhases = 512;

        f64 bessel_i0(f64 x) noexcept {
            f64 sum = 1.0, term = 1.0;
            for (int k = 1; k < 40; ++k) {
                term *= (x / (2.0 * k)) * (x / (2.0 * k));
                sum += term;
            }
            return sum;
        }

        struct SincTable {
            // [phase 0..kSincPhases][tap]; one extra phase so interpolating between phases never reads past the end.
            std::array<f32, static_cast<usize>(kSincPhases + 1) * kSincTaps> weights{};

            SincTable() {
                constexpr f64 pi = 3.14159265358979323846;
                constexpr f64 cutoff = 0.95; // of Nyquist
                constexpr f64 beta = 9.0;
                const f64 norm = bessel_i0(beta);
                for (int p = 0; p <= kSincPhases; ++p) {
                    const f64 delay = static_cast<f64>(p) / kSincPhases;
                    f64 sum = 0.0;
                    f64 row[kSincTaps];
                    for (int k = 0; k < kSincTaps; ++k) {
                        const f64 u = static_cast<f64>(k - kSincHistory) - delay; // tap position relative to the output position
                        const f64 x = pi * cutoff * u;
                        const f64 sinc = std::fabs(x) < 1e-9 ? 1.0 : std::sin(x) / x;
                        const f64 r = u / (kSincTaps / 2.0);
                        const f64 window = std::fabs(r) < 1.0 ? bessel_i0(beta * std::sqrt(1.0 - r * r)) / norm : 0.0;
                        row[k] = cutoff * sinc * window;
                        sum += row[k];
                    }
                    for (int k = 0; k < kSincTaps; ++k) {
                        weights[static_cast<usize>(p) * kSincTaps + k] = static_cast<f32>(row[k] / sum); // unity gain at DC
                    }
                }
            }
        };

        /// Built once (on first use, which the constructors below force so the audio thread never pays for it).
        const SincTable &sinc_table() {
            static const SincTable table;
            return table;
        }

        /// The value `t` (0..1) of the way from `samples[kSincHistory]` to the next frame; `samples` are the 16 frames around it.
        inline f32 sinc_interpolate(const f32 *samples, f32 t, const SincTable &table) noexcept {
            const f32 scaled = t * static_cast<f32>(kSincPhases);
            const int phase = std::min(static_cast<int>(scaled), kSincPhases - 1);
            const f32 fraction = scaled - static_cast<f32>(phase);
            const f32 *a = table.weights.data() + static_cast<usize>(phase) * kSincTaps;
            const f32 *b = a + kSincTaps;
            f32 sum = 0.0f;
            for (int k = 0; k < kSincTaps; ++k) {
                sum += samples[k] * (a[k] + (b[k] - a[k]) * fraction);
            }
            return sum;
        }
    } // namespace

    // ---- RateConverter -----------------------------------------------------------------------------------------

    RateConverter::RateConverter(std::shared_ptr<DataSource> inner, u32 max_block_frames, u32 engine_rate) : inner_(std::move(inner)) {
        (void)sinc_table();
        if (engine_rate > 0 && inner_->sample_rate() > 0) {
            ratio_ = static_cast<f64>(inner_->sample_rate()) / static_cast<f64>(engine_rate);
        }
        // Room for the largest block at the largest supported step (8x pitch, times the rate ratio when the source runs faster than
        // the engine: a 384 kHz source on a 44.1 kHz engine reads 8.7 input frames per output frame) plus the interpolation taps.
        const u32 reach = 8 * std::max<u32>(1, static_cast<u32>(std::ceil(ratio_)));
        input_.resize(std::max(inner_->channel_count(), 1u), max_block_frames * reach + 2 * kSincTaps);
        scratch_.resize(input_.channels(), input_.frames());
    }

    bool RateConverter::refill() {
        if (ended_) {
            return false;
        }
        const u32 capacity = input_.frames();
        // Keep the interpolation history (the taps before the read position) and everything after it.
        const u64 keep_from = input_position_ >= static_cast<f64>(kSincHistory) ? static_cast<u64>(input_position_) - kSincHistory : 0;
        const u64 keep = input_length_ > keep_from ? input_length_ - keep_from : 0;
        if (keep > 0 && keep_from > 0) {
            for (u32 c = 0; c < input_.channels(); ++c) {
                std::copy(input_.data(c) + keep_from, input_.data(c) + keep_from + keep, input_.data(c));
            }
        }
        input_position_ -= static_cast<f64>(keep_from);
        input_length_ = keep;

        // Read the rest of the window from the source into a scratch block and append it.
        const u32 wanted = capacity - static_cast<u32>(input_length_);
        const u32 produced = inner_->read(scratch_, wanted);
        for (u32 c = 0; c < input_.channels(); ++c) {
            std::copy_n(scratch_.data(c), produced, input_.data(c) + input_length_);
        }
        input_length_ += produced;
        // A live feed that comes up short is only starved; it is over when it says so.
        if (produced < wanted && (!inner_->live() || inner_->finished())) {
            ended_ = true;
        }
        return produced > 0;
    }

    u32 RateConverter::read(AudioBuffer &out, u32 frames) {
        const u32 channels = std::min(out.channels(), input_.channels());
        const SincTable &table = sinc_table();
        u32 produced = 0;
        for (; produced < frames; ++produced) {
            const u64 base = static_cast<u64>(std::floor(input_position_));
            if (base + kSincAhead + 1 > input_length_) {
                if (!refill()) {
                    // Drain: the last frames interpolate against silence past the end.
                    if (static_cast<u64>(std::floor(input_position_)) + 1 >= input_length_) {
                        break;
                    }
                }
            }
            const i64 i1 = static_cast<i64>(std::floor(input_position_));
            const f32 t = static_cast<f32>(input_position_ - static_cast<f64>(i1));
            for (u32 c = 0; c < channels; ++c) {
                // The 16 frames around the position (zeros before the start and past the end).
                std::array<f32, kSincTaps> window;
                const f32 *data = input_.data(c);
                for (int k = 0; k < kSincTaps; ++k) {
                    const i64 index = i1 - kSincHistory + k;
                    window[static_cast<usize>(k)] = index >= 0 && static_cast<u64>(index) < input_length_ ? data[index] : 0.0f;
                }
                out.data(c)[produced] = sinc_interpolate(window.data(), t, table);
            }
            input_position_ += rate_ * ratio_;
        }
        return produced;
    }

    bool RateConverter::skip(u64 frames) {
        // Advance through the input without interpolating.
        input_position_ += static_cast<f64>(frames) * rate_ * ratio_;
        while (static_cast<u64>(std::max(input_position_, 0.0)) + kSincAhead + 1 > input_length_) {
            if (!refill()) {
                break;
            }
        }
        return true;
    }

    bool RateConverter::seek_frames(u64 frame) {
        if (!inner_->seek_frames(frame)) {
            return false;
        }
        input_length_ = 0;
        input_position_ = 0.0;
        ended_ = false;
        return true;
    }

    u64 RateConverter::position_frames() const {
        // The inner source has read ahead by whatever is still buffered after our read position.
        const u64 inner = inner_->position_frames();
        const u64 buffered = input_length_ > static_cast<u64>(input_position_) ? input_length_ - static_cast<u64>(input_position_) : 0;
        return inner > buffered ? inner - buffered : 0;
    }

    // ---- LiveSource -------------------------------------------------------------------------------------------------

    namespace {
        usize round_up_pow2(usize n) {
            usize p = 64;
            while (p < n) {
                p <<= 1;
            }
            return p;
        }
    } // namespace

    struct LiveSource::Impl {
        Impl(u32 channels, usize capacity_frames, const LiveSourceOptions &o)
            : capacity(round_up_pow2(capacity_frames)), mask(capacity - 1), samples(capacity * channels, 0.0f), options(o), channel_count(channels) {}

        const usize capacity;     // frames, a power of two
        const usize mask;
        std::vector<f32> samples; // interleaved ring
        // Producer writes `head`, consumer writes `tail`; both count frames forever (wrapping is by mask).
        alignas(64) std::atomic<u64> head{0};
        alignas(64) std::atomic<u64> tail{0};
        std::atomic<bool> closed{false};
        std::atomic<u64> underruns{0}, dropped{0}, overflowed{0};
        std::atomic<f64> adjustment{0.0};
        LiveSourceOptions options;
        u32 channel_count;
        ChannelLayoutInfo layout;

        // Producer-only state: when the feed runs faster than the output (a 96 kHz interface into a 48 kHz engine) it is low-passed
        // below the output's Nyquist as it is pushed, since the interpolating reader on the other side does not filter. Per channel,
        // two Butterworth sections (fourth order). Empty when the feed is not faster than the output.
        std::vector<std::array<Biquad, 2>> anti_alias;

        // Consumer-only state.
        bool started = false;
        f64 phase = 0.0;      // fractional read position past `tail`
        f32 smoothed_adjustment = 0.0f;
        bool ever_played = false;

        [[nodiscard]] f32 sample(u64 frame, u32 channel) const noexcept { return samples[(frame & mask) * channel_count + channel]; }
    };

    LiveSource::LiveSource(u32 channels, u32 input_rate, u32 output_rate, usize capacity_frames, const LiveSourceOptions &options)
        : impl_(std::make_unique<Impl>(std::max(channels, 1u), std::max<usize>(capacity_frames, 64), options)), channels_(std::max(channels, 1u)),
          input_rate_(std::max(input_rate, 1u)), output_rate_(std::max(output_rate, 1u)) {
        impl_->layout = channels_ <= 2 ? ChannelLayoutInfo::guess(channels_) : ChannelLayoutInfo::discrete(channels_);
        (void)sinc_table();
        if (input_rate_ > output_rate_) {
            // 0.45 of the output rate keeps nearly everything the output can carry and puts the stopband at its Nyquist.
            const f32 cutoff = 0.45f * static_cast<f32>(output_rate_);
            impl_->anti_alias.resize(channels_);
            for (auto &stages : impl_->anti_alias) {
                stages[0].set(FilterType::LowPass, static_cast<f32>(input_rate_), cutoff, 0.5412f);
                stages[1].set(FilterType::LowPass, static_cast<f32>(input_rate_), cutoff, 1.3065f);
            }
        }
    }

    LiveSource::LiveSource(u32 sample_rate, usize capacity_frames) : LiveSource(1, sample_rate, sample_rate, capacity_frames, LiveSourceOptions{.adaptive = false}) {}

    LiveSource::~LiveSource() = default;

    void LiveSource::set_layout(const ChannelLayoutInfo &layout) {
        if (layout.channels == channels_) {
            impl_->layout = layout;
        }
    }

    ChannelLayoutInfo LiveSource::channel_layout() const { return impl_->layout; }

    usize LiveSource::push(const f32 *interleaved, usize frames) noexcept {
        Impl &m = *impl_;
        const u64 head = m.head.load(std::memory_order_relaxed);
        const u64 tail = m.tail.load(std::memory_order_acquire);
        // The reader's interpolator looks back `kSincHistory` frames from where it is: those stay untouched.
        const usize used = static_cast<usize>(head - tail) + kSincHistory;
        const usize free_frames = m.capacity > used ? m.capacity - used : 0;
        const usize n = std::min(frames, free_frames);
        if (n < frames) {
            m.overflowed.fetch_add(frames - n, std::memory_order_relaxed);
        }
        usize done = 0;
        while (done < n) {
            const usize at = static_cast<usize>((head + done) & m.mask);
            const usize run = std::min(n - done, m.capacity - at);
            std::copy_n(interleaved + done * channels_, run * channels_, m.samples.begin() + static_cast<std::ptrdiff_t>(at * channels_));
            if (!m.anti_alias.empty()) {
                f32 *written = m.samples.data() + at * channels_;
                for (usize i = 0; i < run; ++i) {
                    for (u32 c = 0; c < channels_; ++c) {
                        f32 &s = written[i * channels_ + c];
                        s = m.anti_alias[c][1].process(m.anti_alias[c][0].process(s));
                    }
                }
            }
            done += run;
        }
        m.head.store(head + n, std::memory_order_release);
        return n;
    }

    usize LiveSource::push_planar(const f32 *const *planes, usize frames) noexcept {
        Impl &m = *impl_;
        const u64 head = m.head.load(std::memory_order_relaxed);
        const u64 tail = m.tail.load(std::memory_order_acquire);
        const usize used = static_cast<usize>(head - tail) + kSincHistory;
        const usize n = std::min(frames, m.capacity > used ? m.capacity - used : 0);
        if (n < frames) {
            m.overflowed.fetch_add(frames - n, std::memory_order_relaxed);
        }
        for (usize i = 0; i < n; ++i) {
            f32 *dst = m.samples.data() + static_cast<usize>((head + i) & m.mask) * channels_;
            for (u32 c = 0; c < channels_; ++c) {
                dst[c] = m.anti_alias.empty() ? planes[c][i] : m.anti_alias[c][1].process(m.anti_alias[c][0].process(planes[c][i]));
            }
        }
        m.head.store(head + n, std::memory_order_release);
        return n;
    }

    void LiveSource::describe(SourceInfo &info) const {
        const Impl &m = *impl_;
        info.details.push_back(Property::integer("input_rate", input_rate_, "Hz"));
        info.details.push_back(Property::integer("output_rate", output_rate_, "Hz"));
        info.details.push_back(Property::integer("capacity_frames", static_cast<i64>(m.capacity)));
        info.details.push_back(Property::integer("buffered_frames", static_cast<i64>(buffered_frames())));
        info.details.push_back(Property::real("buffered_seconds", buffered_seconds(), "s"));
        info.details.push_back(Property::integer("underruns", static_cast<i64>(underruns())));
        info.details.push_back(Property::integer("dropped_frames", static_cast<i64>(dropped_frames())));
        info.details.push_back(Property::integer("overflowed_frames", static_cast<i64>(overflowed_frames())));
        info.details.push_back(Property::real("rate_adjustment", rate_adjustment()));
        info.details.push_back(Property::integer("prefill_frames", m.options.prefill_frames));
        info.details.push_back(Property::integer("max_latency_frames", m.options.max_latency_frames));
        info.details.push_back(Property::boolean("adaptive_rate", m.options.adaptive));
        info.details.push_back(Property::boolean("closed", m.closed.load(std::memory_order_acquire)));
        info.details.push_back(Property::boolean("anti_aliased", !m.anti_alias.empty()));
        info.details.push_back(Property::integer("interpolator_taps", 16));
    }

    u64 LiveSource::position_frames() const { return impl_->tail.load(std::memory_order_acquire); }

    void LiveSource::close() noexcept { impl_->closed.store(true, std::memory_order_release); }

    u64 LiveSource::buffered_frames() const noexcept { return impl_->head.load(std::memory_order_acquire) - impl_->tail.load(std::memory_order_acquire); }
    f64 LiveSource::buffered_seconds() const noexcept { return static_cast<f64>(buffered_frames()) / static_cast<f64>(input_rate_); }
    u64 LiveSource::underruns() const noexcept { return impl_->underruns.load(std::memory_order_relaxed); }
    u64 LiveSource::dropped_frames() const noexcept { return impl_->dropped.load(std::memory_order_relaxed); }
    u64 LiveSource::overflowed_frames() const noexcept { return impl_->overflowed.load(std::memory_order_relaxed); }
    f64 LiveSource::rate_adjustment() const noexcept { return impl_->adjustment.load(std::memory_order_relaxed); }

    u32 LiveSource::read(AudioBuffer &out, u32 frames) {
        Impl &m = *impl_;
        const u32 channels = std::min(channels_, out.channels());
        const u64 head = m.head.load(std::memory_order_acquire);
        u64 tail = m.tail.load(std::memory_order_relaxed);
        u64 fill = head - tail;

        if (!m.started) {
            // Collect the cushion first, so the first block does not immediately underrun.
            // A stream closed before it reached the cushion still plays what it has.
            const bool closed = m.closed.load(std::memory_order_acquire);
            if (fill < std::max<u32>(m.options.prefill_frames, 1) && !(closed && fill > 0)) {
                return 0;
            }
            m.started = true;
        }
        // A backlog beyond the limit means the consumer stalled; drop the oldest audio rather than play it late.
        if (m.options.max_latency_frames > 0 && fill > m.options.max_latency_frames) {
            const u64 keep = std::max<u32>(m.options.prefill_frames, 1);
            const u64 drop = fill - keep;
            tail += drop;
            m.tail.store(tail, std::memory_order_release);
            m.dropped.fetch_add(drop, std::memory_order_relaxed);
            fill = keep;
            m.phase = 0.0;
        }

        // Steer the read rate to keep the backlog at the cushion: a fuller ring plays slightly faster.
        f64 drift = 0.0;
        if (m.options.adaptive && m.options.prefill_frames > 0) {
            const f64 target = static_cast<f64>(m.options.prefill_frames);
            const f64 relative = (static_cast<f64>(fill) - target) / target;
            const f32 wanted = static_cast<f32>(std::clamp(relative * 0.01, -static_cast<f64>(m.options.max_rate_adjustment), static_cast<f64>(m.options.max_rate_adjustment)));
            m.smoothed_adjustment += (wanted - m.smoothed_adjustment) * 0.05f;
            drift = static_cast<f64>(m.smoothed_adjustment);
            m.adjustment.store(drift, std::memory_order_relaxed);
        }
        const f64 step = static_cast<f64>(rate_) * (1.0 + drift) * static_cast<f64>(input_rate_) / static_cast<f64>(output_rate_);

        u32 produced = 0;
        const bool unity = std::fabs(step - 1.0) < 1e-9 && m.phase == 0.0;
        if (unity) {
            // Straight copy: no interpolation needed.
            const u32 n = static_cast<u32>(std::min<u64>(frames, fill));
            for (u32 i = 0; i < n; ++i) {
                const f32 *src = m.samples.data() + static_cast<usize>((tail + i) & m.mask) * channels_;
                for (u32 c = 0; c < channels; ++c) {
                    out.data(c)[i] = src[c];
                }
            }
            tail += n;
            produced = n;
        } else {
            // Windowed-sinc interpolation between the frames around the read position: it needs `kSincAhead` frames of look-ahead,
            // except once the stream is closed, when what is past the end reads as silence so the last frames still play out.
            const bool closed = m.closed.load(std::memory_order_acquire);
            const SincTable &table = sinc_table();
            u64 position = tail;
            while (produced < frames) {
                if (closed ? position >= head : position + kSincAhead + 1 > head) {
                    break;
                }
                const f32 t = static_cast<f32>(m.phase);
                const u64 i1 = position;
                for (u32 c = 0; c < channels; ++c) {
                    std::array<f32, kSincTaps> window;
                    for (int k = 0; k < kSincTaps; ++k) {
                        const i64 index = static_cast<i64>(i1) - kSincHistory + k;
                        window[static_cast<usize>(k)] = index >= 0 && static_cast<u64>(index) < head ? m.sample(static_cast<u64>(index), c) : 0.0f;
                    }
                    out.data(c)[produced] = sinc_interpolate(window.data(), t, table);
                }
                m.phase += step;
                const u64 advance = static_cast<u64>(m.phase);
                position += advance;
                m.phase -= static_cast<f64>(advance);
                ++produced;
            }
            tail = std::min(position, head); // a closed stream's silent tail can step past the end
        }
        m.tail.store(tail, std::memory_order_release);
        if (produced < frames) {
            // Out of audio mid-block. The caller pads the rest with silence; once a stream has begun that is an underrun.
            if (m.started && !(m.closed.load(std::memory_order_acquire) && head == tail)) {
                m.underruns.fetch_add(1, std::memory_order_relaxed);
                // Rebuild the cushion rather than stutter through every packet that trickles in afterwards.
                if (m.options.prefill_frames > 0 && head - tail <= kSincAhead) {
                    m.started = false;
                    m.phase = 0.0;
                }
            }
        }
        return produced;
    }

    bool LiveSource::skip(u64 frames) {
        // A voice that is not being heard (virtual, paused) still consumes the feed, so it does not back up and come
        // back playing stale audio. Only the consumer side moves the tail.
        Impl &m = *impl_;
        if (!m.started) {
            return true;
        }
        const f64 step = static_cast<f64>(rate_) * static_cast<f64>(input_rate_) / static_cast<f64>(output_rate_);
        const u64 head = m.head.load(std::memory_order_acquire);
        const u64 tail = m.tail.load(std::memory_order_relaxed);
        const u64 want = static_cast<u64>(static_cast<f64>(frames) * step);
        m.tail.store(tail + std::min<u64>(want, head - tail), std::memory_order_release);
        return true;
    }

    bool LiveSource::finished() const {
        return impl_->closed.load(std::memory_order_acquire) && buffered_frames() == 0;
    }

} // namespace SFT::Audio
