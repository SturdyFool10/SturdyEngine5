// The per-frame cost of the VR frame path, measured as heap allocations (the number that matters for frame-time spikes) and as time. A VR frame runs wait, begin,
// locate, acquire, release and end, plus input sync and action reads, 90 to 144 times a second per headset; after warm-up the library's own code should allocate
// (almost) nothing. The fake runtime allocates a little itself (it records calls), so the bound is on what the frame costs in total with the fake's recording cleared
// every frame, and the printed figure is the one to track.

#include "FakeOpenXr.hpp"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <new>

namespace {

    std::atomic<std::uint64_t> allocations{0};

} // namespace

void *operator new(std::size_t size) {
    allocations.fetch_add(1, std::memory_order_relaxed);
    if (void *p = std::malloc(size ? size : 1)) return p;
    throw std::bad_alloc();
}
void *operator new[](std::size_t size) { return ::operator new(size); }
void operator delete(void *p) noexcept { std::free(p); }
void operator delete[](void *p) noexcept { std::free(p); }
void operator delete(void *p, std::size_t) noexcept { std::free(p); }
void operator delete[](void *p, std::size_t) noexcept { std::free(p); }

namespace {

    int failures = 0;

    void check(bool ok, const char *what) {
        if (!ok) {
            std::fprintf(stderr, "FAILED: %s\n", what);
            ++failures;
        }
    }

    class FakeHost final : public VrGraphicsHost {
      public:
        [[nodiscard]] std::string_view extension_name() const override { return "XR_FAKE_graphics"; }
        [[nodiscard]] const GraphicsBackend &images() const override { return backend_; }
        [[nodiscard]] std::span<const i64> preferred_color_formats() const override { return colors_; }
        [[nodiscard]] std::span<const i64> preferred_depth_formats() const override { return depths_; }
        [[nodiscard]] Expected<void> attach(const Instance &, const SystemInfo &) override { return {}; }
        [[nodiscard]] const void *session_binding() const override { return &binding_; }
        void detach() override {}
        [[nodiscard]] u64 device_generation() const override { return 1; }
        FakeBackend backend_;
        std::vector<i64> colors_{50};
        std::vector<i64> depths_{37};
        int binding_ = 0;
    };

    /// Runs `f` `frames` times after warming up and returns the allocations and microseconds per call. `between` runs outside the measurement each time.
    template <class F, class Between>
    std::pair<double, double> measure(int frames, F &&f, Between &&between) {
        for (int i = 0; i < 20; ++i) {
            f();
            between();
        }
        std::uint64_t counted = 0;
        double elapsed = 0.0;
        for (int i = 0; i < frames; ++i) {
            const std::uint64_t before = allocations.load();
            const auto start = std::chrono::steady_clock::now();
            f();
            elapsed += std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - start).count();
            counted += allocations.load() - before;
            between();
        }
        return {static_cast<double>(counted) / frames, elapsed / frames};
    }

} // namespace

int main() {
    g.reset();
    g.offered_extensions = {"XR_FAKE_graphics"};
    for (const ExtensionInfo &info : known_extensions()) {
        if (info.category != ExtensionCategory::Graphics) g.offered_extensions.emplace_back(info.name);
    }
    FakeHost host;
    VrRuntimeDesc desc;
    desc.host = &host;
    desc.get_proc_addr = &f_GetInstanceProcAddr;
    desc.declare_actions = [](InputBuilder &builder) {
        const ActionSetId set = builder.add_action_set("game", "Game");
        ActionDesc fire;
        fire.name = "fire";
        fire.localized_name = "Fire";
        fire.type = ActionType::Float;
        fire.subaction_paths = {"/user/hand/left", "/user/hand/right"};
        (void)builder.add_action(set, fire);
    };
    auto created = VrRuntime::create(std::move(desc));
    auto &vr = **created;
    VrSettings settings;
    settings.enabled = true;
    (void)vr.set_settings(settings);
    i64 now = 10'000'000'000;
    for (int i = 0; i < 5 && vr.state() != VrState::Running; ++i) {
        now += 3'000'000'000;
        g.push_state(XR_SESSION_STATE_IDLE);
        g.push_state(XR_SESSION_STATE_READY);
        (void)vr.update(now);
    }
    check(vr.state() == VrState::Running, "VR is running");
    const auto clear_fake = [] { g.calls.clear(); g.x.layers.clear(); g.last_view_swapchains.clear(); g.last_view_array_index.clear(); };

    // A whole frame, the way a render loop does it.
    const auto frame = measure(
        500,
        [&] {
            auto begun = vr.begin_frame();
            if (begun && *begun) (void)vr.end_frame();
        },
        clear_fake);
    std::printf("frame (update + begin + end): %.1f allocations, %.1f us\n", frame.first, frame.second);

    // The upkeep call.
    const auto upkeep = measure(1000, [&] { (void)vr.update(now += 8'000'000); }, clear_fake);
    std::printf("update(): %.1f allocations, %.1f us\n", upkeep.first, upkeep.second);

    // Reading an action: what a game does for every button, every frame.
    Input *input = vr.input();
    check(input != nullptr, "input is attached");
    const ActionId fire{1};
    const auto reads = measure(2000, [&] { (void)input->get_float(fire, "/user/hand/right"); }, clear_fake);
    std::printf("input get_float: %.1f allocations, %.2f us\n", reads.first, reads.second);
    const auto sync = measure(2000, [&] { (void)input->sync(); }, clear_fake);
    std::printf("input sync: %.1f allocations, %.2f us\n", sync.first, sync.second);

    // A swapchain of the application's own, as a game would make for UI panels.
    Swapchain color;
    {
        SwapchainDesc d;
        d.format = 50;
        d.width = 64;
        d.height = 64;
        d.array_size = 2;
        auto s = vr.session()->create_swapchain(d);
        check(s.has_value(), "a swapchain");
        if (s) color = std::move(*s);
    }
    (void)color;

    // Bounds: generous, but they catch a return to per-call string building or per-frame vector churn.
    check(frame.first < 10.0, "a frame allocates fewer than 10 times in total, fake runtime included (it was 17 before submission storage was reused)");
    check(reads.first < 3.0, "reading an action allocates (almost) nothing once the path is known");
    check(sync.first < 3.0, "syncing actions allocates (almost) nothing");
    if (failures != 0) return 1;
    std::printf("XRPerfTest: ok\n");
    return 0;
}
