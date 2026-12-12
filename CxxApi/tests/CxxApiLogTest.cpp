// The CxxApi log sink: a registered callback receives engine log messages with their level, and stops receiving them once
// removed; the callback is destroyed on removal.

#include <CxxApi/CxxApi.hpp>
#include <CxxApi/Error.hpp>

#include <cstdio>
#include <mutex>
#include <string>
#include <vector>

#include <Foundation/Foundation.hpp>

using namespace SFT;
using namespace SFT::CxxApi;

namespace {

    int failures = 0;
    void check(bool ok, const char *what) {
        if (!ok) {
            std::fprintf(stderr, "FAILED: %s\n", what);
            ++failures;
        }
    }

    struct Captured {
        std::mutex mutex;
        std::vector<std::pair<LogLevel, std::string>> messages;
        int destroyed = 0;
    };

    class Capture final : public LogSinkCallback {
      public:
        explicit Capture(Captured &out) : out_(out) {}
        ~Capture() override {
            const std::lock_guard<std::mutex> lock{out_.mutex};
            ++out_.destroyed;
        }
        void on_message(LogLevel level, const char *message, std::size_t length) noexcept override {
            const std::lock_guard<std::mutex> lock{out_.mutex};
            out_.messages.emplace_back(level, std::string{message, length});
        }

      private:
        Captured &out_;
    };

    bool saw(Captured &c, LogLevel level, const char *needle) {
        const std::lock_guard<std::mutex> lock{c.mutex};
        for (const auto &[l, text] : c.messages) {
            if (l == level && text.find(needle) != std::string::npos) {
                return true;
            }
        }
        return false;
    }

} // namespace

int main() {
    Captured captured;
    const std::uint64_t sink = log_add_sink(std::make_unique<Capture>(captured));
    check(sink != 0, "a sink registers and returns a handle");

    bool threw = false;
    try {
        (void)log_add_sink(nullptr);
    } catch (const Error &) {
        threw = true;
    }
    check(threw, "a null callback throws");

    // Informational messages are emitted at trace, so a sink sees them only once the application admits that level.
    Foundation::set_log_level(Foundation::LogLevel::Trace);
    Foundation::log_warn("cxxapi-log-test warning marker");
    Foundation::log_info("cxxapi-log-test info marker");
    Foundation::log_debug("cxxapi-log-test debug marker");
    check(saw(captured, LogLevel::Warn, "warning marker"), "a warning arrives with the Warn level");
    check(saw(captured, LogLevel::Trace, "info marker"), "an info message arrives at the lowest (Trace) severity");
    check(saw(captured, LogLevel::Trace, "debug marker"), "a debug message arrives at the lowest (Trace) severity");
    check(!saw(captured, LogLevel::Info, "info marker"), "no engine message is delivered at Info severity");
    Foundation::set_log_level(Foundation::LogLevel::Info);
    {
        const std::lock_guard<std::mutex> lock{captured.mutex};
        captured.messages.clear();
    }
    Foundation::log_info("cxxapi-log-test hidden info marker");
    check(!saw(captured, LogLevel::Trace, "hidden info marker"), "at the default level the lowest severity is not delivered");

    // A record sink also receives where the message was logged from.
    struct Located final : LogRecordCallback {
        std::mutex mutex;
        std::string file;
        std::uint32_t line = 0;
        void on_record(LogLevel, const char *message, std::size_t length, const char *f, std::size_t f_length, std::uint32_t l, const char *, std::size_t,
                       std::uint64_t) noexcept override {
            if (std::string{message, length}.find("cxxapi-log-test located marker") != std::string::npos) {
                const std::lock_guard<std::mutex> lock{mutex};
                file.assign(f, f_length);
                line = l;
            }
        }
    };
    auto located_owner = std::make_unique<Located>();
    Located &located = *located_owner;
    const std::uint64_t record_sink = log_add_record_sink(std::move(located_owner));
    check(record_sink != 0, "a record sink registers");
    const std::uint32_t marker_line = __LINE__ + 1;
    Foundation::log_warn("cxxapi-log-test located marker");
    {
        const std::lock_guard<std::mutex> lock{located.mutex};
        check(located.file == "CxxApi/tests/CxxApiLogTest.cpp" && located.line == marker_line, "a record sink receives the project-relative file and line");
    }
    log_remove_sink(record_sink);

    log_remove_sink(sink);
    {
        const std::lock_guard<std::mutex> lock{captured.mutex};
        check(captured.destroyed == 1, "removing the sink destroys its callback");
        captured.messages.clear();
    }
    Foundation::log_warn("cxxapi-log-test after removal");
    check(!saw(captured, LogLevel::Warn, "after removal"), "a removed sink receives nothing more");
    log_remove_sink(sink); // an already removed handle is not an error
    log_remove_sink(123456);

    if (failures != 0) {
        std::fprintf(stderr, "CxxApiLogTest: %d failure(s)\n", failures);
        return 1;
    }
    std::printf("CxxApiLogTest: ok\n");
    return 0;
}
