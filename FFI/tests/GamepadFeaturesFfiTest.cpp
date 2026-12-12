/// The modern controller features through the C ABI, with no hardware: trigger effect structs and their software feel, button labels and names
/// per pad family, bindings, input action maps (define, bind, save, load), and the errors a missing pad or a missing Steam give.

#include <cmath>
#include <cstring>
#include <string>

#include <FFI/Sturdy.h>
#include <Foundation/Foundation.hpp>

namespace {

    int failures = 0;

    void check(bool condition, const char *description) {
        if (!condition) {
            SFT::Foundation::log_error("GamepadFeaturesFfiTest: {}", description);
            ++failures;
        }
    }

    std::string text_of(SturdyResult (*fn)(SturdyGamepadKind, SturdyGamepadButton, char *, size_t, size_t *), SturdyGamepadKind kind, SturdyGamepadButton button) {
        char buffer[64] = {};
        size_t length = 0;
        check(fn(kind, button, buffer, sizeof(buffer), &length) == STURDY_OK, "a button name is produced");
        // `length` is the size including the null terminator (the ABI's string convention), so read the terminated string rather than `length` bytes.
        return std::string{buffer};
    }

} // namespace

int main() {
    // -- Trigger effects --
    SturdyGamepadTriggerEffect weapon;
    sturdy_gamepad_trigger_effect_init(&weapon);
    check(weapon.struct_size == sizeof(SturdyGamepadTriggerEffect) && weapon.kind == STURDY_GAMEPAD_TRIGGER_EFFECT_OFF, "init sets the size and an off effect");
    weapon.kind = STURDY_GAMEPAD_TRIGGER_EFFECT_WEAPON;
    weapon.position = 0.4f;
    weapon.end_position = 0.8f;
    weapon.strength = 1.0f;
    SturdyGamepadTriggerSample sample{};
    check(sturdy_gamepad_trigger_sample(&weapon, 0.6f, 0.0f, &sample) == STURDY_OK && std::fabs(sample.resistance - 1.0f) < 1.0e-3f && !sample.past_break,
          "a weapon trigger resists inside its zone");
    check(sturdy_gamepad_trigger_sample(&weapon, 0.9f, 0.0f, &sample) == STURDY_OK && sample.past_break, "and clicks through past it");
    check(sturdy_gamepad_trigger_sample(nullptr, 0.5f, 0.0f, &sample) == STURDY_ERROR_INVALID_ARGUMENT, "no effect is rejected");
    SturdyGamepadTriggerEffect unsized = weapon;
    unsized.struct_size = 0;
    check(sturdy_gamepad_trigger_sample(&unsized, 0.5f, 0.0f, &sample) == STURDY_ERROR_INVALID_ARGUMENT, "an effect without its size is rejected");
    SturdyGamepadTriggerOutcome outcome{};
    check(sturdy_gamepad_set_trigger_effect(0xFFFFFFF1u, STURDY_GAMEPAD_TRIGGER_LEFT, &weapon, &outcome) != STURDY_OK,
          "an unknown pad cannot take a trigger effect");

    // -- Pads that are not there --
    SturdyGamepadCapabilities caps{};
    caps.struct_size = sizeof(caps);
    check(sturdy_gamepad_capabilities(0xFFFFFFF1u, &caps) != STURDY_OK, "an unknown pad has no capabilities");
    check(sturdy_gamepad_set_lightbar(0xFFFFFFF1u, 1, 2, 3) != STURDY_OK, "an unknown pad has no lightbar");
    uint32_t fingers = 0;
    check(sturdy_gamepad_touchpad(0xFFFFFFF1u, 0, nullptr, 0, &fingers) != STURDY_OK, "an unknown pad has no touchpad");

    // -- Labels and names --
    SturdyGamepadLabel label{};
    check(sturdy_gamepad_button_label(STURDY_GAMEPAD_KIND_PS5, STURDY_GAMEPAD_BUTTON_SOUTH, &label) == STURDY_OK && label == STURDY_GAMEPAD_LABEL_CROSS,
          "a DualSense's bottom button is Cross");
    check(sturdy_gamepad_button_label(STURDY_GAMEPAD_KIND_SWITCH_PRO, STURDY_GAMEPAD_BUTTON_SOUTH, &label) == STURDY_OK && label == STURDY_GAMEPAD_LABEL_B,
          "a Switch Pro's bottom button is B");
    check(sturdy_gamepad_button_label(STURDY_GAMEPAD_KIND_XBOX_ONE, STURDY_GAMEPAD_BUTTON_SOUTH, &label) == STURDY_OK && label == STURDY_GAMEPAD_LABEL_A,
          "an Xbox pad's is A");
    check(text_of(sturdy_gamepad_button_name, STURDY_GAMEPAD_KIND_PS5, STURDY_GAMEPAD_BUTTON_LEFT_SHOULDER) == "L1", "the DualSense shoulder is L1");
    check(text_of(sturdy_gamepad_button_name, STURDY_GAMEPAD_KIND_XBOX_ONE, STURDY_GAMEPAD_BUTTON_BACK) == "View", "the Xbox back button is View");
    check(sturdy_gamepad_button_label(static_cast<SturdyGamepadKind>(99), STURDY_GAMEPAD_BUTTON_SOUTH, &label) == STURDY_ERROR_INVALID_ARGUMENT,
          "an unknown pad kind is rejected");

    // -- Which controller it is --
    SturdyGamepadIdentity identity{};
    check(sturdy_gamepad_identify(0x054c, 0x0ce6, "DualSense Wireless Controller", STURDY_GAMEPAD_KIND_PS5, &identity) == STURDY_OK &&
              identity.glyphs == STURDY_GLYPH_SET_PLAYSTATION_5 && identity.brand == STURDY_CONTROLLER_BRAND_SONY &&
              identity.confidence == STURDY_IDENTITY_CONFIDENCE_EXACT && std::string{identity.model} == "DualSense" && identity.layout == STURDY_FACE_LAYOUT_PLAYSTATION,
          "a DualSense is identified exactly");
    check(sturdy_gamepad_identify(0x2dc8, 0x3106, "8BitDo Pro 2", STURDY_GAMEPAD_KIND_SWITCH_PRO, &identity) == STURDY_OK &&
              identity.brand == STURDY_CONTROLLER_BRAND_EIGHT_BIT_DO && identity.glyphs == STURDY_GLYPH_SET_SWITCH_PRO && identity.emulates != STURDY_FALSE,
          "an 8BitDo in Switch mode is an 8BitDo with Nintendo glyphs");
    check(sturdy_gamepad_identify(0, 0, nullptr, STURDY_GAMEPAD_KIND_UNKNOWN, &identity) == STURDY_OK && identity.glyphs == STURDY_GLYPH_SET_GENERIC &&
              identity.confidence == STURDY_IDENTITY_CONFIDENCE_GUESS,
          "a pad nobody knows is a guess");
    check(sturdy_gamepad_identity(0xFFFFFFF1u, &identity) != STURDY_OK, "an unknown pad has no identity");
    char glyph[96] = {};
    size_t glyph_length = 0;
    check(sturdy_gamepad_glyph_button_id(STURDY_GLYPH_SET_PLAYSTATION_5, STURDY_GAMEPAD_BUTTON_SOUTH, glyph, sizeof(glyph), &glyph_length) == STURDY_OK &&
              std::string{glyph} == "playstation_5/cross" && glyph_length == std::string{"playstation_5/cross"}.size() + 1,
          "the glyph id of a PlayStation south button");
    check(sturdy_gamepad_glyph_button_id(STURDY_GLYPH_SET_SWITCH_PRO, STURDY_GAMEPAD_BUTTON_SOUTH, glyph, sizeof(glyph), &glyph_length) == STURDY_OK &&
              std::string{glyph} == "switch_pro/b",
          "and of a Switch south button");
    check(sturdy_gamepad_glyph_axis_id(STURDY_GLYPH_SET_XBOX_SERIES, STURDY_GAMEPAD_AXIS_RIGHT_TRIGGER, glyph, sizeof(glyph), &glyph_length) == STURDY_OK &&
              std::string{glyph} == "xbox_series/rt",
          "and an Xbox trigger");
    check(sturdy_gamepad_glyph_button_id(static_cast<SturdyGlyphSet>(99), STURDY_GAMEPAD_BUTTON_SOUTH, glyph, sizeof(glyph), &glyph_length) ==
              STURDY_ERROR_INVALID_ARGUMENT,
          "an unknown glyph set is rejected");

    // -- Hardware questions, with or without a window provider --
    SturdyInputHardware hardware{};
    hardware.struct_size = sizeof(hardware);
    check(sturdy_input_hardware_query(&hardware) == STURDY_OK, "the hardware inventory answers");
    SturdyInputKeyboardInfo keyboard{};
    check(sturdy_input_keyboard_get(hardware.keyboard_count, &keyboard) == STURDY_ERROR_OUT_OF_RANGE, "one past the last keyboard is out of range");
    char key[64] = {};
    size_t key_length = 0;
    check(sturdy_input_physical_key_name(4, key, sizeof(key), &key_length) == STURDY_OK, "a physical key has a name");

    SturdyGestureConfig gestures;
    sturdy_gesture_config_init(&gestures);
    check(gestures.struct_size == sizeof(SturdyGestureConfig) && gestures.long_press_seconds > 0.0f && gestures.swipe_min_speed > 0.0f, "gesture config defaults");
    check(sturdy_input_set_gesture_config(SturdyEngine{}, &gestures) != STURDY_OK, "gesture config needs an engine");

    // -- Keyboard modifiers and locks --
    check(STURDY_KEY_MOD_SHIFT == 1 && STURDY_KEY_MOD_CAPS_LOCK == 16 && STURDY_KEY_MOD_NUM_LOCK == 32 && STURDY_KEY_MOD_SCROLL_LOCK == (1 << 15),
          "the modifier bits are the engine's");
    uint32_t live_modifiers = 0;
    const SturdyResult live = sturdy_input_current_modifiers(&live_modifiers);
    check(live == STURDY_OK || live == STURDY_ERROR_NOT_AVAILABLE, "the live modifier state is answered, or not available without a window system");
    SturdyKeyEvent key_event{};
    check(sturdy_input_key_event_get(SturdyEngine{}, 0, &key_event) != STURDY_OK, "key events need an engine");

    // -- Windows GameInput --
    SturdyGameInputStatus game_input{};
    game_input.struct_size = sizeof(game_input);
    check(sturdy_gamepad_game_input_status(&game_input) == STURDY_OK, "the GameInput status answers");
#if !defined(_WIN32)
    check(game_input.built == STURDY_FALSE && game_input.running == STURDY_FALSE && game_input.api_version == 0 && game_input.pad_count == 0,
          "there is no GameInput off Windows");
#endif
    check(sturdy_gamepad_capabilities(0x80000000u + 99u, &caps) != STURDY_OK, "a GameInput pad that is not there has no capabilities");
    uint32_t groups = 0;
    check(sturdy_gamepad_lighting_groups(0x80000000u + 99u, &groups) != STURDY_OK, "or lighting groups");
    check(sturdy_gamepad_set_lighting(0x80000000u + 99u, 0x10u, 1, 2, 3) != STURDY_OK && sturdy_gamepad_reset_lighting(0x80000000u + 99u) != STURDY_OK,
          "or lights to set");
    SturdyGamepadHapticOutcome haptic{};
    check(sturdy_gamepad_play_haptic(0x80000000u + 99u, STURDY_GAMEPAD_HAPTIC_ALL, 1.0f, 60.0f, 20, &haptic) != STURDY_OK, "or haptics to play");
    check(sturdy_gamepad_play_haptic(1, static_cast<SturdyGamepadHapticMotor>(99), 1.0f, 60.0f, 20, &haptic) == STURDY_ERROR_INVALID_ARGUMENT,
          "an unknown haptic motor is rejected");
    check(sturdy_gamepad_stop_haptics(0x80000000u + 99u) == STURDY_OK, "stopping haptics on a missing pad is harmless");
    SturdyGamepadDeviceClass device_class{};
    check(sturdy_gamepad_device_class(0x80000000u + 99u, &device_class) != STURDY_OK, "a missing device has no class");
    uint32_t raw_count = 99;
    check(sturdy_input_raw_keyboard_keys(0x80000000u + 99u, nullptr, 0, &raw_count) == STURDY_OK && raw_count == 0, "a missing keyboard has no keys down");
    SturdyRawMouseSample raw_mouse{};
    check(sturdy_input_raw_mouse_sample(0x80000000u + 99u, &raw_mouse) == STURDY_ERROR_NOT_AVAILABLE, "a missing mouse has no raw sample");

    // -- Steam Input is inert without Steam --
    uint32_t count = 0;
    check(sturdy_steam_input_controller_count(&count) == STURDY_ERROR_NOT_AVAILABLE, "Steam Input is not available here");
    uint64_t handle = 0;
    check(sturdy_steam_input_action_set("InGame", &handle) == STURDY_ERROR_NOT_AVAILABLE, "no action sets without Steam");

    // -- Input actions --
    SturdyInputActionMap map{};
    check(sturdy_input_action_map_create(&map) == STURDY_OK && map.token != 0, "an action map is created");
    check(sturdy_input_action_map_define(map, "Jump", STURDY_INPUT_ACTION_BUTTON, 0.12f, 0.98f, 1.0f, 0.5f, 0.4f) == STURDY_OK, "an action is defined");
    check(sturdy_input_action_map_define(map, "Steer", STURDY_INPUT_ACTION_AXIS_1D, 0.0f, 1.0f, 1.0f, 0.5f, 0.4f) == STURDY_OK, "an axis action is defined");
    SturdyInputBinding binding;
    sturdy_input_binding_init(&binding);
    check(binding.struct_size == sizeof(SturdyInputBinding) && binding.scale == 1.0f, "a binding starts with its size and unit scale");
    binding.control_kind = STURDY_INPUT_CONTROL_BUTTON;
    binding.index = STURDY_GAMEPAD_BUTTON_SOUTH;
    check(sturdy_input_action_map_bind(map, "Jump", &binding) == STURDY_OK, "a button binds");
    check(sturdy_input_action_map_bind(map, "Missing", &binding) == STURDY_ERROR_INVALID_ARGUMENT, "an unknown action does not bind");
    SturdyInputBinding wheel;
    sturdy_input_binding_init(&wheel);
    wheel.control_kind = STURDY_INPUT_CONTROL_RAW_AXIS;
    wheel.index = 0;
    wheel.device = 12;
    check(sturdy_input_action_map_bind(map, "Steer", &wheel) == STURDY_OK, "a raw axis of a wheel binds");

    char name[64] = {};
    size_t length = 0;
    check(sturdy_input_binding_describe(&binding, STURDY_GAMEPAD_KIND_PS5, name, sizeof(name), &length) == STURDY_OK && std::string{name} == "Cross",
          "a binding is described as the pad prints it");
    check(sturdy_input_binding_describe(&wheel, STURDY_GAMEPAD_KIND_UNKNOWN, name, sizeof(name), &length) == STURDY_OK && std::string{name} == "Axis 0",
          "a raw axis is described by its number");

    SturdyInputActionState state{};
    check(sturdy_input_action_map_state(map, "Jump", &state) == STURDY_OK && !state.down, "an action starts released");
    check(sturdy_input_action_map_state(map, "Missing", &state) == STURDY_ERROR_INVALID_ARGUMENT, "an unknown action has no state");

    size_t needed = 0;
    check(sturdy_input_action_map_save(map, nullptr, 0, &needed) == STURDY_ERROR_BUFFER_TOO_SMALL || needed > 0, "the saved size is reported");
    std::string saved(needed + 1, '\0');
    check(sturdy_input_action_map_save(map, saved.data(), saved.size(), &needed) == STURDY_OK, "the map saves");
    saved.resize(needed);

    SturdyInputActionMap loaded{};
    check(sturdy_input_action_map_create(&loaded) == STURDY_OK, "a second map is created");
    uint32_t bad = 99;
    check(sturdy_input_action_map_load(loaded, saved.c_str(), &bad) == STURDY_OK && bad == 0, "what was saved loads without a bad line");
    check(sturdy_input_action_map_state(loaded, "Steer", &state) == STURDY_OK, "the loaded map has the saved actions");

    SturdyInputActionMap standard{};
    check(sturdy_input_action_map_create_standard(&standard) == STURDY_OK, "the standard layout is created");
    check(sturdy_input_action_map_state(standard, "Move", &state) == STURDY_OK && sturdy_input_action_map_state(standard, "Confirm", &state) == STURDY_OK,
          "it has Move and Confirm");

    sturdy_input_action_map_destroy(map);
    check(sturdy_input_action_map_state(map, "Jump", &state) != STURDY_OK, "a destroyed map is gone");
    sturdy_input_action_map_destroy(loaded);
    sturdy_input_action_map_destroy(standard);

    if (failures == 0) {
        SFT::Foundation::log_info("GamepadFeaturesFfiTest: passed.");
    }
    return failures == 0 ? 0 : 1;
}
