// Package value is the engine's universal dynamic value for Go: what two pieces of game code written in different languages hand each other.
//
// A Lua script calling a Rust system, a Go plugin answering a Python script: every such call crosses the C ABI as bytes (`sturdy_script_call`,
// `sturdy_script_send`, `sturdy_script_publish`, host functions), and this package reads and writes the bytes. The format is documented in
// Foundation/src/Foundation/Value.hpp (C++ is the reference); every language's codec is checked against FFI/tests/bindings/value_vectors.txt.
//
// Go mapping, as `any`:
//
//	nil <-> nil          bool <-> bool         int64 <-> 64-bit integer (any Go integer type encodes)
//	float64 <-> float    string <-> string     []byte <-> bytes
//	[]any <-> array      Map <-> map (ordered; a plain map[string]any also encodes, keys sorted)
//
// It is pure Go: no cgo, usable from a plugin and from tests that never load the engine.
package value

import (
	"encoding/binary"
	"encoding/hex"
	"errors"
	"fmt"
	"math"
	"sort"
	"strings"
	"unicode/utf8"
)

// Magic starts every encoded Value. Its first byte can never begin valid UTF-8 text, so LooksEncoded tells a Value from a plain payload.
var Magic = [4]byte{0xF0, 0x53, 0x56, 0x01}

// MaxDepth is the deepest nesting accepted (the outermost container is depth 0).
const MaxDepth = 64

// Entry is one key/value pair of a Map.
type Entry struct {
	Key   string
	Value any
}

// Map is an ordered string-keyed map: encoding keeps the order.
type Map []Entry

// Get returns the value stored under key, if the map has it. The first match wins.
func (m Map) Get(key string) (any, bool) {
	for _, e := range m {
		if e.Key == key {
			return e.Value, true
		}
	}
	return nil, false
}

// Error says why a byte string is not a Value, and where.
type Error struct {
	Message string
	Offset  int
}

func (e *Error) Error() string { return fmt.Sprintf("%s (at byte %d)", e.Message, e.Offset) }

// LooksEncoded reports whether data starts like an encoded Value.
func LooksEncoded(data []byte) bool { return len(data) > 0 && data[0] == Magic[0] }

// Encode returns the wire form of v, magic included.
func Encode(v any) ([]byte, error) {
	out := append([]byte(nil), Magic[:]...)
	return encode(out, v, 0)
}

func encode(out []byte, v any, depth int) ([]byte, error) {
	if depth > MaxDepth {
		return nil, &Error{"value is nested deeper than MaxDepth", len(out)}
	}
	u32 := func(n int) ([]byte, error) {
		if uint64(n) > math.MaxUint32 {
			return nil, &Error{"a length does not fit the 32-bit field of the wire format", len(out)}
		}
		return binary.LittleEndian.AppendUint32(out, uint32(n)), nil
	}
	var err error
	switch x := v.(type) {
	case nil:
		return append(out, 0), nil
	case bool:
		if x {
			return append(out, 2), nil
		}
		return append(out, 1), nil
	case int:
		return binary.LittleEndian.AppendUint64(append(out, 3), uint64(int64(x))), nil
	case int8:
		return binary.LittleEndian.AppendUint64(append(out, 3), uint64(int64(x))), nil
	case int16:
		return binary.LittleEndian.AppendUint64(append(out, 3), uint64(int64(x))), nil
	case int32:
		return binary.LittleEndian.AppendUint64(append(out, 3), uint64(int64(x))), nil
	case int64:
		return binary.LittleEndian.AppendUint64(append(out, 3), uint64(x)), nil
	case uint8:
		return binary.LittleEndian.AppendUint64(append(out, 3), uint64(x)), nil
	case uint16:
		return binary.LittleEndian.AppendUint64(append(out, 3), uint64(x)), nil
	case uint32:
		return binary.LittleEndian.AppendUint64(append(out, 3), uint64(x)), nil
	case uint:
		if uint64(x) > math.MaxInt64 {
			return nil, &Error{"integer does not fit 64 signed bits", len(out)}
		}
		return binary.LittleEndian.AppendUint64(append(out, 3), uint64(x)), nil
	case uint64:
		if x > math.MaxInt64 {
			return nil, &Error{"integer does not fit 64 signed bits", len(out)}
		}
		return binary.LittleEndian.AppendUint64(append(out, 3), x), nil
	case float32:
		return binary.LittleEndian.AppendUint64(append(out, 4), math.Float64bits(float64(x))), nil
	case float64:
		return binary.LittleEndian.AppendUint64(append(out, 4), math.Float64bits(x)), nil
	case string:
		if !utf8.ValidString(x) {
			return nil, &Error{"a string is not valid UTF-8", len(out)}
		}
		out = append(out, 5)
		if out, err = u32(len(x)); err != nil {
			return nil, err
		}
		return append(out, x...), nil
	case []byte:
		out = append(out, 6)
		if out, err = u32(len(x)); err != nil {
			return nil, err
		}
		return append(out, x...), nil
	case []any:
		out = append(out, 7)
		if out, err = u32(len(x)); err != nil {
			return nil, err
		}
		for _, item := range x {
			if out, err = encode(out, item, depth+1); err != nil {
				return nil, err
			}
		}
		return out, nil
	case Map:
		return encodeMap(out, x, depth)
	case map[string]any:
		keys := make([]string, 0, len(x))
		for k := range x {
			keys = append(keys, k)
		}
		sort.Strings(keys)
		m := make(Map, 0, len(keys))
		for _, k := range keys {
			m = append(m, Entry{k, x[k]})
		}
		return encodeMap(out, m, depth)
	}
	return nil, &Error{fmt.Sprintf("cannot encode a %T", v), len(out)}
}

func encodeMap(out []byte, m Map, depth int) ([]byte, error) {
	seen := make(map[string]struct{}, len(m))
	for _, e := range m {
		if _, dup := seen[e.Key]; dup {
			return nil, &Error{"a map has the key twice: " + e.Key, len(out)}
		}
		seen[e.Key] = struct{}{}
	}
	if uint64(len(m)) > math.MaxUint32 {
		return nil, &Error{"a map does not fit the 32-bit count of the wire format", len(out)}
	}
	out = binary.LittleEndian.AppendUint32(append(out, 8), uint32(len(m)))
	var err error
	for _, e := range m {
		if !utf8.ValidString(e.Key) {
			return nil, &Error{"a map key is not valid UTF-8", len(out)}
		}
		out = binary.LittleEndian.AppendUint32(out, uint32(len(e.Key)))
		out = append(out, e.Key...)
		if out, err = encode(out, e.Value, depth+1); err != nil {
			return nil, err
		}
	}
	return out, nil
}

// Decode parses a whole message.
func Decode(data []byte) (any, error) {
	if len(data) < 4 || data[0] != Magic[0] || data[1] != Magic[1] || data[2] != Magic[2] {
		return nil, &Error{"not an encoded Value (bad magic)", 0}
	}
	if data[3] != Magic[3] {
		return nil, &Error{fmt.Sprintf("unsupported Value wire version %d", data[3]), 3}
	}
	r := &reader{data: data, pos: 4}
	v, err := r.value(0)
	if err != nil {
		return nil, err
	}
	if r.pos != len(data) {
		return nil, &Error{"bytes follow the value", r.pos}
	}
	return v, nil
}

type reader struct {
	data []byte
	pos  int
}

func (r *reader) fail(msg string) error { return &Error{msg, r.pos} }
func (r *reader) remaining() int        { return len(r.data) - r.pos }

func (r *reader) u32(what string) (uint32, error) {
	if r.remaining() < 4 {
		return 0, r.fail("input ends inside " + what)
	}
	v := binary.LittleEndian.Uint32(r.data[r.pos:])
	r.pos += 4
	return v, nil
}

func (r *reader) take(n uint32) ([]byte, error) {
	if uint64(n) > uint64(r.remaining()) {
		return nil, r.fail("a length runs past the end of the input")
	}
	b := r.data[r.pos : r.pos+int(n)]
	r.pos += int(n)
	return b, nil
}

func (r *reader) text() (string, error) {
	n, err := r.u32("a length")
	if err != nil {
		return "", err
	}
	start := r.pos
	b, err := r.take(n)
	if err != nil {
		return "", err
	}
	if !utf8.Valid(b) {
		return "", &Error{"a string is not valid UTF-8", start}
	}
	return string(b), nil
}

func (r *reader) value(depth int) (any, error) {
	if depth > MaxDepth {
		return nil, r.fail("value is nested deeper than MaxDepth")
	}
	if r.remaining() < 1 {
		return nil, r.fail("input ends inside a value")
	}
	tag := r.data[r.pos]
	r.pos++
	switch tag {
	case 0:
		return nil, nil
	case 1:
		return false, nil
	case 2:
		return true, nil
	case 3, 4:
		if r.remaining() < 8 {
			return nil, r.fail("input ends inside a number")
		}
		bits := binary.LittleEndian.Uint64(r.data[r.pos:])
		r.pos += 8
		if tag == 3 {
			return int64(bits), nil
		}
		return math.Float64frombits(bits), nil
	case 5:
		return r.text()
	case 6:
		n, err := r.u32("a length")
		if err != nil {
			return nil, err
		}
		b, err := r.take(n)
		if err != nil {
			return nil, err
		}
		return append([]byte{}, b...), nil
	case 7:
		n, err := r.u32("a length")
		if err != nil {
			return nil, err
		}
		if uint64(n) > uint64(r.remaining()) {
			return nil, r.fail("an array count is larger than the input that remains")
		}
		items := make([]any, 0, n)
		for i := uint32(0); i < n; i++ {
			item, err := r.value(depth + 1)
			if err != nil {
				return nil, err
			}
			items = append(items, item)
		}
		return items, nil
	case 8:
		n, err := r.u32("a length")
		if err != nil {
			return nil, err
		}
		if uint64(n)*5 > uint64(r.remaining()) {
			return nil, r.fail("a map count is larger than the input that remains")
		}
		m := make(Map, 0, n)
		seen := make(map[string]struct{}, n)
		for i := uint32(0); i < n; i++ {
			at := r.pos
			key, err := r.text()
			if err != nil {
				return nil, err
			}
			if _, dup := seen[key]; dup {
				return nil, &Error{"a map has the key twice", at}
			}
			seen[key] = struct{}{}
			item, err := r.value(depth + 1)
			if err != nil {
				return nil, err
			}
			m = append(m, Entry{key, item})
		}
		return m, nil
	}
	return nil, &Error{fmt.Sprintf("unknown value tag %d", tag), r.pos - 1}
}

// Canonical is the text the cross-language test vectors use (see Value.hpp): two values are equal exactly when their text is.
func Canonical(v any) (string, error) {
	var b strings.Builder
	if err := canonical(&b, v); err != nil {
		return "", err
	}
	return b.String(), nil
}

func canonical(b *strings.Builder, v any) error {
	switch x := v.(type) {
	case nil:
		b.WriteString("nil")
	case bool:
		if x {
			b.WriteString("true")
		} else {
			b.WriteString("false")
		}
	case int64:
		fmt.Fprintf(b, "i:%d", x)
	case float64:
		var raw [8]byte
		binary.BigEndian.PutUint64(raw[:], math.Float64bits(x))
		b.WriteString("f:" + hex.EncodeToString(raw[:]))
	case string:
		b.WriteString("s:" + hex.EncodeToString([]byte(x)))
	case []byte:
		b.WriteString("b:" + hex.EncodeToString(x))
	case []any:
		b.WriteByte('[')
		for i, item := range x {
			if i > 0 {
				b.WriteByte(',')
			}
			if err := canonical(b, item); err != nil {
				return err
			}
		}
		b.WriteByte(']')
	case Map:
		b.WriteByte('{')
		for i, e := range x {
			if i > 0 {
				b.WriteByte(',')
			}
			b.WriteString(hex.EncodeToString([]byte(e.Key)) + ":")
			if err := canonical(b, e.Value); err != nil {
				return err
			}
		}
		b.WriteByte('}')
	default:
		return errors.New(fmt.Sprintf("no canonical text for a %T", v))
	}
	return nil
}
