// Closing a microphone must return promptly from whichever thread drops it, whichever thread opened it. Opens the default capture device on
// a short-lived thread, reads from it on a second, drops it on a third, and also opens and closes many times in a row. A machine with no
// microphone (CI containers) is not a failure: the test passes without testing. A close that does not return in time fails with exit 1.
#include <Audio/DeviceSink.hpp>
#include <Audio/Source.hpp>
#include <Foundation/Log.hpp>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <future>
#include <memory>
#include <thread>
#include <vector>

namespace {
    using Clock = std::chrono::steady_clock;
    using Capture = std::unique_ptr<SFT::Audio::CaptureDevice>;

    constexpr auto close_limit = std::chrono::seconds(10);

    Capture open_capture(bool &no_device) {
        auto started = SFT::Audio::CaptureDevice::start(UString{}, 48000, 1.0f);
        if (!started) {
            SFT::Foundation::log_warn("capture close test: no capture device: {}", started.error().c_str());
            no_device = true;
            return nullptr;
        }
        return std::move(*started);
    }

    // Drops `capture` on a fresh thread and reports how long it took; exits the process if it does not return, since a hung close cannot be joined.
    double close_on_new_thread(Capture capture) {
        auto done = std::make_shared<std::promise<double>>();
        auto result = done->get_future();
        std::thread closer([done, capture = std::move(capture)]() mutable {
            const auto begin = Clock::now();
            capture.reset();
            done->set_value(std::chrono::duration<double, std::milli>(Clock::now() - begin).count());
        });
        if (result.wait_for(close_limit) != std::future_status::ready) {
            std::fprintf(stderr, "FAIL: closing the capture device did not return within %lld s\n", static_cast<long long>(close_limit.count()));
            std::_Exit(1);
        }
        closer.join();
        return result.get();
    }
} // namespace

int main() {
    // The reported case: opened on a thread that then exits, read on another, closed on a third.
    {
        Capture capture;
        bool no_device = false;
        std::thread opener([&] { capture = open_capture(no_device); });
        opener.join();
        if (no_device || !capture) {
            std::fprintf(stderr, "skipped: no capture device\n");
            return 0;
        }
        unsigned long frames_read = 0;
        std::thread reader([&] {
            SFT::Audio::AudioBuffer scratch;
            scratch.resize(capture->channels(), 480);
            const auto tap = capture->add_tap(1.0f);
            const auto end = Clock::now() + std::chrono::seconds(3);
            while (Clock::now() < end) {
                frames_read += tap->read(scratch, 480);
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
        });
        reader.join();
        const double ms = close_on_new_thread(std::move(capture));
        std::fprintf(stderr, "closed after open/read/close on three threads in %.1f ms (%lu frames read)\n", ms, frames_read);
        if (ms > 2000.0) {
            std::fprintf(stderr, "FAIL: close took %.1f ms\n", ms);
            return 1;
        }
    }

    // Many open/close cycles, alternating the closing thread.
    for (int i = 0; i < 20; ++i) {
        bool no_device = false;
        Capture capture = open_capture(no_device);
        if (!capture) {
            std::fprintf(stderr, "FAIL: capture opened once but not on cycle %d\n", i);
            return 1;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(i % 4 * 50));
        const auto begin = Clock::now();
        if (i % 2 == 0) {
            capture.reset();
        } else {
            close_on_new_thread(std::move(capture));
        }
        const double ms = std::chrono::duration<double, std::milli>(Clock::now() - begin).count();
        if (ms > 2000.0) {
            std::fprintf(stderr, "FAIL: cycle %d took %.1f ms to close\n", i, ms);
            return 1;
        }
    }
    std::fprintf(stderr, "20 open/close cycles ok\n");
    return 0;
}
