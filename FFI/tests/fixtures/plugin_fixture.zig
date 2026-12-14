//! The same plugin as `PluginFixture.c` and `plugin_fixture.rs`, written in Zig against the generated binding (`FFI/bindings/zig/sturdy.zig`).
//! It logs to the file named by STURDY_PLUGIN_TEST_LOG so `PluginFfiTest` can run its identical checks against a library built by
//! another toolchain. Nothing is linked to the engine: the host passes everything through `SturdyPluginHost`.
//!
//! Build: zig build-lib -dynamic -O ReleaseFast --dep sturdy -Mroot=plugin_fixture.zig -Msturdy=../../bindings/zig/sturdy.zig -lc

const std = @import("std");
const s = @import("sturdy");

fn record(comptime fmt: []const u8, args: anytype) void {
    const path = std.c.getenv("STURDY_PLUGIN_TEST_LOG") orelse return;
    const file = std.c.fopen(path, "a") orelse return;
    defer _ = std.c.fclose(file);
    var buffer: [512]u8 = undefined;
    const line = std.fmt.bufPrint(&buffer, fmt ++ "\n", args) catch return;
    _ = std.c.fwrite(line.ptr, 1, line.len, file);
}

fn nameOf(user_data: ?*anyopaque) []const u8 {
    return std.mem.span(@as([*:0]const u8, @ptrCast(user_data.?)));
}

fn onInitialized(_: s.SturdyEngine, user_data: ?*anyopaque) callconv(.c) u8 {
    record("init:{s}", .{nameOf(user_data)});
    return 1;
}

fn onShutdown(_: s.SturdyEngine, user_data: ?*anyopaque) callconv(.c) void {
    record("shutdown:{s}", .{nameOf(user_data)});
}

fn onDestroy(user_data: ?*anyopaque) callconv(.c) void {
    record("destroy:{s}", .{nameOf(user_data)});
}

fn add(host: *const s.SturdyPluginHost, name: [*:0]const u8, dependency: ?[*:0]const u8, with_callbacks: bool) bool {
    var after = [_][*c]const u8{if (dependency) |d| d else null};
    var module = s.zero(s.SturdyGameModule);
    module.struct_size = @sizeOf(s.SturdyGameModule);
    module.name = name;
    module.after_count = if (dependency != null) 1 else 0;
    module.after = if (dependency != null) &after else null;
    module.logic.struct_size = @sizeOf(s.SturdyGameLogic);
    module.logic.user_data = @constCast(@ptrCast(name));
    if (with_callbacks) {
        module.logic.on_engine_initialized = &onInitialized;
        module.logic.on_shutdown = &onShutdown;
    }
    module.logic.destroy = &onDestroy;
    return host.add_module.?(host.context, &module) == s.STURDY_OK;
}

export fn sturdy_plugin_entry(host_ptr: [*c]const s.SturdyPluginHost, reason: i32, state: ?*anyopaque) callconv(.c) i32 {
    const host = host_ptr.*;
    if (reason == s.STURDY_PLUGIN_UNLOAD) {
        record("unload state={s}", .{if (state == null) "none" else "set"});
        if (state) |p| {
            const generation: *i32 = @ptrCast(@alignCast(p));
            record("unload generation={d}", .{generation.*});
            std.c.free(generation);
        }
        return s.STURDY_OK;
    }

    record("load path={s}", .{std.mem.span(host.path)});
    _ = host.set_info.?(host.context, "zig", "fixture", null);

    // Generation counter carried across a reload through prior_state: plain data on the C heap, so it outlives this library.
    var generation: i32 = 1;
    if (host.prior_state) |p| {
        const previous: *i32 = @ptrCast(@alignCast(p));
        record("prior generation={d}", .{previous.*});
        generation = previous.* + 1;
        std.c.free(previous);
    }
    const cell: *i32 = @ptrCast(@alignCast(std.c.malloc(@sizeOf(i32)) orelse return s.STURDY_ERROR_OUT_OF_MEMORY));
    cell.* = generation;
    host.set_state.?(host.context, cell);

    if (!add(&host, "fixture.a", null, true) or !add(&host, "fixture.b", "fixture.a", false)) return s.STURDY_ERROR_INTERNAL;
    if (host.add_module.?(host.context, null) != s.STURDY_ERROR_INVALID_ARGUMENT) return s.STURDY_ERROR_INTERNAL;
    if (std.c.getenv("STURDY_PLUGIN_TEST_REFUSE")) |v| {
        if (std.mem.eql(u8, std.mem.span(v), "1")) return s.STURDY_ERROR_CALLBACK_FAILED;
    }
    return s.STURDY_OK;
}
