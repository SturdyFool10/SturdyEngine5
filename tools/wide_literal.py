#!/usr/bin/env python3
"""Writes a wide number as Slang source, for the shader types in Shaders/sturdy_common.slang.

    wide_literal.py f256 3.14159265358979323846264338327950288419716939937510582097494459
    wide_literal.py f128 0.1 --name SFT_TENTH
    wide_literal.py u256 0xFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFF
    wide_literal.py i128 -170141183460469231731687303715884105728

The value is read as an exact decimal (or, for integers, decimal / 0x / 0b / 0o) and rounded once, to the type's precision: an `f128` is the
nearest double-double, an `f256` the nearest quad-double, so every digit you give counts up to ~31 and ~63 digits. The output is the constructor
form the shader module defines (`f256(d0, d1, d2, d3)`, `u128(w0, w1, w2, w3)`, ...), the same text `Foundation::slang_literal` prints from C++.

    --name NAME     print `static const <type> NAME = <literal>;` instead of the bare literal
    --list FILE     read `name type value` lines (blank lines and `#` comments skipped) and print one declaration each
"""
import argparse
import re
import sys
from fractions import Fraction
from decimal import Decimal, InvalidOperation

FLOAT_TYPES = {"f16", "f32", "f64", "f128", "f256"}
INT_TYPES = {"u128": (128, False), "i128": (128, True), "u256": (256, False), "i256": (256, True)}


def parse_exact(text: str) -> Fraction:
    text = text.strip().replace("_", "").replace("'", "")
    try:
        return Fraction(Decimal(text))
    except InvalidOperation:
        pass
    # hexadecimal float, e.g. 0x1.8p+1
    m = re.fullmatch(r"([+-]?)0[xX]([0-9a-fA-F]*)\.?([0-9a-fA-F]*)(?:[pP]([+-]?\d+))?", text)
    if not m:
        raise SystemExit(f"cannot read '{text}' as a number")
    sign, whole, frac, exp = m.groups()
    value = Fraction(int((whole or "0") + frac, 16), 16 ** len(frac)) * Fraction(2) ** int(exp or 0)
    return -value if sign == "-" else value


def parse_int(text: str) -> int:
    text = text.strip().replace("_", "").replace("'", "")
    return int(text, 0) if re.match(r"[+-]?0[xXbBoO]", text) else int(text, 10)


def split(value: Fraction, count: int):
    """`count` doubles, largest first, each the nearest double to what the previous ones leave."""
    parts, rest = [], value
    for _ in range(count):
        part = float(rest)  # Fraction -> float rounds to nearest
        parts.append(part)
        rest -= Fraction(part)
    return parts


def double_text(value: float) -> str:
    if value != value:
        return "asdouble(0u, 0x7FF80000u)"
    if value in (float("inf"), float("-inf")):
        return "asdouble(0u, 0x7FF00000u)" if value > 0 else "asdouble(0u, 0xFFF00000u)"
    text = repr(value)
    if not re.search(r"[.eEn]", text):
        text += ".0"
    return text + "lf"


def words(value: int, bits: int):
    value &= (1 << bits) - 1
    return [(value >> (32 * i)) & 0xFFFFFFFF for i in range(bits // 32)]


def word_list(ws):
    return ", ".join(f"0x{w:08X}u" for w in ws)


def literal(type_name: str, text: str) -> str:
    if type_name == "f128":
        a, b = split(parse_exact(text), 2)
        return f"f128({double_text(a)}, {double_text(b)})"
    if type_name == "f256":
        return "f256(" + ", ".join(double_text(p) for p in split(parse_exact(text), 4)) + ")"
    if type_name == "f64":
        return double_text(float(parse_exact(text)))
    if type_name == "f32":
        import struct
        f = struct.unpack("f", struct.pack("f", float(parse_exact(text))))[0]
        s = repr(f)
        for digits in range(1, 10):
            candidate = f"{f:.{digits}g}"
            if struct.unpack("f", struct.pack("f", float(candidate)))[0] == f:
                s = candidate
                break
        return s if re.search(r"[.eE]", s) else s + ".0"
    if type_name == "f16":
        import struct
        h = struct.unpack("e", struct.pack("e", float(parse_exact(text))))[0]
        return double_text(h)[:-2] + "h"
    if type_name in INT_TYPES:
        bits, signed = INT_TYPES[type_name]
        n = parse_int(text)
        low, high = (-(1 << (bits - 1)), (1 << (bits - 1)) - 1) if signed else (0, (1 << bits) - 1)
        if not low <= n <= high:
            raise SystemExit(f"{n} does not fit {type_name} ({low} .. {high})")
        ws = words(n, bits)
        if type_name in ("u128", "i128"):
            return f"{type_name}({word_list(ws)})"
        inner = f"u256(uint4({word_list(ws[:4])}), uint4({word_list(ws[4:])}))"
        return inner if type_name == "u256" else f"i256({inner})"
    raise SystemExit(f"unknown type '{type_name}' (use one of: {', '.join(sorted(FLOAT_TYPES | set(INT_TYPES)))})")


SHADER_TYPE = {"f16": "half", "f32": "float", "f64": "double"}


def declaration(name: str, type_name: str, text: str) -> str:
    return f"static const {SHADER_TYPE.get(type_name, type_name)} {name} = {literal(type_name, text)};"


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("type", nargs="?", help="f16 f32 f64 f128 f256 u128 i128 u256 i256")
    parser.add_argument("value", nargs="?", help="the number, as decimal text")
    parser.add_argument("--name", help="emit a `static const` declaration with this name")
    parser.add_argument("--list", help="a file of `name type value` lines")
    args = parser.parse_args()
    if args.list:
        with open(args.list, encoding="utf-8") as handle:
            for number, line in enumerate(handle, 1):
                line = line.split("#", 1)[0].strip()
                if line:
                    fields = line.split(None, 2)
                    if len(fields) != 3:
                        raise SystemExit(f"{args.list}:{number}: expected `name type value`")
                    print(declaration(fields[0], fields[1], fields[2]))
        return
    if not args.type or args.value is None:
        parser.error("give a type and a value (or --list FILE)")
    print(declaration(args.name, args.type, args.value) if args.name else literal(args.type, args.value))


if __name__ == "__main__":
    main()
