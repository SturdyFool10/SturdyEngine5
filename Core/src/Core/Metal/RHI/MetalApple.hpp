#pragma once

// Objective-C++ only. The one place Apple's headers are imported for the Metal backend.
//
// Apple's Foundation pulls in CoreServices -> Carbon, whose fp.h declares a global function `relation()`. The engine's Foundation/Concepts.hpp
// has `using std::relation;` at global scope, and the two cannot coexist. Renaming Carbon's function while Apple's headers are read costs
// nothing (nobody here calls it) and avoids touching the engine's own naming.

#define relation apple_carbon_relation
#import <Metal/Metal.h>
#import <QuartzCore/CAMetalLayer.h>
#import <QuartzCore/CAEDRMetadata.h>
#undef relation
