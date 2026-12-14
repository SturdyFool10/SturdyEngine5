//! Checks value.zig against the vector list every language's codec shares (FFI/tests/bindings/value_vectors.txt, imported as "vectors").
//!
//!     zig test --dep vectors -Mroot=value_test.zig -Mvectors=../../tests/bindings/value_vectors.txt

const std = @import("std");
const value = @import("value.zig");

const vectors = @embedFile("vectors");

fn fromHex(allocator: std.mem.Allocator, hex: []const u8) ![]u8 {
    const out = try allocator.alloc(u8, hex.len / 2);
    _ = try std.fmt.hexToBytes(out, hex);
    return out;
}

test "shared vectors" {
    var arena_state = std.heap.ArenaAllocator.init(std.testing.allocator);
    defer arena_state.deinit();
    const arena = arena_state.allocator();

    var ok: usize = 0;
    var bad: usize = 0;
    var lines = std.mem.splitScalar(u8, vectors, '\n');
    while (lines.next()) |line| {
        if (line.len == 0 or line[0] == '#') continue;
        var parts = std.mem.splitScalar(u8, line, ' ');
        const kind = parts.next().?;
        const name = parts.next().?;
        const bytes = try fromHex(arena, parts.next().?);
        if (std.mem.eql(u8, kind, "ok")) {
            const expected = parts.next().?;
            const decoded = value.decode(arena, bytes) catch |err| {
                std.debug.print("{s}: should decode, got {s}\n", .{ name, @errorName(err) });
                return error.TestUnexpectedResult;
            };
            const text = try value.canonical(arena, decoded);
            if (!std.mem.eql(u8, text, expected)) {
                std.debug.print("{s}: canonical text {s}, want {s}\n", .{ name, text, expected });
                return error.TestUnexpectedResult;
            }
            const again = try value.encode(arena, decoded);
            if (!std.mem.eql(u8, again, bytes)) {
                std.debug.print("{s}: re-encoded to different bytes\n", .{name});
                return error.TestUnexpectedResult;
            }
            ok += 1;
        } else {
            if (value.decode(arena, bytes)) |_| {
                std.debug.print("{s}: should be refused\n", .{name});
                return error.TestUnexpectedResult;
            } else |_| {}
            bad += 1;
        }
    }
    try std.testing.expect(ok >= 20 and bad >= 20);
    std.debug.print("zig: {d} ok vectors, {d} bad vectors\n", .{ ok, bad });
}

test "build and look up" {
    var arena_state = std.heap.ArenaAllocator.init(std.testing.allocator);
    defer arena_state.deinit();
    const arena = arena_state.allocator();

    const entries = [_]value.Entry{
        .{ .key = "name", .value = .{ .string = "enemy.7" } },
        .{ .key = "hp", .value = .{ .int = 120 } },
    };
    const data = try value.encode(arena, .{ .map = &entries });
    try std.testing.expect(value.looksEncoded(data));
    try std.testing.expect(!value.looksEncoded("hello"));
    const back = try value.decode(arena, data);
    try std.testing.expectEqual(@as(i64, 120), back.get("hp").?.int);
    try std.testing.expect(back.get("missing") == null);

    const twice = [_]value.Entry{ .{ .key = "a", .value = .nil }, .{ .key = "a", .value = .nil } };
    try std.testing.expectError(error.DuplicateKey, value.encode(arena, .{ .map = &twice }));
}
