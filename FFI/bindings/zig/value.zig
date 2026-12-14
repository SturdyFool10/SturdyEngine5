//! The engine's universal dynamic value for Zig: what two pieces of game code written in different languages hand each other.
//!
//! A Lua script calling a Rust system, a Go plugin answering a Python script: every such call crosses the C ABI as bytes (`sturdy_script_call`,
//! `sturdy_script_send`, `sturdy_script_publish`, host functions), and this file reads and writes the bytes. The format is documented in
//! Foundation/src/Foundation/Value.hpp (C++ is the reference); every language's codec is checked against FFI/tests/bindings/value_vectors.txt.
//!
//! `decode` allocates what it returns (strings, arrays, maps) from the allocator you pass: hand it an arena and free everything at once.

const std = @import("std");

/// The four bytes that start every encoded Value. The first can never begin valid UTF-8 text.
pub const magic = [4]u8{ 0xF0, 0x53, 0x56, 0x01 };
/// The deepest nesting accepted (the outermost container is depth 0).
pub const max_depth: u32 = 64;

pub const Entry = struct {
    key: []const u8,
    value: Value,
};

pub const Value = union(enum) {
    nil,
    boolean: bool,
    int: i64,
    float: f64,
    /// UTF-8.
    string: []const u8,
    bytes: []const u8,
    array: []const Value,
    /// Ordered; keys are unique.
    map: []const Entry,

    /// The value stored under `key` when this is a map that has it. The first match wins.
    pub fn get(self: Value, key: []const u8) ?Value {
        switch (self) {
            .map => |entries| for (entries) |e| {
                if (std.mem.eql(u8, e.key, key)) return e.value;
            },
            else => {},
        }
        return null;
    }
};

pub const Error = error{
    BadMagic,
    UnsupportedVersion,
    UnknownTag,
    Truncated,
    TrailingBytes,
    InvalidUtf8,
    TooDeep,
    CountTooLarge,
    DuplicateKey,
    OutOfMemory,
    TooLong,
};

/// True when `data` starts like an encoded Value (a plain text payload never can).
pub fn looksEncoded(data: []const u8) bool {
    return data.len > 0 and data[0] == magic[0];
}

/// The wire form of `value`, magic included, allocated from `allocator`.
pub fn encode(allocator: std.mem.Allocator, value: Value) Error![]u8 {
    var out: std.ArrayList(u8) = .empty;
    errdefer out.deinit(allocator);
    try out.appendSlice(allocator, &magic);
    try encodeValue(allocator, &out, value, 0);
    return out.toOwnedSlice(allocator);
}

fn putU32(allocator: std.mem.Allocator, out: *std.ArrayList(u8), n: usize) Error!void {
    if (n > std.math.maxInt(u32)) return error.TooLong;
    var raw: [4]u8 = undefined;
    std.mem.writeInt(u32, &raw, @intCast(n), .little);
    try out.appendSlice(allocator, &raw);
}

fn putU64(allocator: std.mem.Allocator, out: *std.ArrayList(u8), v: u64) Error!void {
    var raw: [8]u8 = undefined;
    std.mem.writeInt(u64, &raw, v, .little);
    try out.appendSlice(allocator, &raw);
}

fn encodeValue(allocator: std.mem.Allocator, out: *std.ArrayList(u8), value: Value, depth: u32) Error!void {
    if (depth > max_depth) return error.TooDeep;
    switch (value) {
        .nil => try out.append(allocator, 0),
        .boolean => |b| try out.append(allocator, if (b) 2 else 1),
        .int => |i| {
            try out.append(allocator, 3);
            try putU64(allocator, out, @bitCast(i));
        },
        .float => |f| {
            try out.append(allocator, 4);
            try putU64(allocator, out, @bitCast(f));
        },
        .string => |s| {
            if (!std.unicode.utf8ValidateSlice(s)) return error.InvalidUtf8;
            try out.append(allocator, 5);
            try putU32(allocator, out, s.len);
            try out.appendSlice(allocator, s);
        },
        .bytes => |b| {
            try out.append(allocator, 6);
            try putU32(allocator, out, b.len);
            try out.appendSlice(allocator, b);
        },
        .array => |items| {
            try out.append(allocator, 7);
            try putU32(allocator, out, items.len);
            for (items) |item| try encodeValue(allocator, out, item, depth + 1);
        },
        .map => |entries| {
            for (entries, 0..) |a, i| {
                for (entries[i + 1 ..]) |b| {
                    if (std.mem.eql(u8, a.key, b.key)) return error.DuplicateKey;
                }
            }
            try out.append(allocator, 8);
            try putU32(allocator, out, entries.len);
            for (entries) |e| {
                if (!std.unicode.utf8ValidateSlice(e.key)) return error.InvalidUtf8;
                try putU32(allocator, out, e.key.len);
                try out.appendSlice(allocator, e.key);
                try encodeValue(allocator, out, e.value, depth + 1);
            }
        },
    }
}

const Reader = struct {
    data: []const u8,
    pos: usize,
    allocator: std.mem.Allocator,

    fn remaining(self: *const Reader) usize {
        return self.data.len - self.pos;
    }

    fn u32_(self: *Reader) Error!u32 {
        if (self.remaining() < 4) return error.Truncated;
        const v = std.mem.readInt(u32, self.data[self.pos..][0..4], .little);
        self.pos += 4;
        return v;
    }

    fn u64_(self: *Reader) Error!u64 {
        if (self.remaining() < 8) return error.Truncated;
        const v = std.mem.readInt(u64, self.data[self.pos..][0..8], .little);
        self.pos += 8;
        return v;
    }

    fn take(self: *Reader, n: u32) Error![]const u8 {
        if (n > self.remaining()) return error.Truncated;
        const s = self.data[self.pos..][0..n];
        self.pos += n;
        return s;
    }

    fn text(self: *Reader) Error![]const u8 {
        const n = try self.u32_();
        const raw = try self.take(n);
        if (!std.unicode.utf8ValidateSlice(raw)) return error.InvalidUtf8;
        return self.allocator.dupe(u8, raw);
    }

    fn value(self: *Reader, depth: u32) Error!Value {
        if (depth > max_depth) return error.TooDeep;
        if (self.remaining() < 1) return error.Truncated;
        const tag = self.data[self.pos];
        self.pos += 1;
        switch (tag) {
            0 => return .nil,
            1 => return .{ .boolean = false },
            2 => return .{ .boolean = true },
            3 => return .{ .int = @bitCast(try self.u64_()) },
            4 => return .{ .float = @bitCast(try self.u64_()) },
            5 => return .{ .string = try self.text() },
            6 => {
                const n = try self.u32_();
                return .{ .bytes = try self.allocator.dupe(u8, try self.take(n)) };
            },
            7 => {
                const n = try self.u32_();
                if (n > self.remaining()) return error.CountTooLarge;
                const items = try self.allocator.alloc(Value, n);
                for (items) |*item| item.* = try self.value(depth + 1);
                return .{ .array = items };
            },
            8 => {
                const n = try self.u32_();
                if (@as(u64, n) * 5 > self.remaining()) return error.CountTooLarge;
                const entries = try self.allocator.alloc(Entry, n);
                for (entries, 0..) |*entry, i| {
                    entry.key = try self.text();
                    for (entries[0..i]) |earlier| {
                        if (std.mem.eql(u8, earlier.key, entry.key)) return error.DuplicateKey;
                    }
                    entry.value = try self.value(depth + 1);
                }
                return .{ .map = entries };
            },
            else => return error.UnknownTag,
        }
    }
};

/// Parses a whole message. What it returns is allocated from `allocator` (use an arena); on error some of it may have been allocated too.
pub fn decode(allocator: std.mem.Allocator, data: []const u8) Error!Value {
    if (data.len < 4 or !std.mem.eql(u8, data[0..3], magic[0..3])) return error.BadMagic;
    if (data[3] != magic[3]) return error.UnsupportedVersion;
    var reader = Reader{ .data = data, .pos = 4, .allocator = allocator };
    const v = try reader.value(0);
    if (reader.remaining() != 0) return error.TrailingBytes;
    return v;
}

/// The text the cross-language test vectors use (see Value.hpp): two values are equal exactly when their text is.
pub fn canonical(allocator: std.mem.Allocator, value: Value) Error![]u8 {
    var out: std.ArrayList(u8) = .empty;
    errdefer out.deinit(allocator);
    try canonicalInto(allocator, &out, value);
    return out.toOwnedSlice(allocator);
}

fn hexInto(allocator: std.mem.Allocator, out: *std.ArrayList(u8), bytes: []const u8) Error!void {
    const digits = "0123456789abcdef";
    for (bytes) |b| {
        try out.append(allocator, digits[b >> 4]);
        try out.append(allocator, digits[b & 15]);
    }
}

fn canonicalInto(allocator: std.mem.Allocator, out: *std.ArrayList(u8), value: Value) Error!void {
    switch (value) {
        .nil => try out.appendSlice(allocator, "nil"),
        .boolean => |b| try out.appendSlice(allocator, if (b) "true" else "false"),
        .int => |i| {
            var buf: [32]u8 = undefined;
            try out.appendSlice(allocator, "i:");
            try out.appendSlice(allocator, std.fmt.bufPrint(&buf, "{d}", .{i}) catch unreachable);
        },
        .float => |f| {
            var raw: [8]u8 = undefined;
            std.mem.writeInt(u64, &raw, @bitCast(f), .big);
            try out.appendSlice(allocator, "f:");
            try hexInto(allocator, out, &raw);
        },
        .string => |s| {
            try out.appendSlice(allocator, "s:");
            try hexInto(allocator, out, s);
        },
        .bytes => |b| {
            try out.appendSlice(allocator, "b:");
            try hexInto(allocator, out, b);
        },
        .array => |items| {
            try out.append(allocator, '[');
            for (items, 0..) |item, i| {
                if (i > 0) try out.append(allocator, ',');
                try canonicalInto(allocator, out, item);
            }
            try out.append(allocator, ']');
        },
        .map => |entries| {
            try out.append(allocator, '{');
            for (entries, 0..) |e, i| {
                if (i > 0) try out.append(allocator, ',');
                try hexInto(allocator, out, e.key);
                try out.append(allocator, ':');
                try canonicalInto(allocator, out, e.value);
            }
            try out.append(allocator, '}');
        },
    }
}
