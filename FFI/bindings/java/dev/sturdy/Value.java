package dev.sturdy;

import java.io.ByteArrayOutputStream;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.CharBuffer;
import java.nio.charset.CharacterCodingException;
import java.nio.charset.CodingErrorAction;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.HashSet;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Map;
import java.util.Set;

/**
 * The engine's universal dynamic value for Java: what two pieces of game code written in different languages hand each other.
 *
 * <p>A Lua script calling a Rust system, a Go plugin answering a Java module: every such call crosses the C ABI as bytes
 * ({@code sturdy_script_call}, {@code sturdy_script_send}, {@code sturdy_script_publish}, host functions), and this class reads and writes the
 * bytes. The format is documented in {@code Foundation/src/Foundation/Value.hpp} (C++ is the reference); every language's codec is checked against
 * {@code FFI/tests/bindings/value_vectors.txt}.
 *
 * <p>Java mapping, as {@code Object}: {@code null} nil, {@code Boolean}, {@code Long} 64-bit integer (any integral boxed type up to Long encodes),
 * {@code Double} float, {@code String}, {@code byte[]} bytes, {@code List<Object>} array, and an insertion-ordered {@code Map<String,Object>}
 * ({@link LinkedHashMap}) for a map.
 */
public final class Value {
    private Value() {}

    /** The four bytes that start every encoded Value. The first can never begin valid UTF-8 text. */
    public static final byte[] MAGIC = {(byte) 0xF0, 0x53, 0x56, 0x01};
    /** The deepest nesting accepted (the outermost container is depth 0). */
    public static final int MAX_DEPTH = 64;

    /** Why a byte string is not a Value (or a Java object cannot be one), and where. */
    public static final class FormatException extends RuntimeException {
        public final int offset;

        public FormatException(String message, int offset) {
            super(message + " (at byte " + offset + ")");
            this.offset = offset;
        }
    }

    /** True when the data starts like an encoded Value (a plain text payload never can). */
    public static boolean looksEncoded(byte[] data) {
        return data.length > 0 && data[0] == MAGIC[0];
    }

    /** The wire form of {@code value}, magic included. */
    public static byte[] encode(Object value) {
        ByteArrayOutputStream out = new ByteArrayOutputStream();
        out.write(MAGIC, 0, MAGIC.length);
        encodeValue(value, out, 0);
        return out.toByteArray();
    }

    private static void putLength(ByteArrayOutputStream out, long n) {
        if (n > 0xFFFFFFFFL) throw new FormatException("a length does not fit the 32-bit field of the wire format", out.size());
        putInt(out, (int) n);
    }

    private static void putInt(ByteArrayOutputStream out, int v) {
        for (int i = 0; i < 4; i++) out.write((v >>> (8 * i)) & 0xFF);
    }

    private static void putLong(ByteArrayOutputStream out, long v) {
        for (int i = 0; i < 8; i++) out.write((int) ((v >>> (8 * i)) & 0xFF));
    }

    private static void putText(ByteArrayOutputStream out, String s) {
        byte[] raw;
        try {
            // The default encoder reports (throws on) a lone surrogate instead of writing a replacement.
            ByteBuffer exact = StandardCharsets.UTF_8.newEncoder().encode(CharBuffer.wrap(s));
            raw = new byte[exact.remaining()];
            exact.get(raw);
        } catch (CharacterCodingException e) {
            throw new FormatException("a string is not valid UTF-8", out.size());
        }
        putLength(out, raw.length);
        out.write(raw, 0, raw.length);
    }

    @SuppressWarnings("unchecked")
    private static void encodeValue(Object value, ByteArrayOutputStream out, int depth) {
        if (depth > MAX_DEPTH) throw new FormatException("value is nested deeper than MAX_DEPTH", out.size());
        if (value == null) {
            out.write(0);
        } else if (value instanceof Boolean b) {
            out.write(b ? 2 : 1);
        } else if (value instanceof Long || value instanceof Integer || value instanceof Short || value instanceof Byte) {
            out.write(3);
            putLong(out, ((Number) value).longValue());
        } else if (value instanceof Double || value instanceof Float) {
            out.write(4);
            putLong(out, Double.doubleToRawLongBits(((Number) value).doubleValue()));
        } else if (value instanceof String s) {
            out.write(5);
            putText(out, s);
        } else if (value instanceof byte[] bytes) {
            out.write(6);
            putLength(out, bytes.length);
            out.write(bytes, 0, bytes.length);
        } else if (value instanceof List<?> items) {
            out.write(7);
            putLength(out, items.size());
            for (Object item : items) encodeValue(item, out, depth + 1);
        } else if (value instanceof Map<?, ?> map) {
            out.write(8);
            putLength(out, map.size()); // a java.util.Map cannot hold a key twice
            for (Map.Entry<?, ?> entry : map.entrySet()) {
                if (!(entry.getKey() instanceof String key)) throw new FormatException("map keys must be strings", out.size());
                putText(out, key);
                encodeValue(entry.getValue(), out, depth + 1);
            }
        } else {
            throw new FormatException("cannot encode a " + value.getClass().getSimpleName(), out.size());
        }
    }

    /** Parses a whole message. */
    public static Object decode(byte[] data) {
        if (data.length < 4 || data[0] != MAGIC[0] || data[1] != MAGIC[1] || data[2] != MAGIC[2]) throw new FormatException("not an encoded Value (bad magic)", 0);
        if (data[3] != MAGIC[3]) throw new FormatException("unsupported Value wire version " + (data[3] & 0xFF), 3);
        Reader reader = new Reader(data, 4);
        Object value = reader.value(0);
        if (reader.pos != data.length) throw new FormatException("bytes follow the value", reader.pos);
        return value;
    }

    private static final class Reader {
        final byte[] data;
        int pos;

        Reader(byte[] data, int pos) {
            this.data = data;
            this.pos = pos;
        }

        int remaining() {
            return data.length - pos;
        }

        long u32(String what) {
            if (remaining() < 4) throw new FormatException("input ends inside " + what, pos);
            long v = ByteBuffer.wrap(data, pos, 4).order(ByteOrder.LITTLE_ENDIAN).getInt() & 0xFFFFFFFFL;
            pos += 4;
            return v;
        }

        long u64() {
            if (remaining() < 8) throw new FormatException("input ends inside a number", pos);
            long v = ByteBuffer.wrap(data, pos, 8).order(ByteOrder.LITTLE_ENDIAN).getLong();
            pos += 8;
            return v;
        }

        byte[] take(long n) {
            if (n > remaining()) throw new FormatException("a length runs past the end of the input", pos);
            byte[] b = new byte[(int) n];
            System.arraycopy(data, pos, b, 0, (int) n);
            pos += (int) n;
            return b;
        }

        String text() {
            long n = u32("a length");
            int start = pos;
            byte[] raw = take(n);
            try {
                return StandardCharsets.UTF_8.newDecoder().onMalformedInput(CodingErrorAction.REPORT).onUnmappableCharacter(CodingErrorAction.REPORT)
                        .decode(ByteBuffer.wrap(raw)).toString();
            } catch (CharacterCodingException e) {
                throw new FormatException("a string is not valid UTF-8", start);
            }
        }

        Object value(int depth) {
            if (depth > MAX_DEPTH) throw new FormatException("value is nested deeper than MAX_DEPTH", pos);
            if (remaining() < 1) throw new FormatException("input ends inside a value", pos);
            int tag = data[pos++] & 0xFF;
            switch (tag) {
                case 0: return null;
                case 1: return Boolean.FALSE;
                case 2: return Boolean.TRUE;
                case 3: return u64();
                case 4: return Double.longBitsToDouble(u64());
                case 5: return text();
                case 6: return take(u32("a length"));
                case 7: {
                    long n = u32("a length");
                    if (n > remaining()) throw new FormatException("an array count is larger than the input that remains", pos);
                    List<Object> items = new ArrayList<>((int) n);
                    for (long i = 0; i < n; i++) items.add(value(depth + 1));
                    return items;
                }
                case 8: {
                    long n = u32("a length");
                    if (n * 5 > remaining()) throw new FormatException("a map count is larger than the input that remains", pos);
                    Map<String, Object> map = new LinkedHashMap<>();
                    Set<String> seen = new HashSet<>();
                    for (long i = 0; i < n; i++) {
                        int at = pos;
                        String key = text();
                        if (!seen.add(key)) throw new FormatException("a map has the key twice", at);
                        map.put(key, value(depth + 1));
                    }
                    return map;
                }
                default: throw new FormatException("unknown value tag " + tag, pos - 1);
            }
        }
    }

    /** The text the cross-language test vectors use (see Value.hpp): two values are equal exactly when their text is. */
    public static String canonical(Object value) {
        StringBuilder sb = new StringBuilder();
        canonicalInto(value, sb);
        return sb.toString();
    }

    private static void hex(byte[] bytes, StringBuilder sb) {
        for (byte b : bytes) sb.append(String.format("%02x", b & 0xFF));
    }

    private static void canonicalInto(Object value, StringBuilder sb) {
        if (value == null) {
            sb.append("nil");
        } else if (value instanceof Boolean b) {
            sb.append(b ? "true" : "false");
        } else if (value instanceof Long l) {
            sb.append("i:").append(l);
        } else if (value instanceof Double d) {
            sb.append("f:").append(String.format("%016x", Double.doubleToRawLongBits(d)));
        } else if (value instanceof String s) {
            sb.append("s:");
            hex(s.getBytes(StandardCharsets.UTF_8), sb);
        } else if (value instanceof byte[] bytes) {
            sb.append("b:");
            hex(bytes, sb);
        } else if (value instanceof List<?> items) {
            sb.append('[');
            boolean first = true;
            for (Object item : items) {
                if (!first) sb.append(',');
                first = false;
                canonicalInto(item, sb);
            }
            sb.append(']');
        } else if (value instanceof Map<?, ?> map) {
            sb.append('{');
            boolean first = true;
            for (Map.Entry<?, ?> entry : map.entrySet()) {
                if (!first) sb.append(',');
                first = false;
                hex(((String) entry.getKey()).getBytes(StandardCharsets.UTF_8), sb);
                sb.append(':');
                canonicalInto(entry.getValue(), sb);
            }
            sb.append('}');
        } else {
            throw new FormatException("no canonical text for a " + value.getClass().getSimpleName(), 0);
        }
    }
}
