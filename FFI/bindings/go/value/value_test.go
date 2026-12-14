package value

import (
	"bytes"
	"encoding/hex"
	"os"
	"strings"
	"testing"
)

// The shared vector list every language's codec is checked against (FFI/tests/bindings/value_vectors.txt).
func TestSharedVectors(t *testing.T) {
	raw, err := os.ReadFile("../../../tests/bindings/value_vectors.txt")
	if err != nil {
		t.Fatal(err)
	}
	ok, bad := 0, 0
	for _, line := range strings.Split(string(raw), "\n") {
		if line == "" || strings.HasPrefix(line, "#") {
			continue
		}
		parts := strings.Split(line, " ")
		data, err := hex.DecodeString(parts[2])
		if err != nil {
			t.Fatalf("%s: bad hex in the vector file", parts[1])
		}
		switch parts[0] {
		case "ok":
			v, err := Decode(data)
			if err != nil {
				t.Errorf("%s: should decode: %v", parts[1], err)
				continue
			}
			text, err := Canonical(v)
			if err != nil || text != parts[3] {
				t.Errorf("%s: canonical text %q, want %q (%v)", parts[1], text, parts[3], err)
			}
			again, err := Encode(v)
			if err != nil || !bytes.Equal(again, data) {
				t.Errorf("%s: re-encoded to %x, want %x (%v)", parts[1], again, data, err)
			}
			ok++
		case "bad":
			if _, err := Decode(data); err == nil {
				t.Errorf("%s: should be refused", parts[1])
			}
			bad++
		}
	}
	if ok < 20 || bad < 20 {
		t.Fatalf("the vector file has too few cases (%d ok, %d bad)", ok, bad)
	}
	t.Logf("go: %d ok vectors, %d bad vectors", ok, bad)
}

func TestBuildAndLookup(t *testing.T) {
	data, err := Encode(Map{{"name", "enemy.7"}, {"hp", 120}, {"pos", []any{1.5, -2.0, 0}}, {"alive", true}})
	if err != nil || !LooksEncoded(data) {
		t.Fatalf("encode: %v", err)
	}
	v, err := Decode(data)
	if err != nil {
		t.Fatal(err)
	}
	m := v.(Map)
	if hp, _ := m.Get("hp"); hp != int64(120) {
		t.Errorf("hp = %v", hp)
	}
	if _, found := m.Get("missing"); found {
		t.Error("a missing key was found")
	}
	if _, err := Encode(Map{{"a", 1}, {"a", 2}}); err == nil {
		t.Error("a repeated key should not encode")
	}
	if _, err := Encode(struct{}{}); err == nil {
		t.Error("an unsupported type should not encode")
	}
	if LooksEncoded([]byte("hello")) {
		t.Error("plain text looks encoded")
	}
}
