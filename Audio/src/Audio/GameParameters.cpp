#include <Audio/GameParameters.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <format>

namespace SFT::Audio {

    // ---- ParameterCurve ----------------------------------------------------------------------------------------------------------

    ParameterCurve::ParameterCurve() : points_{{0.0f, 0.0f}, {1.0f, 1.0f}} {}

    ParameterCurve ParameterCurve::linear(f32 in_min, f32 in_max, f32 out_min, f32 out_max) {
        ParameterCurve curve;
        curve.points_ = in_min == in_max ? std::vector<Point>{{in_min, out_max}} : std::vector<Point>{{in_min, out_min}, {in_max, out_max}};
        curve.interpolation_ = Interpolation::Linear;
        return curve;
    }

    ParameterCurve ParameterCurve::logarithmic(f32 in_min, f32 in_max, f32 out_min, f32 out_max) {
        ParameterCurve curve = linear(in_min, in_max, out_min, out_max);
        curve.interpolation_ = Interpolation::Logarithmic;
        return curve;
    }

    ParameterCurve ParameterCurve::through(std::vector<Point> points, Interpolation interpolation) {
        ParameterCurve curve;
        std::stable_sort(points.begin(), points.end(), [](const Point &a, const Point &b) { return a.x < b.x; });
        curve.points_ = std::move(points);
        curve.interpolation_ = interpolation;
        return curve;
    }

    f32 ParameterCurve::evaluate(f32 x) const noexcept {
        if (points_.empty()) return x;
        if (points_.size() == 1 || x <= points_.front().x) return points_.front().y;
        if (x >= points_.back().x) return points_.back().y;
        usize i = 0;
        while (i + 2 < points_.size() && x > points_[i + 1].x) ++i;
        const Point &a = points_[i], &b = points_[i + 1];
        const f32 span = b.x - a.x;
        f32 t = span > 0.0f ? (x - a.x) / span : 1.0f;
        switch (interpolation_) {
            case Interpolation::Step: return a.y;
            case Interpolation::Smooth: t = t * t * (3.0f - 2.0f * t); return a.y + (b.y - a.y) * t;
            case Interpolation::Logarithmic:
                if (a.y > 0.0f && b.y > 0.0f) return a.y * std::pow(b.y / a.y, t);
                return a.y + (b.y - a.y) * t;
            case Interpolation::Linear: break;
        }
        return a.y + (b.y - a.y) * t;
    }

    // ---- GameParameters -----------------------------------------------------------------------------------------------------------

    namespace {
        constexpr u32 kMaxParameters = 4096;

        struct Param {
            UString name;
            f32 minimum = 0.0f, maximum = 1.0f, default_value = 0.0f;
            std::atomic<f32> value{0.0f};
        };

        struct Binding {
            BindingId id = 0;
            GameParameterId parameter = 0;
            ParameterCurve curve;
            f32 smoothing = 0.0f;
            f32 smoothed = 0.0f;
            bool initialized = false;
            bool applied_once = false;
            f32 applied = 0.0f;
            UString description;
            std::function<bool(f32)> apply; // false: the target is gone, drop the binding
            std::function<bool()> alive;    // optional: checked every update, so a binding to something that ended goes even if the value did not move
        };
    } // namespace

    struct GameParameters::Impl {
        AudioEngine *engine = nullptr;
        mutable std::mutex mutex; // definitions and bindings (game thread); `set`/`get` do not take it
        std::array<std::unique_ptr<Param>, kMaxParameters> params;
        std::atomic<u32> count{0};
        std::vector<Binding> bindings;
        BindingId next_binding = 1;

        Param *param(GameParameterId id) const noexcept { return id < count.load(std::memory_order_acquire) ? params[id].get() : nullptr; }

        BindingId add(GameParameterId parameter, ParameterCurve curve, f32 smoothing, UString description, std::function<bool(f32)> apply,
                      std::function<bool()> alive = {}) {
            if (param(parameter) == nullptr) return 0;
            const std::lock_guard lock(mutex);
            Binding b;
            b.id = next_binding++;
            b.parameter = parameter;
            b.curve = std::move(curve);
            b.smoothing = std::max(smoothing, 0.0f);
            b.description = std::move(description);
            b.apply = std::move(apply);
            b.alive = std::move(alive);
            bindings.push_back(std::move(b));
            return bindings.back().id;
        }
    };

    GameParameters::GameParameters(AudioEngine *engine) : impl_(std::make_unique<Impl>()) { impl_->engine = engine; }
    GameParameters::~GameParameters() = default;

    GameParameterId GameParameters::define(const UString &name, f32 minimum, f32 maximum, f32 default_value) {
        const std::lock_guard lock(impl_->mutex);
        const u32 existing = impl_->count.load(std::memory_order_relaxed);
        for (u32 i = 0; i < existing; ++i) {
            if (impl_->params[i]->name == name) return i;
        }
        if (existing >= kMaxParameters) return no_game_parameter;
        auto p = std::make_unique<Param>();
        p->name = name;
        p->minimum = std::min(minimum, maximum);
        p->maximum = std::max(minimum, maximum);
        p->default_value = std::clamp(default_value, p->minimum, p->maximum);
        p->value.store(p->default_value, std::memory_order_relaxed);
        impl_->params[existing] = std::move(p);
        impl_->count.store(existing + 1, std::memory_order_release);
        return existing;
    }

    GameParameterId GameParameters::find(const ustr &name) const {
        const std::lock_guard lock(impl_->mutex);
        const u32 n = impl_->count.load(std::memory_order_relaxed);
        for (u32 i = 0; i < n; ++i) {
            if (impl_->params[i]->name == name) return i;
        }
        return no_game_parameter;
    }

    bool GameParameters::set(GameParameterId id, f32 value) noexcept {
        Param *p = impl_->param(id);
        if (p == nullptr || !std::isfinite(value)) return false;
        p->value.store(std::clamp(value, p->minimum, p->maximum), std::memory_order_relaxed);
        return true;
    }

    bool GameParameters::set(const ustr &name, f32 value) {
        const GameParameterId id = find(name);
        return id != no_game_parameter && set(id, value);
    }

    f32 GameParameters::get(GameParameterId id) const noexcept {
        const Param *p = impl_->param(id);
        return p != nullptr ? p->value.load(std::memory_order_relaxed) : 0.0f;
    }

    BindingId GameParameters::bind_bus_volume(GameParameterId parameter, BusId bus, ParameterCurve curve, f32 smoothing_seconds) {
        if (impl_->engine == nullptr) return 0;
        AudioEngine *engine = impl_->engine;
        return impl_->add(parameter, std::move(curve), smoothing_seconds, UString{std::format("bus {} volume", bus)}, [engine, bus](f32 v) {
            engine->set_bus_volume(bus, std::max(v, 0.0f));
            return true;
        });
    }

    BindingId GameParameters::bind_bus_effect(GameParameterId parameter, BusId bus, u32 effect_index, const UString &effect_parameter, ParameterCurve curve, f32 smoothing_seconds) {
        if (impl_->engine == nullptr) return 0;
        AudioEngine *engine = impl_->engine;
        return impl_->add(parameter, std::move(curve), smoothing_seconds,
                          UString{std::format("bus {} effect {} '{}'", bus, effect_index, effect_parameter.cpp_string_view())},
                          [engine, bus, effect_index, effect_parameter](f32 v) {
                              engine->set_effect_parameter(bus, effect_index, ustr{effect_parameter}, v);
                              return true;
                          });
    }

    BindingId GameParameters::bind_voice_volume(GameParameterId parameter, VoiceId voice, ParameterCurve curve, f32 smoothing_seconds) {
        if (impl_->engine == nullptr) return 0;
        AudioEngine *engine = impl_->engine;
        return impl_->add(
            parameter, std::move(curve), smoothing_seconds, UString{std::format("voice {} volume", voice)},
            [engine, voice](f32 v) {
                const auto status = engine->status(voice);
                if (!status || status->finished()) return false;
                engine->set_volume(voice, std::max(v, 0.0f));
                return true;
            },
            [engine, voice] {
                const auto status = engine->status(voice);
                return status && !status->finished();
            });
    }

    BindingId GameParameters::bind_voice_pitch(GameParameterId parameter, VoiceId voice, ParameterCurve curve, f32 smoothing_seconds) {
        if (impl_->engine == nullptr) return 0;
        AudioEngine *engine = impl_->engine;
        return impl_->add(
            parameter, std::move(curve), smoothing_seconds, UString{std::format("voice {} pitch", voice)},
            [engine, voice](f32 v) {
                const auto status = engine->status(voice);
                if (!status || status->finished()) return false;
                engine->set_pitch(voice, std::max(v, 0.01f));
                return true;
            },
            [engine, voice] {
                const auto status = engine->status(voice);
                return status && !status->finished();
            });
    }

    BindingId GameParameters::bind_patch(GameParameterId parameter, std::shared_ptr<PatchSource> patch, const UString &patch_parameter, ParameterCurve curve, f32 smoothing_seconds) {
        if (!patch) return 0;
        const auto infos = patch->param_infos();
        usize index = infos.size();
        for (usize i = 0; i < infos.size(); ++i) {
            if (infos[i].name == patch_parameter) index = i;
        }
        if (index == infos.size()) return 0;
        return impl_->add(parameter, std::move(curve), smoothing_seconds, UString{std::format("patch parameter '{}'", patch_parameter.cpp_string_view())},
                          [patch = std::move(patch), index](f32 v) {
                              patch->set_param(index, v);
                              return true;
                          });
    }

    BindingId GameParameters::bind_graph(GameParameterId parameter, std::shared_ptr<DspGraph> graph, const UString &graph_parameter, ParameterCurve curve, f32 smoothing_seconds) {
        if (!graph) return 0;
        const u32 index = graph->find_parameter(ustr{graph_parameter});
        if (index >= graph->parameter_count()) return 0;
        return impl_->add(parameter, std::move(curve), smoothing_seconds, UString{std::format("graph parameter '{}'", graph_parameter.cpp_string_view())},
                          [graph = std::move(graph), index](f32 v) {
                              graph->set_parameter(index, v);
                              return true;
                          });
    }

    BindingId GameParameters::bind_callback(GameParameterId parameter, std::function<void(f32)> apply, ParameterCurve curve, f32 smoothing_seconds, UString description) {
        if (!apply) return 0;
        return impl_->add(parameter, std::move(curve), smoothing_seconds, std::move(description), [apply = std::move(apply)](f32 v) {
            apply(v);
            return true;
        });
    }

    bool GameParameters::unbind(BindingId binding) {
        const std::lock_guard lock(impl_->mutex);
        const auto it = std::remove_if(impl_->bindings.begin(), impl_->bindings.end(), [binding](const Binding &b) { return b.id == binding; });
        const bool found = it != impl_->bindings.end();
        impl_->bindings.erase(it, impl_->bindings.end());
        return found;
    }

    void GameParameters::update(f32 dt) {
        const std::lock_guard lock(impl_->mutex);
        dt = std::max(dt, 0.0f);
        for (usize i = 0; i < impl_->bindings.size();) {
            Binding &b = impl_->bindings[i];
            if (b.alive && !b.alive()) {
                impl_->bindings.erase(impl_->bindings.begin() + static_cast<std::ptrdiff_t>(i));
                continue;
            }
            const Param *p = impl_->param(b.parameter);
            const f32 target = b.curve.evaluate(p != nullptr ? p->value.load(std::memory_order_relaxed) : 0.0f);
            if (!b.initialized || b.smoothing <= 0.0f) {
                b.smoothed = target;
                b.initialized = true;
            } else {
                b.smoothed += (target - b.smoothed) * (1.0f - std::exp(-dt / b.smoothing));
            }
            if (!b.applied_once || std::fabs(b.smoothed - b.applied) > 1e-6f * std::max(1.0f, std::fabs(b.smoothed))) {
                if (!b.apply(b.smoothed)) {
                    impl_->bindings.erase(impl_->bindings.begin() + static_cast<std::ptrdiff_t>(i));
                    continue;
                }
                b.applied = b.smoothed;
                b.applied_once = true;
            }
            ++i;
        }
    }

    u32 GameParameters::parameter_count() const { return impl_->count.load(std::memory_order_acquire); }

    u32 GameParameters::binding_count() const {
        const std::lock_guard lock(impl_->mutex);
        return static_cast<u32>(impl_->bindings.size());
    }

    std::vector<GameParameterInfo> GameParameters::describe() const {
        const std::lock_guard lock(impl_->mutex);
        std::vector<GameParameterInfo> out;
        const u32 n = impl_->count.load(std::memory_order_relaxed);
        for (u32 i = 0; i < n; ++i) {
            const Param &p = *impl_->params[i];
            GameParameterInfo info;
            info.id = i;
            info.name = p.name;
            info.minimum = p.minimum;
            info.maximum = p.maximum;
            info.default_value = p.default_value;
            info.value = p.value.load(std::memory_order_relaxed);
            for (const Binding &b : impl_->bindings) {
                if (b.parameter != i) continue;
                BindingInfo binding;
                binding.id = b.id;
                binding.parameter = p.name;
                binding.target = b.description;
                binding.smoothing_seconds = b.smoothing;
                binding.output = b.applied;
                binding.curve = b.curve;
                info.bindings.push_back(std::move(binding));
            }
            out.push_back(std::move(info));
        }
        return out;
    }

    std::string to_json(const GameParameterInfo &p) {
        std::string json = "{\"id\":" + std::to_string(p.id) + ",\"name\":" + json_quote(p.name.cpp_string_view());
        json += ",\"minimum\":" + std::to_string(p.minimum) + ",\"maximum\":" + std::to_string(p.maximum) + ",\"default\":" + std::to_string(p.default_value);
        json += ",\"value\":" + std::to_string(p.value) + ",\"bindings\":[";
        for (usize i = 0; i < p.bindings.size(); ++i) {
            const BindingInfo &b = p.bindings[i];
            json += (i != 0 ? "," : "");
            json += "{\"id\":" + std::to_string(b.id) + ",\"target\":" + json_quote(b.target.cpp_string_view());
            json += ",\"smoothing_seconds\":" + std::to_string(b.smoothing_seconds) + ",\"output\":" + std::to_string(b.output);
            const char *interpolation = "linear";
            switch (b.curve.interpolation()) {
                case ParameterCurve::Interpolation::Smooth: interpolation = "smooth"; break;
                case ParameterCurve::Interpolation::Step: interpolation = "step"; break;
                case ParameterCurve::Interpolation::Logarithmic: interpolation = "logarithmic"; break;
                case ParameterCurve::Interpolation::Linear: break;
            }
            json += std::string{",\"curve\":{\"interpolation\":\""} + interpolation + "\",\"points\":[";
            for (usize k = 0; k < b.curve.points().size(); ++k) {
                json += (k != 0 ? "," : "");
                json += "[" + std::to_string(b.curve.points()[k].x) + "," + std::to_string(b.curve.points()[k].y) + "]";
            }
            json += "]}}";
        }
        json += "]}";
        return json;
    }

} // namespace SFT::Audio
