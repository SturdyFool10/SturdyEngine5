// The engine version: one number, written once (Version.hpp), reported the same way by the C++ API, by the version function every library carries,
// and by the C ABI. A library that reports something else was built from a different checkout than its headers.

#include <Foundation/Foundation.hpp>

#include <cstdlib>
#include <cstring>
#include <string>

extern "C" const char *sturdy_foundation_version(void);

namespace {
    int g_failures = 0;
    void check(bool condition, const char *message) {
        if (!condition) {
            SFT::Foundation::log_error("FAILED: {}", message);
            ++g_failures;
        }
    }
} // namespace

int main() {
    using namespace SFT::Foundation;
    const EngineVersion version = engine_version();
    const std::string expected = std::to_string(version.major) + "." + std::to_string(version.minor) + "." + std::to_string(version.patch) +
                                 (version.stage.empty() ? std::string{} : "-" + std::string{version.stage});
    check(engine_version_string() == expected, "the version string is major.minor.patch[-stage] of the numbers");
    check(std::string{sturdy_foundation_version()} == expected, "the Foundation library's version function reports the same version");
    check(engine_version_display().find(std::to_string(version.major) + "." + std::to_string(version.minor) + "." + std::to_string(version.patch)) !=
              std::string_view::npos,
          "the display form carries the numbers");
    const std::string hash{engine_git_hash()};
    const bool git_hash = hash.size() == 40 && hash.find_first_not_of("0123456789abcdef") == std::string::npos;
    check(git_hash || hash.rfind("fp-", 0) == 0, "the source hash is a 40-character git tree hash (or fp-... outside a repository)");
    check(std::string{engine_git_commit()}.size() == 40 || engine_git_commit().empty(), "the commit is a full hash or empty");
    check(hash == std::string{::sturdy_git_hash()}, "the C++ accessor and the C function agree");
    check(version.major == 0 && version.minor == 0 && version.patch == 1 && version.stage == "alpha", "this is 0.0.1 alpha");
    return g_failures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
