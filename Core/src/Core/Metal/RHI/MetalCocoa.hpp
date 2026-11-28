#pragma once

// Objective-C++ only. The AppKit-facing half of the Metal backend, in its own translation unit because AppKit drags in Carbon's `relation()`
// function, which collides with the engine's `using std::relation;` (Foundation/Concepts.hpp). Nothing here may include engine headers, and no
// other Metal file may include AppKit.

#include <Core/Metal/RHI/MetalApple.hpp>

namespace SFT::Core::Metal::Cocoa {

    struct EdrHeadroom {
        double current = 1.0;
        double maximum = 1.0;
    };

    /// Returns the `CAMetalLayer` backing the content view of `ns_window` (an `NSWindow *`), installing one if the view has none. Runs on the
    /// main thread (synchronously, via GCD, when called from elsewhere).
    [[nodiscard]] CAMetalLayer *attach_metal_layer(void *ns_window);

    /// The extended-dynamic-range headroom of the screen `ns_window` is on.
    [[nodiscard]] EdrHeadroom edr_headroom(void *ns_window);

} // namespace SFT::Core::Metal::Cocoa
