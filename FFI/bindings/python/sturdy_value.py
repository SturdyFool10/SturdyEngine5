"""The engine's universal dynamic value, for Python.

What two pieces of game code written in different languages hand each other: a Lua script calling a Rust system, a Go plugin answering a Python script.
Every such call crosses the C ABI as bytes (`sturdy_script_call`, `sturdy_script_send`, `sturdy_script_publish`, host functions); this module reads and
writes the bytes. The format is documented in `Foundation/src/Foundation/Value.hpp` (C++ is the reference) and every language's codec is checked against
`FFI/tests/bindings/value_vectors.txt`.

Python mapping:  None <-> nil, bool <-> bool, int <-> 64-bit integer, float <-> float, str <-> string, bytes/bytearray <-> bytes,
list/tuple <-> array, dict (str keys, insertion order) <-> map.

    payload = sturdy_value.encode({"target": "enemy.7", "damage": 12.5, "tags": ["fire", "dot"]})
    reply = sturdy_value.decode(call_script(b"apply_damage", payload))
"""

import struct

MAGIC = b"\xf0\x53\x56\x01"
MAX_DEPTH = 64

__all__ = ["MAGIC", "MAX_DEPTH", "ValueFormatError", "encode", "decode", "looks_encoded", "canonical_text"]


class ValueFormatError(ValueError):
    """The bytes are not a Value (or the Python object cannot be one). `offset` is where in the input it was noticed."""

    def __init__(self, message, offset=0):
        super().__init__(f"{message} (at byte {offset})")
        self.offset = offset


def looks_encoded(data):
    """True when `data` starts like an encoded Value (a plain text payload never can)."""
    return len(data) > 0 and data[0] == MAGIC[0]


def encode(value):
    """The wire form of `value`, magic included. Raises `ValueFormatError` for an unsupported type, an integer outside 64 bits, a non-string map key or nesting past MAX_DEPTH."""
    out = bytearray(MAGIC)
    _encode(value, out, 0)
    return bytes(out)


def _encode(value, out, depth):
    if depth > MAX_DEPTH:
        raise ValueFormatError("value is nested deeper than MAX_DEPTH", len(out))
    if value is None:
        out.append(0)
    elif value is True:
        out.append(2)
    elif value is False:
        out.append(1)
    elif isinstance(value, int):
        if not -(1 << 63) <= value < (1 << 63):
            raise ValueFormatError("integer does not fit 64 bits", len(out))
        out.append(3)
        out += struct.pack("<q", value)
    elif isinstance(value, float):
        out.append(4)
        out += struct.pack("<d", value)
    elif isinstance(value, str):
        data = value.encode("utf-8")  # raises for lone surrogates, which are not UTF-8
        out.append(5)
        out += struct.pack("<I", len(data)) + data
    elif isinstance(value, (bytes, bytearray, memoryview)):
        data = bytes(value)
        out.append(6)
        out += struct.pack("<I", len(data)) + data
    elif isinstance(value, (list, tuple)):
        out.append(7)
        out += struct.pack("<I", len(value))
        for item in value:
            _encode(item, out, depth + 1)
    elif isinstance(value, dict):
        out.append(8)
        out += struct.pack("<I", len(value))
        for key, item in value.items():
            if not isinstance(key, str):
                raise ValueFormatError("map keys must be strings", len(out))
            data = key.encode("utf-8")
            out += struct.pack("<I", len(data)) + data
            _encode(item, out, depth + 1)
    else:
        raise ValueFormatError(f"cannot encode a {type(value).__name__}", len(out))


def decode(data):
    """The Python value for a whole message. Raises `ValueFormatError` for anything the format rejects."""
    data = bytes(data)
    if len(data) < 4 or data[:3] != MAGIC[:3]:
        raise ValueFormatError("not an encoded Value (bad magic)", 0)
    if data[3] != MAGIC[3]:
        raise ValueFormatError(f"unsupported Value wire version {data[3]}", 3)
    value, end = _decode(data, 4, 0)
    if end != len(data):
        raise ValueFormatError("bytes follow the value", end)
    return value


def _take(data, pos, n):
    if n > len(data) - pos:
        raise ValueFormatError("a length runs past the end of the input", pos)
    return data[pos:pos + n], pos + n


def _text(data, pos):
    if len(data) - pos < 4:
        raise ValueFormatError("input ends inside a length", pos)
    (n,) = struct.unpack_from("<I", data, pos)
    raw, end = _take(data, pos + 4, n)
    try:
        return raw.decode("utf-8"), end  # strict: rejects overlong forms, surrogates and anything above U+10FFFF
    except UnicodeDecodeError:
        raise ValueFormatError("a string is not valid UTF-8", pos + 4) from None


def _decode(data, pos, depth):
    if depth > MAX_DEPTH:
        raise ValueFormatError("value is nested deeper than MAX_DEPTH", pos)
    if pos >= len(data):
        raise ValueFormatError("input ends inside a value", pos)
    tag = data[pos]
    pos += 1
    if tag == 0:
        return None, pos
    if tag == 1:
        return False, pos
    if tag == 2:
        return True, pos
    if tag in (3, 4):
        if len(data) - pos < 8:
            raise ValueFormatError("input ends inside a number", pos)
        return struct.unpack_from("<q" if tag == 3 else "<d", data, pos)[0], pos + 8
    if tag == 5:
        return _text(data, pos)
    if tag == 6:
        if len(data) - pos < 4:
            raise ValueFormatError("input ends inside a length", pos)
        (n,) = struct.unpack_from("<I", data, pos)
        return _take(data, pos + 4, n)
    if tag == 7:
        if len(data) - pos < 4:
            raise ValueFormatError("input ends inside a length", pos)
        (n,) = struct.unpack_from("<I", data, pos)
        pos += 4
        if n > len(data) - pos:
            raise ValueFormatError("an array count is larger than the input that remains", pos)
        items = []
        for _ in range(n):
            item, pos = _decode(data, pos, depth + 1)
            items.append(item)
        return items, pos
    if tag == 8:
        if len(data) - pos < 4:
            raise ValueFormatError("input ends inside a length", pos)
        (n,) = struct.unpack_from("<I", data, pos)
        pos += 4
        if n * 5 > len(data) - pos:
            raise ValueFormatError("a map count is larger than the input that remains", pos)
        entries = {}
        for _ in range(n):
            key_at = pos
            key, pos = _text(data, pos)
            if key in entries:
                raise ValueFormatError("a map has the key twice", key_at)
            entries[key], pos = _decode(data, pos, depth + 1)
        return entries, pos
    raise ValueFormatError(f"unknown value tag {tag}", pos - 1)


def canonical_text(value):
    """The canonical text the cross-language test vectors use (see Value.hpp): two values are equal exactly when their text is."""
    if value is None:
        return "nil"
    if value is True:
        return "true"
    if value is False:
        return "false"
    if isinstance(value, int):
        return f"i:{value}"
    if isinstance(value, float):
        return "f:" + struct.pack(">d", value).hex()
    if isinstance(value, str):
        return "s:" + value.encode("utf-8").hex()
    if isinstance(value, (bytes, bytearray)):
        return "b:" + bytes(value).hex()
    if isinstance(value, (list, tuple)):
        return "[" + ",".join(canonical_text(v) for v in value) + "]"
    if isinstance(value, dict):
        return "{" + ",".join(k.encode("utf-8").hex() + ":" + canonical_text(v) for k, v in value.items()) + "}"
    raise ValueFormatError(f"no canonical text for a {type(value).__name__}", 0)
