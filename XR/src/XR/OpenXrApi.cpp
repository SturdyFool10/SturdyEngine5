#include <XR/OpenXrApi.hpp>

#include <cstdlib>
#include <format>

namespace SFT::XR {

    Expected<OpenXrApi> OpenXrApi::load_global(PFN_xrGetInstanceProcAddr get_proc_addr) {
        if (get_proc_addr == nullptr) {
            return fail(ErrorKind::Unavailable, "no xrGetInstanceProcAddr");
        }
        OpenXrApi api;
        api.xrGetInstanceProcAddr = get_proc_addr;
        const auto resolve = [&](const char *name, auto &out) {
            PFN_xrVoidFunction function = nullptr;
            const XrResult result = get_proc_addr(XR_NULL_HANDLE, name, &function);
            out = XR_SUCCEEDED(result) ? reinterpret_cast<std::remove_reference_t<decltype(out)>>(function) : nullptr;
        };
        resolve("xrEnumerateInstanceExtensionProperties", api.xrEnumerateInstanceExtensionProperties);
        resolve("xrCreateInstance", api.xrCreateInstance);
        if (api.xrEnumerateInstanceExtensionProperties == nullptr || api.xrCreateInstance == nullptr) {
            return fail(ErrorKind::Unavailable, "the OpenXR loader does not provide xrCreateInstance / xrEnumerateInstanceExtensionProperties");
        }
        return api;
    }

    Expected<void> OpenXrApi::bind_instance(XrInstance instance) {
#define STURDY_XR_BIND(fn_name)                                                                                                                              \
    {                                                                                                                                                        \
        PFN_xrVoidFunction function = nullptr;                                                                                                               \
        const XrResult result = xrGetInstanceProcAddr(instance, #fn_name, &function);                                                                       \
        if (XR_FAILED(result) || function == nullptr) {                                                                                                      \
            return fail(ErrorKind::Unsupported, std::format("the OpenXR runtime does not provide {}", #fn_name), static_cast<i32>(result));                  \
        }                                                                                                                                                    \
        fn_name = reinterpret_cast<PFN_##fn_name>(function);                                                                                                 \
    }
        STURDY_XR_INSTANCE_FUNCTIONS(STURDY_XR_BIND)
#undef STURDY_XR_BIND
        return {};
    }

    Expected<OpenXrLoader> OpenXrLoader::open() {
        OpenXrLoader loader;
        std::string candidates[3];
        usize count = 0;
        if (const char *override_path = std::getenv("STURDY_OPENXR_LOADER"); override_path != nullptr && *override_path != '\0') {
            candidates[count++] = override_path;
        }
#if defined(_WIN32)
        candidates[count++] = "openxr_loader.dll";
#elif defined(__APPLE__)
        candidates[count++] = "libopenxr_loader.dylib";
#else
        candidates[count++] = "libopenxr_loader.so.1";
        candidates[count++] = "libopenxr_loader.so";
#endif
        std::string last_error;
        for (usize i = 0; i < count; ++i) {
            if (loader.library_.load(candidates[i])) {
                loader.get_proc_addr_ = loader.library_.symbol_as<PFN_xrGetInstanceProcAddr>("xrGetInstanceProcAddr");
                if (loader.get_proc_addr_ != nullptr) {
                    loader.path_ = candidates[i];
                    return loader;
                }
                last_error = std::format("{} has no xrGetInstanceProcAddr", candidates[i]);
                loader.library_.unload();
            } else {
                last_error = std::string{loader.library_.last_error().cpp_string_view()};
            }
        }
        return fail(ErrorKind::Unavailable, std::format("no OpenXR loader found ({})", last_error));
    }

    std::string describe_result(const OpenXrApi &api, XrInstance instance, XrResult result) {
        if (api.xrResultToString != nullptr && instance != XR_NULL_HANDLE) {
            char text[XR_MAX_RESULT_STRING_SIZE] = {};
            if (XR_SUCCEEDED(api.xrResultToString(instance, result, text)) && text[0] != '\0') {
                return std::format("{} ({})", text, static_cast<i32>(result));
            }
        }
        return std::format("XrResult {}", static_cast<i32>(result));
    }

    Error runtime_error(const OpenXrApi &api, XrInstance instance, XrResult result, std::string_view what) {
        const bool unsupported = result == XR_ERROR_FEATURE_UNSUPPORTED || result == XR_ERROR_FORM_FACTOR_UNSUPPORTED ||
                                 result == XR_ERROR_FORM_FACTOR_UNAVAILABLE ||
                                 result == XR_ERROR_VIEW_CONFIGURATION_TYPE_UNSUPPORTED || result == XR_ERROR_EXTENSION_NOT_PRESENT ||
                                 result == XR_ERROR_API_VERSION_UNSUPPORTED || result == XR_ERROR_FUNCTION_UNSUPPORTED;
        return Error{unsupported ? ErrorKind::Unsupported : ErrorKind::Runtime, static_cast<i32>(result),
                     std::format("{} failed: {}", what, describe_result(api, instance, result))};
    }

} // namespace SFT::XR
