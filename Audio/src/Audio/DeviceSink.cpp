#include <Audio/DeviceSink.hpp>
#include <Audio/PipeWireOutput.hpp>
#include <Foundation/Log.hpp>
#include <Foundation/Iter.hpp>
#include <Audio/Text.hpp>

#include <Audio/Kernels.hpp>
#include <Audio/Realtime.hpp>

#include <miniaudio.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>
#include <cmath>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <format>
#include <string>
#include <string_view>

namespace SFT::Audio {

    namespace {

        ma_channel to_miniaudio(ChannelRole role) noexcept {
            switch (role) {
                case ChannelRole::FrontLeft: return MA_CHANNEL_FRONT_LEFT;
                case ChannelRole::FrontRight: return MA_CHANNEL_FRONT_RIGHT;
                case ChannelRole::Center: return MA_CHANNEL_FRONT_CENTER;
                case ChannelRole::Lfe: return MA_CHANNEL_LFE;
                case ChannelRole::FrontLeftWide: return MA_CHANNEL_FRONT_LEFT_CENTER;
                case ChannelRole::FrontRightWide: return MA_CHANNEL_FRONT_RIGHT_CENTER;
                case ChannelRole::SideLeft: return MA_CHANNEL_SIDE_LEFT;
                case ChannelRole::SideRight: return MA_CHANNEL_SIDE_RIGHT;
                case ChannelRole::RearLeft: return MA_CHANNEL_BACK_LEFT;
                case ChannelRole::RearRight: return MA_CHANNEL_BACK_RIGHT;
                case ChannelRole::TopFrontLeft: return MA_CHANNEL_TOP_FRONT_LEFT;
                case ChannelRole::TopFrontRight: return MA_CHANNEL_TOP_FRONT_RIGHT;
                case ChannelRole::TopRearLeft: return MA_CHANNEL_TOP_BACK_LEFT;
                case ChannelRole::TopRearRight: return MA_CHANNEL_TOP_BACK_RIGHT;
                // miniaudio has no top-side positions: the nearest named top channels.
                case ChannelRole::TopMiddleLeft: return MA_CHANNEL_AUX_0;
                case ChannelRole::TopMiddleRight: return MA_CHANNEL_AUX_1;
                case ChannelRole::Mono: return MA_CHANNEL_MONO;
                case ChannelRole::BackCenter: return MA_CHANNEL_BACK_CENTER;
                case ChannelRole::TopCenter: return MA_CHANNEL_TOP_CENTER;
                case ChannelRole::TopFrontCenter: return MA_CHANNEL_TOP_FRONT_CENTER;
                case ChannelRole::TopRearCenter: return MA_CHANNEL_TOP_BACK_CENTER;
                // Floor-level and second-LFE positions have no miniaudio name; auxiliary channels keep them distinct.
                case ChannelRole::BottomFrontCenter: return MA_CHANNEL_AUX_2;
                case ChannelRole::BottomFrontLeft: return MA_CHANNEL_AUX_3;
                case ChannelRole::BottomFrontRight: return MA_CHANNEL_AUX_4;
                case ChannelRole::Lfe2: return MA_CHANNEL_AUX_5;
                case ChannelRole::Count: break;
            }
            return MA_CHANNEL_NONE;
        }

        struct Callback {
            std::atomic<AudioEngine *> engine{nullptr}; // cleared when a close is abandoned, so a late callback cannot reach a dead engine
            OutputId output = 0;
            u32 channels = 0;
        };

        void data_callback(ma_device *device, void *output, const void *, ma_uint32 frames) {
            // The device thread is the audio thread: flush denormals and ask for audio scheduling (both once per thread).
            prepare_realtime_thread(RealtimeOptions{.period_seconds = static_cast<f64>(frames) / static_cast<f64>(std::max<ma_uint32>(device->sampleRate, 1))});
            auto *cb = static_cast<Callback *>(device->pUserData);
            AudioEngine *engine = cb->engine.load(std::memory_order_acquire);
            if (engine == nullptr) {
                std::memset(output, 0, static_cast<usize>(frames) * cb->channels * sizeof(f32));
                return;
            }
            engine->pull(cb->output, static_cast<f32 *>(output), frames);
        }

        // ---- closing a device -----------------------------------------------------------------------------------------
        //
        // ma_device_uninit() alone does not wake PulseAudio's main loop: it flips the state and joins miniaudio's worker, which sits in
        // pa_mainloop_iterate(block) -> ppoll and only looks at the state again when the server next sends something. A stream the server
        // is not feeding (a suspended or idle source, a PipeWire node that is not scheduled) never sends anything, so the join, and the
        // thread that dropped the device, wait for ever. ma_device_stop() does wake the loop (onDeviceDataLoopWakeup), so a close stops
        // first. A server that does not answer even that must not hold the caller either: the teardown runs on its own thread and is
        // waited for only so long; after that it is abandoned to finish (or not) by itself, which is why everything it touches is owned
        // by the teardown rather than by the caller.
        constexpr std::chrono::seconds close_timeout{3};

        void stop_and_uninit(ma_device &device) {
            if (ma_device_is_started(&device)) {
                ma_device_stop(&device);
            }
            ma_device_uninit(&device);
        }

        /// Runs `teardown` on its own thread and waits up to `close_timeout`. True when it finished; false when it was abandoned, with a
        /// warning naming `what` and `backend`.
        bool teardown_bounded(std::function<void()> teardown, const char *what, const char *backend) {
            struct State {
                std::mutex mutex;
                std::condition_variable finished;
                bool done = false;
            };
            auto state = std::make_shared<State>();
            std::thread worker([state, teardown = std::move(teardown)] {
                teardown();
                {
                    std::lock_guard lock(state->mutex);
                    state->done = true;
                }
                state->finished.notify_all();
            });
            std::unique_lock lock(state->mutex);
            if (state->finished.wait_for(lock, close_timeout, [&] { return state->done; })) {
                lock.unlock();
                worker.join();
                return true;
            }
            lock.unlock();
            worker.detach();
            Foundation::log_warn("audio: closing the {} on the {} backend did not finish within {} s; abandoning it (the server is not answering)",
                                 what, backend, close_timeout.count());
            return false;
        }

    } // namespace

    namespace {

        // ---- which audio system ---------------------------------------------------------------------------------------
        //
        // A Linux machine can have PipeWire, PulseAudio, JACK, bare ALSA, or any mix, and a library being installed says little about
        // whether its server is there (a PipeWire-only box often has libasound but no sound card; a JACK box too). So the sink walks an
        // ordered list and keeps the first system that really produces a device: PulseAudio (which PipeWire's own Pulse server answers as
        // well), native PipeWire, ALSA, JACK, and last the Null backend, which plays nothing. Each system's library is opened only when
        // its turn comes, and a missing one is just a failed candidate. STURDY_AUDIO_BACKEND=pipewire|pulse|alsa|jack|null (a comma
        // separated list is tried in order) overrides the list, for a player to work around a broken setup or for a bug report.
        // Other platforms keep miniaudio's own choice (WASAPI, Core Audio, Web Audio, ...).
        struct Candidate {
            const char *label = "";
            bool pipewire = false;     // the native PipeWire client rather than miniaudio
            bool automatic = false;    // miniaudio picks (non-Linux platforms)
            ma_backend backend = ma_backend_null;
        };

        std::vector<Candidate> backend_candidates() {
#if defined(__linux__)
            static const Candidate all[] = {
                {"PipeWire", true, false, ma_backend_null}, {"PulseAudio", false, false, ma_backend_pulseaudio},
                {"ALSA", false, false, ma_backend_alsa},    {"JACK", false, false, ma_backend_jack},
                {"Null", false, false, ma_backend_null},
            };
            std::vector<Candidate> chosen;
            if (const char *requested = std::getenv("STURDY_AUDIO_BACKEND"); requested != nullptr && *requested != '\0') {
                const std::string_view list{requested};
                usize begin = 0;
                while (begin <= list.size()) {
                    const usize end = std::min(list.find(',', begin), list.size());
                    std::string word{list.substr(begin, end - begin)};
                    std::transform(word.begin(), word.end(), word.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
                    if (word == "pipewire") chosen.push_back(all[0]);
                    else if (word == "pulse" || word == "pulseaudio") chosen.push_back(all[1]);
                    else if (word == "alsa") chosen.push_back(all[2]);
                    else if (word == "jack") chosen.push_back(all[3]);
                    else if (word == "null") chosen.push_back(all[4]);
                    begin = end + 1;
                }
                if (!chosen.empty()) {
                    return chosen;
                }
                Foundation::log_warn("audio: STURDY_AUDIO_BACKEND='{}' names no known audio system; using the default order", requested);
            }
            // PulseAudio first: it is what every desktop (PipeWire's Pulse server included) answers and what has been run the most. Native
            // PipeWire takes over exactly where that is absent -- a PipeWire install without its Pulse server, or without libpulse.
            return {all[1], all[0], all[2], all[3], all[4]};
#else
            return {Candidate{"default", false, true, ma_backend_null}};
#endif
        }

        ma_result init_context(ma_context &context, const Candidate &candidate) {
            if (candidate.automatic) {
                return ma_context_init(nullptr, 0, nullptr, &context);
            }
            return ma_context_init(&candidate.backend, 1, nullptr, &context);
        }

        /// A miniaudio context on the first system that lists at least one device in the wanted direction (the Null backend lists a
        /// fake one and only counts as a last resort). Used where nothing is being opened yet: listing devices and microphone capture.
        ma_result init_context_with_devices(ma_context &context, bool capture, const char **label = nullptr) {
            std::vector<Candidate> candidates = backend_candidates();
            candidates.erase(std::remove_if(candidates.begin(), candidates.end(), [](const Candidate &c) { return c.pipewire; }), candidates.end());
            for (const Candidate &candidate : candidates) {
                if (init_context(context, candidate) != MA_SUCCESS) {
                    continue;
                }
                ma_device_info *list = nullptr;
                ma_uint32 count = 0;
                const ma_result listed = capture ? ma_context_get_devices(&context, nullptr, nullptr, &list, &count)
                                                 : ma_context_get_devices(&context, &list, &count, nullptr, nullptr);
                if (listed == MA_SUCCESS && count > 0 && context.backend != ma_backend_null) {
                    if (label != nullptr) *label = candidate.label;
                    return MA_SUCCESS;
                }
                ma_context_uninit(&context);
            }
            // Nothing lists a device: the last resort, whatever starts.
            for (const Candidate &candidate : candidates) {
                if (init_context(context, candidate) == MA_SUCCESS) {
                    if (label != nullptr) *label = candidate.label;
                    return MA_SUCCESS;
                }
            }
            return MA_NO_BACKEND;
        }

        /// The devices of a context in one direction, with the capabilities each backend can report.
        std::vector<AudioDeviceInfo> list_context_devices(ma_context &context, bool capture) {
            std::vector<AudioDeviceInfo> devices;
            ma_device_info *list = nullptr;
            ma_uint32 count = 0;
            const ma_result result = capture ? ma_context_get_devices(&context, nullptr, nullptr, &list, &count)
                                             : ma_context_get_devices(&context, &list, &count, nullptr, nullptr);
            if (result != MA_SUCCESS) {
                return devices;
            }
            for (ma_uint32 i = 0; i < count; ++i) {
                AudioDeviceInfo info;
                info.name = list[i].name;
                info.is_default = list[i].isDefault != 0;
                // Capabilities need a second query per device; not every backend can answer it.
                ma_device_info detail{};
                if (ma_context_get_device_info(&context, capture ? ma_device_type_capture : ma_device_type_playback, &list[i].id, &detail) == MA_SUCCESS) {
                    for (ma_uint32 f = 0; f < detail.nativeDataFormatCount; ++f) {
                        info.max_channels = std::max<u32>(info.max_channels, detail.nativeDataFormats[f].channels);
                        const u32 rate = detail.nativeDataFormats[f].sampleRate;
                        if (rate != 0 && !Foundation::iter(info.sample_rates).any([rate](u32 existing) { return existing == rate; })) {
                            info.sample_rates.push_back(rate);
                        }
                    }
                    std::sort(info.sample_rates.begin(), info.sample_rates.end());
                }
                devices.push_back(std::move(info));
            }
            return devices;
        }

        // Both directions list the same way. The names come from the first system, in the order DeviceSink::start tries them, that has any
        // device: a name from this list is then one that system accepts when the sink opens it.
        std::vector<AudioDeviceInfo> enumerate_devices(bool capture) {
            for (const Candidate &candidate : backend_candidates()) {
                if (candidate.pipewire) {
                    if (!capture) {
                        std::vector<AudioDeviceInfo> devices = pipewire_playback_devices();
                        if (!devices.empty()) {
                            return devices;
                        }
                    }
                    continue;
                }
                ma_context context;
                if (init_context(context, candidate) != MA_SUCCESS) {
                    continue;
                }
                std::vector<AudioDeviceInfo> devices = list_context_devices(context, capture);
                const bool silent = context.backend == ma_backend_null;
                ma_context_uninit(&context);
                if (!devices.empty() && !silent) {
                    return devices;
                }
            }
            // Nothing real lists a device: whatever starts (the Null backend's one placeholder), as before.
            ma_context context;
            if (init_context_with_devices(context, capture) != MA_SUCCESS) {
                return {};
            }
            std::vector<AudioDeviceInfo> devices = list_context_devices(context, capture);
            ma_context_uninit(&context);
            return devices;
        }

    } // namespace

    std::vector<AudioDeviceInfo> enumerate_playback_devices() { return enumerate_devices(false); }
    std::vector<AudioDeviceInfo> enumerate_capture_devices() { return enumerate_devices(true); }

    struct DeviceSink::Impl {
        struct Running {
            ma_device device{};
            Callback callback;
            std::vector<ma_channel> channel_map;
            std::unique_ptr<PipeWireOutput> pipewire; // set instead of `device` for the native PipeWire system
            bool started = false;
        };
        ma_context context{};
        bool context_ready = false;
        std::string backend = "none";
        bool silent = false;
        std::vector<std::unique_ptr<Running>> devices;

        // Also runs for an attempt that failed half way (the sink tries the next audio system), so nothing is left open behind it.
        ~Impl() {
            for (auto &running : devices) {
                if (running->pipewire) {
                    running->pipewire.reset(); // stops its process callback
                } else {
                    stop_and_uninit(running->device); // stops the callback before the engine can go away
                }
            }
            devices.clear();
            if (context_ready) {
                ma_context_uninit(&context);
            }
        }
    };

    DeviceSink::DeviceSink(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}

    DeviceSink::~DeviceSink() {
        if (!impl_) {
            return;
        }
        // The engine stops being pulled first: if a device never answers its close and is abandoned, its callback must not outlive the engine.
        for (auto &running : impl_->devices) {
            running->callback.engine.store(nullptr, std::memory_order_release);
        }
        const std::string backend = impl_->backend;
        teardown_bounded([owned = std::shared_ptr<Impl>(std::move(impl_))]() mutable { owned.reset(); }, "output devices", backend.c_str());
    }

    u32 DeviceSink::device_count() const noexcept { return static_cast<u32>(impl_->devices.size()); }

    const char *DeviceSink::backend_name() const noexcept { return impl_->backend.c_str(); }

    bool DeviceSink::is_silent() const noexcept { return impl_->silent; }

    ComponentInfo DeviceSink::describe() const {
        ComponentInfo info{UString{"device_sink"}, UString{backend_name()}, {}};
        info.details.push_back(Property::text("backend", UString{backend_name()}));
        info.details.push_back(Property::integer("devices", device_count()));
        info.details.push_back(Property::boolean("silent", is_silent()));
        info.details.push_back(Property::real("output_latency_seconds", output_latency_seconds(), "s"));
        return info;
    }

    f64 DeviceSink::output_latency_seconds() const noexcept {
        if (impl_->devices.empty()) {
            return 0.0;
        }
        if (impl_->devices.front()->pipewire) {
            return impl_->devices.front()->pipewire->latency_seconds();
        }
        const ma_device &device = impl_->devices.front()->device;
        const f64 frames = static_cast<f64>(device.playback.internalPeriodSizeInFrames) * static_cast<f64>(device.playback.internalPeriods);
        return device.playback.internalSampleRate > 0 ? frames / static_cast<f64>(device.playback.internalSampleRate) : 0.0;
    }

    namespace {

        /// Opens every output on one audio system. Any failure leaves nothing behind and is returned for the caller to try the next.
        std::expected<std::unique_ptr<DeviceSink::Impl>, UString> open_on(const Candidate &candidate, AudioEngine &engine,
                                                                           const DeviceSinkConfig &config) {
            auto impl = std::make_unique<DeviceSink::Impl>();
            impl->backend = candidate.label;

            ma_device_info *playback = nullptr;
            ma_uint32 playback_count = 0;
            if (!candidate.pipewire) {
                if (const ma_result result = init_context(impl->context, candidate); result != MA_SUCCESS) {
                    return std::unexpected(UString{std::format("{}: could not be opened (miniaudio error {})", candidate.label, static_cast<int>(result))});
                }
                impl->context_ready = true;
                impl->backend = ma_get_backend_name(impl->context.backend);
                impl->silent = impl->context.backend == ma_backend_null;
                if (ma_context_get_devices(&impl->context, &playback, &playback_count, nullptr, nullptr) != MA_SUCCESS) {
                    playback_count = 0;
                }
            }

            for (OutputId output = 0; output < engine.output_count(); ++output) {
                const UString name = output < config.device_names.size() ? config.device_names[output] : UString{};
                if (name.empty() && output != primary_output) {
                    continue;
                }
                const OutputDesc &desc = engine.config().outputs[output];
                const SpeakerLayout layout = desc.kind == OutputDesc::Kind::Binaural ? SpeakerLayout::stereo() : desc.layout;
                auto running = std::make_unique<DeviceSink::Impl::Running>();
                {
                    // Say which device this output plays on (the default device by its name when the backend lists it), so the
                    // engine's description of the output can tell an application.
                    UString device = name;
                    if (device.empty()) {
                        device = "default";
                        for (ma_uint32 i = 0; i < playback_count; ++i) {
                            if (playback[i].isDefault) {
                                device = text_from_bytes(playback[i].name);
                                break;
                            }
                        }
                    }
                    engine.set_output_device(output, device);
                }

#if defined(__linux__)
                if (candidate.pipewire) {
                    auto opened = PipeWireOutput::open(engine, output, layout, name);
                    if (!opened) {
                        return std::unexpected(opened.error());
                    }
                    running->pipewire = std::move(*opened);
                    impl->devices.push_back(std::move(running));
                    continue;
                }
#endif
                const ma_device_id *device_id = nullptr;
                if (!name.empty()) {
                    for (ma_uint32 i = 0; i < playback_count; ++i) {
                        if (name == text_from_bytes(playback[i].name)) {
                            device_id = &playback[i].id;
                            break;
                        }
                    }
                    if (device_id == nullptr) {
                        return std::unexpected(UString{std::format("{}: no playback device named '{}'", candidate.label, name)});
                    }
                }
                running->callback.engine.store(&engine, std::memory_order_release);
                running->callback.output = output;
                running->callback.channels = layout.channel_count();
                for (const Speaker &s : layout.speakers) {
                    running->channel_map.push_back(to_miniaudio(s.role));
                }

                ma_device_config device_config = ma_device_config_init(ma_device_type_playback);
                device_config.playback.pDeviceID = device_id;
                device_config.playback.format = ma_format_f32;
                device_config.playback.channels = layout.channel_count();
                device_config.playback.pChannelMap = running->channel_map.data();
                device_config.sampleRate = engine.config().sample_rate;
                device_config.periodSizeInFrames = engine.config().block_frames;
                device_config.performanceProfile = ma_performance_profile_low_latency;
                device_config.dataCallback = data_callback;
                device_config.pUserData = &running->callback;
                if (ma_device_init(&impl->context, &device_config, &running->device) != MA_SUCCESS) {
                    return std::unexpected(UString{std::format("{}: could not open the playback device for output '{}'", candidate.label, desc.name)});
                }
                impl->devices.push_back(std::move(running));
            }

            // Start the secondaries first so their FIFOs are being drained by the time the primary begins feeding them.
            for (usize i = impl->devices.size(); i-- > 0;) {
                auto &running = *impl->devices[i];
                const bool started = running.pipewire ? running.pipewire->start() : ma_device_start(&running.device) == MA_SUCCESS;
                if (!started) {
                    return std::unexpected(UString{std::format("{}: could not start a playback device", candidate.label)});
                }
                running.started = true;
            }
            return impl;
        }

    } // namespace

    std::expected<std::unique_ptr<DeviceSink>, UString> DeviceSink::start(AudioEngine &engine, const DeviceSinkConfig &config) {
        std::string failures;
        for (const Candidate &candidate : backend_candidates()) {
            auto opened = open_on(candidate, engine, config);
            if (opened) {
                if ((*opened)->silent) {
                    Foundation::log_warn("audio: no audio system was found ({}); output is silent", failures.empty() ? "none installed" : failures);
                } else {
                    Foundation::log_info("audio: using the {} backend{}", (*opened)->backend, failures.empty() ? "" : std::format(" (after {})", failures));
                }
                return std::unique_ptr<DeviceSink>(new DeviceSink(std::move(*opened)));
            }
            failures += (failures.empty() ? "" : "; ") + std::string(opened.error().c_str());
        }
        return std::unexpected(UString{std::format("audio: no audio system could be opened ({})", failures)});
    }

    // ---- capture --------------------------------------------------------------------------------------------------

    namespace {
        constexpr usize kMaxTaps = 8; // slot 0 is the playable source

        struct CaptureContext {
            std::array<std::atomic<LiveSource *>, kMaxTaps> sinks{};
            std::unique_ptr<std::atomic<f32>[]> peaks;
            u32 channels = 0;
            std::atomic<u64> dropped{0};
        };

        void capture_callback(ma_device *device, void *, const void *input, ma_uint32 frames) {
            prepare_realtime_thread(RealtimeOptions{.period_seconds = static_cast<f64>(frames) / static_cast<f64>(std::max<ma_uint32>(device->sampleRate, 1))});
            auto *context = static_cast<CaptureContext *>(device->pUserData);
            const f32 *samples = static_cast<const f32 *>(input);
            for (auto &slot : context->sinks) {
                if (LiveSource *sink = slot.load(std::memory_order_acquire)) {
                    const usize accepted = sink->push(samples, frames);
                    if (accepted < frames) {
                        context->dropped.fetch_add(frames - accepted, std::memory_order_relaxed);
                    }
                }
            }
            // Per-channel peaks for metering: planar reads of one interleaved block.
            const u32 channels = context->channels;
            for (u32 c = 0; c < channels; ++c) {
                f32 peak = 0.0f;
                for (ma_uint32 i = 0; i < frames; ++i) {
                    peak = std::max(peak, std::fabs(samples[static_cast<usize>(i) * channels + c]));
                }
                f32 current = context->peaks[c].load(std::memory_order_relaxed);
                while (peak > current && !context->peaks[c].compare_exchange_weak(current, peak, std::memory_order_relaxed)) {
                }
            }
        }
    } // namespace

    struct CaptureDevice::Impl {
        ma_context context{};
        bool context_ready = false;
        ma_device device{};
        bool device_ready = false;
        std::vector<std::shared_ptr<LiveSource>> sources; // [0] is the playable source, the rest are taps
        u32 sample_rate = 48000;
        u32 channels = 1;
        UString name;
        ChannelLayoutInfo layout;
        CaptureContext callback_context;
        usize ring_frames = 0;
        std::string backend = "unknown";

        // Also runs for a start() that failed half way, so the device and context are never left open behind it.
        ~Impl() {
            if (device_ready) {
                stop_and_uninit(device); // the callback is stopped before the rings go away
            }
            if (context_ready) {
                ma_context_uninit(&context);
            }
        }
    };

    CaptureDevice::CaptureDevice(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}

    CaptureDevice::~CaptureDevice() {
        if (!impl_) {
            return;
        }
        // Closed on its own thread and waited for only so long (see teardown_bounded): the device, its context and the rings the callback
        // writes to are owned by the teardown, so a close that never returns is abandoned with them rather than freed under it.
        const std::string backend = impl_->backend;
        teardown_bounded([owned = std::shared_ptr<Impl>(std::move(impl_))]() mutable { owned.reset(); }, "capture device", backend.c_str());
    }

    std::shared_ptr<LiveSource> CaptureDevice::source() const { return impl_->sources.front(); }
    u32 CaptureDevice::channels() const noexcept { return impl_->channels; }
    u32 CaptureDevice::sample_rate() const noexcept { return impl_->sample_rate; }
    const UString &CaptureDevice::device_name() const noexcept { return impl_->name; }
    ChannelLayoutInfo CaptureDevice::layout() const { return impl_->layout; }
    u64 CaptureDevice::dropped_samples() const noexcept { return impl_->callback_context.dropped.load(std::memory_order_relaxed); }

    ComponentInfo CaptureDevice::describe() const {
        ComponentInfo info{UString{"capture_device"}, impl_->name, {}};
        info.details.push_back(Property::integer("channels", channels()));
        info.details.push_back(Property::integer("sample_rate", sample_rate(), "Hz"));
        info.details.push_back(Property::text("layout", layout().describe()));
        info.details.push_back(Property::integer("dropped_samples", static_cast<i64>(dropped_samples())));
        if (const auto live = source()) {
            info.details.push_back(Property::integer("underruns", static_cast<i64>(live->underruns())));
        }
        return info;
    }

    f32 CaptureDevice::take_channel_peak(u32 channel) noexcept {
        return channel < impl_->channels ? impl_->callback_context.peaks[channel].exchange(0.0f, std::memory_order_relaxed) : 0.0f;
    }

    std::shared_ptr<LiveSource> CaptureDevice::add_tap(f32 buffer_seconds) {
        Impl &m = *impl_;
        if (m.sources.size() >= kMaxTaps) {
            return nullptr;
        }
        const usize frames = static_cast<usize>(std::max(buffer_seconds, 0.1f) * static_cast<f32>(m.sample_rate));
        // Taps deliver every frame exactly once at the capture rate: no cushion, no drift steering, no dropping.
        auto tap = std::make_shared<LiveSource>(m.channels, m.sample_rate, m.sample_rate, frames, LiveSourceOptions{.adaptive = false});
        tap->set_layout(m.layout);
        m.sources.push_back(tap);
        m.callback_context.sinks[m.sources.size() - 1].store(tap.get(), std::memory_order_release);
        return tap;
    }

    std::expected<std::unique_ptr<CaptureDevice>, UString> CaptureDevice::start(const UString &device_name, u32 sample_rate, f32 buffer_seconds) {
        CaptureConfig config;
        config.device_name = device_name;
        config.sample_rate = sample_rate;
        config.buffer_seconds = buffer_seconds;
        return start(config);
    }

    std::expected<std::unique_ptr<CaptureDevice>, UString> CaptureDevice::start(const CaptureConfig &requested) {
        auto impl = std::make_unique<Impl>();
        const char *backend_label = "unknown";
        if (init_context_with_devices(impl->context, true, &backend_label) != MA_SUCCESS) {
            return std::unexpected("audio: could not initialize the audio backend");
        }
        impl->context_ready = true;
        impl->backend = backend_label;

        const ma_device_id *device_id = nullptr;
        ma_device_info *capture = nullptr;
        ma_uint32 capture_count = 0;
        if (ma_context_get_devices(&impl->context, nullptr, nullptr, &capture, &capture_count) != MA_SUCCESS) {
            capture_count = 0;
        }
        ma_device_info chosen{};
        bool have_info = false;
        for (ma_uint32 i = 0; i < capture_count; ++i) {
            const bool match = requested.device_name.empty() ? capture[i].isDefault != 0 : requested.device_name == text_from_bytes(capture[i].name);
            if (match) {
                if (!requested.device_name.empty() || device_id == nullptr) {
                    device_id = &capture[i].id;
                    impl->name = capture[i].name;
                    have_info = ma_context_get_device_info(&impl->context, ma_device_type_capture, &capture[i].id, &chosen) == MA_SUCCESS;
                }
                if (!requested.device_name.empty()) {
                    break;
                }
            }
        }
        if (!requested.device_name.empty() && device_id == nullptr) {
            return std::unexpected(UString{std::format("audio: no capture device named '{}'", requested.device_name)});
        }

        // Everything the hardware offers unless told otherwise: a stereo mic gets 2, an interface with 32 inputs gets 32.
        u32 channels = requested.channels;
        if (channels == 0) {
            channels = 0;
            if (have_info) {
                for (ma_uint32 f = 0; f < chosen.nativeDataFormatCount; ++f) {
                    channels = std::max<u32>(channels, chosen.nativeDataFormats[f].channels);
                }
            }
            if (channels == 0) {
                channels = 1; // a backend that cannot say: start with one and read what the device settles on
            }
        }
        channels = std::min(channels, max_source_channels);

        ma_device_config config = ma_device_config_init(ma_device_type_capture);
        config.capture.pDeviceID = device_id;
        config.capture.format = ma_format_f32;
        config.capture.channels = channels;
        config.sampleRate = requested.sample_rate;
        config.performanceProfile = ma_performance_profile_low_latency;
        config.dataCallback = capture_callback;
        config.pUserData = &impl->callback_context;
        impl->callback_context.channels = channels;
        impl->callback_context.peaks = std::make_unique<std::atomic<f32>[]>(channels);
        for (u32 c = 0; c < channels; ++c) {
            impl->callback_context.peaks[c].store(0.0f, std::memory_order_relaxed);
        }
        if (ma_device_init(&impl->context, &config, &impl->device) != MA_SUCCESS) {
            return std::unexpected("audio: could not open the capture device (" + std::to_string(channels) + " channels at " + std::to_string(requested.sample_rate) + " Hz)");
        }
        impl->device_ready = true;
        // The device may have settled on other values than requested; the source is built from what it really delivers.
        impl->channels = impl->device.capture.channels;
        impl->sample_rate = impl->device.sampleRate;
        if (impl->channels != channels) {
            impl->callback_context.channels = impl->channels;
            impl->callback_context.peaks = std::make_unique<std::atomic<f32>[]>(impl->channels);
            for (u32 c = 0; c < impl->channels; ++c) {
                impl->callback_context.peaks[c].store(0.0f, std::memory_order_relaxed);
            }
        }
        impl->layout = requested.layout && requested.layout->channels == impl->channels
                           ? *requested.layout
                           : (impl->channels <= 2 ? ChannelLayoutInfo::guess(impl->channels) : ChannelLayoutInfo::discrete(impl->channels));

        const u32 engine_rate = requested.engine_rate != 0 ? requested.engine_rate : impl->sample_rate;
        const usize ring = static_cast<usize>(std::max(requested.buffer_seconds, 0.1f) * static_cast<f32>(impl->sample_rate));
        LiveSourceOptions options;
        options.prefill_frames = static_cast<u32>(std::max(requested.cushion_seconds, 0.0f) * static_cast<f32>(impl->sample_rate));
        options.max_latency_frames = options.prefill_frames * 8;
        options.adaptive = options.prefill_frames > 0;
        auto primary = std::make_shared<LiveSource>(impl->channels, impl->sample_rate, engine_rate, ring, options);
        primary->set_layout(impl->layout);
        impl->sources.push_back(primary);
        impl->callback_context.sinks[0].store(primary.get(), std::memory_order_release);

        if (ma_device_start(&impl->device) != MA_SUCCESS) {
            return std::unexpected("audio: could not start the capture device");
        }
        return std::unique_ptr<CaptureDevice>(new CaptureDevice(std::move(impl)));
    }

} // namespace SFT::Audio
