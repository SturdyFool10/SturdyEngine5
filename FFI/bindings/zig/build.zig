//! Zig package for the Sturdy Engine C ABI.
//!
//! Use it from another project:
//!
//!     const sturdy = b.dependency("sturdy", .{});
//!     exe.root_module.addImport("sturdy", sturdy.module("sturdy"));
//!     exe.root_module.linkSystemLibrary("sturdy", .{});   // the engine library; a plugin omits this and leaves the symbols to the loader
//!
//! `zig build test` compiles every declaration (the comptime layout checks in `sturdy.zig` run) without linking the engine.
const std = @import("std");

pub fn build(b: *std.Build) void {
    const target = b.standardTargetOptions(.{});
    const optimize = b.standardOptimizeOption(.{});

    const sturdy = b.addModule("sturdy", .{
        .root_source_file = b.path("sturdy.zig"),
        .target = target,
        .optimize = optimize,
    });

    const check = b.addObject(.{
        .name = "sturdy_check",
        .root_module = b.createModule(.{
            .root_source_file = b.path("check.zig"),
            .target = target,
            .optimize = optimize,
            .imports = &.{.{ .name = "sturdy", .module = sturdy }},
        }),
    });
    const test_step = b.step("test", "Compile every declaration and run the comptime layout checks");
    test_step.dependOn(&check.step);
}
