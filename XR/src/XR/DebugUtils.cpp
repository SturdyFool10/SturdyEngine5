#include <XR/DebugUtils.hpp>

#include <Foundation/Foundation.hpp>

namespace SFT::XR {

    namespace {

        XRAPI_ATTR XrBool32 XRAPI_CALL messenger_trampoline(XrDebugUtilsMessageSeverityFlagsEXT severity, XrDebugUtilsMessageTypeFlagsEXT types,
                                                            const XrDebugUtilsMessengerCallbackDataEXT *data, void *user) {
            const auto *callback = static_cast<const DebugCallback *>(user);
            if (callback == nullptr || !*callback || data == nullptr) {
                return XR_FALSE;
            }
            DebugMessage message;
            message.severity = (severity & XR_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT) != 0     ? DebugSeverity::Error
                               : (severity & XR_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT) != 0 ? DebugSeverity::Warning
                               : (severity & XR_DEBUG_UTILS_MESSAGE_SEVERITY_INFO_BIT_EXT) != 0    ? DebugSeverity::Info
                                                                                                   : DebugSeverity::Verbose;
            const auto add = [&](XrDebugUtilsMessageTypeFlagsEXT bit, const char *name) {
                if ((types & bit) != 0) {
                    message.types += message.types.empty() ? name : std::string("|") + name;
                }
            };
            add(XR_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT, "GENERAL");
            add(XR_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT, "VALIDATION");
            add(XR_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT, "PERFORMANCE");
            add(XR_DEBUG_UTILS_MESSAGE_TYPE_CONFORMANCE_BIT_EXT, "CONFORMANCE");
            message.message_id = data->messageId != nullptr ? data->messageId : "";
            message.function = data->functionName != nullptr ? data->functionName : "";
            message.text = data->message != nullptr ? data->message : "";
            for (u32 i = 0; i < data->objectCount; ++i) {
                if (data->objects != nullptr && data->objects[i].objectName != nullptr) {
                    message.object_names.emplace_back(data->objects[i].objectName);
                }
            }
            try {
                (*callback)(message);
            } catch (...) {
                // A callback must never unwind into the runtime.
            }
            return XR_FALSE; // XR_FALSE: do not abort the call that produced the message
        }

        [[nodiscard]] XrDebugUtilsMessageSeverityFlagsEXT severity_mask(DebugSeverity minimum) noexcept {
            XrDebugUtilsMessageSeverityFlagsEXT mask = XR_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
            if (minimum <= DebugSeverity::Warning) mask |= XR_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT;
            if (minimum <= DebugSeverity::Info) mask |= XR_DEBUG_UTILS_MESSAGE_SEVERITY_INFO_BIT_EXT;
            if (minimum <= DebugSeverity::Verbose) mask |= XR_DEBUG_UTILS_MESSAGE_SEVERITY_VERBOSE_BIT_EXT;
            return mask;
        }

    } // namespace

    DebugMessenger::~DebugMessenger() { destroy(); }

    DebugMessenger::DebugMessenger(DebugMessenger &&other) noexcept : destroy_(other.destroy_), handle_(other.handle_), callback_(std::move(other.callback_)) {
        other.handle_ = XR_NULL_HANDLE;
    }

    DebugMessenger &DebugMessenger::operator=(DebugMessenger &&other) noexcept {
        if (this != &other) {
            destroy();
            destroy_ = other.destroy_;
            handle_ = other.handle_;
            callback_ = std::move(other.callback_);
            other.handle_ = XR_NULL_HANDLE;
        }
        return *this;
    }

    void DebugMessenger::destroy() noexcept {
        if (handle_ != XR_NULL_HANDLE && destroy_ != nullptr) {
            (void)destroy_(handle_);
        }
        handle_ = XR_NULL_HANDLE;
    }

    Expected<DebugMessenger> DebugMessenger::create(const Instance &instance, DebugSeverity minimum, DebugCallback callback) {
        if (!instance.features().debug_utils) {
            return fail(ErrorKind::Unsupported, "XR_EXT_debug_utils is not enabled (it is opt-in: InstanceDesc::opt_in_extensions or Feature::DebugUtils)");
        }
        const auto create = instance.function<PFN_xrCreateDebugUtilsMessengerEXT>("xrCreateDebugUtilsMessengerEXT");
        DebugMessenger messenger;
        messenger.destroy_ = instance.function<PFN_xrDestroyDebugUtilsMessengerEXT>("xrDestroyDebugUtilsMessengerEXT");
        if (create == nullptr || messenger.destroy_ == nullptr) {
            return fail(ErrorKind::Unsupported, "the runtime enables XR_EXT_debug_utils but does not provide the messenger functions");
        }
        // The callback lives on the heap so its address, which the runtime holds, survives moves of the messenger.
        messenger.callback_ = std::make_unique<DebugCallback>(std::move(callback));
        XrDebugUtilsMessengerCreateInfoEXT info{XR_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT};
        info.messageSeverities = severity_mask(minimum);
        info.messageTypes = XR_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT | XR_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT | XR_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT |
                            XR_DEBUG_UTILS_MESSAGE_TYPE_CONFORMANCE_BIT_EXT;
        info.userCallback = &messenger_trampoline;
        info.userData = messenger.callback_.get();
        if (const XrResult result = create(instance.handle(), &info, &messenger.handle_); XR_FAILED(result)) {
            messenger.handle_ = XR_NULL_HANDLE;
            return std::unexpected(runtime_error(instance.api(), instance.handle(), result, "xrCreateDebugUtilsMessengerEXT"));
        }
        return messenger;
    }

    Expected<DebugMessenger> DebugMessenger::create_logging(const Instance &instance, DebugSeverity minimum) {
        return create(instance, minimum, [](const DebugMessage &message) {
            const std::string text = std::format("OpenXR {} [{}] {}: {}", message.types, message.message_id, message.function, message.text);
            switch (message.severity) {
                case DebugSeverity::Error: Foundation::log_error("{}", text); break;
                case DebugSeverity::Warning: Foundation::log_warn("{}", text); break;
                default: Foundation::log_trace("{}", text); break;
            }
        });
    }

    DebugNames DebugNames::create(const Instance &instance, const Session *session) {
        DebugNames names;
        if (!instance.features().debug_utils) {
            return names;
        }
        names.set_name_ = instance.function<PFN_xrSetDebugUtilsObjectNameEXT>("xrSetDebugUtilsObjectNameEXT");
        names.begin_ = instance.function<PFN_xrSessionBeginDebugUtilsLabelRegionEXT>("xrSessionBeginDebugUtilsLabelRegionEXT");
        names.end_ = instance.function<PFN_xrSessionEndDebugUtilsLabelRegionEXT>("xrSessionEndDebugUtilsLabelRegionEXT");
        names.insert_ = instance.function<PFN_xrSessionInsertDebugUtilsLabelEXT>("xrSessionInsertDebugUtilsLabelEXT");
        names.api_ = &instance.api();
        names.instance_ = instance.handle();
        if (session != nullptr && session->valid()) {
            names.session_ = session->handle();
        }
        return names;
    }

    void DebugNames::name_object(XrObjectType object_type, u64 handle, std::string_view name) const {
        if (set_name_ == nullptr) {
            return;
        }
        const std::string text(name);
        XrDebugUtilsObjectNameInfoEXT info{XR_TYPE_DEBUG_UTILS_OBJECT_NAME_INFO_EXT};
        info.objectType = object_type;
        info.objectHandle = handle;
        info.objectName = text.c_str();
        (void)set_name_(instance_, &info);
    }

    void DebugNames::begin_region(std::string_view label) const {
        if (begin_ == nullptr || session_ == XR_NULL_HANDLE) {
            return;
        }
        const std::string text(label);
        XrDebugUtilsLabelEXT info{XR_TYPE_DEBUG_UTILS_LABEL_EXT};
        info.labelName = text.c_str();
        (void)begin_(session_, &info);
    }

    void DebugNames::end_region() const {
        if (end_ != nullptr && session_ != XR_NULL_HANDLE) {
            (void)end_(session_);
        }
    }

    void DebugNames::insert_label(std::string_view label) const {
        if (insert_ == nullptr || session_ == XR_NULL_HANDLE) {
            return;
        }
        const std::string text(label);
        XrDebugUtilsLabelEXT info{XR_TYPE_DEBUG_UTILS_LABEL_EXT};
        info.labelName = text.c_str();
        (void)insert_(session_, &info);
    }

} // namespace SFT::XR
