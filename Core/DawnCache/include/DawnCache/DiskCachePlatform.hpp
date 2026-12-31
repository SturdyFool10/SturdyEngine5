#pragma once

#include <memory>

// Dawn's disk cache for compiled shaders and pipelines, as a `dawn::platform::Platform` the WebGPU backend hands to Dawn when it creates its instance.
//
// This lives in its own small library (Core/DawnCache), outside Core's sources, on purpose. Dawn is built without RTTI, so a class derived from its
// `Platform` or `CachingInterface` has to be compiled without RTTI too, or the link fails on the base classes' missing type information. Core itself
// is built with RTTI, and in module mode every Core source imports the modules, which were built with it; clang does not allow a translation unit
// with RTTI off to load those. So the two derived classes are built here, in a translation unit that imports nothing from the engine, and Core only
// sees this header: standard library and a forward declaration, no engine module, no Dawn header. Nothing here is attached to a module, which is also
// why the header must stay out of the module interface (`Core/src`).

namespace dawn::platform {
    class Platform;
}

namespace SturdyDawn {

    /// Owns the `Platform` (and its caching interface). Dawn requires the platform to outlive every device that uses it, so keep this alive as long
    /// as the Dawn instance it was given to.
    class DiskCachePlatform {
      public:
        DiskCachePlatform();
        ~DiskCachePlatform();
        DiskCachePlatform(const DiskCachePlatform &) = delete;
        DiskCachePlatform &operator=(const DiskCachePlatform &) = delete;

        /// For `dawn::native::DawnInstanceDescriptor::platform`.
        [[nodiscard]] dawn::platform::Platform *platform() noexcept;

      private:
        struct Impl;
        std::unique_ptr<Impl> impl_;
    };

} // namespace SturdyDawn
