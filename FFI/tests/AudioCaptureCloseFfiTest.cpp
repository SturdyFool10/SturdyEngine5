/// Closing a microphone through the C ABI must return promptly from whichever thread calls `sturdy_audio_capture_stop`, whichever thread
/// opened it. Opens the default capture device on a short-lived thread, reads on a second, stops on a third, then repeats open/stop many
/// times. A machine with no microphone passes without testing; a stop that does not return in time fails.

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <future>
#include <memory>
#include <thread>
#include <vector>

#include <FFI/AbiSupport.hpp>

namespace {

    using Clock = std::chrono::steady_clock;

    /// Stops `capture` on a fresh thread; a stop that never returns cannot be joined, so the process exits instead.
    double stop_on_new_thread(SturdyAudioCapture capture) {
        auto done = std::make_shared<std::promise<double>>();
        auto result = done->get_future();
        std::thread closer([done, capture] {
            const auto begin = Clock::now();
            const SturdyResult stopped = sturdy_audio_capture_stop(capture);
            if (stopped != STURDY_OK) {
                (void)std::fprintf(stderr, "AudioCaptureCloseFfiTest: stop failed: %s\n", sturdy_last_error_message());
            }
            done->set_value(std::chrono::duration<double, std::milli>(Clock::now() - begin).count());
        });
        if (result.wait_for(std::chrono::seconds(10)) != std::future_status::ready) {
            (void)std::fprintf(stderr, "AudioCaptureCloseFfiTest: sturdy_audio_capture_stop did not return within 10 s\n");
            std::_Exit(1);
        }
        closer.join();
        return result.get();
    }

} // namespace

int main() {
    SturdyAudioCapture capture{};
    SturdyResult started = STURDY_OK;
    std::thread opener([&] { started = sturdy_audio_capture_start(nullptr, 48000, 2, &capture); });
    opener.join();
    if (started != STURDY_OK) {
        (void)std::fprintf(stderr, "skipped: no capture device (%s)\n", sturdy_last_error_message());
        return 0;
    }

    unsigned long frames_read = 0;
    std::thread reader([&] {
        std::vector<float> samples(480 * 2);
        const auto end = Clock::now() + std::chrono::seconds(3);
        while (Clock::now() < end) {
            uint32_t got = 0;
            if (sturdy_audio_capture_read(capture, samples.data(), 480, &got) == STURDY_OK) {
                frames_read += got;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
    });
    reader.join();
    const double ms = stop_on_new_thread(capture);
    (void)std::fprintf(stderr, "AudioCaptureCloseFfiTest: stopped after start/read/stop on three threads in %.1f ms (%lu frames read)\n", ms, frames_read);
    if (ms > 2000.0) {
        return 1;
    }

    for (int i = 0; i < 20; ++i) {
        SturdyAudioCapture again{};
        if (sturdy_audio_capture_start(nullptr, 48000, 2, &again) != STURDY_OK) {
            (void)std::fprintf(stderr, "AudioCaptureCloseFfiTest: capture opened once but not on cycle %d\n", i);
            return 1;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(i % 4 * 50));
        const double cycle = i % 2 == 0 ? [&] {
            const auto begin = Clock::now();
            (void)sturdy_audio_capture_stop(again);
            return std::chrono::duration<double, std::milli>(Clock::now() - begin).count();
        }() : stop_on_new_thread(again);
        if (cycle > 2000.0) {
            (void)std::fprintf(stderr, "AudioCaptureCloseFfiTest: cycle %d took %.1f ms to stop\n", i, cycle);
            return 1;
        }
    }
    (void)std::fprintf(stderr, "AudioCaptureCloseFfiTest: 20 start/stop cycles ok\n");
    return 0;
}
