/// The Foundation and Reflection extras of the C ABI: CPU features and per-core topology, the stopwatch, the stall watchdog, the cache directory, and
/// reflected enums, attribute and display-name overlays, and reading objects back from bytes and JSON.

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

#include <FFI/Sturdy.h>
#include <Reflection/Reflection.hpp>

namespace {

    int failures = 0;

    void check(bool condition, const char *description) {
        if (!condition) {
            (void)std::fprintf(stderr, "FoundationFfiTest: %s\n", description);
            ++failures;
        }
    }

    enum class Mood { Calm = 1, Angry = 5 };

    struct Pet {
        int age = 0;
        std::vector<int> tricks;
        SFT::Foundation::UString name;
    };

    std::atomic<int> g_stalls{0};
    std::atomic<int> g_recoveries{0};

    void STURDY_ABI_CALL on_stall(const char *, double, uint64_t, void *) { ++g_stalls; }
    void STURDY_ABI_CALL on_recover(double, void *) { ++g_recoveries; }


} // namespace

SFT_REFLECT_ENUM(Mood, "test.ffi.foundation.mood");
SFT_REFLECT_ENUM_VALUE(Calm);
SFT_REFLECT_ENUM_VALUE(Angry);
SFT_REFLECT_ENUM_END();

SFT_REFLECT_TYPE(Pet, "test.ffi.foundation.pet");
SFT_REFLECT_FIELD(age);
SFT_REFLECT_FIELD(tricks);
SFT_REFLECT_FIELD(name);
SFT_REFLECT_END();

int main() {
    // CPU.
    {
        SturdyCpuFeatures features{};
        check(sturdy_cpu_features(&features) == STURDY_OK, "features read");
        check(std::strlen(features.vendor) < sizeof(features.vendor) && std::strlen(features.brand) < sizeof(features.brand), "vendor and brand are C strings");
        uint32_t cores = 0;
        uint32_t physical = 0;
        check(sturdy_cpu_core_count(&cores) == STURDY_OK && cores >= 1, "there is at least one core");
        check(sturdy_cpu_physical_core_count(&physical) == STURDY_OK && physical >= 1 && physical <= cores, "physical cores never exceed logical cores");
        SturdyCpuCore core{};
        check(sturdy_cpu_core(0, &core) == STURDY_OK && core.physical_core < physical, "core 0 reports its physical core");
        check(sturdy_cpu_core(cores, &core) == STURDY_ERROR_OUT_OF_RANGE, "a core past the count is out of range");
        uint32_t extensions = 0;
        check(sturdy_cpu_extension_count(&extensions) == STURDY_OK && extensions > 100, "the extension list is known");
        size_t length = 0;
        char name[64];
        check(sturdy_cpu_extension_name(0, name, sizeof(name), &length) == STURDY_OK && length > 1, "an extension has a name");
        uint32_t present = 0;
        for (uint32_t e = 0; e < extensions; ++e) {
            SturdyBool has = STURDY_FALSE;
            check(sturdy_cpu_core_has_extension(0, e, &has) == STURDY_OK, "extension query");
            present += has == STURDY_TRUE ? 1 : 0;
        }
        check(present == core.extension_count || sturdy_cpu_core(0, &core) != STURDY_OK, "the per-extension answers add up to extension_count");
        SturdyCpuCoreType type{};
        uint32_t apic = 0;
        check(sturdy_cpu_current_core(&type, &apic) == STURDY_OK, "the current core can be read");
        SturdyBool hybrid = STURDY_FALSE;
        check(sturdy_cpu_is_hybrid(&hybrid) == STURDY_OK, "hybrid can be read");
    }

    // Stopwatch.
    {
        SturdyStopwatch watch{};
        check(sturdy_stopwatch_create(&watch) == STURDY_OK, "a stopwatch starts");
        std::this_thread::sleep_for(std::chrono::milliseconds(30));
        double seconds = 0;
        check(sturdy_stopwatch_elapsed_seconds(watch, &seconds) == STURDY_OK && seconds >= 0.025 && seconds < 5.0, "it measures elapsed time");
        char human[64];
        check(sturdy_stopwatch_elapsed_human(watch, human, sizeof(human), nullptr) == STURDY_OK && human[0] != '\0', "it prints a human time");
        check(sturdy_stopwatch_restart(watch) == STURDY_OK && sturdy_stopwatch_elapsed_seconds(watch, &seconds) == STURDY_OK && seconds < 0.025, "restart starts over");
        check(sturdy_stopwatch_destroy(watch) == STURDY_OK && sturdy_stopwatch_destroy(watch) != STURDY_OK, "a stopwatch is destroyed once");
        check(sturdy_stopwatch_elapsed_seconds(watch, &seconds) == STURDY_ERROR_INVALID_HANDLE, "a destroyed stopwatch is refused");
    }

    // Watchdog: silence past the limit is a stall, a beat after it is a recovery.
    {
        SturdyWatchdogSettings settings{};
        check(sturdy_watchdog_settings_init(&settings) == STURDY_OK, "settings init");
        settings.stall_seconds = 0.05;
        settings.poll_seconds = 0.01;
        settings.log = STURDY_FALSE;
        settings.name = "ffi test";
        settings.on_stall = on_stall;
        settings.on_recover = on_recover;
        SturdyWatchdog dog{};
        check(sturdy_watchdog_create(&settings, &dog) == STURDY_OK, "a watchdog starts");
        check(sturdy_watchdog_beat(dog, "working") == STURDY_OK, "a beat is accepted");
        for (int i = 0; i < 100 && g_stalls == 0; ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        check(g_stalls >= 1, "silence is reported as a stall");
        SturdyBool stalled = STURDY_FALSE;
        uint64_t count = 0;
        check(sturdy_watchdog_stalled(dog, &stalled) == STURDY_OK && stalled == STURDY_TRUE, "it is stalled");
        check(sturdy_watchdog_stalls(dog, &count) == STURDY_OK && count >= 1, "the stall is counted");
        check(sturdy_watchdog_beat(dog, "working again") == STURDY_OK, "beating again");
        for (int i = 0; i < 100 && g_recoveries == 0; ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        check(g_recoveries >= 1, "a beat after a stall is a recovery");
        check(sturdy_watchdog_destroy(dog) == STURDY_OK && sturdy_watchdog_beat(dog, "x") == STURDY_ERROR_INVALID_HANDLE, "a destroyed watchdog is refused");
        settings.struct_size = 4;
        check(sturdy_watchdog_create(&settings, &dog) == STURDY_ERROR_UNSUPPORTED_STRUCT_SIZE, "a short struct_size is refused");
    }

    // Cache directory.
    {
        check(sturdy_cache_set_root("/tmp/sturdy-ffi-cache-test") == STURDY_OK, "the cache root is set");
        char root[256];
        check(sturdy_cache_root(root, sizeof(root), nullptr) == STURDY_OK && std::string{root} == "/tmp/sturdy-ffi-cache-test", "it reads back");
        char sub[256];
        check(sturdy_cache_subdirectory("shaders", "./legacy", sub, sizeof(sub), nullptr) == STURDY_OK && std::string{sub}.find("/tmp/sturdy-ffi-cache-test") == 0, "a named cache lives under the root");
        check(sturdy_cache_set_root("") == STURDY_OK, "an empty root clears it");
        check(sturdy_cache_root(root, sizeof(root), nullptr) == STURDY_ERROR_NOT_AVAILABLE, "no root is then configured");
    }

    // Enums.
    {
        (void)SFT::Reflection::TypeRegistry::instance().enum_type<Mood>();
        SturdyReflectionId mood{};
        check(sturdy_reflection_find_enum("test.ffi.foundation.mood", &mood) == STURDY_OK, "the enum is found");
        SturdyReflectionEnumInfo info{};
        check(sturdy_reflection_enum_info(mood, &info) == STURDY_OK && info.enumerator_count == 2 && info.size == sizeof(Mood), "its shape is read");
        int64_t value = 0;
        char name[64];
        check(sturdy_reflection_enum_enumerator(mood, 1, &value, name, sizeof(name), nullptr) == STURDY_OK && value == 5 && std::string{name} == "Angry", "an enumerator reads by index");
        check(sturdy_reflection_enum_value_of(mood, "Calm", &value) == STURDY_OK && value == 1, "a value is found by name");
        check(sturdy_reflection_enum_name_of(mood, 5, name, sizeof(name), nullptr) == STURDY_OK && std::string{name} == "Angry", "a name is found by value");
        check(sturdy_reflection_enum_value_of(mood, "Nope", &value) == STURDY_ERROR_NOT_AVAILABLE, "an unknown name is not available");
        check(sturdy_reflection_enum_enumerator(mood, 2, &value, nullptr, 0, nullptr) == STURDY_ERROR_OUT_OF_RANGE, "an index past the end is out of range");
    }

    // Attributes, overlays, and reading objects back.
    {
        (void)SFT::Reflection::TypeRegistry::instance().type<Pet>();
        SturdyReflectionId pet{};
        check(sturdy_reflection_find_type("test.ffi.foundation.pet", &pet) == STURDY_OK, "the type is found");
        uint32_t attributes = 99;
        check(sturdy_reflection_type_attribute_count(pet, &attributes) == STURDY_OK && attributes == 0, "the type starts with no attributes");
        SturdyReflectionAttribute added{};
        added.kind = STURDY_REFLECTION_ATTRIBUTE_INT;
        added.int_value = 7;
        check(sturdy_reflection_add_type_attribute(pet, "legs", added, nullptr) == STURDY_OK, "an overlay attribute is added");
        SturdyReflectionAttribute label{};
        label.kind = STURDY_REFLECTION_ATTRIBUTE_STRING;
        check(sturdy_reflection_add_type_attribute(pet, "species", label, "dog") == STURDY_OK, "a string overlay attribute is added");
        check(sturdy_reflection_add_type_attribute(pet, "species", label, nullptr) == STURDY_ERROR_INVALID_ARGUMENT, "a string attribute without text is refused");
        check(sturdy_reflection_type_attribute_count(pet, &attributes) == STURDY_OK && attributes == 2, "both show in the count");
        SturdyReflectionAttribute read{};
        char key[64];
        char text[64];
        check(sturdy_reflection_type_attribute(pet, 1, &read, key, sizeof(key), nullptr, text, sizeof(text), nullptr) == STURDY_OK &&
                  read.kind == STURDY_REFLECTION_ATTRIBUTE_STRING && std::string{key} == "species" && std::string{text} == "dog",
              "the string attribute reads with its text");
        check(sturdy_reflection_type_attribute(pet, 0, &read, key, sizeof(key), nullptr, nullptr, 0, nullptr) == STURDY_OK && read.int_value == 7, "the integer attribute reads");
        char shown[64];
        check(sturdy_reflection_set_type_name_override(pet, "Companion") == STURDY_OK && sturdy_reflection_effective_type_name(pet, shown, sizeof(shown), nullptr) == STURDY_OK && std::string{shown} == "Companion",
              "the display name is overridden");
        check(sturdy_reflection_clear_type_overlay(pet) == STURDY_OK && sturdy_reflection_type_attribute_count(pet, &attributes) == STURDY_OK && attributes == 0 && sturdy_reflection_effective_type_name(pet, shown, sizeof(shown), nullptr) == STURDY_OK && std::string{shown} == "test.ffi.foundation.pet",
              "clearing the overlay restores the name");
        SturdyReflectionId age{};
        check(sturdy_reflection_find_field(pet, "age", &age) == STURDY_OK && sturdy_reflection_set_field_name_override(pet, age, "Years") == STURDY_OK &&
                  sturdy_reflection_effective_field_name(pet, age, shown, sizeof(shown), nullptr) == STURDY_OK && std::string{shown} == "Years",
              "a field's display name is overridden");
        check(sturdy_reflection_clear_field_overlay(pet, age) == STURDY_OK, "and cleared");

        Pet original;
        original.age = 9;
        original.tricks = {1, 2, 3};
        original.name = SFT::Foundation::UString{"Rex"};
        size_t length = 0;
        check(sturdy_reflection_serialize(pet, &original, nullptr, 0, &length) == STURDY_OK, "serialized size");
        std::vector<uint8_t> bytes(length);
        check(sturdy_reflection_serialize(pet, &original, bytes.data(), bytes.size(), nullptr) == STURDY_OK, "serialize");
        Pet copy;
        size_t consumed = 0;
        check(sturdy_reflection_deserialize(pet, &copy, bytes.data(), bytes.size(), &consumed) == STURDY_OK && consumed == bytes.size(), "deserialize uses every byte");
        check(copy.age == 9 && copy.tricks == original.tricks && copy.name.cpp_string() == "Rex", "the object comes back from bytes");
        check(sturdy_reflection_deserialize(pet, &copy, bytes.data(), 1, nullptr) != STURDY_OK, "truncated bytes are refused");

        std::string json = "{\"age\": 4, \"name\": \"Fido\"}";
        Pet from_text;
        check(sturdy_reflection_from_json(pet, &from_text, json.data(), json.size()) == STURDY_OK && from_text.age == 4 && from_text.name.cpp_string() == "Fido", "the object comes back from JSON");
        std::string bad = "{\"age\": ";
        check(sturdy_reflection_from_json(pet, &from_text, bad.data(), bad.size()) == STURDY_ERROR_INVALID_ARGUMENT, "broken JSON is refused");
    }

    return failures == 0 ? 0 : 1;
}
