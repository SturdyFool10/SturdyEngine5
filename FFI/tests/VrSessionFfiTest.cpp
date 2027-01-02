/// The VR session objects through the C ABI, on an engine with VR off (no headset, no GPU): what can be declared and checked without a running OpenXR session, and
/// that everything that needs one says so. The session-running paths are tested against a fake OpenXR runtime in XRVrRuntimeTest.

#include <Foundation/Foundation.hpp>

#include <cstring>
#include <string>

#include <Async/Scheduler.hpp>
#include <Engine/Engine.hpp>

#include <FFI/AbiSupport.hpp>

namespace {

    int failures = 0;

    void check(bool condition, const char *description) {
        if (!condition) {
            SFT::Foundation::log_error("VrSessionFfiTest: {}", description);
            ++failures;
        }
    }

} // namespace

int main() {
    using SFT::Ffi::HandleKind;
    using SFT::Ffi::ScopedHandle;

    SFT::Engine::Engine engine_object;
    const ScopedHandle engine_handle{HandleKind::Engine, &engine_object};
    const SturdyEngine engine{engine_handle.token()};

    // Declaring actions works with VR off: they are used when a session starts.
    const SturdyVrActionSet sets[1] = {{"play", "Play", 0}};
    const char *hands[2] = {"/user/hand/left", "/user/hand/right"};
    const SturdyVrAction actions[2] = {{0, STURDY_VR_ACTION_BOOLEAN, "jump", "Jump", hands, 2}, {0, STURDY_VR_ACTION_FLOAT, "trigger", "Trigger", nullptr, 0}};
    const SturdyVrBinding bindings[1] = {{0, "/user/hand/right/input/select/click"}};
    const SturdyVrProfile profiles[1] = {{"/interaction_profiles/khr/simple_controller", nullptr, bindings, 1, nullptr, 0}};
    check(sturdy_vr_set_actions(engine, sets, 1, actions, 2, profiles, 1) == STURDY_OK, "actions are declared");

    const SturdyVrAction orphan[1] = {{5, STURDY_VR_ACTION_BOOLEAN, "x", "X", nullptr, 0}};
    check(sturdy_vr_set_actions(engine, sets, 1, orphan, 1, nullptr, 0) == STURDY_ERROR_INVALID_ARGUMENT, "an action naming a set that does not exist is refused");
    const SturdyVrBinding bad_binding[1] = {{9, "/user/hand/right/input/select/click"}};
    const SturdyVrProfile bad_profile[1] = {{"/interaction_profiles/khr/simple_controller", nullptr, bad_binding, 1, nullptr, 0}};
    check(sturdy_vr_set_actions(engine, sets, 1, actions, 2, bad_profile, 1) == STURDY_ERROR_INVALID_ARGUMENT, "a binding naming a missing action is refused");
    const SturdyVrActionSet nameless[1] = {{nullptr, nullptr, 0}};
    check(sturdy_vr_set_actions(engine, nameless, 1, nullptr, 0, nullptr, 0) == STURDY_ERROR_INVALID_ARGUMENT, "an action set needs a name");
    check(sturdy_vr_set_actions(engine, nullptr, 2, nullptr, 0, nullptr, 0) == STURDY_ERROR_INVALID_ARGUMENT, "a NULL array with a count is refused");
    check(sturdy_vr_set_actions(SturdyEngine{0}, sets, 1, actions, 2, profiles, 1) != STURDY_OK, "a null engine is refused");

    SturdyBool ready = STURDY_TRUE;
    check(sturdy_vr_action_ready(engine, 0, &ready) == STURDY_OK && ready == STURDY_FALSE, "with no session the actions are declared but not ready");
    SturdyVrBooleanState boolean{};
    check(sturdy_vr_get_boolean(engine, 0, nullptr, &boolean) == STURDY_ERROR_NOT_AVAILABLE, "so reading one says it is not available");
    check(sturdy_vr_get_boolean(engine, 7, nullptr, &boolean) == STURDY_ERROR_OUT_OF_RANGE, "and one beyond the declaration is out of range");
    SturdyVrFloatState flt{};
    SturdyVrVector2State vec{};
    check(sturdy_vr_get_float(engine, 1, nullptr, &flt) == STURDY_ERROR_NOT_AVAILABLE && sturdy_vr_get_vector2(engine, 1, nullptr, &vec) == STURDY_ERROR_NOT_AVAILABLE, "float and vector2 too");
    check(sturdy_vr_vibrate(engine, 0, nullptr, 1000, 100.0f, 2.0f) == STURDY_ERROR_INVALID_ARGUMENT, "an amplitude above 1 is refused");
    check(sturdy_vr_vibrate(engine, 0, nullptr, 1000, 100.0f, 0.5f) == STURDY_ERROR_NOT_AVAILABLE, "vibrating needs a session");
    char text[128] = {};
    uint64_t length = 0;
    check(sturdy_vr_action_report(engine, text, sizeof(text), &length) == STURDY_OK && length == 1, "no profiles were reported yet");
    check(sturdy_vr_current_profile(engine, "/user/hand/left", text, sizeof(text), &length) == STURDY_ERROR_NOT_AVAILABLE, "no input, no current profile");
    check(sturdy_vr_sync_actions(engine, nullptr, 0) == STURDY_ERROR_NOT_AVAILABLE, "no input to sync");

    // Information needs an OpenXR instance.
    SturdyVrSystemInfo info{};
    info.struct_size = sizeof(info);
    check(sturdy_vr_system_info(engine, &info) == STURDY_ERROR_NOT_AVAILABLE, "no instance, no system info");
    check(sturdy_vr_system_name(engine, text, sizeof(text), &length) == STURDY_ERROR_NOT_AVAILABLE && sturdy_vr_runtime_name(engine, text, sizeof(text), &length) == STURDY_ERROR_NOT_AVAILABLE,
          "nor names");
    SturdyVrUpdate update{};
    check(sturdy_vr_last_update(engine, &update) == STURDY_OK && update.started == STURDY_FALSE && update.performance_change_count == 0, "the last update is empty");
    uint32_t generation = 99;
    check(sturdy_vr_session_generation(engine, &generation) == STURDY_OK && generation == 0, "no session was ever built");
    check(sturdy_vr_request_exit(engine) == STURDY_ERROR_NOT_AVAILABLE, "nothing to exit");

    // Objects that belong to a session.
    uint32_t id = 0;
    check(sturdy_vr_space_create_reference(engine, 1, nullptr, &id) == STURDY_ERROR_NOT_AVAILABLE, "a space needs a session");
    check(sturdy_vr_space_create_reference(engine, 9, nullptr, &id) == STURDY_ERROR_INVALID_ARGUMENT, "an unknown reference space type is refused");
    const float zero_rotation[7] = {0, 0, 0, 0, 0, 0, 0};
    check(sturdy_vr_space_create_reference(engine, 1, zero_rotation, &id) == STURDY_ERROR_INVALID_ARGUMENT, "an offset with no rotation is refused");
    SturdyVrSpaceLocation location{};
    check(sturdy_vr_space_locate(engine, 5, 0, 0, STURDY_FALSE, &location) == STURDY_ERROR_NOT_AVAILABLE, "locating an unknown space with no session");
    check(sturdy_vr_space_destroy(engine, 5) == STURDY_ERROR_NOT_AVAILABLE, "destroying one says no session");
    SturdyVrSwapchainDesc desc{};
    check(sturdy_vr_swapchain_desc_init(&desc) == STURDY_OK && desc.struct_size == sizeof(desc) && desc.array_size == 1 && desc.color != STURDY_FALSE, "swapchain desc defaults");
    desc.width = 64;
    desc.height = 64;
    check(sturdy_vr_swapchain_create(engine, &desc, &id) == STURDY_ERROR_NOT_AVAILABLE, "a swapchain needs a session");
    desc.width = 0;
    check(sturdy_vr_swapchain_create(engine, &desc, &id) == STURDY_ERROR_INVALID_ARGUMENT, "a zero width is refused");
    int64_t formats[4];
    uint64_t count = 0;
    check(sturdy_vr_swapchain_formats(engine, formats, 4, &count) == STURDY_ERROR_NOT_AVAILABLE, "formats need a session");
    check(sturdy_vr_swapchain_acquire(engine, 1, &id) == STURDY_ERROR_NOT_AVAILABLE, "acquire says so");

    // Layers: validated before anything is touched.
    SturdyVrLayer layer{};
    check(sturdy_vr_layer_init(&layer) == STURDY_OK && layer.struct_size == sizeof(layer) && layer.pose[6] == 1.0f && layer.size[0] == 1.0f, "layer defaults");
    check(sturdy_vr_end_frame_layers(engine, 0.0f, 100.0f, STURDY_FALSE, &layer, 1) == STURDY_ERROR_INVALID_ARGUMENT, "a zero near plane is refused");
    layer.pose[3] = layer.pose[4] = layer.pose[5] = layer.pose[6] = 0.0f;
    check(sturdy_vr_end_frame_layers(engine, 0.1f, 100.0f, STURDY_FALSE, &layer, 1) == STURDY_ERROR_INVALID_ARGUMENT, "a layer with no rotation is refused");
    layer.pose[6] = 1.0f;
    layer.kind = static_cast<SturdyVrLayerKind>(77);
    check(sturdy_vr_end_frame_layers(engine, 0.1f, 100.0f, STURDY_FALSE, &layer, 1) == STURDY_ERROR_INVALID_ARGUMENT, "an unknown layer kind is refused");
    layer.kind = STURDY_VR_LAYER_QUAD;
    check(sturdy_vr_end_frame_layers(engine, 0.1f, 100.0f, STURDY_FALSE, &layer, 1) == STURDY_ERROR_INVALID_ARGUMENT, "a layer in a frame that was never begun is refused");

    // Masks and render models.
    uint64_t vertices = 0, indices = 0;
    check(sturdy_vr_visibility_mask(engine, 0, 0, nullptr, 0, nullptr, 0, &vertices, &indices) == STURDY_ERROR_NOT_AVAILABLE, "no mask without a session");
    check(sturdy_vr_visibility_mask(engine, 0, 9, nullptr, 0, nullptr, 0, &vertices, &indices) == STURDY_ERROR_INVALID_ARGUMENT, "an unknown mask type is refused");
    uint64_t model_ids[2];
    check(sturdy_vr_render_model_ids(engine, model_ids, 2, &count) == STURDY_ERROR_NOT_AVAILABLE, "render models need a session");
    check(sturdy_vr_render_model_destroy(engine, 3) == STURDY_ERROR_NOT_AVAILABLE, "a render model that was never made");

    // UI images and icons: arguments are checked, and with no renderer loading says it is not available (no GPU here).
    uint64_t texture = 0;
    check(sturdy_ui_image_load(engine, nullptr, STURDY_TRUE, &texture) == STURDY_ERROR_INVALID_ARGUMENT, "an image load needs a path");
    check(sturdy_ui_image_load(engine, "/definitely/not/here.png", STURDY_TRUE, &texture) != STURDY_OK, "a missing image does not load");
    check(sturdy_ui_svg_load(engine, "/definitely/not/here.svg", 0.0f, &texture) == STURDY_ERROR_INVALID_ARGUMENT, "an SVG needs a positive size");
    check(sturdy_ui_svg_load_data(engine, "icon", "<svg/>", 6, -1.0f, &texture) == STURDY_ERROR_INVALID_ARGUMENT, "so does SVG data");
    check(sturdy_ui_svg_set_raster_scale(engine, 0.0f) == STURDY_ERROR_INVALID_ARGUMENT && sturdy_ui_svg_set_raster_scale(engine, 2.0f) == STURDY_OK, "the raster scale must be positive");
    check(sturdy_ui_image_cache_clear(engine) == STURDY_OK && sturdy_ui_svg_cache_clear(engine) == STURDY_OK, "the caches clear");
    SturdyUiElement element{};
    check(sturdy_ui_element_init(&element) == STURDY_OK, "an element");
    check(sturdy_ui_image(engine, &element, 1, STURDY_FALSE, STURDY_UI_IMAGE_FIT_FILL, nullptr, nullptr) != STURDY_OK, "an image outside a UI frame is refused");
    check(sturdy_ui_image(engine, &element, 1, STURDY_FALSE, static_cast<SturdyUiImageFit>(9), nullptr, nullptr) == STURDY_ERROR_INVALID_ARGUMENT, "an unknown fit is refused");
    check(sturdy_ui_svg(engine, nullptr, 1) == STURDY_ERROR_INVALID_ARGUMENT, "an SVG needs an element");

    // Names and keyboard helpers.
    int32_t key = -1;
    SturdyBool flag = STURDY_FALSE;
    uint32_t modifier = 99;
    check(sturdy_keyboard_key_from_ascii('a', &key) == STURDY_OK && key > 0, "a key from ASCII");
    int32_t upper = -1;
    check(sturdy_keyboard_key_from_ascii('A', &upper) == STURDY_OK && upper == key, "upper and lower case are the same key");
    check(sturdy_keyboard_is_modifier_key(key, &flag) == STURDY_OK && flag == STURDY_FALSE, "a letter is not a modifier");
    check(sturdy_keyboard_modifier_for_key(key, &modifier) == STURDY_OK && modifier == 0, "and stands for no modifier bit");
    check(sturdy_window_feature_name(0, text, sizeof(text), &length) == STURDY_OK && length > 1, "a feature has a name");
    check(sturdy_window_error_code_name(0, text, sizeof(text), &length) == STURDY_OK && length > 1, "an error code has a name");
    check(sturdy_window_effect_kind_name(0, text, sizeof(text), &length) == STURDY_OK && length > 1, "an effect kind has a name");
    check(sturdy_input_scheme_name(0, text, sizeof(text), &length) == STURDY_OK && length > 1, "an input scheme has a name");
    check(sturdy_keyboard_has_modifier(3, 1, &flag) == STURDY_OK && flag != STURDY_FALSE && sturdy_keyboard_has_modifier(2, 1, &flag) == STURDY_OK && flag == STURDY_FALSE, "modifier bits");

    // An empty declaration clears the actions.
    check(sturdy_vr_set_actions(engine, nullptr, 0, nullptr, 0, nullptr, 0) == STURDY_OK, "declaring nothing clears the actions");
    check(sturdy_vr_get_boolean(engine, 0, nullptr, &boolean) == STURDY_ERROR_OUT_OF_RANGE, "so the old actions are gone");

    if (failures != 0) {
        SFT::Foundation::log_error("VrSessionFfiTest: {} check(s) failed", failures);
        return 1;
    }
    return 0;
}
