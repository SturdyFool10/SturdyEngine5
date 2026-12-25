/// RAM accounting through the C ABI: snapshots of the process's stacks and heaps, thread registration, accounts with a C measure callback,
/// the text report, and `sturdy_reflection_footprint` for a reflected C++ type. Bad arguments are rejected, and a released handle is refused.

#include <atomic>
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
            (void)std::fprintf(stderr, "RamFfiTest: %s\n", description);
            ++failures;
        }
    }

    struct Blob {
        std::vector<int> data;
        SFT::Foundation::UString label;
    };

    std::atomic<uint64_t> g_account_bytes{0};

    uint64_t STURDY_ABI_CALL measure_account(void *user_data) {
        return static_cast<std::atomic<uint64_t> *>(user_data)->load();
    }

} // namespace

SFT_REFLECT_TYPE(Blob, "test.ffi.ram.blob");
SFT_REFLECT_FIELD(data);
SFT_REFLECT_FIELD(label);
SFT_REFLECT_END();

int main() {
    // A snapshot has totals and at least the main thread's stack.
    SturdyRamSnapshot snapshot{};
    check(sturdy_ram_snapshot(&snapshot) == STURDY_OK, "a snapshot can be taken");
    SturdyRamSummary summary{};
    check(sturdy_ram_snapshot_summary(snapshot, &summary) == STURDY_OK, "the summary can be read");
    check(summary.resident_bytes > 0 && summary.stack_count >= 1, "the process has a resident set and a registered stack");
    check(summary.tracked_bytes == summary.heap_bytes + summary.stack_committed_bytes, "tracked RAM is heap plus stack");
    check(summary.stack_committed_bytes <= summary.stack_reserved_bytes, "committed stack never exceeds reserved");

    bool found_main = false;
    for (uint32_t i = 0; i < summary.stack_count; ++i) {
        SturdyRamStack stack{};
        char name[64];
        size_t length = 0;
        check(sturdy_ram_snapshot_stack(snapshot, i, &stack, name, sizeof(name), &length) == STURDY_OK, "a stack can be read by index");
        found_main = found_main || std::strcmp(name, "main") == 0;
    }
    check(found_main, "the main thread is among the stacks");
    SturdyRamStack past{};
    check(sturdy_ram_snapshot_stack(snapshot, summary.stack_count, &past, nullptr, 0, nullptr) == STURDY_ERROR_OUT_OF_RANGE, "an index past stack_count is out of range");
    check(sturdy_ram_snapshot_release(snapshot) == STURDY_OK, "a snapshot can be released");
    check(sturdy_ram_snapshot_summary(snapshot, &summary) != STURDY_OK, "a released snapshot is refused");
    check(sturdy_ram_snapshot_release(snapshot) != STURDY_OK, "releasing twice is refused");

    // The calling thread's stack and a thread that registers itself.
    {
        SturdyRamStack stack{};
        char name[64];
        size_t length = 0;
        check(sturdy_ram_current_stack(&stack, name, sizeof(name), &length) == STURDY_OK, "the calling thread's stack can be read");
        check(stack.measured && stack.depth_valid && stack.committed_bytes > 0, "it has bounds, a depth and committed pages");
    }
    {
        std::atomic<bool> registered{false};
        std::atomic<bool> release{false};
        std::thread worker([&] {
            check(sturdy_ram_track_current_thread("ffi-ram-worker") == STURDY_OK, "a thread registers itself");
            registered = true;
            while (!release) {
                std::this_thread::yield();
            }
        });
        while (!registered) {
            std::this_thread::yield();
        }
        SturdyRamSnapshot with_worker{};
        check(sturdy_ram_snapshot(&with_worker) == STURDY_OK, "a second snapshot");
        SturdyRamSummary with_summary{};
        check(sturdy_ram_snapshot_summary(with_worker, &with_summary) == STURDY_OK, "its summary");
        bool seen = false;
        for (uint32_t i = 0; i < with_summary.stack_count; ++i) {
            char name[64];
            SturdyRamStack stack{};
            check(sturdy_ram_snapshot_stack(with_worker, i, &stack, name, sizeof(name), nullptr) == STURDY_OK, "stack by index");
            seen = seen || std::strcmp(name, "ffi-ram-worker") == 0;
        }
        check(seen, "the registered thread is in the snapshot");
        check(sturdy_ram_snapshot_release(with_worker) == STURDY_OK, "release");
        release = true;
        worker.join();
    }
    check(sturdy_ram_track_current_thread(nullptr) == STURDY_ERROR_INVALID_ARGUMENT, "a null thread name is rejected");

    // Accounts: measured at snapshot time, gone after unregistering.
    {
        g_account_bytes = 12345;
        SturdyRamAccount account{};
        check(sturdy_ram_register_account("ffi-test-account", measure_account, &g_account_bytes, &account) == STURDY_OK, "an account registers");
        SturdyRamSnapshot taken{};
        check(sturdy_ram_snapshot(&taken) == STURDY_OK, "snapshot with the account");
        SturdyRamSummary with_account{};
        check(sturdy_ram_snapshot_summary(taken, &with_account) == STURDY_OK && with_account.account_count == 1 && with_account.accounted_bytes == 12345,
              "the summary counts the account's bytes");
        uint64_t bytes = 0;
        char name[64];
        check(sturdy_ram_snapshot_account(taken, 0, &bytes, name, sizeof(name), nullptr) == STURDY_OK && bytes == 12345 && std::strcmp(name, "ffi-test-account") == 0,
              "the account reads back by index");
        (void)sturdy_ram_snapshot_release(taken);

        size_t needed = 0;
        check(sturdy_ram_report(nullptr, 0, &needed) == STURDY_OK && needed > 1, "the report's length can be queried");
        std::string report(needed, '\0');
        check(sturdy_ram_report(report.data(), report.size(), nullptr) == STURDY_OK && report.find("ffi-test-account") != std::string::npos, "the report names the account");

        check(sturdy_ram_unregister_account(account) == STURDY_OK, "an account unregisters");
        check(sturdy_ram_unregister_account(account) != STURDY_OK, "unregistering twice is refused");
        SturdyRamSnapshot after{};
        SturdyRamSummary after_summary{};
        check(sturdy_ram_snapshot(&after) == STURDY_OK && sturdy_ram_snapshot_summary(after, &after_summary) == STURDY_OK && after_summary.account_count == 0,
              "no account remains");
        (void)sturdy_ram_snapshot_release(after);
        check(sturdy_ram_register_account("x", nullptr, nullptr, &account) == STURDY_ERROR_INVALID_ARGUMENT, "a null callback is rejected");
    }

    // The footprint of a reflected type.
    {
        (void)SFT::Reflection::TypeRegistry::instance().type<Blob>();
        SturdyReflectionId type{};
        check(sturdy_reflection_find_type("test.ffi.ram.blob", &type) == STURDY_OK, "the reflected type is found");
        Blob blob;
        blob.data.reserve(1000);
        blob.label = SFT::Foundation::UString{std::string(200, 'x')};
        SturdyReflectionFootprint footprint{};
        check(sturdy_reflection_footprint(type, &blob, &footprint) == STURDY_OK, "a footprint can be taken");
        check(footprint.inline_bytes == sizeof(Blob), "the object's own size is counted");
        check(footprint.heap_bytes >= 1000 * sizeof(int) + 200 && footprint.opaque_values == 0, "the vector's capacity and the long string are counted");
        check(sturdy_reflection_footprint(type, nullptr, &footprint) == STURDY_ERROR_INVALID_ARGUMENT, "a null object is rejected");

        // The rest of the reflection surface added alongside it.
        uint64_t count = 0;
        check(sturdy_reflection_type_count(&count) == STURDY_OK && count >= 1, "the registry has types");
        SturdyBool assignable = STURDY_FALSE;
        check(sturdy_reflection_is_assignable_from(type, type, &assignable) == STURDY_OK && assignable == STURDY_TRUE, "a type is assignable from itself");
        size_t json_length = 0;
        check(sturdy_reflection_to_json(type, &blob, STURDY_FALSE, nullptr, 0, &json_length) == STURDY_OK && json_length > 2, "the JSON length can be queried");
        std::string json(json_length, '\0');
        check(sturdy_reflection_to_json(type, &blob, STURDY_FALSE, json.data(), json.size(), nullptr) == STURDY_OK && json.find("label") != std::string::npos,
              "the object's fields are in the JSON");
        size_t byte_length = 0;
        check(sturdy_reflection_serialize(type, &blob, nullptr, 0, &byte_length) == STURDY_OK && byte_length >= 200, "the binary form holds the long string");
        std::vector<uint8_t> bytes(byte_length);
        check(sturdy_reflection_serialize(type, &blob, bytes.data(), bytes.size(), nullptr) == STURDY_OK, "the object serializes");
        check(sturdy_reflection_serialize(type, &blob, bytes.data(), 1, nullptr) == STURDY_ERROR_BUFFER_TOO_SMALL, "a short buffer is refused");
    }

    return failures == 0 ? 0 : 1;
}
