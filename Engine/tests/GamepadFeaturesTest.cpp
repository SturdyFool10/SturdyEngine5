#include <Engine/InputActions.hpp>
#include <Engine/InputState.hpp>
#include <Engine/MotionFusion.hpp>
#include <Engine/TouchGestures.hpp>

#include <WindowManager/ControllerIdentity.hpp>
#include <WindowManager/GameInputBackend.hpp>
#include <WindowManager/GamepadFeatures.hpp>
#include <WindowManager/InputDevices.hpp>
#include <WindowManager/SteamInput.hpp>

#include <Foundation/Foundation.hpp>

#include <cmath>
#include <cstdlib>

// Controller features that need no hardware: the DualSense trigger and report encodings, the software trigger feel that fills in for pads
// without adaptive triggers, button labels per pad family, Steam Input's trigger parameter, motion fusion, and the action map (any layout,
// rebinding, saving). Explicit checks rather than assert(): asserts vanish under NDEBUG.

using namespace SFT;
using namespace SFT::Engine;
using namespace SFT::Engine::Actions;
namespace WM = SFT::WindowManager;
using WM::Gamepads::Axis;
using WM::Gamepads::Button;
using WM::Gamepads::DeviceKind;
using WM::Gamepads::TriggerEffect;
using WM::Gamepads::TriggerEffectKind;

namespace {

    int failures = 0;

    void check(bool condition, const char *what) {
        if (!condition) {
            Foundation::log_error("GamepadFeaturesTest: {}", what);
            ++failures;
        }
    }

    bool near(f32 a, f32 b, f32 tolerance = 1.0e-3f) {
        return std::fabs(a - b) <= tolerance;
    }

    DeviceSnapshot pad(u32 id, DeviceKind kind = DeviceKind::XboxOne) {
        DeviceSnapshot device;
        device.id = id;
        device.kind = kind;
        device.mapped = true;
        return device;
    }

    void set_button(DeviceSnapshot &device, Button button, bool down) {
        if (down) {
            device.state.buttons |= 1u << static_cast<u32>(button);
        } else {
            device.state.buttons &= ~(1u << static_cast<u32>(button));
        }
    }

    void set_axis(DeviceSnapshot &device, Axis axis, f32 value) {
        device.state.axes[static_cast<usize>(axis)] = value;
    }

    Action full_range_axis(const char *name) {
        Action action = Action::make(name, Kind::Axis1D);
        action.dead_zone = 0.0f;
        action.outer_zone = 1.0f;
        return action;
    }

    void encoders() {
        using namespace WM::Gamepads;
        // Off is the "release" mode.
        check(encode_dualsense_trigger(TriggerEffect::off())[0] == 0x05, "off encodes as mode 5");
        // Feedback from zone 3 at strength 5/8: mode 0x21, zones 3..9 active, each 3 bits of (5 - 1).
        const auto feedback = encode_dualsense_trigger(TriggerEffect::feedback(3.0f / 9.0f, 5.0f / 8.0f));
        check(feedback[0] == 0x21, "feedback uses mode 0x21");
        const u32 active = feedback[1] | (feedback[2] << 8);
        check(active == (0x3FFu & ~0x7u), "feedback is active from zone 3 to the end");
        const u32 packed = feedback[3] | (feedback[4] << 8) | (static_cast<u32>(feedback[5]) << 16) | (static_cast<u32>(feedback[6]) << 24);
        check(((packed >> (3 * 3)) & 7u) == 4u && ((packed >> (3 * 9)) & 7u) == 4u && ((packed >> (3 * 2)) & 7u) == 0u,
              "feedback packs strength - 1 per active zone");
        check(encode_dualsense_trigger(TriggerEffect::feedback(0.3f, 0.0f))[0] == 0x05, "a zero-strength feedback is off");
        // Weapon: start clamps to 2..7, the zone mask holds the start and end, strength - 1.
        const auto weapon = encode_dualsense_trigger(TriggerEffect::weapon(0.0f, 1.0f, 1.0f));
        check(weapon[0] == 0x25 && (weapon[1] | (weapon[2] << 8)) == ((1u << 2) | (1u << 8)) && weapon[3] == 7,
              "weapon clamps its zones and encodes its strength");
        // Vibration: mode 0x26, frequency in byte 9.
        const auto vibration = encode_dualsense_trigger(TriggerEffect::vibration(0.5f, 1.0f, 40.0f));
        check(vibration[0] == 0x26 && vibration[9] == 40, "vibration carries its frequency");
        check(encode_dualsense_trigger(TriggerEffect::vibration(0.5f, 1.0f, 0.0f))[0] == 0x05, "a zero-frequency vibration is off");
        const auto bow = encode_dualsense_trigger(TriggerEffect::bow(0.2f, 0.8f, 1.0f, 0.5f));
        check(bow[0] == 0x22 && (bow[3] & 7) == 7, "bow carries its strength");
        const auto gallop = encode_dualsense_trigger(TriggerEffect::galloping(0.1f, 0.9f, 0.1f, 0.7f, 30.0f));
        check(gallop[0] == 0x23 && gallop[4] == 30, "galloping carries its frequency");
        const auto machine = encode_dualsense_trigger(TriggerEffect::machine(0.1f, 0.9f, 1.0f, 0.5f, 25.0f, 0.04f));
        check(machine[0] == 0x27 && machine[4] == 25 && machine[5] == 4, "machine carries frequency and period");
        std::array<f32, 10> zones{};
        zones[4] = 1.0f;
        const auto multi = encode_dualsense_trigger(TriggerEffect::multi_feedback(zones));
        check(multi[0] == 0x21 && (multi[1] | (multi[2] << 8)) == (1u << 4), "multi feedback marks only the zones with strength");
        const auto slope = encode_dualsense_trigger(TriggerEffect::slope(0.2f, 0.8f, 0.2f, 1.0f));
        check(slope[0] == 0x21, "slope builds on the zone feedback mode");

        DualSenseEffects report;
        report.set_trigger(TriggerSide::Right, feedback);
        report.set_trigger(TriggerSide::Left, weapon);
        check((report.bytes[0] & 0x0C) == 0x0C, "both trigger enable bits are set");
        check(report.bytes[10] == 0x21 && report.bytes[21] == 0x25, "right trigger block at 10, left at 21");
        report.set_lightbar(1, 2, 3);
        check((report.bytes[1] & 0x04) != 0 && report.bytes[44] == 1 && report.bytes[46] == 3, "lightbar color at 44..46");
        report.set_player_lights(0xFF);
        check(report.bytes[43] == 0x1F && (report.bytes[1] & 0x10) != 0, "player lights are five bits");
        report.set_mic_light(2);
        check(report.bytes[8] == 2 && (report.bytes[1] & 0x01) != 0, "mic light mode");
        check(DualSenseEffects::size == 47 && report.bytes.size() == 47, "the report is 47 bytes");
    }

    void steam_param() {
        const auto param = WM::SteamInput::encode_trigger_param(TriggerEffect::feedback(0.5f, 1.0f), TriggerEffect::off());
        check(param.size() == 120, "Steam's trigger parameter is 120 bytes");
        check(param[0] == 0x03, "both triggers are marked");
        // left command at 8: mode 1 (feedback), position 5 (zone of 0.5 * 9 = 4.5 -> 5), strength 8
        check(param[8] == 1 && param[16] == 5 && param[17] == 8, "left feedback command");
        // right command at 64: off
        check(param[64] == 0, "right command is off");
        const auto weapon = WM::SteamInput::encode_trigger_param(TriggerEffect::off(), TriggerEffect::weapon(0.3f, 0.7f, 0.5f));
        check(weapon[64] == 2 && weapon[72] == 3 && weapon[73] == 6 && weapon[74] == 4, "right weapon command");
        // Without Steam, everything is inert.
        check(!WM::SteamInput::available(), "Steam Input is not attached by default");
        check(WM::SteamInput::controllers().empty(), "no Steam controllers without Steam");
        check(!WM::SteamInput::read_digital(1, 1).active, "reading an action without Steam is inactive");
    }

    void trigger_feel() {
        using namespace WM::Gamepads;
        const TriggerEffect weapon = TriggerEffect::weapon(0.4f, 0.8f, 1.0f);
        check(near(sample_trigger_effect(weapon, 0.2f, 0.0f).resistance, 0.0f), "before a weapon trigger's start there is no resistance");
        check(near(sample_trigger_effect(weapon, 0.6f, 0.0f).resistance, 1.0f), "inside it resists");
        const TriggerSample past = sample_trigger_effect(weapon, 0.9f, 0.0f);
        check(past.past_break && near(past.resistance, 0.0f), "past the end it clicks through");
        const TriggerSample vibration = sample_trigger_effect(TriggerEffect::vibration(0.5f, 0.7f, 30.0f), 0.6f, 0.0f);
        check(near(vibration.vibration, 0.7f) && near(vibration.vibration_hz, 30.0f), "vibration reports amplitude and frequency");
        check(near(sample_trigger_effect(TriggerEffect::vibration(0.5f, 0.7f, 30.0f), 0.4f, 0.0f).vibration, 0.0f), "vibration waits for its position");
        const TriggerSample bow = sample_trigger_effect(TriggerEffect::bow(0.2f, 0.8f, 1.0f, 1.0f), 0.5f, 0.0f);
        check(near(bow.resistance, 0.5f), "a bow's resistance builds linearly");
        check(sample_trigger_effect(TriggerEffect::bow(0.2f, 0.8f, 1.0f, 1.0f), 0.9f, 0.0f).past_break, "a bow lets go at its end");
        std::array<f32, 10> zones{};
        zones[9] = 0.5f;
        check(near(sample_trigger_effect(TriggerEffect::multi_feedback(zones), 1.0f, 0.0f).resistance, 0.5f), "per-zone feedback reads the zone");
        check(near(sample_trigger_effect(TriggerEffect::slope(0.0f, 1.0f, 0.0f, 1.0f), 0.25f, 0.0f).resistance, 0.25f), "a slope rises linearly");
        check(near(sample_trigger_effect(TriggerEffect::off(), 1.0f, 0.0f).resistance, 0.0f), "an off trigger does nothing");

        // Setting an effect on a pad that is not there fails; emulation with nothing set does nothing.
        check(!set_trigger_effect(0xFFFF'FFF1u, TriggerSide::Left, TriggerEffect::feedback(0.1f, 1.0f)), "an unknown pad cannot take a trigger effect");
        update_trigger_emulation(0.016f);
    }

    void labels() {
        using namespace WM::Gamepads;
        check(button_label(DeviceKind::XboxOne, Button::South) == Label::A, "Xbox's bottom button is A");
        check(button_label(DeviceKind::Ps5, Button::South) == Label::Cross, "PlayStation's bottom button is Cross");
        check(button_label(DeviceKind::Ps5, Button::East) == Label::Circle, "PlayStation's right button is Circle");
        check(button_label(DeviceKind::SwitchPro, Button::South) == Label::B, "Nintendo's bottom button is B");
        check(button_label(DeviceKind::SwitchPro, Button::East) == Label::A, "Nintendo's right button is A");
        check(button_label(DeviceKind::SwitchPro, Button::North) == Label::X, "Nintendo's top button is X");
        check(button_name(DeviceKind::Ps5, Button::Back) == "Create", "the DualSense's back button is Create");
        check(button_name(DeviceKind::Ps4, Button::Back) == "Share", "the DualShock 4's is Share");
        check(button_name(DeviceKind::XboxOne, Button::Back) == "View", "Xbox's is View");
        check(button_name(DeviceKind::SwitchPro, Button::Start) == "+", "Nintendo's start is +");
        check(button_name(DeviceKind::Ps5, Button::LeftShoulder) == "L1", "PlayStation's shoulder is L1");
        check(button_name(DeviceKind::Ps5, Button::Misc1) == "Mute", "the DualSense's extra button is Mute");
        check(axis_name(DeviceKind::Ps5, Axis::RightTrigger) == "R2", "PlayStation's trigger is R2");
        check(axis_name(DeviceKind::SwitchPro, Axis::LeftTrigger) == "ZL", "Nintendo's trigger is ZL");
        check(family_of(DeviceKind::JoyConPair) == Family::Nintendo && family_of(DeviceKind::Ps3) == Family::PlayStation, "families group kinds");
    }

    void motion() {
        MotionFusion fusion;
        // At rest, flat: gravity along +Y. Still for a while: the gyroscope's constant offset is learned and removed.
        for (int i = 0; i < 400; ++i) {
            fusion.update({0.02f, -0.01f, 0.015f}, {0.0f, 9.81f, 0.0f}, 0.005f);
        }
        const glm::vec3 bias = fusion.gyro_bias();
        check(near(bias.x, 0.02f, 0.005f) && near(bias.y, -0.01f, 0.005f), "a still pad's gyroscope drift is learned");
        const glm::vec2 idle = fusion.aim_delta(0.005f);
        check(std::fabs(idle.x) < 1.0e-3f && std::fabs(idle.y) < 1.0e-3f, "a still pad does not aim");
        // A turn about the up axis at 1 rad/s for 0.1 s is a yaw of about 0.1 rad.
        fusion.update({0.02f, 1.0f - 0.01f, 0.015f}, {0.0f, 9.81f, 0.0f}, 0.1f);
        const glm::vec2 turn = fusion.aim_delta(0.1f);
        check(near(std::fabs(turn.x), 0.1f, 0.02f) && std::fabs(turn.y) < 0.01f, "a turn about the up axis is a yaw");
        // Tilting the pad 90 degrees onto its side and turning about gravity is still a yaw in player space.
        MotionFusion tilted;
        for (int i = 0; i < 600; ++i) {
            tilted.update({0.0f, 0.0f, 0.0f}, {9.81f, 0.0f, 0.0f}, 0.005f);
        }
        tilted.update({-1.0f, 0.0f, 0.0f}, {9.81f, 0.0f, 0.0f}, 0.1f);
        const glm::vec2 player = tilted.aim_delta(0.1f);
        check(std::fabs(player.x) > 0.05f, "player-space yaw follows gravity, not the pad's own up");
        const glm::quat orientation = tilted.orientation();
        check(near(glm::length(orientation), 1.0f, 1.0e-3f), "the orientation stays a unit quaternion");
    }

    void actions() {
        // Standard layout on an Xbox pad and a DualSense.
        ActionMap map = ActionMap::standard_layout();
        check(map.find("Move") != nullptr && map.find("Jump") != nullptr, "the standard layout defines Move and Jump");

        DeviceSnapshot xbox = pad(10);
        set_button(xbox, Button::South, true);
        set_axis(xbox, Axis::LeftX, 1.0f);
        set_axis(xbox, Axis::LeftY, -1.0f);
        std::vector<DeviceSnapshot> devices{xbox};
        map.update(devices, 0.016f);
        check(map.pressed("Jump") && map.down("Jump") && map.pressed("Confirm"), "South presses Jump and Confirm");
        check(map.last_device("Jump") == 10, "the action knows which device drove it");
        const glm::vec2 move = map.vector2("Move");
        check(near(move.x, 1.0f * std::sqrt(0.5f), 0.02f) || near(std::hypot(move.x, move.y), 1.0f, 0.02f), "a full stick gives a full vector");
        check(move.x > 0.0f && move.y > 0.0f, "stick up is forward-positive, right is positive");
        map.update(devices, 0.016f);
        check(!map.pressed("Jump") && map.down("Jump") && map.held_seconds("Jump") > 0.0f, "pressed lasts one update; holding is timed");
        set_button(devices[0], Button::South, false);
        map.update(devices, 0.016f);
        check(map.released("Jump") && !map.down("Jump"), "letting go releases it");

        // Dead zone and curve.
        set_axis(devices[0], Axis::LeftX, 0.05f);
        set_axis(devices[0], Axis::LeftY, 0.0f);
        map.update(devices, 0.016f);
        check(map.vector2("Move") == glm::vec2(0.0f), "inside the dead zone reads zero");

        // Triggers as buttons use thresholds with hysteresis.
        set_axis(devices[0], Axis::RightTrigger, 0.6f);
        map.update(devices, 0.016f);
        check(map.down("Fire"), "a trigger past 0.5 fires");
        set_axis(devices[0], Axis::RightTrigger, 0.45f);
        map.update(devices, 0.016f);
        check(map.down("Fire"), "between the thresholds it stays down");
        set_axis(devices[0], Axis::RightTrigger, 0.3f);
        map.update(devices, 0.016f);
        check(!map.down("Fire"), "below the release threshold it lets go");

        // Any layout: a flight stick with no mapping. Axis 2 is a throttle that rests at -1; button 5 fires; hat 0 up is "Boost".
        ActionMap custom;
        check(!custom.define(Action{}).has_value(), "an action needs a name");
        (void)custom.define(full_range_axis("Throttle"));
        (void)custom.define(Action::make("Trigger", Kind::Button));
        (void)custom.define(Action::make("Boost", Kind::Button));
        check(!custom.bind("Missing", {}).has_value(), "binding an unknown action fails");
        Binding throttle;
        throttle.control = Control{.kind = Control::Kind::RawAxis, .index = 2, .half = 1, .range_min = -1.0f, .range_max = 1.0f};
        (void)custom.bind("Throttle", throttle);
        (void)custom.bind("Trigger", Binding{Control{.kind = Control::Kind::RawButton, .index = 5}, {}, 1.0f});
        (void)custom.bind("Boost", Binding{Control{.kind = Control::Kind::RawHat, .index = 0, .direction = 1}, {}, 1.0f});
        DeviceSnapshot stick;
        stick.id = 77;
        stick.kind = DeviceKind::Unknown;
        stick.raw.axes = {0.0f, 0.0f, 0.5f};
        stick.raw.buttons = {0, 0, 0, 0, 0, 1};
        stick.raw.hats = {1};
        const std::vector<DeviceSnapshot> raw_devices{stick};
        custom.update(raw_devices, 0.016f);
        check(near(custom.value("Throttle"), 0.5f), "a raw axis drives an action");
        check(custom.down("Trigger") && custom.down("Boost"), "a raw button and a raw hat drive actions");

        // A pedal that rests at +1 and goes to -1 when pushed: the range flips so pushed reads 1.
        ActionMap pedal;
        (void)pedal.define(full_range_axis("Brake"));
        (void)pedal.bind("Brake", Binding{Control{.kind = Control::Kind::RawAxis, .index = 0, .half = 1, .range_min = 1.0f, .range_max = -1.0f}, {}, 1.0f});
        DeviceSnapshot pedals;
        pedals.id = 5;
        pedals.raw.axes = {1.0f};
        const std::vector<DeviceSnapshot> rest{pedals};
        pedal.update(rest, 0.016f);
        check(near(pedal.value("Brake"), 0.0f), "a resting pedal reads zero");
        pedals.raw.axes = {-1.0f};
        const std::vector<DeviceSnapshot> pushed{pedals};
        pedal.update(pushed, 0.016f);
        check(near(pedal.value("Brake"), 1.0f), "a pushed pedal reads one");

        // Filters: a binding for one device ignores another.
        ActionMap filtered;
        (void)filtered.define(Action::make("P1Jump", Kind::Button));
        (void)filtered.bind("P1Jump", Binding{button_control(Button::South), DeviceFilter{.device = 10}, 1.0f});
        DeviceSnapshot other = pad(11);
        set_button(other, Button::South, true);
        const std::vector<DeviceSnapshot> only_other{other};
        filtered.update(only_other, 0.016f);
        check(!filtered.down("P1Jump"), "a binding limited to device 10 ignores device 11");
        DeviceSnapshot target = pad(10);
        set_button(target, Button::South, true);
        const std::vector<DeviceSnapshot> both{other, target};
        filtered.update(both, 0.016f);
        check(filtered.down("P1Jump"), "and hears device 10");

        // Rebinding: capture the first control that moves.
        ActionMap rebind;
        rebind.begin_capture();
        check(rebind.capturing(), "capture is on");
        DeviceSnapshot quiet = pad(10, DeviceKind::Ps5);
        std::vector<DeviceSnapshot> frame{quiet};
        check(!rebind.poll_capture(frame).has_value(), "the first poll only records where everything rests");
        check(!rebind.poll_capture(frame).has_value(), "nothing moved, nothing captured");
        set_button(frame[0], Button::West, true);
        const auto captured = rebind.poll_capture(frame);
        check(captured && captured->control.kind == Control::Kind::Button && captured->control.index == static_cast<u32>(Button::West) &&
                  captured->device == 10,
              "a pressed button is captured");
        check(!rebind.capturing(), "capturing ends with the capture");
        check(captured && ActionMap::describe(captured->control, captured->device_kind) == "Square", "and is described as the pad prints it");

        rebind.begin_capture();
        DeviceSnapshot wheel;
        wheel.id = 3;
        wheel.raw.axes = {0.0f, 1.0f};
        std::vector<DeviceSnapshot> wheel_frame{wheel};
        (void)rebind.poll_capture(wheel_frame);
        wheel_frame[0].raw.axes[1] = -1.0f;
        const auto pedal_capture = rebind.poll_capture(wheel_frame);
        check(pedal_capture && pedal_capture->control.kind == Control::Kind::RawAxis && pedal_capture->control.index == 1 &&
                  pedal_capture->control.range_min == 1.0f && pedal_capture->control.half == 1,
              "a raw axis that rests at one end is captured with a range from there");

        // Saving.
        ActionMap saved = ActionMap::standard_layout();
        (void)saved.bind("Jump", Binding{Control{.kind = Control::Kind::RawButton, .index = 9}, DeviceFilter{.device = 4}, 1.0f});
        const std::string text = saved.to_text();
        ActionMap loaded;
        check(loaded.from_text(text) == 0, "what was saved loads without a bad line");
        check(loaded.actions().size() == saved.actions().size(), "every action comes back");
        const Action *jump = loaded.find("Jump");
        check(jump != nullptr && jump->bindings.size() == 2 && jump->bindings[1].filter.device == 4 && jump->bindings[1].control.index == 9,
              "bindings come back with their filters");
        check(loaded.from_text("bind|Nope|b|button|0|0|0|0|-1|1|0|0|1\ngarbage line\n") == 2, "bad lines are counted and skipped");
        check(loaded.to_text() == text, "saving again gives the same text");
    }

    void identity() {
        using namespace WM::Gamepads;
        const Identity dualsense = identify(0x054c, 0x0ce6, "DualSense Wireless Controller", DeviceKind::Ps5);
        check(dualsense.glyphs == GlyphSet::PlayStation5 && dualsense.brand == Brand::Sony && dualsense.confidence == Confidence::Exact &&
                  dualsense.layout == FaceLayout::PlayStation && !dualsense.emulates && dualsense.model == "DualSense",
              "a DualSense is exactly that");
        check(dualsense.brand_name == "Sony" && !dualsense.reason.empty(), "and says why");
        const Identity series = identify(0x045e, 0x0b12, "Xbox Wireless Controller", DeviceKind::XboxOne);
        check(series.glyphs == GlyphSet::XboxSeries && series.confidence == Confidence::Exact && series.layout == FaceLayout::Xbox, "a Series pad gets Series glyphs");
        // An 8BitDo that reports as a Switch Pro: its brand is 8BitDo, its glyphs are Nintendo's.
        const Identity eightbitdo = identify(0x2dc8, 0x3106, "8BitDo Pro 2", DeviceKind::SwitchPro);
        check(eightbitdo.brand == Brand::EightBitDo && eightbitdo.glyphs == GlyphSet::SwitchPro && eightbitdo.emulates && eightbitdo.layout == FaceLayout::Nintendo,
              "an 8BitDo in Switch mode is an 8BitDo with Nintendo glyphs");
        // A Logitech F310 reports as a plain pad: its glyphs are the Xbox layout, its brand is Logitech.
        const Identity logitech = identify(0x046d, 0xc21d, "Logitech Gamepad F310", DeviceKind::Standard);
        check(logitech.brand == Brand::Logitech && logitech.glyphs == GlyphSet::Generic && logitech.layout == FaceLayout::Xbox && logitech.confidence == Confidence::Vendor,
              "a Logitech pad is Logitech with generic (Xbox-layout) glyphs");
        const Identity named = identify(0x1234, 0x5678, "Cool PS4 DualShock 4 clone", DeviceKind::Unknown);
        check(named.glyphs == GlyphSet::PlayStation4 && named.confidence == Confidence::Name && named.brand == Brand::Sony, "the name alone can say PlayStation 4");
        const Identity mystery = identify(0, 0, "mystery pad", DeviceKind::Unknown);
        check(mystery.glyphs == GlyphSet::Generic && mystery.confidence == Confidence::Guess && mystery.brand == Brand::Unknown, "nothing known is a guess");
        const Identity series_by_name = identify(0x045e, 0x9999, "Xbox Series X|S Controller", DeviceKind::XboxOne);
        check(series_by_name.glyphs == GlyphSet::XboxSeries, "the name upgrades an Xbox One kind to Series glyphs");
        check(identify(0xFFFF'FFF0u).brand == Brand::Unknown, "an unknown pad has an unknown brand");

        check(glyph_id(GlyphSet::PlayStation5, Button::South) == "playstation_5/cross", "PlayStation 5 south glyph");
        check(glyph_id(GlyphSet::XboxSeries, Button::South) == "xbox_series/a", "Xbox south glyph");
        check(glyph_id(GlyphSet::SwitchPro, Button::South) == "switch_pro/b", "Switch south glyph is B");
        check(glyph_id(GlyphSet::Xbox360, Button::Back) == "xbox_360/back", "Xbox 360 back glyph");
        check(glyph_id(GlyphSet::SteamDeck, Button::RightPaddle1) == "steam_deck/r4", "Steam Deck grip glyph");
        check(glyph_id(GlyphSet::PlayStation5, Axis::LeftTrigger) == "playstation_5/l2", "PlayStation trigger glyph");
        check(glyph_id(GlyphSet::Generic, Button::East) == "generic/b", "generic glyphs follow the Xbox layout");
        check(glyph_set_name(GlyphSet::JoyCon) == "joycon" && layout_of(GlyphSet::GameCube) == FaceLayout::Nintendo, "set names and layouts");
    }

    GestureFinger finger(u64 id, f32 x, f32 y, bool down, bool pressed = false, bool released = false) {
        return GestureFinger{id, x, y, down, pressed, released, false};
    }

    std::vector<Gesture> step(TouchGestureRecognizer &recognizer, std::vector<GestureFinger> fingers, f32 dt) {
        std::vector<Gesture> out;
        recognizer.update(fingers, dt, out);
        return out;
    }

    bool has(const std::vector<Gesture> &gestures, GestureKind kind) {
        for (const Gesture &g : gestures) {
            if (g.kind == kind) {
                return true;
            }
        }
        return false;
    }

    void gestures() {
        {
            TouchGestureRecognizer r;
            (void)step(r, {finger(1, 100, 100, true, true)}, 0.016f);
            const auto tap = step(r, {finger(1, 101, 100, false, false, true)}, 0.05f);
            check(has(tap, GestureKind::Tap) && tap[0].taps == 1, "a quick touch is a tap");
            (void)step(r, {finger(2, 102, 101, true, true)}, 0.1f);
            const auto again = step(r, {finger(2, 102, 101, false, false, true)}, 0.05f);
            check(has(again, GestureKind::Tap) && again[0].taps == 2, "a second tap soon after is a double tap");
        }
        {
            TouchGestureRecognizer r;
            (void)step(r, {finger(1, 50, 50, true, true)}, 0.016f);
            int presses = 0;
            for (int i = 0; i < 8; ++i) {
                presses += has(step(r, {finger(1, 50, 50, true)}, 0.1f), GestureKind::LongPress) ? 1 : 0;
            }
            check(presses == 1, "holding still sends one long press");
            const auto release = step(r, {finger(1, 50, 50, false, false, true)}, 0.016f);
            check(!has(release, GestureKind::Tap), "a long press is not also a tap");
        }
        {
            TouchGestureRecognizer r;
            (void)step(r, {finger(1, 100, 100, true, true)}, 0.016f);
            bool began = false;
            bool panned = false;
            f32 x = 100.0f;
            for (int i = 0; i < 6; ++i) {
                x += 30.0f;
                const auto g = step(r, {finger(1, x, 100, true)}, 0.016f);
                began = began || has(g, GestureKind::PanBegin);
                panned = panned || has(g, GestureKind::Pan);
            }
            check(began && panned, "dragging begins and continues a pan");
            const auto end = step(r, {finger(1, x, 100, false, false, true)}, 0.016f);
            check(has(end, GestureKind::PanEnd) && has(end, GestureKind::Swipe), "a fast drag ends in a swipe");
            for (const Gesture &g : end) {
                if (g.kind == GestureKind::Swipe) {
                    check(g.vx > 700.0f, "the swipe goes right at speed");
                }
            }
        }
        {
            TouchGestureRecognizer r;
            (void)step(r, {finger(1, 100, 100, true, true), finger(2, 200, 100, true, true)}, 0.016f);
            const auto grow = step(r, {finger(1, 100, 100, true), finger(2, 300, 100, true)}, 0.016f);
            bool pinched = false;
            for (const Gesture &g : grow) {
                if (g.kind == GestureKind::Pinch) {
                    pinched = near(g.scale, 2.0f, 0.01f) && near(g.x, 200.0f, 0.1f);
                }
            }
            check(pinched, "two fingers moving apart pinch out around their middle");
        }
        {
            TouchGestureRecognizer r;
            (void)step(r, {finger(1, 100, 100, true, true), finger(2, 200, 100, true, true)}, 0.016f);
            const auto turn = step(r, {finger(1, 100, 100, true), finger(2, 100 + 100 * std::cos(0.5f), 100 + 100 * std::sin(0.5f), true)}, 0.016f);
            bool rotated = false;
            for (const Gesture &g : turn) {
                if (g.kind == GestureKind::Rotate) {
                    rotated = near(g.rotation, 0.5f, 0.01f);
                }
            }
            check(rotated, "two fingers turning rotate by the angle");
        }
        {
            TouchGestureRecognizer r;
            (void)step(r, {finger(1, 100, 100, true, true), finger(2, 160, 100, true, true)}, 0.016f);
            const auto lift = step(r, {finger(1, 100, 100, false, false, true), finger(2, 160, 100, false, false, true)}, 0.05f);
            check(has(lift, GestureKind::TwoFingerTap), "two fingers tapping together is a two-finger tap");
        }
        {
            // A cancelled touch (a palm) is not a tap.
            TouchGestureRecognizer r;
            (void)step(r, {finger(1, 10, 10, true, true)}, 0.016f);
            GestureFinger gone = finger(1, 10, 10, false, false, true);
            gone.cancelled = true;
            check(!has(step(r, {gone}, 0.05f), GestureKind::Tap), "a cancelled touch is not a tap");
        }
    }

    void game_input() {
        using namespace WM::Gamepads;
        // GameInput pad ids live above SDL's, so the two never collide.
        check(GameInputBackend::owns(GameInputBackend::kIdBase) && GameInputBackend::owns(0xFFFF'FFF0u) && !GameInputBackend::owns(7),
              "ids from kIdBase up belong to GameInput");
#if !defined(_WIN32)
        check(!GameInputBackend::start() && !GameInputBackend::available() && GameInputBackend::api_version() == 0, "there is no GameInput off Windows");
#endif
        // A GameInput id that is not connected is an unknown pad everywhere, not a crash.
        const u32 missing = GameInputBackend::kIdBase + 12345;
        check(!state(missing).has_value() && !raw_state(missing).has_value(), "a missing GameInput pad has no state");
        check(!rumble(missing, 1.0f, 1.0f, 10) && !rumble_triggers(missing, 1.0f, 1.0f, 10) && !sensor(missing, SensorKind::Gyroscope), "or motors or sensors");
        check(!capabilities(missing).has_value() && !set_trigger_effect(missing, TriggerSide::Left, TriggerEffect::feedback(0.5f, 1.0f)).has_value(),
              "or capabilities or trigger effects");
        check(button_label(missing, Button::South) == Label::Unknown, "or a label");
        check(GameInputBackend::devices().empty() || GameInputBackend::available(), "devices only exist while the service runs");
        // Everything GameInput adds is inert for a pad that is not there (and off Windows).
        check(!GameInputBackend::battery(missing).has_value(), "no battery for a missing pad");
        check(!set_lighting(missing, 0x10, 1, 2, 3).has_value() && !reset_lighting(missing).has_value() && !lighting_groups(missing).has_value(),
              "no lighting for a missing pad");
        check(!play_haptic(missing, HapticMotor::All, 1.0f, 60.0f, 20).has_value(), "no haptics for a missing pad");
        stop_haptics(missing);
        check(!touchpad(missing, 0).has_value(), "no touchpad for a missing pad");
        check(WM::InputDevices::raw_keyboard_keys(GameInputBackend::kIdBase).empty() && !WM::InputDevices::raw_mouse_sample(GameInputBackend::kIdBase).has_value(),
              "no raw keyboard or mouse readings for a device that is not there");
#if !defined(_WIN32)
        check(GameInputBackend::keyboards().empty() && GameInputBackend::mice().empty() && GameInputBackend::touch_devices().empty() &&
                  GameInputBackend::controllers().empty() && GameInputBackend::haptic_locations(missing).empty(),
              "no GameInput keyboards, mice, touch devices, controllers or haptic motors off Windows");
#endif
    }

    void modifiers() {
        using WM::KeyModifiers;
        const auto bit = [](KeyModifiers m) { return static_cast<u32>(m); };
        // The providers' own bits become the engine's.
        const u32 sdl = WM::key_modifiers_from_sdl(0x0001 | 0x0080 | 0x2000 | 0x1000); // left shift, right ctrl, caps lock, num lock
        const auto on = [&](KeyModifiers m) { return (sdl & bit(m)) != 0; };
        check(on(KeyModifiers::Shift) && on(KeyModifiers::ShiftLeft) && !on(KeyModifiers::ShiftRight), "SDL's left Shift is Shift and ShiftLeft");
        check(on(KeyModifiers::Control) && on(KeyModifiers::ControlRight) && !on(KeyModifiers::ControlLeft), "and its right Ctrl is Control and ControlRight");
        check(on(KeyModifiers::CapsLock) && on(KeyModifiers::NumLock) && !on(KeyModifiers::ScrollLock), "and the locks come through");
        check(WM::key_modifiers_from_sdl(0x4000) == bit(KeyModifiers::AltGr) && WM::key_modifiers_from_sdl(0x8000) == bit(KeyModifiers::ScrollLock), "AltGr and Scroll Lock");
        check(WM::key_modifiers_from_glfw(0x01 | 0x08 | 0x10) == (bit(KeyModifiers::Shift) | bit(KeyModifiers::Super) | bit(KeyModifiers::CapsLock)),
              "GLFW's bits are the generic ones");
        check(WM::key_modifiers_from_sdl(0) == 0, "no modifiers is zero");

        // A key event carries its own modifiers.
        const u32 ctrl_shift = bit(KeyModifiers::Control) | bit(KeyModifiers::Shift) | bit(KeyModifiers::CapsLock);
        KeyboardEvent event{.modifiers = ctrl_shift, .key_code = KeyboardKey::S, .action = ButtonAction::Pressed};
        check(event.control() && event.shift() && !event.alt() && !event.super_key() && event.caps_lock() && !event.num_lock(), "a key event says which modifiers it was made with");

        InputState input;
        input.begin_tick();
        check(!input.caps_lock() && !input.num_lock() && input.modifiers() == KeyModifiers::None, "nothing is on at the start");
        input.apply(event);
        check(input.key_events().size() == 1 && input.key_events()[0].control() && input.key_events()[0].shift() && input.key_events()[0].pressed &&
                  input.key_events()[0].key_code == KeyboardKey::S,
              "the tick records the event with its modifiers");
        check(input.control() && input.shift() && input.caps_lock(), "the state follows the event");

        // The lock is on whether or not any key is held: the next key event, with Caps Lock still on, keeps it.
        input.begin_tick();
        check(input.key_events().empty(), "key events last one tick");
        check(input.caps_lock(), "Caps Lock stays on between key events, with no key down");
        KeyboardEvent plain{.modifiers = bit(KeyModifiers::CapsLock) | bit(KeyModifiers::NumLock), .key_code = KeyboardKey::A, .action = ButtonAction::Pressed};
        input.apply(plain);
        check(input.caps_lock() && input.num_lock() && !input.shift() && !input.control(), "both locks on, no modifier held");

        // Turning the lock off is the next event's news.
        KeyboardEvent off{.modifiers = 0, .key_code = KeyboardKey::B, .action = ButtonAction::Pressed};
        input.apply(off);
        check(!input.caps_lock() && !input.num_lock(), "and off again");

        // A modifier key seen held counts even when the event did not say so.
        KeyboardEvent shift_down{.modifiers = 0, .key_code = KeyboardKey::LeftShift, .action = ButtonAction::Pressed};
        input.apply(shift_down);
        check(input.shift() && input.has_modifier(KeyModifiers::ShiftLeft) && !input.has_modifier(KeyModifiers::ShiftRight), "a held Shift key is Shift and its side");
    }

    void last_input() {
        InputState input;
        check(input.last_input().kind == InputState::InputKind::None, "nothing used yet");

        // A real keyboard.
        input.begin_tick();
        input.apply(KeyboardEvent{.key = 'a', .key_code = KeyboardKey::A, .action = ButtonAction::Pressed, .source = WindowManager::WindowEventSource{3, WindowManager::EventOrigin::Hardware}});
        check(input.last_input().kind == InputState::InputKind::Keyboard && input.last_input().device == 3 && input.last_keyboard() == 3 && input.last_input_changed(),
              "a key press makes the keyboard the last input");
        const u64 serial = input.last_input().serial;

        // A mouse event the system made from a touch counts as touch, and says so.
        input.begin_tick();
        check(!input.last_input_changed(), "the change lasts one tick");
        input.apply(MouseMoveEvent{.mouse = WindowManager::WindowMouseMoveEvent{10, 10, 1, 1, 0}, .source = WindowManager::WindowEventSource{0, WindowManager::EventOrigin::Touch}});
        check(input.mouse_from_touch() && input.last_input().kind == InputState::InputKind::Touch, "a touch-made mouse event is touch, not mouse");
        check(input.last_input().serial > serial, "the serial moves on");

        // A real mouse.
        input.begin_tick();
        check(input.mouse_origin() == WindowManager::EventOrigin::Hardware, "the origin resets each tick");
        input.apply(MouseMoveEvent{.mouse = WindowManager::WindowMouseMoveEvent{20, 20, 1, 1, 0}, .source = WindowManager::WindowEventSource{5, WindowManager::EventOrigin::Hardware}});
        check(input.last_input().kind == InputState::InputKind::Mouse && input.last_mouse() == 5 && !input.mouse_from_touch(), "a real mouse is a mouse");

        // A touchscreen finger gestures; a trackpad finger does not.
        input.begin_tick();
        input.apply(TouchEvent{.kind = WindowManager::WindowEventKind::TouchDown,
                               .touch = WindowManager::WindowTouchEvent{1, 1, 50, 50, 0, 0, 0.5f, WindowManager::TouchSurface::TrackpadAbsolute}});
        input.update_gestures();
        check(input.touches().size() == 1 && input.touches()[0].surface == WindowManager::TouchSurface::TrackpadAbsolute, "touches keep the surface they are on");
        input.begin_tick();
        input.apply(TouchEvent{.kind = WindowManager::WindowEventKind::TouchUp,
                               .touch = WindowManager::WindowTouchEvent{1, 1, 50, 50, 0, 0, 0.5f, WindowManager::TouchSurface::TrackpadAbsolute}});
        input.update_gestures();
        check(input.gestures().empty(), "a trackpad finger makes no gesture on the window");
        check(input.last_input().kind != InputState::InputKind::Touch, "and does not make touch the last input");

        // Hardware questions are answered without a window.
        const auto inventory = WM::InputDevices::query();
        check(inventory.windowing_ready || inventory.keyboards.empty(), "without windowing the inventory lists no keyboards, and still answers");
        check(!WM::InputDevices::scheme_name(inventory.scheme).empty(), "the scheme has a name");
    }

} // namespace

int main() {
    identity();
    modifiers();
    game_input();
    gestures();
    last_input();
    encoders();
    steam_param();
    trigger_feel();
    labels();
    motion();
    actions();
    if (failures == 0) {
        Foundation::log_info("GamepadFeaturesTest: passed.");
    }
    return failures == 0 ? 0 : 1;
}
