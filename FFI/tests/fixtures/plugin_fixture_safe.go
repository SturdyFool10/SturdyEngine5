//go:build ignore

// The same plugin as plugin_fixture.go, written with the safe Go layer (FFI/bindings/go/plugin) instead of raw cgo: no C code, no unsafe pointers to modules,
// panics recovered. It logs to the file named by STURDY_PLUGIN_TEST_LOG so PluginFfiTest can run its identical checks against it.
//
// Build: CGO_ENABLED=1 go build -tags sturdy_plugin -buildmode=c-shared -o libplugin_fixture.so plugin_fixture_safe.go
package main

/*
#include <stdlib.h>
*/
import "C"

import (
	"fmt"
	"os"
	"unsafe"

	"github.com/SturdyFool10/SturdyEngine5/FFI/bindings/go/plugin"
	"github.com/SturdyFool10/SturdyEngine5/FFI/bindings/go/sturdy"
)

// env reads the process environment through libc: the Go runtime copies it once at start-up, so a variable the host sets later is invisible to os.Getenv.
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

type fixture struct {
	name      string
	callbacks bool
}

func (m fixture) OnEngineInitialized(sturdy.Engine) bool {
	if m.callbacks {
		record("init:%s", m.name)
	}
	return true
}

func (m fixture) OnShutdown(sturdy.Engine) {
	if m.callbacks {
		record("shutdown:%s", m.name)
	}
}

func (m fixture) OnDestroy() { record("destroy:%s", m.name) }

//export sturdy_plugin_entry
func sturdy_plugin_entry(host unsafe.Pointer, reason int32, state unsafe.Pointer) int32 {
	if reason == 2 {
		if state == nil {
			record("unload state=none")
		} else {
			record("unload state=set")
			record("unload generation=%d", *(*int32)(state))
			C.free(state)
		}
		return 0
	}
	return plugin.Entry(host, reason, state, func(h plugin.Host) error {
		record("load path=%s", h.Path())
		h.SetInfo("go", "fixture", "")
		// A generation counter carried across a reload through the host's state slot: plain data on the C heap.
		generation := int32(1)
		if prior := h.PriorState(); prior != nil {
			record("prior generation=%d", *(*int32)(prior))
			generation = *(*int32)(prior) + 1
			C.free(prior)
		}
		cell := (*int32)(C.malloc(4))
		*cell = generation
		h.SetState(unsafe.Pointer(cell))
		if err := h.AddModule("fixture.a", nil, fixture{"fixture.a", true}); err != nil {
			return err
		}
		if err := h.AddModule("fixture.b", []string{"fixture.a"}, fixture{"fixture.b", false}); err != nil {
			return err
		}
		if env("STURDY_PLUGIN_TEST_REFUSE") == "1" {
			return plugin.ErrRefused
		}
		return nil
	})
}

func main() {}
