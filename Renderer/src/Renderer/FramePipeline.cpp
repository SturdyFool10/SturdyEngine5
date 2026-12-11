#include <Renderer/FramePipeline.hpp>
#include <Foundation/Trace.hpp>

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <format>
#include <map>

namespace SFT::Renderer {

    namespace {
        std::map<std::string, f64> &perf_feature_sums() {
            thread_local std::map<std::string, f64> sums;
            return sums;
        }
        [[nodiscard]] std::unexpected<FramePipelineError> fail(FramePipelineErrorCode code, std::string message) {
            return std::unexpected(FramePipelineError{.code = code, .message = std::move(message)});
        }
    } // namespace

    FramePipeline::Entry *FramePipeline::find(std::string_view name) noexcept {
        const auto found = std::ranges::find(entries_, name, &Entry::name);
        return found == entries_.end() ? nullptr : &*found;
    }

    const FramePipeline::Entry *FramePipeline::find(std::string_view name) const noexcept {
        const auto found = std::ranges::find(entries_, name, &Entry::name);
        return found == entries_.end() ? nullptr : &*found;
    }

    FramePipelineExpected<void> FramePipeline::add(std::string name, FrameFeatureFn build, FrameStage stage) {
        if (name.empty()) {
            return fail(FramePipelineErrorCode::EmptyName, "a frame feature needs a name");
        }
        if (find(name) != nullptr) {
            return fail(FramePipelineErrorCode::DuplicateName, "a frame feature named '" + name + "' already exists");
        }
        entries_.push_back(Entry{std::move(name), std::move(build), true, stage});
        return {};
    }

    FramePipelineExpected<void> FramePipeline::insert_before(std::string_view anchor, std::string name, FrameFeatureFn build) {
        if (name.empty()) {
            return fail(FramePipelineErrorCode::EmptyName, "a frame feature needs a name");
        }
        if (find(name) != nullptr) {
            return fail(FramePipelineErrorCode::DuplicateName, "a frame feature named '" + name + "' already exists");
        }
        const auto position = std::ranges::find(entries_, anchor, &Entry::name);
        if (position == entries_.end()) {
            return fail(FramePipelineErrorCode::UnknownName, "no frame feature named '" + std::string{anchor} + "'");
        }
        entries_.insert(position, Entry{std::move(name), std::move(build), true, position->stage});
        return {};
    }

    FramePipelineExpected<void> FramePipeline::insert_after(std::string_view anchor, std::string name, FrameFeatureFn build) {
        if (name.empty()) {
            return fail(FramePipelineErrorCode::EmptyName, "a frame feature needs a name");
        }
        if (find(name) != nullptr) {
            return fail(FramePipelineErrorCode::DuplicateName, "a frame feature named '" + name + "' already exists");
        }
        const auto position = std::ranges::find(entries_, anchor, &Entry::name);
        if (position == entries_.end()) {
            return fail(FramePipelineErrorCode::UnknownName, "no frame feature named '" + std::string{anchor} + "'");
        }
        entries_.insert(position + 1, Entry{std::move(name), std::move(build), true, position->stage});
        return {};
    }

    FramePipelineExpected<void> FramePipeline::replace(std::string_view name, FrameFeatureFn build) {
        Entry *entry = find(name);
        if (entry == nullptr) {
            return fail(FramePipelineErrorCode::UnknownName, "no frame feature named '" + std::string{name} + "'");
        }
        entry->build = std::move(build);
        return {};
    }

    FramePipelineExpected<void> FramePipeline::remove(std::string_view name) {
        const auto position = std::ranges::find(entries_, name, &Entry::name);
        if (position == entries_.end()) {
            return fail(FramePipelineErrorCode::UnknownName, "no frame feature named '" + std::string{name} + "'");
        }
        entries_.erase(position);
        return {};
    }

    FramePipelineExpected<void> FramePipeline::set_enabled(std::string_view name, bool enabled) {
        Entry *entry = find(name);
        if (entry == nullptr) {
            return fail(FramePipelineErrorCode::UnknownName, "no frame feature named '" + std::string{name} + "'");
        }
        entry->enabled = enabled;
        return {};
    }

    FramePipelineExpected<void> FramePipeline::wrap(
        std::string_view name, std::function<Core::RendererResult(FrameBuildContext &, const FrameFeatureFn &)> wrapper) {
        Entry *entry = find(name);
        if (entry == nullptr) {
            return fail(FramePipelineErrorCode::UnknownName, "no frame feature named '" + std::string{name} + "'");
        }
        entry->build = [inner = std::move(entry->build), wrapper = std::move(wrapper)](FrameBuildContext &context) {
            return wrapper(context, inner);
        };
        return {};
    }

    bool FramePipeline::contains(std::string_view name) const noexcept { return find(name) != nullptr; }

    bool FramePipeline::enabled(std::string_view name) const noexcept {
        const Entry *entry = find(name);
        return entry != nullptr && entry->enabled;
    }

    std::vector<std::string> FramePipeline::names() const {
        std::vector<std::string> result;
        result.reserve(entries_.size());
        for (const Entry &entry : entries_) {
            result.push_back(entry.name);
        }
        return result;
    }

    std::vector<FramePipeline::FeatureInfo> FramePipeline::describe() const {
        std::vector<FeatureInfo> out;
        out.reserve(entries_.size());
        for (const Entry &entry : entries_) out.push_back(FeatureInfo{entry.name, entry.stage, entry.enabled});
        return out;
    }

    FrameFeatureFn FramePipeline::feature(std::string_view name) const {
        const Entry *entry = find(name);
        return entry != nullptr ? entry->build : FrameFeatureFn{};
    }

    Core::RendererResult FramePipeline::build(FrameBuildContext &context, FrameStage stage) const {
        for (const Entry &entry : entries_) {
            if (!entry.enabled || entry.stage != stage) {
                continue;
            }
            // Feature names are the pipeline's own vocabulary ("shadow_maps", "bloom", a plug-in's), so they make good trace scopes.
            const Foundation::TraceScope scope{Foundation::intern_trace_name(entry.name)};
            static const bool perf_log = std::getenv("STURDY_PERF_LOG") != nullptr;
            const auto started = perf_log ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
            if (Core::RendererResult built = entry.build(context); !built.has_value()) {
                return built;
            }
            if (perf_log) {
                perf_feature_sums()[entry.name] += std::chrono::duration<f64, std::milli>(std::chrono::steady_clock::now() - started).count();
            }
        }
        // STURDY_PERF_LOG: per-feature declare cost averaged over 2000 build() calls (two per frame: Scene and Post), logged as PERFFEATURE.
        if (std::getenv("STURDY_PERF_LOG") != nullptr) {
            thread_local u32 builds = 0;
            if (++builds >= 2000) {
                std::string line;
                for (const auto &[name, total] : perf_feature_sums()) {
                    line += std::format(" {}={:.4f}", name, total / static_cast<f64>(builds / 2));
                }
                Foundation::log_warn("PERFFEATURE{}", line);
                perf_feature_sums().clear();
                builds = 0;
            }
        }
        return {};
    }

} // namespace SFT::Renderer
