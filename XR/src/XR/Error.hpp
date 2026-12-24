#pragma once

#include <Foundation/Types.hpp>
#include <Foundation/UString.hpp>

#include <expected>
#include <string>
#include <utility>

namespace SFT::XR {

    /// Why an XR call did not produce a result.
    enum class ErrorKind : u32 {
        /// There is no OpenXR loader, or no runtime behind it, on this machine. An ordinary outcome, not a fault: the application runs without VR.
        Unavailable,
        /// The runtime refused a call; `Error::result` is the `XrResult`.
        Runtime,
        /// A call the runtime does not support here (a missing extension, an unsupported form factor or view configuration).
        Unsupported,
        /// The caller broke the call order this package enforces before the runtime sees it (for example `begin_frame` without `wait_frame`).
        Contract,
    };

    /// A failure with the runtime's own words attached.
    struct Error {
        ErrorKind kind = ErrorKind::Runtime;
        /// The `XrResult` for `ErrorKind::Runtime`; 0 otherwise.
        i32 result = 0;
        UString message;
    };

    /// A value or an `Error`.
    template <class T>
    using Expected = std::expected<T, Error>;

    /// Makes the `unexpected` form of an `Error`.
    ///
    /// @param kind What kind of failure.
    /// @param message Description, including the failing call.
    /// @param result `XrResult` for runtime failures.
    ///
    /// @return Something convertible to any `Expected<T>`.
    [[nodiscard]] inline std::unexpected<Error> fail(ErrorKind kind, UString message, i32 result = 0) {
        return std::unexpected<Error>(Error{kind, result, std::move(message)});
    }

} // namespace SFT::XR
