#pragma once

// The OpenXR entry points the engine uses, as plain function pointers. Nothing here links against OpenXR: the loader library is opened at run time
// (`OpenXrLoader`) or a table is filled by hand (the tests' fake runtime), and every layer above only ever calls through this table.

#include <XR/Error.hpp>

#include <Foundation/DynamicLibrary.hpp>

#include <openxr/openxr.h>

#include <string>
#include <string_view>

// The instance-level functions every session needs. Each is resolved with `xrGetInstanceProcAddr` once the instance exists.
#define STURDY_XR_INSTANCE_FUNCTIONS(X)                                                                                                                      \
    X(xrDestroyInstance)                                                                                                                                     \
    X(xrGetInstanceProperties)                                                                                                                               \
    X(xrPollEvent)                                                                                                                                           \
    X(xrResultToString)                                                                                                                                      \
    X(xrGetSystem)                                                                                                                                           \
    X(xrGetSystemProperties)                                                                                                                                 \
    X(xrEnumerateViewConfigurations)                                                                                                                         \
    X(xrEnumerateViewConfigurationViews)                                                                                                                     \
    X(xrEnumerateEnvironmentBlendModes)                                                                                                                      \
    X(xrCreateSession)                                                                                                                                       \
    X(xrDestroySession)                                                                                                                                      \
    X(xrEnumerateReferenceSpaces)                                                                                                                            \
    X(xrCreateReferenceSpace)                                                                                                                                \
    X(xrDestroySpace)                                                                                                                                        \
    X(xrEnumerateSwapchainFormats)                                                                                                                           \
    X(xrCreateSwapchain)                                                                                                                                     \
    X(xrDestroySwapchain)                                                                                                                                    \
    X(xrEnumerateSwapchainImages)                                                                                                                            \
    X(xrAcquireSwapchainImage)                                                                                                                               \
    X(xrWaitSwapchainImage)                                                                                                                                  \
    X(xrReleaseSwapchainImage)                                                                                                                               \
    X(xrBeginSession)                                                                                                                                        \
    X(xrEndSession)                                                                                                                                          \
    X(xrRequestExitSession)                                                                                                                                  \
    X(xrWaitFrame)                                                                                                                                           \
    X(xrBeginFrame)                                                                                                                                          \
    X(xrEndFrame)                                                                                                                                            \
    X(xrLocateViews)                                                                                                                                         \
    X(xrLocateSpace)                                                                                                                                         \
    X(xrStringToPath)                                                                                                                                        \
    X(xrPathToString)                                                                                                                                        \
    X(xrCreateActionSet)                                                                                                                                     \
    X(xrDestroyActionSet)                                                                                                                                    \
    X(xrCreateAction)                                                                                                                                        \
    X(xrDestroyAction)                                                                                                                                       \
    X(xrSuggestInteractionProfileBindings)                                                                                                                   \
    X(xrAttachSessionActionSets)                                                                                                                             \
    X(xrSyncActions)                                                                                                                                         \
    X(xrGetActionStateBoolean)                                                                                                                               \
    X(xrGetActionStateFloat)                                                                                                                                 \
    X(xrGetActionStateVector2f)                                                                                                                              \
    X(xrGetActionStatePose)                                                                                                                                  \
    X(xrCreateActionSpace)                                                                                                                                   \
    X(xrGetCurrentInteractionProfile)                                                                                                                        \
    X(xrApplyHapticFeedback)                                                                                                                                 \
    X(xrStopHapticFeedback)

namespace SFT::XR {

    /// The OpenXR functions in use. Filled by `OpenXrApi::load_global` (functions that exist before an instance) and `OpenXrApi::bind_instance`.
    struct OpenXrApi {
        PFN_xrGetInstanceProcAddr xrGetInstanceProcAddr = nullptr;
        PFN_xrEnumerateInstanceExtensionProperties xrEnumerateInstanceExtensionProperties = nullptr;
        PFN_xrCreateInstance xrCreateInstance = nullptr;
#define STURDY_XR_DECLARE_MEMBER(name) PFN_##name name = nullptr;
        STURDY_XR_INSTANCE_FUNCTIONS(STURDY_XR_DECLARE_MEMBER)
#undef STURDY_XR_DECLARE_MEMBER

        /// Resolves the functions that exist without an instance.
        ///
        /// @param get_proc_addr `xrGetInstanceProcAddr` from the loader (or a fake runtime).
        ///
        /// @return The table with only the global functions set, or why it could not be built.
        [[nodiscard]] static Expected<OpenXrApi> load_global(PFN_xrGetInstanceProcAddr get_proc_addr);

        /// Resolves every instance-level function this package calls.
        ///
        /// @param instance The created instance.
        ///
        /// @return Success, or an error naming the first function the runtime did not provide.
        [[nodiscard]] Expected<void> bind_instance(XrInstance instance);
    };

    /// The OpenXR loader, opened at run time. Absent loaders are an ordinary result (`ErrorKind::Unavailable`).
    class OpenXrLoader {
      public:
        /// Opens the platform's OpenXR loader library: the path in `STURDY_OPENXR_LOADER` if set, else the library's usual name.
        ///
        /// @return The open loader, or `Unavailable` when no loader is installed.
        [[nodiscard]] static Expected<OpenXrLoader> open();

        /// The loader's `xrGetInstanceProcAddr`.
        ///
        /// @note This function does not throw exceptions.
        [[nodiscard]] PFN_xrGetInstanceProcAddr get_proc_addr() const noexcept { return get_proc_addr_; }

        /// The file the loader was opened from.
        ///
        /// @note This function does not throw exceptions.
        [[nodiscard]] const std::string &path() const noexcept { return path_; }

      private:
        Foundation::DynamicLibrary library_;
        PFN_xrGetInstanceProcAddr get_proc_addr_ = nullptr;
        std::string path_;
    };

    /// `XrResult` as text, falling back to the number when no instance is available to ask.
    ///
    /// @param api Table to ask (may have no instance-level functions yet).
    /// @param instance Instance for `xrResultToString`, or `XR_NULL_HANDLE`.
    /// @param result The result.
    ///
    /// @return For example `XR_ERROR_GRAPHICS_DEVICE_INVALID (-38)`.
    [[nodiscard]] std::string describe_result(const OpenXrApi &api, XrInstance instance, XrResult result);

    /// An `Error` for a failed call: `<what> failed: <result text>`.
    ///
    /// @param api Table used to name the result.
    /// @param instance Instance for naming, or `XR_NULL_HANDLE`.
    /// @param result The failing result.
    /// @param what The call that failed.
    ///
    /// @return A runtime `Error` (or `Unsupported` for the "not supported" results).
    [[nodiscard]] Error runtime_error(const OpenXrApi &api, XrInstance instance, XrResult result, std::string_view what);

} // namespace SFT::XR
