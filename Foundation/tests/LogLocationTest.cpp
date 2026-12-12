// Every log record carries where it was logged from: the project-relative file (forward slashes on every platform) and the line of the call site,
// captured by the call itself. This checks the capture for every level and overload, the path rules (with Windows paths and case rules checked on any
// platform through the pure function), explicit origins for code that is not a C++ call site, the text the console and the log file show, the records
// sinks receive, and that a throttled log reports the line it was written on.

#include <Foundation/Foundation.hpp>

#include <cstdlib>
#include <deque>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

namespace {

    using namespace SFT::Foundation;

    int g_failures = 0;

    void check(bool condition, const std::string &message) {
        if (!condition) {
            log_error("FAILED: {}", message);
            ++g_failures;
        }
    }

    /// What a sink saw, copied (the views inside a record die when the callback returns).
    struct Seen {
        LogLevel level = LogLevel::Info;
        std::string message;
        std::string file;
        SFT::u32 line = 0;
        std::string function;
        bool known = false;
        SFT::u64 thread = 0;
    };

    std::mutex g_mutex;
    std::deque<Seen> g_seen; // a deque: pointers into it stay valid while more records arrive

    void collect(const LogRecord &record) {
        const std::lock_guard lock(g_mutex);
        g_seen.push_back(Seen{record.level, std::string(record.message), std::string(record.where.file), record.where.line, std::string(record.where.function),
                              record.where.known(), record.thread_id});
    }

    /// The last record whose message starts with `prefix` (messages from `check` failures and from other tests' chatter are skipped).
    const Seen *find(const std::string &prefix) {
        const std::lock_guard lock(g_mutex);
        for (auto it = g_seen.rbegin(); it != g_seen.rend(); ++it) {
            if (it->message.rfind(prefix, 0) == 0) {
                return &*it;
            }
        }
        return nullptr;
    }

    constexpr const char *kThisFile = "Foundation/tests/LogLocationTest.cpp";

    std::string read_all(const std::filesystem::path &path) {
        std::ifstream in(path);
        std::stringstream buffer;
        buffer << in.rdbuf();
        return buffer.str();
    }

} // namespace

int main() {
    set_log_level(LogLevel::Trace);
    const LogSinkId sink = add_log_record_sink(collect);
    check(sink.is_valid(), "a record sink registers");

    // ---- the call site is captured by every level and overload, with no change to the call ----
    const SFT::u32 error_line = __LINE__ + 1;
    log_error("error {} and {}", 7, "x");
    const Seen *error = find("error 7 and x");
    check(error != nullptr && error->known, "log_error records where it was called");
    if (error != nullptr) {
        check(error->file == kThisFile, "the file is relative to the project with forward slashes: " + error->file);
        check(error->line == error_line, "the line is the call's line: " + std::to_string(error->line) + " (expected " + std::to_string(error_line) + ")");
        check(error->level == LogLevel::Error && error->message == "error 7 and x", "level and formatted text are unchanged");
        check(error->function.find("main") != std::string::npos, "the enclosing function is recorded: " + error->function);
    }

    const SFT::u32 warn_line = __LINE__ + 1;
    log_warn("warn {}", 1);
    const SFT::u32 info_line = __LINE__ + 1;
    log_info("info {}", 2);
    const SFT::u32 debug_line = __LINE__ + 1;
    log_debug("debug {}", 3);
    const SFT::u32 trace_line = __LINE__ + 1;
    log_trace("trace {}", 4);
    const SFT::u32 level_line = __LINE__ + 1;
    log(spdlog::level::err, "level {}", 5);
    const std::vector<std::pair<std::string, SFT::u32>> expectations = {{"warn 1", warn_line}, {"info 2", info_line}, {"debug 3", debug_line}, {"trace 4", trace_line}, {"level 5", level_line}};
    for (const auto &[prefix, line] : expectations) {
        const Seen *seen = find(prefix);
        check(seen != nullptr && seen->known && seen->file == kThisFile && seen->line == line, std::string("each level records its own line: ") + prefix);
    }
    const Seen *warn = find("warn 1");
    check(warn != nullptr && warn->level == LogLevel::Warn, "a warning keeps its severity");
    const Seen *info = find("info 2");
    check(info != nullptr && info->level == LogLevel::Trace, "informational messages keep the engine's single non-problem severity (trace)");

    const SFT::u32 plain_line = __LINE__ + 1;
    log_warn(std::string_view{"plain text, no format arguments"});
    const SFT::u32 literal_line = __LINE__ + 1;
    log_error("a literal with no arguments");
    const Seen *plain = find("plain text");
    const Seen *literal = find("a literal with no arguments");
    check(plain != nullptr && plain->file == kThisFile && plain->line == plain_line, "the text-only overload records its call site");
    check(literal != nullptr && literal->file == kThisFile && literal->line == literal_line, "a literal with no arguments records its call site");

    // ---- a wrapper's own call site is the one that shows, so a helper can forward the location it was called from ----
    const auto helper = [](std::string_view text, std::source_location where = std::source_location::current()) { log_error(text, where); };
    const SFT::u32 helper_line = __LINE__ + 1;
    helper("from a helper");
    const Seen *helped = find("from a helper");
    check(helped != nullptr && helped->line == helper_line && helped->file == kThisFile, "a forwarded source_location reports the original call site");

    // ---- an explicit origin, for a binding, a plugin or a script ----
    add_log_project_root("C:/game");
    log_at(spdlog::level::err, "from another language", LogLocation{"C:\\game\\src\\Player.cpp", 42, "Player::tick"});
    const Seen *foreign = find("from another language");
    check(foreign != nullptr && foreign->file == "src/Player.cpp" && foreign->line == 42 && foreign->function == "Player::tick",
          "an explicit origin is resolved like any other (Windows root and backslashes become project-relative, forward slashes)");
    log_at(spdlog::level::err, "origin unknown", LogLocation{});
    const Seen *unknown = find("origin unknown");
    check(unknown != nullptr && !unknown->known && unknown->line == 0, "a message with no origin says so instead of inventing one");
    log_at(spdlog::level::err, "relative from a script", LogLocation{"scripts/enemy.py", 7, "update"});
    const Seen *script = find("relative from a script");
    check(script != nullptr && script->file == "scripts/enemy.py" && script->line == 7, "an already relative path is kept as is");

    // ---- the thread is recorded ----
    SFT::u64 other_thread = 0;
    std::thread([&] {
        log_error("from another thread");
        const Seen *seen = find("from another thread");
        other_thread = seen != nullptr ? seen->thread : 0;
    }).join();
    const Seen *here = find("error 7 and x");
    check(other_thread != 0 && here != nullptr && other_thread != here->thread, "the logging thread is recorded");

    // ---- a throttled log reports the line it was written on, not the logging machinery's ----
    const SFT::u32 throttled_line = __LINE__ + 1;
    SFT_LOG_WARN_THROTTLED(1000, "throttled {}", 9);
    const Seen *throttled = find("throttled 9");
    check(throttled != nullptr && throttled->file == kThisFile && throttled->line == throttled_line, "a throttled log records its call site");
    check(throttled != nullptr && throttled->message.find(".cpp") == std::string::npos, "the call site is data, no longer pasted into the text");

    // ---- path resolution, with explicit roots and case rules (so Windows behaviour is checked on every platform) ----
    using Roots = std::vector<std::string>;
    check(make_relative_log_path("C:\\proj\\Renderer\\src\\A.cpp", Roots{"C:/proj"}, true) == "Renderer/src/A.cpp", "backslashes become forward slashes and the root is stripped");
    check(make_relative_log_path("c:\\PROJ\\x.cpp", Roots{"C:/proj"}, true) == "x.cpp", "Windows paths compare without regard to case");
    check(make_relative_log_path("c:\\PROJ\\x.cpp", Roots{"C:/proj"}, false) == "c:/PROJ/x.cpp", "elsewhere paths are case-sensitive: no match, slashes still normalised");
    check(make_relative_log_path("/a/b/c.cpp", Roots{"/a", "/a/b"}, false) == "c.cpp", "the longest matching root wins");
    check(make_relative_log_path("/a/b/c.cpp", Roots{"/a/b", "/a"}, false) == "c.cpp", "the order roots were registered in does not matter");
    check(make_relative_log_path("/a/bc/d.cpp", Roots{"/a/b"}, false) == "/a/bc/d.cpp", "a root only matches whole path segments");
    check(make_relative_log_path("/a/b/../c/d.cpp", Roots{"/a"}, false) == "c/d.cpp", ".. segments are folded before matching");
    check(make_relative_log_path("/a/./b//c.cpp", Roots{"/a/"}, false) == "b/c.cpp", ". segments, doubled and trailing separators are tolerated");
    check(make_relative_log_path("../../x/y.cpp", {}, false) == "../../x/y.cpp", "a relative path keeps its leading ..");
    check(make_relative_log_path("/a", Roots{"/a"}, false) == "/a", "the root itself is left alone");
    check(make_relative_log_path("D:\\other\\z.cpp", Roots{"C:/proj"}, true) == "D:/other/z.cpp", "a file under no root keeps its normalised path");
    check(log_relative_path("scripts\\a.py") == "scripts/a.py", "the registered-roots form normalises slashes too");

    // ---- the text the log file (and the console) show ----
    const std::filesystem::path log_path = std::filesystem::temp_directory_path() / "sturdy_log_location_test" / "location.log";
    std::error_code ignored;
    std::filesystem::remove_all(log_path.parent_path(), ignored);
    check(init_file_logging(log_path), "a log file opens");
    const SFT::u32 file_line = __LINE__ + 1;
    log_warn("to the file {}", 11);
    flush_logs();
    std::string text = read_all(log_path);
    const std::string expected = std::string("[") + kThisFile + ":" + std::to_string(file_line) + "] to the file 11";
    check(text.find(expected) != std::string::npos, "the log file shows [file:line] before the message; got: " + text);
    check(text.find('\\') == std::string::npos, "the log file never contains a backslash from a path");
    log_at(spdlog::level::warn, "no origin line", LogLocation{});
    flush_logs();
    text = read_all(log_path);
    check(text.find("] no origin line") != std::string::npos && text.find("[] no origin line") == std::string::npos, "a message with no origin leaves no empty brackets");
    set_log_location_in_output(false);
    const SFT::u32 hidden_line = __LINE__ + 1;
    log_warn("hidden location");
    flush_logs();
    text = read_all(log_path);
    check(text.find("] hidden location") != std::string::npos, "the message is still written with the location switched off");
    check(text.find(std::string("[") + kThisFile + ":" + std::to_string(hidden_line) + "]") == std::string::npos, "the location can be switched off in the text");
    const Seen *still_data = find("hidden location");
    check(still_data != nullptr && still_data->file == kThisFile, "switching the text off does not affect what sinks receive");
    set_log_location_in_output(true);

    remove_log_sink(sink);
    std::filesystem::remove_all(log_path.parent_path(), ignored);
    return g_failures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
