#include <Gaze/Provider.hpp>

namespace SFT::Gaze {

    namespace {
        constexpr usize max_queued_samples = 256;
    }

    PushProvider::PushProvider(std::string name, SourceKind kind, Capabilities capabilities)
        : name_(std::move(name)), kind_(kind), capabilities_(capabilities) {}

    ProviderStatus PushProvider::status() const { return state_.lock()->status; }

    void PushProvider::start() {
        auto state = state_.lock();
        state->status = ProviderStatus::Running;
    }

    void PushProvider::stop() {
        auto state = state_.lock();
        state->status = ProviderStatus::Stopped;
        state->queue.clear();
    }

    void PushProvider::submit(GazeSample sample) {
        sample.source = kind_;
        auto state = state_.lock();
        if (state->status != ProviderStatus::Running) {
            return;
        }
        if (state->queue.size() >= max_queued_samples) {
            state->queue.pop_front();
        }
        state->queue.push_back(sample);
    }

    void PushProvider::poll(i64, std::vector<GazeSample> &out) {
        auto state = state_.lock();
        for (GazeSample &sample : state->queue) {
            out.push_back(sample);
        }
        state->queue.clear();
    }

    SimulatedProvider::SimulatedProvider(Script script, Capabilities capabilities) : script_(std::move(script)), capabilities_(capabilities) {}

    void SimulatedProvider::poll(i64 now_ns, std::vector<GazeSample> &out) {
        if (!running_ || !script_) {
            return;
        }
        GazeSample sample = script_(now_ns);
        sample.source = SourceKind::Simulated;
        if (sample.timestamp_ns == 0) {
            sample.timestamp_ns = now_ns;
        }
        out.push_back(sample);
    }

} // namespace SFT::Gaze
