/// The font manager through the C ABI: settings, role and group families, the bundled emoji font and the policy that picks between it and the
/// platform's, registering a font from memory, enumeration and rejected arguments. No engine or GPU is needed.

#include <Foundation/Foundation.hpp>

#include <cstring>
#include <string>

#include <FFI/Sturdy.h>

namespace {

    int failures = 0;

    void check(bool condition, const char *description) {
        if (!condition) {
            SFT::Foundation::log_error("FontsFfiTest: {}", description);
            ++failures;
        }
    }

    std::string resolve(const char *role, SturdyBool *found = nullptr) {
        char buffer[256] = {};
        uint64_t length = 0;
        SturdyBool local = STURDY_FALSE;
        const SturdyResult result = sturdy_font_resolve_role(role, 400, STURDY_FALSE, found != nullptr ? found : &local, buffer, sizeof(buffer), &length);
        check(result == STURDY_OK, "resolve_role succeeds");
        return buffer;
    }

    void configure(const char *emoji_family, uint32_t emoji_policy) {
        SturdyFontSettings settings{};
        check(sturdy_font_settings_init(&settings) == STURDY_OK, "settings_init");
        // Only the bundled fonts, so the result is the same on every machine.
        settings.use_system_fonts = STURDY_FALSE;
        settings.emoji_font_family = emoji_family;
        settings.emoji_policy = emoji_policy;
        check(sturdy_font_configure(&settings) == STURDY_OK, "configure");
    }

} // namespace

int main() {
    SturdyFontSettings defaults{};
    check(sturdy_font_settings_init(&defaults) == STURDY_OK, "settings_init");
    check(defaults.use_system_fonts != STURDY_FALSE, "system fonts are on by default");
    check(defaults.emoji_policy == STURDY_EMOJI_POLICY_PREFER_EMBEDDED, "bundled emoji first by default");
    check(defaults.cjk_policy == STURDY_CJK_POLICY_AUTO && defaults.cjk_variant == -1, "CJK defaults");

    configure(nullptr, STURDY_EMOJI_POLICY_PREFER_EMBEDDED);
    SturdyBool found = STURDY_FALSE;
    const std::string emoji = resolve("emoji", &found);
    check(found != STURDY_FALSE && emoji.find("Emoji") != std::string::npos, "the bundled Noto Color Emoji is the default emoji font");

    // Platform-first with no system fonts still lands on the bundled font.
    configure(nullptr, STURDY_EMOJI_POLICY_PREFER_SYSTEM);
    check(resolve("emoji") == emoji, "platform-first policy falls back to the bundled emoji font");

    // A family that does not exist falls through to the bundled one.
    configure("No Such Emoji Family", STURDY_EMOJI_POLICY_PREFER_EMBEDDED);
    check(resolve("emoji") == emoji, "an unknown emoji family falls through to the bundled one");

    // The settings read back.
    SturdyFontSettings current{};
    current.struct_size = sizeof(current);
    check(sturdy_font_settings(&current) == STURDY_OK, "settings");
    check(current.use_system_fonts == STURDY_FALSE && current.emoji_policy == STURDY_EMOJI_POLICY_PREFER_EMBEDDED, "settings read back");

    // Role and group overrides, and restoring the defaults.
    const char *families[] = {"Maple Mono NF"};
    check(sturdy_font_set_role_families("emoji", families, 1) == STURDY_OK, "set_role_families");
    check(sturdy_font_set_role_families("emoji", nullptr, 0) == STURDY_OK, "clearing the override");
    check(sturdy_font_set_group_families("thai", families, 1) == STURDY_OK, "set_group_families");
    check(sturdy_font_set_group_families("thai", nullptr, 0) == STURDY_OK, "clearing the group override");
    check(sturdy_font_set_role_families("no-such-role", families, 1) == STURDY_ERROR_INVALID_ARGUMENT, "unknown role rejected");
    check(sturdy_font_set_group_families("no-such-group", families, 1) == STURDY_ERROR_INVALID_ARGUMENT, "unknown group rejected");
    SturdyBool unknown_found = STURDY_TRUE;
    char buffer[16];
    uint64_t length = 0;
    check(sturdy_font_resolve_role("no-such-role", 400, STURDY_FALSE, &unknown_found, buffer, sizeof(buffer), &length) == STURDY_ERROR_INVALID_ARGUMENT,
          "resolve_role rejects an unknown role");

    // Enumeration: the bundled fonts are always there.
    uint32_t count = 0;
    check(sturdy_font_family_count(&count) == STURDY_OK && count >= 2, "at least the bundled families exist");
    bool saw_maple = false;
    for (uint32_t i = 0; i < count; ++i) {
        char name[128] = {};
        uint64_t name_length = 0;
        check(sturdy_font_family_name(i, name, sizeof(name), &name_length) == STURDY_OK, "family_name");
        saw_maple = saw_maple || std::strstr(name, "Maple") != nullptr;
    }
    check(saw_maple, "the bundled Maple is listed");
    check(sturdy_font_family_name(count, buffer, sizeof(buffer), &length) == STURDY_ERROR_OUT_OF_RANGE, "family index out of range");

    // The string convention: a too-small buffer reports the size needed.
    char tiny[2];
    uint64_t needed = 0;
    check(sturdy_font_family_name(0, tiny, sizeof(tiny), &needed) == STURDY_ERROR_BUFFER_TOO_SMALL && needed > sizeof(tiny), "string convention");

    // Registering bad input is refused; a path that holds no font adds nothing.
    uint32_t added = 7;
    check(sturdy_font_register_bytes(nullptr, 0, &added) == STURDY_ERROR_INVALID_ARGUMENT, "empty bytes rejected");
    check(sturdy_font_register_path("/no/such/font/path", &added) == STURDY_OK && added == 0, "a missing path adds no faces");

    // Requests.
    SturdyFontRequest request{};
    check(sturdy_font_request_init(&request) == STURDY_OK && request.weight == 400, "request_init");
    uint32_t variant = 99;
    check(sturdy_font_cjk_variant(&variant) == STURDY_OK && variant <= 3, "cjk_variant");

    check(sturdy_font_prewarm() == STURDY_OK, "prewarm");
    check(sturdy_font_settings_init(nullptr) == STURDY_ERROR_INVALID_ARGUMENT, "null settings rejected");

    SturdyFontSettings wrong{};
    check(sturdy_font_configure(&wrong) == STURDY_ERROR_UNSUPPORTED_STRUCT_SIZE, "a struct of another size is refused");

    if (failures != 0) {
        SFT::Foundation::log_error("FontsFfiTest: {} check(s) failed", failures);
        return 1;
    }
    SFT::Foundation::log_info("FontsFfiTest passed");
    return 0;
}
