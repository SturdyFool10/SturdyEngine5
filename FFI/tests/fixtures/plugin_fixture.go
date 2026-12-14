//go:build ignore

// The same plugin as PluginFixture.c / plugin_fixture.rs / plugin_fixture.zig, written in Go against the generated binding
// (FFI/bindings/go/sturdy). It logs to the file named by STURDY_PLUGIN_TEST_LOG so PluginFfiTest can run its identical checks against a
// library built by another toolchain.
//
// Build: CGO_ENABLED=1 go build -tags sturdy_plugin -buildmode=c-shared -o libplugin_fixture.so plugin_fixture.go
// (from a module that requires github.com/SturdyFool10/SturdyEngine5/FFI/bindings/go; see FFI/bindings/README.md).
//
// cgo rules this respects: nothing handed to the engine contains a Go pointer (names and state live on the C heap), and the callbacks
// are exported Go functions reached through their C addresses.
package main

/*
#cgo CFLAGS: -I${SRCDIR}/../../src
#include <FFI/Sturdy.h>
#include <stdlib.h>

extern uint8_t goOnInitialized(SturdyEngine, void *);
extern void goOnShutdown(SturdyEngine, void *);
extern void goOnDestroy(void *);

// cgo cannot call a C function pointer, so the calls through SturdyPluginHost go through these.
static inline int host_add_module(const SturdyPluginHost *host, const SturdyGameModule *module) { return host->add_module(host->context, module); }
static inline int host_set_info(const SturdyPluginHost *host, const char *language, const char *name, const char *version) {
    return host->set_info(host->context, language, name, version);
}
static inline void host_set_state(const SturdyPluginHost *host, void *state) { host->set_state(host->context, state); }
*/
import "C"

import (
	"fmt"
	"os"
	"unsafe"

	"github.com/SturdyFool10/SturdyEngine5/FFI/bindings/go/sturdy"
)

// env reads the process environment through libc: the Go runtime copies it once at start-up, so a variable the host sets later
// (as the test does between cases) is invisible to os.Getenv.
func env(name string) string {
	cname := C.CString(name)
	defer C.free(unsafe.Pointer(cname))
	return C.GoString(C.getenv(cname))
}

func record(format string, args ...any) {
	path := env("STURDY_PLUGIN_TEST_LOG")
	if path == "" {
		return
	}
	f, err := os.OpenFile(path, os.O_CREATE|os.O_APPEND|os.O_WRONLY, 0o644)
	if err != nil {
		return
	}
	defer f.Close()
	fmt.Fprintf(f, format+"\n", args...)
}

func nameOf(userData unsafe.Pointer) string { return C.GoString((*C.char)(userData)) }

//export goOnInitialized
func goOnInitialized(_ C.SturdyEngine, userData unsafe.Pointer) C.uint8_t {
	record("init:%s", nameOf(userData))
	return 1
}

//export goOnShutdown
func goOnShutdown(_ C.SturdyEngine, userData unsafe.Pointer) { record("shutdown:%s", nameOf(userData)) }

//export goOnDestroy
func goOnDestroy(userData unsafe.Pointer) {
	record("destroy:%s", nameOf(userData))
	C.free(userData)
}

// add registers one module. Every field is the binding's Go struct, which has the C layout (checked when the binding is compiled).
func add(host *C.SturdyPluginHost, name string, dependency string, withCallbacks bool) bool {
	cname := C.CString(name) // freed by goOnDestroy once the engine is done with the module
	var cdep *C.char
	var after **C.char
	if dependency != "" {
		cdep = C.CString(dependency)
		defer C.free(unsafe.Pointer(cdep))
		slot := (**C.char)(C.malloc(C.size_t(unsafe.Sizeof(uintptr(0)))))
		defer C.free(unsafe.Pointer(slot))
		*slot = cdep
		after = slot
	}
	module := (*sturdy.GameModule)(C.calloc(1, C.size_t(unsafe.Sizeof(sturdy.GameModule{}))))
	defer C.free(unsafe.Pointer(module))
	module.StructSize = uint32(unsafe.Sizeof(sturdy.GameModule{}))
	module.Name = (*byte)(unsafe.Pointer(cname))
	if dependency != "" {
		module.AfterCount = 1
		module.After = (**byte)(unsafe.Pointer(after))
	}
	module.Logic.StructSize = uint32(unsafe.Sizeof(sturdy.GameLogic{}))
	module.Logic.UserData = unsafe.Pointer(cname)
	if withCallbacks {
		module.Logic.OnEngineInitialized = unsafe.Pointer(C.goOnInitialized)
		module.Logic.OnShutdown = unsafe.Pointer(C.goOnShutdown)
	}
	module.Logic.Destroy = unsafe.Pointer(C.goOnDestroy)
	return C.host_add_module(host, (*C.SturdyGameModule)(unsafe.Pointer(module))) == C.STURDY_OK
}

//export sturdy_plugin_entry
func sturdy_plugin_entry(host *C.SturdyPluginHost, reason C.int, state unsafe.Pointer) C.int {
	if reason == C.STURDY_PLUGIN_UNLOAD {
		if state == nil {
			record("unload state=none")
		} else {
			record("unload state=set")
			record("unload generation=%d", *(*int32)(state))
			C.free(state)
		}
		return C.STURDY_OK
	}
	record("load path=%s", C.GoString(host.path))

	language, name := C.CString("go"), C.CString("fixture")
	defer C.free(unsafe.Pointer(language))
	defer C.free(unsafe.Pointer(name))
	C.host_set_info(host, language, name, nil)

	// Generation counter carried across a reload through prior_state: plain data on the C heap, so it outlives this library.
	generation := int32(1)
	if host.prior_state != nil {
		previous := (*int32)(host.prior_state)
		record("prior generation=%d", *previous)
		generation = *previous + 1
		C.free(host.prior_state)
	}
	cell := (*int32)(C.malloc(4))
	*cell = generation
	C.host_set_state(host, unsafe.Pointer(cell))

	if !add(host, "fixture.a", "", true) || !add(host, "fixture.b", "fixture.a", false) {
		return C.STURDY_ERROR_INTERNAL
	}
	if C.host_add_module(host, nil) != C.STURDY_ERROR_INVALID_ARGUMENT {
		return C.STURDY_ERROR_INTERNAL
	}
	if env("STURDY_PLUGIN_TEST_REFUSE") == "1" {
		return C.STURDY_ERROR_CALLBACK_FAILED
	}
	return C.STURDY_OK
}

func main() {}
