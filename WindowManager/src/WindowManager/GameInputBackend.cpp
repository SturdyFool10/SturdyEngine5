#include <WindowManager/GameInputBackend.hpp>

#include <WindowManager/ControllerIdentity.hpp>

// The real implementation exists only on Windows, in a build that found `GameInput.h` (API version 1 or newer). Everywhere else the same
// functions exist and report "no GameInput".
#if defined(_WIN32) && __has_include(<GameInput.h>)
#define STURDY_GAMEINPUT_HEADER 1
#endif

#if defined(STURDY_GAMEINPUT_HEADER)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <audioclient.h>
#include <mmdeviceapi.h>

#include <GameInput.h>

#if defined(GAMEINPUT_API_VERSION) && GAMEINPUT_API_VERSION >= 1
#define STURDY_GAMEINPUT 1
#endif
#endif

#if defined(STURDY_GAMEINPUT)

#include <Async/Mutex.hpp>

#include <algorithm>
#include <atomic>
#include <bit>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <numbers>
#include <thread>

#if GAMEINPUT_API_VERSION == 4
namespace GI = ::GameInput::v4;
#elif GAMEINPUT_API_VERSION == 3
namespace GI = ::GameInput::v3;
#elif GAMEINPUT_API_VERSION == 2
namespace GI = ::GameInput::v2;
#else
namespace GI = ::GameInput::v1;
#endif

namespace SFT::WindowManager::Gamepads::GameInputBackend {

    namespace {

        using Clock = std::chrono::steady_clock;

        constexpr f32 kStandardGravity = 9.80665f;

        // What a device is, as far as this backend is concerned. One device can be several (a keyboard and mouse receiver).
        constexpr u32 kRoleGamepad = 1u << 0;
        constexpr u32 kRoleController = 1u << 1;
        constexpr u32 kRoleKeyboard = 1u << 2;
        constexpr u32 kRoleMouse = 1u << 3;
        constexpr u32 kRoleTouch = 1u << 4;

#if GAMEINPUT_API_VERSION >= 2
#define STURDY_GAMEINPUT_HAPTICS 1
#endif

        // -------------------------------------------------------------------------------------------------------------------------
        // Haptics: GameInput describes a pad's motors as channels of an audio endpoint; playing a waveform on a channel makes the motor move.
        // -------------------------------------------------------------------------------------------------------------------------

#if defined(STURDY_GAMEINPUT_HAPTICS)

        // The COM ids WASAPI needs, written out so the build does not depend on a uuid library.
        constexpr GUID kClsidDeviceEnumerator = {0xBCDE0395, 0xE52F, 0x467C, {0x8E, 0x3D, 0xC4, 0x57, 0x92, 0x91, 0x69, 0x2E}};
        constexpr GUID kIidDeviceEnumerator = {0xA95664D2, 0x9614, 0x4F35, {0xA7, 0x46, 0xDE, 0x8D, 0xB6, 0x36, 0x17, 0xE6}};
        constexpr GUID kIidAudioClient = {0x1CB9AD4C, 0xDBFA, 0x4C32, {0xB1, 0x78, 0xC2, 0xF5, 0x68, 0xA7, 0x03, 0xB2}};
        constexpr GUID kIidAudioRenderClient = {0xF294ACFC, 0x3146, 0x4483, {0xA7, 0xBF, 0xAD, 0xDC, 0xA7, 0xC2, 0x60, 0xE2}};
        constexpr GUID kSubtypeIeeeFloat = {0x00000003, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71}};

        /// Plays short sine pulses on chosen channels of an audio endpoint, on a thread of its own that sleeps while nothing is playing.
        class HapticPlayer {
          public:
            HapticPlayer(std::wstring endpoint, u32 channel_count) : endpoint_(std::move(endpoint)), channel_count_(channel_count) {}

            ~HapticPlayer() {
                {
                    const std::lock_guard lock{mutex_};
                    quit_ = true;
                }
                wake_.notify_all();
                if (thread_.joinable()) {
                    thread_.join();
                }
            }

            HapticPlayer(const HapticPlayer &) = delete;
            HapticPlayer &operator=(const HapticPlayer &) = delete;

            /// Starts a pulse on `channel`. False when the endpoint could not be opened.
            bool play(u32 channel, f32 amplitude, f32 frequency_hz, u32 duration_ms) {
                {
                    const std::lock_guard lock{mutex_};
                    if (failed_ || channel >= channel_count_) {
                        return false;
                    }
                    if (!thread_.joinable()) {
                        thread_ = std::thread([this] { run(); });
                    }
                    // A new pulse on a channel replaces the one playing there.
                    std::erase_if(pulses_, [&](const Pulse &p) { return p.channel == channel; });
                    pulses_.push_back(Pulse{channel, std::clamp(amplitude, 0.0f, 1.0f), std::max(frequency_hz, 1.0f), 0.0f, duration_ms * 0.001f, 0.0f});
                }
                wake_.notify_all();
                return true;
            }

            void stop() {
                const std::lock_guard lock{mutex_};
                pulses_.clear();
            }

          private:
            struct Pulse {
                u32 channel = 0;
                f32 amplitude = 0.0f;
                f32 frequency = 0.0f;
                f32 phase = 0.0f;
                f32 seconds = 0.0f;
                f32 played = 0.0f;
            };

            void run() {
                ::SFT::Foundation::Memory::track_current_thread_stack("GameInput");
                const bool com = SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED));
                IMMDeviceEnumerator *enumerator = nullptr;
                IMMDevice *device = nullptr;
                IAudioClient *client = nullptr;
                IAudioRenderClient *render = nullptr;
                WAVEFORMATEX *format = nullptr;
                UINT32 buffer_frames = 0;
                bool opened = false;
                do {
                    if (FAILED(CoCreateInstance(kClsidDeviceEnumerator, nullptr, CLSCTX_ALL, kIidDeviceEnumerator, reinterpret_cast<void **>(&enumerator)))) {
                        break;
                    }
                    if (FAILED(enumerator->GetDevice(endpoint_.c_str(), &device))) {
                        break;
                    }
                    if (FAILED(device->Activate(kIidAudioClient, CLSCTX_ALL, nullptr, reinterpret_cast<void **>(&client)))) {
                        break;
                    }
                    if (FAILED(client->GetMixFormat(&format)) || format == nullptr) {
                        break;
                    }
                    // 40 ms of buffer, in 100 ns units.
                    if (FAILED(client->Initialize(AUDCLNT_SHAREMODE_SHARED, 0, 400000, 0, format, nullptr))) {
                        break;
                    }
                    if (FAILED(client->GetBufferSize(&buffer_frames)) || FAILED(client->GetService(kIidAudioRenderClient, reinterpret_cast<void **>(&render)))) {
                        break;
                    }
                    opened = true;
                } while (false);

                if (!opened) {
                    const std::lock_guard lock{mutex_};
                    failed_ = true;
                    pulses_.clear();
                } else {
                    run_loop(client, render, *format, buffer_frames);
                }
                if (render != nullptr) {
                    render->Release();
                }
                if (client != nullptr) {
                    client->Release();
                }
                if (format != nullptr) {
                    CoTaskMemFree(format);
                }
                if (device != nullptr) {
                    device->Release();
                }
                if (enumerator != nullptr) {
                    enumerator->Release();
                }
                if (com) {
                    CoUninitialize();
                }
            }

            void run_loop(IAudioClient *client, IAudioRenderClient *render, const WAVEFORMATEX &format, UINT32 buffer_frames) {
                const u32 channels = format.nChannels;
                const f32 rate = static_cast<f32>(format.nSamplesPerSec);
                bool is_float = format.wFormatTag == WAVE_FORMAT_IEEE_FLOAT;
                if (format.wFormatTag == WAVE_FORMAT_EXTENSIBLE) {
                    const auto &extensible = reinterpret_cast<const WAVEFORMATEXTENSIBLE &>(format);
                    is_float = IsEqualGUID(extensible.SubFormat, kSubtypeIeeeFloat) != 0;
                }
                const bool is_16 = !is_float && format.wBitsPerSample == 16;
                if (!is_float && !is_16) {
                    const std::lock_guard lock{mutex_};
                    failed_ = true; // a mix format this player does not write
                    pulses_.clear();
                    return;
                }
                bool running = false;
                std::vector<f32> frame(channels);
                while (true) {
                    {
                        std::unique_lock lock{mutex_};
                        if (pulses_.empty()) {
                            if (running) {
                                client->Stop();
                                client->Reset();
                                running = false;
                            }
                            wake_.wait(lock, [this] { return quit_ || !pulses_.empty(); });
                        }
                        if (quit_) {
                            break;
                        }
                    }
                    if (!running) {
                        if (FAILED(client->Start())) {
                            const std::lock_guard lock{mutex_};
                            failed_ = true;
                            pulses_.clear();
                            break;
                        }
                        running = true;
                    }
                    UINT32 padding = 0;
                    if (FAILED(client->GetCurrentPadding(&padding))) {
                        break;
                    }
                    const UINT32 frames = buffer_frames - padding;
                    if (frames > 0) {
                        BYTE *data = nullptr;
                        if (SUCCEEDED(render->GetBuffer(frames, &data)) && data != nullptr) {
                            const std::lock_guard lock{mutex_};
                            for (UINT32 i = 0; i < frames; ++i) {
                                std::fill(frame.begin(), frame.end(), 0.0f);
                                for (Pulse &pulse : pulses_) {
                                    if (pulse.played >= pulse.seconds || pulse.channel >= channels) {
                                        continue;
                                    }
                                    // A 4 ms fade in and out keeps the start and end from clicking.
                                    const f32 fade = std::min({1.0f, pulse.played / 0.004f, (pulse.seconds - pulse.played) / 0.004f});
                                    frame[pulse.channel] += pulse.amplitude * std::max(fade, 0.0f) * std::sin(pulse.phase);
                                    pulse.phase += 2.0f * std::numbers::pi_v<f32> * pulse.frequency / rate;
                                    if (pulse.phase > 2.0f * std::numbers::pi_v<f32>) {
                                        pulse.phase -= 2.0f * std::numbers::pi_v<f32>;
                                    }
                                    pulse.played += 1.0f / rate;
                                }
                                for (u32 c = 0; c < channels; ++c) {
                                    const f32 value = std::clamp(frame[c], -1.0f, 1.0f);
                                    if (is_float) {
                                        reinterpret_cast<f32 *>(data)[static_cast<usize>(i) * channels + c] = value;
                                    } else {
                                        reinterpret_cast<i16 *>(data)[static_cast<usize>(i) * channels + c] = static_cast<i16>(value * 32767.0f);
                                    }
                                }
                            }
                            std::erase_if(pulses_, [](const Pulse &p) { return p.played >= p.seconds; });
                            render->ReleaseBuffer(frames, 0);
                        }
                    }
                    std::this_thread::sleep_for(std::chrono::milliseconds(4));
                }
                if (running) {
                    client->Stop();
                }
            }

            std::wstring endpoint_;
            u32 channel_count_ = 0;
            std::mutex mutex_;
            std::condition_variable wake_;
            std::thread thread_;
            std::vector<Pulse> pulses_;
            bool quit_ = false;
            bool failed_ = false;
        };

#endif // STURDY_GAMEINPUT_HAPTICS

        // -------------------------------------------------------------------------------------------------------------------------
        // Battery: GameInput has none, so XInput's is read for the pads it can be matched to.
        // -------------------------------------------------------------------------------------------------------------------------

        struct XInputBatteryInformation {
            BYTE battery_type;
            BYTE battery_level;
        };
        struct XInputGamepadState {
            DWORD packet;
            WORD buttons;
            BYTE left_trigger;
            BYTE right_trigger;
            SHORT thumbs[4];
        };

        struct XInput {
            HMODULE library = nullptr;
            DWORD(WINAPI *get_state)(DWORD, XInputGamepadState *) = nullptr;
            DWORD(WINAPI *get_battery)(DWORD, BYTE, XInputBatteryInformation *) = nullptr;
            bool tried = false;
        };

        [[nodiscard]] XInput &xinput() {
            static XInput instance;
            if (!instance.tried) {
                instance.tried = true;
                for (const wchar_t *name : {L"xinput1_4.dll", L"xinput1_3.dll"}) {
                    instance.library = LoadLibraryW(name);
                    if (instance.library != nullptr) {
                        break;
                    }
                }
                if (instance.library != nullptr) {
                    instance.get_state = reinterpret_cast<decltype(instance.get_state)>(reinterpret_cast<void *>(GetProcAddress(instance.library, "XInputGetState")));
                    instance.get_battery =
                        reinterpret_cast<decltype(instance.get_battery)>(reinterpret_cast<void *>(GetProcAddress(instance.library, "XInputGetBatteryInformation")));
                }
            }
            return instance;
        }

        [[nodiscard]] std::optional<Battery> read_battery(u32 slot) noexcept {
            XInput &x = xinput();
            if (x.get_battery == nullptr || slot > 3) {
                return std::nullopt;
            }
            XInputBatteryInformation info{};
            if (x.get_battery(slot, 0 /* BATTERY_DEVTYPE_GAMEPAD */, &info) != ERROR_SUCCESS) {
                return std::nullopt;
            }
            Battery out;
            switch (info.battery_type) {
                case 0: return std::nullopt; // disconnected
                case 1: out.wired = true; return out;
                case 2:
                case 3: break; // alkaline, NiMH
                default: return std::nullopt;
            }
            switch (info.battery_level) {
                case 0: out.percent = 0; break;
                case 1: out.percent = 25; break;
                case 2: out.percent = 60; break;
                default: out.percent = 100; break;
            }
            return out;
        }

        /// The XInput slots with a pad in them.
        [[nodiscard]] std::vector<u32> connected_xinput_slots() {
            std::vector<u32> out;
            XInput &x = xinput();
            if (x.get_state == nullptr) {
                return out;
            }
            for (u32 slot = 0; slot < 4; ++slot) {
                XInputGamepadState state{};
                if (x.get_state(slot, &state) == ERROR_SUCCESS) {
                    out.push_back(slot);
                }
            }
            return out;
        }

        // -------------------------------------------------------------------------------------------------------------------------
        // Devices
        // -------------------------------------------------------------------------------------------------------------------------

        struct Record {
            u32 id = 0;
            u32 roles = 0;
            GI::IGameInputDevice *device = nullptr;
            std::string name;
            u16 vendor = 0;
            u16 product = 0;
            DeviceKind kind = DeviceKind::Standard;
            GI::GameInputKind input_kind = GI::GameInputKindUnknown;
            bool rumble = false;
            bool trigger_rumble = false;
            bool accelerometer = false;
            bool gyroscope = false;
            bool guide_button = false;
            bool share_button = false;
            u32 lighting_groups = 0;
            bool connected = true;
            /// Bit 0: Guide held, bit 1: Share held (from the system button callback on API 1-3, read on API 4).
            u32 system_buttons = 0;
            GI::GameInputRumbleParams rumble_params{};
            bool rumbling = false;
            Clock::time_point rumble_until{};
            GI::GameInputCallbackToken system_token = 0;
            // Raw controllers
            ControllerClass controller_class = ControllerClass::Other;
            // Keyboards and mice
            KeyboardInfo keyboard;
            MouseInfo mouse;
            bool mouse_baseline = false;
            i64 mouse_last_x = 0;
            i64 mouse_last_y = 0;
            i64 mouse_last_wheel_x = 0;
            i64 mouse_last_wheel_y = 0;
            // Touch
            std::vector<TouchSurfaceInfo> surfaces;
            // Haptics
            std::vector<HapticLocation> haptic_locations;
            bool haptics_probed = false;
#if defined(STURDY_GAMEINPUT_HAPTICS)
            std::wstring haptic_endpoint;
            std::shared_ptr<HapticPlayer> haptic_player;
#endif
            // Battery
            std::optional<Battery> battery_cache;
            Clock::time_point battery_checked{};
        };

        struct Service {
            HMODULE library = nullptr;
            GI::IGameInput *input = nullptr;
            GI::GameInputCallbackToken device_token = 0;
            bool started = false;
            u32 next_index = 0;
            std::map<u32, Record> records;
            std::vector<Change> changes;
        };

        Async::Mutex<Service> &service() {
            static Async::Mutex<Service> instance;
            return instance;
        }

        [[nodiscard]] u32 roles_of(GI::GameInputKind kind) noexcept {
            u32 roles = 0;
            if ((kind & GI::GameInputKindGamepad) != 0) {
                roles |= kRoleGamepad;
            } else if ((kind & GI::GameInputKindController) != 0) {
                // Raw controller: wheels, sticks, arcade sticks. A pad that is already a gamepad is not also listed as one.
                roles |= kRoleController;
            }
            if ((kind & GI::GameInputKindKeyboard) != 0) {
                roles |= kRoleKeyboard;
            }
            if ((kind & GI::GameInputKindMouse) != 0) {
                roles |= kRoleMouse;
            }
#if GAMEINPUT_API_VERSION >= 4
            if ((kind & GI::GameInputKindTouch) != 0) {
                roles |= kRoleTouch;
            }
#endif
            return roles;
        }

        [[nodiscard]] GI::GameInputKind wanted_kinds() noexcept {
            GI::GameInputKind kinds = GI::GameInputKindGamepad | GI::GameInputKindController | GI::GameInputKindKeyboard | GI::GameInputKindMouse;
#if GAMEINPUT_API_VERSION >= 4
            kinds = kinds | GI::GameInputKindTouch;
#endif
            return kinds;
        }

        /// What a device's description says about it, read once when it connects. Fills the record; false for a device with nothing this backend
        /// serves.
        [[nodiscard]] bool describe(GI::IGameInputDevice *device, Record &out) {
            GI::GameInputKind supported = GI::GameInputKindUnknown;
            const GI::GameInputKeyboardInfo *keyboard_info = nullptr;
            const GI::GameInputMouseInfo *mouse_info = nullptr;
#if GAMEINPUT_API_VERSION >= 4
            supported = device->GetSupportedInput();
            out.vendor = device->GetVendorId();
            out.product = device->GetProductId();
            const uint32_t bytes = device->GetDisplayName(0, nullptr);
            if (bytes > 1) {
                std::string text(bytes, '\0');
                device->GetDisplayName(bytes, text.data());
                text.resize(std::strlen(text.c_str()));
                out.name = std::move(text);
            }
            const GI::GameInputRumbleMotors motors = device->GetSupportedRumbleMotors();
            out.rumble = (motors & (GI::GameInputRumbleLowFrequency | GI::GameInputRumbleHighFrequency)) != 0;
            out.trigger_rumble = (motors & (GI::GameInputRumbleLeftTrigger | GI::GameInputRumbleRightTrigger)) != 0;
            const GI::GameInputSystemButtons buttons = device->GetSupportedSystemButtons();
            out.guide_button = (buttons & GI::GameInputSystemButtonGuide) != 0;
            out.share_button = (buttons & GI::GameInputSystemButtonShare) != 0;
            GI::GameInputSensorsInfo sensors{};
            if (device->GetSensorsInfo(&sensors)) {
                out.accelerometer = (sensors.supportedSensors & GI::GameInputSensorsAccelerometer) != 0;
                out.gyroscope = (sensors.supportedSensors & GI::GameInputSensorsGyrometer) != 0;
            }
            out.lighting_groups = static_cast<u32>(device->GetSupportedLightingGroups());
            GI::GameInputKeyboardInfo keyboard_storage{};
            if ((supported & GI::GameInputKindKeyboard) != 0 && device->GetKeyboardInfo(&keyboard_storage)) {
                keyboard_info = &keyboard_storage;
            }
            GI::GameInputMouseInfo mouse_storage{};
            if ((supported & GI::GameInputKindMouse) != 0 && device->GetMouseInfo(&mouse_storage)) {
                mouse_info = &mouse_storage;
            }
            const uint32_t surfaces = device->GetTouchSurfaceCount();
            for (uint32_t i = 0; i < surfaces; ++i) {
                GI::GameInputTouchSurfaceInfo info{};
                if (SUCCEEDED(device->GetTouchSurfaceInfo(i, &info))) {
                    TouchSurfaceInfo surface;
                    surface.index = i;
                    surface.surface = info.type == GI::GameInputTouchSurfaceTypeTouchscreen ? TouchSurface::Touchscreen
                                      : info.type == GI::GameInputTouchSurfaceTypeTouchpad   ? TouchSurface::TrackpadAbsolute
                                                                                              : TouchSurface::Unknown;
                    surface.max_contacts = info.maxContactCount;
                    surface.width = info.padWidth;
                    surface.height = info.padHeight;
                    out.surfaces.push_back(surface);
                }
            }
            keyboard_info = keyboard_info != nullptr ? &keyboard_storage : nullptr;
            out.input_kind = supported;
            if (keyboard_info != nullptr) {
                out.keyboard.key_count = keyboard_info->keyCount;
                out.keyboard.function_key_count = keyboard_info->functionKeyCount;
                out.keyboard.max_simultaneous_keys = keyboard_info->maxSimultaneousKeys;
                out.keyboard.layout_kind = static_cast<i32>(keyboard_info->kind);
            }
            if (mouse_info != nullptr) {
                out.mouse.button_count = static_cast<u32>(std::popcount(static_cast<u32>(mouse_info->supportedButtons) & 0x1Fu));
                out.mouse.sample_rate_hz = mouse_info->sampleRate;
                out.mouse.has_wheel_x = mouse_info->hasWheelX;
                out.mouse.has_wheel_y = mouse_info->hasWheelY;
            }
#else
            const GI::GameInputDeviceInfo *info = nullptr;
            if (FAILED(device->GetDeviceInfo(&info)) || info == nullptr) {
                return false;
            }
            supported = info->supportedInput;
            out.vendor = info->vendorId;
            out.product = info->productId;
            if (info->displayName != nullptr) {
                out.name = info->displayName;
            }
            out.rumble = (info->supportedRumbleMotors & (GI::GameInputRumbleLowFrequency | GI::GameInputRumbleHighFrequency)) != 0;
            out.trigger_rumble = (info->supportedRumbleMotors & (GI::GameInputRumbleLeftTrigger | GI::GameInputRumbleRightTrigger)) != 0;
            out.guide_button = (info->supportedSystemButtons & GI::GameInputSystemButtonGuide) != 0;
            out.share_button = (info->supportedSystemButtons & GI::GameInputSystemButtonShare) != 0;
#if GAMEINPUT_API_VERSION >= 3
            if (info->sensorsInfo != nullptr) {
                out.accelerometer = (info->sensorsInfo->supportedSensors & GI::GameInputSensorsAccelerometer) != 0;
                out.gyroscope = (info->sensorsInfo->supportedSensors & GI::GameInputSensorsGyrometer) != 0;
            }
#endif
            keyboard_info = info->keyboardInfo;
            mouse_info = info->mouseInfo;
            out.input_kind = supported;
            if (keyboard_info != nullptr) {
                out.keyboard.key_count = keyboard_info->keyCount;
                out.keyboard.function_key_count = keyboard_info->functionKeyCount;
                out.keyboard.max_simultaneous_keys = keyboard_info->maxSimultaneousKeys;
                out.keyboard.layout_kind = static_cast<i32>(keyboard_info->kind);
            }
            if (mouse_info != nullptr) {
                out.mouse.button_count = static_cast<u32>(std::popcount(static_cast<u32>(mouse_info->supportedButtons) & 0x1Fu));
                out.mouse.sample_rate_hz = mouse_info->sampleRate;
                out.mouse.has_wheel_x = mouse_info->hasWheelX;
                out.mouse.has_wheel_y = mouse_info->hasWheelY;
            }
#endif
            out.roles = roles_of(supported);
            if (out.roles == 0) {
                return false;
            }
            if ((out.roles & kRoleController) != 0) {
                out.controller_class = (supported & GI::GameInputKindRacingWheel) != 0    ? ControllerClass::Wheel
                                       : (supported & GI::GameInputKindFlightStick) != 0 ? ControllerClass::FlightStick
                                       : (supported & GI::GameInputKindArcadeStick) != 0 ? ControllerClass::ArcadeStick
                                                                                           : ControllerClass::Other;
            }
            out.keyboard.name = out.name;
            out.keyboard.vendor = out.vendor;
            out.keyboard.product = out.product;
            out.mouse.name = out.name;
            out.mouse.vendor = out.vendor;
            out.mouse.product = out.product;
            // The family of the pad from its ids and name: the same answer the glyphs use.
            const Identity who = identify(out.vendor, out.product, out.name, DeviceKind::Unknown);
            out.kind = glyph_set_kind(who.glyphs);
            if (out.kind == DeviceKind::Unknown) {
                out.kind = DeviceKind::Standard;
            }
            return true;
        }

#if GAMEINPUT_API_VERSION < 4
        void CALLBACK on_system_button(GI::GameInputCallbackToken, void *context, GI::IGameInputDevice *, uint64_t, GI::GameInputSystemButtons current,
                                       GI::GameInputSystemButtons) {
            auto svc = service().lock();
            const auto found = svc->records.find(static_cast<u32>(reinterpret_cast<uintptr_t>(context)));
            if (found != svc->records.end()) {
                found->second.system_buttons = ((current & GI::GameInputSystemButtonGuide) != 0 ? 1u : 0u) | ((current & GI::GameInputSystemButtonShare) != 0 ? 2u : 0u);
            }
        }
#endif

        void add_device(GI::IGameInputDevice *device) {
            Record record;
            if (device == nullptr || !describe(device, record)) {
                return;
            }
            u32 id = 0;
            bool wants_system_buttons = false;
            GI::IGameInput *input = nullptr;
            {
                auto svc = service().lock();
                for (auto &[existing_id, existing] : svc->records) {
                    if (existing.device == device) {
                        // Seen before (a reconnect, or a second callback): it is back.
                        if (!existing.connected) {
                            existing.connected = true;
                            svc->changes.push_back(Change{existing_id, true, (existing.roles & (kRoleGamepad | kRoleController)) != 0});
                        }
                        return;
                    }
                }
                id = kIdBase + svc->next_index++;
                record.id = id;
                device->AddRef();
                record.device = device;
                input = svc->input;
                wants_system_buttons = (record.roles & kRoleGamepad) != 0 && (record.guide_button || record.share_button);
                const bool pad = (record.roles & (kRoleGamepad | kRoleController)) != 0;
                svc->records.emplace(id, std::move(record));
                svc->changes.push_back(Change{id, true, pad});
            }
#if GAMEINPUT_API_VERSION < 4
            // Guide and Share are reported through their own callback on APIs 1 to 3.
            if (input != nullptr && wants_system_buttons) {
                GI::GameInputCallbackToken token = 0;
                if (SUCCEEDED(input->RegisterSystemButtonCallback(device, GI::GameInputSystemButtonGuide | GI::GameInputSystemButtonShare,
                                                                  reinterpret_cast<void *>(static_cast<uintptr_t>(id)), on_system_button, &token))) {
                    auto svc = service().lock();
                    if (const auto found = svc->records.find(id); found != svc->records.end()) {
                        found->second.system_token = token;
                    }
                }
            }
#else
            (void)input;
            (void)wants_system_buttons;
#endif
        }

        void remove_device(GI::IGameInputDevice *device) {
            auto svc = service().lock();
            for (auto &[id, record] : svc->records) {
                if (record.device == device && record.connected) {
                    // Kept (and released) once the id is no longer asked about; a pad that comes back is the same record.
                    record.connected = false;
                    record.system_buttons = 0;
                    record.rumbling = false;
#if defined(STURDY_GAMEINPUT_HAPTICS)
                    if (record.haptic_player) {
                        record.haptic_player->stop();
                    }
#endif
                    svc->changes.push_back(Change{id, false, (record.roles & (kRoleGamepad | kRoleController)) != 0});
                    return;
                }
            }
        }

#if GAMEINPUT_API_VERSION >= 4
        void CALLBACK on_device(GI::GameInputCallbackToken, void *, GI::GameInputDeviceEvent event, GI::IGameInputDevice *device) {
            if (event == GI::GameInputDeviceEventConnected) {
                add_device(device);
            } else if (event == GI::GameInputDeviceEventDisconnected) {
                remove_device(device);
            }
        }
#else
        void CALLBACK on_device(GI::GameInputCallbackToken, void *, GI::IGameInputDevice *device, uint64_t, GI::GameInputDeviceStatus current,
                                GI::GameInputDeviceStatus) {
            if ((current & GI::GameInputDeviceConnected) != 0) {
                add_device(device);
            } else {
                remove_device(device);
            }
        }
#endif

        /// GameInput's service object from `gameinput.dll`, looked up by name so a machine without it just has no GameInput.
        [[nodiscard]] GI::IGameInput *create(HMODULE &library) noexcept {
            library = LoadLibraryW(L"gameinput.dll");
            if (library == nullptr) {
                return nullptr;
            }
            GI::IGameInput *input = nullptr;
            // The newer export asks for the interface by id.
            using InitializeFn = HRESULT(WINAPI *)(REFIID, LPVOID *);
            if (const auto initialize = reinterpret_cast<InitializeFn>(reinterpret_cast<void *>(GetProcAddress(library, "GameInputInitialize")))) {
                void *raw = nullptr;
                if (SUCCEEDED(initialize(GI::IID_IGameInput, &raw)) && raw != nullptr) {
                    return static_cast<GI::IGameInput *>(raw);
                }
            }
            // The original export hands back an object to ask for the interface.
            using CreateFn = HRESULT(WINAPI *)(IUnknown **);
            if (const auto create_legacy = reinterpret_cast<CreateFn>(reinterpret_cast<void *>(GetProcAddress(library, "GameInputCreate")))) {
                IUnknown *unknown = nullptr;
                if (SUCCEEDED(create_legacy(&unknown)) && unknown != nullptr) {
                    const HRESULT hr = unknown->QueryInterface(GI::IID_IGameInput, reinterpret_cast<void **>(&input));
                    unknown->Release();
                    if (SUCCEEDED(hr)) {
                        return input;
                    }
                }
            }
            FreeLibrary(library);
            library = nullptr;
            return nullptr;
        }

        [[nodiscard]] Record *find(Service &svc, u32 id, u32 role) {
            const auto found = svc.records.find(id);
            if (found == svc.records.end() || !found->second.connected || (found->second.roles & role) == 0) {
                return nullptr;
            }
            return &found->second;
        }

    } // namespace

    bool start() noexcept {
        try {
            GI::IGameInput *input = nullptr;
            {
                auto svc = service().lock();
                if (svc->started) {
                    return svc->input != nullptr;
                }
                svc->started = true;
                input = create(svc->library);
                svc->input = input;
            }
            if (input == nullptr) {
                return false;
            }
#if GAMEINPUT_API_VERSION >= 4
            input->EnableBackgroundInput(true);
#elif GAMEINPUT_API_VERSION >= 2
            // A game keeps reading its pads (and the Guide and Share buttons) while another window has focus.
            input->SetFocusPolicy(GI::GameInputEnableBackgroundInput | GI::GameInputEnableBackgroundGuideButton | GI::GameInputEnableBackgroundShareButton);
#endif
            // Registered without the lock held: the blocking enumeration (APIs 1 to 3) calls back on this thread for every device already connected.
            GI::GameInputCallbackToken token = 0;
#if GAMEINPUT_API_VERSION >= 4
            const HRESULT hr = input->RegisterDeviceCallback(nullptr, wanted_kinds(), nullptr, on_device, &token);
#else
            const HRESULT hr = input->RegisterDeviceCallback(nullptr, wanted_kinds(), GI::GameInputDeviceConnected, GI::GameInputBlockingEnumeration, nullptr,
                                                             on_device, &token);
#endif
            if (FAILED(hr)) {
                stop();
                return false;
            }
            {
                auto svc = service().lock();
                svc->device_token = token;
            }
            static const bool registered = [] {
                std::atexit([] { stop(); });
                return true;
            }();
            (void)registered;
            return true;
        } catch (...) {
            return false;
        }
    }

    bool available() noexcept {
        auto svc = service().lock();
        return svc->input != nullptr;
    }

    u32 api_version() noexcept {
        return static_cast<u32>(GAMEINPUT_API_VERSION);
    }

    void stop() noexcept {
        GI::IGameInput *input = nullptr;
        HMODULE library = nullptr;
        GI::GameInputCallbackToken device_token = 0;
        std::vector<std::pair<GI::IGameInputDevice *, GI::GameInputCallbackToken>> devices;
#if defined(STURDY_GAMEINPUT_HAPTICS)
        std::vector<std::shared_ptr<HapticPlayer>> players;
#endif
        try {
            auto svc = service().lock();
            input = svc->input;
            library = svc->library;
            device_token = svc->device_token;
            for (auto &[id, record] : svc->records) {
                devices.emplace_back(record.device, record.system_token);
#if defined(STURDY_GAMEINPUT_HAPTICS)
                players.push_back(std::move(record.haptic_player));
#endif
            }
            svc->input = nullptr;
            svc->library = nullptr;
            svc->device_token = 0;
            svc->records.clear();
            svc->changes.clear();
            svc->started = false;
        } catch (...) {
            return;
        }
#if defined(STURDY_GAMEINPUT_HAPTICS)
        players.clear(); // joins the haptic threads
#endif
        // Unregistering waits for callbacks in flight, which take the lock: so it is done with the lock released.
        if (input != nullptr) {
            if (device_token != 0) {
                (void)input->UnregisterCallback(device_token);
            }
            for (const auto &[device, token] : devices) {
                if (token != 0) {
                    (void)input->UnregisterCallback(token);
                }
                if (device != nullptr) {
                    device->Release();
                }
            }
            input->Release();
        }
        if (library != nullptr) {
            FreeLibrary(library);
        }
    }

    namespace {

        [[nodiscard]] Device to_device(const Record &record) {
            Device out;
            out.id = record.id;
            out.name = record.name;
            out.vendor = record.vendor;
            out.product = record.product;
            out.kind = record.kind;
            out.rumble = record.rumble;
            out.trigger_rumble = record.trigger_rumble;
            out.accelerometer = record.accelerometer;
            out.gyroscope = record.gyroscope;
            out.guide_button = record.guide_button;
            out.share_button = record.share_button;
            out.lighting_groups = record.lighting_groups;
            out.touch_surfaces = static_cast<u32>(record.surfaces.size());
            out.haptic_motors = static_cast<u32>(record.haptic_locations.size());
            out.api_version = static_cast<u32>(GAMEINPUT_API_VERSION);
            return out;
        }

        [[nodiscard]] f32 stick(f32 value) noexcept {
            return std::clamp(value, -1.0f, 1.0f);
        }

        /// A pad's haptic motors, read from the service the first time they are asked about.
        void probe_haptics(Record &record) {
            if (record.haptics_probed) {
                return;
            }
            record.haptics_probed = true;
#if defined(STURDY_GAMEINPUT_HAPTICS)
            GI::GameInputHapticInfo info{};
            if (FAILED(record.device->GetHapticInfo(&info)) || info.locationCount == 0 || info.audioEndpointId[0] == L'\0') {
                return;
            }
            record.haptic_endpoint = info.audioEndpointId;
            const struct {
                const GUID &guid;
                HapticLocation location;
            } known[] = {{GI::GAMEINPUT_HAPTIC_LOCATION_GRIP_LEFT, HapticLocation::LeftGrip},
                         {GI::GAMEINPUT_HAPTIC_LOCATION_GRIP_RIGHT, HapticLocation::RightGrip},
                         {GI::GAMEINPUT_HAPTIC_LOCATION_TRIGGER_LEFT, HapticLocation::LeftTrigger},
                         {GI::GAMEINPUT_HAPTIC_LOCATION_TRIGGER_RIGHT, HapticLocation::RightTrigger}};
            for (uint32_t i = 0; i < info.locationCount; ++i) {
                HapticLocation location = HapticLocation::Unknown;
                for (const auto &entry : known) {
                    if (IsEqualGUID(info.locations[i], entry.guid) != 0) {
                        location = entry.location;
                    }
                }
                record.haptic_locations.push_back(location);
            }
#endif
        }

    } // namespace

    std::vector<Device> devices() noexcept {
        std::vector<Device> out;
        try {
            auto svc = service().lock();
            for (auto &[id, record] : svc->records) {
                if (record.connected && (record.roles & kRoleGamepad) != 0) {
                    probe_haptics(record);
                    out.push_back(to_device(record));
                }
            }
        } catch (...) {
            out.clear();
        }
        return out;
    }

    std::optional<Device> device(u32 id) noexcept {
        try {
            auto svc = service().lock();
            if (Record *record = find(*svc, id, kRoleGamepad)) {
                probe_haptics(*record);
                return to_device(*record);
            }
        } catch (...) {
        }
        return std::nullopt;
    }

    std::optional<State> state(u32 id) noexcept {
        try {
            auto svc = service().lock();
            Record *found = find(*svc, id, kRoleGamepad);
            if (found == nullptr || svc->input == nullptr) {
                return std::nullopt;
            }
            Record &record = *found;
            State out;
            GI::IGameInputReading *reading = nullptr;
            // No reading yet (a pad that has not sent anything) is a pad at rest, not a missing pad.
            if (SUCCEEDED(svc->input->GetCurrentReading(GI::GameInputKindGamepad, record.device, &reading)) && reading != nullptr) {
                GI::GameInputGamepadState pad{};
                if (reading->GetGamepadState(&pad)) {
                    const auto set = [&](Button button, bool down) {
                        if (down) {
                            out.buttons |= 1u << static_cast<u32>(button);
                        }
                    };
                    const auto held = [&](GI::GameInputGamepadButtons mask) { return (pad.buttons & mask) != 0; };
                    set(Button::South, held(GI::GameInputGamepadA));
                    set(Button::East, held(GI::GameInputGamepadB));
                    set(Button::West, held(GI::GameInputGamepadX));
                    set(Button::North, held(GI::GameInputGamepadY));
                    set(Button::Back, held(GI::GameInputGamepadView));
                    set(Button::Start, held(GI::GameInputGamepadMenu));
                    set(Button::LeftStick, held(GI::GameInputGamepadLeftThumbstick));
                    set(Button::RightStick, held(GI::GameInputGamepadRightThumbstick));
                    set(Button::LeftShoulder, held(GI::GameInputGamepadLeftShoulder));
                    set(Button::RightShoulder, held(GI::GameInputGamepadRightShoulder));
                    set(Button::DpadUp, held(GI::GameInputGamepadDPadUp));
                    set(Button::DpadDown, held(GI::GameInputGamepadDPadDown));
                    set(Button::DpadLeft, held(GI::GameInputGamepadDPadLeft));
                    set(Button::DpadRight, held(GI::GameInputGamepadDPadRight));
                    // The engine's sticks run y-down, like SDL's.
                    out.axes[static_cast<usize>(Axis::LeftX)] = stick(pad.leftThumbstickX);
                    out.axes[static_cast<usize>(Axis::LeftY)] = stick(-pad.leftThumbstickY);
                    out.axes[static_cast<usize>(Axis::RightX)] = stick(pad.rightThumbstickX);
                    out.axes[static_cast<usize>(Axis::RightY)] = stick(-pad.rightThumbstickY);
                    out.axes[static_cast<usize>(Axis::LeftTrigger)] = std::clamp(pad.leftTrigger, 0.0f, 1.0f);
                    out.axes[static_cast<usize>(Axis::RightTrigger)] = std::clamp(pad.rightTrigger, 0.0f, 1.0f);
                }
                reading->Release();
            }
#if GAMEINPUT_API_VERSION >= 4
            if (record.guide_button || record.share_button) {
                GI::IGameInputReading *system = nullptr;
                if (SUCCEEDED(svc->input->GetCurrentReading(GI::GameInputKindSystemButton, record.device, &system)) && system != nullptr) {
                    GI::GameInputSystemButtons buttons = GI::GameInputSystemButtonNone;
                    if (system->GetSystemButtonState(&buttons)) {
                        record.system_buttons = ((buttons & GI::GameInputSystemButtonGuide) != 0 ? 1u : 0u) | ((buttons & GI::GameInputSystemButtonShare) != 0 ? 2u : 0u);
                    }
                    system->Release();
                }
            }
#endif
            if ((record.system_buttons & 1u) != 0) {
                out.buttons |= 1u << static_cast<u32>(Button::Guide);
            }
            if ((record.system_buttons & 2u) != 0) {
                out.buttons |= 1u << static_cast<u32>(Button::Misc1);
            }
            return out;
        } catch (...) {
            return std::nullopt;
        }
    }

    std::optional<std::array<f32, 3>> sensor(u32 id, SensorKind kind) noexcept {
#if GAMEINPUT_API_VERSION >= 3
        try {
            auto svc = service().lock();
            Record *found = find(*svc, id, kRoleGamepad);
            if (found == nullptr || svc->input == nullptr) {
                return std::nullopt;
            }
            const Record &record = *found;
            if (kind == SensorKind::Accelerometer ? !record.accelerometer : !record.gyroscope) {
                return std::nullopt;
            }
            GI::IGameInputReading *reading = nullptr;
            if (FAILED(svc->input->GetCurrentReading(GI::GameInputKindSensors, record.device, &reading)) || reading == nullptr) {
                return std::nullopt;
            }
            std::optional<std::array<f32, 3>> out;
            GI::GameInputSensorsState sensors{};
            if (reading->GetSensorsState(&sensors)) {
                if (kind == SensorKind::Accelerometer) {
                    out = std::array<f32, 3>{sensors.accelerationInGX * kStandardGravity, sensors.accelerationInGY * kStandardGravity,
                                             sensors.accelerationInGZ * kStandardGravity};
                } else {
                    out = std::array<f32, 3>{sensors.angularVelocityInRadPerSecX, sensors.angularVelocityInRadPerSecY, sensors.angularVelocityInRadPerSecZ};
                }
            }
            reading->Release();
            return out;
        } catch (...) {
            return std::nullopt;
        }
#else
        (void)id;
        (void)kind;
        return std::nullopt;
#endif
    }

    bool rumble(u32 id, f32 low_frequency, f32 high_frequency, f32 left_trigger, f32 right_trigger, u32 duration_ms) noexcept {
        try {
            auto svc = service().lock();
            Record *found = find(*svc, id, kRoleGamepad | kRoleController);
            if (found == nullptr) {
                return false;
            }
            Record &record = *found;
            if (!record.rumble && !record.trigger_rumble) {
                return false;
            }
            // A negative strength leaves that motor as it is, so the body and the triggers can be driven by separate calls.
            const auto apply = [](f32 value, float &motor) {
                if (value >= 0.0f) {
                    motor = std::clamp(value, 0.0f, 1.0f);
                }
            };
            apply(low_frequency, record.rumble_params.lowFrequency);
            apply(high_frequency, record.rumble_params.highFrequency);
            apply(left_trigger, record.rumble_params.leftTrigger);
            apply(right_trigger, record.rumble_params.rightTrigger);
            record.device->SetRumbleState(&record.rumble_params);
            const bool any = record.rumble_params.lowFrequency > 0.0f || record.rumble_params.highFrequency > 0.0f || record.rumble_params.leftTrigger > 0.0f ||
                             record.rumble_params.rightTrigger > 0.0f;
            record.rumbling = any;
            record.rumble_until = Clock::now() + std::chrono::milliseconds(duration_ms);
            return true;
        } catch (...) {
            return false;
        }
    }

    std::vector<Change> take_changes() noexcept {
        std::vector<Change> out;
        try {
            auto svc = service().lock();
            const auto now = Clock::now();
            for (auto &[id, record] : svc->records) {
                // A rumble with a duration ends by itself.
                if (record.rumbling && record.connected && now >= record.rumble_until) {
                    record.rumble_params = GI::GameInputRumbleParams{};
                    record.device->SetRumbleState(&record.rumble_params);
                    record.rumbling = false;
                }
            }
            out.swap(svc->changes);
        } catch (...) {
            out.clear();
        }
        return out;
    }

    // -- Battery --

    std::optional<Battery> battery(u32 id) noexcept {
        try {
            auto svc = service().lock();
            Record *found = find(*svc, id, kRoleGamepad);
            if (found == nullptr) {
                return std::nullopt;
            }
            Record &record = *found;
            const auto now = Clock::now();
            if (record.battery_checked != Clock::time_point{} && now - record.battery_checked < std::chrono::seconds(5)) {
                return record.battery_cache;
            }
            record.battery_checked = now;
            record.battery_cache.reset();
            std::optional<u32> slot;
#if GAMEINPUT_API_VERSION >= 4
            uint32_t index = 0;
            if (record.device->GetXInputDeviceIndex(&index)) {
                slot = index;
            }
#endif
            if (!slot) {
                // Without the service saying which slot, one pad and one slot can only be each other.
                u32 pads = 0;
                for (const auto &[other_id, other] : svc->records) {
                    pads += other.connected && (other.roles & kRoleGamepad) != 0 ? 1u : 0u;
                }
                const std::vector<u32> slots = connected_xinput_slots();
                if (pads == 1 && slots.size() == 1) {
                    slot = slots.front();
                }
            }
            if (slot) {
                record.battery_cache = read_battery(*slot);
            }
            return record.battery_cache;
        } catch (...) {
            return std::nullopt;
        }
    }

    // -- Lighting --

    bool set_lighting(u32 id, u32 groups, u8 red, u8 green, u8 blue) noexcept {
#if GAMEINPUT_API_VERSION >= 4
        try {
            auto svc = service().lock();
            Record *found = find(*svc, id, kRoleGamepad | kRoleKeyboard);
            if (found == nullptr || found->lighting_groups == 0) {
                return false;
            }
            const u32 usable = groups & found->lighting_groups;
            if (usable == 0) {
                return false;
            }
            const GI::GameInputColor color{red, green, blue};
            found->device->SetLightingColor(color, static_cast<GI::GameInputLightingGroups>(usable));
            found->device->ApplyLightingColors();
            return true;
        } catch (...) {
            return false;
        }
#else
        (void)id;
        (void)groups;
        (void)red;
        (void)green;
        (void)blue;
        return false;
#endif
    }

    bool reset_lighting(u32 id) noexcept {
#if GAMEINPUT_API_VERSION >= 4
        try {
            auto svc = service().lock();
            Record *found = find(*svc, id, kRoleGamepad | kRoleKeyboard);
            if (found == nullptr || found->lighting_groups == 0) {
                return false;
            }
            found->device->ApplyLightingSystemDefault();
            return true;
        } catch (...) {
            return false;
        }
#else
        (void)id;
        return false;
#endif
    }

    // -- Touch --

    std::vector<TouchDevice> touch_devices() noexcept {
        std::vector<TouchDevice> out;
        try {
            auto svc = service().lock();
            for (const auto &[id, record] : svc->records) {
                if (record.connected && (record.roles & kRoleTouch) != 0 && (record.roles & kRoleGamepad) == 0) {
                    out.push_back(TouchDevice{id, record.name, record.vendor, record.product, record.surfaces});
                }
            }
        } catch (...) {
            out.clear();
        }
        return out;
    }

    std::vector<TouchSurfaceInfo> touch_surfaces(u32 id) noexcept {
        try {
            auto svc = service().lock();
            if (const Record *record = find(*svc, id, kRoleGamepad | kRoleTouch | kRoleKeyboard | kRoleMouse | kRoleController)) {
                return record->surfaces;
            }
        } catch (...) {
        }
        return {};
    }

    std::vector<TouchContact> touch_contacts(u32 id, u32 surface) noexcept {
        std::vector<TouchContact> out;
#if GAMEINPUT_API_VERSION >= 4
        try {
            auto svc = service().lock();
            Record *record = find(*svc, id, kRoleGamepad | kRoleTouch | kRoleKeyboard | kRoleMouse | kRoleController);
            if (record == nullptr || svc->input == nullptr || surface >= record->surfaces.size()) {
                return out;
            }
            GI::IGameInputReading *reading = nullptr;
            if (FAILED(svc->input->GetCurrentReading(GI::GameInputKindTouch, record->device, &reading)) || reading == nullptr) {
                return out;
            }
            const TouchSurfaceInfo &info = record->surfaces[surface];
            const uint32_t count = reading->GetTouchContactCount(surface);
            std::vector<GI::GameInputTouchContact> contacts(count);
            if (count > 0) {
                contacts.resize(reading->GetTouchSurfaceState(surface, count, contacts.data()));
            }
            for (const GI::GameInputTouchContact &contact : contacts) {
                TouchContact value;
                value.id = contact.contactId;
                value.screen_x = contact.screenX;
                value.screen_y = contact.screenY;
                value.x = info.width > 0 ? static_cast<f32>(contact.padX) / static_cast<f32>(info.width) : 0.0f;
                value.y = info.height > 0 ? static_cast<f32>(contact.padY) / static_cast<f32>(info.height) : 0.0f;
                out.push_back(value);
            }
            reading->Release();
        } catch (...) {
            out.clear();
        }
#else
        (void)id;
        (void)surface;
#endif
        return out;
    }

    // -- Haptics --

    std::vector<HapticLocation> haptic_locations(u32 id) noexcept {
        try {
            auto svc = service().lock();
            if (Record *record = find(*svc, id, kRoleGamepad)) {
                probe_haptics(*record);
                return record->haptic_locations;
            }
        } catch (...) {
        }
        return {};
    }

    bool play_haptic(u32 id, HapticLocation location, f32 amplitude, f32 frequency_hz, u32 duration_ms) noexcept {
#if defined(STURDY_GAMEINPUT_HAPTICS)
        try {
            std::shared_ptr<HapticPlayer> player;
            u32 channel = 0;
            {
                auto svc = service().lock();
                Record *record = find(*svc, id, kRoleGamepad);
                if (record == nullptr) {
                    return false;
                }
                probe_haptics(*record);
                const auto at = std::find(record->haptic_locations.begin(), record->haptic_locations.end(), location);
                if (at == record->haptic_locations.end()) {
                    return false;
                }
                channel = static_cast<u32>(at - record->haptic_locations.begin());
                if (!record->haptic_player) {
                    record->haptic_player = std::make_shared<HapticPlayer>(record->haptic_endpoint, static_cast<u32>(record->haptic_locations.size()));
                }
                player = record->haptic_player;
            }
            // Played with the service lock released: the player has its own.
            return player->play(channel, amplitude, frequency_hz, duration_ms);
        } catch (...) {
            return false;
        }
#else
        (void)id;
        (void)location;
        (void)amplitude;
        (void)frequency_hz;
        (void)duration_ms;
        return false;
#endif
    }

    void stop_haptics(u32 id) noexcept {
#if defined(STURDY_GAMEINPUT_HAPTICS)
        try {
            std::shared_ptr<HapticPlayer> player;
            {
                auto svc = service().lock();
                if (Record *record = find(*svc, id, kRoleGamepad)) {
                    player = record->haptic_player;
                }
            }
            if (player) {
                player->stop();
            }
        } catch (...) {
        }
#else
        (void)id;
#endif
    }

    // -- Raw controllers --

    std::vector<Controller> controllers() noexcept {
        std::vector<Controller> out;
        try {
            auto svc = service().lock();
            for (auto &[id, record] : svc->records) {
                if (!record.connected || (record.roles & kRoleController) == 0) {
                    continue;
                }
                Controller controller;
                controller.id = id;
                controller.name = record.name;
                controller.vendor = record.vendor;
                controller.product = record.product;
                controller.controller_class = record.controller_class;
                controller.rumble = record.rumble || record.trigger_rumble;
                GI::IGameInputReading *reading = nullptr;
                if (svc->input != nullptr && SUCCEEDED(svc->input->GetCurrentReading(GI::GameInputKindController, record.device, &reading)) && reading != nullptr) {
                    controller.axes = reading->GetControllerAxisCount();
                    controller.buttons = reading->GetControllerButtonCount();
                    controller.hats = reading->GetControllerSwitchCount();
                    reading->Release();
                }
                out.push_back(std::move(controller));
            }
        } catch (...) {
            out.clear();
        }
        return out;
    }

    std::optional<RawState> controller_state(u32 id) noexcept {
        try {
            auto svc = service().lock();
            Record *record = find(*svc, id, kRoleController);
            if (record == nullptr || svc->input == nullptr) {
                return std::nullopt;
            }
            RawState out;
            GI::IGameInputReading *reading = nullptr;
            if (FAILED(svc->input->GetCurrentReading(GI::GameInputKindController, record->device, &reading)) || reading == nullptr) {
                return out; // a controller at rest
            }
            const uint32_t axes = reading->GetControllerAxisCount();
            std::vector<float> axis_values(axes);
            if (axes > 0) {
                axis_values.resize(reading->GetControllerAxisState(axes, axis_values.data()));
            }
            for (const float value : axis_values) {
                out.axes.push_back(std::clamp(value * 2.0f - 1.0f, -1.0f, 1.0f));
            }
            const uint32_t buttons = reading->GetControllerButtonCount();
            std::unique_ptr<bool[]> button_values(new bool[buttons > 0 ? buttons : 1]());
            const uint32_t button_count = buttons > 0 ? reading->GetControllerButtonState(buttons, button_values.get()) : 0;
            for (uint32_t i = 0; i < button_count; ++i) {
                out.buttons.push_back(button_values[i] ? 1 : 0);
            }
            const uint32_t switches = reading->GetControllerSwitchCount();
            std::vector<GI::GameInputSwitchPosition> switch_values(switches);
            if (switches > 0) {
                switch_values.resize(reading->GetControllerSwitchState(switches, switch_values.data()));
            }
            for (const GI::GameInputSwitchPosition position : switch_values) {
                u8 hat = 0;
                switch (position) {
                    case GI::GameInputSwitchUp: hat = 1; break;
                    case GI::GameInputSwitchUpRight: hat = 1 | 2; break;
                    case GI::GameInputSwitchRight: hat = 2; break;
                    case GI::GameInputSwitchDownRight: hat = 2 | 4; break;
                    case GI::GameInputSwitchDown: hat = 4; break;
                    case GI::GameInputSwitchDownLeft: hat = 4 | 8; break;
                    case GI::GameInputSwitchLeft: hat = 8; break;
                    case GI::GameInputSwitchUpLeft: hat = 8 | 1; break;
                    default: break;
                }
                out.hats.push_back(hat);
            }
            reading->Release();
            return out;
        } catch (...) {
            return std::nullopt;
        }
    }

    // -- Keyboards and mice --

    std::vector<KeyboardInfo> keyboards() noexcept {
        std::vector<KeyboardInfo> out;
        try {
            auto svc = service().lock();
            for (const auto &[id, record] : svc->records) {
                if (record.connected && (record.roles & kRoleKeyboard) != 0) {
                    KeyboardInfo info = record.keyboard;
                    info.id = id;
                    out.push_back(std::move(info));
                }
            }
        } catch (...) {
            out.clear();
        }
        return out;
    }

    std::vector<MouseInfo> mice() noexcept {
        std::vector<MouseInfo> out;
        try {
            auto svc = service().lock();
            for (const auto &[id, record] : svc->records) {
                if (record.connected && (record.roles & kRoleMouse) != 0) {
                    MouseInfo info = record.mouse;
                    info.id = id;
                    out.push_back(std::move(info));
                }
            }
        } catch (...) {
            out.clear();
        }
        return out;
    }

    std::vector<KeyDown> keyboard_keys(u32 id) noexcept {
        std::vector<KeyDown> out;
        try {
            auto svc = service().lock();
            Record *record = find(*svc, id, kRoleKeyboard);
            if (record == nullptr || svc->input == nullptr) {
                return out;
            }
            GI::IGameInputReading *reading = nullptr;
            if (FAILED(svc->input->GetCurrentReading(GI::GameInputKindKeyboard, record->device, &reading)) || reading == nullptr) {
                return out;
            }
            const uint32_t count = reading->GetKeyCount();
            std::vector<GI::GameInputKeyState> keys(count);
            if (count > 0) {
                keys.resize(reading->GetKeyState(count, keys.data()));
            }
            for (const GI::GameInputKeyState &key : keys) {
                out.push_back(KeyDown{key.scanCode, key.codePoint, key.virtualKey, key.isDeadKey});
            }
            reading->Release();
        } catch (...) {
            out.clear();
        }
        return out;
    }

    std::optional<MouseSample> mouse_sample(u32 id) noexcept {
        try {
            auto svc = service().lock();
            Record *record = find(*svc, id, kRoleMouse);
            if (record == nullptr || svc->input == nullptr) {
                return std::nullopt;
            }
            GI::IGameInputReading *reading = nullptr;
            if (FAILED(svc->input->GetCurrentReading(GI::GameInputKindMouse, record->device, &reading)) || reading == nullptr) {
                return MouseSample{};
            }
            MouseSample out;
            GI::GameInputMouseState mouse{};
            if (reading->GetMouseState(&mouse)) {
                out.buttons = static_cast<u32>(mouse.buttons);
                // The positions and wheel counts only ever grow; what the mouse did is the change since the last look.
                if (record->mouse_baseline) {
                    out.delta_x = static_cast<i64>(mouse.positionX) - record->mouse_last_x;
                    out.delta_y = static_cast<i64>(mouse.positionY) - record->mouse_last_y;
                    out.wheel_x = static_cast<i64>(mouse.wheelX) - record->mouse_last_wheel_x;
                    out.wheel_y = static_cast<i64>(mouse.wheelY) - record->mouse_last_wheel_y;
                }
                record->mouse_baseline = true;
                record->mouse_last_x = static_cast<i64>(mouse.positionX);
                record->mouse_last_y = static_cast<i64>(mouse.positionY);
                record->mouse_last_wheel_x = static_cast<i64>(mouse.wheelX);
                record->mouse_last_wheel_y = static_cast<i64>(mouse.wheelY);
            }
            reading->Release();
            return out;
        } catch (...) {
            return std::nullopt;
        }
    }

} // namespace SFT::WindowManager::Gamepads::GameInputBackend

#else // no GameInput in this build

namespace SFT::WindowManager::Gamepads::GameInputBackend {

    bool start() noexcept {
        return false;
    }
    bool available() noexcept {
        return false;
    }
    u32 api_version() noexcept {
        return 0;
    }
    void stop() noexcept {}
    std::vector<Device> devices() noexcept {
        return {};
    }
    std::optional<Device> device(u32) noexcept {
        return std::nullopt;
    }
    std::optional<State> state(u32) noexcept {
        return std::nullopt;
    }
    std::optional<std::array<f32, 3>> sensor(u32, SensorKind) noexcept {
        return std::nullopt;
    }
    bool rumble(u32, f32, f32, f32, f32, u32) noexcept {
        return false;
    }
    std::vector<Change> take_changes() noexcept {
        return {};
    }
    std::optional<Battery> battery(u32) noexcept {
        return std::nullopt;
    }
    bool set_lighting(u32, u32, u8, u8, u8) noexcept {
        return false;
    }
    bool reset_lighting(u32) noexcept {
        return false;
    }
    std::vector<TouchDevice> touch_devices() noexcept {
        return {};
    }
    std::vector<TouchSurfaceInfo> touch_surfaces(u32) noexcept {
        return {};
    }
    std::vector<TouchContact> touch_contacts(u32, u32) noexcept {
        return {};
    }
    std::vector<HapticLocation> haptic_locations(u32) noexcept {
        return {};
    }
    bool play_haptic(u32, HapticLocation, f32, f32, u32) noexcept {
        return false;
    }
    void stop_haptics(u32) noexcept {}
    std::vector<Controller> controllers() noexcept {
        return {};
    }
    std::optional<RawState> controller_state(u32) noexcept {
        return std::nullopt;
    }
    std::vector<KeyboardInfo> keyboards() noexcept {
        return {};
    }
    std::vector<MouseInfo> mice() noexcept {
        return {};
    }
    std::vector<KeyDown> keyboard_keys(u32) noexcept {
        return {};
    }
    std::optional<MouseSample> mouse_sample(u32) noexcept {
        return std::nullopt;
    }

} // namespace SFT::WindowManager::Gamepads::GameInputBackend

#endif
