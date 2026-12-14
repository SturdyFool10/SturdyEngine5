#pragma once

// `XR_EXT_debug_utils` (opt in with `InstanceDesc::opt_in_extensions` or `Feature::DebugUtils`): the runtime's own validation and diagnostic messages, delivered
// to a callback or the engine log, plus names for OpenXR objects and labelled regions of a frame so those messages (and tools like RenderDoc-for-XR) say which
// swapchain or action a message is about. Costs a little time per call in the runtime; leave it off in shipping builds.

#include <XR/Session.hpp>

#include <functional>
#include <memory>

namespace SFT::XR {

    enum class DebugSeverity : u32 { Verbose, Info, Warning, Error };

    struct DebugMessage {
        DebugSeverity severity = DebugSeverity::Info;
        /// "GENERAL", "VALIDATION", "PERFORMANCE" or "CONFORMANCE" (the type bits that were set), joined with '|'.
        std::string types;
        std::string message_id;
        std::string function;
        std::string text;
        /// Names of the objects the message is about, where the app named them.
        std::vector<std::string> object_names;
    };

    using DebugCallback = std::function<void(const DebugMessage &)>;

    /// A registered messenger. Move-only; destroy before the instance.
    class DebugMessenger {
      public:
        DebugMessenger() noexcept = default;
        ~DebugMessenger();
        DebugMessenger(const DebugMessenger &) = delete;
        DebugMessenger &operator=(const DebugMessenger &) = delete;
        DebugMessenger(DebugMessenger &&other) noexcept;
        DebugMessenger &operator=(DebugMessenger &&other) noexcept;

        /// Registers `callback` for messages at or above `minimum`.
        ///
        /// @param instance Instance with `XR_EXT_debug_utils` enabled.
        /// @param minimum The lowest severity delivered.
        /// @param callback Called from whichever thread the runtime logs on (not the caller's, necessarily); must not call back into OpenXR.
        ///
        /// @return The messenger, or `Unsupported`/the runtime's error.
        [[nodiscard]] static Expected<DebugMessenger> create(const Instance &instance, DebugSeverity minimum, DebugCallback callback);

        /// A messenger that writes everything into the engine log (errors and warnings at their level, the rest at trace).
        [[nodiscard]] static Expected<DebugMessenger> create_logging(const Instance &instance, DebugSeverity minimum = DebugSeverity::Warning);

        [[nodiscard]] bool valid() const noexcept { return handle_ != XR_NULL_HANDLE; }

      private:
        void destroy() noexcept;

        PFN_xrDestroyDebugUtilsMessengerEXT destroy_ = nullptr;
        XrDebugUtilsMessengerEXT handle_ = XR_NULL_HANDLE;
        std::unique_ptr<DebugCallback> callback_;
    };

    /// Names OpenXR objects and labels regions of a session's frame. All no-ops where `XR_EXT_debug_utils` is not enabled, so call sites need no checks.
    class DebugNames {
      public:
        DebugNames() noexcept = default;

        /// @param instance The instance.
        /// @param session The session (may be null/invalid for object naming only).
        [[nodiscard]] static DebugNames create(const Instance &instance, const Session *session);

        [[nodiscard]] bool active() const noexcept { return set_name_ != nullptr; }

        /// Names an object.
        ///
        /// @param object_type `XR_OBJECT_TYPE_*`.
        /// @param handle The object's handle as an integer.
        /// @param name The name shown in messages.
        void name_object(XrObjectType object_type, u64 handle, std::string_view name) const;

        /// Opens a labelled region on the session (shown by runtime/debug tools). Pair with `end_region`, or use `DebugRegion`. A no-op when debug utils is not enabled.
        void begin_region(std::string_view label) const;
        /// Closes the innermost region opened by `begin_region`. A no-op when debug utils is not enabled.
        void end_region() const;
        /// Drops a single point label into the session's debug timeline. A no-op when debug utils is not enabled.
        void insert_label(std::string_view label) const;

      private:
        const OpenXrApi *api_ = nullptr;
        XrInstance instance_ = XR_NULL_HANDLE;
        XrSession session_ = XR_NULL_HANDLE;
        PFN_xrSetDebugUtilsObjectNameEXT set_name_ = nullptr;
        PFN_xrSessionBeginDebugUtilsLabelRegionEXT begin_ = nullptr;
        PFN_xrSessionEndDebugUtilsLabelRegionEXT end_ = nullptr;
        PFN_xrSessionInsertDebugUtilsLabelEXT insert_ = nullptr;
    };

    /// A labelled region for the length of a scope.
    class DebugRegion {
      public:
        /// Opens the region now; `names` must outlive this object.
        DebugRegion(const DebugNames &names, std::string_view label) : names_(names) { names_.begin_region(label); }
        ~DebugRegion() { names_.end_region(); }
        DebugRegion(const DebugRegion &) = delete;
        DebugRegion &operator=(const DebugRegion &) = delete;

      private:
        const DebugNames &names_;
    };

} // namespace SFT::XR
