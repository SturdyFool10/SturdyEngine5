// The AppKit-facing half of the Metal backend (see MetalCocoa.hpp for why it is separate).
//
// EXPERIMENTAL: see plans/metal-backend.md.

#import <AppKit/AppKit.h>

#include <Core/Metal/RHI/MetalCocoa.hpp>

namespace SFT::Core::Metal::Cocoa {

    CAMetalLayer *attach_metal_layer(void *ns_window) {
        NSWindow *window = (__bridge NSWindow *)ns_window;
        __block CAMetalLayer *layer = nil;
        void (^attach)(void) = ^{
            NSView *view = window.contentView;
            if ([view.layer isKindOfClass:[CAMetalLayer class]]) {
                layer = (CAMetalLayer *)view.layer; // SDL made the window with a Metal view; use its layer.
            } else {
                layer = [CAMetalLayer layer];
                view.wantsLayer = YES;
                view.layer = layer;
            }
            layer.contentsScale = window.backingScaleFactor;
        };
        // AppKit view and layer changes belong on the main thread.
        if ([NSThread isMainThread]) {
            attach();
        } else {
            dispatch_sync(dispatch_get_main_queue(), attach);
        }
        return layer;
    }

    EdrHeadroom edr_headroom(void *ns_window) {
        NSWindow *window = (__bridge NSWindow *)ns_window;
        EdrHeadroom result;
        NSScreen *screen = window.screen;
        if (screen != nil) {
            result.current = screen.maximumExtendedDynamicRangeColorComponentValue;
            result.maximum = screen.maximumPotentialExtendedDynamicRangeColorComponentValue;
        }
        return result;
    }

} // namespace SFT::Core::Metal::Cocoa
