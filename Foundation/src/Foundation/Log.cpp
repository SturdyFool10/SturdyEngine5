// @pre
#include <Foundation/Log.hpp>

#include <spdlog/details/fmt_helper.h>
#include <spdlog/pattern_formatter.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <mutex>
#include <set>
#include <unordered_map>
#include <vector>

#ifndef STURDY_LOG_ENGINE_ROOT
#define STURDY_LOG_ENGINE_ROOT ""
#endif
// @code


namespace SFT::Foundation {

    namespace {

        /// Paths on Windows compare without regard to case.
#if defined(_WIN32)
        constexpr bool kCaseInsensitivePaths = true;
#else
        constexpr bool kCaseInsensitivePaths = false;
#endif

        /// Backslashes become `/`, duplicate and trailing separators and `.` segments go, `..` folds into the segment before it (a leading `..` of a
        /// relative path is kept).
        [[nodiscard]] std::string normalise_path(string_view file) {
            std::string text(file);
            std::replace(text.begin(), text.end(), '\\', '/');
            const bool absolute = !text.empty() && text.front() == '/';
            std::vector<string_view> parts;
            std::size_t start = 0;
            while (start <= text.size()) {
                std::size_t end = text.find('/', start);
                if (end == std::string::npos) {
                    end = text.size();
                }
                const string_view segment{text.data() + start, end - start};
                if (segment.empty() || segment == ".") {
                    // nothing to keep
                } else if (segment == "..") {
                    if (!parts.empty() && parts.back() != "..") {
                        parts.pop_back();
                    } else if (!absolute) {
                        parts.push_back(segment);
                    }
                } else {
                    parts.push_back(segment);
                }
                start = end + 1;
            }
            std::string out;
            if (absolute) {
                out.push_back('/');
            }
            for (std::size_t i = 0; i < parts.size(); ++i) {
                if (i != 0) {
                    out.push_back('/');
                }
                out.append(parts[i]);
            }
            return out;
        }

        [[nodiscard]] bool is_absolute_normalised(const std::string &path) noexcept {
            return (!path.empty() && path.front() == '/') || (path.size() >= 2 && std::isalpha(static_cast<unsigned char>(path[0])) != 0 && path[1] == ':');
        }

        [[nodiscard]] bool starts_with(const std::string &path, const std::string &prefix, bool case_insensitive) noexcept {
            if (path.size() < prefix.size()) {
                return false;
            }
            for (std::size_t i = 0; i < prefix.size(); ++i) {
                char a = path[i];
                char b = prefix[i];
                if (case_insensitive) {
                    a = static_cast<char>(std::tolower(static_cast<unsigned char>(a)));
                    b = static_cast<char>(std::tolower(static_cast<unsigned char>(b)));
                }
                if (a != b) {
                    return false;
                }
            }
            return true;
        }

        /// The registered project roots. Starts with the engine's own checkout; `version` changes whenever a root is added so cached resolutions made
        /// before it are redone.
        struct RootRegistry {
            std::mutex mutex;
            std::vector<std::string> roots;
            std::atomic<u64> version{1};
        };

        [[nodiscard]] RootRegistry &root_registry() {
            static RootRegistry *registry = [] {
                auto *created = new RootRegistry(); // leaked: logging can run during static destruction
                if (const std::string engine_root = normalise_path(STURDY_LOG_ENGINE_ROOT); is_absolute_normalised(engine_root)) {
                    created->roots.push_back(engine_root);
                }
                return created;
            }();
            return *registry;
        }

        /// Process-lifetime storage for resolved strings, so a `const char *` handed to spdlog (which may keep it until a sink has run) never dangles.
        [[nodiscard]] const char *intern(const std::string &text) {
            static std::mutex mutex;
            static auto *store = new std::set<std::string>(); // node-based: pointers stay valid; leaked on purpose
            const std::lock_guard lock(mutex);
            return store->insert(text).first->c_str();
        }

        [[nodiscard]] std::string resolve_with_current_roots(string_view file) {
            std::vector<std::string> roots;
            {
                RootRegistry &registry = root_registry();
                const std::lock_guard lock(registry.mutex);
                roots = registry.roots;
            }
            return make_relative_log_path(file, roots, kCaseInsensitivePaths);
        }

        /// Resolutions made by this thread, valid while the root registry's version is unchanged. Keyed by the compiler's `file_name()` pointer (a
        /// string literal: one per file and compilation unit) so a call site costs one hash lookup, with no lock and no allocation. The entry also
        /// keeps the text it was made from and a hit is checked against it: a hot-reloaded module that was unloaded can leave its literals' addresses
        /// to a different module's, and a bare pointer would then name the wrong file.
        struct ThreadCache {
            struct Entry {
                std::string raw;
                const char *resolved = "";
            };
            u64 version = 0;
            std::unordered_map<const char *, Entry> by_pointer;
            std::unordered_map<std::string, const char *> by_text;
        };

        [[nodiscard]] ThreadCache &thread_cache() {
            thread_local ThreadCache cache;
            const u64 version = root_registry().version.load(std::memory_order_relaxed);
            if (cache.version != version) {
                cache.by_pointer.clear();
                cache.by_text.clear();
                cache.version = version;
            }
            return cache;
        }

        [[nodiscard]] const char *resolved_path_for(const char *file) {
            if (file == nullptr || *file == '\0') {
                return "";
            }
            ThreadCache &cache = thread_cache();
            if (const auto found = cache.by_pointer.find(file); found != cache.by_pointer.end() && found->second.raw == file) {
                return found->second.resolved;
            }
            const char *interned = intern(resolve_with_current_roots(file));
            cache.by_pointer.insert_or_assign(file, ThreadCache::Entry{file, interned});
            return interned;
        }

        [[nodiscard]] const char *resolved_path_for_text(string_view file) {
            if (file.empty()) {
                return "";
            }
            ThreadCache &cache = thread_cache();
            const std::string key(file);
            if (const auto found = cache.by_text.find(key); found != cache.by_text.end()) {
                return found->second;
            }
            const char *interned = intern(resolve_with_current_roots(file));
            cache.by_text.emplace(key, interned);
            return interned;
        }

        std::atomic<bool> g_location_in_output{true};

        /// `[file:line] ` in front of the message, or nothing when the origin is unknown. A pattern flag rather than spdlog's own `%g:%#` so a message
        /// with no origin leaves no empty brackets behind.
        class LocationFlag final : public spdlog::custom_flag_formatter {
          public:
            void format(const spdlog::details::log_msg &msg, const std::tm &, spdlog::memory_buf_t &dest) override {
                if (!g_location_in_output.load(std::memory_order_relaxed) || msg.source.filename == nullptr || *msg.source.filename == '\0') {
                    return;
                }
                dest.push_back('[');
                spdlog::details::fmt_helper::append_string_view(msg.source.filename, dest);
                if (msg.source.line > 0) {
                    dest.push_back(':');
                    spdlog::details::fmt_helper::append_int(msg.source.line, dest);
                }
                dest.push_back(']');
                dest.push_back(' ');
            }

            [[nodiscard]] std::unique_ptr<custom_flag_formatter> clone() const override { return std::make_unique<LocationFlag>(); }
        };

        /// spdlog's own default layout (colored level included) with the location after it.
        [[nodiscard]] std::unique_ptr<spdlog::formatter> make_formatter() {
            auto formatter = std::make_unique<spdlog::pattern_formatter>();
            formatter->add_flag<LocationFlag>('*').set_pattern("[%Y-%m-%d %H:%M:%S.%e] [%^%l%$] %*%v");
            return formatter;
        }

        void ensure_formatter() noexcept {
            static const bool installed = [] {
                try {
                    spdlog::set_formatter(make_formatter());
                } catch (...) {
                }
                return true;
            }();
            (void)installed;
        }

    } // namespace

    std::string make_relative_log_path(string_view file, std::span<const std::string> roots, bool case_insensitive) noexcept {
        try {
            const std::string path = normalise_path(file);
            std::size_t strip = 0;
            for (const std::string &raw_root : roots) {
                const std::string root = normalise_path(raw_root);
                if (root.empty() || path.size() <= root.size() || path[root.size()] != '/' || !starts_with(path, root, case_insensitive)) {
                    continue;
                }
                strip = std::max(strip, root.size() + 1);
            }
            return strip != 0 ? path.substr(strip) : path;
        } catch (...) {
            return std::string(file);
        }
    }

    void add_log_project_root(string_view path) noexcept {
        try {
            const std::string root = normalise_path(path);
            if (!is_absolute_normalised(root)) {
                return;
            }
            RootRegistry &registry = root_registry();
            {
                const std::lock_guard lock(registry.mutex);
                if (std::find(registry.roots.begin(), registry.roots.end(), root) == registry.roots.end()) {
                    registry.roots.push_back(root);
                }
            }
            registry.version.fetch_add(1, std::memory_order_relaxed);
        } catch (...) {
        }
    }

    std::string log_relative_path(string_view file) noexcept {
        try {
            return resolve_with_current_roots(file);
        } catch (...) {
            return std::string(file);
        }
    }

    void set_log_location_in_output(bool enabled) noexcept { g_location_in_output.store(enabled, std::memory_order_relaxed); }

    void log_at(spdlog::level::level_enum level, string_view message, const LogLocation &where) noexcept {
        try {
            ensure_formatter();
            const auto logger = ::spdlog::default_logger_raw();
            if (logger == nullptr || !logger->should_log(level)) {
                return;
            }
            const char *file = where.known() ? resolved_path_for_text(where.file) : "";
            const char *function = where.function.empty() ? "" : intern(std::string(where.function));
            logger->log(spdlog::source_loc{*file != '\0' ? file : nullptr, static_cast<int>(where.line), *function != '\0' ? function : nullptr}, level, message);
        } catch (...) {
        }
    }

    namespace detail {

        bool log_enabled(spdlog::level::level_enum level) noexcept {
            try {
                ensure_formatter();
                const auto logger = ::spdlog::default_logger_raw();
                return logger != nullptr && logger->should_log(level);
            } catch (...) {
                return false;
            }
        }

        spdlog::source_loc to_source_loc(const std::source_location &where) noexcept {
            try {
                const char *file = resolved_path_for(where.file_name());
                return spdlog::source_loc{*file != '\0' ? file : nullptr, static_cast<int>(where.line()), where.function_name()};
            } catch (...) {
                return spdlog::source_loc{where.file_name(), static_cast<int>(where.line()), where.function_name()};
            }
        }

        void emit(spdlog::level::level_enum level, const std::source_location &where, string_view message) noexcept {
            try {
                if (!log_enabled(level)) {
                    return;
                }
                ::spdlog::default_logger_raw()->log(to_source_loc(where), level, message);
            } catch (...) {
            }
        }

    } // namespace detail

    /// Logs the supplied or associated value/state using the supplied arguments and current state.
    ///
    /// @param level `level` value used by the operation.
    /// @param message Text consumed by the operation.
    /// @param where The call site.
    ///
    /// @note This function does not throw exceptions.
    void log(spdlog::level::level_enum level, string_view message, std::source_location where) noexcept { detail::emit(level, where, message); }

    /// Logs trace using the supplied arguments and current state.
    ///
    /// @param message Text consumed by the operation.
    /// @param where The call site.
    ///
    /// @note This function does not throw exceptions.
    void log_trace(string_view message, std::source_location where) noexcept { detail::emit(spdlog::level::trace, where, message); }

    /// Logs debug using the supplied arguments and current state.
    ///
    /// @param message Text consumed by the operation.
    /// @param where The call site.
    ///
    /// @note This function does not throw exceptions.
    void log_debug(string_view message, std::source_location where) noexcept { detail::emit(spdlog::level::trace, where, message); }

    /// Logs info using the supplied arguments and current state.
    ///
    /// @param message Text consumed by the operation.
    /// @param where The call site.
    ///
    /// @note This function does not throw exceptions.
    void log_info(string_view message, std::source_location where) noexcept { detail::emit(spdlog::level::trace, where, message); }

    /// Logs warn using the supplied arguments and current state.
    ///
    /// @param message Text consumed by the operation.
    /// @param where The call site.
    ///
    /// @note This function does not throw exceptions.
    void log_warn(string_view message, std::source_location where) noexcept { detail::emit(spdlog::level::warn, where, message); }

    /// Logs error using the supplied arguments and current state.
    ///
    /// @param message Text consumed by the operation.
    /// @param where The call site.
    ///
    /// @note This function does not throw exceptions.
    void log_error(string_view message, std::source_location where) noexcept { detail::emit(spdlog::level::err, where, message); }

    /// Logs diagnostic using the supplied arguments and current state.
    ///
    /// @param diagnostic `diagnostic` value used by the operation.
    /// @param where The call site.
    ///
    /// @note This function does not throw exceptions.
    void log_diagnostic(const ConsoleDiagnostic &diagnostic, std::source_location where) noexcept {
        detail::emit(diagnostic_log_level(diagnostic.severity), where, format_console_diagnostic(diagnostic));
    }

    /// Flushes logs.
    ///
    /// @note This function does not throw exceptions.
    void flush_logs() noexcept {
        try {
            if (const auto logger = ::spdlog::default_logger()) {
                logger->flush();
            }
        } catch (...) {
        }
    }

    /// Initializes file logging for use.
    ///
    /// @param log_file_path Filesystem path identifying the target resource.
    /// @param max_file_size_bytes Size of the relevant data in bytes.
    /// @param max_rotated_files `max_rotated_files` value used by the operation.
    ///
    /// @return Returns the boolean result of the operation.
    /// @note This function does not throw exceptions.
    bool init_file_logging(
        const std::filesystem::path &log_file_path,
        std::size_t max_file_size_bytes,
        std::size_t max_rotated_files) noexcept {
        try {
            ensure_formatter();
            std::error_code ec;
            std::filesystem::create_directories(log_file_path.parent_path(), ec);

            const auto file_sink = std::make_shared<spdlog::sinks::rotating_file_sink_mt>(
                log_file_path.string(), max_file_size_bytes, max_rotated_files);
            file_sink->set_level(spdlog::level::trace);
            file_sink->set_formatter(make_formatter()); // set_formatter on the logger only reached the sinks it had at the time

            const auto logger = ::spdlog::default_logger();
            if (!logger) {
                return false;
            }
            logger->sinks().push_back(file_sink);
            logger->flush_on(spdlog::level::warn);
            return true;
        } catch (...) {
            return false;
        }
    }

} // namespace SFT::Foundation
