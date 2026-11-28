// Watchdog: a loop that keeps beating is never reported; one that goes quiet is reported once, with its last stage, and again as
// recovered when it beats again; a suspended one is never reported.

#include <Foundation/Watchdog.hpp>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <thread>

#undef assert
#define assert(condition)               \
    ((condition) ? static_cast<void>(0) \
                 : (std::fprintf(stderr, "check failed at %s:%d: %s\n", __FILE__, __LINE__, #condition), std::abort()))

int main() {
    using namespace SFT;
    using namespace std::chrono_literals;
    std::atomic<int> stall_calls{0};
    std::atomic<int> recover_calls{0};
    std::atomic<const char *> stage_seen{nullptr};
    std::atomic<u64> count_seen{0};
    std::atomic<bool> long_enough{false};

    Foundation::Watchdog::Config config;
    config.stall_seconds = 0.2;
    config.poll_seconds = 0.02;
    config.log = false;
    config.on_stall = [&](const Foundation::StallReport &report) {
        stage_seen.store(report.stage);
        count_seen.store(report.count);
        long_enough.store(report.seconds >= 0.2);
        ++stall_calls;
    };
    config.on_recover = [&](f64 seconds) {
        assert(seconds >= 0.2);
        ++recover_calls;
    };
    Foundation::Watchdog watchdog(config);

    // Beating: no stall, however long it goes on.
    for (int i = 0; i < 20; ++i) {
        watchdog.beat("update");
        std::this_thread::sleep_for(25ms);
    }
    assert(stall_calls == 0 && !watchdog.stalled());

    // Quiet for well over the limit: reported once (not once per poll), with the last stage.
    watchdog.beat("present");
    std::this_thread::sleep_for(600ms);
    assert(stall_calls == 1);
    assert(watchdog.stalled() && watchdog.stalls() == 1);
    assert(stage_seen.load() != nullptr && std::string{stage_seen.load()} == "present");
    assert(count_seen == 1 && long_enough);
    assert(recover_calls == 0);

    // It beats again: recovery is reported, and a later stall is a new one.
    watchdog.beat("update");
    std::this_thread::sleep_for(100ms);
    assert(recover_calls == 1 && !watchdog.stalled());
    std::this_thread::sleep_for(500ms);
    assert(stall_calls == 2 && watchdog.stalls() == 2 && count_seen == 2);
    watchdog.beat("update");
    std::this_thread::sleep_for(100ms);
    assert(recover_calls == 2);

    // A deliberate long wait, suspended: never a stall; resuming counts as a beat.
    watchdog.suspend(true);
    std::this_thread::sleep_for(500ms);
    assert(stall_calls == 2 && !watchdog.stalled());
    watchdog.suspend(false);
    std::this_thread::sleep_for(100ms);
    assert(stall_calls == 2 && !watchdog.stalled());

    std::puts("WatchdogTest passed");
    return 0;
}
