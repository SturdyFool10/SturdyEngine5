// Package plugin is the safe layer for writing a Sturdy Engine plugin in Go: the cgo trampolines the generated binding cannot provide (a Go function cannot be a C
// callback), a Module interface, and the entry-point plumbing.
//
// A plugin is a shared library the engine loads (`sturdy_plugin_load`). Build it with `-buildmode=c-shared -tags sturdy_plugin` and export the one function the engine
// looks for from your `main` package (Go only allows //export in package main):
//
//	package main
//
//	import (
//		"unsafe"
//
//		"github.com/SturdyFool10/SturdyEngine5/FFI/bindings/go/plugin"
//		"github.com/SturdyFool10/SturdyEngine5/FFI/bindings/go/sturdy"
//	)
//
//	type hud struct{}
//
//	func (hud) OnEngineInitialized(sturdy.Engine) bool { return true }
//	func (hud) OnShutdown(sturdy.Engine)               {}
//
//	//export sturdy_plugin_entry
//	func sturdy_plugin_entry(host unsafe.Pointer, reason int32, state unsafe.Pointer) int32 {
//		return plugin.Entry(host, reason, state, func(h plugin.Host) error {
//			h.SetInfo("go", "hud", "1.0")
//			return h.AddModule("hud", nil, hud{})
//		})
//	}
//
//	func main() {}
//
// Rules this layer keeps for you: nothing handed to the engine contains a Go pointer (a module is reached through a `runtime/cgo.Handle` stored in C memory);
// a panic in a module callback is recovered and reported as "failed" instead of crossing into the engine; the handle is released when the engine destroys the module.
// A Go runtime cannot be unloaded, so a Go plugin is never hot-reloaded in place: restart the application.
package plugin

/*
#cgo CFLAGS: -I${SRCDIR}/../../../src
#include <FFI/Sturdy.h>
#include <stdlib.h>
#include <string.h>

extern uint8_t goPluginInitialized(SturdyEngine, void *);
extern void goPluginShutdown(SturdyEngine, void *);
extern void goPluginDestroy(void *);

// cgo cannot call a C function pointer, so the calls through SturdyPluginHost go through these.
static inline int plugin_add_module(const SturdyPluginHost *host, const SturdyGameModule *module) { return host->add_module(host->context, module); }
static inline int plugin_set_info(const SturdyPluginHost *host, const char *language, const char *name, const char *version) {
    return host->set_info(host->context, language, name, version);
}
static inline void plugin_set_state(const SturdyPluginHost *host, void *state) { host->set_state(host->context, state); }

// Builds and registers one module: names are copied by the engine, user_data (the handle cell) is owned by it from here on.
static inline int plugin_register(const SturdyPluginHost *host, const char *name, const char **after, uint32_t after_count, void *user_data, int overlay_only,
                                  int wants_initialized, int wants_shutdown) {
    SturdyGameModule module;
    memset(&module, 0, sizeof module);
    module.struct_size = (uint32_t)sizeof module;
    module.name = name;
    module.after = after;
    module.after_count = after_count;
    module.contributes_scene = overlay_only ? STURDY_FALSE : STURDY_TRUE;
    module.logic.struct_size = (uint32_t)sizeof module.logic;
    module.logic.user_data = user_data;
    if (wants_initialized) module.logic.on_engine_initialized = goPluginInitialized;
    if (wants_shutdown) module.logic.on_shutdown = goPluginShutdown;
    module.logic.destroy = goPluginDestroy;
    return host->add_module(host->context, &module);
}
*/
import "C"

import (
	"errors"
	"fmt"
	"os"
	"runtime/cgo"
	"unsafe"

	"github.com/SturdyFool10/SturdyEngine5/FFI/bindings/go/sturdy"
)

// Module is one game module of a plugin: what the engine calls it for. The engine starts modules in dependency order, in one game shared with modules written
// in other languages.
type Module interface {
	// OnEngineInitialized runs once after the engine and its first window are live, before any frame. Return false to abort the start.
	OnEngineInitialized(engine sturdy.Engine) bool
	// OnShutdown runs once during teardown, before the engine is destroyed.
	OnShutdown(engine sturdy.Engine)
}

// Destroyer is an optional interface of a Module: OnDestroy runs exactly once when the engine destroys the module (after OnShutdown, or without it if the game
// never started), the place to release what the module holds.
type Destroyer interface {
	OnDestroy()
}

// Host is the plugin's view of the engine while its entry point handles LOAD.
type Host struct {
	c *C.SturdyPluginHost
}

// SetInfo describes the plugin (shown by `sturdy_plugin_language` / `sturdy_plugin_name`). Any argument may be empty.
func (h Host) SetInfo(language, name, version string) {
	cl, cn, cv := C.CString(language), C.CString(name), C.CString(version)
	defer C.free(unsafe.Pointer(cl))
	defer C.free(unsafe.Pointer(cn))
	defer C.free(unsafe.Pointer(cv))
	C.plugin_set_info(h.c, cl, cn, cv)
}

// AddModule registers a module named `name`, started after every module in `after` (the engine reports unknown names and cycles when the game starts). The
// plugin's names must be unique. The module is destroyed exactly once by the engine, even if the plugin is never started.
func (h Host) AddModule(name string, after []string, module Module) error {
	return h.add(name, after, module, false)
}

// AddOverlayModule is AddModule for a module that only draws overlays and never supplies the scene.
func (h Host) AddOverlayModule(name string, after []string, module Module) error {
	return h.add(name, after, module, true)
}

func (h Host) add(name string, after []string, module Module, overlay bool) error {
	cname := C.CString(name)
	defer C.free(unsafe.Pointer(cname))
	var cafter **C.char
	var strings []*C.char
	if len(after) > 0 {
		array := (**C.char)(C.malloc(C.size_t(len(after)) * C.size_t(unsafe.Sizeof(uintptr(0)))))
		defer C.free(unsafe.Pointer(array))
		slots := unsafe.Slice(array, len(after))
		for i, dependency := range after {
			s := C.CString(dependency)
			strings = append(strings, s)
			slots[i] = s
		}
		defer func() {
			for _, s := range strings {
				C.free(unsafe.Pointer(s))
			}
		}()
		cafter = array
	}
	// The module lives behind a handle stored in a cell of C memory: the engine keeps the cell's address, never a Go pointer.
	cell := (*C.uintptr_t)(C.malloc(C.size_t(unsafe.Sizeof(C.uintptr_t(0)))))
	*cell = C.uintptr_t(cgo.NewHandle(module))
	overlayFlag := 0
	if overlay {
		overlayFlag = 1
	}
	status := C.plugin_register(h.c, cname, (**C.char)(unsafe.Pointer(cafter)), C.uint32_t(len(after)), unsafe.Pointer(cell), C.int(overlayFlag), 1, 1)
	if status != C.STURDY_OK {
		// The engine took nothing: the cell is still ours.
		cgo.Handle(*cell).Delete()
		C.free(unsafe.Pointer(cell))
		return fmt.Errorf("sturdy: add_module(%q) failed with status %d", name, int(status))
	}
	return nil
}

// PriorState is the state the previous generation of this plugin stored with SetState (or nil). Ownership moves to this generation.
func (h Host) PriorState() unsafe.Pointer { return h.c.prior_state }

// SetState stores plain data (C memory, no pointers into this library) to hand to the next generation.
func (h Host) SetState(state unsafe.Pointer) { C.plugin_set_state(h.c, state) }

// Path is the library being loaded.
func (h Host) Path() string { return C.GoString(h.c.path) }

// ABI is the engine's C ABI version.
func (h Host) ABI() (major, minor uint32) { return uint32(h.c.abi_major), uint32(h.c.abi_minor) }

const (
	reasonLoad   = 1
	reasonUnload = 2
)

// Entry implements `sturdy_plugin_entry` for you. Call it from your exported function with the three arguments it received; `load` describes the plugin and adds
// its modules while the engine is loading it. It returns the status the engine expects: STURDY_OK, or an error status when `load` fails or panics.
func Entry(host unsafe.Pointer, reason int32, state unsafe.Pointer, load func(Host) error) (status int32) {
	defer func() {
		if r := recover(); r != nil {
			fmt.Fprintf(os.Stderr, "sturdy plugin: panic in the entry point: %v\n", r)
			status = int32(sturdy.STURDY_ERROR_INTERNAL)
		}
	}()
	if reason == reasonUnload {
		return int32(sturdy.STURDY_OK)
	}
	if reason != reasonLoad || host == nil {
		return int32(sturdy.STURDY_ERROR_INVALID_ARGUMENT)
	}
	if err := load(Host{c: (*C.SturdyPluginHost)(host)}); err != nil {
		fmt.Fprintf(os.Stderr, "sturdy plugin: load failed: %v\n", err)
		if errors.Is(err, ErrRefused) {
			return int32(sturdy.STURDY_ERROR_CALLBACK_FAILED)
		}
		return int32(sturdy.STURDY_ERROR_INTERNAL)
	}
	return int32(sturdy.STURDY_OK)
}

// ErrRefused, returned (or wrapped) from the load function, makes the engine report that the plugin refused to load (STURDY_ERROR_CALLBACK_FAILED) rather than an
// internal error.
var ErrRefused = errors.New("sturdy plugin: refused to load")

func moduleOf(userData unsafe.Pointer) Module {
	return cgo.Handle(*(*C.uintptr_t)(userData)).Value().(Module)
}

func engineOf(e C.SturdyEngine) sturdy.Engine { return sturdy.Engine{Token: uint64(e.token)} }

//export goPluginInitialized
func goPluginInitialized(engine C.SturdyEngine, userData unsafe.Pointer) (ok C.uint8_t) {
	defer func() {
		if r := recover(); r != nil {
			fmt.Fprintf(os.Stderr, "sturdy plugin: panic in OnEngineInitialized: %v\n", r)
			ok = 0
		}
	}()
	if moduleOf(userData).OnEngineInitialized(engineOf(engine)) {
		return 1
	}
	return 0
}

//export goPluginShutdown
func goPluginShutdown(engine C.SturdyEngine, userData unsafe.Pointer) {
	defer func() {
		if r := recover(); r != nil {
			fmt.Fprintf(os.Stderr, "sturdy plugin: panic in OnShutdown: %v\n", r)
		}
	}()
	moduleOf(userData).OnShutdown(engineOf(engine))
}

//export goPluginDestroy
func goPluginDestroy(userData unsafe.Pointer) {
	defer func() {
		if r := recover(); r != nil {
			fmt.Fprintf(os.Stderr, "sturdy plugin: panic in OnDestroy: %v\n", r)
		}
	}()
	if destroyer, ok := moduleOf(userData).(Destroyer); ok {
		destroyer.OnDestroy()
	}
	cgo.Handle(*(*C.uintptr_t)(userData)).Delete()
	C.free(userData)
}
