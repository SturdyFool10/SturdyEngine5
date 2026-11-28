#pragma once

#include <RHI/HandlePool.hpp>
#include <Foundation/Foundation.hpp>

#pragma region Imports
#include <atomic>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#pragma endregion

#include <Async/Mutex.hpp>
#include <RHI/Error.hpp>

#include <webgpu/webgpu.h>

namespace SFT::Core::WebGpu {

    /// Wraps a `std::string_view` as the `WGPUStringView` the current webgpu.h expects everywhere a
    /// string is passed.
    ///
    /// WebGPU moved from null-terminated `const char *` to an explicit pointer+length pair, and an
    /// empty view must be spelled as `{nullptr, WGPU_STRLEN}` rather than `{"", 0}` for the
    /// "absent" cases (labels, entry points) — Dawn distinguishes "no string" from "empty string".
    ///
    /// @param text `text` value used by the operation.
    ///
    /// @return Returns the value produced by the operation.
    /// @note This function does not throw exceptions.
    [[nodiscard]] inline WGPUStringView wgpu_string(std::string_view text) noexcept {
        if (text.empty()) {
            return WGPUStringView{nullptr, WGPU_STRLEN};
        }
        return WGPUStringView{text.data(), text.size()};
    }

    /// Wraps a possibly-null C string as a `WGPUStringView`.
    ///
    /// @param text `text` value used by the operation.
    ///
    /// @return Returns the value produced by the operation.
    /// @note This function does not throw exceptions.
    [[nodiscard]] inline WGPUStringView wgpu_string(const char *text) noexcept {
        return text != nullptr ? wgpu_string(std::string_view{text}) : WGPUStringView{nullptr, WGPU_STRLEN};
    }

    /// Copies a `WGPUStringView` out into an owned string. Dawn returns views into storage it owns
    /// and may reuse, so anything kept past the call that produced it has to be copied.
    ///
    /// @param view `view` value used by the operation.
    ///
    /// @return Returns the value produced by the operation.
    /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
    [[nodiscard]] inline std::string to_string(WGPUStringView view) {
        if (view.data == nullptr || view.length == WGPU_STRLEN) {
            return view.data != nullptr ? std::string{view.data} : std::string{};
        }
        return std::string{view.data, view.length};
    }

    /// Builds the RHI error returned when a caller asks this backend for something WebGPU itself
    /// does not have.
    ///
    /// Kept as one function so every such refusal reads the same way and names the feature rather
    /// than failing generically — a caller that lands on one of these needs to know it is a
    /// property of WebGPU, not a gap in this implementation that a later patch might fill.
    ///
    /// @param what The capability the caller asked for.
    ///
    /// @return Returns the error alternative describing why the operation failed.
    /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
    [[nodiscard]] RHI::RhiError unsupported_by_webgpu(std::string_view what);

    /// Builds the RHI error for a WebGPU call that failed at runtime.
    ///
    /// @param what The operation that failed.
    /// @param detail Backend-supplied detail, if any.
    ///
    /// @return Returns the error alternative describing why the operation failed.
    /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
    [[nodiscard]] RHI::RhiError webgpu_error(std::string_view what, std::string_view detail = {});

    /// Maps RHI handles to the WebGPU objects behind them.
    ///
    /// The same table every backend uses (`RHI/HandlePool.hpp`): RHI handles are opaque integers, and the renderer records command buffers
    /// from several threads that all resolve handles, so a lookup takes no lock (inserts and erases serialize among themselves).
    template <typename HandleT, typename Stored>
    using WebGpuResourcePool = RHI::HandlePool<HandleT, Stored>;

} // namespace SFT::Core::WebGpu
