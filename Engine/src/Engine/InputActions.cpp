#include <Engine/InputActions.hpp>

#include <Engine/InputState.hpp>

#include <algorithm>
#include <charconv>
#include <cmath>
#include <format>

namespace SFT::Engine::Actions {

    namespace {

        [[nodiscard]] f32 shape(f32 magnitude, const Action &action) noexcept {
            if (magnitude <= action.dead_zone) {
                return 0.0f;
            }
            const f32 span = std::max(action.outer_zone - action.dead_zone, 1.0e-4f);
            const f32 scaled = std::clamp((magnitude - action.dead_zone) / span, 0.0f, 1.0f);
            return action.curve == 1.0f ? scaled : std::pow(scaled, std::max(action.curve, 0.01f));
        }

        [[nodiscard]] bool matches(const DeviceFilter &filter, const DeviceSnapshot &device) noexcept {
            if (filter.device != 0 && filter.device != device.id) {
                return false;
            }
            return filter.family == Gamepads::Family::Unknown || filter.family == Gamepads::family_of(device.kind);
        }

        struct Reading {
            f32 value = 0.0f;
            u32 device = 0;
        };

        /// The binding with the largest magnitude among `bindings`, signed.
        [[nodiscard]] Reading strongest(const std::vector<Binding> &bindings, std::span<const DeviceSnapshot> devices) noexcept {
            Reading best;
            for (const Binding &binding : bindings) {
                for (const DeviceSnapshot &device : devices) {
                    if (!matches(binding.filter, device)) {
                        continue;
                    }
                    const f32 value = read_control(binding.control, device) * binding.scale;
                    if (std::fabs(value) > std::fabs(best.value)) {
                        best = Reading{value, device.id};
                    }
                }
            }
            return best;
        }

        constexpr std::string_view kKindNames[] = {"button", "axis1d", "axis2d"};
        constexpr std::string_view kControlNames[] = {"none", "button", "axis", "rawbutton", "rawaxis", "rawhat", "touchpad"};

        [[nodiscard]] std::vector<std::string_view> split(std::string_view text, char separator) {
            std::vector<std::string_view> out;
            usize begin = 0;
            for (usize i = 0; i <= text.size(); ++i) {
                if (i == text.size() || text[i] == separator) {
                    out.push_back(text.substr(begin, i - begin));
                    begin = i + 1;
                }
            }
            return out;
        }

        template <class T>
        [[nodiscard]] bool parse(std::string_view text, T &out) noexcept {
            const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), out);
            return error == std::errc{} && end == text.data() + text.size();
        }

        [[nodiscard]] std::optional<usize> find_name(std::span<const std::string_view> names, std::string_view text) noexcept {
            for (usize i = 0; i < names.size(); ++i) {
                if (names[i] == text) {
                    return i;
                }
            }
            return std::nullopt;
        }

        [[nodiscard]] u64 baseline_key(u32 device, Control::Kind kind, u32 index, u8 direction) noexcept {
            return (static_cast<u64>(device) << 32) ^ (static_cast<u64>(kind) << 24) ^ (static_cast<u64>(index) << 8) ^ direction;
        }

        [[nodiscard]] Binding make(Control control, f32 scale = 1.0f) noexcept {
            return Binding{control, {}, scale};
        }

        [[nodiscard]] Control button(Gamepads::Button which) noexcept {
            return button_control(which);
        }

        [[nodiscard]] Control axis(Gamepads::Axis which, i8 half = 0) noexcept {
            return axis_control(which, half);
        }

    } // namespace

    f32 read_control(const Control &control, const DeviceSnapshot &device) noexcept {
        f32 value = 0.0f;
        switch (control.kind) {
            case Control::Kind::None: return 0.0f;
            case Control::Kind::Button:
                if (control.index < static_cast<u32>(Gamepads::Button::Count)) {
                    value = device.mapped && device.state.down(static_cast<Gamepads::Button>(control.index)) ? 1.0f : 0.0f;
                }
                break;
            case Control::Kind::Axis:
                if (control.index < static_cast<u32>(Gamepads::Axis::Count) && device.mapped) {
                    value = device.state.axis(static_cast<Gamepads::Axis>(control.index));
                }
                break;
            case Control::Kind::RawButton:
                value = control.index < device.raw.buttons.size() && device.raw.buttons[control.index] != 0 ? 1.0f : 0.0f;
                break;
            case Control::Kind::RawAxis:
                if (control.index < device.raw.axes.size()) {
                    const f32 span = control.range_max - control.range_min;
                    const f32 raw = device.raw.axes[control.index];
                    value = std::fabs(span) > 1.0e-4f ? std::clamp((raw - control.range_min) / span * 2.0f - 1.0f, -1.0f, 1.0f) : raw;
                }
                break;
            case Control::Kind::RawHat:
                value = control.index < device.raw.hats.size() && (device.raw.hats[control.index] & control.direction) != 0 ? 1.0f : 0.0f;
                break;
            case Control::Kind::TouchpadAxis:
                if (control.index < device.touchpads.size()) {
                    for (const Gamepads::TouchFinger &finger : device.touchpads[control.index]) {
                        if (finger.down) {
                            value = control.direction == 0 ? finger.x : finger.y;
                            break;
                        }
                    }
                }
                break;
        }
        if (control.invert) {
            value = -value;
        }
        if (control.half > 0) {
            value = std::max(value, 0.0f);
        } else if (control.half < 0) {
            value = std::max(-value, 0.0f);
        }
        return value;
    }

    // ---------------------------------------------------------------------------------------------------------------------
    // ActionMap
    // ---------------------------------------------------------------------------------------------------------------------

    usize ActionMap::index_of(std::string_view name) const noexcept {
        for (usize i = 0; i < actions_.size(); ++i) {
            if (actions_[i].name == name) {
                return i;
            }
        }
        return actions_.size();
    }

    std::expected<void, std::string> ActionMap::define(Action action) {
        if (action.name.empty()) {
            return std::unexpected(std::string{"an action needs a name"});
        }
        const usize at = index_of(action.name);
        if (at < actions_.size()) {
            actions_[at] = std::move(action);
            runtime_[at] = Runtime{};
        } else {
            actions_.push_back(std::move(action));
            runtime_.emplace_back();
        }
        return {};
    }

    std::expected<void, std::string> ActionMap::bind(std::string_view action, const Binding &binding) {
        const usize at = index_of(action);
        if (at >= actions_.size()) {
            return std::unexpected("no action called '" + std::string{action} + "'");
        }
        actions_[at].bindings.push_back(binding);
        return {};
    }

    std::expected<void, std::string> ActionMap::bind_axis(std::string_view action, bool y, const Binding &binding) {
        const usize at = index_of(action);
        if (at >= actions_.size()) {
            return std::unexpected("no action called '" + std::string{action} + "'");
        }
        (y ? actions_[at].y_bindings : actions_[at].x_bindings).push_back(binding);
        return {};
    }

    usize ActionMap::unbind(std::string_view action, const Binding &binding) {
        const usize at = index_of(action);
        if (at >= actions_.size()) {
            return 0;
        }
        usize removed = 0;
        for (auto *list : {&actions_[at].bindings, &actions_[at].x_bindings, &actions_[at].y_bindings}) {
            removed += std::erase(*list, binding);
        }
        return removed;
    }

    void ActionMap::clear_bindings(std::string_view action) {
        if (const usize at = index_of(action); at < actions_.size()) {
            actions_[at].bindings.clear();
            actions_[at].x_bindings.clear();
            actions_[at].y_bindings.clear();
        }
    }

    void ActionMap::remove(std::string_view action) {
        if (const usize at = index_of(action); at < actions_.size()) {
            actions_.erase(actions_.begin() + static_cast<std::ptrdiff_t>(at));
            runtime_.erase(runtime_.begin() + static_cast<std::ptrdiff_t>(at));
        }
    }

    const Action *ActionMap::find(std::string_view action) const noexcept {
        const usize at = index_of(action);
        return at < actions_.size() ? &actions_[at] : nullptr;
    }

    ActionMap ActionMap::standard_layout() {
        ActionMap map;
        const auto add_button = [&](std::string name, Control control) {
            Action action = Action::make(std::move(name), Kind::Button);
            action.bindings.push_back(make(control));
            (void)map.define(std::move(action));
        };
        {
            Action move = Action::make("Move", Kind::Axis2D);
            move.x_bindings.push_back(make(axis(Gamepads::Axis::LeftX)));
            // Up on the stick is negative; a game wants forward positive.
            move.y_bindings.push_back(make(axis(Gamepads::Axis::LeftY), -1.0f));
            (void)map.define(std::move(move));
            Action look = Action::make("Look", Kind::Axis2D);
            look.x_bindings.push_back(make(axis(Gamepads::Axis::RightX)));
            look.y_bindings.push_back(make(axis(Gamepads::Axis::RightY), -1.0f));
            (void)map.define(std::move(look));
        }
        add_button("Jump", button(Gamepads::Button::South));
        add_button("Confirm", button(Gamepads::Button::South));
        add_button("Cancel", button(Gamepads::Button::East));
        add_button("Action", button(Gamepads::Button::West));
        add_button("Alt", button(Gamepads::Button::North));
        add_button("NextTab", button(Gamepads::Button::RightShoulder));
        add_button("PrevTab", button(Gamepads::Button::LeftShoulder));
        add_button("Pause", button(Gamepads::Button::Start));
        add_button("Back", button(Gamepads::Button::Back));
        add_button("NavigateUp", button(Gamepads::Button::DpadUp));
        add_button("NavigateDown", button(Gamepads::Button::DpadDown));
        add_button("NavigateLeft", button(Gamepads::Button::DpadLeft));
        add_button("NavigateRight", button(Gamepads::Button::DpadRight));
        {
            Action fire = Action::make("Fire", Kind::Button);
            fire.bindings.push_back(make(axis(Gamepads::Axis::RightTrigger)));
            (void)map.define(std::move(fire));
            Action aim = Action::make("Aim", Kind::Button);
            aim.bindings.push_back(make(axis(Gamepads::Axis::LeftTrigger)));
            (void)map.define(std::move(aim));
        }
        return map;
    }

    void ActionMap::update(std::span<const DeviceSnapshot> devices, f32 delta_seconds) noexcept {
        for (usize i = 0; i < actions_.size(); ++i) {
            const Action &action = actions_[i];
            Runtime &run = runtime_[i];
            run.was_down = run.down;
            switch (action.kind) {
                case Kind::Button: {
                    const Reading reading = strongest(action.bindings, devices);
                    const f32 value = std::max(reading.value, 0.0f);
                    run.down = run.was_down ? value >= action.release_threshold : value >= action.press_threshold;
                    run.value = std::clamp(value, 0.0f, 1.0f);
                    run.device = run.down || value > 0.0f ? reading.device : run.device;
                    break;
                }
                case Kind::Axis1D: {
                    const Reading reading = strongest(action.bindings, devices);
                    const f32 sign = reading.value < 0.0f ? -1.0f : 1.0f;
                    run.value = sign * shape(std::fabs(reading.value), action);
                    run.down = run.value != 0.0f;
                    run.device = run.value != 0.0f ? reading.device : run.device;
                    break;
                }
                case Kind::Axis2D: {
                    const Reading x = strongest(action.x_bindings, devices);
                    const Reading y = strongest(action.y_bindings, devices);
                    const glm::vec2 raw{x.value, y.value};
                    const f32 length = std::sqrt(raw.x * raw.x + raw.y * raw.y);
                    const f32 magnitude = shape(length, action);
                    run.vector = length > 1.0e-6f ? raw * (magnitude / length) : glm::vec2{0.0f};
                    run.value = magnitude;
                    run.down = magnitude > 0.0f;
                    run.device = magnitude > 0.0f ? (std::fabs(x.value) >= std::fabs(y.value) ? x.device : y.device) : run.device;
                    break;
                }
            }
            run.held = run.down ? run.held + std::max(delta_seconds, 0.0f) : 0.0f;
        }
    }

    void ActionMap::update(const InputState &input, f32 delta_seconds) noexcept {
        bool needs_raw = false;
        for (const Action &action : actions_) {
            for (const auto *list : {&action.bindings, &action.x_bindings, &action.y_bindings}) {
                for (const Binding &binding : *list) {
                    needs_raw = needs_raw || binding.control.kind == Control::Kind::RawAxis || binding.control.kind == Control::Kind::RawButton ||
                                binding.control.kind == Control::Kind::RawHat || binding.control.kind == Control::Kind::TouchpadAxis;
                }
            }
        }
        const std::vector<DeviceSnapshot> devices = snapshot(input, needs_raw || capturing_);
        update(devices, delta_seconds);
    }

    ActionState ActionMap::state(std::string_view action) const noexcept {
        const usize at = index_of(action);
        if (at >= actions_.size()) {
            return {};
        }
        const Runtime &run = runtime_[at];
        ActionState out;
        out.down = run.down;
        out.just_pressed = run.down && !run.was_down;
        out.just_released = !run.down && run.was_down;
        out.value = run.value;
        out.x = run.vector.x;
        out.y = run.vector.y;
        return out;
    }

    glm::vec2 ActionMap::vector2(std::string_view action) const noexcept {
        const usize at = index_of(action);
        return at < actions_.size() ? runtime_[at].vector : glm::vec2{0.0f};
    }

    f32 ActionMap::held_seconds(std::string_view action) const noexcept {
        const usize at = index_of(action);
        return at < actions_.size() ? runtime_[at].held : 0.0f;
    }

    u32 ActionMap::last_device(std::string_view action) const noexcept {
        const usize at = index_of(action);
        return at < actions_.size() ? runtime_[at].device : 0u;
    }

    // -- Rebinding --

    void ActionMap::begin_capture(f32 threshold) noexcept {
        capturing_ = true;
        capture_threshold_ = threshold;
        capture_baseline_set_ = false;
        capture_baseline_.clear();
    }

    void ActionMap::cancel_capture() noexcept {
        capturing_ = false;
        capture_baseline_.clear();
    }

    std::optional<Captured> ActionMap::poll_capture(std::span<const DeviceSnapshot> devices) noexcept {
        if (!capturing_) {
            return std::nullopt;
        }
        try {
            // Every control a device has, with where it rests.
            struct Candidate {
                Control control;
                u32 device;
                Gamepads::DeviceKind kind;
                f32 value;
            };
            std::vector<Candidate> all;
            for (const DeviceSnapshot &device : devices) {
                if (device.mapped) {
                    for (u32 b = 0; b < static_cast<u32>(Gamepads::Button::Count); ++b) {
                        const Control control{.kind = Control::Kind::Button, .index = b};
                        all.push_back({control, device.id, device.kind, read_control(control, device)});
                    }
                    for (u32 a = 0; a < static_cast<u32>(Gamepads::Axis::Count); ++a) {
                        const Control control{.kind = Control::Kind::Axis, .index = a};
                        all.push_back({control, device.id, device.kind, read_control(control, device)});
                    }
                }
                for (u32 b = 0; b < device.raw.buttons.size(); ++b) {
                    const Control control{.kind = Control::Kind::RawButton, .index = b};
                    all.push_back({control, device.id, device.kind, read_control(control, device)});
                }
                for (u32 a = 0; a < device.raw.axes.size(); ++a) {
                    // The raw axis as the hardware reports it, -1..1.
                    all.push_back({Control{.kind = Control::Kind::RawAxis, .index = a}, device.id, device.kind, device.raw.axes[a]});
                }
                for (u32 h = 0; h < device.raw.hats.size(); ++h) {
                    for (const u8 direction : {u8{1}, u8{2}, u8{4}, u8{8}}) {
                        const Control control{.kind = Control::Kind::RawHat, .index = h, .direction = direction};
                        all.push_back({control, device.id, device.kind, read_control(control, device)});
                    }
                }
            }
            if (!capture_baseline_set_) {
                for (const Candidate &c : all) {
                    capture_baseline_[baseline_key(c.device, c.control.kind, c.control.index, c.control.direction)] = c.value;
                }
                capture_baseline_set_ = true;
                return std::nullopt;
            }
            const Candidate *best = nullptr;
            f32 best_delta = 0.0f;
            for (const Candidate &c : all) {
                const auto rest = capture_baseline_.find(baseline_key(c.device, c.control.kind, c.control.index, c.control.direction));
                const f32 from = rest != capture_baseline_.end() ? rest->second : 0.0f;
                const f32 delta = std::fabs(c.value - from);
                if (delta >= capture_threshold_ && delta > best_delta) {
                    best = &c;
                    best_delta = delta;
                }
            }
            if (best == nullptr) {
                return std::nullopt;
            }
            Captured out{best->control, best->device, best->kind};
            const f32 rest = capture_baseline_[baseline_key(best->device, best->control.kind, best->control.index, best->control.direction)];
            if (out.control.kind == Control::Kind::Axis || out.control.kind == Control::Kind::RawAxis) {
                out.control.half = best->value >= rest ? i8{1} : i8{-1};
                if (out.control.kind == Control::Kind::RawAxis && std::fabs(rest) > 0.9f) {
                    // A pedal that rests at one end of its travel: the range runs from there.
                    out.control.range_min = rest;
                    out.control.range_max = -rest;
                    out.control.half = 1;
                }
            }
            capturing_ = false;
            capture_baseline_.clear();
            return out;
        } catch (...) {
            capturing_ = false;
            return std::nullopt;
        }
    }

    // -- Saving --

    std::string ActionMap::to_text() const {
        std::string out;
        for (const Action &action : actions_) {
            out += std::format("action|{}|{}|{}|{}|{}|{}|{}\n", action.name, kKindNames[static_cast<usize>(action.kind)], action.dead_zone,
                               action.outer_zone, action.curve, action.press_threshold, action.release_threshold);
            const auto write = [&](char slot, const std::vector<Binding> &list) {
                for (const Binding &b : list) {
                    out += std::format("bind|{}|{}|{}|{}|{}|{}|{}|{}|{}|{}|{}|{}\n", action.name, slot, kControlNames[static_cast<usize>(b.control.kind)],
                                       b.control.index, static_cast<int>(b.control.direction), static_cast<int>(b.control.half),
                                       b.control.invert ? 1 : 0, b.control.range_min, b.control.range_max, b.filter.device,
                                       static_cast<int>(b.filter.family), b.scale);
                }
            };
            write('b', action.bindings);
            write('x', action.x_bindings);
            write('y', action.y_bindings);
        }
        return out;
    }

    usize ActionMap::from_text(std::string_view text) {
        usize bad = 0;
        ActionMap loaded;
        for (const std::string_view line : split(text, '\n')) {
            if (line.empty() || line.front() == '#') {
                continue;
            }
            const auto fields = split(line, '|');
            bool ok = false;
            if (fields.size() == 8 && fields[0] == "action") {
                Action action = Action::make(std::string{fields[1]}, Kind::Button);
                const auto kind = find_name(kKindNames, fields[2]);
                ok = kind && parse(fields[3], action.dead_zone) && parse(fields[4], action.outer_zone) && parse(fields[5], action.curve) &&
                     parse(fields[6], action.press_threshold) && parse(fields[7], action.release_threshold);
                if (ok) {
                    action.kind = static_cast<Kind>(*kind);
                    ok = loaded.define(std::move(action)).has_value();
                }
            } else if (fields.size() == 13 && fields[0] == "bind" && fields[2].size() == 1) {
                const auto control_kind = find_name(kControlNames, fields[3]);
                Binding binding;
                int direction = 0;
                int half = 0;
                int invert = 0;
                int family = 0;
                ok = control_kind && parse(fields[4], binding.control.index) && parse(fields[5], direction) && parse(fields[6], half) &&
                     parse(fields[7], invert) && parse(fields[8], binding.control.range_min) && parse(fields[9], binding.control.range_max) &&
                     parse(fields[10], binding.filter.device) && parse(fields[11], family) && parse(fields[12], binding.scale);
                if (ok) {
                    binding.control.kind = static_cast<Control::Kind>(*control_kind);
                    binding.control.direction = static_cast<u8>(direction);
                    binding.control.half = static_cast<i8>(half);
                    binding.control.invert = invert != 0;
                    binding.filter.family = static_cast<Gamepads::Family>(family);
                    const char slot = fields[2][0];
                    const std::string name{fields[1]};
                    ok = slot == 'b' ? loaded.bind(name, binding).has_value()
                                     : (slot == 'x' || slot == 'y') && loaded.bind_axis(name, slot == 'y', binding).has_value();
                }
            }
            bad += ok ? 0 : 1;
        }
        for (Action &action : loaded.actions_) {
            (void)define(std::move(action));
        }
        return bad;
    }

    std::string ActionMap::describe(const Control &control, Gamepads::DeviceKind kind) {
        std::string name;
        switch (control.kind) {
            case Control::Kind::None: return "Unbound";
            case Control::Kind::Button: name = Gamepads::button_name(kind, static_cast<Gamepads::Button>(control.index)); break;
            case Control::Kind::Axis: name = Gamepads::axis_name(kind, static_cast<Gamepads::Axis>(control.index)); break;
            case Control::Kind::RawButton: name = "Button " + std::to_string(control.index); break;
            case Control::Kind::RawAxis: name = "Axis " + std::to_string(control.index); break;
            case Control::Kind::RawHat: {
                const char *direction = control.direction == 1 ? "Up" : control.direction == 2 ? "Right" : control.direction == 4 ? "Down" : "Left";
                name = "Hat " + std::to_string(control.index) + " " + direction;
                break;
            }
            case Control::Kind::TouchpadAxis: name = std::string{"Touchpad "} + (control.direction == 0 ? "X" : "Y"); break;
        }
        if (control.kind == Control::Kind::Axis || control.kind == Control::Kind::RawAxis) {
            if (control.half > 0) {
                name += " +";
            } else if (control.half < 0) {
                name += " -";
            }
        }
        return name;
    }

    std::vector<DeviceSnapshot> snapshot(const InputState &input, bool with_raw) {
        std::vector<DeviceSnapshot> out;
        for (const InputState::GamepadFrame &frame : input.gamepads()) {
            DeviceSnapshot device;
            device.id = frame.id;
            device.mapped = true;
            device.state = frame.state;
            if (with_raw) {
                if (auto raw = Gamepads::raw_state(frame.id)) {
                    device.raw = std::move(*raw);
                }
                if (const auto caps = Gamepads::capabilities(frame.id)) {
                    device.kind = caps->kind;
                    for (u32 pad = 0; pad < caps->touchpad_count; ++pad) {
                        if (auto fingers = Gamepads::touchpad(frame.id, pad)) {
                            device.touchpads.push_back(std::move(*fingers));
                        }
                    }
                }
            } else if (const auto caps = Gamepads::capabilities(frame.id)) {
                device.kind = caps->kind;
            }
            out.push_back(std::move(device));
        }
        if (with_raw) {
            if (const auto listed = Gamepads::list()) {
                for (const Gamepads::Info &info : *listed) {
                    if (info.mapped) {
                        continue;
                    }
                    DeviceSnapshot device;
                    device.id = info.id;
                    device.kind = info.kind;
                    if (auto raw = Gamepads::raw_state(info.id)) {
                        device.raw = std::move(*raw);
                    }
                    out.push_back(std::move(device));
                }
            }
        }
        return out;
    }

} // namespace SFT::Engine::Actions
