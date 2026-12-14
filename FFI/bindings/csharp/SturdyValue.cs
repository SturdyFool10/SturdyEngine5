// The engine's universal dynamic value for C#: what two pieces of game code written in different languages hand each other.
//
// A Lua script calling a Rust system, a Go plugin answering a C# module: every such call crosses the C ABI as bytes (`sturdy_script_call`,
// `sturdy_script_send`, `sturdy_script_publish`, host functions), and this file reads and writes the bytes. The format is documented in
// Foundation/src/Foundation/Value.hpp (C++ is the reference); every language's codec is checked against FFI/tests/bindings/value_vectors.txt.
//
// .NET mapping, as `object`:
//   null <-> nil      bool <-> bool      long <-> 64-bit integer (any integral type up to long encodes)    double <-> float
//   string <-> string byte[] <-> bytes   List<object> <-> array    SturdyMap <-> map (ordered; IDictionary<string, object> also encodes)
#nullable disable
using System;
using System.Buffers.Binary;
using System.Collections.Generic;
using System.Text;

namespace Sturdy
{
    /// <summary>Why a byte string is not a Value (or a .NET object cannot be one), and where.</summary>
    public sealed class SturdyValueException : Exception
    {
        public int Offset { get; }
        public SturdyValueException(string message, int offset) : base($"{message} (at byte {offset})") { Offset = offset; }
    }

    /// <summary>An ordered string-keyed map: encoding keeps the order, and a key appears once.</summary>
    public sealed class SturdyMap : List<KeyValuePair<string, object>>
    {
        /// <summary>The value under <paramref name="key"/>, or false when the map does not have it. The first match wins.</summary>
        public bool TryGet(string key, out object value)
        {
            foreach (var entry in this)
            {
                if (entry.Key == key) { value = entry.Value; return true; }
            }
            value = null;
            return false;
        }

        /// <summary>Sets a key, replacing an existing one in place. Returns the map for chaining.</summary>
        public SturdyMap With(string key, object value)
        {
            for (int i = 0; i < Count; i++)
            {
                if (this[i].Key == key) { this[i] = new KeyValuePair<string, object>(key, value); return this; }
            }
            Add(new KeyValuePair<string, object>(key, value));
            return this;
        }
    }

    public static class SturdyValue
    {
        /// <summary>The four bytes that start every encoded Value. The first can never begin valid UTF-8 text.</summary>
        public static readonly byte[] Magic = { 0xF0, 0x53, 0x56, 0x01 };
        /// <summary>The deepest nesting accepted (the outermost container is depth 0).</summary>
        public const int MaxDepth = 64;

        private static readonly UTF8Encoding Strict = new UTF8Encoding(false, true);

        /// <summary>True when the data starts like an encoded Value (a plain text payload never can).</summary>
        public static bool LooksEncoded(ReadOnlySpan<byte> data) => data.Length > 0 && data[0] == Magic[0];

        /// <summary>The wire form of <paramref name="value"/>, magic included.</summary>
        public static byte[] Encode(object value)
        {
            var output = new List<byte>(Magic);
            EncodeValue(value, output, 0);
            return output.ToArray();
        }

        private static void PutLength(List<byte> output, long n)
        {
            if (n > uint.MaxValue) throw new SturdyValueException("a length does not fit the 32-bit field of the wire format", output.Count);
            Span<byte> raw = stackalloc byte[4];
            BinaryPrimitives.WriteUInt32LittleEndian(raw, (uint)n);
            foreach (var b in raw) output.Add(b);
        }

        private static void PutU64(List<byte> output, ulong v)
        {
            Span<byte> raw = stackalloc byte[8];
            BinaryPrimitives.WriteUInt64LittleEndian(raw, v);
            foreach (var b in raw) output.Add(b);
        }

        private static void PutText(List<byte> output, string s)
        {
            byte[] raw;
            try { raw = Strict.GetBytes(s); }
            catch (EncoderFallbackException) { throw new SturdyValueException("a string is not valid UTF-8", output.Count); }
            PutLength(output, raw.Length);
            output.AddRange(raw);
        }

        private static void EncodeValue(object value, List<byte> output, int depth)
        {
            if (depth > MaxDepth) throw new SturdyValueException("value is nested deeper than MaxDepth", output.Count);
            switch (value)
            {
                case null: output.Add(0); break;
                case bool b: output.Add(b ? (byte)2 : (byte)1); break;
                case long or int or short or sbyte or byte or ushort or uint:
                    output.Add(3); PutU64(output, (ulong)Convert.ToInt64(value)); break;
                case ulong u:
                    if (u > long.MaxValue) throw new SturdyValueException("integer does not fit 64 signed bits", output.Count);
                    output.Add(3); PutU64(output, u); break;
                case double d: output.Add(4); PutU64(output, (ulong)BitConverter.DoubleToInt64Bits(d)); break;
                case float f: output.Add(4); PutU64(output, (ulong)BitConverter.DoubleToInt64Bits(f)); break;
                case string s: output.Add(5); PutText(output, s); break;
                case byte[] bytes: output.Add(6); PutLength(output, bytes.Length); output.AddRange(bytes); break;
                case List<object> items:
                    output.Add(7); PutLength(output, items.Count);
                    foreach (var item in items) EncodeValue(item, output, depth + 1);
                    break;
                case SturdyMap map: EncodeMap(map, output, depth); break;
                case IDictionary<string, object> dictionary:
                    var ordered = new SturdyMap();
                    var keys = new List<string>(dictionary.Keys);
                    keys.Sort(StringComparer.Ordinal);
                    foreach (var key in keys) ordered.Add(new KeyValuePair<string, object>(key, dictionary[key]));
                    EncodeMap(ordered, output, depth);
                    break;
                default: throw new SturdyValueException($"cannot encode a {value.GetType().Name}", output.Count);
            }
        }

        private static void EncodeMap(SturdyMap map, List<byte> output, int depth)
        {
            var seen = new HashSet<string>(StringComparer.Ordinal);
            foreach (var entry in map)
            {
                if (!seen.Add(entry.Key)) throw new SturdyValueException("a map has the key twice: " + entry.Key, output.Count);
            }
            output.Add(8);
            PutLength(output, map.Count);
            foreach (var entry in map)
            {
                PutText(output, entry.Key);
                EncodeValue(entry.Value, output, depth + 1);
            }
        }

        /// <summary>Parses a whole message.</summary>
        public static object Decode(ReadOnlySpan<byte> data)
        {
            if (data.Length < 4 || data[0] != Magic[0] || data[1] != Magic[1] || data[2] != Magic[2]) throw new SturdyValueException("not an encoded Value (bad magic)", 0);
            if (data[3] != Magic[3]) throw new SturdyValueException($"unsupported Value wire version {data[3]}", 3);
            int pos = 4;
            object value = DecodeValue(data, ref pos, 0);
            if (pos != data.Length) throw new SturdyValueException("bytes follow the value", pos);
            return value;
        }

        private static uint ReadLength(ReadOnlySpan<byte> data, ref int pos, string what)
        {
            if (data.Length - pos < 4) throw new SturdyValueException("input ends inside " + what, pos);
            uint n = BinaryPrimitives.ReadUInt32LittleEndian(data.Slice(pos, 4));
            pos += 4;
            return n;
        }

        private static ReadOnlySpan<byte> Take(ReadOnlySpan<byte> data, ref int pos, uint n)
        {
            if (n > (uint)(data.Length - pos)) throw new SturdyValueException("a length runs past the end of the input", pos);
            var s = data.Slice(pos, (int)n);
            pos += (int)n;
            return s;
        }

        private static string ReadText(ReadOnlySpan<byte> data, ref int pos)
        {
            uint n = ReadLength(data, ref pos, "a length");
            int start = pos;
            var raw = Take(data, ref pos, n);
            try { return Strict.GetString(raw); }
            catch (DecoderFallbackException) { throw new SturdyValueException("a string is not valid UTF-8", start); }
        }

        private static object DecodeValue(ReadOnlySpan<byte> data, ref int pos, int depth)
        {
            if (depth > MaxDepth) throw new SturdyValueException("value is nested deeper than MaxDepth", pos);
            if (pos >= data.Length) throw new SturdyValueException("input ends inside a value", pos);
            byte tag = data[pos++];
            switch (tag)
            {
                case 0: return null;
                case 1: return false;
                case 2: return true;
                case 3:
                case 4:
                    if (data.Length - pos < 8) throw new SturdyValueException("input ends inside a number", pos);
                    ulong bits = BinaryPrimitives.ReadUInt64LittleEndian(data.Slice(pos, 8));
                    pos += 8;
                    return tag == 3 ? (object)(long)bits : BitConverter.Int64BitsToDouble((long)bits);
                case 5: return ReadText(data, ref pos);
                case 6:
                    uint nb = ReadLength(data, ref pos, "a length");
                    return Take(data, ref pos, nb).ToArray();
                case 7:
                    uint na = ReadLength(data, ref pos, "a length");
                    if (na > (uint)(data.Length - pos)) throw new SturdyValueException("an array count is larger than the input that remains", pos);
                    var items = new List<object>((int)na);
                    for (uint i = 0; i < na; i++) items.Add(DecodeValue(data, ref pos, depth + 1));
                    return items;
                case 8:
                    uint nm = ReadLength(data, ref pos, "a length");
                    if ((ulong)nm * 5 > (ulong)(data.Length - pos)) throw new SturdyValueException("a map count is larger than the input that remains", pos);
                    var map = new SturdyMap();
                    var seen = new HashSet<string>(StringComparer.Ordinal);
                    for (uint i = 0; i < nm; i++)
                    {
                        int at = pos;
                        string key = ReadText(data, ref pos);
                        if (!seen.Add(key)) throw new SturdyValueException("a map has the key twice", at);
                        map.Add(new KeyValuePair<string, object>(key, DecodeValue(data, ref pos, depth + 1)));
                    }
                    return map;
                default: throw new SturdyValueException($"unknown value tag {tag}", pos - 1);
            }
        }

        /// <summary>The text the cross-language test vectors use (see Value.hpp): two values are equal exactly when their text is.</summary>
        public static string Canonical(object value)
        {
            var sb = new StringBuilder();
            CanonicalInto(value, sb);
            return sb.ToString();
        }

        private static void Hex(ReadOnlySpan<byte> bytes, StringBuilder sb)
        {
            foreach (var b in bytes) sb.Append(b.ToString("x2"));
        }

        private static void CanonicalInto(object value, StringBuilder sb)
        {
            switch (value)
            {
                case null: sb.Append("nil"); break;
                case bool b: sb.Append(b ? "true" : "false"); break;
                case long l: sb.Append("i:").Append(l); break;
                case double d:
                    Span<byte> raw = stackalloc byte[8];
                    BinaryPrimitives.WriteInt64BigEndian(raw, BitConverter.DoubleToInt64Bits(d));
                    sb.Append("f:"); Hex(raw, sb);
                    break;
                case string s: sb.Append("s:"); Hex(Encoding.UTF8.GetBytes(s), sb); break;
                case byte[] bytes: sb.Append("b:"); Hex(bytes, sb); break;
                case List<object> items:
                    sb.Append('[');
                    for (int i = 0; i < items.Count; i++) { if (i > 0) sb.Append(','); CanonicalInto(items[i], sb); }
                    sb.Append(']');
                    break;
                case SturdyMap map:
                    sb.Append('{');
                    for (int i = 0; i < map.Count; i++)
                    {
                        if (i > 0) sb.Append(',');
                        Hex(Encoding.UTF8.GetBytes(map[i].Key), sb);
                        sb.Append(':');
                        CanonicalInto(map[i].Value, sb);
                    }
                    sb.Append('}');
                    break;
                default: throw new SturdyValueException($"no canonical text for a {value.GetType().Name}", 0);
            }
        }
    }
}
