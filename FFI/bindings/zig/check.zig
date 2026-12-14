//! Forces every declaration of the binding to be analysed (Zig is lazy), so a bad type or a layout assertion fails `zig build test`.
const std = @import("std");
const s = @import("sturdy");

comptime {
    @setEvalBranchQuota(1_000_000_000);
    const info = @typeInfo(s).@"struct";
    const names = if (@hasField(std.builtin.Type.Struct, "decl_names")) info.decl_names else blk: {
        var n: [info.decls.len][:0]const u8 = undefined;
        for (info.decls, 0..) |d, i| n[i] = d.name;
        break :blk &n;
    };
    for (names) |d| _ = &@field(s, d);
}
