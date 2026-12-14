// Per-frame costs of the gaze and foveation code, measured and bounded. These run every frame (the rate map once per eye), so a regression here is a regression
// in every VR frame. The bounds are deliberately generous (an order of magnitude over what an ordinary machine needs) so a loaded CI machine does not make them
// flaky; the printed numbers are what to compare when tuning.

#include <Gaze/Gaze.hpp>

#include <chrono>
#include <cstdio>
#include <memory>

using namespace SFT::Gaze;
using Clock = std::chrono::steady_clock;

namespace {

    int failures = 0;

    void check(bool ok, const char *what) {
        if (!ok) {
            std::fprintf(stderr, "FAILED: %s\n", what);
            ++failures;
        }
    }

    template <class F>
    double microseconds_per_call(int calls, F &&f) {
        for (int i = 0; i < calls / 10 + 1; ++i) f(i); // warm up
        const auto start = Clock::now();
        for (int i = 0; i < calls; ++i) f(i);
        return std::chrono::duration<double, std::micro>(Clock::now() - start).count() / calls;
    }

} // namespace

int main() {
    // A rate map for one eye of a current headset (1832 x 1920, 16 px tiles = 13.8k tiles), built twice per frame.
    {
        const ViewOptics optics = optics_from_fov(-0.9f, 0.9f, 0.9f, -0.9f, 1832, 1920);
        const FoveationConfig config;
        FoveationInput input;
        input.gaze_valid = true;
        input.eye_state = EyeState::Fixation;
        volatile SFT::u8 sink = 0;
        RateMap reused;
        const double fresh = microseconds_per_call(300, [&](int i) {
            input.gaze_direction = glm::normalize(glm::vec3(0.1f + 0.0001f * static_cast<float>(i), 0.05f, -1.0f));
            sink = sink + build_rate_map(optics, 16, 16, input, config).texels[0];
        });
        const double into = microseconds_per_call(300, [&](int i) {
            input.gaze_direction = glm::normalize(glm::vec3(0.1f + 0.0001f * static_cast<float>(i), 0.05f, -1.0f));
            build_rate_map_into(reused, optics, 16, 16, input, config);
            sink = sink + reused.texels[0];
        });
        std::printf("rate map, 13.8k tiles: %.1f us fresh, %.1f us reusing the buffer\n", fresh, into);
        check(fresh < 3000.0, "a rate map for one eye builds in well under 3 ms (budget: a 90 Hz frame is 11 ms and there are two eyes)");
        check(into <= fresh * 1.5, "reusing the output buffer is not slower than allocating one");
    }

    // The gaze service's update, with a headset and a display tracker, every frame.
    {
        Service service;
        Capabilities caps;
        auto headset = std::make_shared<PushProvider>("Headset", SourceKind::HeadsetOpenXr, caps);
        auto display = std::make_shared<PushProvider>("Display", SourceKind::Display, caps);
        (void)service.add_provider(headset, 20);
        (void)service.add_provider(display, 10);
        SFT::i64 now = 1'000'000'000;
        const double update = microseconds_per_call(5000, [&](int) {
            GazeSample sample;
            sample.space = Space::Head;
            sample.valid = true;
            sample.timestamp_ns = now;
            sample.combined.valid = true;
            sample.combined.direction = glm::normalize(glm::vec3(0.01f, 0.0f, -1.0f));
            headset->submit(sample);
            service.update(now);
            (void)service.snapshot();
            now += 8'000'000;
        });
        std::printf("gaze service submit + update + snapshot: %.2f us\n", update);
        check(service.snapshot().available && service.snapshot().sequence >= 5000, "the samples in the timing loop were really processed (not an early-out)");
        check(update < 100.0, "a gaze update (one sample in, one snapshot out) costs far less than 100 us");
    }

    if (failures != 0) return 1;
    std::printf("GazePerfTest: ok\n");
    return 0;
}
