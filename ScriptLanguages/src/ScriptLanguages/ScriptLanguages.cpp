#include <ScriptLanguages/ScriptLanguages.hpp>

// Which languages this build has is decided by CMake (STURDY_SCRIPT_*): a language that was not built is a function that says so, so a program can
// call `register_lua()` unconditionally and find out whether it did anything.

namespace SFT::ScriptLanguages {

#if !STURDY_SCRIPT_LUA
    bool register_lua(Engine::ScriptRegistry &) { return false; }
#endif
#if !STURDY_SCRIPT_JAVASCRIPT
    bool register_javascript(Engine::ScriptRegistry &) { return false; }
#endif
#if !STURDY_SCRIPT_PYTHON
    bool register_python(Engine::ScriptRegistry &) { return false; }
#endif

    std::vector<std::string> available_languages() {
        std::vector<std::string> names;
#if STURDY_SCRIPT_LUA
        names.emplace_back("lua");
#endif
#if STURDY_SCRIPT_JAVASCRIPT
        names.emplace_back("javascript");
#endif
#if STURDY_SCRIPT_PYTHON
        names.emplace_back("python");
#endif
        return names;
    }

    std::size_t register_available(Engine::ScriptRegistry &registry) {
        return static_cast<std::size_t>(register_lua(registry)) + static_cast<std::size_t>(register_javascript(registry)) +
               static_cast<std::size_t>(register_python(registry));
    }

} // namespace SFT::ScriptLanguages
