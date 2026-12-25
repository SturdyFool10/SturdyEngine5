#include <Audio/AcousticReverb.hpp>

#include <Audio/Dsp.hpp>
#include <Audio/Introspect.hpp>

#include <glm/geometric.hpp>
#include <glm/gtc/constants.hpp>

#include <algorithm>
#include <cmath>
#include <mutex>
#include <numeric>
#include <optional>

namespace SFT::Audio {

    namespace {
        constexpr f32 kPi = 3.14159265358979f;
        constexpr f32 kSurfaceOffset = 2e-3f; // meters a ray leaves a surface by, so it does not hit what it just left
        constexpr f32 kBinSeconds = 1e-3f;    // the energy-time curve's resolution

        /// SplitMix64: tiny, fast, and good enough for sampling directions.
        struct Rng {
            u64 state;
            explicit Rng(u64 seed) : state(seed * 0x9E3779B97F4A7C15ull + 0x1234567ull) {}
            u64 next() {
                u64 z = (state += 0x9E3779B97F4A7C15ull);
                z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
                z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
                return z ^ (z >> 31);
            }
            f32 uniform() { return static_cast<f32>(next() >> 40) * (1.0f / 16777216.0f); }
        };

        glm::vec3 uniform_sphere(Rng &rng) {
            const f32 z = 1.0f - 2.0f * rng.uniform();
            const f32 phi = 2.0f * kPi * rng.uniform();
            const f32 r = std::sqrt(std::max(0.0f, 1.0f - z * z));
            return {r * std::cos(phi), r * std::sin(phi), z};
        }

        /// Cosine-weighted direction in the hemisphere around `n` (Lambert's law).
        glm::vec3 cosine_hemisphere(const glm::vec3 &n, Rng &rng) {
            const glm::vec3 helper = std::fabs(n.x) < 0.9f ? glm::vec3(1.0f, 0.0f, 0.0f) : glm::vec3(0.0f, 1.0f, 0.0f);
            const glm::vec3 t = glm::normalize(glm::cross(n, helper));
            const glm::vec3 b = glm::cross(n, t);
            const f32 u1 = rng.uniform(), u2 = rng.uniform();
            const f32 r = std::sqrt(u1), phi = 2.0f * kPi * u2;
            return glm::normalize(t * (r * std::cos(phi)) + b * (r * std::sin(phi)) + n * std::sqrt(std::max(0.0f, 1.0f - u1)));
        }

        /// Where a ray first touches a sphere: distance along the ray, false when it misses or the sphere is behind.
        bool ray_sphere(const glm::vec3 &origin, const glm::vec3 &direction, const glm::vec3 &center, f32 radius, f32 &t) {
            const glm::vec3 oc = origin - center;
            const f32 b = glm::dot(oc, direction);
            const f32 c = glm::dot(oc, oc) - radius * radius;
            const f32 disc = b * b - c;
            if (disc < 0.0f) return false;
            const f32 root = std::sqrt(disc);
            t = -b - root;
            if (t < 0.0f) t = -b + root; // started inside
            return t >= 0.0f;
        }

        /// What one worker collects.
        struct Accumulator {
            std::array<std::vector<f32>, acoustic_bands> energy;
            std::vector<glm::vec3> intensity; // per bin: sum of energy * direction, for the late field's directionality
            std::vector<ReverbArrival> early;
            u64 arrivals = 0;
            void init(usize bins) {
                for (auto &e : energy) e.assign(bins, 0.0f);
                intensity.assign(bins, glm::vec3(0.0f));
            }
        };

        /// The three bands the acoustic model works in, as filters (4th-order Linkwitz-Riley crossovers at 250 Hz and 4 kHz).
        struct BandSplit {
            void split(std::span<const f32> in, std::array<std::vector<f32>, acoustic_bands> &out, f32 rate) const {
                for (auto &o : out) o.assign(in.begin(), in.end());
                apply(out[0], FilterType::LowPass, 250.0f, rate);
                apply(out[1], FilterType::HighPass, 250.0f, rate);
                apply(out[1], FilterType::LowPass, 4000.0f, rate);
                apply(out[2], FilterType::HighPass, 4000.0f, rate);
            }
            static void apply(std::vector<f32> &data, FilterType type, f32 hz, f32 rate) {
                for (const f32 q : {0.7071f, 0.7071f}) { // Linkwitz-Riley 4th order: the low and high sides of a crossover sum back flat
                    Biquad filter;
                    filter.set(type, rate, std::min(hz, rate * 0.45f), q);
                    filter.process(data);
                }
            }
        };

        /// Reverberation time from a band's energy-time curve: Schroeder's backward integral, a line fitted between -5 and -25 dB, and its
        /// slope extrapolated to -60 dB. 0 when the curve never gets that far down, or the response ends while the room is still ringing
        /// (the backward integral of a truncated response always falls, which would pass for a decay).
        f32 reverberation_time(std::span<const f32> energy) {
            const usize n = energy.size();
            if (n < 8) return 0.0f;
            {
                const usize span = std::max<usize>(8, n / 20);
                double peak = 0.0;
                for (usize i = 0; i + span <= n; i += span / 2) {
                    double sum = 0.0;
                    for (usize j = i; j < i + span; ++j) sum += energy[j];
                    peak = std::max(peak, sum);
                }
                double tail = 0.0;
                for (usize j = n - span; j < n; ++j) tail += energy[j];
                if (peak <= 0.0 || tail > peak * 0.03) return 0.0f; // still within 15 dB of its loudest when the response ended
            }
            std::vector<double> edc(n);
            double sum = 0.0;
            for (usize i = n; i-- > 0;) {
                sum += energy[i];
                edc[i] = sum;
            }
            if (edc[0] <= 0.0) return 0.0f;
            double sx = 0, sy = 0, sxx = 0, sxy = 0;
            usize count = 0;
            for (usize i = 0; i < n; ++i) {
                if (edc[i] <= 0.0) break;
                const double db = 10.0 * std::log10(edc[i] / edc[0]);
                if (db > -5.0) continue;
                if (db < -25.0) break;
                const double t = static_cast<double>(i) * kBinSeconds;
                sx += t;
                sy += db;
                sxx += t * t;
                sxy += t * db;
                ++count;
            }
            if (count < 4) return 0.0f;
            const double denominator = static_cast<double>(count) * sxx - sx * sx;
            if (std::fabs(denominator) < 1e-12) return 0.0f;
            const double slope = (static_cast<double>(count) * sxy - sx * sy) / denominator; // dB per second
            return slope < -1e-3 ? static_cast<f32>(-60.0 / slope) : 0.0f;
        }
    } // namespace

    ReverbSolver::ReverbSolver(std::shared_ptr<const AudioRayScene> scene, std::shared_ptr<const AcousticMaterialTable> materials)
        : scene_(std::move(scene)), materials_(std::move(materials)) {}

    namespace {

        using BandEnergy = std::array<f32, acoustic_bands>;

        /// The slope of the line through the points (x, y) by least squares; nullopt when the points do not define one.
        struct LineFit {
            double sx = 0, sy = 0, sxx = 0, sxy = 0;
            usize count = 0;
            void add(double x, double y) {
                sx += x;
                sy += y;
                sxx += x * x;
                sxy += x * y;
                ++count;
            }
            [[nodiscard]] std::optional<double> slope(usize minimum_points, double minimum_denominator) const {
                const double denominator = static_cast<double>(count) * sxx - sx * sx;
                if (count < minimum_points || std::fabs(denominator) < minimum_denominator) return std::nullopt;
                return (static_cast<double>(count) * sxy - sx * sy) / denominator;
            }
        };

        /// White-ish noise from summed uniforms (unit variance), advancing `rng` four draws per sample.
        struct GaussianNoise {
            Rng rng;
            f32 operator()() {
                f32 sum = 0.0f;
                for (int i = 0; i < 4; ++i) sum += rng.uniform() - 0.5f;
                return sum * 1.7320508f;
            }
        };

        /// The response being built: one stream per output channel per band, filtered into their bands and summed at the end.
        struct ImpulseBuilder {
            u32 channels;
            u32 frames;
            f32 rate;
            std::array<std::vector<std::vector<f32>>, acoustic_bands> band_planar;

            ImpulseBuilder(u32 channel_count, u32 frame_count, f32 sample_rate) : channels(channel_count), frames(frame_count), rate(sample_rate) {
                for (auto &band : band_planar) band.assign(channels, std::vector<f32>(frames, 0.0f));
            }

            /// Adds a unit-spaced impulse at `seconds` (split between the two nearest samples). Ambisonic ACN order W, Y, Z, X (SN3D): a
            /// plane wave from unit direction u has coefficients (1, u.y, u.z, u.x).
            void add_impulse(u32 band, f32 seconds, f32 amplitude, const glm::vec3 &direction) {
                const f32 position = seconds * rate;
                const u32 index = static_cast<u32>(position);
                if (index + 1 >= frames) return;
                const f32 fraction = position - static_cast<f32>(index);
                const std::array<f32, 4> w{1.0f, direction.y, direction.z, direction.x};
                for (u32 ch = 0; ch < channels; ++ch) {
                    const f32 a = amplitude * (channels == 1 ? 1.0f : w[ch]);
                    band_planar[band][ch][index] += a * (1.0f - fraction);
                    band_planar[band][ch][index + 1] += a * fraction;
                }
            }

            /// Filters each band's streams into their band, sums them, and scales by `gain` into an interleaved buffer.
            [[nodiscard]] std::shared_ptr<SampleBuffer> mix(f32 gain, u32 sample_rate) {
                std::vector<std::vector<f32>> planar(channels, std::vector<f32>(frames, 0.0f));
                for (u32 b = 0; b < acoustic_bands; ++b) {
                    for (u32 ch = 0; ch < channels; ++ch) {
                        std::vector<f32> &data = band_planar[b][ch];
                        switch (b) {
                            case 0: BandSplit::apply(data, FilterType::LowPass, 250.0f, rate); break;
                            case 1:
                                BandSplit::apply(data, FilterType::HighPass, 250.0f, rate);
                                BandSplit::apply(data, FilterType::LowPass, 4000.0f, rate);
                                break;
                            default: BandSplit::apply(data, FilterType::HighPass, 4000.0f, rate); break;
                        }
                        for (u32 i = 0; i < frames; ++i) planar[ch][i] += data[i];
                    }
                }
                auto interleaved = std::make_shared<std::vector<f32>>(static_cast<usize>(frames) * channels);
                for (u32 i = 0; i < frames; ++i) {
                    for (u32 ch = 0; ch < channels; ++ch) (*interleaved)[static_cast<usize>(i) * channels + ch] = planar[ch][i] * gain;
                }
                auto buffer = std::make_shared<SampleBuffer>();
                buffer->channels = channels;
                buffer->sample_rate = sample_rate;
                buffer->samples = std::move(interleaved);
                buffer->layout = channels == 4 ? ChannelLayoutInfo::ambisonic(1) : ChannelLayoutInfo::discrete(1);
                return buffer;
            }
        };

        /// One `ReverbSolver::solve` call. Each stage of the solve (trace, merge, room parameters, impulse synthesis) is its own method, and
        /// the tracer is split down to one path segment's three contributions.
        class ReverbSolveRun {
          public:
            ReverbSolveRun(const AudioRayScene &scene, const AcousticMaterialTable &materials, const glm::vec3 &source, const glm::vec3 &listener,
                           const ReverbSolverSettings &settings)
                : scene_(scene), materials_(materials), source_(source), listener_(listener), settings_(settings), c_(settings.speed_of_sound),
                  max_length_(c_ * settings.max_seconds), bins_(static_cast<u32>(std::ceil(settings.max_seconds / kBinSeconds)) + 2),
                  radius_(std::max(settings.receiver_radius, 0.05f)), start_energy_(1.0f / static_cast<f32>(settings.rays)) {
                for (u32 b = 0; b < acoustic_bands; ++b) air_[b] = settings.air_absorption_db_per_meter[b] * 0.1151293f; // dB/m to nepers of energy per meter
            }

            [[nodiscard]] RoomImpulseResponse run() {
                RoomImpulseResponse result;
                find_direct_sound(result);
                const Accumulator total = merge(trace_all());
                direct_pressure_squared_ = result.direct_visible && direct_distance_ > 1e-3f ? 1.0f / std::max(direct_distance_ * direct_distance_, 1e-4f) : 0.0f;

                broadband_.assign(bins_, 0.0f);
                for (u32 i = 0; i < bins_; ++i) {
                    for (u32 b = 0; b < acoustic_bands; ++b) broadband_[i] += total.energy[b][i];
                }
                RoomAcousticParameters &p = result.parameters;
                fill_decay_times(total, p);
                fill_clarity(p);
                p.mean_bounce_interval = mean_bounce_interval().value_or(p.mean_bounce_interval);
                for (u32 b = 0; b < acoustic_bands; ++b) result.energy_time[b] = total.energy[b];
                result.early = total.early;
                result.rays_traced = settings_.rays;
                result.paths_to_listener = total.arrivals;

                if (total.arrivals == 0 && direct_pressure_squared_ == 0.0f) return result;
                result.impulse = synthesize(total, p.total_energy);
                return result;
            }

          private:
            // ---- direct sound ----

            /// The direct sound (an analytic arrival: 1 / d in pressure) when the listener can see the source.
            void find_direct_sound(RoomImpulseResponse &result) {
                to_listener_ = listener_ - source_;
                direct_distance_ = glm::length(to_listener_);
                result.direct_distance = direct_distance_;
                if (direct_distance_ > 1e-3f) {
                    result.direct_visible = !scene_.any_hit(source_, to_listener_ / direct_distance_, direct_distance_);
                } else {
                    result.direct_visible = true;
                }
            }

            // ---- tracing ----

            [[nodiscard]] u32 bin_of(f32 seconds) const { return std::min(bins_ - 1, static_cast<u32>(seconds / kBinSeconds)); }

            void record(Accumulator &acc, f32 seconds, const BandEnergy &energy, const glm::vec3 &direction) const {
                if (seconds >= settings_.max_seconds) return;
                const u32 bin = bin_of(seconds);
                f32 total = 0.0f;
                for (u32 b = 0; b < acoustic_bands; ++b) {
                    acc.energy[b][bin] += energy[b];
                    total += energy[b];
                }
                acc.intensity[bin] += direction * total;
                ++acc.arrivals;
                if (seconds < settings_.early_seconds) acc.early.push_back({seconds, energy, direction});
            }

            /// A ray segment that passes through the listener sphere: its energy crosses the sphere's cross-section, the same quantity as the
            /// direct sound's energy flux, so the units agree.
            void collect_through_sphere(Accumulator &acc, const glm::vec3 &position, const glm::vec3 &direction, f32 segment, f32 length,
                                        const BandEnergy &energy) const {
                f32 t;
                if (!ray_sphere(position, direction, listener_, radius_, t) || t > segment) return;
                BandEnergy arrival{};
                for (u32 b = 0; b < acoustic_bands; ++b) arrival[b] = 4.0f * energy[b] / (radius_ * radius_) * std::exp(-air_[b] * t);
                record(acc, (length + t) / c_, arrival, -direction);
            }

            /// Next-event estimation: the diffuse share of what was reflected, sent toward the listener if it can see this point.
            void connect_to_listener(Accumulator &acc, const glm::vec3 &position, const glm::vec3 &normal, f32 scatter, f32 length,
                                     const BandEnergy &energy) const {
                const glm::vec3 toward = listener_ - position;
                const f32 distance = glm::length(toward);
                if (distance <= 1e-4f || scatter <= 0.0f) return;
                const glm::vec3 unit = toward / distance;
                const f32 cosine = glm::dot(normal, unit);
                if (cosine <= 0.0f || scene_.any_hit(position, unit, std::max(distance - 1e-3f, 0.0f))) return;
                const f32 d2 = std::max(distance * distance, radius_ * radius_);
                BandEnergy arrival{};
                for (u32 b = 0; b < acoustic_bands; ++b) arrival[b] = 4.0f * energy[b] * scatter * cosine / d2 * std::exp(-air_[b] * distance);
                record(acc, (length + distance) / c_, arrival, -unit);
            }

            /// Follows one ray from the source until it escapes, runs out of energy or length, or has bounced `max_bounces` times.
            void trace_ray(Rng &rng, Accumulator &acc) const {
                glm::vec3 position = source_;
                glm::vec3 direction = uniform_sphere(rng);
                BandEnergy energy{start_energy_, start_energy_, start_energy_};
                f32 length = 0.0f;
                bool eligible = false; // may this segment be found by the listener sphere? (not the first, not after a diffuse bounce)
                for (u32 bounce = 0; bounce <= settings_.max_bounces; ++bounce) {
                    const f32 remaining = max_length_ - length;
                    if (remaining <= 0.0f) break;
                    AudioRayHit hit;
                    const bool hit_something = scene_.closest_hit(position, direction, remaining, hit);
                    const f32 segment = hit_something ? hit.distance : remaining;
                    if (eligible) collect_through_sphere(acc, position, direction, segment, length, energy);
                    if (!hit_something) break;
                    length += hit.distance;
                    glm::vec3 normal = hit.normal;
                    if (glm::dot(normal, direction) > 0.0f) normal = -normal;
                    position += direction * hit.distance + normal * kSurfaceOffset;
                    const AcousticMaterial *material = materials_.get(hit.material);
                    if (material == nullptr) break;
                    f32 strongest = 0.0f;
                    for (u32 b = 0; b < acoustic_bands; ++b) {
                        energy[b] *= std::exp(-air_[b] * hit.distance) * material->reflectivity(b);
                        strongest = std::max(strongest, energy[b]);
                    }
                    if (strongest < settings_.min_energy * start_energy_) break;
                    const f32 scatter = std::clamp(material->scattering, 0.0f, 1.0f);
                    connect_to_listener(acc, position, normal, scatter, length, energy);
                    // The path goes on diffusely (Lambert) with probability `scatter`, otherwise like a mirror.
                    if (rng.uniform() < scatter) {
                        direction = cosine_hemisphere(normal, rng);
                        eligible = false;
                    } else {
                        direction = glm::reflect(direction, normal);
                        eligible = true;
                    }
                }
            }

            static constexpr u32 chunk_rays = 128;

            void trace_chunk(Accumulator &acc, u32 chunk) const {
                acc.init(bins_);
                Rng rng(static_cast<u64>(settings_.seed) * 1000003ull + chunk);
                const u32 first = chunk * chunk_rays, last = std::min(settings_.rays, first + chunk_rays);
                for (u32 ray = first; ray < last; ++ray) trace_ray(rng, acc);
            }

            /// Traces every ray in fixed-size chunks, spread over worker threads; each chunk seeds its own generator so the result does not
            /// depend on the thread count.
            [[nodiscard]] std::vector<Accumulator> trace_all() const {
                const u32 chunks = (settings_.rays + chunk_rays - 1) / chunk_rays;
                std::vector<Accumulator> accumulators(chunks);
                const u32 hardware = std::max(1u, std::thread::hardware_concurrency());
                const u32 workers = std::min(chunks, settings_.threads != 0 ? settings_.threads : (hardware > 3 ? hardware - 2 : 1u));
                if (workers <= 1) {
                    for (u32 chunk = 0; chunk < chunks; ++chunk) trace_chunk(accumulators[chunk], chunk);
                } else {
                    std::atomic<u32> next{0};
                    std::vector<std::jthread> threads;
                    threads.reserve(workers);
                    for (u32 w = 0; w < workers; ++w) {
                        threads.emplace_back([&] {
                            ::SFT::Foundation::Memory::track_current_thread_stack("Audio Reverb Trace");
                            for (u32 chunk = next.fetch_add(1); chunk < chunks; chunk = next.fetch_add(1)) trace_chunk(accumulators[chunk], chunk);
                        });
                    }
                }
                return accumulators;
            }

            /// Merge in chunk order, so the same seed always gives the same response whatever the thread count.
            [[nodiscard]] Accumulator merge(const std::vector<Accumulator> &accumulators) const {
                Accumulator total;
                total.init(bins_);
                for (const Accumulator &acc : accumulators) {
                    for (u32 b = 0; b < acoustic_bands; ++b) {
                        for (u32 i = 0; i < bins_; ++i) total.energy[b][i] += acc.energy[b][i];
                    }
                    for (u32 i = 0; i < bins_; ++i) total.intensity[i] += acc.intensity[i];
                    total.early.insert(total.early.end(), acc.early.begin(), acc.early.end());
                    total.arrivals += acc.arrivals;
                }
                return total;
            }

            // ---- room parameters from the energy-time curve ----

            /// Reverberation times per band and broadband, early decay time, and the total energy.
            void fill_decay_times(const Accumulator &total, RoomAcousticParameters &p) const {
                for (u32 b = 0; b < acoustic_bands; ++b) p.rt60[b] = reverberation_time(total.energy[b]);
                p.rt60_broadband = reverberation_time(broadband_);
                // Early decay time: the line through the first 10 dB of the decay, extrapolated to 60.
                std::vector<double> edc(bins_);
                double sum = 0.0;
                for (u32 i = bins_; i-- > 0;) {
                    sum += broadband_[i];
                    edc[i] = sum;
                }
                p.total_energy = static_cast<f32>(sum);
                if (edc[0] <= 0.0) return;
                LineFit fit;
                for (u32 i = 0; i < bins_ && edc[i] > 0.0; ++i) {
                    const double db = 10.0 * std::log10(edc[i] / edc[0]);
                    if (db < -10.0) break;
                    fit.add(i * kBinSeconds, db);
                }
                const std::optional<double> slope = fit.slope(3, 1e-12);
                if (slope.has_value() && *slope < -1e-3) p.early_decay_time = static_cast<f32>(-60.0 / *slope);
            }

            /// Clarity and definition measured from the first arrival (direct sound when visible, else the first reflection).
            void fill_clarity(RoomAcousticParameters &p) const {
                u32 onset = 0;
                while (onset < bins_ && broadband_[onset] <= 0.0f) ++onset;
                double early80 = 0, late80 = 0, early50 = 0, all = 0;
                for (u32 i = onset; i < bins_; ++i) {
                    const f32 since = static_cast<f32>(i - onset) * kBinSeconds;
                    all += broadband_[i];
                    (since < 0.08f ? early80 : late80) += broadband_[i];
                    if (since < 0.05f) early50 += broadband_[i];
                }
                if (late80 > 0.0 && early80 > 0.0) p.clarity_c80 = static_cast<f32>(10.0 * std::log10(early80 / late80));
                if (all > 0.0) p.definition_d50 = static_cast<f32>(early50 / all);
            }

            /// The mean free path of the room as the rays saw it: 4 V / S, estimated from the mean distance to a surface. Nullopt when no ray
            /// from the listener hit anything.
            [[nodiscard]] std::optional<f32> mean_bounce_interval() const {
                Rng rng(5);
                double total_distance = 0.0;
                u32 hits = 0;
                for (u32 i = 0; i < 256; ++i) {
                    AudioRayHit hit;
                    if (scene_.closest_hit(listener_, uniform_sphere(rng), 200.0f, hit)) {
                        total_distance += hit.distance;
                        ++hits;
                    }
                }
                if (hits == 0) return std::nullopt;
                return static_cast<f32>(total_distance / hits * 2.0 / c_);
            }

            // ---- the impulse response ----

            void add_direct_sound(ImpulseBuilder &builder) const {
                if (!settings_.include_direct || direct_pressure_squared_ <= 0.0f) return;
                const glm::vec3 direction = direct_distance_ > 1e-3f ? -(to_listener_ / direct_distance_) : glm::vec3(0.0f, 0.0f, 1.0f);
                const f32 seconds = direct_distance_ / c_;
                for (u32 b = 0; b < acoustic_bands; ++b) {
                    builder.add_impulse(b, seconds, std::sqrt(direct_pressure_squared_ * std::exp(-air_[b] * direct_distance_)), direction);
                }
            }

            /// The traced arrivals are samples of an energy distribution (a single reflection shows up as hundreds of rays through the listener
            /// sphere), so they are added with random polarity: their powers add, where same-signed pressures would pile up coherently.
            void add_early_arrivals(ImpulseBuilder &builder, const Accumulator &total) const {
                Rng sign_rng(static_cast<u64>(settings_.seed) * 7919ull + 13);
                for (const ReverbArrival &arrival : total.early) {
                    const f32 sign = sign_rng.uniform() < 0.5f ? -1.0f : 1.0f;
                    for (u32 b = 0; b < acoustic_bands; ++b) {
                        if (arrival.energy[b] > 0.0f) builder.add_impulse(b, arrival.seconds, sign * std::sqrt(arrival.energy[b]), arrival.direction);
                    }
                }
            }

            /// The late field: each millisecond's energy as noise, band by band. The directional channels follow the field's mean arrival
            /// direction in that millisecond (with the rest diffuse, a third of the energy per axis).
            void add_late_field(ImpulseBuilder &builder, const Accumulator &total, u32 last_bin) const {
                GaussianNoise gaussian{Rng(settings_.seed * 2654435761ull + 99)};
                const u32 early_bin = static_cast<u32>(settings_.early_seconds / kBinSeconds);
                const u32 bin_frames = std::max<u32>(1, static_cast<u32>(kBinSeconds * builder.rate));
                for (u32 i = early_bin; i <= last_bin; ++i) {
                    const f32 e_total = broadband_[i];
                    if (e_total <= 0.0f) continue;
                    const glm::vec3 mean = total.intensity[i] / e_total;
                    const f32 coherence = std::min(glm::length(mean), 1.0f);
                    const f32 diffuse = std::sqrt(std::max(0.0f, 1.0f - coherence * coherence) / 3.0f);
                    const u32 start = static_cast<u32>(static_cast<f32>(i) * kBinSeconds * builder.rate);
                    for (u32 b = 0; b < acoustic_bands; ++b) {
                        const f32 e = total.energy[b][i];
                        if (e <= 0.0f) continue;
                        // `e` is energy relative to a flat spectrum (the direct sound has the same energy in every band): white noise of that
                        // energy, which the band's filter then cuts down to the band's share, so every band keeps the level the rays measured.
                        const f32 sigma = std::sqrt(e / static_cast<f32>(bin_frames));
                        for (u32 k = 0; k < bin_frames && start + k < builder.frames; ++k) {
                            const f32 w = gaussian() * sigma;
                            builder.band_planar[b][0][start + k] += w;
                            if (builder.channels == 4) {
                                builder.band_planar[b][1][start + k] += mean.y * w + diffuse * sigma * gaussian();
                                builder.band_planar[b][2][start + k] += mean.z * w + diffuse * sigma * gaussian();
                                builder.band_planar[b][3][start + k] += mean.x * w + diffuse * sigma * gaussian();
                            }
                        }
                    }
                }
            }

            [[nodiscard]] std::shared_ptr<SampleBuffer> synthesize(const Accumulator &total, f32 total_energy) const {
                // Last bin that still carries anything: trims the silent end of the response.
                u32 last_bin = 0;
                const f32 floor = total_energy * 1e-9f;
                for (u32 i = 0; i < bins_; ++i) {
                    if (broadband_[i] > floor) last_bin = i;
                }
                const f32 rate = static_cast<f32>(settings_.sample_rate);
                const u32 channels = settings_.output == ReverbOutput::Mono ? 1u : 4u;
                const u32 frames = std::max<u32>(64, static_cast<u32>((static_cast<f32>(last_bin + 2) * kBinSeconds + 0.01f) * rate));
                ImpulseBuilder builder(channels, frames, rate);
                add_direct_sound(builder);
                add_early_arrivals(builder, total);
                add_late_field(builder, total, last_bin);
                return builder.mix(settings_.gain, settings_.sample_rate);
            }

            const AudioRayScene &scene_;
            const AcousticMaterialTable &materials_;
            glm::vec3 source_;
            glm::vec3 listener_;
            const ReverbSolverSettings &settings_;
            f32 c_;
            f32 max_length_;
            u32 bins_;
            f32 radius_;
            f32 start_energy_;
            BandEnergy air_{};

            glm::vec3 to_listener_{0.0f};
            f32 direct_distance_ = 0.0f;
            f32 direct_pressure_squared_ = 0.0f;
            std::vector<f32> broadband_;
        };

    } // namespace

    RoomImpulseResponse ReverbSolver::solve(const glm::vec3 &source, const glm::vec3 &listener, const ReverbSolverSettings &settings) const {
        if (!scene_ || !materials_ || settings.rays == 0 || settings.sample_rate == 0) return {};
        const auto started = std::chrono::steady_clock::now();
        RoomImpulseResponse result = ReverbSolveRun(*scene_, *materials_, source, listener, settings).run();
        result.solve_seconds = std::chrono::duration<f64>(std::chrono::steady_clock::now() - started).count();
        return result;
    }

    std::shared_ptr<SampleBuffer> decode_ambisonic_impulse(const SampleBuffer &first_order, const SpeakerLayout &layout) {
        if (first_order.channels != 4 || !first_order.samples || layout.speakers.empty()) return nullptr;
        const u32 out_channels = layout.channel_count();
        const u64 frames = first_order.frames();
        auto out = std::make_shared<std::vector<f32>>(static_cast<usize>(frames) * out_channels, 0.0f);
        const f32 scale = 1.7320508f; // a cardioid hears a diffuse field at a third of its power; this brings it back to the field's
        for (u32 s = 0; s < out_channels; ++s) {
            const Speaker &speaker = layout.speakers[s];
            if (is_lfe(speaker.role)) continue;
            const f32 az = speaker.azimuth_degrees * (kPi / 180.0f), el = speaker.elevation_degrees * (kPi / 180.0f);
            // Azimuth is positive to the left of forward; forward is -z, left is -x in the engine's right-handed world, but the response's
            // own frame is the world's, so the speaker directions are in the listener's frame: x right, y up, z backward.
            const glm::vec3 v(-std::sin(az) * std::cos(el), std::sin(el), -std::cos(az) * std::cos(el));
            for (u64 i = 0; i < frames; ++i) {
                const f32 *in = first_order.samples->data() + i * 4;
                (*out)[i * out_channels + s] = scale * 0.5f * (in[0] + v.y * in[1] + v.z * in[2] + v.x * in[3]);
            }
        }
        auto buffer = std::make_shared<SampleBuffer>();
        buffer->channels = out_channels;
        buffer->sample_rate = first_order.sample_rate;
        buffer->samples = std::move(out);
        buffer->layout = ChannelLayoutInfo::from_speakers(layout);
        return buffer;
    }

    // ---- keeping a reverb bus tuned to the room ----------------------------------------------------------------------------------------

    struct PhysicalReverb::Shared {
        std::shared_ptr<ImpulseReverbEffect::State> link;
        mutable std::mutex mutex;
        RoomAcousticParameters parameters;
    };

    PhysicalReverb::PhysicalReverb(std::shared_ptr<const AudioRayScene> scene, std::shared_ptr<const AcousticMaterialTable> materials, const PhysicalReverbSettings &settings,
                                   const SpeakerLayout &bus_layout)
        : shared_(std::make_shared<Shared>()), settings_(settings), layout_(bus_layout), scene_(std::move(scene)), materials_(std::move(materials)) {
        settings_.solver.include_direct = false;
        auto effect = std::make_unique<ImpulseReverbEffect>();
        shared_->link = effect->state();
        pending_effect_ = std::move(effect);
    }

    PhysicalReverb::~PhysicalReverb() = default;

    std::unique_ptr<AudioEffect> PhysicalReverb::effect() { return std::move(pending_effect_); }

    void PhysicalReverb::set_scene(std::shared_ptr<const AudioRayScene> scene) {
        wait();
        scene_ = std::move(scene);
        scene_dirty_ = true;
    }

    void PhysicalReverb::set_source(const std::optional<glm::vec3> &source) {
        fixed_source_ = source;
        if (!source) scene_dirty_ = true; // back to the shared response: solve it again
    }

    void PhysicalReverb::wait() {
        if (worker_.joinable()) worker_.join();
    }

    RoomAcousticParameters PhysicalReverb::parameters() const {
        std::scoped_lock lock(shared_->mutex);
        return shared_->parameters;
    }

    void PhysicalReverb::update(const glm::vec3 &listener) {
        if (solving_.load(std::memory_order_acquire)) return;
        if (worker_.joinable()) worker_.join(); // finished: its response is already installed
        if (!scene_ || !materials_) return;
        // A reverb tied to a source also follows that source (by the same distance).
        const bool moved = !have_solved_ || glm::distance(listener, solved_at_) > settings_.listener_distance ||
                           (fixed_source_ && glm::distance(*fixed_source_, solved_source_) > settings_.listener_distance);
        if (!moved && !scene_dirty_) return;
        const auto now = std::chrono::steady_clock::now();
        if (have_solved_ && std::chrono::duration<f32>(now - last_start_).count() < settings_.min_interval_seconds) return;
        last_start_ = now;
        solved_at_ = listener;
        have_solved_ = true;
        scene_dirty_ = false;
        solving_.store(true, std::memory_order_release);

        // Where the response's source stands: the source this reverb belongs to, or else in the open direction with the most room, so it is never
        // inside a wall.
        glm::vec3 source = listener;
        if (fixed_source_) {
            source = *fixed_source_;
            solved_source_ = source;
        } else {
            f32 best = 0.0f;
            glm::vec3 best_direction(0.0f, 0.0f, 1.0f);
            const glm::vec3 candidates[] = {{1, 0, 0}, {-1, 0, 0}, {0, 0, 1}, {0, 0, -1}, {0.7071f, 0, 0.7071f}, {-0.7071f, 0, 0.7071f}, {0.7071f, 0, -0.7071f}, {-0.7071f, 0, -0.7071f}};
            for (const glm::vec3 &d : candidates) {
                AudioRayHit hit;
                const f32 free_distance = scene_->closest_hit(listener, d, 100.0f, hit) ? hit.distance : 100.0f;
                if (free_distance > best) {
                    best = free_distance;
                    best_direction = d;
                }
            }
            source = listener + best_direction * std::min(settings_.source_offset, best * 0.5f);
        }
        worker_ = std::jthread([this, shared = shared_, scene = scene_, materials = materials_, settings = settings_, layout = layout_, source, listener] {
            ::SFT::Foundation::Memory::track_current_thread_stack("Audio Reverb Solve");
            ReverbSolver solver(scene, materials);
            RoomImpulseResponse response = solver.solve(source, listener, settings.solver);
            std::shared_ptr<const SampleBuffer> impulse = response.impulse;
            if (impulse && impulse->channels == 4 && layout.channel_count() != 4 && settings.solver.output == ReverbOutput::FirstOrderAmbisonic) {
                impulse = decode_ambisonic_impulse(*impulse, layout);
            } else if (impulse && impulse->channels == 1 && layout.channel_count() > 1) {
                // Mono response on a multichannel bus: the same reverb in every non-LFE channel.
                auto spread = std::make_shared<SampleBuffer>(*impulse);
                const u32 n = layout.channel_count();
                auto data = std::make_shared<std::vector<f32>>(static_cast<usize>(impulse->frames()) * n, 0.0f);
                for (u64 i = 0; i < impulse->frames(); ++i) {
                    for (u32 ch = 0; ch < n; ++ch) {
                        if (!is_lfe(layout.speakers[ch].role)) (*data)[i * n + ch] = (*impulse->samples)[i];
                    }
                }
                spread->channels = n;
                spread->samples = std::move(data);
                impulse = spread;
            }
            {
                std::scoped_lock lock(shared->mutex);
                shared->parameters = response.parameters;
            }
            if (impulse) ImpulseReverbEffect::set_impulse(*shared->link, std::move(impulse));
            solves_.fetch_add(1, std::memory_order_relaxed);
            solving_.store(false, std::memory_order_release);
        });
    }

} // namespace SFT::Audio
