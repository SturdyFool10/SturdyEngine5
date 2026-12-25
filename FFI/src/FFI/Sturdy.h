/// SturdyEngine 5 stable C ABI.
///
/// This is the language-neutral seam every non-C++ consumer (Rust, C#, Java, ...) binds against.
/// Its core is the application-hosting seam — configure a runtime, supply game-logic callbacks,
/// drive per-frame camera/lighting/render-graph choices, and read input — plus, for a caller that
/// needs to do its own GPU work, the RHI resource surface: buffers, textures, samplers, bind
/// groups, pipelines, command encoding, and ray tracing (see "RHI resources" and "Ray tracing"
/// below), plus per-surface presentation/HDR control (see "Presentation and HDR" below).
/// Render-graph tuning (shadow, ambient occlusion, anti-aliasing, bloom, tone-mapping, ReSTIR
/// GI, motion blur) is exposed via the `Sturdy*Settings` structs and their `_init` functions
/// below; anything finer than that still reaches for `sturdy_native_*`.
///
/// Every rule below exists because a foreign caller cannot be trusted to honor a C++-side
/// invariant the way a same-language caller would.
///
/// ## Boundary rules
///
/// - **No C++ crosses this header.** Only fixed-width scalars, enums with an explicit 32-bit
///   sentinel, pointers, and structs of those. No `std::` types, no exceptions, no virtual
///   dispatch, no templates. This is what keeps the ABI identical across the Microsoft C++ ABI
///   (Clang-on-Windows) and the Itanium ABI (Linux/macOS/FreeBSD).
/// - **No exception ever escapes.** Every entry point below catches everything and converts it to
///   a `SturdyResult`. Conversely, a callback you supply must never unwind into engine code — a
///   Rust panic or a .NET exception crossing back through a function pointer is undefined
///   behavior. Catch on your own side of the boundary.
/// - **Handles are scope-bound.** `SturdyEngine` and `SturdyFrame` are only valid for the duration
///   of the callback that received them. Storing one and using it later is detected and rejected
///   with `STURDY_ERROR_HANDLE_EXPIRED`, not silently dereferenced — this is what makes the
///   boundary safe for a garbage-collected caller that might hold a wrapper object past its scope.
/// - **Structs are versioned by size.** Every caller-supplied struct begins with `struct_size`.
///   Always set it to `sizeof` the struct as your binding sees it. Fields are only ever appended,
///   so a newer engine can serve an older caller and reject a caller from the future.
/// - **Outputs are written only on success.** When a call returns anything other than `STURDY_OK`,
///   its output parameters are left exactly as the caller passed them. Zero-initialize them if you
///   intend to inspect them regardless of status, rather than reading whatever was on the stack.
///   The one exception is the string convention below, which fills `*out_length` even when it
///   reports `STURDY_ERROR_BUFFER_TOO_SMALL` — that length is what the caller needs to retry.
///
/// ## String outputs
///
/// Functions returning text take `char *buffer, size_t capacity, size_t *out_length`. They write at
/// most `capacity` bytes including the null terminator, always null-terminate when `capacity` is
/// nonzero, and set `*out_length` to the number of bytes required *including* the terminator.
/// Pass `NULL`/`0` to ask for the required size, then call again with a buffer that size. A
/// truncated write returns `STURDY_ERROR_BUFFER_TOO_SMALL` and still fills `*out_length`.
///
/// Caller-provided buffers rather than engine-owned pointers: it removes every question about who
/// frees what and how long a returned pointer stays valid, which is the part of a C ABI that most
/// often goes wrong across a language boundary.
///
/// ## Supported targets
///
/// 64-bit only, matching the engine itself: Windows/Linux/macOS/FreeBSD on x86-64 and Arm64.
/// wasm32 is not a supported ABI consumer target (32-bit pointers, different calling convention).
#ifndef STURDY_FFI_STURDY_H
#define STURDY_FFI_STURDY_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// ---------------------------------------------------------------------------------------------
// Linkage
// ---------------------------------------------------------------------------------------------

/// Symbol visibility for the ABI.
///
/// `STURDY_FFI_SHARED` is defined by the build for consumers of a shared build; the engine's own
/// translation units additionally define `STURDY_FFI_BUILD` so the same declarations export
/// rather than import.
#if defined(_WIN32)
#if defined(STURDY_FFI_BUILD) && defined(STURDY_FFI_SHARED)
#define STURDY_ABI __declspec(dllexport)
#elif defined(STURDY_FFI_SHARED)
#define STURDY_ABI __declspec(dllimport)
#else
#define STURDY_ABI
#endif
#else
#if defined(STURDY_FFI_BUILD) || defined(STURDY_FFI_SHARED)
#define STURDY_ABI __attribute__((visibility("default")))
#else
#define STURDY_ABI
#endif
#endif

/// Calling convention for every ABI entry point and callback.
///
/// Deliberately empty. Every target in the engine's matrix is 64-bit, where each platform has
/// exactly one C calling convention (Windows x64, SysV AMD64, AAPCS64) — there is no `__cdecl` vs
/// `__stdcall` ambiguity to pin down, and no MinGW target exists that would reintroduce one. The
/// macro is spelled out anyway so that a future 32-bit or unusual target has one place to change.
#define STURDY_ABI_CALL

// ---------------------------------------------------------------------------------------------
// Primitives
// ---------------------------------------------------------------------------------------------

/// Boolean with a pinned width.
///
/// `uint8_t` rather than `bool`/`_Bool` so the size is identical regardless of which language and
/// compiler is on the other side. Compare against zero rather than against `STURDY_TRUE`: any
/// nonzero value read out of the engine means true.
typedef uint8_t SturdyBool;

#define STURDY_FALSE ((SturdyBool)0)
#define STURDY_TRUE ((SturdyBool)1)

/// ABI version this header declares.
///
/// Major changes when an existing declaration changes meaning, layout, or disappears; minor
/// changes when declarations are appended. Check it at load time with
/// `sturdy_abi_version_major()` / `sturdy_abi_version_minor()` before calling anything else.
#define STURDY_ABI_VERSION_MAJOR 0u
#define STURDY_ABI_VERSION_MINOR 62u

// ---------------------------------------------------------------------------------------------
// Results
// ---------------------------------------------------------------------------------------------

/// Status returned by every fallible entry point.
///
/// Each enum in this header carries an explicit `0x7fffffff` sentinel so the underlying type is a
/// full 32 bits on every compiler, rather than something a compiler may narrow to `char` or
/// `short` based on the values present.
typedef enum SturdyResult {
    /// The call succeeded.
    STURDY_OK = 0,
    /// A required pointer was null, or a value was outside its documented range.
    STURDY_ERROR_INVALID_ARGUMENT = 1,
    /// A handle was never valid, or carried the wrong kind.
    STURDY_ERROR_INVALID_HANDLE = 2,
    /// A handle was valid once but its callback scope has ended. See the handle scope rules above.
    STURDY_ERROR_HANDLE_EXPIRED = 3,
    /// A `struct_size` field did not match any layout this engine build understands.
    STURDY_ERROR_UNSUPPORTED_STRUCT_SIZE = 4,
    /// The engine failed to initialize; the window or graphics device could not be created.
    STURDY_ERROR_INITIALIZATION_FAILED = 5,
    /// A caller-supplied callback reported failure.
    STURDY_ERROR_CALLBACK_FAILED = 6,
    /// A runtime is already executing in this process. Only one may run at a time.
    STURDY_ERROR_ALREADY_RUNNING = 7,
    /// An allocation failed.
    STURDY_ERROR_OUT_OF_MEMORY = 8,
    /// An unexpected internal failure. `sturdy_last_error_message()` carries the detail.
    STURDY_ERROR_INTERNAL = 9,
    /// A supplied text buffer was too small. The output length was still written; call again with
    /// a buffer of that size.
    STURDY_ERROR_BUFFER_TOO_SMALL = 10,
    /// The requested capability is not present on this device or in this build — a Vulkan handle
    /// query on a D3D12 device, or a native handle query when native access was not enabled.
    STURDY_ERROR_NOT_AVAILABLE = 11,
    /// An index was past the end of the collection being enumerated.
    STURDY_ERROR_OUT_OF_RANGE = 12,
    /// The entity was never valid, or has been destroyed. Expected in ordinary use — an entity can
    /// die between the frame you stored it and the frame you used it.
    STURDY_ERROR_ENTITY_NOT_ALIVE = 13,
    /// The entity does not carry the requested component.
    STURDY_ERROR_COMPONENT_MISSING = 14,
    /// The entity already carries that component.
    STURDY_ERROR_COMPONENT_PRESENT = 15,
    /// The component cannot be accessed as raw bytes because its C++ type is not trivially
    /// copyable. See `sturdy_ecs_component_info`.
    STURDY_ERROR_COMPONENT_NOT_BLITTABLE = 16,
    /// The world cannot be changed right now — an iteration is in progress on this thread, or a
    /// system schedule is running.
    STURDY_ERROR_BUSY = 17,
    /// The GPU device was lost (driver crash/reset, surprise-removed adapter, ...). Every
    /// resource and command buffer from before this point is invalid; the engine cannot recover
    /// within this process.
    STURDY_ERROR_DEVICE_LOST = 18,
    STURDY_RESULT_FORCE_U32 = 0x7fffffff
} SturdyResult;

/// Detail for the most recent failing call **on the calling thread**.
///
/// @return A null-terminated UTF-8 string, never null; empty when the last call succeeded. The
///         pointer stays valid until the next ABI call on this same thread, so copy it if you
///         need to keep it. Never freed by the caller.
/// @note Thread-local by design: engine frames can run on their own render threads, so a
///       process-wide error slot would let one thread's failure overwrite another's.
STURDY_ABI const char *STURDY_ABI_CALL sturdy_last_error_message(void);

// ---------------------------------------------------------------------------------------------
// Stack traces
// ---------------------------------------------------------------------------------------------
//
// When a call fails, `sturdy_last_error_message()` says what went wrong; the trace says WHERE, across languages. A trace is a list of
// frames, innermost first, drawn from three layers:
//
//   FOREIGN  the call site the calling language announced with `sturdy_trace_set_foreign_call_site` ("src/game/inventory.rs:118");
//   SCOPE    named engine scopes ("Renderer::submit_frame"): the engine's own logical stack. These need no symbols, survive stripped
//            builds and exist on WebAssembly, where a native stack cannot be walked;
//   UNWOUND  engine scopes an exception traveled through before it was caught at the ABI boundary: the logical stack at the throw;
//   NATIVE   machine frames as module + offset (+ symbol and file/line when the platform provides them). The offset is stable across
//            runs, so a foreign debugger can symbolize it offline against the module's debug info even when this process could not.
//
// Reading a trace never changes the error state, and a trace belongs to the thread that made the failing call. Strings inside a
// `SturdyTraceFrame` stay valid until the next trace call on the same thread.
//
// How much is captured is `SturdyTraceDetail`; the environment variable `STURDY_TRACE=off|scopes|native` sets the initial value.
// Failures that are part of ordinary use (`STURDY_ERROR_BUFFER_TOO_SMALL`, `_OUT_OF_RANGE`, `_ENTITY_NOT_ALIVE`, ...) record only the
// foreign call site, so size-query loops do not pay for a native stack walk.

typedef enum SturdyTraceDetail {
    /// Nothing is captured.
    STURDY_TRACE_DETAIL_OFF = 0,
    /// Foreign call site and engine scopes only. Cheap enough to leave on in release builds. The release-build default.
    STURDY_TRACE_DETAIL_SCOPES = 1,
    /// Scopes plus the native call stack. The debug-build default.
    STURDY_TRACE_DETAIL_NATIVE = 2,
    STURDY_TRACE_DETAIL_FORCE_U32 = 0x7fffffff
} SturdyTraceDetail;

typedef enum SturdyTraceFrameKind {
    /// A machine frame: `address`, `module`, `module_offset`, and `function`/`file`/`line` when known.
    STURDY_TRACE_FRAME_NATIVE = 0,
    /// A named engine scope: `function` is its name.
    STURDY_TRACE_FRAME_SCOPE = 1,
    /// The announced foreign call site: `file`, `line`, `column`, `function`; `module` holds the language tag.
    STURDY_TRACE_FRAME_FOREIGN = 2,
    /// An engine scope an exception unwound through: `function` is its name.
    STURDY_TRACE_FRAME_UNWOUND = 3,
    STURDY_TRACE_FRAME_KIND_FORCE_U32 = 0x7fffffff
} SturdyTraceFrameKind;

typedef struct SturdyTraceFrame {
    /// Set to `sizeof(SturdyTraceFrame)` before the call.
    uint32_t struct_size;
    SturdyTraceFrameKind kind;
    /// Absolute instruction address in this process (native frames), else 0.
    uint64_t address;
    /// Address relative to the load base of `module` (native frames), else 0.
    uint64_t module_offset;
    uint32_t line;
    uint32_t column;
    /// Never null; empty when unknown.
    const char *function;
    /// Never null; empty when unknown.
    const char *file;
    /// Never null. Native: the executable or library path. Foreign: the language tag.
    const char *module;
} SturdyTraceFrame;

/// Chooses how much future failures capture, for the whole process.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_trace_set_detail(SturdyTraceDetail detail);

/// Reads the current capture detail.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_trace_get_detail(SturdyTraceDetail *out_detail);

/// Announces where the calling thread's foreign code is, so a failure inside the engine can be traced back to a line of it. The site
/// stays in force until replaced or cleared, so announcing once per frame or per widget is as valid as before every call. The engine
/// copies the strings (they need not be null-terminated or outlive the call), and re-announcing an identical site allocates nothing.
///
/// @param language Short tag: "rust", "csharp", "java", "python", ...
/// @param file Source file; may be empty.
/// @param line 1-based line, or 0 if unknown.
/// @param column 1-based column, or 0 if unknown.
/// @param function Enclosing function; may be empty.
/// @note Never changes the error state.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_trace_set_foreign_call_site(const char *language,
                                                                          uint32_t language_length,
                                                                          const char *file,
                                                                          uint32_t file_length,
                                                                          uint32_t line,
                                                                          uint32_t column,
                                                                          const char *function,
                                                                          uint32_t function_length);

/// Forgets the calling thread's foreign call site.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_trace_clear_foreign_call_site(void);

/// Replaces the calling thread's trace with the stack at this call (foreign site, engine scopes, native stack per the detail setting).
/// For a foreign language that wants the engine's side of a stack at a moment of its choosing, such as a panic hook.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_trace_capture(void);

/// Number of frames in the calling thread's most recent trace (the last failure's, or the last `sturdy_trace_capture`). Zero if none.
/// Call this before `sturdy_last_error_trace_frame`: it resolves the trace once so the frames can be read cheaply.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_last_error_trace_frame_count(uint32_t *out_count);

/// Reads one frame of the trace counted by `sturdy_last_error_trace_frame_count`, innermost first.
///
/// @return `STURDY_ERROR_OUT_OF_RANGE` when `index` is past the end.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_last_error_trace_frame(uint32_t index, SturdyTraceFrame *out_frame);

/// The whole trace as readable text, one frame per line, with the usual size-query convention (see `copy_string_out` in the ABI notes:
/// pass a null buffer to learn the size; a short buffer gets a truncated, terminated result and `STURDY_ERROR_BUFFER_TOO_SMALL`).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_last_error_trace_format(char *buffer, uint64_t capacity, uint64_t *out_length);

/// Installs process-wide crash handlers (fatal signals on POSIX, the unhandled-exception filter on Windows) that print the crashing
/// thread's engine scopes and native stack before the process dies. Does nothing useful on WebAssembly (returns
/// `STURDY_ERROR_NOT_AVAILABLE`). Safe to call repeatedly.
///
/// @param log_path Also append the report to this file; null or empty for stderr only.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_trace_install_crash_handler(const char *log_path);

/// Major component of the ABI version this library implements.
STURDY_ABI uint32_t STURDY_ABI_CALL sturdy_abi_version_major(void);

/// Minor component of the ABI version this library implements.
STURDY_ABI uint32_t STURDY_ABI_CALL sturdy_abi_version_minor(void);

/// The SturdyEngine release this library was built from, e.g. "0.0.1-alpha". Unlike the ABI version above, which says which declarations exist,
/// this says which build of the engine is behind them; it is the same string every engine archive reports through its own
/// `sturdy_<package>_version()` function. Static storage; never null.
STURDY_ABI const char *STURDY_ABI_CALL sturdy_engine_version(void);

/// The source hash of this library: the hash of the tree git would record if the sources it was built from were committed (identical for identical
/// contents, committed or not; 40 hex characters, or `fp-...` when built outside a repository). Together with `sturdy_engine_version()` it says
/// exactly which sources are behind the binary, so a program can refuse a library built from anything else. Static storage; never null.
STURDY_ABI const char *STURDY_ABI_CALL sturdy_engine_git_hash(void);

// ---------------------------------------------------------------------------------------------
// Logging
// ---------------------------------------------------------------------------------------------
//
// Lets a foreign caller host its own console/log viewer instead of only ever seeing this
// process's stdout: register a callback once, and it receives every log message the engine
// produces from that point on, alongside whatever console/file sinks are already configured.
// Independent of everything else in this header — safe to call before `sturdy_runtime_run`, from
// any thread, at any point in the process's life.

/// Severity of a log message.
typedef enum SturdyLogLevel {
    STURDY_LOG_LEVEL_TRACE = 0,
    STURDY_LOG_LEVEL_DEBUG = 1,
    STURDY_LOG_LEVEL_INFO = 2,
    STURDY_LOG_LEVEL_WARN = 3,
    STURDY_LOG_LEVEL_ERROR = 4,
    STURDY_LOG_LEVEL_CRITICAL = 5,
    STURDY_LOG_LEVEL_FORCE_U32 = 0x7fffffff
} SturdyLogLevel;

/// Handle to a registered log sink, returned by `sturdy_log_add_sink`.
typedef struct SturdyLogSink {
    uint64_t id;
} SturdyLogSink;

/// Invoked once per log message after registration via `sturdy_log_add_sink`.
///
/// @param level Severity of the message.
/// @param message Formatted message text — no timestamp/level prefix, just what was passed to the
///        engine's own `log_info`/`log_warn`/etc. Not null-terminated; use `message_length`. Only
///        valid for the duration of this call — copy it if you need to keep it.
/// @param message_length Byte length of `message`.
/// @param user_data The pointer passed to `sturdy_log_add_sink`, unchanged.
///
/// @note Called from whichever thread produced the log message — this can be any engine thread,
///       concurrently with other callback invocations. Do not block, and do not call back into
///       the engine from within this callback.
typedef void(STURDY_ABI_CALL *SturdyLogCallback)(SturdyLogLevel level,
                                                  const char *message,
                                                  size_t message_length,
                                                  void *user_data);

/// Registers a callback to receive every subsequent log message.
///
/// @param callback Function invoked per message. Must not be null.
/// @param user_data Opaque pointer passed back to `callback` unchanged. May be null.
/// @param out_sink Receives a handle to unregister this sink later with `sturdy_log_remove_sink`.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_log_add_sink(SturdyLogCallback callback,
                                                             void *user_data,
                                                             SturdyLogSink *out_sink);

/// Unregisters a sink added by `sturdy_log_add_sink`. A null/zero handle, or one already removed,
/// is a no-op.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_log_remove_sink(SturdyLogSink sink);

/// Writes one message into the engine's log, so code on the far side of the ABI (a native plugin, a language binding) reports through
/// the same stream as the engine: the same console, log file and registered sinks, filtered by the same level.
///
/// The engine keeps a single severity for everything that is not a problem report: `STURDY_LOG_LEVEL_TRACE`, `_DEBUG` and `_INFO` are
/// all emitted at trace, the lowest, exactly as the engine's own informational messages are. `_WARN`, `_ERROR` and `_CRITICAL` keep
/// theirs.
///
/// @param level Severity. Anything other than the listed values fails with `STURDY_ERROR_INVALID_ARGUMENT`.
/// @param message UTF-8 text, not required to be null-terminated. A null pointer is accepted only with `message_length` 0.
/// @param message_length Byte length of `message`.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_log_message(SturdyLogLevel level, const char *message, size_t message_length);

/// One log message with its origin, delivered to a sink registered with `sturdy_log_add_record_sink`. Every pointer is valid only for the
/// duration of the callback; none is null-terminated.
typedef struct SturdyLogRecord {
    SturdyLogLevel level;
    /// The formatted text alone: no timestamp, level or location prefix.
    const char *message;
    size_t message_length;
    /// Where the message was logged from: the file relative to the project, forward slashes on every platform. Empty (length 0) when nobody
    /// reported an origin.
    const char *file;
    size_t file_length;
    /// 1-based line in `file`, or 0 when unknown.
    uint32_t line;
    /// The enclosing function as the compiler or binding spells it; may be empty.
    const char *function;
    size_t function_length;
    /// The thread that logged it: an opaque number, stable for the thread's life.
    uint64_t thread_id;
    /// Time of the message in nanoseconds since the Unix epoch.
    uint64_t timestamp_ns;
} SturdyLogRecord;

/// Invoked once per log message after registration via `sturdy_log_add_record_sink`.
///
/// @note Same threading rules as `SturdyLogCallback`: any engine thread, possibly concurrently; do not block or call back into the engine.
typedef void(STURDY_ABI_CALL *SturdyLogRecordCallback)(const SturdyLogRecord *record, void *user_data);

/// Like `sturdy_log_add_sink`, but the callback receives the whole record, including the file and line the message came from, so a console or
/// log viewer can show or link to it. Unregister with `sturdy_log_remove_sink`.
///
/// @param callback Function invoked per message. Must not be null.
/// @param user_data Opaque pointer passed back to `callback` unchanged. May be null.
/// @param out_sink Receives the handle to unregister this sink with.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_log_add_record_sink(SturdyLogRecordCallback callback,
                                                                    void *user_data,
                                                                    SturdyLogSink *out_sink);

/// `sturdy_log_message` with an explicit origin, for a binding, plugin or script reporting its own file and line instead of none. The file
/// is resolved like any other (an absolute path under a registered project root becomes project-relative; see
/// `Foundation::add_log_project_root`).
///
/// @param level Severity, as for `sturdy_log_message`.
/// @param message UTF-8 text; a null pointer is accepted only with `message_length` 0.
/// @param message_length Byte length of `message`.
/// @param file Source file, not required to be null-terminated; may be null with `file_length` 0 for an unknown origin.
/// @param file_length Byte length of `file`.
/// @param line 1-based line, or 0.
/// @param function Enclosing function name; may be null with `function_length` 0.
/// @param function_length Byte length of `function`.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_log_message_at(SturdyLogLevel level,
                                                               const char *message,
                                                               size_t message_length,
                                                               const char *file,
                                                               size_t file_length,
                                                               uint32_t line,
                                                               const char *function,
                                                               size_t function_length);

// ---------------------------------------------------------------------------------------------
// Handles
// ---------------------------------------------------------------------------------------------

/// Borrowed reference to the live engine, valid only inside the callback that received it.
///
/// A struct wrapping an integer rather than a raw pointer: the integer is a token that is minted
/// when a callback begins and revoked when it returns, and tokens are never reused. A stale token
/// therefore always resolves to "expired" instead of aliasing a later object.
typedef struct SturdyEngine {
    uint64_t token;
} SturdyEngine;

/// Borrowed reference to the render-frame parameters being built for the current frame.
///
/// Same scope and reuse rules as `SturdyEngine`. Valid only inside `request_render_frame`.
typedef struct SturdyFrame {
    uint64_t token;
} SturdyFrame;

/// Identifies the render surface (window) a frame is being produced for.
///
/// Opaque and informational in this ABI version: use it to tell surfaces apart across callbacks
/// when an application has multiple windows. It carries no lifetime of its own.
typedef struct SturdySurface {
    uint64_t id;
} SturdySurface;

// ---------------------------------------------------------------------------------------------
// Configuration enums
// ---------------------------------------------------------------------------------------------

/// Graphics backend to request.
///
/// `STURDY_BACKEND_DEFAULT` picks the platform's normal choice (D3D12 on Windows, Vulkan
/// elsewhere) and is what a portable caller should use. Requesting a backend the running platform
/// does not build — D3D12 anywhere but Windows — fails initialization rather than silently
/// substituting one, so a mistake surfaces at startup instead of as a confusing later failure.
typedef enum SturdyBackend {
    STURDY_BACKEND_DEFAULT = 0,
    STURDY_BACKEND_VULKAN = 1,
    STURDY_BACKEND_D3D12 = 2,
    STURDY_BACKEND_METAL = 3,
    STURDY_BACKEND_WEBGPU = 4,
    STURDY_BACKEND_FORCE_U32 = 0x7fffffff
} SturdyBackend;

/// Presentation synchronization policy.
typedef enum SturdyVSync {
    STURDY_VSYNC_OFF = 0,
    STURDY_VSYNC_ON = 1,
    /// Tears rather than stalling when a frame misses the refresh deadline.
    STURDY_VSYNC_ADAPTIVE = 2,
    STURDY_VSYNC_FORCE_U32 = 0x7fffffff
} SturdyVSync;

/// Render-graph stages that can be toggled per frame.
typedef enum SturdyRenderFeature {
    STURDY_RENDER_FEATURE_SCENE = 0,
    STURDY_RENDER_FEATURE_SHADOWS = 1,
    STURDY_RENDER_FEATURE_AMBIENT_OCCLUSION = 2,
    STURDY_RENDER_FEATURE_ANTI_ALIASING = 3,
    STURDY_RENDER_FEATURE_BLOOM = 4,
    STURDY_RENDER_FEATURE_TONE_MAPPING = 5,
    /// Collect frame timings for `Renderer::last_frame_timings` (an application's own diagnostics overlay reads them).
    STURDY_RENDER_FEATURE_FRAME_TIMINGS = 6,
    /// Deprecated alias: the engine no longer draws a debug overlay; this now only enables frame timings.
    STURDY_RENDER_FEATURE_DEBUG_OVERLAY = STURDY_RENDER_FEATURE_FRAME_TIMINGS,
    STURDY_RENDER_FEATURE_RESTIR_GI = 7,
    STURDY_RENDER_FEATURE_MOTION_BLUR = 8,
    STURDY_RENDER_FEATURE_FORCE_U32 = 0x7fffffff
} SturdyRenderFeature;

/// Tone-mapping operator applied to the scene's HDR output.
typedef enum SturdyToneMapping {
    STURDY_TONE_MAPPING_NONE = 0,
    STURDY_TONE_MAPPING_REINHARD = 1,
    STURDY_TONE_MAPPING_EXPONENTIAL = 2,
    STURDY_TONE_MAPPING_AGX = 3,
    STURDY_TONE_MAPPING_HERMITE_SPLINE = 4,
    STURDY_TONE_MAPPING_PSYCHO_V = 5,
    STURDY_TONE_MAPPING_FORCE_U32 = 0x7fffffff
} SturdyToneMapping;

/// Mouse buttons, matching the engine's own ordering.
typedef enum SturdyMouseButton {
    STURDY_MOUSE_BUTTON_UNKNOWN = 0,
    STURDY_MOUSE_BUTTON_LEFT = 1,
    STURDY_MOUSE_BUTTON_MIDDLE = 2,
    STURDY_MOUSE_BUTTON_RIGHT = 3,
    STURDY_MOUSE_BUTTON_EXTRA1 = 4,
    STURDY_MOUSE_BUTTON_EXTRA2 = 5,
    STURDY_MOUSE_BUTTON_FORCE_U32 = 0x7fffffff
} SturdyMouseButton;

// ---------------------------------------------------------------------------------------------
// Frame input
// ---------------------------------------------------------------------------------------------

/// Per-frame timing and surface geometry, supplied by the engine to `request_render_frame`.
///
/// Owned by the engine and valid only for the duration of that callback.
typedef struct SturdyFrameInput {
    /// Set by the engine to `sizeof(SturdyFrameInput)` as this engine build sees it. Compare
    /// against your own `sizeof` before reading fields your binding added later.
    uint32_t struct_size;
    uint32_t reserved;
    /// Wall-clock seconds since the previous frame on this surface.
    double delta_seconds;
    /// Monotonically increasing per-surface frame counter.
    uint64_t frame_index;
    uint32_t framebuffer_width;
    uint32_t framebuffer_height;
    /// Nonzero while the user is actively dragging the window edge. Frames produced during a live
    /// resize are on a latency-sensitive path; keep work in the callback minimal.
    SturdyBool live_resize;
    uint8_t reserved_tail[7];
} SturdyFrameInput;

// ---------------------------------------------------------------------------------------------
// Game logic
// ---------------------------------------------------------------------------------------------

/// Callbacks implementing your application, mirroring the C++ `Engine::GameLogic` interface.
///
/// Every callback may be null; a null callback behaves as a no-op that neither fails nor renders.
/// `user_data` is passed back to each callback untouched and is never interpreted by the engine.
///
/// @note Callbacks must not unwind. See the boundary rules at the top of this header.
/// @note `request_render_frame` may be invoked from a dedicated per-window render thread, not the
///       thread that called `sturdy_runtime_run`. `on_engine_initialized` and `on_shutdown` are
///       always called on the runtime thread.
typedef struct SturdyGameLogic {
    /// Set to `sizeof(SturdyGameLogic)`.
    uint32_t struct_size;
    uint32_t reserved;

    /// Opaque pointer handed back to every callback below.
    void *user_data;

    /// Called once after the engine and its first window are live, before any frame.
    ///
    /// @return `STURDY_TRUE` to continue startup; `STURDY_FALSE` to abort it, which surfaces as
    ///         `STURDY_ERROR_CALLBACK_FAILED` from `sturdy_runtime_run`.
    SturdyBool(STURDY_ABI_CALL *on_engine_initialized)(SturdyEngine engine, void *user_data);

    /// Called once per frame per surface to describe what should be drawn.
    ///
    /// Configure `frame` with the `sturdy_frame_*` setters, then return `STURDY_TRUE` to render
    /// it. Return `STURDY_FALSE` to skip this frame entirely — the correct answer when there is
    /// nothing new to show, since it presents no frame rather than presenting a blank one.
    ///
    /// `frame` arrives pre-populated with the engine's standard render pipeline and a camera whose
    /// aspect ratio already matches this surface, so a caller that configures nothing still
    /// produces a complete frame. Every setter overrides part of that starting point.
    SturdyBool(STURDY_ABI_CALL *request_render_frame)(SturdyEngine engine,
                                                      SturdySurface surface,
                                                      const SturdyFrameInput *input,
                                                      SturdyFrame frame,
                                                      void *user_data);

    /// Called once during teardown, before the engine is destroyed. Failures cannot be reported
    /// from here; shutdown proceeds regardless.
    void(STURDY_ABI_CALL *on_shutdown)(SturdyEngine engine, void *user_data);

    /// Called exactly once after `on_shutdown`, to release whatever `user_data` owns. This is the
    /// hook a binding uses to drop its language-side object (a boxed Rust struct, a pinned GC
    /// handle) at a well-defined point rather than leaking it.
    void(STURDY_ABI_CALL *destroy)(void *user_data);
} SturdyGameLogic;

// ---------------------------------------------------------------------------------------------
// Runtime configuration
// ---------------------------------------------------------------------------------------------

/// Application and window configuration for `sturdy_runtime_run`.
///
/// Populate with `sturdy_runtime_config_init` first — that sets `struct_size` and every default —
/// then override only the fields you care about. String fields are borrowed UTF-8 and must stay
/// alive for the duration of the `sturdy_runtime_run` call; the engine copies what it needs.
typedef struct SturdyRuntimeConfig {
    /// Set to `sizeof(SturdyRuntimeConfig)`. `sturdy_runtime_config_init` does this for you.
    uint32_t struct_size;
    uint32_t reserved;

    /// Application name reported to the graphics driver. Null selects the engine default.
    const char *app_name;
    /// Initial title of the primary window. Null selects the engine default.
    const char *window_title;
    /// Directory the engine loads shaders from, relative to the working directory unless
    /// absolute. Null selects `"Shaders"`.
    const char *shaders_directory;

    /// Primary window client-area size in physical pixels.
    uint32_t window_width;
    uint32_t window_height;
    SturdyBool window_resizable;
    uint8_t reserved_window[3];

    SturdyBackend graphics_backend;
    SturdyVSync vsync;

    /// Request ray-tracing support at device creation. Initialization fails if the selected
    /// adapter cannot provide it, rather than silently continuing without — features that depend
    /// on it (ReSTIR GI) would otherwise fail confusingly at first use.
    SturdyBool enable_raytracing;
    /// Cache compiled shaders on disk between runs.
    SturdyBool enable_shader_disk_cache;
    /// Publish the backend's raw Vulkan or D3D12 objects, making the `sturdy_native_*` family
    /// usable. Off by default and opt-in on purpose: it is the one part of this ABI that hands out
    /// pointers the engine's own invariants do not cover, so a build that never asks for it cannot
    /// accidentally come to depend on native access.
    SturdyBool enable_native_access;
    uint8_t reserved_features[5];

    /// Selects a specific GPU by the stable identifier reported through
    /// `STURDY_ADAPTER_STRING_PHYSICAL_DEVICE_ID`. Null or empty lets the engine pick.
    ///
    /// This is the other half of persisting a user's GPU choice: read the id from a previous run's
    /// adapter, store it, and pass it back here. Identifiers agree across Vulkan and D3D12 for the
    /// same physical device, so a choice made under one backend still resolves under the other.
    ///
    /// An id that matches no device on this machine **fails startup** with
    /// `STURDY_ERROR_INITIALIZATION_FAILED` rather than quietly selecting a different GPU — the
    /// engine treats an explicit device request as a requirement, not a hint. Hardware does change
    /// between runs, so an application persisting this value should be prepared to clear it and
    /// retry with null once, instead of treating the failure as fatal.
    const char *physical_device_id;
} SturdyRuntimeConfig;

/// Fills `config` with engine defaults and the correct `struct_size`.
///
/// Always call this before setting fields. It is what makes a binding compiled against an older
/// header keep working against a newer engine: fields you have never heard of still get sane
/// values instead of whatever was on your stack.
///
/// @param config Destination. Must not be null.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_runtime_config_init(SturdyRuntimeConfig *config);

/// Broad class of a physical device — the engine's active one (`SturdyAdapterInfo::device_type`)
/// or one reported by `sturdy_gpu_enumerate` before any engine exists.
typedef enum SturdyDeviceType {
    STURDY_DEVICE_TYPE_OTHER = 0,
    STURDY_DEVICE_TYPE_INTEGRATED_GPU = 1,
    STURDY_DEVICE_TYPE_DISCRETE_GPU = 2,
    STURDY_DEVICE_TYPE_VIRTUAL_GPU = 3,
    /// A software rasteriser on the CPU (WARP, llvmpipe, SwiftShader).
    STURDY_DEVICE_TYPE_SOFTWARE = 4,
    /// Old name for `STURDY_DEVICE_TYPE_SOFTWARE`, kept so existing bindings keep compiling.
    STURDY_DEVICE_TYPE_CPU = 4,
    /// A translation layer over another API (MoltenVK, Mesa Dozen, Vulkan Portability).
    STURDY_DEVICE_TYPE_EMULATED = 5,
    STURDY_DEVICE_TYPE_FORCE_U32 = 0x7fffffff
} SturdyDeviceType;

/// Bitmask of graphics backends (see `SturdyBackend`) a physical GPU can be used with, as reported
/// by `sturdy_gpu_enumerate`.
typedef enum SturdyBackendMask {
    STURDY_BACKEND_MASK_NONE = 0,
    STURDY_BACKEND_MASK_VULKAN = 1u << 0,
    STURDY_BACKEND_MASK_D3D12 = 1u << 1,
    STURDY_BACKEND_MASK_METAL = 1u << 2,
    STURDY_BACKEND_MASK_WEBGPU = 1u << 3,
    STURDY_BACKEND_MASK_FORCE_U32 = 0x7fffffff
} SturdyBackendMask;

/// One physical GPU this machine can create an engine on, as reported by `sturdy_gpu_enumerate`.
///
/// Unlike other queries in this header, `name`/`vendor`/`physical_device_id` are fixed-size
/// buffers embedded directly in this struct rather than following the general string-output
/// convention above (buffer + capacity + `*out_length`, queried by calling twice): enumeration
/// itself creates and tears down a temporary graphics instance per backend, so asking a second time
/// to learn a string's length would pay that cost again and risks a different snapshot (a GPU
/// unplugged between calls) coming back. Values are always null-terminated, truncated rather than
/// overflowed if a driver-reported string is unusually long.
typedef struct SturdyGpuInfo {
    /// Set to `sizeof(SturdyGpuInfo)` by the engine.
    uint32_t struct_size;
    char name[128];
    char vendor[64];
    /// Pass as `SturdyRuntimeConfig::physical_device_id` to request this GPU.
    char physical_device_id[64];
    SturdyDeviceType device_type;
    uint32_t vendor_id;
    uint32_t device_id;
    /// Bitmask of `SturdyBackendMask` values.
    uint32_t supported_backends;
} SturdyGpuInfo;

/// Enumerates every physical GPU this machine can create an engine on, across every graphics
/// backend this build supports. Safe to call before `sturdy_runtime_run`, with no window or device
/// yet — this is how an application builds its own GPU picker rather than guessing at
/// `physical_device_id` values. Not free: it creates and immediately destroys a temporary graphics
/// instance per backend, so call it once and cache the result rather than every frame.
///
/// @param out_gpus Copies up to `capacity` entries here.
/// @param capacity Size of `out_gpus`, in entries. May be 0 to just read `*out_count`.
/// @param out_count Receives the true number of GPUs found, which may exceed `capacity` —
///        realistically never more than a handful, so a generously sized buffer (8) avoids this.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_gpu_enumerate(SturdyGpuInfo *out_gpus,
                                                             uint32_t capacity,
                                                             uint32_t *out_count);

/// Runs the application to completion: creates the window and graphics device, drives the frame
/// loop, and returns once the last window closes.
///
/// Blocks the calling thread for the entire lifetime of the application. Only one runtime may be
/// active per process; a concurrent or nested call fails with `STURDY_ERROR_ALREADY_RUNNING`
/// rather than corrupting the first one's state.
///
/// @param config Configuration, previously initialized by `sturdy_runtime_config_init`.
/// @param game_logic Your callbacks. Must not be null, though its individual callbacks may be.
///        `destroy` is invoked before this function returns, on every path including failure.
/// @param argc Number of command-line arguments in `argv`. Pass 0 with a null `argv` if you have
///        none; the engine parses its own recognized flags from these.
/// @param argv Command-line arguments as null-terminated UTF-8. May be null only when `argc` is 0.
/// @param out_exit_code Receives the application's own exit code. Written whenever the runtime
///        actually ran, including when this function goes on to return
///        `STURDY_ERROR_CALLBACK_FAILED`. May be null.
///
/// @return `STURDY_OK` when the runtime ran to completion — check `out_exit_code` for the
///         application's own status, which is nonzero if it terminated unhappily.
///         `STURDY_ERROR_CALLBACK_FAILED` when one of your callbacks reported failure, and
///         `STURDY_ERROR_INITIALIZATION_FAILED` when the engine never came up at all (no window,
///         no graphics device, or a `physical_device_id` this machine does not have). Those three
///         are kept distinct so a binding can tell its own rejection apart from an engine failure
///         apart from an ordinary nonzero exit. Argument and configuration problems are reported
///         before anything starts.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_runtime_run(const SturdyRuntimeConfig *config,
                                                           const SturdyGameLogic *game_logic,
                                                           int32_t argc,
                                                           const char *const *argv,
                                                           int32_t *out_exit_code);

/// One game-logic module of a game written in several languages (since 0.35): your callbacks plus where it sits in the
/// start order. A Rust module, a C# module and a C++ module can each pass their own `SturdyGameLogic` here.
typedef struct SturdyGameModule {
    /// Set to `sizeof(SturdyGameModule)`.
    uint32_t struct_size;
    /// Number of entries in `after`.
    uint32_t after_count;
    /// Unique, non-empty, null-terminated UTF-8 name that other modules' `after` lists refer to. Copied.
    const char *name;
    /// Names of modules that must start before this one and shut down after it. May be null when `after_count` is 0.
    /// Unknown names and cycles are reported when the modules start (see `sturdy_runtime_run_modules`).
    const char *const *after;
    /// Nonzero: this module may supply the scene (camera, lighting, render graph) for a frame. Zero: overlay-only, so its
    /// overlay passes are drawn but it never replaces the scene.
    SturdyBool contributes_scene;
    uint8_t reserved[7];
    /// The module's callbacks, with `struct_size` set as for `sturdy_runtime_run`.
    SturdyGameLogic logic;
} SturdyGameModule;

/// Like `sturdy_runtime_run`, for a game made of several modules (since 0.35).
///
/// Modules start in the order you list them, adjusted so each comes after the modules in its `after` list; they shut down in
/// the reverse order. If a module's `on_engine_initialized` returns false (or a dependency is unknown or cyclic), every module
/// that had started is shut down and the call returns `STURDY_ERROR_CALLBACK_FAILED` (or
/// `STURDY_ERROR_INITIALIZATION_FAILED` for a bad dependency, with the cause in the engine log).
///
/// For each frame every module's `request_render_frame` runs in start order. Among modules with `contributes_scene`, the
/// last one that returns true supplies the camera, lighting and render graph; every module's overlay passes are kept, in
/// start order. If no scene module returns true the frame is skipped.
///
/// Threading is as for `sturdy_runtime_run`: `request_render_frame` may run on per-window render threads, so a module's
/// own state must be safe for that. The module list never changes after startup.
///
/// @param modules `module_count` modules. Checked before anything starts: a bad struct size, an empty or duplicate name, a
///        module that lists itself in `after`, or no modules at all returns `STURDY_ERROR_INVALID_ARGUMENT` (or
///        `STURDY_ERROR_UNSUPPORTED_STRUCT_SIZE`) and no `destroy` hook is run, so you still own every `user_data`. Once the
///        runtime starts, each module's `destroy` is invoked exactly once on every path.
/// @param config, argc, argv, out_exit_code As for `sturdy_runtime_run`.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_runtime_run_modules(const SturdyRuntimeConfig *config,
                                                                   const SturdyGameModule *modules,
                                                                   uint32_t module_count,
                                                                   int32_t argc,
                                                                   const char *const *argv,
                                                                   int32_t *out_exit_code);

// ---------------------------------------------------------------------------------------------
// Live module changes (since 0.35)
// ---------------------------------------------------------------------------------------------
//
// While a game started with `sturdy_runtime_run_modules` runs, its modules can be unloaded, replaced (hot reload) or added. Every
// request returns immediately and is carried out at the start of the next engine update, the one moment nothing is running, so no
// system or frame callback is still inside the module being removed; frames wait for a change in progress. They may be called from
// any thread, including from inside the module being replaced.
//
// What a module registered while it started (systems, resources and event channels created through this ABI) goes away with it.
// Components cannot be unregistered and stay. A request that fails when it is carried out (a dependent module blocks the unload, a
// dependency is missing, the new module's `on_engine_initialized` returns false) is reported through
// `sturdy_module_take_failure`; the module's `destroy` hook runs for every module that is destroyed, as always.
//
// Ownership: a request that returns anything but `STURDY_OK` took nothing, so you still own the `user_data`. After `STURDY_OK` the
// engine owns it and calls `destroy` exactly once, whether or not the change later fails.

/// Unloads a module: its `on_shutdown` runs, what it registered is removed, and it is destroyed. Refused when another module names
/// it in `after`. Returns `STURDY_ERROR_NOT_AVAILABLE` when the game was not started with `sturdy_runtime_run_modules`.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_module_request_unload(SturdyEngine engine, const char *name);

/// Replaces the module called `name` with `logic`, in the same place in the start order and with the same options. The old module
/// is shut down and its registrations removed first. If `logic`'s `on_engine_initialized` returns false the module stays unloaded
/// and the failure is reported.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_module_request_reload(SturdyEngine engine,
                                                                     const char *name,
                                                                     const SturdyGameLogic *logic);

/// Adds and starts a module in the running game, after the modules in `module->after` (which must already be loaded).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_module_request_load(SturdyEngine engine, const SturdyGameModule *module);

/// How many modules are loaded.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_module_count(SturdyEngine engine, uint32_t *out_count);

/// The name of the module at `index` in start order. See the string-output convention above.
/// @return `STURDY_ERROR_OUT_OF_RANGE` when `index` is not below `sturdy_module_count`.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_module_name(SturdyEngine engine,
                                                           uint32_t index,
                                                           char *buffer,
                                                           size_t capacity,
                                                           size_t *out_length);

/// Takes the oldest message of a live change that failed, copying it out (see the string-output convention above); it is removed
/// only when the copy succeeded, so a too-small buffer can be retried.
/// @return `STURDY_ERROR_NOT_AVAILABLE` when no change has failed since the last call drained them.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_module_take_failure(SturdyEngine engine,
                                                                   char *buffer,
                                                                   size_t capacity,
                                                                   size_t *out_length);

// ---------------------------------------------------------------------------------------------
// Native plugins (since 0.36)
// ---------------------------------------------------------------------------------------------
//
// A plugin is a shared library built by its own language's toolchain (a Rust `cdylib`, C++, Zig, Go `c-shared`, .NET NativeAOT, ...)
// that holds one or more game modules. The engine loads it; the plugin does not own `main`, so any number of plugins written in any
// number of languages share one game, one frame and one ECS. Nothing is interpreted or sandboxed: a module is native code, so its
// systems read and write component columns directly and run in the engine's parallel schedule like any other system.
//
// A plugin exports one function, `sturdy_plugin_entry` (typedef `SturdyPluginEntryFn`), and links the engine's shared library the
// way every other binding does (so there is one copy of the engine's state in the process). The engine calls it twice in a plugin's
// life: with `STURDY_PLUGIN_LOAD`, during which the plugin describes itself and adds its modules through the host table, and with
// `STURDY_PLUGIN_UNLOAD`, once, after every module has been destroyed and just before the library is closed.
//
// Loading and starting are separate. `sturdy_plugin_load` runs `LOAD` and only collects the modules. Start them with the game
// (`sturdy_plugin_take_modules`, then `sturdy_runtime_run_modules`) or into a running one (`sturdy_plugin_request_load`).
//
// Reloading: build the new library, `sturdy_plugin_load` it with the old plugin as `previous`, then `sturdy_plugin_request_reload`.
// Modules with the same name are replaced in place, new names are added, names the new plugin lacks are unloaded. With
// `STURDY_PLUGIN_SHADOW_COPY` the file is copied before it is opened, so the build can overwrite the original while it runs (the
// loader would otherwise hand back the already-open image for the same path).
//
// Lifetime: the library stays open until the plugin handle has been released *and* every module it handed out has been destroyed,
// so a module's code is never unmapped while the engine may still call it. Threads the plugin started itself must be stopped by
// the plugin before its last module's `destroy` returns (or in `UNLOAD`); the engine cannot know about them.

/// A loaded plugin. Owned, not borrowed: valid until `sturdy_plugin_release`.
typedef struct SturdyPlugin {
    uint64_t token;
} SturdyPlugin;

/// Why the engine is calling a plugin's entry point.
typedef enum SturdyPluginReason {
    /// The library was just opened. Describe the plugin and add its modules through the host table.
    STURDY_PLUGIN_LOAD = 1,
    /// Every module has been destroyed and the library is about to be closed. Release whatever `set_state` stored.
    STURDY_PLUGIN_UNLOAD = 2,
    STURDY_PLUGIN_REASON_FORCE_32 = 0x7fffffff
} SturdyPluginReason;

/// What the engine offers a plugin from inside its entry point. Valid only for the duration of that call. Grows by appending; a
/// plugin checks `struct_size` covers the members it uses.
typedef struct SturdyPluginHost {
    /// `sizeof(SturdyPluginHost)` as the engine built it.
    uint32_t struct_size;
    /// `STURDY_ABI_VERSION_MAJOR` / `MINOR` the engine was built with. A plugin built for a different major refuses to load.
    uint32_t abi_major;
    uint32_t abi_minor;
    uint32_t reserved;
    /// Pass back as the first argument of the functions below.
    void *context;
    /// Path of the library being loaded (the shadow copy when one was made). Null-terminated UTF-8.
    const char *path;
    /// The state the previous generation of this plugin stored with `set_state`, or null. Ownership moves to this generation: the
    /// previous generation's `UNLOAD` sees null. It must be plain data, with no pointers into the previous library's code or
    /// statics (that library is closed once the reload finishes).
    void *prior_state;
    /// Adds a module: `module` and everything it points to is copied, except `logic.user_data`, which the engine owns from here on
    /// (it calls `logic.destroy` exactly once, even if the plugin is never started). Names must be unique within the plugin.
    /// Returns `STURDY_ERROR_INVALID_ARGUMENT` or `STURDY_ERROR_UNSUPPORTED_STRUCT_SIZE` for a bad module, and then took nothing.
    SturdyResult(STURDY_ABI_CALL *add_module)(void *context, const SturdyGameModule *module);
    /// Names the plugin and the language it is written in (for logs and `sturdy_plugin_language`), and a free-form version string.
    /// Any argument may be null. Copied.
    SturdyResult(STURDY_ABI_CALL *set_info)(void *context, const char *language, const char *plugin_name, const char *version);
    /// Stores a pointer that survives a reload (see `prior_state`) and is handed back through `state` at `UNLOAD`.
    void(STURDY_ABI_CALL *set_state)(void *context, void *state);
} SturdyPluginHost;

/// The one function a plugin exports, under the name `sturdy_plugin_entry`. Return `STURDY_OK` to accept the load; anything else
/// aborts it, destroys any modules already added, and `UNLOAD` is *not* called. For `UNLOAD`, `host->context` is valid but
/// `add_module` is refused, and `state` carries what the plugin stored.
typedef SturdyResult(STURDY_ABI_CALL *SturdyPluginEntryFn)(const SturdyPluginHost *host, SturdyPluginReason reason, void *state);

/// Flags for `SturdyPluginLoadDesc::flags`.
typedef enum SturdyPluginLoadFlags {
    /// Copy the library to a unique temporary file and open the copy, so the original can be rebuilt while the plugin runs.
    STURDY_PLUGIN_SHADOW_COPY = 1,
    STURDY_PLUGIN_LOAD_FLAGS_FORCE_32 = 0x7fffffff
} SturdyPluginLoadFlags;

/// How to load a plugin.
typedef struct SturdyPluginLoadDesc {
    /// Set to `sizeof(SturdyPluginLoadDesc)`.
    uint32_t struct_size;
    /// `SturdyPluginLoadFlags` bits.
    uint32_t flags;
    /// Path of the shared library, null-terminated UTF-8.
    const char *path;
    /// The plugin this one replaces, or a zero token. Its stored state is handed to this one as `prior_state`.
    SturdyPlugin previous;
} SturdyPluginLoadDesc;

/// Opens a plugin library and runs its entry point with `STURDY_PLUGIN_LOAD`, collecting its modules (nothing is started).
/// @return `STURDY_ERROR_NOT_AVAILABLE` when the library cannot be opened or exports no `sturdy_plugin_entry` (the cause is in the
///         error message); `STURDY_ERROR_INITIALIZATION_FAILED` when the entry point refuses; the entry point's own error otherwise.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_plugin_load(const SturdyPluginLoadDesc *desc, SturdyPlugin *out_plugin);

/// Loads a plugin described by a manifest file (a small JSON file: name, language, the library to open per platform, the C ABI it was built
/// against, whether to shadow-copy it). The library is chosen for this platform (`<os>-<arch>`, then `<os>`, then `default`; paths are relative to
/// the manifest's folder), the ABI requirement is checked before the library is opened, and the load then proceeds exactly as `sturdy_plugin_load`
/// (the manifest's `shadow_copy` becomes `STURDY_PLUGIN_SHADOW_COPY`). The format is documented in `Engine/src/Engine/PluginManifest.hpp`.
/// @param manifest_path Path of the manifest, null-terminated UTF-8.
/// @param previous The plugin this one replaces (see `SturdyPluginLoadDesc::previous`), or a zero token.
/// @return `STURDY_ERROR_INVALID_ARGUMENT` for a manifest that is unreadable, not valid, or has no library for this platform (the reason is in the
///         error message); otherwise as `sturdy_plugin_load`, including the ABI mismatch
///         reported as `STURDY_ERROR_NOT_AVAILABLE`.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_plugin_load_manifest(const char *manifest_path, SturdyPlugin previous, SturdyPlugin *out_plugin);

/// Which fact `sturdy_plugin_manifest_field` reads.
typedef enum SturdyPluginManifestField {
    STURDY_PLUGIN_MANIFEST_NAME = 0,
    STURDY_PLUGIN_MANIFEST_LANGUAGE = 1,
    STURDY_PLUGIN_MANIFEST_VERSION = 2,
    STURDY_PLUGIN_MANIFEST_DESCRIPTION = 3,
    /// The library this platform would open, as an absolute path.
    STURDY_PLUGIN_MANIFEST_LIBRARY = 4,
    /// The modules the plugin says must start before it, one per line (empty when none), so a game can order its `after` lists before loading.
    STURDY_PLUGIN_MANIFEST_REQUIRES = 5,
    STURDY_PLUGIN_MANIFEST_FIELD_FORCE_32 = 0x7fffffff
} SturdyPluginManifestField;

/// Reads one fact from a manifest without loading anything. See the string-output convention above.
/// @return `STURDY_ERROR_INVALID_ARGUMENT` for a bad manifest or an unknown `field`; `STURDY_ERROR_INVALID_ARGUMENT` for `STURDY_PLUGIN_MANIFEST_LIBRARY`
///         when there is no library for this platform.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_plugin_manifest_field(const char *manifest_path, SturdyPluginManifestField field, char *buffer, size_t capacity,
                                                                     size_t *out_length);

/// Releases the caller's handle. The library closes once every module that was handed out has been destroyed (immediately when
/// none was). Modules that were never handed out are destroyed now.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_plugin_release(SturdyPlugin plugin);

/// The language the plugin reported through `set_info`, empty when it did not. See the string-output convention above.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_plugin_language(SturdyPlugin plugin, char *buffer, size_t capacity, size_t *out_length);
/// The plugin's reported name (falls back to the file name).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_plugin_name(SturdyPlugin plugin, char *buffer, size_t capacity, size_t *out_length);

/// How many modules the plugin added.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_plugin_module_count(SturdyPlugin plugin, uint32_t *out_count);

/// The name of module `index`, in the order the plugin added them.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_plugin_module_name(SturdyPlugin plugin, uint32_t index, char *buffer, size_t capacity,
                                                                  size_t *out_length);

/// Hands the plugin's modules to the caller, to pass to `sturdy_runtime_run_modules` (the returned strings and arrays stay valid
/// until `sturdy_plugin_release`). Each module's ownership moves to whatever consumes it, so this works once per plugin: a second
/// call returns `STURDY_ERROR_BUSY`. If `capacity` is smaller than the module count, `STURDY_ERROR_BUFFER_TOO_SMALL` is returned and
/// nothing is handed out; `out_count` always receives the count.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_plugin_take_modules(SturdyPlugin plugin, SturdyGameModule *out_modules, uint32_t capacity,
                                                                   uint32_t *out_count);

/// Adds every module of the plugin to the running game (as `sturdy_module_request_load` for each, in the order added). Consumes
/// the plugin's modules like `sturdy_plugin_take_modules`.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_plugin_request_load(SturdyEngine engine, SturdyPlugin plugin);

/// Replaces `previous`'s modules with `next`'s in the running game: same-named modules are reloaded in place, new ones are loaded,
/// and names `previous` had that `next` lacks are unloaded. Consumes `next`'s modules. Release `previous` afterwards; its library
/// closes when its modules are gone.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_plugin_request_reload(SturdyEngine engine, SturdyPlugin previous, SturdyPlugin next);

/// Unloads every module of `plugin` from the running game. Release the handle afterwards.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_plugin_request_unload(SturdyEngine engine, SturdyPlugin plugin);

// ---------------------------------------------------------------------------------------------
// Frame parameters
// ---------------------------------------------------------------------------------------------

/// Places the camera at a world-space position.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_frame_set_camera_position(SturdyFrame frame,
                                                                         float x,
                                                                         float y,
                                                                         float z);

/// Points the camera at a world-space target, keeping `+Y` as up.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_frame_camera_look_at(SturdyFrame frame,
                                                                    float x,
                                                                    float y,
                                                                    float z);

/// Sets a perspective projection.
///
/// @param vertical_fov_degrees Vertical field of view. Must be in (0, 180).
/// @param near_clip Near plane distance. Must be greater than 0 and less than `far_clip`.
/// @param far_clip Far plane distance.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_frame_set_camera_perspective(
    SturdyFrame frame, float vertical_fov_degrees, float near_clip, float far_clip);

/// Sets the camera's aspect ratio from a viewport size in pixels.
///
/// Pass the `framebuffer_width`/`framebuffer_height` from this frame's `SturdyFrameInput` unless
/// you are deliberately rendering at a different aspect. Both must be nonzero.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_frame_set_camera_viewport(SturdyFrame frame,
                                                                         uint32_t width,
                                                                         uint32_t height);

/// Sets uniform ambient radiance and the scene exposure multiplier.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_frame_set_ambient_light(
    SturdyFrame frame, float red, float green, float blue, float exposure);

/// Sets the color the scene is cleared to, as linear RGBA.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_frame_set_background_color(
    SturdyFrame frame, float red, float green, float blue, float alpha);

/// Enables or disables one render-graph stage for this frame.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_frame_set_feature_enabled(SturdyFrame frame,
                                                                         SturdyRenderFeature feature,
                                                                         SturdyBool enabled);

/// Selects the tone-mapping operator and its exposure/white-point/saturation controls.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_frame_set_tone_mapping(SturdyFrame frame,
                                                                      SturdyToneMapping operation,
                                                                      float exposure,
                                                                      float white_point,
                                                                      float saturation);

/// Scales the internal render resolution relative to the surface. Must be in (0, 2].
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_frame_set_resolution_scale(SturdyFrame frame,
                                                                          float scale);

/// Attaches a debug label to this frame, surfaced in graphics debuggers and engine logs.
///
/// @param label Null-terminated UTF-8, or null to clear. Copied; need not outlive the call.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_frame_set_debug_label(SturdyFrame frame,
                                                                     const char *label);

// ---------------------------------------------------------------------------------------------
// Render graph settings
// ---------------------------------------------------------------------------------------------
//
// Fine-grained tuning for each render-graph stage, beyond the coarse on/off toggle
// `sturdy_frame_set_feature_enabled` gives. Each `sturdy_frame_set_*_settings` call replaces the
// whole settings group for the frame being built; there is no getter, matching
// `sturdy_frame_set_tone_mapping`'s existing write-only shape. Call the matching
// `sturdy_*_settings_init` first to get engine defaults and the correct `struct_size`, then
// change only the fields intended to differ from default.

/// Rendering path the scene stage evaluates.
typedef enum SturdySceneIntegrator {
    STURDY_SCENE_INTEGRATOR_RASTER_DEFERRED = 0,
    STURDY_SCENE_INTEGRATOR_SHADOW_ONLY = 1,
    STURDY_SCENE_INTEGRATOR_REFLECTION_ONLY = 2,
    STURDY_SCENE_INTEGRATOR_AMBIENT_OCCLUSION_ONLY = 3,
    STURDY_SCENE_INTEGRATOR_SHADOW_AND_TRANSMISSION = 4,
    STURDY_SCENE_INTEGRATOR_FULL_PATH_TRACING = 5,
    STURDY_SCENE_INTEGRATOR_FORCE_U32 = 0x7fffffff
} SturdySceneIntegrator;

typedef struct SturdySceneSettings {
    /// Set to `sizeof(SturdySceneSettings)` by `sturdy_scene_settings_init`.
    uint32_t struct_size;
    SturdyBool enabled;
    uint8_t reserved[3];
    SturdySceneIntegrator integrator;
    uint32_t path_samples_per_pixel;
    uint32_t path_max_bounces;
    uint32_t path_russian_roulette_start_bounce;
    uint32_t caustic_photon_count;
    float caustic_gather_radius;
    float wavelength_min_nm;
    float wavelength_max_nm;
    /// Multiplier applied to the background color/environment when nothing else occludes a ray.
    float background_intensity;
} SturdySceneSettings;

/// Fills `settings` with `struct_size` and engine defaults (raster deferred, path tracing
/// parameters set but unused until `integrator` selects a path-traced mode).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_scene_settings_init(SturdySceneSettings *settings);

/// Replaces the scene stage's settings for the frame being built.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_frame_set_scene_settings(SturdyFrame frame,
                                                                        const SturdySceneSettings *settings);

/// Single-frame shadow debug visualization. See `SturdyShadowSettings::debug_view`.
typedef enum SturdyShadowDebugView {
    STURDY_SHADOW_DEBUG_VIEW_NONE = 0,
    STURDY_SHADOW_DEBUG_VIEW_CASCADE_INDEX = 1,
    STURDY_SHADOW_DEBUG_VIEW_CASCADE_FADE = 2,
    STURDY_SHADOW_DEBUG_VIEW_SHADOW_TEXEL_GRID = 3,
    STURDY_SHADOW_DEBUG_VIEW_SHADOW_UV = 4,
    STURDY_SHADOW_DEBUG_VIEW_RECEIVER_DEPTH = 5,
    STURDY_SHADOW_DEBUG_VIEW_ATLAS_DEPTH = 6,
    STURDY_SHADOW_DEBUG_VIEW_DEPTH_DELTA = 7,
    STURDY_SHADOW_DEBUG_VIEW_NORMAL_BIAS = 8,
    STURDY_SHADOW_DEBUG_VIEW_RECEIVER_PLANE_GRADIENT = 9,
    STURDY_SHADOW_DEBUG_VIEW_HARD_COMPARISON = 10,
    STURDY_SHADOW_DEBUG_VIEW_PCF = 11,
    STURDY_SHADOW_DEBUG_VIEW_DIRECTIONAL_CSM = 12,
    STURDY_SHADOW_DEBUG_VIEW_CONTACT_SHADOW = 13,
    STURDY_SHADOW_DEBUG_VIEW_COMBINED_SUN_VISIBILITY = 14,
    STURDY_SHADOW_DEBUG_VIEW_GBUFFER_DEPTH = 15,
    STURDY_SHADOW_DEBUG_VIEW_WORLD_POSITION = 16,
    STURDY_SHADOW_DEBUG_VIEW_GBUFFER_NORMAL = 17,
    STURDY_SHADOW_DEBUG_VIEW_GBUFFER_ALBEDO = 18,
    STURDY_SHADOW_DEBUG_VIEW_GBUFFER_ROUGHNESS = 19,
    STURDY_SHADOW_DEBUG_VIEW_GBUFFER_METALLIC = 20,
    STURDY_SHADOW_DEBUG_VIEW_MATERIAL_AMBIENT_OCCLUSION = 21,
    STURDY_SHADOW_DEBUG_VIEW_AMBIENT_LIGHTING = 22,
    STURDY_SHADOW_DEBUG_VIEW_SUN_N_DOT_L = 23,
    STURDY_SHADOW_DEBUG_VIEW_UNSHADOWED_SUN_LIGHTING = 24,
    STURDY_SHADOW_DEBUG_VIEW_SCREEN_SPACE_AMBIENT_OCCLUSION = 25,
    STURDY_SHADOW_DEBUG_VIEW_FORCE_U32 = 0x7fffffff
} SturdyShadowDebugView;

typedef struct SturdyShadowSettings {
    /// Set to `sizeof(SturdyShadowSettings)` by `sturdy_shadow_settings_init`.
    uint32_t struct_size;
    SturdyBool enabled;
    uint8_t reserved[3];
    /// Edge size of the shared spot/point shadow atlas.
    uint32_t atlas_size;
    uint32_t cascade_count;
    float max_distance;
    float cascade_split_lambda;
    /// Fraction of a cascade's view-space depth range spent cross-fading into the next cascade.
    float cascade_blend;
    float depth_bias;
    float slope_bias;
    /// Per-cascade shadow-map edge resolution, near cascade first.
    uint32_t cascade_resolutions[4];
    /// PCF filter radius in shadow texels of the sampled cascade.
    float filter_radius_texels;
    /// Receiver normal-offset magnitude in shadow texels at normal incidence.
    float normal_bias;
    SturdyShadowDebugView debug_view;
    uint32_t max_shadowed_spot_lights;
    uint32_t max_shadowed_point_lights;
    SturdyBool contact_hardening;
    SturdyBool contact_shadows;
    uint8_t reserved2[2];
    float contact_shadow_distance;
    float contact_shadow_thickness;
    uint32_t contact_shadow_steps;
    /// Maximum darkening the contact term may apply, in [0, 1].
    float contact_shadow_intensity;
    float contact_shadow_fade_distance;
} SturdyShadowSettings;

/// Fills `settings` with `struct_size` and engine defaults (4 cascades, 4096 atlas, contact
/// shadows on, contact hardening off).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_shadow_settings_init(SturdyShadowSettings *settings);

/// Replaces the shadow stage's settings for the frame being built.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_frame_set_shadow_settings(SturdyFrame frame,
                                                                         const SturdyShadowSettings *settings);

typedef enum SturdyAmbientOcclusionQuality {
    STURDY_AMBIENT_OCCLUSION_QUALITY_LOW = 0,
    STURDY_AMBIENT_OCCLUSION_QUALITY_MEDIUM = 1,
    STURDY_AMBIENT_OCCLUSION_QUALITY_HIGH = 2,
    STURDY_AMBIENT_OCCLUSION_QUALITY_ULTRA = 3,
    STURDY_AMBIENT_OCCLUSION_QUALITY_FORCE_U32 = 0x7fffffff
} SturdyAmbientOcclusionQuality;

typedef struct SturdyAmbientOcclusionSettings {
    /// Set to `sizeof(SturdyAmbientOcclusionSettings)` by `sturdy_ambient_occlusion_settings_init`.
    uint32_t struct_size;
    SturdyBool enabled;
    uint8_t reserved[3];
    /// World-space radius the occlusion search covers around a shaded point.
    float radius;
    SturdyAmbientOcclusionQuality quality;
    /// Blend toward fully unoccluded. 1 = full strength, 0 = no occlusion.
    float intensity;
    /// Fraction of `radius` over which an occluder fades out.
    float falloff_range;
    /// Thin-occluder compensation, in [0, 0.7].
    float thin_occluder_compensation;
    /// Contrast curve applied to the visibility term.
    float final_value_power;
    /// Exponent of the normalized sample-distance distribution.
    float sample_distribution_power;
    /// Runs the 5x5 edge-aware spatial denoiser.
    SturdyBool denoise;
    uint8_t reserved2[3];
} SturdyAmbientOcclusionSettings;

/// Fills `settings` with `struct_size` and engine defaults (High quality, denoiser on).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_ambient_occlusion_settings_init(
    SturdyAmbientOcclusionSettings *settings);

/// Replaces the ambient-occlusion stage's settings for the frame being built.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_frame_set_ambient_occlusion_settings(
    SturdyFrame frame, const SturdyAmbientOcclusionSettings *settings);

typedef enum SturdyPostProcessAntiAliasing {
    STURDY_POST_PROCESS_ANTI_ALIASING_NONE = 0,
    STURDY_POST_PROCESS_ANTI_ALIASING_FXAA = 1,
    STURDY_POST_PROCESS_ANTI_ALIASING_CONSERVATIVE_MORPHOLOGICAL = 2,
    STURDY_POST_PROCESS_ANTI_ALIASING_FORCE_U32 = 0x7fffffff
} SturdyPostProcessAntiAliasing;

typedef struct SturdyAntiAliasingSettings {
    /// Set to `sizeof(SturdyAntiAliasingSettings)` by `sturdy_anti_aliasing_settings_init`.
    uint32_t struct_size;
    uint32_t msaa_samples;
    SturdyPostProcessAntiAliasing post_process;
    float subpixel_quality;
    float edge_threshold;
} SturdyAntiAliasingSettings;

/// Fills `settings` with `struct_size` and engine defaults (1 MSAA sample, FXAA).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_anti_aliasing_settings_init(SturdyAntiAliasingSettings *settings);

/// Replaces the anti-aliasing stage's settings for the frame being built.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_frame_set_anti_aliasing_settings(
    SturdyFrame frame, const SturdyAntiAliasingSettings *settings);

typedef struct SturdyBloomSettings {
    /// Set to `sizeof(SturdyBloomSettings)` by `sturdy_bloom_settings_init`.
    uint32_t struct_size;
    SturdyBool enabled;
    uint8_t reserved[3];
    float threshold;
    float soft_knee;
    float intensity;
    float scatter;
    float downsample_ratio;
    uint32_t max_levels;
} SturdyBloomSettings;

/// Fills `settings` with `struct_size` and engine defaults.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_bloom_settings_init(SturdyBloomSettings *settings);

/// Replaces the bloom stage's settings for the frame being built.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_frame_set_bloom_settings(SturdyFrame frame,
                                                                        const SturdyBloomSettings *settings);

/// AGX tone-curve look variant. See `SturdyToneMappingSettings::agx_look`.
typedef enum SturdyAgxLook {
    STURDY_AGX_LOOK_NONE = 0,
    STURDY_AGX_LOOK_PUNCHY = 1,
    STURDY_AGX_LOOK_GOLDEN = 2,
    STURDY_AGX_LOOK_FORCE_U32 = 0x7fffffff
} SturdyAgxLook;

/// Fine-grained tone-mapping settings. `sturdy_frame_set_tone_mapping` remains the quick path for
/// just operator/exposure/white-point/saturation; use this instead to also reach HDR display
/// mapping and the AGX/Hermite-spline/PsychoV curve-tuning knobs, which only apply when
/// `operation` selects the matching operator.
typedef struct SturdyToneMappingSettings {
    /// Set to `sizeof(SturdyToneMappingSettings)` by `sturdy_tone_mapping_settings_init`.
    uint32_t struct_size;
    SturdyBool enabled;
    uint8_t reserved[3];
    SturdyToneMapping operation;
    float exposure;
    float white_point;
    float saturation;
    /// SDR/HDR mapping reference white, in nits.
    float hdr_paper_white_nits;
    /// HDR display peak brightness, in nits.
    float hdr_peak_nits;
    /// Only read when `operation` is `STURDY_TONE_MAPPING_AGX`.
    SturdyAgxLook agx_look;
    /// Only read when `operation` is `STURDY_TONE_MAPPING_HERMITE_SPLINE`.
    float hermite_toe_strength;
    float hermite_toe_length;
    float hermite_shoulder_strength;
    float hermite_shoulder_length;
    float hermite_shoulder_angle;
    /// Only read when `operation` is `STURDY_TONE_MAPPING_PSYCHO_V`.
    float psychov_highlights;
    float psychov_shadows;
    float psychov_contrast;
    float psychov_purity_scale;
    float psychov_gamut_compression;
    SturdyBool psychov_gamut_compression_use_bt2020;
    uint8_t reserved2[3];
    float psychov_compression;
    float psychov_adapted_gray_bt709[3];
    float psychov_background_gray_bt709[3];
} SturdyToneMappingSettings;

/// Fills `settings` with `struct_size` and engine defaults (AGX operator, no look, neutral
/// PsychoV/Hermite curve parameters).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_tone_mapping_settings_init(SturdyToneMappingSettings *settings);

/// Replaces the tone-mapping stage's settings for the frame being built.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_frame_set_tone_mapping_settings(
    SturdyFrame frame, const SturdyToneMappingSettings *settings);

typedef enum SturdyRestirGiQuality {
    STURDY_RESTIR_GI_QUALITY_LOW = 0,
    STURDY_RESTIR_GI_QUALITY_MEDIUM = 1,
    STURDY_RESTIR_GI_QUALITY_HIGH = 2,
    STURDY_RESTIR_GI_QUALITY_FORCE_U32 = 0x7fffffff
} SturdyRestirGiQuality;

/// Denoiser resolving ReSTIR GI's raw reservoir output. `DLSS_RAY_RECONSTRUCTION`/`FSR_REDSTONE`
/// are reserved for future vendor-SDK integrations; selecting either falls back to `SVGF` with a
/// one-time engine warning until a real backend exists.
typedef enum SturdyRestirGiDenoiser {
    STURDY_RESTIR_GI_DENOISER_NONE = 0,
    STURDY_RESTIR_GI_DENOISER_SVGF = 1,
    STURDY_RESTIR_GI_DENOISER_DLSS_RAY_RECONSTRUCTION = 2,
    STURDY_RESTIR_GI_DENOISER_FSR_REDSTONE = 3,
    STURDY_RESTIR_GI_DENOISER_FORCE_U32 = 0x7fffffff
} SturdyRestirGiDenoiser;

typedef struct SturdyRestirGiSettings {
    /// Set to `sizeof(SturdyRestirGiSettings)` by `sturdy_restir_gi_settings_init`.
    uint32_t struct_size;
    SturdyBool enabled;
    uint8_t reserved[3];
    SturdyRestirGiQuality quality;
    uint32_t spatial_reuse_samples;
    float spatial_reuse_radius_px;
    uint32_t temporal_history_max;
    float max_ray_distance;
    /// Damping (0-1) applied to last frame's lit scene color when read back as an extra indirect
    /// term. 0 disables multi-bounce feedback.
    float multi_bounce_feedback;
    float intensity;
    SturdyRestirGiDenoiser denoiser;
    /// Only read when `denoiser` is `STURDY_RESTIR_GI_DENOISER_SVGF`.
    uint32_t svgf_atrous_iterations;
    float svgf_temporal_alpha;
    float svgf_phi_normal;
    float svgf_phi_depth;
    float svgf_phi_luminance;
    SturdyBool show_debug_reservoirs;
    uint8_t reserved2[3];
} SturdyRestirGiSettings;

/// Fills `settings` with `struct_size` and engine defaults (Medium quality, SVGF denoiser,
/// disabled — ReSTIR GI is opt-in).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_restir_gi_settings_init(SturdyRestirGiSettings *settings);

/// Replaces the ReSTIR GI stage's settings for the frame being built.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_frame_set_restir_gi_settings(
    SturdyFrame frame, const SturdyRestirGiSettings *settings);

typedef struct SturdyMotionBlurSettings {
    /// Set to `sizeof(SturdyMotionBlurSettings)` by `sturdy_motion_blur_settings_init`.
    uint32_t struct_size;
    SturdyBool enabled;
    uint8_t reserved[3];
    float intensity;
    float shutter_angle_degrees;
    uint32_t tile_size_px;
    uint32_t sample_count;
    float max_blur_radius_px;
    float background_foreground_weight_bias;
    SturdyBool camera_motion_only;
    uint8_t reserved2[3];
} SturdyMotionBlurSettings;

/// Fills `settings` with `struct_size` and engine defaults (disabled — motion blur is opt-in).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_motion_blur_settings_init(SturdyMotionBlurSettings *settings);

/// Replaces the motion-blur stage's settings for the frame being built.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_frame_set_motion_blur_settings(
    SturdyFrame frame, const SturdyMotionBlurSettings *settings);

/// Clustered local lighting (since 0.32). Every spot and point light (nearest/brightest first, up to `max_lights`) is binned
/// into screen tiles x depth slices so each pixel evaluates only the lights that reach it; with `clustered` off the
/// deferred pass falls back to the first 8 spot + 8 point lights.
typedef struct SturdyLightingSettings {
    /// Set to `sizeof(SturdyLightingSettings)` by `sturdy_lighting_settings_init`.
    uint32_t struct_size;
    SturdyBool clustered;
    uint8_t reserved[3];
    uint32_t cluster_tile_px;
    uint32_t cluster_depth_slices;
    float cluster_max_distance;
    uint32_t max_lights;
    uint32_t max_lights_per_cluster;
} SturdyLightingSettings;

/// Fills `settings` with `struct_size` and engine defaults (clustered on).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_lighting_settings_init(SturdyLightingSettings *settings);

/// Replaces the clustered-lighting settings for the frame being built.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_frame_set_lighting_settings(
    SturdyFrame frame, const SturdyLightingSettings *settings);

/// Froxel volumetric fog (since 0.32): height fog with optional wind-driven noise, lit by the sun (cascaded shadows), the
/// ambient term and every clustered local light (spot/point shadows), so flashlight and lamp beams show in the air.
typedef struct SturdyVolumetricFogSettings {
    /// Set to `sizeof(SturdyVolumetricFogSettings)` by `sturdy_volumetric_fog_settings_init`.
    uint32_t struct_size;
    SturdyBool enabled;
    SturdyBool sun_shadows;
    SturdyBool local_light_shadows;
    uint8_t reserved;
    /// Extinction per world unit at `base_height`, and its exponential falloff above it (0 = uniform).
    float density;
    float height_falloff;
    float base_height;
    /// Scattering fraction of extinction per channel, Henyey-Greenstein anisotropy, self-emission per unit length.
    float albedo[3];
    float anisotropy;
    float emissive[3];
    float sun_intensity;
    float ambient_intensity;
    float local_light_intensity;
    /// Fog is computed this far from the camera, in `slice_count` slices of `tile_px`-pixel froxels.
    float max_distance;
    uint32_t tile_px;
    uint32_t slice_count;
    /// 1 = linear slices, larger = more slices near the camera.
    float slice_distribution;
    /// Weight of the new frame in the temporal blend (lower = smoother, slower).
    float temporal_blend;
    float noise_strength;
    float noise_scale;
    float wind[3];
} SturdyVolumetricFogSettings;

/// Fills `settings` with `struct_size` and engine defaults (disabled — fog is opt-in).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_volumetric_fog_settings_init(SturdyVolumetricFogSettings *settings);

/// Replaces the volumetric-fog settings for the frame being built.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_frame_set_volumetric_fog_settings(
    SturdyFrame frame, const SturdyVolumetricFogSettings *settings);

/// Indirect specular light (since 0.33): the sky prefiltered per roughness (so every surface reflects something and metals are
/// never black) plus deterministic (noise-free) screen-space reflections with cone-traced glossiness, which replace it where
/// the reflected surface is on screen. On by default.
typedef struct SturdyReflectionSettings {
    /// Set to `sizeof(SturdyReflectionSettings)` by `sturdy_reflection_settings_init`.
    uint32_t struct_size;
    SturdyBool environment;
    SturdyBool specular_occlusion;
    SturdyBool screen_space;
    uint8_t reserved;
    float environment_intensity;
    float screen_space_intensity;
    /// Surfaces rougher than this (perceptual roughness) use only the environment.
    float max_roughness;
    uint32_t max_steps;
    /// How far behind the depth buffer a surface is assumed to extend, as a fraction of its view depth.
    float thickness;
    /// Scales how fast the specular cone widens with distance (1 = the GGX lobe).
    float glossy_blur;
} SturdyReflectionSettings;

/// Fills `settings` with `struct_size` and engine defaults.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_reflection_settings_init(SturdyReflectionSettings *settings);

/// Replaces the reflection settings for the frame being built.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_frame_set_reflection_settings(
    SturdyFrame frame, const SturdyReflectionSettings *settings);

/// Depth of field (since 0.34): the thin-lens blur of everything away from the focal plane, with the aperture's polygon as the
/// bokeh. With `from_camera` set the engine overwrites the lens fields from the camera every frame.
typedef struct SturdyDepthOfFieldSettings {
    /// Set to `sizeof(SturdyDepthOfFieldSettings)` by `sturdy_depth_of_field_settings_init`.
    uint32_t struct_size;
    SturdyBool enabled;
    SturdyBool from_camera;
    SturdyBool near_field;
    uint8_t reserved;
    /// Distance (meters) that is perfectly sharp, f-number, focal length and sensor height in millimeters.
    float focus_distance;
    float aperture_f_stop;
    float focal_length_mm;
    float sensor_height_mm;
    /// Aperture blades (3..32) and their rotation.
    uint32_t blades;
    float blade_rotation_degrees;
    /// Cap on the blur diameter in pixels, and a multiplier on the blur.
    float max_blur_px;
    float strength;
    /// Gather samples per pixel: 0 = 24, 1 = 40, 2 = 64.
    uint32_t quality;
} SturdyDepthOfFieldSettings;

/// Fills `settings` with `struct_size` and engine defaults (disabled).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_depth_of_field_settings_init(SturdyDepthOfFieldSettings *settings);

/// Replaces the depth-of-field settings for the frame being built.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_frame_set_depth_of_field_settings(
    SturdyFrame frame, const SturdyDepthOfFieldSettings *settings);

/// Color grading (since 0.34), on the scene-linear image just before tone mapping: white balance, exposure offset, contrast,
/// lift / gamma / gain, split toning, saturation and an optional log-domain 3D LUT. Every control is neutral at its default.
typedef struct SturdyColorGradeSettings {
    /// Set to `sizeof(SturdyColorGradeSettings)` by `sturdy_color_grade_settings_init`.
    uint32_t struct_size;
    SturdyBool enabled;
    uint8_t reserved[3];
    /// White balance, -1..1 (cool..warm, green..magenta).
    float temperature;
    float tint;
    float exposure_ev;
    float contrast;
    float saturation;
    float lift[3];
    float gamma[3];
    float gain[3];
    float shadow_tint[3];
    float highlight_tint[3];
    float split_strength;
    /// Renderer texture handle value of a LUT made by the C++ `Engine::create_color_lut`; 0 = none.
    uint64_t lut_texture;
    float lut_intensity;
} SturdyColorGradeSettings;

/// Fills `settings` with `struct_size` and engine defaults (disabled, neutral).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_color_grade_settings_init(SturdyColorGradeSettings *settings);

/// Replaces the color-grade settings for the frame being built.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_frame_set_color_grade_settings(
    SturdyFrame frame, const SturdyColorGradeSettings *settings);

typedef struct SturdyAutoExposureSettings {
    /// Set to `sizeof(SturdyAutoExposureSettings)` by `sturdy_auto_exposure_settings_init`.
    uint32_t struct_size;
    SturdyBool enabled;
    uint8_t reserved[3];
    /// Luminance range the histogram meters, as log2(scene-linear luminance).
    float min_log2_luminance;
    float max_log2_luminance;
    /// Fractions of the metered pixel mass ignored at the dark / bright end (`0 <= low < high <= 1`).
    float low_percent;
    float high_percent;
    /// Luminance the metered average is mapped to (middle gray).
    float key_value;
    /// Exposure compensation in stops.
    float compensation_ev;
    float min_exposure;
    float max_exposure;
    /// Adaptation rates per second when the scene darkens (exposure rises) / brightens.
    float adapt_up_speed;
    float adapt_down_speed;
    /// 0 = every pixel counts equally, 1 = the frame edges count for nothing.
    float center_weight;
} SturdyAutoExposureSettings;

/// Fills `settings` with `struct_size` and engine defaults (disabled — auto exposure is opt-in).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_auto_exposure_settings_init(SturdyAutoExposureSettings *settings);

/// Replaces the histogram auto-exposure stage's settings for the frame being built.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_frame_set_auto_exposure_settings(
    SturdyFrame frame, const SturdyAutoExposureSettings *settings);

typedef struct SturdyCameraEmulationSettings {
    /// Set to `sizeof(SturdyCameraEmulationSettings)` by `sturdy_camera_emulation_settings_init`.
    uint32_t struct_size;
    SturdyBool enabled;
    uint8_t reserved[3];
    /// Barrel distortion, 0 = none; the image is zoomed so the corners still reach the frame edge.
    float fisheye_strength;
    /// Radial red/blue separation as a fraction of the frame half-size at the corners.
    float chromatic_aberration;
    float vignette_strength;
    /// Brightness-dependent temporal sensor noise, 0 = none.
    float sensor_noise;
    float sharpen;
    float saturation;
    /// Contrast about middle gray (1 = unchanged).
    float contrast;
    /// White-balance multiplier (1, 1, 1 = neutral).
    float tint_r;
    float tint_g;
    float tint_b;
    /// Darkens a rounded-rectangle "camera housing" frame around the edges, 0 = none.
    float housing;
} SturdyCameraEmulationSettings;

typedef struct SturdyScreenSpaceGiSettings {
    /// Set to `sizeof(SturdyScreenSpaceGiSettings)` by `sturdy_screen_space_gi_settings_init`.
    uint32_t struct_size;
    /// Screen-space indirect lighting (no ray tracing needed, every backend). Used when ReSTIR GI is off.
    SturdyBool enabled;
    uint8_t reserved[3];
    float intensity;
    /// How far, in world units, a surface can light its neighbors.
    float radius;
    /// Assumed thickness of what the depth buffer shows, in world units.
    float thickness;
    /// Search directions per pixel and depth taps per direction (at half resolution).
    uint32_t slice_count;
    uint32_t step_count;
    /// Weight of the newest frame in the temporal accumulation.
    float temporal_alpha;
    /// Brightest scene-linear luminance a texel may contribute.
    float max_radiance;
} SturdyScreenSpaceGiSettings;

/// Fills `settings` with `struct_size` and engine defaults (disabled).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_screen_space_gi_settings_init(SturdyScreenSpaceGiSettings *settings);

/// Replaces the screen-space GI stage's settings for the frame being built.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_frame_set_screen_space_gi_settings(
    SturdyFrame frame, const SturdyScreenSpaceGiSettings *settings);

/// Fills `settings` with `struct_size` and engine defaults (disabled — the body-camera look is opt-in).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_camera_emulation_settings_init(SturdyCameraEmulationSettings *settings);

/// Replaces the camera-emulation stage's settings for the frame being built.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_frame_set_camera_emulation_settings(
    SturdyFrame frame, const SturdyCameraEmulationSettings *settings);

// ---------------------------------------------------------------------------------------------
// Input
// ---------------------------------------------------------------------------------------------

/// Reports whether a key is currently held.
///
/// @param key Engine key code. Printable ASCII maps to its own character value; see the engine's
///        `WindowManager::KeyboardKey` for the full set. Out-of-range codes report not-held rather
///        than failing, so a caller mapping from another platform's key enum cannot fault here.
/// @param out_down Receives nonzero when held. Must not be null.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_engine_key_down(SturdyEngine engine,
                                                               int32_t key,
                                                               SturdyBool *out_down);

/// Reports whether a key transitioned to held during this tick.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_engine_key_just_pressed(SturdyEngine engine,
                                                                       int32_t key,
                                                                       SturdyBool *out_pressed);

/// Reports whether a key transitioned to released during this tick.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_engine_key_just_released(SturdyEngine engine,
                                                                        int32_t key,
                                                                        SturdyBool *out_released);

/// Reports whether a mouse button is currently held.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_engine_mouse_down(SturdyEngine engine,
                                                                 SturdyMouseButton button,
                                                                 SturdyBool *out_down);

/// Reads the cursor position in window coordinates.
///
/// @param out_x Receives the horizontal position. May be null.
/// @param out_y Receives the vertical position. May be null.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_engine_mouse_position(SturdyEngine engine,
                                                                     float *out_x,
                                                                     float *out_y);

/// Reads cursor movement accumulated during this tick.
///
/// This is the value to integrate for camera look, not the difference between successive
/// `sturdy_engine_mouse_position` reads: it accumulates every motion event the platform delivered
/// this tick, so it stays correct at high polling rates where several events land per frame.
///
/// @param out_x Receives horizontal movement. May be null.
/// @param out_y Receives vertical movement. May be null.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_engine_mouse_delta(SturdyEngine engine,
                                                                  float *out_x,
                                                                  float *out_y);

/// Reads scroll-wheel movement accumulated during this tick.
///
/// @param out_x Receives horizontal scroll. May be null.
/// @param out_y Receives vertical scroll. May be null.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_engine_wheel_delta(SturdyEngine engine,
                                                                  float *out_x,
                                                                  float *out_y);

// ---------------------------------------------------------------------------------------------
// ECS
// ---------------------------------------------------------------------------------------------

/// Identifies an entity.
///
/// The `generation` half is what makes a stale handle safe: entity indices are recycled after a
/// destroy, so an entity value kept from an earlier frame can name a live row belonging to someone
/// else. Every call below checks the generation and reports `STURDY_ERROR_ENTITY_NOT_ALIVE` rather
/// than acting on the wrong entity. A zeroed `SturdyEntity` is never alive.
typedef struct SturdyEntity {
    uint32_t index;
    uint32_t generation;
} SturdyEntity;

/// Identifies a resource or event type. Derived from its canonical name and stable across runs.
typedef struct SturdyResourceId {
    uint64_t high;
    uint64_t low;
} SturdyResourceId;

/// Identifies a component type within the engine's registry. Stable for the process lifetime.
typedef uint32_t SturdyComponentId;

/// One component's initial value, for `sturdy_ecs_spawn`.
typedef struct SturdyComponentInit {
    SturdyComponentId component;
    uint32_t size;
    /// Bytes to copy in. Must address at least `size` bytes, and `size` must equal the component's
    /// registered size.
    const void *data;
} SturdyComponentInit;

/// What the engine knows about a registered component.
typedef struct SturdyComponentInfo {
    /// Set by the engine to `sizeof(SturdyComponentInfo)` as this build sees it.
    uint32_t struct_size;
    SturdyComponentId component;
    uint32_t size;
    uint32_t align;
    uint32_t schema_version;
    /// Whether this component's bytes can be copied through `sturdy_ecs_get_component` and friends.
    /// False for engine components whose C++ type owns heap memory; those can still be matched in
    /// `sturdy_ecs_for_each` but not copied.
    SturdyBool blittable;
    /// Whether this component carries no data and exists only to mark entities. Tags report a
    /// `size` of 1, matching what an empty struct occupies in C++.
    SturdyBool is_tag;
    uint8_t reserved[2];
} SturdyComponentInfo;

/// Receives one matching entity during `sturdy_ecs_for_each`.
///
/// `components` points at an array parallel to the component ids you asked to match, each entry
/// addressing that component's storage for this entity. Write through them to mutate in place.
/// The pointers are valid only for the duration of this call.
///
/// While a visit is in progress the world is locked, so this callback must **not** call any other
/// `sturdy_ecs_*` function; each returns `STURDY_ERROR_BUSY`. That guard is doing real work — the
/// engine underneath treats a structural change made during iteration as a fatal contract
/// violation, so without it a reentrant spawn would terminate the process rather than fail.
/// Read and write through `components`; if you need to spawn or destroy, record what you want and
/// do it after `sturdy_ecs_for_each` returns.
typedef void(STURDY_ABI_CALL *SturdyEcsVisitFn)(SturdyEntity entity,
                                                void **components,
                                                void *user_data);

/// Registers a plain-data component type, or returns the existing id if one is already registered
/// under that name.
///
/// The component is treated as raw bytes: copied with the equivalent of `memcpy` and destroyed with
/// no cleanup. That is why only plain data works here — a foreign caller has no way to supply C++
/// construction and destruction semantics, so anything owning a resource must be defined in C++.
///
/// @param name Canonical, globally unique name. Use a namespaced form such as `"mygame.health"`;
///        the engine derives a stable key from it, so it must not collide with another component.
/// @param size Bytes per instance. Must be nonzero; use `sturdy_ecs_register_tag_component` for a
///        component that carries no data.
/// @param align Required alignment in bytes. Must be a power of two and at most 64.
/// @param out_component Receives the id.
///
/// @return `STURDY_OK`. Re-registering the same name with the same layout returns the original id;
///         re-registering it with a *different* layout is rejected, since existing storage and
///         existing entities are already laid out the old way.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_ecs_register_component(SturdyEngine engine,
                                                                      const char *name,
                                                                      uint32_t size,
                                                                      uint32_t align,
                                                                      SturdyComponentId *out_component);

/// The scalar kinds a component field can have (since 0.35). These are what two languages must agree on to share a
/// component's memory: a C `float`, a Rust `f32` and a C# `float` are all `STURDY_FIELD_F32`. Values never change.
typedef enum SturdyFieldKind {
    STURDY_FIELD_BOOL = 0,
    STURDY_FIELD_I8 = 1,
    STURDY_FIELD_I16 = 2,
    STURDY_FIELD_I32 = 3,
    STURDY_FIELD_I64 = 4,
    STURDY_FIELD_U8 = 5,
    STURDY_FIELD_U16 = 6,
    STURDY_FIELD_U32 = 7,
    STURDY_FIELD_U64 = 8,
    STURDY_FIELD_F32 = 9,
    STURDY_FIELD_F64 = 10,
    STURDY_FIELD_KIND_FORCE_U32 = 0x7fffffff
} SturdyFieldKind;

/// One field of a component you are registering: `count` consecutive values of `kind`, `offset` bytes into the component
/// (`float position[3]` is one field with `count == 3`).
typedef struct SturdyComponentField {
    /// Set to `sizeof(SturdyComponentField)`.
    uint32_t struct_size;
    /// A `SturdyFieldKind`.
    uint32_t kind;
    uint32_t offset;
    /// Number of consecutive values; must be nonzero.
    uint32_t count;
    /// For diagnostics only: null-terminated UTF-8, copied, may be null. It is NOT part of the layout comparison, because
    /// naming conventions differ per language while the memory is the same.
    const char *name;
} SturdyComponentField;

/// A component to register with its field layout (since 0.35).
typedef struct SturdyComponentDesc {
    /// Set to `sizeof(SturdyComponentDesc)`.
    uint32_t struct_size;
    uint32_t size;
    uint32_t align;
    /// Number of entries in `fields`; 0 registers without describing the layout, as `sturdy_ecs_register_component` does.
    uint32_t field_count;
    /// Canonical, globally unique name, as for `sturdy_ecs_register_component`.
    const char *name;
    /// `field_count` fields, in any order. May be null when `field_count` is 0.
    const SturdyComponentField *fields;
} SturdyComponentDesc;

/// Registers a component and its field layout (since 0.35), so languages sharing it can be checked against each other.
///
/// Behaves like `sturdy_ecs_register_component` (same name and layout returns the existing id; a different size or alignment is
/// rejected), and additionally: the fields must fit inside `size` and not overlap, and when this registration and an earlier
/// one of the same name both describe their fields, they must describe the same layout (kinds, offsets, counts; field names
/// are ignored). A mismatch fails with `STURDY_ERROR_INVALID_ARGUMENT` and a message naming the first field that differs, so a
/// Rust `{f32, f32}` and a C# `{u32, u32}` cannot silently share an 8-byte component. A registration that gives no fields is
/// still accepted against any layout.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_ecs_register_component_ex(SturdyEngine engine,
                                                                         const SturdyComponentDesc *desc,
                                                                         SturdyComponentId *out_component);

/// One field of a registered component, as read back.
typedef struct SturdyComponentFieldInfo {
    /// Set by the engine to `sizeof(SturdyComponentFieldInfo)`.
    uint32_t struct_size;
    SturdyFieldKind kind;
    uint32_t offset;
    uint32_t count;
} SturdyComponentFieldInfo;

/// How many fields a component was registered with (since 0.35); 0 when its registrant did not describe them.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_ecs_component_field_count(SturdyEngine engine,
                                                                         SturdyComponentId component,
                                                                         uint32_t *out_count);

/// Reads field `index`, in the order the fields were registered in.
///
/// @return `STURDY_ERROR_OUT_OF_RANGE` when `index` is not below `sturdy_ecs_component_field_count`.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_ecs_component_field(SturdyEngine engine,
                                                                   SturdyComponentId component,
                                                                   uint32_t index,
                                                                   SturdyComponentFieldInfo *out_field);

/// Reads field `index`'s name. See the string-output convention above.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_ecs_component_field_name(SturdyEngine engine,
                                                                        SturdyComponentId component,
                                                                        uint32_t index,
                                                                        char *buffer,
                                                                        size_t capacity,
                                                                        size_t *out_length);

/// The 128-bit fingerprint of a component's registered layout (size, alignment, every field's kind, offset and count), as two
/// words; both zero when its registrant did not describe the fields. Lets a binding compare against a value baked in at build
/// time without re-implementing the hash.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_ecs_component_layout_fingerprint(SturdyEngine engine,
                                                                                SturdyComponentId component,
                                                                                uint64_t *out_high,
                                                                                uint64_t *out_low);

/// Registers a tag component: one that marks an entity without carrying data.
///
/// Tags are for querying — "is this entity a player", "is this one asleep" — where the answer is
/// the presence of the component itself. Add and remove them with `sturdy_ecs_add_tag` and
/// `sturdy_ecs_remove_component`, and match them in `sturdy_ecs_for_each` like any other component.
///
/// A tag occupies **one byte**, not zero, because that is what an empty struct occupies in C++ and
/// this ABI does not invent a different layout. The pointer a tag yields during iteration is valid
/// but meaningless; there is nothing to read from it.
///
/// @param name Canonical, globally unique name.
/// @param out_component Receives the id.
///
/// @return `STURDY_OK`. Re-registering an existing tag returns the original id.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_ecs_register_tag_component(SturdyEngine engine,
                                                                          const char *name,
                                                                          SturdyComponentId *out_component);

/// Attaches a tag component to an entity.
///
/// A convenience over `sturdy_ecs_add_component` that supplies the byte for you, since a tag has no
/// value to pass.
///
/// @return `STURDY_ERROR_COMPONENT_PRESENT` if the entity already carries it.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_ecs_add_tag(SturdyEngine engine,
                                                           SturdyEntity entity,
                                                           SturdyComponentId component);

/// Looks up a component id by canonical name.
///
/// Also the way to reach the engine's own components — `"sturdy.engine.world_transform"` and the
/// rest — without registering anything.
///
/// @return `STURDY_ERROR_NOT_AVAILABLE` when nothing is registered under that name.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_ecs_find_component(SturdyEngine engine,
                                                                  const char *name,
                                                                  SturdyComponentId *out_component);

/// Reads what the engine knows about a component.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_ecs_component_info(SturdyEngine engine,
                                                                  SturdyComponentId component,
                                                                  SturdyComponentInfo *out_info);

/// Reads a component's canonical name. See the string-output convention above.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_ecs_component_name(SturdyEngine engine,
                                                                  SturdyComponentId component,
                                                                  char *buffer,
                                                                  size_t capacity,
                                                                  size_t *out_length);

/// Creates an entity carrying the supplied components.
///
/// @param components Initial value for each component. Must be non-empty and free of duplicates —
///        an entity must carry at least one component.
/// @param component_count How many entries `components` has.
/// @param out_entity Receives the new entity.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_ecs_spawn(SturdyEngine engine,
                                                         const SturdyComponentInit *components,
                                                         uint32_t component_count,
                                                         SturdyEntity *out_entity);

/// Destroys an entity. Destroying an already-dead entity is a no-op, not an error, so cleanup code
/// does not have to track whether it already ran.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_ecs_destroy(SturdyEngine engine, SturdyEntity entity);

/// Reports whether an entity is alive.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_ecs_is_alive(SturdyEngine engine,
                                                            SturdyEntity entity,
                                                            SturdyBool *out_alive);

/// Reports whether an entity carries a component. A dead entity reports false rather than failing.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_ecs_has_component(SturdyEngine engine,
                                                                 SturdyEntity entity,
                                                                 SturdyComponentId component,
                                                                 SturdyBool *out_present);

/// Attaches a component to an existing entity.
///
/// @param size Must equal the component's registered size.
/// @return `STURDY_ERROR_COMPONENT_PRESENT` if the entity already carries it.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_ecs_add_component(SturdyEngine engine,
                                                                 SturdyEntity entity,
                                                                 SturdyComponentId component,
                                                                 const void *data,
                                                                 uint32_t size);

/// Detaches a component from an entity.
///
/// @return `STURDY_ERROR_COMPONENT_MISSING` if the entity does not carry it, or
///         `STURDY_ERROR_INVALID_ARGUMENT` if it is the entity's last component — destroy the
///         entity instead of emptying it.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_ecs_remove_component(SturdyEngine engine,
                                                                    SturdyEntity entity,
                                                                    SturdyComponentId component);

/// Copies a component's current value out.
///
/// A copy rather than a pointer: component storage moves when entities gain or lose components, so
/// a pointer handed across the boundary would go stale in a way the caller could not detect.
///
/// @param size Must equal the component's registered size. A mismatch is rejected rather than
///        partially copied, because it means your struct and the engine's disagree.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_ecs_get_component(SturdyEngine engine,
                                                                 SturdyEntity entity,
                                                                 SturdyComponentId component,
                                                                 void *out_data,
                                                                 uint32_t size);

/// Overwrites a component's value in place.
///
/// @param size Must equal the component's registered size.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_ecs_set_component(SturdyEngine engine,
                                                                 SturdyEntity entity,
                                                                 SturdyComponentId component,
                                                                 const void *data,
                                                                 uint32_t size);

/// Visits every live entity carrying all of the listed components.
///
/// This is the query primitive: the engine walks only the archetypes that match, so cost scales
/// with matching entities rather than with the whole world.
///
/// @param components Components an entity must all carry to be visited. At most 16.
/// @param component_count How many entries `components` has.
/// @param visit Invoked once per matching entity. Must not unwind, and must not call back into
///        `sturdy_ecs_*` — see `SturdyEcsVisitFn`.
/// @param user_data Passed through to `visit` untouched.
/// @param out_visited Receives how many entities were visited. May be null.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_ecs_for_each(SturdyEngine engine,
                                                            const SturdyComponentId *components,
                                                            uint32_t component_count,
                                                            SturdyEcsVisitFn visit,
                                                            void *user_data,
                                                            uint32_t *out_visited);

/// How a system intends to touch one component.
typedef enum SturdyAccessMode {
    /// The system reads the component but never writes it. Two systems that only read the same
    /// component can run at the same time.
    STURDY_ACCESS_READ = 0,
    /// The system writes the component. Nothing else touching it may run concurrently.
    STURDY_ACCESS_WRITE = 1,
    STURDY_ACCESS_FORCE_U32 = 0x7fffffff
} SturdyAccessMode;

/// One component a system operates on, and how.
typedef struct SturdySystemAccess {
    SturdyComponentId component;
    SturdyAccessMode mode;
} SturdySystemAccess;

/// Queues structural changes from inside a system. Opaque; valid only for the callback that
/// received it.
typedef struct SturdyCommands {
    uint64_t token;
} SturdyCommands;

/// Body of a system registered with `sturdy_ecs_add_system`.
///
/// `components` points at an array parallel to the access list the system was registered with,
/// each entry addressing that component's storage for this entity. Write through the ones declared
/// `STURDY_ACCESS_WRITE`; the pointers are valid only for this call.
///
/// `commands` queues spawns, destroys and component changes for the engine to apply once the stage
/// finishes. That indirection is not optional — the world cannot be restructured while systems are
/// reading it, which is why the direct `sturdy_ecs_spawn` family reports `STURDY_ERROR_BUSY` here.
typedef void(STURDY_ABI_CALL *SturdySystemFn)(SturdyEntity entity,
                                              void **components,
                                              SturdyCommands commands,
                                              void *user_data);

/// Registers a system that runs every frame, once per entity carrying all the listed components.
///
/// The access list is what makes automatic parallelism safe. A C++ system declares its access
/// through its parameter types and the engine derives the rest; a function pointer carries no such
/// information, so you declare it here. The scheduler then orders systems so that nothing writing a
/// component runs alongside anything else touching it, and lets non-conflicting systems run
/// together.
///
/// **Declaring less access than you take is the one way to get data races.** If a system might
/// write a component, declare `STURDY_ACCESS_WRITE` even when it usually only reads — an
/// over-declared system costs parallelism, an under-declared one costs correctness.
///
/// Systems stay registered for the life of the engine; there is no removal yet.
///
/// @param access Components the system operates on and how. Must be non-empty, at most 16, and
///        free of duplicates.
/// @param access_count How many entries `access` has.
/// @param system Body to run per entity. Must not unwind.
/// @param user_data Passed through to `system` untouched.
///
/// @return `STURDY_OK` once registered. The system first runs on the next frame.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_ecs_add_system(SturdyEngine engine,
                                                              const SturdySystemAccess *access,
                                                              uint32_t access_count,
                                                              SturdySystemFn system,
                                                              void *user_data);

/// One resource or event channel a system operates on, and how.
typedef struct SturdySystemResourceAccess {
    SturdyResourceId resource;
    SturdyAccessMode mode;
    uint32_t reserved;
} SturdySystemResourceAccess;

/// Registers a system that also touches resources or event channels.
///
/// The component half behaves exactly as `sturdy_ecs_add_system`. The resource half is what lets
/// the scheduler order a foreign system against systems — C++ or otherwise — that use the same
/// resources: two systems writing the same resource will not run concurrently, and a reader will
/// not overlap a writer.
///
/// Passing zero components registers a **global** system: with nothing to iterate, the body runs
/// exactly once per frame, with a default-constructed entity and a null component array. That is
/// the right shape for a system that only drains an event channel or advances a resource.
///
/// @param access Components the system operates on. May be null when `access_count` is zero.
/// @param access_count How many entries `access` has. At most 16.
/// @param resource_access Resources and event channels the system operates on. May be null when
///        `resource_access_count` is zero.
/// @param resource_access_count How many entries `resource_access` has.
/// @param system Body to run. Must not unwind.
/// @param user_data Passed through to `system` untouched.
STURDY_ABI SturdyResult STURDY_ABI_CALL
sturdy_ecs_add_system_with_resources(SturdyEngine engine,
                                     const SturdySystemAccess *access,
                                     uint32_t access_count,
                                     const SturdySystemResourceAccess *resource_access,
                                     uint32_t resource_access_count,
                                     SturdySystemFn system,
                                     void *user_data);

/// Handle to a system registered through `sturdy_ecs_add_system_ex`.
typedef struct SturdySystem {
    uint64_t token;
} SturdySystem;

/// Like `sturdy_ecs_add_system_with_resources`, but returns a handle so the system can later be
/// removed, disabled, or ordered. Use this when the system's `user_data` is owned by something
/// that can be destroyed (a script VM, a closure): remove the system first, then free the data.
STURDY_ABI SturdyResult STURDY_ABI_CALL
sturdy_ecs_add_system_ex(SturdyEngine engine,
                         const SturdySystemAccess *access,
                         uint32_t access_count,
                         const SturdySystemResourceAccess *resource_access,
                         uint32_t resource_access_count,
                         SturdySystemFn system,
                         void *user_data,
                         SturdySystem *out_system);

/// Body of a system registered with `sturdy_ecs_add_chunk_system_ex` (since 0.35): called once per matching archetype with
/// that archetype's contiguous arrays, instead of once per entity.
///
/// `entities` holds `count` entities. `columns[i]` is the first element of an array of `count` components, one array per entry
/// of the access list in the order it was given, each element as large as that component's size; element `r` of every array
/// belongs to `entities[r]`. Write through the arrays declared `STURDY_ACCESS_WRITE`. All pointers are valid only for this
/// call. `commands` is as for `SturdySystemFn`.
///
/// One call crosses the language boundary for a whole archetype, so a system over 10,000 entities costs a few calls instead of
/// 10,000: use this for anything per-frame over many entities.
typedef void(STURDY_ABI_CALL *SturdyChunkSystemFn)(const SturdyEntity *entities,
                                                   uint32_t count,
                                                   void *const *columns,
                                                   SturdyCommands commands,
                                                   void *user_data);

/// Registers a chunk system (since 0.35) with a removable handle. Declaration, ordering, conflict detection, `commands` and
/// removal behave exactly as for `sturdy_ecs_add_system_ex`; only the body differs.
///
/// @param access Components to iterate. At least one is required: a chunk system always iterates, and a system with nothing to
///        iterate belongs on `sturdy_ecs_add_system_ex` as a global system.
/// @param system Body to run. Must not unwind.
STURDY_ABI SturdyResult STURDY_ABI_CALL
sturdy_ecs_add_chunk_system_ex(SturdyEngine engine,
                               const SturdySystemAccess *access,
                               uint32_t access_count,
                               const SturdySystemResourceAccess *resource_access,
                               uint32_t resource_access_count,
                               SturdyChunkSystemFn system,
                               void *user_data,
                               SturdySystem *out_system);

/// Unregisters a system. After this returns the engine no longer references its `user_data`.
/// Fails with `STURDY_ERROR_BUSY` semantics (a contract violation) if called while a schedule is
/// running, including from inside a system.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_ecs_remove_system(SturdyEngine engine, SturdySystem system);

/// Skips (or resumes) a system without unregistering it.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_ecs_set_system_enabled(SturdyEngine engine, SturdySystem system, SturdyBool enabled);

/// Forces `system` to run in a later stage than `dependency`, in addition to whatever ordering the
/// declared access already implies. A cycle aborts when the schedule is next built.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_ecs_order_system_after(SturdyEngine engine, SturdySystem system, SturdySystem dependency);

/// Queues creation of an entity, applied after the current stage finishes.
///
/// @param commands Handle supplied to your system.
/// @param components Initial value for each component; copied immediately, so your storage need
///        not outlive this call.
/// @param component_count How many entries `components` has.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_ecs_commands_spawn(SturdyCommands commands,
                                                                  const SturdyComponentInit *components,
                                                                  uint32_t component_count);

/// Queues destruction of an entity, applied after the current stage finishes.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_ecs_commands_destroy(SturdyCommands commands,
                                                                    SturdyEntity entity);

/// Queues attaching a component, applied after the current stage finishes.
///
/// @param size Must equal the component's registered size.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_ecs_commands_add_component(SturdyCommands commands,
                                                                          SturdyEntity entity,
                                                                          SturdyComponentId component,
                                                                          const void *data,
                                                                          uint32_t size);

/// Queues detaching a component, applied after the current stage finishes.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_ecs_commands_remove_component(SturdyCommands commands,
                                                                             SturdyEntity entity,
                                                                             SturdyComponentId component);

// ---------------------------------------------------------------------------------------------
// ECS resources and events
// ---------------------------------------------------------------------------------------------

/// Derives the identifier for a canonical resource or event name.
///
/// Pure and engine-independent, so a binding can compute its ids once at load time. The same name
/// always yields the same id, which is what lets a foreign caller name a resource the engine's own
/// C++ code also uses.
///
/// @param name Canonical, globally unique name such as `"mygame.score"`.
/// @param out_id Receives the identifier.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_ecs_resource_id(const char *name,
                                                               SturdyResourceId *out_id);

/// Creates a resource, taking ownership of its storage.
///
/// The engine's own resources are bound by reference to storage their C++ owner keeps alive. A
/// foreign caller has no comparable place to put that storage, so the engine allocates and owns it
/// here, zero-initialized or copied from `initial_data`. It lives until
/// `sturdy_ecs_destroy_resource` or process exit.
///
/// Binding a name that already exists rebinds nothing and succeeds, provided the size matches; a
/// different size under the same name is rejected, because anything already reading it expects the
/// old layout.
///
/// @param name Canonical, globally unique name.
/// @param size Byte size. Must be nonzero.
/// @param initial_data Initial value, or null to zero-initialize.
/// @param out_id Receives the resource identifier. May be null.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_ecs_create_resource(SturdyEngine engine,
                                                                   const char *name,
                                                                   uint32_t size,
                                                                   const void *initial_data,
                                                                   SturdyResourceId *out_id);

/// Like `sturdy_ecs_create_resource`, additionally describing the value's fields (since 0.35).
///
/// @param desc Name, `size` and fields, as for `sturdy_ecs_register_component_ex`; `align` is ignored (the engine allocates
///        the storage). Re-creating a resource under the same name must give the same size and, when both calls describe their
///        fields, the same layout: two languages that share a resource must agree on what is in it, not just how big it is.
///        A mismatch fails with `STURDY_ERROR_INVALID_ARGUMENT` and names the first field that differs.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_ecs_create_resource_ex(SturdyEngine engine,
                                                                      const SturdyComponentDesc *desc,
                                                                      const void *initial_data,
                                                                      SturdyResourceId *out_id);

/// Destroys a resource created through `sturdy_ecs_create_resource` and frees its storage.
///
/// @return `STURDY_ERROR_NOT_AVAILABLE` when nothing is bound under that id, or when it is bound to
///         storage this ABI does not own — the engine's own C++ resources cannot be destroyed here.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_ecs_destroy_resource(SturdyEngine engine,
                                                                    SturdyResourceId resource);

/// Reports whether a resource is bound.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_ecs_has_resource(SturdyEngine engine,
                                                                SturdyResourceId resource,
                                                                SturdyBool *out_present);

/// Copies a resource's current value out.
///
/// @param size Must equal the resource's byte size.
/// @return `STURDY_ERROR_NOT_AVAILABLE` when nothing is bound under that id.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_ecs_get_resource(SturdyEngine engine,
                                                                SturdyResourceId resource,
                                                                void *out_data,
                                                                uint32_t size);

/// Overwrites a resource's value.
///
/// @param size Must equal the resource's byte size.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_ecs_set_resource(SturdyEngine engine,
                                                                SturdyResourceId resource,
                                                                const void *data,
                                                                uint32_t size);

/// Creates an event channel: a buffer of fixed-size records the engine drains every frame.
///
/// Events differ from resources in exactly that draining. Anything sent during a frame is readable
/// for the rest of that frame and gone by the next, which is what makes them the right way to
/// communicate between systems without either one owning the data.
///
/// @param name Canonical, globally unique name such as `"mygame.damage_event"`.
/// @param event_size Byte size of one event. Must be nonzero.
/// @param out_id Receives the channel identifier. May be null.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_ecs_create_event_channel(SturdyEngine engine,
                                                                        const char *name,
                                                                        uint32_t event_size,
                                                                        SturdyResourceId *out_id);

/// Like `sturdy_ecs_create_event_channel`, additionally describing the event payload's fields (since 0.35).
///
/// An event channel is how two modules written in different languages talk to each other, so they must agree on the payload.
/// `desc->size` is the event size and `align` is ignored. Creating the channel again under the same name must give the same
/// size and, when both calls describe their fields, the same layout (kinds, offsets, counts; names are ignored); a mismatch
/// fails with `STURDY_ERROR_INVALID_ARGUMENT` and names the first field that differs.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_ecs_create_event_channel_ex(SturdyEngine engine,
                                                                           const SturdyComponentDesc *desc,
                                                                           SturdyResourceId *out_id);

/// Appends one event to a channel.
///
/// @param size Must equal the channel's event size.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_ecs_send_event(SturdyEngine engine,
                                                              SturdyResourceId channel,
                                                              const void *event,
                                                              uint32_t size);

/// Returns how many events are currently buffered on a channel.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_ecs_event_count(SturdyEngine engine,
                                                               SturdyResourceId channel,
                                                               uint32_t *out_count);

/// Copies one buffered event out of a channel.
///
/// @param index Event to read, less than `sturdy_ecs_event_count`.
/// @param size Must equal the channel's event size.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_ecs_read_event(SturdyEngine engine,
                                                              SturdyResourceId channel,
                                                              uint32_t index,
                                                              void *out_event,
                                                              uint32_t size);

/// Discards every event currently buffered on a channel.
///
/// Rarely needed: the engine drains channels once per frame on its own. Use this when a channel is
/// filled and consumed entirely within one frame and should not be seen again.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_ecs_clear_events(SturdyEngine engine,
                                                                SturdyResourceId channel);

// ---------------------------------------------------------------------------------------------
// Rendering: assets and scene
// ---------------------------------------------------------------------------------------------

/// An engine asset — a shader, model or texture.
///
/// Opaque by value: the bytes are the engine's own asset handle, copied in and out rather than
/// interpreted. Copy it freely, compare it with `memcmp`, and treat a zeroed value as invalid. It
/// stays valid for as long as the engine that produced it.
typedef struct SturdyAsset {
    uint64_t opaque[4];
} SturdyAsset;

/// Which built-in shape `sturdy_render_create_shape_model` generates.
///
/// Each shape reads only the fields of `SturdyShapeParams` documented for it and ignores the rest,
/// so one struct covers all of them without a union the ABI would have to version.
typedef enum SturdyShape {
    /// Uses `size`.
    STURDY_SHAPE_CUBE = 0,
    /// Uses `extents_x`, `extents_y`, `extents_z`.
    STURDY_SHAPE_BOX = 1,
    /// Uses `radius`, `rings`, `segments`.
    STURDY_SHAPE_UV_SPHERE = 2,
    /// Uses `radius`, `subdivisions`.
    STURDY_SHAPE_ICO_SPHERE = 3,
    /// Uses `width`, `depth`, `width_segments`, `depth_segments`.
    STURDY_SHAPE_PLANE = 4,
    /// Uses `radius`, `height`, `radial_segments`, `capped`.
    STURDY_SHAPE_CYLINDER = 5,
    /// Uses `radius`, `height`, `radial_segments`, `capped`.
    STURDY_SHAPE_CONE = 6,
    /// Uses `major_radius`, `minor_radius`, `major_segments`, `minor_segments`.
    STURDY_SHAPE_TORUS = 7,
    /// Uses `size`.
    STURDY_SHAPE_TETRAHEDRON = 8,
    STURDY_SHAPE_FORCE_U32 = 0x7fffffff
} SturdyShape;

/// Dimensions for a built-in shape. Only the fields listed for the chosen shape are read.
///
/// Initialize with `sturdy_render_shape_params_init`, which fills the same defaults the engine's
/// C++ primitives use, then override what you care about.
typedef struct SturdyShapeParams {
    /// Set to `sizeof(SturdyShapeParams)`.
    uint32_t struct_size;
    uint32_t reserved;

    float size;
    float radius;
    float height;
    float width;
    float depth;
    float major_radius;
    float minor_radius;
    float extents_x;
    float extents_y;
    float extents_z;

    uint32_t rings;
    uint32_t segments;
    uint32_t subdivisions;
    uint32_t radial_segments;
    uint32_t width_segments;
    uint32_t depth_segments;
    uint32_t major_segments;
    uint32_t minor_segments;

    /// Whether cylinders and cones get end caps.
    SturdyBool capped;
    uint8_t reserved_tail[3];
} SturdyShapeParams;

/// One vertex of a custom mesh. Matches the engine's own vertex layout field for field.
typedef struct SturdyVertex {
    float position[3];
    float normal[3];
    float uv[2];
    float color[4];
    /// Tangent, with handedness in `w`.
    float tangent[4];
} SturdyVertex;

/// Fills `params` with the engine's default shape dimensions.
///
/// @param params Destination. Must not be null.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_render_shape_params_init(SturdyShapeParams *params);

/// Loads a shader from a Slang source file.
///
/// A model needs a shader, and the engine's standard one is `"Shaders/gbuffer_geometry.slang"` with
/// a depth-only entry point of `"depthOnlyMain"` — that pairing is what the deferred renderer
/// expects, so pass it unless you have written your own.
///
/// @param source Path to the shader source, relative to the working directory unless absolute.
/// @param depth_only_entry_point Depth-only fragment entry point, or null for none.
/// @param out_shader Receives the shader asset.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_render_load_shader(SturdyEngine engine,
                                                                  const char *source,
                                                                  const char *depth_only_entry_point,
                                                                  SturdyAsset *out_shader);

/// Creates a renderable model from a built-in shape.
///
/// @param shape Which shape to generate.
/// @param params Dimensions, previously initialized by `sturdy_render_shape_params_init`.
/// @param shader Shader the model draws with.
/// @param label Debug label, or null. Surfaced in graphics debuggers and engine logs.
/// @param out_model Receives the model asset.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_render_create_shape_model(SturdyEngine engine,
                                                                         SturdyShape shape,
                                                                         const SturdyShapeParams *params,
                                                                         SturdyAsset shader,
                                                                         const char *label,
                                                                         SturdyAsset *out_model);

/// Creates a renderable model from your own geometry.
///
/// @param vertices Vertex array. Must not be null.
/// @param vertex_count Number of vertices.
/// @param indices Triangle indices, three per triangle. Every index must be less than
///        `vertex_count`; this is checked, because an out-of-range index would otherwise read past
///        the vertex buffer on the GPU.
/// @param index_count Number of indices. Must be a multiple of three.
/// @param shader Shader the model draws with.
/// @param label Debug label, or null.
/// @param out_model Receives the model asset.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_render_create_mesh_model(SturdyEngine engine,
                                                                        const SturdyVertex *vertices,
                                                                        uint32_t vertex_count,
                                                                        const uint32_t *indices,
                                                                        uint32_t index_count,
                                                                        SturdyAsset shader,
                                                                        const char *label,
                                                                        SturdyAsset *out_model);

/// Sets a scalar material parameter on one of a model's primitives.
///
/// @param primitive Which primitive to affect; 0 for a single-shape model.
/// @param name Parameter name as the shader declares it.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_render_set_model_float(SturdyEngine engine,
                                                                      SturdyAsset model,
                                                                      uint32_t primitive,
                                                                      const char *name,
                                                                      float value);

/// Sets a four-component material parameter on one of a model's primitives.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_render_set_model_vec4(SturdyEngine engine,
                                                                     SturdyAsset model,
                                                                     uint32_t primitive,
                                                                     const char *name,
                                                                     float x,
                                                                     float y,
                                                                     float z,
                                                                     float w);

/// Binds a texture to a named slot on one of a model's primitives.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_render_set_model_texture(SturdyEngine engine,
                                                                        SturdyAsset model,
                                                                        uint32_t primitive,
                                                                        const char *slot,
                                                                        SturdyAsset texture);

/// Loads a texture from an encoded image file (PNG, JPEG, and the rest the engine decodes).
///
/// @param source Path to the image file.
/// @param srgb Nonzero to treat the contents as sRGB, which is right for color maps and wrong for
///        normal and roughness maps.
/// @param out_texture Receives the texture asset.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_render_load_texture(SturdyEngine engine,
                                                                   const char *source,
                                                                   SturdyBool srgb,
                                                                   SturdyAsset *out_texture);

/// Decodes a texture from an in-memory encoded image (PNG, JPEG, and the rest the engine decodes)
/// — the same decoder `sturdy_render_load_texture` uses, without requiring the bytes to already be
/// a file on disk. For an image downloaded, generated, or packaged some other way.
///
/// @param encoded_bytes Encoded image bytes (a whole PNG/JPEG file's contents, not raw pixels).
/// @param encoded_size Length of `encoded_bytes`, in bytes. Must be nonzero.
/// @param srgb Nonzero to treat the contents as sRGB, which is right for color maps and wrong for
///        normal and roughness maps.
/// @param out_texture Receives the texture asset.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_render_load_texture_from_memory(
    SturdyEngine engine,
    const uint8_t *encoded_bytes,
    size_t encoded_size,
    SturdyBool srgb,
    SturdyAsset *out_texture);

/// Describes a texture built directly from raw pixels, for `sturdy_render_create_texture`.
///
/// Named distinctly from the RHI-level `SturdyTextureDesc` (see "RHI resources" below) even
/// though both describe "a texture to create": that one configures a raw GPU resource
/// (`SturdyFormat`, mip levels, usage flags, no pixel data), while this one is the
/// asset-manager-level counterpart to `sturdy_render_load_texture` — pixels in, a `SturdyAsset`
/// usable with `sturdy_render_set_model_texture` out.
typedef struct SturdyRenderTextureDesc {
    /// Set to `sizeof(SturdyRenderTextureDesc)` by `sturdy_render_texture_desc_init`.
    uint32_t struct_size;
    /// Capped well below any real GPU's maximum, only to keep `width * height * 4` from
    /// overflowing while validating this struct — the real limit is
    /// `SturdyDeviceLimits::max_texture_dimension_2d`.
    uint32_t width;
    uint32_t height;
    SturdyBool srgb;
    SturdyBool allow_compression;
    SturdyBool generate_mipmaps;
    uint8_t reserved;
    /// RGBA8 pixel data, `width * height * 4` bytes, row-major and tightly packed (no row
    /// padding). Copied before this call returns; the pointer need not outlive it.
    const uint8_t *rgba8;
} SturdyRenderTextureDesc;

/// Fills `desc` with engine defaults (linear color space, mipmaps and compression both on) and the
/// correct `struct_size`. `width`, `height`, and `rgba8` are left for the caller to set.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_render_texture_desc_init(SturdyRenderTextureDesc *desc);

/// Creates a texture asset directly from raw RGBA8 pixels — for a procedurally generated texture,
/// as opposed to `sturdy_render_load_texture`/`sturdy_render_load_texture_from_memory`, which
/// decode an encoded image format.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_render_create_texture(SturdyEngine engine,
                                                                     const SturdyRenderTextureDesc *desc,
                                                                     SturdyAsset *out_texture);

/// Reports how much geometry a model asset holds.
///
/// @param out_primitives Receives the primitive count. May be null.
/// @param out_vertices Receives the total vertex count. May be null.
/// @param out_triangles Receives the total triangle count. May be null.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_render_model_info(SturdyEngine engine,
                                                                 SturdyAsset model,
                                                                 uint32_t *out_primitives,
                                                                 uint32_t *out_vertices,
                                                                 uint32_t *out_triangles);

/// Unloads an asset — a model, shader, or texture previously created by `sturdy_render_load_shader`,
/// `sturdy_render_create_shape_model`, `sturdy_render_create_mesh_model`, or
/// `sturdy_render_load_texture`. This is the only way to release one; without it, every asset a
/// long-running caller creates accumulates for the life of the engine.
///
/// Unloading does not check whether an entity's `sturdy_render_set_model` still points at it —
/// despawn or reassign every such entity first, or its next draw reads a destroyed asset.
///
/// @return `STURDY_ERROR_BUSY` when `asset` is a shader or texture a loaded model still depends
///         on; unload that model first. `STURDY_ERROR_INVALID_HANDLE` when `asset` does not name a
///         live asset.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_render_unload_asset(SturdyEngine engine, SturdyAsset asset);

// ---------------------------------------------------------------------------------------------
// Rendering: scene composition
// ---------------------------------------------------------------------------------------------

/// Creates an entity ready to be rendered, carrying an identity transform.
///
/// The natural way to start a renderable: an entity must be spawned with at least one component,
/// and the engine's own components register themselves lazily the first time something uses them —
/// so looking `sturdy.engine.world_transform` up by name before anything has touched it reports
/// `STURDY_ERROR_NOT_AVAILABLE`. This registers it and spawns in one step.
///
/// Follow with `sturdy_render_set_transform` to place it and `sturdy_render_set_model` or one of
/// the light setters to give it something to contribute.
///
/// @param out_entity Receives the new entity.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_render_spawn(SturdyEngine engine,
                                                            SturdyEntity *out_entity);

/// Gives an entity a world transform.
///
/// Rendering is driven from the ECS: an entity with a transform and a model is drawn, an entity
/// with a transform and a light lights the scene. These helpers write the engine's own components
/// rather than making you reproduce their memory layout — which you could do through
/// `sturdy_ecs_add_component`, but only by hard-coding a layout that is free to change.
///
/// Replaces any transform the entity already has.
///
/// @param matrix Column-major 4x4 model matrix, 16 floats. Must not be null.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_render_set_transform(SturdyEngine engine,
                                                                    SturdyEntity entity,
                                                                    const float *matrix);

/// Reads back an entity's world transform.
///
/// @param out_matrix Receives 16 floats, column-major. Must not be null.
/// Orients a light entity so it shines along `(x, y, z)`.
///
/// Writes the entity's `WorldTransform` rotation, leaving no translation. Lights are the only
/// renderable whose transform is read as a direction rather than a placement, and the axis it is
/// taken from is an engine-internal convention, so this exists rather than asking a caller to
/// construct the matrix. Use `sturdy_render_set_transform` when a light also needs a position.
///
/// @param engine Engine handle supplied to a game-logic callback.
/// @param entity Entity carrying a light component.
/// @param x Direction x component, in world space, pointing the way light travels.
/// @param y Direction y component.
/// @param z Direction z component.
///
/// @return `STURDY_OK`; `STURDY_ERROR_INVALID_ARGUMENT` when the direction is not finite or has
///         zero length; a handle or entity error otherwise.
/// @note This function does not throw exceptions.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_render_set_light_direction(SturdyEngine engine,
                                                                         SturdyEntity entity,
                                                                         float x,
                                                                         float y,
                                                                         float z);

STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_render_get_transform(SturdyEngine engine,
                                                                    SturdyEntity entity,
                                                                    float *out_matrix);

/// Makes an entity draw a model.
///
/// The entity also needs a transform to be drawn. Replaces any model the entity already has.
///
/// @param model Model asset to draw.
/// @param visible Nonzero to draw it. A hidden entity keeps its components and costs nothing to
///        show again, which is cheaper than destroying and respawning it.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_render_set_model(SturdyEngine engine,
                                                                SturdyEntity entity,
                                                                SturdyAsset model,
                                                                SturdyBool visible);

/// Makes an entity a directional light — the sun.
///
/// Direction comes from the entity's transform, so it needs one. Replaces any directional light the
/// entity already has.
///
/// @param radiance Linear RGB radiance, three floats. Values well above 1 are normal for a sun.
/// @param angular_radius_degrees Apparent size, which is what softens shadow edges. The real sun is
///        about 0.27.
/// @param casts_shadows Nonzero to render shadow maps for this light.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_render_set_directional_light(SturdyEngine engine,
                                                                            SturdyEntity entity,
                                                                            const float *radiance,
                                                                            float angular_radius_degrees,
                                                                            SturdyBool casts_shadows);

/// Makes an entity a point light. Position comes from its transform.
///
/// @param radiance Linear RGB radiance, three floats.
/// @param range Distance beyond which the light contributes nothing.
/// @param source_radius Emitter radius, which softens shadows and highlights.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_render_set_point_light(SturdyEngine engine,
                                                                      SturdyEntity entity,
                                                                      const float *radiance,
                                                                      float range,
                                                                      float source_radius,
                                                                      SturdyBool casts_shadows);

/// Makes an entity a spot light. Position and direction come from its transform.
///
/// @param radiance Linear RGB radiance, three floats.
/// @param range Distance beyond which the light contributes nothing.
/// @param inner_cone_degrees Half-angle of the fully lit cone.
/// @param outer_cone_degrees Half-angle at which the light has fallen off entirely. Must be at
///        least `inner_cone_degrees`.
/// @param source_radius Emitter radius.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_render_set_spot_light(SturdyEngine engine,
                                                                     SturdyEntity entity,
                                                                     const float *radiance,
                                                                     float range,
                                                                     float inner_cone_degrees,
                                                                     float outer_cone_degrees,
                                                                     float source_radius,
                                                                     SturdyBool casts_shadows);

// ---------------------------------------------------------------------------------------------
// glTF import
// ---------------------------------------------------------------------------------------------

/// An imported glTF scene: its models, the node instances that place them, and its lights.
///
/// Unlike `SturdyEngine` and `SturdyFrame`, this handle is **owned, not borrowed**. It stays valid
/// until you pass it to `sturdy_gltf_release`, which is the one thing on this ABI you must
/// explicitly free. Releasing it does not destroy the models it produced — those belong to the
/// engine's asset manager and outlive the scene, which is what lets you keep spawning them.
typedef struct SturdyGltfScene {
    uint64_t token;
} SturdyGltfScene;

/// What kind of light a glTF file declared.
typedef enum SturdyGltfLightKind {
    STURDY_GLTF_LIGHT_DIRECTIONAL = 0,
    STURDY_GLTF_LIGHT_POINT = 1,
    STURDY_GLTF_LIGHT_SPOT = 2,
    STURDY_GLTF_LIGHT_FORCE_U32 = 0x7fffffff
} SturdyGltfLightKind;

/// One placement of a model within an imported scene.
///
/// A glTF file can reference the same mesh from many nodes, so several instances may carry the same
/// `model` with different transforms. Spawning one entity per instance is what reproduces the
/// scene as authored.
typedef struct SturdyGltfInstance {
    /// Set by the engine to `sizeof(SturdyGltfInstance)` as this build sees it.
    uint32_t struct_size;
    uint32_t reserved;
    /// The model this node draws. May be invalid (all-zero) for a node that carries no mesh.
    SturdyAsset model;
    /// Column-major 4x4 world transform, with the node's ancestors already applied.
    float world_transform[16];
} SturdyGltfInstance;

/// One light declared by an imported scene.
typedef struct SturdyGltfLight {
    /// Set by the engine to `sizeof(SturdyGltfLight)` as this build sees it.
    uint32_t struct_size;
    SturdyGltfLightKind kind;
    /// Linear RGB radiance.
    float radiance[3];
    /// Falloff distance. Meaningless for a directional light.
    float range;
    /// Spot cone half-angles in degrees. Meaningless for other kinds.
    float inner_cone_degrees;
    float outer_cone_degrees;
    uint32_t reserved;
    /// Column-major 4x4 world transform, giving position and direction.
    float world_transform[16];
} SturdyGltfLight;

/// Imports a glTF or GLB file, creating a model asset for every mesh it contains.
///
/// Importing does not put anything in the world — it produces assets and a description of how the
/// file arranged them. Call `sturdy_gltf_spawn_all` to reproduce that arrangement, or walk the
/// instances yourself if you want to filter or re-place them.
///
/// @param source Path to a `.gltf` or `.glb` file. A `.gltf` referencing external buffers and
///        images resolves them relative to its own directory, so move the whole folder together.
/// @param shader Shader every imported model draws with. Load one with
///        `sturdy_render_load_shader`.
/// @param out_scene Receives the scene handle. Release it with `sturdy_gltf_release`.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_gltf_import(SturdyEngine engine,
                                                           const char *source,
                                                           SturdyAsset shader,
                                                           SturdyGltfScene *out_scene);

/// Releases an imported scene.
///
/// Frees the instance and light lists this ABI is holding. The model assets survive — they belong
/// to the asset manager — so anything already spawned keeps rendering.
///
/// Releasing twice reports `STURDY_ERROR_HANDLE_EXPIRED` rather than corrupting anything, since
/// scene tokens are never reused.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_gltf_release(SturdyGltfScene scene);

/// Returns how many distinct models the import produced.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_gltf_model_count(SturdyGltfScene scene,
                                                                uint32_t *out_count);

/// Reads the model asset at `index`.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_gltf_model_at(SturdyGltfScene scene,
                                                             uint32_t index,
                                                             SturdyAsset *out_model);

/// Returns how many node instances the scene places.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_gltf_instance_count(SturdyGltfScene scene,
                                                                   uint32_t *out_count);

/// Reads the node instance at `index`.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_gltf_instance_at(SturdyGltfScene scene,
                                                                uint32_t index,
                                                                SturdyGltfInstance *out_instance);

/// Reads the name of the node instance at `index`. See the string-output convention above.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_gltf_instance_name(SturdyGltfScene scene,
                                                                  uint32_t index,
                                                                  char *buffer,
                                                                  size_t capacity,
                                                                  size_t *out_length);

/// Returns how many lights the scene declares.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_gltf_light_count(SturdyGltfScene scene,
                                                                uint32_t *out_count);

/// Reads the light at `index`.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_gltf_light_at(SturdyGltfScene scene,
                                                             uint32_t index,
                                                             SturdyGltfLight *out_light);

/// Reads the name of the light at `index`. See the string-output convention above.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_gltf_light_name(SturdyGltfScene scene,
                                                               uint32_t index,
                                                               char *buffer,
                                                               size_t capacity,
                                                               size_t *out_length);

/// Spawns an entity for every instance and light in the scene, reproducing it as authored.
///
/// The convenience path: import, spawn, release. Instances with no model are skipped, since an
/// entity that draws nothing and lights nothing would only cost iteration.
///
/// @param out_spawned Receives how many entities were created. May be null.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_gltf_spawn_all(SturdyEngine engine,
                                                              SturdyGltfScene scene,
                                                              uint32_t *out_spawned);

// ---------------------------------------------------------------------------------------------
// Audio
// ---------------------------------------------------------------------------------------------
//
// Mixing, spatialization (2D, 3D, any speaker layout up to 32 channels), streamed sources (voice chat, video soundtracks),
// microphones, custom sinks and effects. Sounds, voices, streams, sinks and captures are owned handles: they outlive the
// callback that made them and live until their `_release`/`_stop` call. Release every audio handle before the engine shuts
// down. Handles of voices that finished are inert, not invalid.

typedef struct SturdySound { uint64_t token; } SturdySound;
typedef struct SturdyVoice { uint64_t token; } SturdyVoice;
typedef struct SturdyAudioStream { uint64_t token; } SturdyAudioStream;
typedef struct SturdyAudioSink { uint64_t token; } SturdyAudioSink;
typedef struct SturdyAudioCapture { uint64_t token; } SturdyAudioCapture;

typedef enum SturdyAudioLayout {
    STURDY_AUDIO_LAYOUT_STEREO = 0,
    STURDY_AUDIO_LAYOUT_MONO = 1,
    STURDY_AUDIO_LAYOUT_QUAD = 2,
    STURDY_AUDIO_LAYOUT_5_1 = 3,
    STURDY_AUDIO_LAYOUT_7_1 = 4,
    STURDY_AUDIO_LAYOUT_7_1_4 = 5,
    STURDY_AUDIO_LAYOUT_9_1_6 = 6,
    STURDY_AUDIO_LAYOUT_22_2 = 7,
    /// Whatever the conventional layout is for `channel_count` speakers (3, 5, 7, 9, 11 ... any count up to 32).
    STURDY_AUDIO_LAYOUT_CHANNEL_COUNT = 8,
    /// Headphones: a binaural stereo output rendered through an HRTF (the built-in spherical-head model, or a measured SOFA set from
    /// `SturdyAudioSystemOptions::hrtf_path`). Only for audio systems (`sturdy_audio_system_create`).
    STURDY_AUDIO_LAYOUT_BINAURAL = 9,
    STURDY_AUDIO_LAYOUT_FORCE_32_BIT = 0x7fffffff
} SturdyAudioLayout;

typedef struct SturdyAudioConfig {
    /// Set to `sizeof(SturdyAudioConfig)`.
    uint32_t struct_size;
    /// 0 selects 48000; up to 384000 for ultra-high-fidelity streams (a stream at the engine's rate passes through unchanged; at
    /// another rate it is resampled with a 16-tap windowed sinc). The mix block scales with the rate to stay near 5 ms.
    uint32_t sample_rate;
    SturdyAudioLayout layout;
    /// Used with `STURDY_AUDIO_LAYOUT_CHANNEL_COUNT`.
    uint32_t channel_count;
    /// 0 selects the defaults (8192 voices, 4096 audible at once, helper threads chosen by the engine).
    uint32_t max_voices;
    uint32_t max_physical_voices;
    uint32_t mix_threads;
    /// Open the default playback device. False mixes silently (headless tools, tests, or when a custom sink takes the output).
    SturdyBool open_device;
} SturdyAudioConfig;

/// Turns audio on (replacing any previous setup). Returns `STURDY_ERROR_NOT_AVAILABLE` when the playback device would not open;
/// the mixer is then running silently anyway, so sinks, streams and offline use keep working.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_enable(SturdyEngine engine, const SturdyAudioConfig *config);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_disable(SturdyEngine engine);

/// A standalone audio system: the same backend as the engine's (the mixer, devices, sounds, voices, buses, effects, graphs, acoustics, physical
/// reverbs, recorders and network), with no engine, window or ECS behind it, for audio tools, servers, voice-chat clients and anything that wants
/// the audio stack alone. It is returned as an audio-only `SturdyEngine` handle: every `sturdy_audio_*`, `sturdy_sound_*`, `sturdy_voice_*`
/// and acoustics function accepts it exactly as it accepts the engine's; the functions that need entities (`sturdy_audio_source_attach`,
/// `sturdy_audio_listener_attach`) refuse it. Drive it once per frame with `sturdy_audio_system_update`.
typedef struct SturdyAudioSystemOptions {
    /// Set to `sizeof(SturdyAudioSystemOptions)`.
    uint32_t struct_size;
    /// Sample rate, voice limits, mix threads and `open_device` (false renders silently: pull the output yourself with `sturdy_audio_system_pull`).
    /// Its layout is the layout of the first output when `output_count` is 0.
    SturdyAudioConfig config;
    /// Frames per mix block; 0 picks about 5 ms for the rate.
    uint32_t block_frames;
    /// 0 or 1: one output with `config.layout`. More: one output each, described by the arrays below (each `output_count` long).
    uint32_t output_count;
    const SturdyAudioLayout *output_layouts;
    /// Channel counts for outputs whose layout is `STURDY_AUDIO_LAYOUT_CHANNEL_COUNT` (may be null otherwise).
    const uint32_t *output_channel_counts;
    /// The playback device of each output by name (null entries or a null array: the default device).
    const char *const *device_names;
    /// A SOFA file of measured head-related impulse responses for the binaural outputs (null: the built-in head model).
    const char *hrtf_path;
} SturdyAudioSystemOptions;

/// Fills `options` with the defaults: one stereo output on the default device at 48 kHz.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_system_options_init(SturdyAudioSystemOptions *options);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_system_create(const SturdyAudioSystemOptions *options, SturdyEngine *out_system);
/// Stops the devices and frees the system (every handle made from it expires).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_system_release(SturdyEngine system);
/// One frame: sets the listener (`position[3]`, `rotation[4]` as a unit quaternion x y z w, both may be null for the origin and no rotation), hands the
/// spatial voices to the acoustics provider, advances the physical reverbs, collects finished voices and runs callbacks. `delta_seconds` is the time
/// since the last call. Call it regularly (every frame, or at least every 50 ms).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_system_update(SturdyEngine system, float delta_seconds, const float *position, const float *rotation);
/// Renders `frames` frames of an output into `out` (`capacity` floats, `frames * channels` needed): for systems with no device. Fails when a device
/// is pulling the output.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_system_pull(SturdyEngine system, uint32_t output, float *out, uint32_t capacity, uint32_t frames);

/// Makes `entity` the listener (the highest `priority` wins when several exist). The entity needs a world transform.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_listener_attach(SturdyEngine engine, SturdyEntity entity, float priority);

typedef struct SturdyAudioStats {
    uint32_t voices;
    uint32_t audible;
    uint32_t virtualized;
    float master_peak;
} SturdyAudioStats;
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_stats(SturdyEngine engine, SturdyAudioStats *out_stats);

/// Decodes a file (any supported codec; cached by path) without playing it.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_sound_load(SturdyEngine engine, const char *path, SturdySound *out_sound);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_sound_release(SturdySound sound);

typedef struct SturdyPlayOptions {
    /// Set to `sizeof(SturdyPlayOptions)`.
    uint32_t struct_size;
    /// 0 is treated as 1.
    float volume;
    /// 0 is treated as 1; 2 is an octave up.
    float pitch;
    /// False plays un-positioned (UI, music).
    SturdyBool spatial;
    SturdyBool loop;
    /// World position when `spatial`.
    float position[3];
    /// Seconds to wait before starting.
    float delay_seconds;
    float fade_in_seconds;
} SturdyPlayOptions;

/// Plays a loaded sound. `out_voice` may be null for fire-and-forget; a returned voice must still be released.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_sound_play(SturdyEngine engine, SturdySound sound, const SturdyPlayOptions *options, SturdyVoice *out_voice);
/// Streams a long file (music, ambience) from a decode thread instead of loading it whole.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_stream_file(SturdyEngine engine, const char *path, const SturdyPlayOptions *options, SturdyVoice *out_voice);

STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_voice_release(SturdyVoice voice);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_voice_set_volume(SturdyVoice voice, float volume);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_voice_fade_volume(SturdyVoice voice, float target, float seconds);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_voice_set_pitch(SturdyVoice voice, float pitch);
/// Moves a spatial voice; `velocity` (may be null) feeds Doppler shift.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_voice_set_position(SturdyVoice voice, const float position[3], const float *velocity);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_voice_stop(SturdyVoice voice, float fade_seconds);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_voice_pause(SturdyVoice voice);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_voice_resume(SturdyVoice voice);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_voice_seek(SturdyVoice voice, double seconds);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_voice_state(SturdyVoice voice, SturdyBool *out_playing, SturdyBool *out_finished, double *out_position_seconds);

/// How a sound attached to an entity is anchored.
typedef enum SturdyAudioAttachment {
    /// Fixed at `offset`, read as a world position.
    STURDY_AUDIO_ATTACH_WORLD = 0,
    /// Follows the entity's transform plus `offset` in its local space (parenting to a moving object).
    STURDY_AUDIO_ATTACH_ENTITY = 1,
    /// Stays at `offset` from the listener's head.
    STURDY_AUDIO_ATTACH_LISTENER = 2,
    STURDY_AUDIO_ATTACH_FORCE_32_BIT = 0x7fffffff
} SturdyAudioAttachment;

/// Gives an entity a sound source that follows it (the engine's audio systems keep it positioned).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_source_attach(SturdyEngine engine, SturdyEntity entity, SturdySound sound,
                                                                   SturdyAudioAttachment attachment, const float offset[3],
                                                                   const SturdyPlayOptions *options);

/// A source you feed yourself: voice chat, a video soundtrack, procedural audio. Interleaved float frames in, any channel count
/// up to 256; sample-rate differences and clock drift are corrected on playback.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_stream_create(SturdyEngine engine, uint32_t channels, uint32_t sample_rate,
                                                                   float buffer_seconds, SturdyAudioStream *out_stream);
/// Appends frames; `out_accepted` (may be null) receives how many fit.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_stream_push(SturdyAudioStream stream, const float *interleaved, uint32_t frames, uint32_t *out_accepted);
/// Marks the end of the stream; the voice finishes when it has drained.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_stream_close(SturdyAudioStream stream);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_stream_buffered_seconds(SturdyAudioStream stream, double *out_seconds);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_stream_play(SturdyEngine engine, SturdyAudioStream stream, const SturdyPlayOptions *options, SturdyVoice *out_voice);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_stream_release(SturdyAudioStream stream);

/// What the channels of a stream are. A stream is a stream: a voice call, a music service and a decoder all create one the same
/// way. The engine mixes it onto whatever the output is (mono, stereo, 5.1, 7.1, headphones, spatial) by these roles.
typedef enum SturdyAudioStreamLayout {
    /// The conventional layout for the channel count (1 mono, 2 stereo, 4 quad, 6 5.1, 8 7.1); anything else is discrete.
    STURDY_AUDIO_STREAM_LAYOUT_AUTO = 0,
    /// Independent signals: channel i goes to speaker i and nothing is folded or panned between them.
    STURDY_AUDIO_STREAM_LAYOUT_DISCRETE = 1,
    STURDY_AUDIO_STREAM_LAYOUT_MONO = 2,
    STURDY_AUDIO_STREAM_LAYOUT_STEREO = 3,
    STURDY_AUDIO_STREAM_LAYOUT_QUAD = 4,
    STURDY_AUDIO_STREAM_LAYOUT_SURROUND_5_1 = 5,
    STURDY_AUDIO_STREAM_LAYOUT_SURROUND_7_1 = 6,
    STURDY_AUDIO_STREAM_LAYOUT_FORCE_32_BIT = 0x7fffffff
} SturdyAudioStreamLayout;

/// How a stream is created and buffered (`sturdy_audio_stream_create_ex`).
typedef struct SturdyAudioStreamOptions {
    uint32_t struct_size;
    /// 1..256.
    uint32_t channels;
    /// The rate of the frames you push; the engine resamples to its own.
    uint32_t sample_rate;
    /// Capacity of the ring between your thread and the mixer (clamped to at least 0.1 s).
    float buffer_seconds;
    /// Audio collected before playback starts, and the level the clock-drift control steers to. 0 starts at once; ~0.04 is
    /// typical for network audio. After an underrun the stream waits for this much again instead of stuttering.
    float prefill_seconds;
    /// If the backlog ever exceeds this the oldest audio is dropped to get back to `prefill_seconds`, so a stalled consumer
    /// never turns into seconds of latency. 0 never drops.
    float max_latency_seconds;
    /// Nudge the playback rate by up to 0.2% to absorb the difference between your clock and the output's.
    SturdyBool adaptive_rate;
    SturdyAudioStreamLayout layout;
} SturdyAudioStreamOptions;

/// `sturdy_audio_stream_create` with prefill, latency cap, drift control and an explicit channel layout.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_stream_create_ex(SturdyEngine engine, const SturdyAudioStreamOptions *options,
                                                                      SturdyAudioStream *out_stream);

/// Health of a stream, for diagnostics and adaptive bitrate decisions.
typedef struct SturdyAudioStreamStats {
    uint32_t struct_size;
    /// Audio waiting to be played, in seconds of the pushed rate.
    double buffered_seconds;
    /// Times the mixer found too little data and played silence.
    uint64_t underruns;
    /// Frames discarded to stay under `max_latency_seconds`.
    uint64_t dropped_frames;
    /// Frames `push` could not store because the ring was full.
    uint64_t overflowed_frames;
    /// Current clock-drift correction (a fraction; 0.001 plays 0.1% faster).
    double rate_adjustment;
} SturdyAudioStreamStats;

STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_stream_stats(SturdyAudioStream stream, SturdyAudioStreamStats *out_stats);

/// A mix bus: voices sent to it share its volume, mute, effects and meter, and it feeds its parent (ultimately its output's
/// master). Typical use: one bus per call participant, one for music, one for effects. Buses live as long as the engine.
typedef struct SturdyAudioBus { uint32_t id; } SturdyAudioBus;

/// The master bus of `output` (0 is the primary output).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_bus_master(SturdyEngine engine, uint32_t output, SturdyAudioBus *out_bus);
/// Creates a bus on `output` feeding `parent` (null: the output's master). `volume` 1 is unity.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_bus_create(SturdyEngine engine, uint32_t output, const char *name, const SturdyAudioBus *parent,
                                                                float volume, SturdyAudioBus *out_bus);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_bus_set_volume(SturdyEngine engine, SturdyAudioBus bus, float volume);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_bus_set_muted(SturdyEngine engine, SturdyAudioBus bus, SturdyBool muted);
/// Peak and RMS of the last mixed block of a bus (for level meters).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_bus_levels(SturdyEngine engine, SturdyAudioBus bus, float *out_peak, float *out_rms);
/// `sturdy_audio_stream_play` into `bus` instead of the primary master.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_stream_play_on_bus(SturdyEngine engine, SturdyAudioStream stream, SturdyAudioBus bus,
                                                                        const SturdyPlayOptions *options, SturdyVoice *out_voice);
/// `sturdy_sound_play` into `bus`.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_sound_play_on_bus(SturdyEngine engine, SturdySound sound, SturdyAudioBus bus,
                                                                 const SturdyPlayOptions *options, SturdyVoice *out_voice);

/// `sturdy_audio_stream_push` for 16-bit PCM (what most codecs and capture APIs produce); converted to float on the way in.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_stream_push_i16(SturdyAudioStream stream, const int16_t *interleaved, uint32_t frames,
                                                                     uint32_t *out_accepted);

/// Opens a microphone or audio interface at any channel count it offers. `device_name` null or empty selects the default input.
/// The capture is playable and readable through the stream it exposes.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_capture_start(const char *device_name, uint32_t sample_rate, uint32_t channels,
                                                                   SturdyAudioCapture *out_capture);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_capture_info(SturdyAudioCapture capture, uint32_t *out_channels, uint32_t *out_sample_rate);
/// Highest absolute sample of a channel since the last call (for level meters).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_capture_peak(SturdyAudioCapture capture, uint32_t channel, float *out_peak);
/// Reads up to `frames` interleaved float frames the microphone has captured since the last read (the first call starts a private
/// copy of the stream, so playing the capture and reading it do not take audio from one another). `out_frames` receives how many
/// were written; call it from one thread, at least as often as the device fills its buffer, to encode or send what was captured.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_capture_read(SturdyAudioCapture capture, float *out, uint32_t frames, uint32_t *out_frames);
/// Plays the capture through the engine (voice chat monitoring, effects chains).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_capture_play(SturdyEngine engine, SturdyAudioCapture capture, const SturdyPlayOptions *options, SturdyVoice *out_voice);
/// Closes the device. Voices playing the capture end.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_capture_stop(SturdyAudioCapture capture);

/// Receives mixed audio from a custom sink. Runs on a thread of the engine's, never the audio thread; `interleaved` holds
/// `frames * channels` floats and is only valid during the call.
typedef void(STURDY_ABI_CALL *SturdyAudioSinkCallback)(void *user_data, const float *interleaved, uint32_t frames, uint32_t channels, uint32_t sample_rate);

/// Sends one engine output to `callback`. Output 0 is the primary output: the sink then drives the mix itself (real-time, or as
/// fast as possible when `realtime` is false), so combine it with `open_device = false`.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_sink_start(SturdyEngine engine, uint32_t output, SturdyAudioSinkCallback callback, void *user_data,
                                                                uint32_t block_frames, SturdyBool realtime, SturdyAudioSink *out_sink);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_sink_stop(SturdyAudioSink sink);

/// Appends an effect to the master bus by catalog name ("filter", "equalizer", "noise_reduction", "compressor", "limiter", ...;
/// see `sturdy_audio_effect_name`) with named parameters (`count` pairs of `names[i]`/`values[i]`).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_master_effect_add(SturdyEngine engine, const char *kind, const char *const *names, const float *values, uint32_t count);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_effect_count(uint32_t *out_count);
/// Reads the catalog name of effect `index`. See the string-output convention above.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_effect_name(uint32_t index, char *buffer, size_t capacity, size_t *out_length);

// ---- introspection: everything the engine knows about its parts, as JSON -------------------------------------------------------------
//
// Every source, effect, bus, voice, output and the engine itself can describe its state; these return it as one JSON document each
// (string-output convention: pass a buffer, or null/0 to learn the length in `out_length`). The field names are stable, snake_case,
// and numbers are numbers. Values the mixer changes by itself (a voice's position in its sound, a compressor's gain reduction) are the
// last ones it published, at most one block old, so these never wait for or disturb the audio thread.

typedef enum SturdyAudioInfoKind {
    /// The engine: format, limits, live counters, every output and every bus. `id` is ignored.
    STURDY_AUDIO_INFO_ENGINE = 0,
    /// One output (`id`): its speakers by role, kind, device and levels.
    STURDY_AUDIO_INFO_OUTPUT = 1,
    /// One bus (`id`): volume, mute, levels, children, and its effect chain with every parameter, latency and meters.
    STURDY_AUDIO_INFO_BUS = 2,
    /// One voice (`id` is its engine voice id, as listed by `STURDY_AUDIO_LIST_VOICES`): state, placement, distance model, what the
    /// mixer is doing with it (gain, distance, direction, occlusion), its source and its per-voice effects.
    STURDY_AUDIO_INFO_VOICE = 3,
    STURDY_AUDIO_INFO_FORCE_32_BIT = 0x7fffffff
} SturdyAudioInfoKind;

STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_describe_json(SturdyEngine engine, SturdyAudioInfoKind kind, uint32_t id, char *buffer,
                                                                   size_t capacity, size_t *out_length);

typedef enum SturdyAudioListKind {
    /// A JSON array of bus ids (masters first).
    STURDY_AUDIO_LIST_BUSES = 0,
    /// A JSON array of the ids of the voices that can be described.
    STURDY_AUDIO_LIST_VOICES = 1,
    STURDY_AUDIO_LIST_FORCE_32_BIT = 0x7fffffff
} SturdyAudioListKind;

STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_list_json(SturdyEngine engine, SturdyAudioListKind kind, char *buffer, size_t capacity,
                                                               size_t *out_length);

/// A voice by its handle (what `sturdy_sound_play` and friends returned).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_voice_describe_json(SturdyEngine engine, SturdyVoice voice, char *buffer, size_t capacity,
                                                                   size_t *out_length);
/// A stream you push into: format, layout, rates, backlog, underruns, dropped and overflowed frames, drift correction, prefill.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_stream_describe_json(SturdyAudioStream stream, char *buffer, size_t capacity, size_t *out_length);
/// A microphone: device, channels, rate, layout, dropped samples and the source it feeds.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_capture_describe_json(SturdyAudioCapture capture, char *buffer, size_t capacity,
                                                                           size_t *out_length);
/// The playback (`capture` false) or capture devices on this machine, as a JSON array of
/// `{name, is_default, max_channels, sample_rates}`.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_devices_json(SturdyBool capture, char *buffer, size_t capacity, size_t *out_length);
/// Every catalog effect with its parameters (range, unit, default, choices): a JSON array of effect descriptions, for building a picker.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_effect_catalog_json(char *buffer, size_t capacity, size_t *out_length);

// ---- your own nodes, routing graphs and game-parameter mappings ----------------------------------------------------------------------
//
// A node is either an effect (audio in, audio out) or a source (audio out). The engine ships a catalog of effects (`sturdy_audio_effect_create`)
// and any program can add its own by passing function pointers: it then goes on a bus, into a graph, shows up in introspection with its
// parameters, and can be driven by parameter mappings like a built-in one. A graph wires effects, sources, mixers, channel matrices, delays, a
// sidechain ducker and feedback loops together and then runs as one effect or one source.
//
// The callbacks run on the audio thread, in real time: they must not allocate, lock, perform I/O, call back into the engine or throw/unwind.

typedef struct SturdyAudioEffect { uint64_t token; } SturdyAudioEffect;
typedef struct SturdyAudioSource { uint64_t token; } SturdyAudioSource;
typedef struct SturdyAudioGraph { uint64_t token; } SturdyAudioGraph;
typedef struct SturdyAudioParameters { uint64_t token; } SturdyAudioParameters;

/// Called on the game thread before the effect goes live (and when its format changes): allocate here.
typedef void(STURDY_ABI_CALL *SturdyAudioEffectPrepareFn)(void *user_data, float sample_rate, uint32_t channels, uint32_t max_frames);
/// Processes `frames` samples of each of `channels` channels in place; `planes[c]` is channel `c`.
typedef void(STURDY_ABI_CALL *SturdyAudioEffectProcessFn)(void *user_data, float *const *planes, uint32_t channels, uint32_t frames);
/// The same with a sidechain key: `key_planes[c]` is key channel `c`. Used instead of `process` while a key is connected.
typedef void(STURDY_ABI_CALL *SturdyAudioEffectProcessKeyedFn)(void *user_data, float *const *planes, uint32_t channels, uint32_t frames,
                                                               const float *const *key_planes, uint32_t key_channels);
typedef void(STURDY_ABI_CALL *SturdyAudioNodeResetFn)(void *user_data);
/// A parameter changed; `value` is inside the parameter's range.
typedef void(STURDY_ABI_CALL *SturdyAudioEffectSetParameterFn)(void *user_data, uint32_t index, float value);
/// Frames of look-ahead / frames the effect keeps sounding after its input stops.
typedef uint32_t(STURDY_ABI_CALL *SturdyAudioNodeFramesFn)(void *user_data);
/// Called once when the node is destroyed (release `user_data` here).
typedef void(STURDY_ABI_CALL *SturdyAudioNodeDestroyFn)(void *user_data);

typedef struct SturdyAudioEffectCallbacks {
    uint32_t struct_size;
    void *user_data;
    SturdyAudioEffectPrepareFn prepare;               ///< optional
    SturdyAudioEffectProcessFn process;               ///< required
    SturdyAudioEffectProcessKeyedFn process_keyed;    ///< optional; needed for `accepts_sidechain`
    SturdyBool accepts_sidechain;
    SturdyAudioNodeResetFn reset;                     ///< optional
    SturdyAudioEffectSetParameterFn set_parameter;    ///< optional
    SturdyAudioNodeFramesFn latency_frames;           ///< optional
    SturdyAudioNodeFramesFn tail_frames;              ///< optional
    SturdyAudioNodeDestroyFn destroy;                 ///< optional
} SturdyAudioEffectCallbacks;

typedef struct SturdyAudioParameterDesc {
    const char *name;
    const char *unit; ///< may be null
    float minimum;
    float maximum;
    float default_value;
    SturdyBool logarithmic;
} SturdyAudioParameterDesc;

/// An effect of your own. `parameters` (may be null when `parameter_count` is 0) are copied. The engine passes values already clamped to range.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_effect_create_custom(const char *name, const SturdyAudioEffectCallbacks *callbacks,
                                                                          const SturdyAudioParameterDesc *parameters, uint32_t parameter_count,
                                                                          SturdyAudioEffect *out_effect);
/// A catalog effect by token (see `sturdy_audio_effect_name`), with named parameters (`count` pairs of `names[i]`/`values[i]`).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_effect_create(const char *kind, const char *const *names, const float *values, uint32_t count,
                                                                   SturdyAudioEffect *out_effect);
/// Releases an effect that was not handed to a bus or graph (those take ownership and invalidate the handle).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_effect_release(SturdyAudioEffect effect);
/// Appends the effect to `bus`; the engine owns it from here and the handle is consumed.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_bus_add_effect(SturdyEngine engine, SturdyAudioBus bus, SturdyAudioEffect effect);

/// Puts the effect on one voice (the handle is consumed): it processes that voice alone, before it is placed in the mix, on the voice's own channels.
/// It starts with the next block. Use `sturdy_audio_effect_create` / `_create_custom` / `sturdy_audio_graph_as_effect` to make one.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_voice_add_effect(SturdyEngine engine, SturdyVoice voice, SturdyAudioEffect effect);

/// Fills `frames` samples of each of `channels` channels (`planes[c]`) and returns how many it wrote.
typedef uint32_t(STURDY_ABI_CALL *SturdyAudioSourceReadFn)(void *user_data, float *const *planes, uint32_t channels, uint32_t frames);
typedef SturdyBool(STURDY_ABI_CALL *SturdyAudioSourceFinishedFn)(void *user_data);

typedef struct SturdyAudioSourceCallbacks {
    uint32_t struct_size;
    void *user_data;
    uint32_t channels;
    uint32_t sample_rate;
    SturdyAudioSourceReadFn read;               ///< required
    /// A short read ends the source unless this is set: then it means "starved" and the engine plays silence and asks again.
    SturdyBool live;
    SturdyAudioSourceFinishedFn finished;       ///< optional
    SturdyAudioNodeDestroyFn destroy;           ///< optional
} SturdyAudioSourceCallbacks;

/// A generator of your own (a synthesizer, a network feed, a decoder you run yourself). Different sample rates are converted.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_source_create_custom(const SturdyAudioSourceCallbacks *callbacks, SturdyAudioSource *out_source);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_source_release(SturdyAudioSource source);
/// Plays a source on `bus`. The source is shared with the voice, so release the handle whenever you like.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_source_play(SturdyEngine engine, SturdyAudioSource source, SturdyAudioBus bus,
                                                                 const SturdyPlayOptions *options, SturdyVoice *out_voice);

/// A synthesis patch described as JSON (the same format as `load_patch_json`; `//` comments are allowed), as a source at the engine's rate. Node
/// types: constant, param, oscillator, noise (white/pink/brown), envelope, envelope_ar, envelope_segments, filter, add, multiply, mix, scale,
/// saturate, delay, midi_to_hz, lfo, random, sample_hold, slew, waveshape (clip, fold, tanh, sine, chebyshev3, asymmetric, crush, rectify),
/// resonator_bank, waveguide (string, tube), modal, granular, math, clamp. A mistake is reported (with the node's id) in `error_buffer` and
/// `STURDY_ERROR_INVALID_ARGUMENT` is returned. The patch's `param` nodes are its live controls: `sturdy_audio_source_set_parameter`.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_patch_create(SturdyEngine engine, const char *json, char *error_buffer, size_t capacity, size_t *out_length,
                                                                  SturdyAudioSource *out_source);
/// `sturdy_audio_patch_create` with sounds a `granular` node can name: `sounds[i]` is found as `names[i]`.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_patch_create_with_sounds(SturdyEngine engine, const char *json, const char *const *names, const SturdySound *sounds,
                                                                              uint32_t sound_count, char *error_buffer, size_t capacity, size_t *out_length,
                                                                              SturdyAudioSource *out_source);
/// Sets a control of a patch (a `param` node) or of a graph played as a source (`node.parameter`); safe while it plays.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_source_set_parameter(SturdyAudioSource source, const char *name, float value);
/// A source as JSON: kind, format, layout, timeline and kind-specific details (a patch lists its controls and their values).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_source_describe_json(SturdyAudioSource source, char *buffer, size_t capacity, size_t *out_length);

typedef uint32_t SturdyAudioNode;
#define STURDY_AUDIO_NO_NODE 0xFFFFFFFFu

STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_graph_create(SturdyAudioGraph *out_graph);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_graph_release(SturdyAudioGraph graph);
/// External input / output nodes: the n-th input node added is fed by the n-th input of whatever runs the graph (for an effect: the audio on its bus).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_graph_add_input(SturdyAudioGraph graph, uint32_t channels, const char *name, SturdyAudioNode *out_node);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_graph_add_output(SturdyAudioGraph graph, uint32_t channels, const char *name, SturdyAudioNode *out_node);
/// Adds an effect (the handle is consumed) working on `channels` channels. A null/empty name uses the effect's own.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_graph_add_effect(SturdyAudioGraph graph, SturdyAudioEffect effect, uint32_t channels, const char *name,
                                                                      SturdyAudioNode *out_node);
/// Adds a generator (shared: the handle stays yours).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_graph_add_source(SturdyAudioGraph graph, SturdyAudioSource source, const char *name, SturdyAudioNode *out_node);
/// Adds a pushed stream as a generator, so audio from the outside can be mixed, ducked and processed in the graph.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_graph_add_stream(SturdyAudioGraph graph, SturdyAudioStream stream, const char *name, SturdyAudioNode *out_node);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_graph_add_mixer(SturdyAudioGraph graph, uint32_t channels, const char *name, SturdyAudioNode *out_node);
/// `gains` is row-major `[output][input]`: `outputs * inputs` values.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_graph_add_matrix(SturdyAudioGraph graph, uint32_t inputs, uint32_t outputs, const float *gains,
                                                                      const char *name, SturdyAudioNode *out_node);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_graph_add_delay(SturdyAudioGraph graph, uint32_t channels, float max_seconds, float seconds, float feedback,
                                                                     float mix, const char *name, SturdyAudioNode *out_node);
/// A one-block delay: the way back around a loop (the only place a graph may feed back on itself).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_graph_add_feedback(SturdyAudioGraph graph, uint32_t channels, const char *name, SturdyAudioNode *out_node);
/// Lowers the signal on port 0 while the key on port 1 is above `threshold_db`, by up to `depth_db`.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_graph_add_ducker(SturdyAudioGraph graph, uint32_t channels, float threshold_db, float depth_db,
                                                                      float attack_ms, float release_ms, const char *name, SturdyAudioNode *out_node);
/// `port` 0 is the signal; port 1 is the key of a ducker or of an effect that accepts a sidechain.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_graph_connect(SturdyAudioGraph graph, SturdyAudioNode from, SturdyAudioNode to, uint32_t port, float gain);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_graph_disconnect(SturdyAudioGraph graph, SturdyAudioNode from, SturdyAudioNode to, uint32_t port);
/// Orders the nodes. On failure (a loop with no feedback node) the error message is written to `error_buffer` (may be null) and
/// `STURDY_ERROR_INVALID_ARGUMENT` is returned.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_graph_compile(SturdyAudioGraph graph, char *error_buffer, size_t capacity, size_t *out_length);
/// Sets a parameter by its `node.parameter` name; safe while the graph runs.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_graph_set_parameter(SturdyAudioGraph graph, const char *name, float value);
/// The graph as an effect (one input, one output): give it to `sturdy_audio_bus_add_effect`. The graph handle stays valid, for parameters.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_graph_as_effect(SturdyAudioGraph graph, const char *name, SturdyAudioEffect *out_effect);
/// The graph as a generator (no inputs, one output) at the engine's rate: play it with `sturdy_audio_source_play`.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_graph_as_source(SturdyEngine engine, SturdyAudioGraph graph, SturdyAudioSource *out_source);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_graph_describe_json(SturdyAudioGraph graph, char *buffer, size_t capacity, size_t *out_length);

typedef enum SturdyAudioCurveShape {
    STURDY_AUDIO_CURVE_LINEAR = 0,
    STURDY_AUDIO_CURVE_SMOOTH = 1,
    STURDY_AUDIO_CURVE_STEP = 2,
    /// Geometric between points (frequencies, gains); values must be positive.
    STURDY_AUDIO_CURVE_LOGARITHMIC = 3,
    STURDY_AUDIO_CURVE_FORCE_32_BIT = 0x7fffffff
} SturdyAudioCurveShape;

/// How a game value becomes an audio value: piecewise through `points` (pairs of `x, y`, sorted by x), clamped at both ends.
typedef struct SturdyAudioCurve {
    uint32_t struct_size;
    SturdyAudioCurveShape shape;
    uint32_t point_count;
    const float *points; ///< `point_count` pairs: x0, y0, x1, y1, ...
} SturdyAudioCurve;

typedef void(STURDY_ABI_CALL *SturdyAudioParameterCallback)(void *user_data, float value);

/// Game-state parameters: named values the game sets, mapped through curves onto buses, effects, voices, graphs and callbacks. Release before
/// disabling audio.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_parameters_create(SturdyEngine engine, SturdyAudioParameters *out_parameters);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_parameters_release(SturdyAudioParameters parameters);
/// Defines (or finds) a parameter; values are clamped to [minimum, maximum].
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_parameters_define(SturdyAudioParameters parameters, const char *name, float minimum, float maximum,
                                                                       float default_value, uint32_t *out_id);
/// Lock-free; callable from any thread.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_parameters_set(SturdyAudioParameters parameters, uint32_t id, float value);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_parameters_set_named(SturdyAudioParameters parameters, const char *name, float value);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_parameters_get(SturdyAudioParameters parameters, uint32_t id, float *out_value);
/// Each `bind_*` takes a time constant `smoothing_seconds` (0 follows at once) and returns a binding id for `sturdy_audio_parameters_unbind`.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_parameters_bind_bus_volume(SturdyAudioParameters parameters, uint32_t id, SturdyAudioBus bus,
                                                                                const SturdyAudioCurve *curve, float smoothing_seconds, uint32_t *out_binding);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_parameters_bind_bus_effect(SturdyAudioParameters parameters, uint32_t id, SturdyAudioBus bus,
                                                                                uint32_t effect_index, const char *effect_parameter, const SturdyAudioCurve *curve,
                                                                                float smoothing_seconds, uint32_t *out_binding);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_parameters_bind_voice_volume(SturdyAudioParameters parameters, uint32_t id, SturdyVoice voice,
                                                                                  const SturdyAudioCurve *curve, float smoothing_seconds, uint32_t *out_binding);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_parameters_bind_voice_pitch(SturdyAudioParameters parameters, uint32_t id, SturdyVoice voice,
                                                                                 const SturdyAudioCurve *curve, float smoothing_seconds, uint32_t *out_binding);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_parameters_bind_graph(SturdyAudioParameters parameters, uint32_t id, SturdyAudioGraph graph,
                                                                           const char *graph_parameter, const SturdyAudioCurve *curve, float smoothing_seconds,
                                                                           uint32_t *out_binding);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_parameters_bind_callback(SturdyAudioParameters parameters, uint32_t id, SturdyAudioParameterCallback callback,
                                                                              void *user_data, const SturdyAudioCurve *curve, float smoothing_seconds,
                                                                              uint32_t *out_binding);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_parameters_unbind(SturdyAudioParameters parameters, uint32_t binding);
/// Smooths and applies every binding that moved. Call once a frame from one thread; `dt` is the frame time in seconds.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_parameters_update(SturdyAudioParameters parameters, float dt);
/// A JSON array of every parameter with its value, range and bindings (target, smoothing, curve, last output).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_parameters_describe_json(SturdyAudioParameters parameters, char *buffer, size_t capacity, size_t *out_length);

// ---- the acoustic scene as voxels, and physically based reverb ----------------------------------------------------------------------------
//
// Raytraced acoustics (occlusion, directionality, propagation delay, room reverb) works on a voxelized copy of the world, not on its triangles. A
// voxel grid is a sparse set of cubes, each empty or holding one acoustic material; fill it from meshes (`..._voxelize_mesh`) or directly, save it
// with the level, and `..._scene_build` turns it into a bounding-volume hierarchy the engine traces. The physical reverb solves the actual impulse
// response of the room the listener stands in (rays carrying per-band energy, absorbed and scattered by each material, recorded with their arrival
// time and direction) and plays it with a convolution reverb on a bus of your choosing.

typedef struct SturdyAudioMaterials { uint64_t token; } SturdyAudioMaterials;
typedef struct SturdyAudioVoxelGrid { uint64_t token; } SturdyAudioVoxelGrid;
typedef struct SturdyAudioVoxelScene { uint64_t token; } SturdyAudioVoxelScene;
typedef struct SturdyAudioRoomResponse { uint64_t token; } SturdyAudioRoomResponse;
typedef struct SturdyAudioPhysicalReverb { uint64_t token; } SturdyAudioPhysicalReverb;

/// The material id meaning "empty" in a voxel grid.
#define STURDY_AUDIO_NO_MATERIAL 0xFFFFFFFFu

/// A table of acoustic materials. With `with_defaults` it starts with concrete, brick, wood, glass, drywall, carpet, metal, fabric and foliage
/// (ids 0..8 in that order); otherwise it is empty. Frequency bands everywhere are: below 250 Hz, 250 Hz - 4 kHz, above 4 kHz.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_materials_create(SturdyBool with_defaults, SturdyAudioMaterials *out_materials);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_materials_release(SturdyAudioMaterials materials);
/// Adds (or replaces, by name) a material. `absorption[3]`: fraction of incident energy absorbed per band; `transmission[3]`: fraction of amplitude
/// passing through one surface per band; `scattering`: 0 mirror ... 1 fully diffuse. All in 0..1.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_materials_add(SturdyAudioMaterials materials, const char *name, const float *absorption,
                                                                   const float *transmission, float scattering, uint32_t *out_id);
/// `STURDY_ERROR_OUT_OF_RANGE` when there is no material of that name.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_materials_find(SturdyAudioMaterials materials, const char *name, uint32_t *out_id);

/// A sparse grid of cubes `voxel_size` meters wide whose lowest corner is at `origin + coordinate * voxel_size`. `origin` may be null (zero).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_voxel_grid_create(float voxel_size, const float *origin, SturdyAudioVoxelGrid *out_grid);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_voxel_grid_release(SturdyAudioVoxelGrid grid);
/// Puts a material in a voxel (`STURDY_AUDIO_NO_MATERIAL` empties it).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_voxel_grid_set(SturdyAudioVoxelGrid grid, int32_t x, int32_t y, int32_t z, uint32_t material);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_voxel_grid_get(SturdyAudioVoxelGrid grid, int32_t x, int32_t y, int32_t z, uint32_t *out_material);
/// Fills the box of voxels between two corners, both inclusive: `low[3]`, `high[3]`.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_voxel_grid_fill_box(SturdyAudioVoxelGrid grid, const int32_t *low, const int32_t *high, uint32_t material);
/// Voxelizes a triangle mesh: every voxel a triangle touches gets `material`. `positions` is `vertex_count` x 3 floats, `indices` three per triangle.
/// `transform` (column-major 4x4, may be null for identity) places the mesh in the world. With `keep_existing` voxels that already hold a material
/// keep it. `out_added` (may be null) receives the number of voxels newly filled.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_voxel_grid_voxelize_mesh(SturdyAudioVoxelGrid grid, const float *positions, uint32_t vertex_count,
                                                                              const uint32_t *indices, uint32_t index_count, uint32_t material,
                                                                              const float *transform, SturdyBool keep_existing, uint64_t *out_added);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_voxel_grid_count(SturdyAudioVoxelGrid grid, uint64_t *out_count);
/// The grid's bounds in meters (`low[3]`, `high[3]`); `STURDY_ERROR_NOT_AVAILABLE` when it is empty.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_voxel_grid_bounds(SturdyAudioVoxelGrid grid, float *low, float *high);
/// Saves / loads a grid (a compact run-length coded form to ship with a level). `serialize` follows the usual size-query convention: a null buffer
/// returns the size in `out_length`; a short buffer returns `STURDY_ERROR_BUFFER_TOO_SMALL`. `deserialize` refuses damaged data.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_voxel_grid_serialize(SturdyAudioVoxelGrid grid, uint8_t *buffer, size_t capacity, size_t *out_length);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_voxel_grid_deserialize(const uint8_t *bytes, size_t length, SturdyAudioVoxelGrid *out_grid);

/// Builds the bounding-volume hierarchy over a grid's voxels (neighbours of one material merged into boxes). A snapshot: later edits to the grid do
/// not change it.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_voxel_scene_build(SturdyAudioVoxelGrid grid, SturdyAudioVoxelScene *out_scene);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_voxel_scene_release(SturdyAudioVoxelScene scene);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_voxel_scene_box_count(SturdyAudioVoxelScene scene, uint64_t *out_boxes, uint64_t *out_voxels);

typedef struct SturdyAudioRayHit {
    float distance;
    float normal[3];
    uint32_t material;
} SturdyAudioRayHit;

/// Nearest surface along `direction` (unit) within `max_distance`. `out_hit` is filled only when `*out_hit_found` is set.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_voxel_scene_raycast(SturdyAudioVoxelScene scene, const float *origin, const float *direction,
                                                                         float max_distance, SturdyBool *out_hit_found, SturdyAudioRayHit *out_hit);

/// Makes the engine's audio world trace this scene for occlusion, directionality, propagation delay and bounces (default settings).
/// Pass the scene and materials; the engine keeps its own references, so you may release your handles.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_enable_acoustics(SturdyEngine engine, SturdyAudioVoxelScene scene, SturdyAudioMaterials materials);
/// Back to plain distance attenuation.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_disable_acoustics(SturdyEngine engine);

typedef struct SturdyAudioReverbSettings {
    uint32_t struct_size;
    /// Rays traced per solve (noise falls with its square root): 5000 draft, 20000 clean.
    uint32_t rays;
    /// Safety limit on bounces per ray.
    uint32_t max_bounces;
    /// Length of the response and the longest path traced.
    float max_seconds;
    uint32_t sample_rate;
    /// The listener is a sphere this big (meters).
    float receiver_radius;
    float speed_of_sound;
    /// Reflections before this are individual arrivals; later energy is rendered from the energy-time curve.
    float early_seconds;
    /// Air absorption per band in dB per meter (zeros turn it off).
    float air_absorption_db_per_meter[3];
    uint32_t seed;
    /// Worker threads (0: all but a couple of cores).
    uint32_t threads;
    /// Include the direct sound (offline solves only; the engine's reverb leaves it to the mixer).
    SturdyBool include_direct;
    /// 0 mono (omnidirectional pressure only), 1 first-order ambisonic (4 channels: W, Y, Z, X; SN3D).
    uint8_t output;
    uint16_t reserved;
    /// For the engine's reverb: how far the listener may move (meters) before the room is solved again, how far in front of the listener the
    /// response's source is placed (late reverberation is nearly the same everywhere), the shortest time between solves, and the crossfade time.
    float listener_distance;
    float source_offset;
    float min_interval_seconds;
    float fade_ms;
} SturdyAudioReverbSettings;

/// Fills `settings` with the defaults (and the right `struct_size`).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_reverb_settings_init(SturdyAudioReverbSettings *settings);

/// What the room measured (ISO 3382 style, from the energy-time curve). A band's RT60 is 0 when the response ends before it falls far enough.
typedef struct SturdyAudioRoomParameters {
    float rt60[3];
    float rt60_broadband;
    float early_decay_time;
    float clarity_c80_db;
    float definition_d50;
    float total_energy;
    float mean_bounce_interval;
} SturdyAudioRoomParameters;

typedef struct SturdyAudioRoomInfo {
    uint32_t channels;
    uint32_t sample_rate;
    uint64_t frames;
    uint64_t early_arrivals;
    uint64_t rays_traced;
    uint64_t paths_to_listener;
    double solve_seconds;
    float direct_distance;
    SturdyBool direct_visible;
} SturdyAudioRoomInfo;

typedef struct SturdyAudioReverbArrival {
    float seconds;
    float energy[3];
    /// Unit vector from the listener toward where the sound comes from.
    float direction[3];
} SturdyAudioReverbArrival;

/// Solves the room impulse response between a source and a listener position, off the audio thread (it blocks the caller for the solve: tens of
/// milliseconds to a second). `settings` may be null for the defaults.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_room_solve(SturdyAudioVoxelScene scene, SturdyAudioMaterials materials, const float *source,
                                                                const float *listener, const SturdyAudioReverbSettings *settings,
                                                                SturdyAudioRoomResponse *out_response);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_room_response_release(SturdyAudioRoomResponse response);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_room_response_parameters(SturdyAudioRoomResponse response, SturdyAudioRoomParameters *out_parameters);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_room_response_info(SturdyAudioRoomResponse response, SturdyAudioRoomInfo *out_info);
/// Copies up to `capacity_frames` interleaved frames of the response (`info.channels` per frame). `out_frames` receives the frames written; with a null
/// `out` it receives the frames available.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_room_response_read(SturdyAudioRoomResponse response, float *out, uint64_t capacity_frames, uint64_t *out_frames);
/// The response decoded to loudspeakers: `azimuths_degrees[i]` (positive to the left of forward), `elevations_degrees[i]` and `is_lfe[i]` describe speaker
/// `i`. Needs a first-order ambisonic response. Same copy convention as `..._read` (`speaker_count` channels per frame).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_room_response_read_decoded(SturdyAudioRoomResponse response, const float *azimuths_degrees,
                                                                                const float *elevations_degrees, const uint8_t *is_lfe,
                                                                                uint32_t speaker_count, float *out, uint64_t capacity_frames,
                                                                                uint64_t *out_frames);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_room_response_early(SturdyAudioRoomResponse response, SturdyAudioReverbArrival *out, uint64_t capacity,
                                                                         uint64_t *out_count);
/// The energy-time curve of one band (0..2): energy per millisecond relative to the direct sound at 1 m.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_room_response_energy_time(SturdyAudioRoomResponse response, uint32_t band, float *out, uint64_t capacity,
                                                                               uint64_t *out_count);

/// Puts a physical reverb on `bus`: a convolution reverb whose response is the room the listener stands in, solved in the background and refreshed
/// as the listener moves. Send sounds to the bus (`aux_bus`) to hear it. The engine owns the reverb; the handle is for reading its measurements.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_reverb_attach(SturdyEngine engine, SturdyAudioBus bus, SturdyAudioVoxelScene scene,
                                                                   SturdyAudioMaterials materials, const SturdyAudioReverbSettings *settings,
                                                                   SturdyAudioPhysicalReverb *out_reverb);
/// Replaces the geometry (the level changed); the room is solved again at the next frame.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_reverb_set_scene(SturdyAudioPhysicalReverb reverb, SturdyAudioVoxelScene scene);
/// Ties the reverb to one sound source: the room is solved from `position` (3 floats) instead of from a point near the listener, and again whenever the
/// source or the listener moves far enough. Attach one reverb per important source, each to its own bus that the source sends to, and call this every
/// frame with the source's position; the cost is one convolution per source. Null `position` goes back to the shared, listener-centred response.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_reverb_set_source(SturdyAudioPhysicalReverb reverb, const float *position);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_reverb_parameters(SturdyAudioPhysicalReverb reverb, SturdyAudioRoomParameters *out_parameters,
                                                                       uint64_t *out_solves, SturdyBool *out_solving);
/// Stops updating the reverb (the effect stays on its bus with the last response) and drops the handle.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_reverb_release(SturdyEngine engine, SturdyAudioPhysicalReverb reverb);

// ---- signal analysis -------------------------------------------------------------------------------------------------------------------------
//
// Fast spectral and musical analysis for visualizers and editors. All take mono float samples; windows and FFTs work at any length.

/// Window types: 0 rectangular, 1 Hann, 2 Hamming, 3 Blackman, 4 Blackman-Harris, 5 Nuttall, 6 flat-top, 7 Kaiser, 8 Gaussian, 9 Tukey, 10 sine.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_window(uint32_t type, uint32_t size, SturdyBool periodic, float parameter, float *out);
/// Real FFT of `n` (any length >= 2) samples to `n / 2 + 1` bins in `re` / `im` (unscaled), and back (scaled: the round trip is exact).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_fft_real(const float *input, uint32_t n, float *re, float *im);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_ifft_real(const float *re, const float *im, uint32_t n, float *out);

typedef struct SturdyAudioStftOptions {
    uint32_t struct_size;
    uint32_t window_size;
    uint32_t hop;
    /// 0: `window_size`; larger zero-pads each frame.
    uint32_t fft_size;
    uint32_t window_type;
    SturdyBool center;
} SturdyAudioStftOptions;
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_stft_options_init(SturdyAudioStftOptions *options);

/// Magnitude spectrogram (a full-scale sine reads about 1 at its bin): `frames * bins` floats, frame-major, into `out` (null to just learn the sizes).
/// `out_frames` and `out_bins` receive the dimensions; `capacity` is the length of `out` in floats (`STURDY_ERROR_BUFFER_TOO_SMALL` when short).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_spectrogram(const float *samples, uint64_t count, uint32_t sample_rate, const SturdyAudioStftOptions *options,
                                                                 float *out, uint64_t capacity, uint32_t *out_frames, uint32_t *out_bins);

typedef struct SturdyAudioSpectralFeatures {
    float centroid_hz;
    float spread_hz;
    float rolloff_hz;
    float flatness;
    float flux;
    float crest;
    float slope;
    float energy;
} SturdyAudioSpectralFeatures;
/// Features of one magnitude spectrum (`fft_size / 2 + 1` bins). `previous` (same size, may be null) is the frame before, for the flux.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_spectral_features(const float *magnitudes, uint32_t bins, uint32_t fft_size, uint32_t sample_rate,
                                                                       const float *previous, SturdyAudioSpectralFeatures *out_features);

/// YIN fundamental frequency of one frame (a few periods of the lowest pitch wanted). Frequency 0 means no clear pitch.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_estimate_pitch(const float *samples, uint64_t count, uint32_t sample_rate, float min_hz, float max_hz,
                                                                    float threshold, float *out_frequency_hz, float *out_confidence);
/// Onset times in seconds. Same copy convention as the other lists: `out_count` receives how many there are; at most `capacity` are written.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_detect_onsets(const float *samples, uint64_t count, uint32_t sample_rate, double *out, uint64_t capacity,
                                                                   uint64_t *out_count);
/// Tempo in beats per minute between `min_bpm` and `max_bpm`, with a confidence 0..1.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_estimate_tempo(const float *samples, uint64_t count, uint32_t sample_rate, double min_bpm, double max_bpm,
                                                                    double *out_bpm, float *out_confidence);
/// Beat times in seconds for a tempo (0: estimate it first).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_track_beats(const float *samples, uint64_t count, uint32_t sample_rate, double bpm, double *out,
                                                                 uint64_t capacity, uint64_t *out_count);
/// How much later `b` is than `a` (negative: earlier), by GCC-PHAT: for microphone arrays, echo and latency measurement. `max_delay_seconds` 0 searches all.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_estimate_delay(const float *a, uint64_t a_count, const float *b, uint64_t b_count, uint32_t sample_rate,
                                                                    double max_delay_seconds, double *out_seconds, float *out_peak);

/// A live visualizer: push audio as it arrives, read smoothed log-spaced bars with peak hold.
typedef struct SturdyAudioSpectrum { uint64_t token; } SturdyAudioSpectrum;
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_spectrum_create(uint32_t fft_size, uint32_t hop, uint32_t sample_rate, uint32_t window_type,
                                                                     SturdyAudioSpectrum *out_spectrum);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_spectrum_release(SturdyAudioSpectrum spectrum);
/// Adds mono samples; `out_spectra` (may be null) receives how many new spectra were computed.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_spectrum_push(SturdyAudioSpectrum spectrum, const float *samples, uint64_t count, uint32_t *out_spectra);
/// `count` bars between `low_hz` and `high_hz`, each 0..1 on a decibel scale from `floor_db` to 0; `peaks` (may be null) receives the held peak markers.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_spectrum_bars(SturdyAudioSpectrum spectrum, uint32_t count, float low_hz, float high_hz, float floor_db,
                                                                   float *levels, float *peaks);
/// The latest magnitude spectrum (`fft_size / 2 + 1` bins), and its features.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_spectrum_magnitudes(SturdyAudioSpectrum spectrum, float *out, uint32_t capacity, uint32_t *out_bins);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_spectrum_features(SturdyAudioSpectrum spectrum, SturdyAudioSpectralFeatures *out_features);

// ---- files, encoding, recording, loudness, editing and the network -------------------------------------------------------------------------
//
// The rest of the audio package, with no gaps: reading any file's properties, writing any supported format (a streaming encoder, a whole-sound
// save, file-to-file transcoding), recording a microphone or a stream to a file, loudness measurement (EBU R128), the sound editing operations,
// waveform summaries, noise reduction, and audio over the network (RTP: PCM or Opus, any channel count; a receiver is a stream you can play).
// Everything here works on a standalone audio system or on the engine's, and on no audio system at all where it does not need one.

typedef struct SturdyAudioEncoder { uint64_t token; } SturdyAudioEncoder;
typedef struct SturdyAudioRecorder { uint64_t token; } SturdyAudioRecorder;
typedef struct SturdyAudioLoudnessMeter { uint64_t token; } SturdyAudioLoudnessMeter;
typedef struct SturdyAudioRtpSender { uint64_t token; } SturdyAudioRtpSender;
typedef struct SturdyAudioRtpReceiver { uint64_t token; } SturdyAudioRtpReceiver;
typedef struct SturdyAudioNetworkSink { uint64_t token; } SturdyAudioNetworkSink;

typedef enum SturdyAudioFormat {
    STURDY_AUDIO_FORMAT_WAV = 0,      ///< RIFF/WAVE (RF64 beyond 4 GB), any channel count
    STURDY_AUDIO_FORMAT_WAVE64 = 1,
    STURDY_AUDIO_FORMAT_AIFF = 2,
    STURDY_AUDIO_FORMAT_FLAC = 3,
    STURDY_AUDIO_FORMAT_OGG_VORBIS = 4,
    STURDY_AUDIO_FORMAT_OPUS = 5,
    STURDY_AUDIO_FORMAT_MP3 = 6,      ///< needs libmp3lame at run time (looked up by name, never linked) or an OS encoder
    STURDY_AUDIO_FORMAT_AAC = 7,      ///< through the operating system's encoder only
    STURDY_AUDIO_FORMAT_ALAC = 8,     ///< Apple Lossless in M4A
    STURDY_AUDIO_FORMAT_RAW_PCM = 9,
    STURDY_AUDIO_FORMAT_FORCE_32_BIT = 0x7fffffff
} SturdyAudioFormat;

typedef enum SturdyAudioSampleFormat {
    STURDY_AUDIO_SAMPLE_U8 = 0,
    STURDY_AUDIO_SAMPLE_I16 = 1,
    STURDY_AUDIO_SAMPLE_I24 = 2,
    STURDY_AUDIO_SAMPLE_I32 = 3,
    STURDY_AUDIO_SAMPLE_F32 = 4,
    STURDY_AUDIO_SAMPLE_F64 = 5,
    STURDY_AUDIO_SAMPLE_FORCE_32_BIT = 0x7fffffff
} SturdyAudioSampleFormat;

typedef struct SturdyAudioEncodeOptions {
    /// Set to `sizeof(SturdyAudioEncodeOptions)`.
    uint32_t struct_size;
    SturdyAudioFormat format;
    /// How PCM is stored (WAV, AIFF, Wave64, raw) and the depth of FLAC and ALAC input.
    SturdyAudioSampleFormat sample_format;
    /// Triangular dither when reducing to 16 bits or fewer.
    SturdyBool dither;
    SturdyBool variable_bitrate;
    /// Target average bitrate in bits per second; 0 lets the codec choose from `quality`.
    uint32_t bitrate_bps;
    /// 0..1, higher is better; negative means unset.
    float quality;
    /// FLAC effort 0 (fastest) to 8 (smallest).
    uint32_t flac_compression;
    /// Opus: 0 music, 1 speech, 2 lowest delay; complexity 0..10; frame length in ms (2.5, 5, 10, 20, 40, 60).
    uint32_t opus_application;
    uint32_t opus_complexity;
    float opus_frame_ms;
    /// Resample / remix on the way in (0 keeps the source's).
    uint32_t sample_rate;
    uint32_t channels;
    /// Linear gain applied before encoding.
    float gain;
    /// Metadata: `tag_count` keys and values ("title", "artist", "album", "comment", "date", "genre", "track"); may be null with a count of 0.
    const char *const *tag_keys;
    const char *const *tag_values;
    uint32_t tag_count;
} SturdyAudioEncodeOptions;

/// Defaults: WAV, 16-bit with dither, nothing converted.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_encode_options_init(SturdyAudioEncodeOptions *options);
/// The formats this build can write and read: `{"encoders":[{"format":3,"name":"FLAC","extension":".flac"}...],"decoder_extensions":[...]}`.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_formats_json(char *buffer, size_t capacity, size_t *out_length);
/// What a file is, without decoding it: codec, channels, sample rate, length, layout, tags, markers and loop region, as JSON.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_probe_json(const char *path, char *buffer, size_t capacity, size_t *out_length);
/// Converts a file to another format in constant memory, whatever its length. Tags, markers and the loop region of the source are carried over unless
/// the options carry tags.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_transcode(const char *input_path, const char *output_path, const SturdyAudioEncodeOptions *options);
/// Writes a loaded or created sound to a file.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_sound_save(SturdySound sound, const char *path, const SturdyAudioEncodeOptions *options);

/// A streaming encoder: write blocks of interleaved float frames as they arrive, finish at the end.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_encoder_open(const char *path, uint32_t channels, uint32_t sample_rate, const SturdyAudioEncodeOptions *options,
                                                                  SturdyAudioEncoder *out_encoder);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_encoder_write(SturdyAudioEncoder encoder, const float *interleaved, uint64_t frames);
/// Finishes and closes the file (headers patched, moved into place). The handle is spent; release it.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_encoder_finish(SturdyAudioEncoder encoder);
/// Frees the encoder; one that was not finished abandons its file.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_encoder_release(SturdyAudioEncoder encoder);

/// Records a microphone, or a stream you feed, to a file on a worker thread, in any format and channel count. The recorder keeps taking audio until
/// stopped. `..._start_stream` records what is pushed into a stream (use it for decoded call audio or a bus tap).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_recorder_start_capture(SturdyAudioCapture capture, const char *path, const SturdyAudioEncodeOptions *options,
                                                                            SturdyAudioRecorder *out_recorder);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_recorder_start_stream(SturdyAudioStream stream, const char *path, const SturdyAudioEncodeOptions *options,
                                                                           SturdyAudioRecorder *out_recorder);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_recorder_pause(SturdyAudioRecorder recorder, SturdyBool paused);
/// Writes what is buffered and finishes the file. Returns the encoder's error if the recording failed.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_recorder_stop(SturdyAudioRecorder recorder);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_recorder_status(SturdyAudioRecorder recorder, uint64_t *out_frames, double *out_seconds, SturdyBool *out_failed);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_recorder_describe_json(SturdyAudioRecorder recorder, char *buffer, size_t capacity, size_t *out_length);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_recorder_release(SturdyAudioRecorder recorder);

/// A sound from samples you have (interleaved float frames), its properties, and a copy of its samples.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_sound_create(uint32_t channels, uint32_t sample_rate, const float *interleaved, uint64_t frames, SturdySound *out_sound);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_sound_info(SturdySound sound, uint32_t *out_channels, uint32_t *out_sample_rate, uint64_t *out_frames);
/// Copies `frames` frames starting at `start_frame` (fewer at the end; `out_frames` says how many). A null `out` only reports how many would be copied.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_sound_read(SturdySound sound, uint64_t start_frame, float *out, uint64_t frames, uint64_t *out_frames);

/// Loudness per ITU-R BS.1770 / EBU R128 (K-weighted, gated), in LUFS; peaks in dBFS (true peak is 4x oversampled).
typedef struct SturdyAudioLoudness {
    double integrated;
    double momentary_max;
    double short_term_max;
    double range;
    double sample_peak_db;
    double true_peak_db;
} SturdyAudioLoudness;
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_sound_loudness(SturdySound sound, SturdyAudioLoudness *out_loudness);
/// A streaming meter: feed interleaved blocks as they arrive, read results any time (`true_peak_db` is only filled by `sturdy_sound_loudness`).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_loudness_meter_create(uint32_t channels, uint32_t sample_rate, SturdyAudioLoudnessMeter *out_meter);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_loudness_meter_process(SturdyAudioLoudnessMeter meter, const float *interleaved, uint64_t frames);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_loudness_meter_read(SturdyAudioLoudnessMeter meter, double *out_momentary, double *out_short_term,
                                                                         SturdyAudioLoudness *out_result);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_loudness_meter_reset(SturdyAudioLoudnessMeter meter);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_loudness_meter_release(SturdyAudioLoudnessMeter meter);

/// What one column of a waveform view shows: the lowest and highest sample and the RMS level.
typedef struct SturdyAudioPeak {
    float min;
    float max;
    float rms;
} SturdyAudioPeak;
/// `columns` equal slices of frames [start_frame, end_frame) of one channel (`channel` 0xFFFFFFFF merges all channels) into `out`.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_sound_peaks(SturdySound sound, uint64_t start_frame, uint64_t end_frame, uint32_t columns, uint32_t channel,
                                                           SturdyAudioPeak *out);

/// Editing operations on a sound; each makes a new sound and leaves the original alone. `a` and `b` are the operation's numbers:
typedef enum SturdyAudioEditOp {
    STURDY_AUDIO_EDIT_SLICE = 0,          ///< keep seconds [a, b)
    STURDY_AUDIO_EDIT_REMOVE = 1,         ///< cut seconds [a, b) out
    STURDY_AUDIO_EDIT_REVERSE = 2,
    STURDY_AUDIO_EDIT_GAIN_DB = 3,        ///< a decibels
    STURDY_AUDIO_EDIT_FADE_IN = 4,        ///< over a seconds
    STURDY_AUDIO_EDIT_FADE_OUT = 5,       ///< over a seconds
    STURDY_AUDIO_EDIT_NORMALIZE_PEAK = 6, ///< to a dBFS
    STURDY_AUDIO_EDIT_NORMALIZE_LUFS = 7, ///< to a LUFS (b: ceiling dBFS, 0 means -1)
    STURDY_AUDIO_EDIT_REMOVE_DC = 8,
    STURDY_AUDIO_EDIT_TRIM_SILENCE = 9,   ///< below a dBFS (0 means -60), keeping b milliseconds (0 means 10)
    STURDY_AUDIO_EDIT_CONVERT_CHANNELS = 10, ///< to a channels
    STURDY_AUDIO_EDIT_CONVERT_RATE = 11,  ///< to a hertz
    STURDY_AUDIO_EDIT_CHANGE_SPEED = 12,  ///< by factor a (pitch follows)
    STURDY_AUDIO_EDIT_TIME_STRETCH = 13,  ///< to a times the length, keeping the pitch
    STURDY_AUDIO_EDIT_PITCH_SHIFT = 14,   ///< by a semitones, keeping the length
    STURDY_AUDIO_EDIT_PAN = 15,           ///< balance a in -1..1
    STURDY_AUDIO_EDIT_REPEAT = 16,        ///< a times
    STURDY_AUDIO_EDIT_MID_SIDE_ENCODE = 17,
    STURDY_AUDIO_EDIT_MID_SIDE_DECODE = 18,
    STURDY_AUDIO_EDIT_QUANTIZE = 19,      ///< to a bits (with dither when b is non-zero)
    STURDY_AUDIO_EDIT_FORCE_32_BIT = 0x7fffffff
} SturdyAudioEditOp;
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_sound_edit(SturdySound sound, SturdyAudioEditOp operation, double a, double b, SturdySound *out_sound);
/// `a` with `b` mixed in starting `offset_seconds` in, each with its own linear gain.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_sound_mix(SturdySound a, SturdySound b, double offset_seconds, float gain_a, float gain_b, SturdySound *out_sound);
/// The sounds one after another with an equal-power crossfade of `crossfade_seconds` between them (0 for none).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_sound_concat(const SturdySound *sounds, uint32_t count, double crossfade_seconds, SturdySound *out_sound);
/// Spectral noise reduction. The noise floor is measured from seconds [noise_start, noise_end) of the sound when that range is non-empty (a stretch that
/// holds only the noise), otherwise tracked automatically. `reduction_db` is how far the noise is pushed down.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_sound_reduce_noise(SturdySound sound, double noise_start_seconds, double noise_end_seconds, float reduction_db,
                                                                  SturdySound *out_sound);

/// A stream on the network (RTP, RFC 3550): PCM (16 or 24 bit, big endian, any channel count, AES67-style) or Opus (mono to 255 channels).
typedef enum SturdyAudioRtpCodec {
    STURDY_AUDIO_RTP_PCM16 = 0,
    STURDY_AUDIO_RTP_PCM24 = 1,
    STURDY_AUDIO_RTP_OPUS = 2,
    STURDY_AUDIO_RTP_FORCE_32_BIT = 0x7fffffff
} SturdyAudioRtpCodec;
typedef struct SturdyAudioRtpStream {
    uint32_t struct_size;
    SturdyAudioRtpCodec codec;
    uint32_t sample_rate;
    uint32_t channels;
    uint32_t payload_type;
    /// Packet duration in ms for PCM (1 by default, as AES67 does).
    float packet_ms;
    uint32_t opus_bitrate_bps;
    float opus_frame_ms;
    /// 0 music, 1 speech, 2 lowest delay.
    uint32_t opus_application;
    /// Session name carried in the SDP; may be null.
    const char *name;
} SturdyAudioRtpStream;
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_rtp_stream_init(SturdyAudioRtpStream *stream);

typedef struct SturdyAudioRtpStats {
    uint64_t packets;           ///< sent, or received
    uint64_t bytes;             ///< sent (0 for a receiver)
    uint64_t packets_lost;      ///< receiver: never arrived in time; sender: lost according to the peer's reports
    uint64_t packets_late;
    uint64_t packets_duplicate;
    uint64_t packets_reordered;
    uint64_t packets_invalid;
    uint64_t concealed_frames;
    double jitter_ms;
    double round_trip_ms;       ///< sender: from the peer's receiver reports (0 until one arrives)
    float fraction_lost;        ///< sender: of the interval before the latest report
    uint64_t reports;           ///< RTCP reports heard from the other side
} SturdyAudioRtpStats;

/// Sends audio to `host:port` as it is written (a microphone, the engine's output, a file). `local_port` 0 picks one; `paced` holds writes back to the
/// stream's natural rate (for sending a file faster than real time).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_rtp_sender_create(const char *host, uint16_t port, const SturdyAudioRtpStream *stream, uint16_t local_port,
                                                                       SturdyBool paced, SturdyAudioRtpSender *out_sender);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_rtp_sender_write(SturdyAudioRtpSender sender, const float *interleaved, uint64_t frames);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_rtp_sender_flush(SturdyAudioRtpSender sender);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_rtp_sender_stats(SturdyAudioRtpSender sender, SturdyAudioRtpStats *out_stats);
/// The session description a receiver needs to join this stream.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_rtp_sender_sdp(SturdyAudioRtpSender sender, char *buffer, size_t capacity, size_t *out_length);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_rtp_sender_describe_json(SturdyAudioRtpSender sender, char *buffer, size_t capacity, size_t *out_length);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_rtp_sender_release(SturdyAudioRtpSender sender);

/// Receives a stream on a worker thread: packets are reordered inside `jitter_ms`, lost ones concealed (silence for PCM, the codec's own for Opus), and the
/// audio appears in a stream you play like any other (`sturdy_audio_rtp_receiver_stream` + `sturdy_audio_stream_play`). `port` 0 picks one;
/// `bind_address` may be null for all interfaces; `multicast_group` (may be null) joins a group. `engine_rate` is the rate the stream is delivered at.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_rtp_receiver_create(const char *bind_address, uint16_t port, const char *multicast_group, const SturdyAudioRtpStream *stream,
                                                                         uint32_t engine_rate, float jitter_ms, float cushion_ms, SturdyAudioRtpReceiver *out_receiver);
/// The received audio as a stream handle (shared with the receiver; release it independently).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_rtp_receiver_stream(SturdyAudioRtpReceiver receiver, SturdyAudioStream *out_stream);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_rtp_receiver_port(SturdyAudioRtpReceiver receiver, uint16_t *out_port);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_rtp_receiver_stats(SturdyAudioRtpReceiver receiver, SturdyAudioRtpStats *out_stats);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_rtp_receiver_describe_json(SturdyAudioRtpReceiver receiver, char *buffer, size_t capacity, size_t *out_length);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_rtp_receiver_release(SturdyAudioRtpReceiver receiver);

/// Sends one of the engine's outputs (the layout you gave it: stereo, 5.1, 7.1.4, ...) onto the network as it is produced. Create the system with a
/// second output (`SturdyAudioSystemOptions`) for this: the primary output belongs to the device, secondary outputs follow it.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_network_sink_start(SturdyEngine engine, uint32_t output, const char *host, uint16_t port, const SturdyAudioRtpStream *stream,
                                                                        SturdyAudioNetworkSink *out_sink);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_network_sink_sdp(SturdyAudioNetworkSink sink, char *buffer, size_t capacity, size_t *out_length);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_network_sink_describe_json(SturdyAudioNetworkSink sink, char *buffer, size_t capacity, size_t *out_length);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_network_sink_stop(SturdyAudioNetworkSink sink);

/// The playback devices of an audio system (backend name, device count, latency, whether it fell back to silence), as JSON.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_device_describe_json(SturdyEngine engine, char *buffer, size_t capacity, size_t *out_length);

/// How the raytraced acoustics behave (all of `RaycastAcousticsSettings`). Get the defaults with `sturdy_audio_acoustics_settings_init`, change what you
/// want, and apply with `sturdy_audio_acoustics_configure` (needs acoustics enabled with `sturdy_audio_enable_acoustics`).
typedef struct SturdyAudioAcousticsSettings {
    uint32_t struct_size;
    float max_distance;
    // Muffling (occlusion).
    SturdyBool muffling_enabled;
    float muffling_strength;
    float muffling_min_cutoff_hz;
    float muffling_max_cutoff_hz;
    uint32_t occlusion_rays;
    uint32_t diffraction_probes;
    // Directionality (sound arrives from where it last bounced).
    SturdyBool directionality_enabled;
    float directionality_bounce_blend;
    // Propagation delay.
    SturdyBool propagation_enabled;
    float speed_of_sound;
    float delay_scale;
    float max_delay_seconds;
    // Material bounces.
    SturdyBool bounces_enabled;
    uint32_t bounce_rays;
    uint32_t max_bounces;
    float bounce_gain;
    SturdyBool specular_paths;
    // The algorithmic room estimate that drives `sturdy_audio_enable_acoustics`'s reverb send (a physical reverb replaces it).
    SturdyBool reverb_enabled;
    uint32_t room_rays;
    float rt60_scale;
    float send_scale;
    // Doppler: 0 off, 1 pitch (resampling), 2 delay (the changing propagation delay bends the pitch).
    uint32_t doppler_mode;
    float doppler_factor;
} SturdyAudioAcousticsSettings;
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_acoustics_settings_init(SturdyAudioAcousticsSettings *settings);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_audio_acoustics_configure(SturdyEngine engine, const SturdyAudioAcousticsSettings *settings);

// ---------------------------------------------------------------------------------------------
// Model import, animation and animation graphs
// ---------------------------------------------------------------------------------------------
//
// `sturdy_model_import` loads glTF/GLB, FBX and OBJ into the same `SturdyGltfScene` the glTF functions above use,
// including skeletons, blend shapes and every animation the file carries. `sturdy_scene_spawn` then creates the
// entities with animation already wired up (skinned characters play, animated props move). Control playback per
// entity with the `sturdy_animation_*` calls; animation can also come from separate files (Mixamo, BVH mocap) and be
// retargeted onto a character.

/// Imports a model file of any supported format, chosen from its extension: `.gltf`/`.glb`, `.fbx`, `.obj`.
/// Same ownership and release rules as `sturdy_gltf_import`; the handle works with every `sturdy_gltf_*` call.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_model_import(SturdyEngine engine,
                                                            const char *source,
                                                            SturdyAsset shader,
                                                            SturdyGltfScene *out_scene);

/// Returns how many animation clips the imported scene carries.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_scene_clip_count(SturdyGltfScene scene, uint32_t *out_count);

/// Reads the name of clip `index`. See the string-output convention above.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_scene_clip_name(SturdyGltfScene scene,
                                                               uint32_t index,
                                                               char *buffer,
                                                               size_t capacity,
                                                               size_t *out_length);

/// Reads the length of clip `index` in seconds.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_scene_clip_duration(SturdyGltfScene scene,
                                                                   uint32_t index,
                                                                   float *out_seconds);

/// How `sturdy_scene_spawn` places and starts a scene.
typedef struct SturdySpawnOptions {
    /// Set to `sizeof(SturdySpawnOptions)`.
    uint32_t struct_size;
    /// Start playing as soon as the entities exist.
    SturdyBool auto_play;
    /// Loop the starting clip.
    SturdyBool loop;
    uint16_t reserved;
    /// Playback speed multiplier.
    float speed;
    /// Clip to start with, or null for the file's first.
    const char *initial_clip;
    /// Column-major 4x4 transform applied on top of the file's own placement (identity to keep it as authored).
    float transform[16];
} SturdySpawnOptions;

/// Fills `options` with the defaults: auto-play, looping, speed 1, first clip, identity transform.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_spawn_options_init(SturdySpawnOptions *options);

/// Spawns every model and light of the scene with its animation wired up: skinned characters get a private
/// deformable copy and an animator, blend-shape meshes likewise, and plain animated nodes follow the file's node
/// animation. `sturdy_gltf_spawn_all` is this with default options.
///
/// @param options Null for the defaults.
/// @param out_entities Optional array receiving the created entities (renderers first, then lights).
/// @param capacity Length of `out_entities`.
/// @param out_count Receives how many entities were created (may exceed `capacity`). May be null.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_scene_spawn(SturdyEngine engine,
                                                           SturdyGltfScene scene,
                                                           const SturdySpawnOptions *options,
                                                           SturdyEntity *out_entities,
                                                           uint32_t capacity,
                                                           uint32_t *out_count);

/// Starts the named clip from its beginning on an animated entity (a character or a node of an animated prop).
/// Fails with `STURDY_ERROR_NOT_AVAILABLE` when the entity has no clip of that name or no animation.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_animation_play(SturdyEngine engine,
                                                              SturdyEntity entity,
                                                              const char *clip_name,
                                                              SturdyBool loop,
                                                              float speed);

/// Scales playback speed (1 = authored speed, 0 freezes, negative runs backwards where supported).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_animation_set_speed(SturdyEngine engine,
                                                                   SturdyEntity entity,
                                                                   float speed);

/// Pauses or resumes the entity's animation.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_animation_set_playing(SturdyEngine engine,
                                                                     SturdyEntity entity,
                                                                     SturdyBool playing);

/// Returns how many clips the entity can play by name.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_animation_clip_count(SturdyEngine engine,
                                                                    SturdyEntity entity,
                                                                    uint32_t *out_count);

/// Reads the name of the entity's clip `index`. See the string-output convention above.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_animation_clip_name(SturdyEngine engine,
                                                                   SturdyEntity entity,
                                                                   uint32_t index,
                                                                   char *buffer,
                                                                   size_t capacity,
                                                                   size_t *out_length);

/// Makes the entity's animation graph-driven. `graph_json` (`graph_length` bytes, or 0 for null-terminated) is an
/// animation graph document: parameters, clip/blend/additive/state-machine nodes, layers with joint masks and root
/// motion. Clips are referenced by name from the entity's own clips (add more first with
/// `sturdy_animation_adopt`). On failure the error message says what is wrong with the document.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_animation_graph_attach(SturdyEngine engine,
                                                                      SturdyEntity entity,
                                                                      const char *graph_json,
                                                                      size_t graph_length);

/// Sets a float/int graph parameter. Unknown names are ignored.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_animation_graph_set_float(SturdyEngine engine,
                                                                         SturdyEntity entity,
                                                                         const char *name,
                                                                         float value);

/// Sets a bool graph parameter.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_animation_graph_set_bool(SturdyEngine engine,
                                                                        SturdyEntity entity,
                                                                        const char *name,
                                                                        SturdyBool value);

/// Fires a trigger parameter (it resets once a transition consumes it).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_animation_graph_trigger(SturdyEngine engine,
                                                                       SturdyEntity entity,
                                                                       const char *name);

/// Reads the name of the graph's current state-machine state. See the string-output convention above.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_animation_graph_state(SturdyEngine engine,
                                                                     SturdyEntity entity,
                                                                     char *buffer,
                                                                     size_t capacity,
                                                                     size_t *out_length);

/// Animation loaded from a file on its own (BVH mocap, or glTF/FBX with no mesh such as Mixamo downloads).
/// Owned: valid until `sturdy_animation_set_release`.
typedef struct SturdyAnimationSet {
    uint64_t token;
} SturdyAnimationSet;

/// Loads only the animation from `.bvh`, `.gltf`/`.glb` or `.fbx`.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_animation_set_import(SturdyEngine engine,
                                                                    const char *source,
                                                                    SturdyAnimationSet *out_set);

/// Releases an animation set. Clips already adopted by entities keep working.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_animation_set_release(SturdyAnimationSet set);

/// Returns how many clips the set holds.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_animation_set_clip_count(SturdyAnimationSet set, uint32_t *out_count);

/// Reads the name of clip `index` of the set. See the string-output convention above.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_animation_set_clip_name(SturdyAnimationSet set,
                                                                       uint32_t index,
                                                                       char *buffer,
                                                                       size_t capacity,
                                                                       size_t *out_length);

/// Retargets every clip of the set onto the entity's skeleton (by bone name when the rigs match, through a humanoid
/// mapping otherwise) and adds them to the entity so `sturdy_animation_play` can play them.
///
/// @param out_added Receives how many clips were added. May be null.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_animation_adopt(SturdyEngine engine,
                                                               SturdyEntity entity,
                                                               SturdyAnimationSet set,
                                                               uint32_t *out_added);

/// Adds a two-bone IK constraint (a leg onto the ground, a hand onto a prop), solved every frame after the
/// animation. Joints are named as in the skeleton; `pole` is the model-space direction the knee/elbow bends toward
/// (zero = keep the animated bend).
///
/// @param out_index Receives the constraint index for `sturdy_animation_ik_set_target`.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_animation_ik_add_two_bone(SturdyEngine engine,
                                                                         SturdyEntity entity,
                                                                         const char *root_joint,
                                                                         const char *mid_joint,
                                                                         const char *tip_joint,
                                                                         const float pole[3],
                                                                         uint32_t *out_index);

/// Moves a two-bone IK constraint's target (model space) and sets its blend weight (0 = off, 1 = fully solved).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_animation_ik_set_target(SturdyEngine engine,
                                                                       SturdyEntity entity,
                                                                       uint32_t index,
                                                                       const float target[3],
                                                                       float weight);

/// Adds a look-at constraint (head tracking): the joint's `forward_axis` (local) turns toward the target, limited to
/// `max_angle_degrees` from the animated direction.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_animation_look_at_add(SturdyEngine engine,
                                                                     SturdyEntity entity,
                                                                     const char *joint,
                                                                     const float forward_axis[3],
                                                                     float max_angle_degrees,
                                                                     uint32_t *out_index);

/// Moves a look-at constraint's target (model space) and sets its blend weight.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_animation_look_at_set_target(SturdyEngine engine,
                                                                            SturdyEntity entity,
                                                                            uint32_t index,
                                                                            const float target[3],
                                                                            float weight);

// ---------------------------------------------------------------------------------------------
// Async tasks
// ---------------------------------------------------------------------------------------------

/// A running background task.
///
/// Owned like `SturdyGltfScene`, not scope-bound: it stays valid until `sturdy_async_release`.
/// Releasing does **not** cancel the task — there is no cancellation — it only says you are done
/// observing it. A task whose handle has been released still runs to completion, so whatever its
/// `user_data` points at must stay alive until the task itself finishes.
typedef struct SturdyTask {
    uint64_t token;
} SturdyTask;

/// How much work a task represents, which decides where the scheduler puts it.
typedef enum SturdyTaskWeight {
    /// Short work. Queued where latency matters more than throughput.
    STURDY_TASK_LIGHT = 0,
    /// Long work. Kept off the lanes that short tasks depend on, so one heavy job cannot stall a
    /// frame's worth of small ones.
    STURDY_TASK_HEAVY = 1,
    STURDY_TASK_WEIGHT_FORCE_U32 = 0x7fffffff
} SturdyTaskWeight;

/// Body of a background task.
///
/// Runs on a scheduler worker thread, not the thread that spawned it. Must not unwind.
///
/// Nothing in this ABI is safe to call concurrently with the engine's own frame from a worker
/// thread — the ECS and renderer entry points assume the caller is the thread the engine handed a
/// handle to. Use tasks for work that does not touch the engine (loading, decoding, pathfinding,
/// network), publish the result somewhere your game logic reads, and apply it from a system or
/// frame callback.
typedef void(STURDY_ABI_CALL *SturdyTaskFn)(void *user_data);

/// Reports whether the engine's task scheduler is running.
///
/// It starts on first use — the first frame or the first `sturdy_async_spawn` — so this reads false
/// before then.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_async_is_running(SturdyBool *out_running);

/// Returns how many worker threads the scheduler has.
///
/// Zero when it is not running. Useful for sizing your own work splitting to the machine.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_async_worker_count(uint32_t *out_count);

/// Reports whether the calling thread is a scheduler worker.
///
/// Worth checking before doing anything that blocks: blocking a worker starves the pool it belongs
/// to.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_async_is_worker_thread(SturdyBool *out_worker);

/// Runs `task` on a background thread.
///
/// Starts the scheduler if it is not already running.
///
/// @param task Body to run. Must not be null and must not unwind.
/// @param user_data Passed to `task` untouched. Must stay alive until the task completes, which is
///        not the same as until the handle is released.
/// @param weight Whether this is short or long work.
/// @param out_task Receives the task handle. May be null if you never need to observe it — the
///        task still runs, and nothing needs releasing.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_async_spawn(SturdyTaskFn task,
                                                           void *user_data,
                                                           SturdyTaskWeight weight,
                                                           SturdyTask *out_task);

/// Reports whether a task has finished.
///
/// The non-blocking way to observe one: poll this from your frame callback rather than waiting.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_async_is_done(SturdyTask task, SturdyBool *out_done);

/// Blocks until a task finishes.
///
/// Reports `STURDY_ERROR_BUSY` when called from a scheduler worker thread. Waiting there can
/// deadlock — the task you are waiting for may be queued behind you on the very pool you are
/// occupying — so it is refused rather than risked.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_async_wait(SturdyTask task);

/// Releases a task handle.
///
/// Does not cancel or wait. Releasing before the task finishes is fine and is the normal thing to
/// do for fire-and-forget work; the task keeps running.
///
/// Releasing twice reports `STURDY_ERROR_HANDLE_EXPIRED`, since task tokens are never reused.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_async_release(SturdyTask task);

// ---------------------------------------------------------------------------------------------
// UI
// ---------------------------------------------------------------------------------------------

/// How an element sizes itself along one axis.
typedef enum SturdyUiSizing {
    /// Shrink to fit the children.
    STURDY_UI_SIZING_FIT = 0,
    /// Expand to fill the parent, sharing the space with other growing siblings.
    STURDY_UI_SIZING_GROW = 1,
    /// Exactly `value` pixels.
    STURDY_UI_SIZING_FIXED = 2,
    /// A fraction of the parent, where `value` is 0..1.
    STURDY_UI_SIZING_PERCENT = 3,
    STURDY_UI_SIZING_FORCE_U32 = 0x7fffffff
} SturdyUiSizing;

/// Which way an element stacks its children.
typedef enum SturdyUiDirection {
    STURDY_UI_DIRECTION_LEFT_TO_RIGHT = 0,
    STURDY_UI_DIRECTION_TOP_TO_BOTTOM = 1,
    STURDY_UI_DIRECTION_FORCE_U32 = 0x7fffffff
} SturdyUiDirection;

/// One element in the layout tree.
///
/// A deliberately small slice of what the engine's C++ `ElementDecl` can express — enough for
/// panels, rows, columns and spacing. Borders, clipping, floating elements and per-element cursors
/// are not exposed yet.
///
/// Initialize with `sturdy_ui_element_init` before setting fields.
typedef struct SturdyUiElement {
    /// Set to `sizeof(SturdyUiElement)`.
    uint32_t struct_size;

    SturdyUiSizing width_kind;
    float width_value;
    SturdyUiSizing height_kind;
    float height_value;

    float padding_left;
    float padding_right;
    float padding_top;
    float padding_bottom;

    /// Space between children, in pixels.
    float child_gap;
    SturdyUiDirection direction;

    /// Background, as non-linear sRGB with straight alpha. Fully transparent by default.
    float background[4];
    /// Corner radii: top-left, top-right, bottom-left, bottom-right.
    float corner_radius[4];

    /// Stable identifier, or null for an unnamed element. Needed for `sturdy_ui_hovered` and
    /// `sturdy_ui_clicked`, which address elements by id.
    const char *id;

    /// Smallest and largest size of a `Fit` or `Grow` axis, in pixels (CSS `min-width`, `max-width`, `min-height`, `max-height`). A
    /// minimum of 0 and a maximum of 0 (the initialized state) mean no limit; both are ignored for `Fixed` and `Percent`.
    float width_min;
    float width_max;
    float height_min;
    float height_max;
} SturdyUiElement;

/// How text is drawn.
typedef struct SturdyUiTextStyle {
    /// Set to `sizeof(SturdyUiTextStyle)`.
    uint32_t struct_size;
    /// Font registered with `sturdy_ui_register_font`.
    uint32_t font_id;
    uint32_t font_size;
    uint32_t reserved;
    /// Non-linear sRGB with straight alpha.
    float color[4];
    /// Bits: 1 underline, 2 overline, 4 line-through (CSS `text-decoration-line`). 0 for none.
    uint32_t decoration_lines;
    /// 0 solid, 1 dashed, 2 dotted, 3 double.
    uint32_t decoration_style;
    /// Pixels; 0 picks one from the font size.
    float decoration_thickness;
    /// Non-zero: `decoration_color` (sRGB, straight alpha) instead of the text's own color.
    SturdyBool has_decoration_color;
    float decoration_color[4];
    /// Non-zero: a hard shadow (CSS `text-shadow` without the blur): the text again under itself, moved by `shadow_offset` pixels, in `shadow_color`.
    SturdyBool shadow_enabled;
    float shadow_offset[2];
    float shadow_color[4];
} SturdyUiTextStyle;

/// Fills an element declaration with defaults: fit sizing, no padding, transparent, left-to-right.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_ui_element_init(SturdyUiElement *element);

/// Fills a text style with defaults: font 0, 16px, opaque white.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_ui_text_style_init(SturdyUiTextStyle *style);

/// Loads a font file and registers it under `font_id`.
///
/// Text draws nothing until a font is registered, so do this once during
/// `on_engine_initialized`. `font_id` 0 is the default the text style starts with.
///
/// @param source Path to a TTF or OTF file.
/// @param font_id Identifier to register it under.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_ui_register_font(SturdyEngine engine,
                                                                const char *source,
                                                                uint32_t font_id);

/// How UI units map onto the framebuffer.
typedef enum SturdyUiScaleMode {
    /// One UI unit covers `sturdy_window_content_scale` pixels, so the UI keeps its physical size on
    /// every display and text stays sharp. The default.
    STURDY_UI_SCALE_MODE_CONTENT_SCALE = 0,
    /// One UI unit is one framebuffer pixel, whatever the display scale.
    STURDY_UI_SCALE_MODE_RAW_PIXELS = 1,
    STURDY_UI_SCALE_MODE_FORCE_U32 = 0x7fffffff
} SturdyUiScaleMode;

/// Chooses how UI units map onto the framebuffer. Takes effect at the next `sturdy_ui_begin`.
///
/// @return `STURDY_ERROR_INVALID_ARGUMENT` for an unknown mode.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_ui_set_scale_mode(SturdyEngine engine, SturdyUiScaleMode mode);

/// Opens a UI frame, to be built and then closed with `sturdy_ui_end`.
///
/// Call this from `request_render_frame` before building any UI. It readies the UI renderer,
/// starts a layout pass sized to the surface, and picks up this frame's pointer state so hover and
/// click queries work.
///
/// Between begin and end, the ABI holds an open layout. Build the tree, then call `sturdy_ui_end`
/// on every path — including when you decide not to render the frame — or the next frame's begin
/// reports `STURDY_ERROR_BUSY`.
///
/// @param input This frame's input, as handed to `request_render_frame`.
/// @return `STURDY_ERROR_NOT_AVAILABLE` if the UI renderer could not be created, which is not
///         fatal — skip UI for this frame and try again next.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_ui_begin(SturdyEngine engine,
                                                        const SturdyFrameInput *input);

/// Closes the UI frame and attaches the result to `frame` as an overlay.
///
/// Every element opened with `sturdy_ui_begin_element` must be closed first.
///
/// @param frame The frame being configured, as handed to `request_render_frame`. Pass a zeroed
///        handle to discard the UI instead of drawing it.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_ui_end(SturdyEngine engine, SturdyFrame frame);

/// Opens an element. Children declared until the matching `sturdy_ui_end_element` go inside it.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_ui_begin_element(SturdyEngine engine,
                                                                const SturdyUiElement *element);

/// Closes the most recently opened element.
///
/// Reports `STURDY_ERROR_INVALID_ARGUMENT` if nothing is open, rather than unbalancing the tree.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_ui_end_element(SturdyEngine engine);

// ---------------------------------------------------------------------------------------------------------------------------------
// UI effects, corner shapes and layers
//
// A UI effect is a shader effect on a whole element: everything the element draws, its children included, goes through it and is
// composited back where the element was. Blur, shadows, glows, outlines, gradients (in any CSS color space), frosted glass and
// arbitrary multi-pass user shaders are all effects. Make one, name it in `SturdyUiElementExtras::effect`, release it when done.
// An effect must be finished (all its passes added, its options set) before the first frame that uses it.
//
// A *layer* hoists an element into a later pass of the frame, so that effects there can read what the lower layers drew (the
// `STURDY_UI_EFFECT_INPUT_BACKDROP` input): frosted glass is the usual case. `sturdy_ui_end` attaches one overlay per layer.
// ---------------------------------------------------------------------------------------------------------------------------------

/// Handle to a UI effect. 0 is "no effect".
typedef struct SturdyUiEffect {
    uint64_t id;
} SturdyUiEffect;

/// Which ready-made effect `sturdy_ui_effect_create` builds, and what `values` / `color` mean for it.
typedef enum SturdyUiEffectKind {
    /// values: brightness, contrast, saturation, grayscale, sepia, invert, hue (radians), opacity. The defaults change nothing.
    STURDY_UI_EFFECT_COLOR_ADJUST = 0,
    /// color: multiplies the element's color and alpha.
    STURDY_UI_EFFECT_TINT = 1,
    /// values[0]: sigma in pixels.
    STURDY_UI_EFFECT_BLUR = 2,
    /// values[0]: sigma in pixels. A cheap wide blur (mip chain); use for large radii.
    STURDY_UI_EFFECT_FAST_BLUR = 3,
    /// values: offset x, offset y, blur sigma, strength; color.
    STURDY_UI_EFFECT_DROP_SHADOW = 4,
    /// values: sigma, strength; color.
    STURDY_UI_EFFECT_GLOW = 5,
    /// values: width, offset (the gap between the element and the ring); color.
    STURDY_UI_EFFECT_OUTLINE = 6,
    /// values: offset x, offset y, blur sigma, strength; color.
    STURDY_UI_EFFECT_INSET_SHADOW = 7,
    /// values: blur radius in pixels, tint strength, saturation; color is the tint. Reads the backdrop: set `layer` to 1 or more.
    STURDY_UI_EFFECT_FROSTED_GLASS = 8,
    /// No shader work: only puts the element in `options.layer`.
    STURDY_UI_EFFECT_LAYER = 9,
    /// values[0]: angle in radians (0 runs left to right, growing clockwise). Needs stops; the element's own background is the shape.
    STURDY_UI_EFFECT_LINEAR_GRADIENT = 10,
    /// values: center x, center y (0..1), radius (fraction of the longer side). Needs stops.
    STURDY_UI_EFFECT_RADIAL_GRADIENT = 11,
    /// values: center x, center y (0..1), start angle in radians. Needs stops.
    STURDY_UI_EFFECT_CONIC_GRADIENT = 12,
    /// values: translate x, translate y (pixels), angle (radians, clockwise), scale x, scale y, origin x, origin y (0..1 across the box). A
    /// visual transform: layout and hit testing are unchanged. It draws anywhere on the surface unless `options.outset` bounds it.
    STURDY_UI_EFFECT_TRANSFORM = 13,
    /// values: top, right, bottom, left (pixels), corner radius (pixels). CSS `clip-path: inset()`.
    STURDY_UI_EFFECT_CLIP_INSET = 14,
    /// values: radius (pixels), center x, center y (0..1 across the box). CSS `clip-path: circle()`.
    STURDY_UI_EFFECT_CLIP_CIRCLE = 15,
    /// values: radius x, radius y (pixels), center x, center y (0..1). CSS `clip-path: ellipse()`.
    STURDY_UI_EFFECT_CLIP_ELLIPSE = 16,
    /// values: three to six points as x, y pairs (0..1 across the box); `value_count` is how many numbers are set (6..12).
    STURDY_UI_EFFECT_CLIP_POLYGON = 17,
    /// values: angle (radians, clockwise from left to right), alpha at start, alpha at end, start, end (0..1 along the line), invert (0 or 1).
    /// CSS `mask-image: linear-gradient()` in alpha.
    STURDY_UI_EFFECT_MASK_LINEAR = 18,
    /// values: use luminance (0 or 1), invert (0 or 1); `texture`: a renderer texture id stretched across the box. CSS `mask-image: url()`.
    STURDY_UI_EFFECT_MASK_IMAGE = 19,
    STURDY_UI_EFFECT_KIND_FORCE_U32 = 0x7fffffff
} SturdyUiEffectKind;

/// CSS color spaces (CSS Color Module 4). Colors are straight-alpha with components in the space's own reference ranges: sRGB-style
/// spaces 0..1, HSL/HWB saturation, lightness, whiteness and blackness 0..100, hue in degrees, Lab L 0..100, Oklab L 0..1.
typedef enum SturdyUiColorSpace {
    STURDY_UI_COLOR_SPACE_SRGB = 0,
    STURDY_UI_COLOR_SPACE_SRGB_LINEAR = 1,
    STURDY_UI_COLOR_SPACE_DISPLAY_P3 = 2,
    STURDY_UI_COLOR_SPACE_DISPLAY_P3_LINEAR = 3,
    STURDY_UI_COLOR_SPACE_A98_RGB = 4,
    STURDY_UI_COLOR_SPACE_PROPHOTO_RGB = 5,
    STURDY_UI_COLOR_SPACE_REC2020 = 6,
    STURDY_UI_COLOR_SPACE_XYZ_D50 = 7,
    STURDY_UI_COLOR_SPACE_XYZ_D65 = 8,
    STURDY_UI_COLOR_SPACE_LAB = 9,
    /// The default for blending and gradients.
    STURDY_UI_COLOR_SPACE_OKLAB = 10,
    STURDY_UI_COLOR_SPACE_HSL = 11,
    STURDY_UI_COLOR_SPACE_HWB = 12,
    STURDY_UI_COLOR_SPACE_LCH = 13,
    STURDY_UI_COLOR_SPACE_OKLCH = 14,
    STURDY_UI_COLOR_SPACE_FORCE_U32 = 0x7fffffff
} SturdyUiColorSpace;

/// How the hue travels between two colors in a polar space (HSL, HWB, LCH, OKLCH).
typedef enum SturdyUiHueMethod {
    STURDY_UI_HUE_SHORTER = 0,
    STURDY_UI_HUE_LONGER = 1,
    STURDY_UI_HUE_INCREASING = 2,
    STURDY_UI_HUE_DECREASING = 3,
    STURDY_UI_HUE_FORCE_U32 = 0x7fffffff
} SturdyUiHueMethod;

/// How an effect's finished image is laid over what is already drawn.
typedef enum SturdyUiEffectComposite {
    /// Premultiplied source-over: the way to put a shaded widget on a background.
    STURDY_UI_EFFECT_COMPOSITE_NORMAL = 0,
    /// Adds the result: glow, light.
    STURDY_UI_EFFECT_COMPOSITE_ADDITIVE = 1,
    /// Multiplies the destination by the result: shadows, vignettes.
    STURDY_UI_EFFECT_COMPOSITE_MULTIPLY = 2,
    /// Overwrites the destination inside the region, so a transparent result cuts a hole.
    STURDY_UI_EFFECT_COMPOSITE_REPLACE = 3,
    STURDY_UI_EFFECT_COMPOSITE_FORCE_U32 = 0x7fffffff
} SturdyUiEffectComposite;

/// One color stop of a gradient, any number of them, in ascending position. (`sturdy_ui_gradient_create` builds the same gradients
/// with every shape and per-stop easing.)
typedef struct SturdyUiGradientStop {
    /// Straight alpha, components in `space`.
    float color[4];
    /// 0..1 along the gradient.
    float position;
    SturdyUiColorSpace space;
    /// Non-zero: the stretch from this stop to the next mixes in `toward_space` / `toward_hue` instead of the gradient's own space.
    SturdyBool has_toward_next;
    SturdyUiColorSpace toward_space;
    SturdyUiHueMethod toward_hue;
} SturdyUiGradientStop;

/// Applied on top of any effect, library or custom. Initialize with `sturdy_ui_effect_options_init`.
typedef struct SturdyUiEffectOptions {
    /// Set to `sizeof(SturdyUiEffectOptions)`.
    uint32_t struct_size;
    SturdyUiEffectComposite composite;
    /// Multiplies the composited result, 0..1.
    float opacity;
    /// Pixels the result may spread beyond the element's own box: left, right, top, bottom. All zero keeps a library effect's own
    /// (a blur or shadow sizes itself); a custom effect that draws outside its element must set it.
    float outset[4];
    /// Non-zero (the default): the result is drawn only inside the element's box plus the outset.
    SturdyBool clip_to_bounds;
    /// 0 draws the element in place; 1 and up hoist it (top-level elements only) into a later pass of the frame.
    uint32_t layer;
    /// Mips made of the element's content for `GROUP_CONTENT` inputs read at several scales: 1 none, 0 the whole chain.
    uint32_t content_mip_levels;
} SturdyUiEffectOptions;

/// Describes a ready-made effect.
typedef struct SturdyUiEffectDesc {
    /// Set to `sizeof(SturdyUiEffectDesc)`.
    uint32_t struct_size;
    SturdyUiEffectKind kind;
    /// Numbers for the kind (see `SturdyUiEffectKind`). Unused entries are ignored.
    float values[16];
    /// How many of `values` are set (the clip polygon reads it); `sturdy_ui_effect_desc_init` sets 8.
    uint32_t value_count;
    /// A renderer texture id, for `STURDY_UI_EFFECT_MASK_IMAGE`.
    uint64_t texture;
    /// Straight alpha, components in `color_space`, for the kinds that take a color.
    float color[4];
    SturdyUiColorSpace color_space;
    /// Gradients only: the color space the stops are mixed in, and how the hue travels in a polar one. Zero-initialized memory
    /// would mean sRGB; `sturdy_ui_effect_desc_init` sets Oklab.
    SturdyUiColorSpace interpolation_space;
    SturdyUiHueMethod interpolation_hue;
    /// Gradients only: `stop_count` stops (any number), or null.
    const SturdyUiGradientStop *stops;
    uint32_t stop_count;
} SturdyUiEffectDesc;

/// What one input of an effect pass is.
typedef enum SturdyUiEffectInputKind {
    /// What the element and everything inside it drew, as premultiplied RGBA at the element's pixel size.
    STURDY_UI_EFFECT_INPUT_GROUP_CONTENT = 0,
    /// The image an earlier pass of this effect wrote (`pass`).
    STURDY_UI_EFFECT_INPUT_PASS_OUTPUT = 1,
    /// A renderer texture the application owns (`texture`).
    STURDY_UI_EFFECT_INPUT_TEXTURE = 2,
    /// What is already drawn behind the element: the scene and the lower layers. Needs the element to be in a layer above the first.
    STURDY_UI_EFFECT_INPUT_BACKDROP = 3,
    STURDY_UI_EFFECT_INPUT_KIND_FORCE_U32 = 0x7fffffff
} SturdyUiEffectInputKind;

/// One texture a pass samples: the first is `Texture2D sourceTexture` in the pass's Slang shader, the rest `extraTexture0`, ...
typedef struct SturdyUiEffectInput {
    SturdyUiEffectInputKind kind;
    /// `PASS_OUTPUT`: index of the earlier pass.
    uint32_t pass;
    /// `TEXTURE`: a renderer texture id.
    uint64_t texture;
    /// The mip levels the shader sees: from `base_mip`, `mip_count` of them (0 = the rest). `GROUP_CONTENT` and `PASS_OUTPUT` only.
    uint32_t base_mip;
    uint32_t mip_count;
} SturdyUiEffectInput;

/// One pass of a custom effect: a fragment shader drawn over a full-target triangle. The shader file (Slang) defines `vertexMain` and
/// `fragmentMain` (or `fragment_entry_point`), declares its inputs as above, and one `[[push_constant]]` block that starts with the
/// engine's 48-byte `UiEffectConstants` (see `Shaders/sturdy_common.slang`) followed by `parameters`. Initialize with
/// `sturdy_ui_effect_pass_init`.
typedef struct SturdyUiEffectPass {
    /// Set to `sizeof(SturdyUiEffectPass)`.
    uint32_t struct_size;
    /// For diagnostics; may be null.
    const char *label;
    const char *shader_path;
    const char *module_name;
    /// Null for "fragmentMain".
    const char *fragment_entry_point;
    const SturdyUiEffectInput *inputs;
    uint32_t input_count;
    /// How every input is sampled: non-zero bilinear (the default) or nearest; trilinear between mips or nearest mip.
    SturdyBool linear_filter;
    SturdyBool linear_mips;
    /// Non-zero: `linear_filter` is the minification filter only and `linear_mag_filter` the magnification filter; zero: `linear_filter` is both.
    SturdyBool separate_mag_filter;
    SturdyBool linear_mag_filter;
    /// 0 clamp, 1 repeat, 2 mirror, 3 border: the horizontal mode, and the vertical one too unless `separate_address_v` is non-zero.
    uint32_t address;
    SturdyBool separate_address_v;
    uint32_t address_v;
    float lod_bias;
    float min_lod;
    float max_lod;
    float max_anisotropy;
    /// A `SturdyFormat` value for the pass's target, or 0 for half-float RGBA.
    uint32_t output_format;
    /// Target size relative to the element's pixel size (0.5 = half width and height).
    float output_scale;
    /// Mips to allocate for the target: 1 none, 0 the whole chain.
    uint32_t output_mip_levels;
    /// How a lower mip is made: 0 box, 1 tent.
    uint32_t output_mip_filter;
    /// Pushed after the engine's 48-byte prefix: a multiple of 4 bytes, at most 80.
    const void *parameters;
    uint32_t parameter_size;
} SturdyUiEffectPass;

/// Per-element additions to `SturdyUiElement`: an effect, per-corner shapes. Initialize with `sturdy_ui_element_extras_init`.
typedef struct SturdyUiElementExtras {
    /// Set to `sizeof(SturdyUiElementExtras)`.
    uint32_t struct_size;
    /// 0 for none: the element and everything inside it is drawn through it.
    SturdyUiEffect effect;
    /// Profile of each corner, in the order of `SturdyUiElement::corner_radius`: 1 round (the default), 2 squircle, 0 bevel, -1 scoop,
    /// +infinity square, -infinity notch, or any CSS `superellipse(k)`. The corner's size is still the radius.
    float corner_shape[4];
    /// Non-zero: the border has a color and style per edge (left, right, top, bottom), drawn from `border_edge_color` / `border_edge_style`
    /// with the widths in `border_edge_width`. Colors are 4 floats per edge (r, g, b, a: left, right, top, bottom), straight-alpha sRGB; styles are 0 solid, 1 dashed, 2 dotted, 3 double.
    SturdyBool has_border_edges;
    float border_edge_color[16];
    uint32_t border_edge_style[4];
    float border_edge_width[4];
    /// Non-zero: edge-aware layout. The element's padding grows just enough that a child's corner stays inside its rounded, bevelled, scooped
    /// or notched corners; the declared padding is a floor.
    SturdyBool inset_for_corners;
    /// Clipping. `clip_horizontal` / `clip_vertical` clip (and make scrollable) the element's overflow to its rectangle. `clip_follow_corners` cuts it
    /// to the element's own rounded, bevelled, scooped or notched corners (CSS `overflow: hidden` with `border-radius`); `clip_path` is a clip
    /// effect (`STURDY_UI_EFFECT_CLIP_*`) the element and everything in it is cut to, whatever its shape. Shaped clips cost an off-screen pass.
    SturdyBool clip_horizontal;
    SturdyBool clip_vertical;
    SturdyBool clip_follow_corners;
    SturdyUiEffect clip_path;
} SturdyUiElementExtras;

STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_ui_effect_options_init(SturdyUiEffectOptions *options);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_ui_effect_desc_init(SturdyUiEffectDesc *desc);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_ui_effect_pass_init(SturdyUiEffectPass *pass);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_ui_element_extras_init(SturdyUiElementExtras *extras);

/// Builds a ready-made effect. `options` may be null for the defaults.
///
/// @return `STURDY_ERROR_INVALID_ARGUMENT` (the reason is in `sturdy_last_error_message`) for an unknown kind or color space, or a
///         gradient with no stops.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_ui_effect_create(const SturdyUiEffectDesc *desc,
                                                                const SturdyUiEffectOptions *options,
                                                                SturdyUiEffect *out_effect);

/// The shape of a gradient built with `sturdy_ui_gradient_create`.
typedef enum SturdyUiGradientShape {
    /// `angle` (0 = left to right, growing clockwise), or `start` to `end` with `two_point`.
    STURDY_UI_GRADIENT_LINEAR = 0,
    /// Starts on the center line and mirrors outward to both sides. Angle or two points, as linear.
    STURDY_UI_GRADIENT_LINEAR_REFLECTED = 1,
    /// `center`, `radius` (fraction of the longer side).
    STURDY_UI_GRADIENT_RADIAL = 2,
    /// `center`, `radii` (fractions of width and height), `rotation`.
    STURDY_UI_GRADIENT_ELLIPTICAL = 3,
    /// `center`, `angle` is the start angle.
    STURDY_UI_GRADIENT_CONIC = 4,
    /// `center`, `radii`, `rotation`: Manhattan distance.
    STURDY_UI_GRADIENT_DIAMOND = 5,
    /// `center`, `radii`, `rotation`: Chebyshev distance (nested rectangles).
    STURDY_UI_GRADIENT_SQUARE = 6,
    /// `center`, `radius` per turn, `rotation` is the start angle. Repeats by default.
    STURDY_UI_GRADIENT_SPIRAL_CW = 7,
    STURDY_UI_GRADIENT_SPIRAL_CCW = 8,
    /// Exactly 4 nodes: top left, top right, bottom left, bottom right (positions ignored).
    STURDY_UI_GRADIENT_BILINEAR = 9,
    /// Exactly 3 nodes with positions.
    STURDY_UI_GRADIENT_BARYCENTRIC = 10,
    /// Any number of nodes with positions, blended by inverse distance to `power`.
    STURDY_UI_GRADIENT_FREEFORM = 11,
    /// `mesh_rows` x `mesh_columns` nodes, row-major, joined by bicubic patches.
    STURDY_UI_GRADIENT_MESH = 12,
    /// The distance inward from the element's own edge: `reach_px` (0 = half the shorter side), `max_size_px`.
    STURDY_UI_GRADIENT_SHAPED = 13,
    STURDY_UI_GRADIENT_SHAPE_FORCE_U32 = 0x7fffffff
} SturdyUiGradientShape;

/// What happens past the ends of the gradient.
typedef enum SturdyUiGradientSpread {
    STURDY_UI_GRADIENT_SPREAD_PAD = 0,
    /// Sawtooth: the ramp starts over.
    STURDY_UI_GRADIENT_SPREAD_REPEAT = 1,
    /// Triangle wave: the ramp runs back.
    STURDY_UI_GRADIENT_SPREAD_REFLECT = 2,
    STURDY_UI_GRADIENT_SPREAD_FORCE_U32 = 0x7fffffff
} SturdyUiGradientSpread;

/// How the progress between two stops is shaped before the colors are mixed.
typedef enum SturdyUiGradientEasing {
    STURDY_UI_GRADIENT_EASE_LINEAR = 0,
    STURDY_UI_GRADIENT_EASE_SMOOTHSTEP = 1,
    STURDY_UI_GRADIENT_EASE_SINE = 2,
    STURDY_UI_GRADIENT_EASE_CUBIC = 3,
    /// CSS `cubic-bezier(x1, y1, x2, y2)` with the stop's `bezier`.
    STURDY_UI_GRADIENT_EASE_CUBIC_BEZIER = 4,
    /// The first color until the middle of the stretch, then the second.
    STURDY_UI_GRADIENT_EASE_STEP = 5,
    STURDY_UI_GRADIENT_EASE_CUBIC_IN = 6,
    STURDY_UI_GRADIENT_EASE_CUBIC_OUT = 7,
    STURDY_UI_GRADIENT_EASE_FORCE_U32 = 0x7fffffff
} SturdyUiGradientEasing;

/// Procedural noise that perturbs a gradient.
typedef enum SturdyUiGradientNoiseKind {
    STURDY_UI_GRADIENT_NOISE_NONE = 0,
    STURDY_UI_GRADIENT_NOISE_VALUE = 1,
    STURDY_UI_GRADIENT_NOISE_PERLIN = 2,
    STURDY_UI_GRADIENT_NOISE_SIMPLEX = 3,
    STURDY_UI_GRADIENT_NOISE_FORCE_U32 = 0x7fffffff
} SturdyUiGradientNoiseKind;

/// One stop of a gradient made with `sturdy_ui_gradient_create`: where it is, and how the gradient travels from it to the next stop.
/// Any number of stops, in any order (they are sorted by position).
typedef struct SturdyUiGradientStopEx {
    /// Straight alpha, components in `space`.
    float color[4];
    /// Along the gradient, normally 0..1; the ends hold.
    float position;
    SturdyUiColorSpace space;
    /// Non-zero: the stretch to the next stop mixes in `interpolation_space` / `interpolation_hue` instead of the gradient's own.
    SturdyBool has_interpolation;
    SturdyUiColorSpace interpolation_space;
    SturdyUiHueMethod interpolation_hue;
    SturdyUiGradientEasing easing;
    /// Control points (x1, y1, x2, y2) of `STURDY_UI_GRADIENT_EASE_CUBIC_BEZIER`.
    float bezier[4];
    /// Where the halfway color of the stretch sits, 0..1 exclusive (0.5 is the plain middle).
    float midpoint;
} SturdyUiGradientStopEx;

/// A color point of a bilinear, barycentric, freeform or mesh gradient.
typedef struct SturdyUiGradientNode {
    float color[4];
    SturdyUiColorSpace space;
    /// 0..1 across the element.
    float position[2];
    /// Mesh only: how the grid curves through this node along its columns / rows. Left off, the curve is smooth through the neighbors.
    SturdyBool has_tangent_u;
    float tangent_u[2];
    SturdyBool has_tangent_v;
    float tangent_v[2];
} SturdyUiGradientNode;

/// Describes a gradient for `sturdy_ui_gradient_create`. Initialize with `sturdy_ui_gradient_desc_init`.
typedef struct SturdyUiGradientDesc {
    /// Set to `sizeof(SturdyUiGradientDesc)`.
    uint32_t struct_size;
    SturdyUiGradientShape shape;
    SturdyUiGradientSpread spread;
    /// The space the stops are mixed in unless a stop says otherwise, and how the hue travels in a polar one.
    SturdyUiColorSpace interpolation_space;
    SturdyUiHueMethod interpolation_hue;
    /// Linear / reflected: the angle in radians. Conic: the start angle.
    float angle;
    float center[2];
    /// Radial and spiral: a fraction of the element's longer side.
    float radius;
    /// Elliptical, diamond, square: radii as fractions of the element's width and height.
    float radii[2];
    /// Elliptical, diamond, square: the turn in radians. Spiral: the start angle.
    float rotation;
    /// Linear and reflected: non-zero uses `start` and `end` (0..1 across the element) instead of `angle`.
    SturdyBool two_point;
    float start[2];
    float end[2];
    /// Freeform: weight = 1 / (distance^power + epsilon).
    float power;
    float epsilon;
    uint32_t mesh_rows;
    uint32_t mesh_columns;
    /// Shaped: the inward distance in pixels that reaches the last stop (0 = half the shorter side), and the largest element size (pixels)
    /// the distance field must cover.
    float reach_px;
    uint32_t max_size_px;
    /// Non-zero keeps the element's own colors and multiplies only its alpha by the gradient's alpha.
    SturdyBool alpha_only;
    /// Amount of per-pixel dither that hides banding; 1.0 is the usual amount, 0 none.
    float dither;
    SturdyUiGradientNoiseKind noise_kind;
    float noise_scale;
    float noise_amplitude;
    uint32_t noise_octaves;
    uint32_t noise_seed;
    /// Non-zero distorts the pixel positions with the noise instead of shifting the ramp position.
    SturdyBool noise_warp;
    /// `stop_count` stops (ramp-based shapes), or null.
    const SturdyUiGradientStopEx *stops;
    uint32_t stop_count;
    /// `node_count` nodes (bilinear, barycentric, freeform, mesh), or null.
    const SturdyUiGradientNode *nodes;
    uint32_t node_count;
} SturdyUiGradientDesc;

STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_ui_gradient_desc_init(SturdyUiGradientDesc *desc);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_ui_gradient_stop_init(SturdyUiGradientStopEx *stop);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_ui_gradient_node_init(SturdyUiGradientNode *node);

/// Builds a gradient with every shape, any number of stops, and per-stop position, color space, easing and midpoint. `options` may be null.
///
/// @return `STURDY_ERROR_INVALID_ARGUMENT` (the reason is in `sturdy_last_error_message`) for an unknown shape, space, easing or noise
///         kind, no stops for a ramp-based shape, or the wrong number of nodes for a point-based one.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_ui_gradient_create(const SturdyUiGradientDesc *desc,
                                                                  const SturdyUiEffectOptions *options,
                                                                  SturdyUiEffect *out_effect);

/// Starts a custom effect with no passes; add them with `sturdy_ui_effect_add_pass`, in order. The last pass's output is what is
/// composited. `options` may be null.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_ui_effect_create_custom(const char *name,
                                                                       const SturdyUiEffectOptions *options,
                                                                       SturdyUiEffect *out_effect);

/// Appends a pass to a custom effect. A pass that cannot be valid (a missing shader path, an input naming a pass that has not run yet,
/// parameters that are not whole 4-byte words) is refused and the reason reported; a shader that fails to compile is reported when the
/// effect is first drawn, in the engine log, and the element is drawn without the effect.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_ui_effect_add_pass(SturdyUiEffect effect, const SturdyUiEffectPass *pass);

/// Changes an effect's options. Only before a frame has used the effect.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_ui_effect_set_options(SturdyUiEffect effect, const SturdyUiEffectOptions *options);

/// Releases an effect. Frames already built keep drawing with it; building a new element with the id fails.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_ui_effect_release(SturdyUiEffect effect);

/// Opens an element like `sturdy_ui_begin_element`, with an effect and per-corner shapes. `extras` may be null.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_ui_begin_element_ex(SturdyEngine engine,
                                                                   const SturdyUiElement *element,
                                                                   const SturdyUiElementExtras *extras);

/// Draws text inside the current element.
///
/// @param text Null-terminated UTF-8.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_ui_text(SturdyEngine engine,
                                                       const char *text,
                                                       const SturdyUiTextStyle *style);

/// Reports whether the pointer is over the element with this id.
///
/// Reflects the previous frame's layout, which is how immediate-mode UI works: an element's bounds
/// are not known until it has been laid out once.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_ui_hovered(SturdyEngine engine,
                                                          const char *id,
                                                          SturdyBool *out_hovered);

/// Reports whether the element with this id was clicked this frame.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_ui_clicked(SturdyEngine engine,
                                                          const char *id,
                                                          SturdyBool *out_clicked);

/// Reads the pointer position in UI coordinates: the same units as element sizes and positions,
/// which are framebuffer pixels divided by the content scale unless
/// `STURDY_UI_SCALE_MODE_RAW_PIXELS` is set.
///
/// @param out_x Receives the horizontal position. May be null.
/// @param out_y Receives the vertical position. May be null.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_ui_pointer_position(SturdyEngine engine,
                                                                   float *out_x,
                                                                   float *out_y);

/// Reports whether the pointer is currently held down.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_ui_pointer_down(SturdyEngine engine,
                                                               SturdyBool *out_down);

// ---------------------------------------------------------------------------------------------
// Graph widget (chart plotting)
// ---------------------------------------------------------------------------------------------
//
// A one-shot draw call (sturdy_ui_graph_draw), same shape as sturdy_ui_text: no begin/end pairing,
// draws immediately inside the current UI frame. Series data (SturdyUiGraphSeriesRef::x_data/
// y_data) is read synchronously during the call and not retained, matching this engine's own C++
// SFT::UI::SeriesRef contract.
//
// SturdyGraphSeries is a separate, optional convenience for live/streaming data (e.g. a frame-time
// graph): an owned ring buffer you push samples into across many frames, then read back as flat
// arrays to bind into a SturdyUiGraphSeriesRef each draw. A chart built from data you already hold
// in your own array does not need it.
//
// Not yet exposed: AxisConfig::scale's Custom transform and tick_label_formatter (both are C++
// callback hooks; crossing the ABI boundary safely needs more design than this pass covers) and
// most of the fixed styling knobs (StrokeStyle::dash_length/cap/join, CornerRadius overrides for
// bar fills, ...) — Linear/Log/Symlog scales and the fields below cover the common cases.

/// Chart type for `sturdy_ui_graph_draw`.
typedef enum SturdyUiGraphType {
    STURDY_UI_GRAPH_TYPE_LINE = 0,
    STURDY_UI_GRAPH_TYPE_AREA = 1,
    STURDY_UI_GRAPH_TYPE_BAR = 2,
    STURDY_UI_GRAPH_TYPE_SCATTER = 3,
    STURDY_UI_GRAPH_TYPE_PIE = 4,
    STURDY_UI_GRAPH_TYPE_FORCE_U32 = 0x7fffffff
} SturdyUiGraphType;

/// Axis scale kind. See the engine-side `SFT::UI::ScaleTransform`'s own doc comment for the math
/// behind each.
typedef enum SturdyUiGraphScale {
    STURDY_UI_GRAPH_SCALE_LINEAR = 0,
    STURDY_UI_GRAPH_SCALE_LOG = 1,
    STURDY_UI_GRAPH_SCALE_SYMLOG = 2,
    STURDY_UI_GRAPH_SCALE_FORCE_U32 = 0x7fffffff
} SturdyUiGraphScale;

typedef enum SturdyUiGraphBarStackMode {
    STURDY_UI_GRAPH_BAR_GROUPED = 0,
    STURDY_UI_GRAPH_BAR_STACKED = 1,
    STURDY_UI_GRAPH_BAR_STACK_MODE_FORCE_U32 = 0x7fffffff
} SturdyUiGraphBarStackMode;

/// Handle to a caller-owned, incrementally-appendable data series. Lives until
/// `sturdy_ui_graph_series_release`.
typedef struct SturdyGraphSeries {
    uint64_t token;
} SturdyGraphSeries;

/// One axis's configuration for `sturdy_ui_graph_draw`.
typedef struct SturdyUiGraphAxis {
    /// Set to `sizeof(SturdyUiGraphAxis)` by `sturdy_ui_graph_axis_init`.
    uint32_t struct_size;
    SturdyUiGraphScale scale;
    /// `Log`/`Symlog` only; a value `<= 1` falls back to base 10.
    double log_base;
    /// `Symlog` only: the linear region extends `+-symlog_linear_threshold` around zero.
    double symlog_linear_threshold;

    SturdyBool has_min;
    double min;
    SturdyBool has_max;
    double max;
    float autoscale_padding_percent;
    uint32_t target_tick_count;

    SturdyBool show_gridlines;
    SturdyBool show_minor_gridlines;
    /// Non-linear sRGB with straight alpha.
    float axis_color[4];
    float gridline_color[4];
    float minor_gridline_color[4];
    /// May be null.
    const char *title;

    /// `GraphType::Bar` only: one label per category, left to right. A null/zero-length array
    /// auto-derives numeric labels ("0", "1", ...) from the longest bound series.
    const char *const *categories;
    uint32_t category_count;
} SturdyUiGraphAxis;

/// One data series bound to `sturdy_ui_graph_draw`.
typedef struct SturdyUiGraphSeriesRef {
    /// Set to `sizeof(SturdyUiGraphSeriesRef)`.
    uint32_t struct_size;
    /// May be null.
    const char *name;
    /// `GraphType::Bar` ignores this — the category axis supplies bar positions instead.
    const double *x_data;
    uint32_t x_count;
    const double *y_data;
    uint32_t y_count;
    /// Non-linear sRGB with straight alpha.
    float color[4];
    float line_width;
    float feather_px;
    /// `GraphType::Area` only.
    float area_fill_opacity;
    /// `GraphType::Scatter` only; `0` falls back to a 3px default.
    float marker_radius;
} SturdyUiGraphSeriesRef;

/// One wedge of a `GraphType::Pie` chart.
typedef struct SturdyUiGraphPieSlice {
    /// Set to `sizeof(SturdyUiGraphPieSlice)`.
    uint32_t struct_size;
    /// May be null.
    const char *name;
    double value;
    /// Non-linear sRGB with straight alpha.
    float color[4];
} SturdyUiGraphPieSlice;

typedef struct SturdyUiGraphDesc {
    /// Set to `sizeof(SturdyUiGraphDesc)` by `sturdy_ui_graph_desc_init`.
    uint32_t struct_size;
    SturdyUiGraphType type;
    SturdyUiGraphAxis x_axis;
    SturdyUiGraphAxis y_axis;

    const SturdyUiGraphSeriesRef *series;
    uint32_t series_count;

    /// `GraphType::Bar` only.
    SturdyUiGraphBarStackMode bar_stack_mode;
    float bar_group_gap_fraction;
    float bar_series_gap_fraction;

    /// `GraphType::Pie` only.
    const SturdyUiGraphPieSlice *pie_slices;
    uint32_t pie_slice_count;
    float pie_hole_ratio;
    float pie_start_angle_degrees;
    float pie_gap_degrees;
    float pie_feather_px;

    /// Non-linear sRGB with straight alpha.
    float background[4];
    /// Corner radii: top-left, top-right, bottom-left, bottom-right.
    float corner_radius[4];
    /// Ignored by `GraphType::Pie` (no axes to reserve space for).
    float axis_margin_left;
    float axis_margin_bottom;
    float axis_margin_top;
    float axis_margin_right;

    /// Font tick labels, axis titles, and the legend are drawn with — same "id 0 is whatever the
    /// caller registered under id 0" convention `SturdyUiTextStyle::font_id` uses. Appended in ABI
    /// 0.21; `struct_size` still gates on the full struct, so a caller built against an older header
    /// gets `STURDY_ERROR_UNSUPPORTED_STRUCT_SIZE` rather than these fields silently reading garbage.
    uint32_t font_id;
    uint32_t label_font_size;
    uint32_t title_font_size;
    /// Draws a small swatch+name legend, floating in the widget's top-right corner.
    SturdyBool show_legend;
} SturdyUiGraphDesc;

/// Fills a graph description with defaults: a Line chart with linear, autoscaled axes and the
/// engine's default colors/margins.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_ui_graph_desc_init(SturdyUiGraphDesc *desc);

/// Fills an axis config with defaults: linear scale, autoscaled, 6 target ticks, gridlines on.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_ui_graph_axis_init(SturdyUiGraphAxis *axis);

/// Draws a graph/plot widget as a leaf element inside the current UI frame, sized/positioned by
/// `element` the same way `sturdy_ui_begin_element`'s element is. See the engine-side
/// `SFT::UI::graph()`'s own doc comment for the bounds-latency contract (one frame behind a layout
/// change, same as every other bounds-dependent widget).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_ui_graph_draw(SturdyEngine engine,
                                                              const SturdyUiElement *element,
                                                              const SturdyUiGraphDesc *desc);

/// Creates an owned, incrementally-appendable data series — the ring-buffer convenience for live/
/// streaming telemetry.
///
/// @param capacity Bounds how many trailing `(x, y)` samples are kept; once full, the oldest
///        sample is dropped as a new one is pushed (a "tail -f" window). `0` means unbounded.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_ui_graph_series_create(SturdyEngine engine,
                                                                       uint32_t capacity,
                                                                       SturdyGraphSeries *out_series);

/// Appends one `(x, y)` sample to `series`.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_ui_graph_series_push(SturdyGraphSeries series,
                                                                     double x,
                                                                     double y);

/// Removes every sample from `series`, without releasing it.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_ui_graph_series_clear(SturdyGraphSeries series);

/// Reads back `series`' current samples as flat arrays, to bind into a
/// `SturdyUiGraphSeriesRef`'s `x_data`/`y_data`.
///
/// @return `out_x`/`out_y` are borrowed and valid only until the next call that mutates this
///         series (push/clear/release) on this thread — use them immediately, in the same
///         `sturdy_ui_graph_draw` call.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_ui_graph_series_data(SturdyGraphSeries series,
                                                                     const double **out_x,
                                                                     const double **out_y,
                                                                     uint32_t *out_count);

/// Releases a data series created with `sturdy_ui_graph_series_create`. Unknown/already-released
/// tokens are ignored.
STURDY_ABI void STURDY_ABI_CALL sturdy_ui_graph_series_release(SturdyGraphSeries series);

// ---------------------------------------------------------------------------------------------
// Time
// ---------------------------------------------------------------------------------------------

/// Reads the time step for the current tick, after the time scale is applied.
///
/// This is the value gameplay should integrate against. It differs from `SturdyFrameInput`'s
/// `delta_seconds`, which is raw per-surface frame time and ignores the scale entirely.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_time_delta_seconds(SturdyEngine engine,
                                                                  double *out_seconds);

/// Reads the time step for the current tick before the time scale is applied.
///
/// Use this for anything that must keep running at real speed while the game is slowed or paused —
/// UI animation, profiling, input smoothing.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_time_unscaled_delta_seconds(SturdyEngine engine,
                                                                           double *out_seconds);

/// Reads the monotonically increasing simulation tick counter.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_time_tick_index(SturdyEngine engine,
                                                               uint64_t *out_tick_index);

/// Reads the current time scale. 1.0 is real time, 0.0 is fully paused.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_time_scale(SturdyEngine engine, double *out_scale);

/// Sets the time scale.
///
/// @param scale Multiplier applied to the simulation step. Must be finite and non-negative;
///        negative values are rejected rather than running the simulation backwards, which nothing
///        downstream is written to handle.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_time_set_scale(SturdyEngine engine, double scale);

// ---------------------------------------------------------------------------------------------
// Window state
// ---------------------------------------------------------------------------------------------

/// Cursor shapes a window can request.
typedef enum SturdyCursorIcon {
    STURDY_CURSOR_ICON_DEFAULT = 0,
    STURDY_CURSOR_ICON_POINTER = 1,
    STURDY_CURSOR_ICON_TEXT = 2,
    STURDY_CURSOR_ICON_GRAB = 3,
    STURDY_CURSOR_ICON_GRABBING = 4,
    STURDY_CURSOR_ICON_RESIZE_HORIZONTAL = 5,
    STURDY_CURSOR_ICON_RESIZE_VERTICAL = 6,
    STURDY_CURSOR_ICON_RESIZE_NWSE = 7,
    STURDY_CURSOR_ICON_RESIZE_NESW = 8,
    STURDY_CURSOR_ICON_NOT_ALLOWED = 9,
    STURDY_CURSOR_ICON_CROSSHAIR = 10,
    /// Four-way move / resize-all.
    STURDY_CURSOR_ICON_MOVE = 11,
    /// Busy, cannot take input. A provider without it reports `STURDY_ERROR_NOT_AVAILABLE` through the operation status.
    STURDY_CURSOR_ICON_WAIT = 12,
    /// Busy but still interactive.
    STURDY_CURSOR_ICON_PROGRESS = 13,
    /// Edge and corner resize arrows; a provider with only the axis cursors shows the matching axis one.
    STURDY_CURSOR_ICON_RESIZE_N = 14,
    STURDY_CURSOR_ICON_RESIZE_NE = 15,
    STURDY_CURSOR_ICON_RESIZE_E = 16,
    STURDY_CURSOR_ICON_RESIZE_SE = 17,
    STURDY_CURSOR_ICON_RESIZE_S = 18,
    STURDY_CURSOR_ICON_RESIZE_SW = 19,
    STURDY_CURSOR_ICON_RESIZE_W = 20,
    STURDY_CURSOR_ICON_RESIZE_NW = 21,
    STURDY_CURSOR_ICON_FORCE_U32 = 0x7fffffff
} SturdyCursorIcon;

/// Presentation mode of a window.
typedef enum SturdyWindowMode {
    STURDY_WINDOW_MODE_WINDOWED = 0,
    STURDY_WINDOW_MODE_BORDERLESS_FULLSCREEN = 1,
    STURDY_WINDOW_MODE_EXCLUSIVE_FULLSCREEN = 2,
    STURDY_WINDOW_MODE_FORCE_U32 = 0x7fffffff
} SturdyWindowMode;

/// Platform-composited visual effect a window can request. Support is OS-dependent — an effect
/// this platform cannot render (e.g. Mica off Windows 11) is rejected with
/// `STURDY_ERROR_NOT_AVAILABLE` rather than silently ignored.
typedef enum SturdyWindowEffectKind {
    STURDY_WINDOW_EFFECT_BLUR = 0,
    STURDY_WINDOW_EFFECT_ACRYLIC = 1,
    STURDY_WINDOW_EFFECT_MICA = 2,
    STURDY_WINDOW_EFFECT_MICA_ALT = 3,
    STURDY_WINDOW_EFFECT_TABBED = 4,
    STURDY_WINDOW_EFFECT_DARK_MODE = 5,
    STURDY_WINDOW_EFFECT_BORDER_COLOR = 6,
    STURDY_WINDOW_EFFECT_CAPTION_COLOR = 7,
    STURDY_WINDOW_EFFECT_TEXT_COLOR = 8,
    STURDY_WINDOW_EFFECT_TRANSPARENT = 9,
    /// Windows 11 22H2+: let DWM choose the system backdrop (`DWMSBT_AUTO`).
    STURDY_WINDOW_EFFECT_BACKDROP_AUTO = 10,
    /// Windows 11 22H2+: no system backdrop at all.
    STURDY_WINDOW_EFFECT_BACKDROP_NONE = 11,
    /// Windows 10+: accent-policy blur-behind. Tint color in `SturdyWindowEffectOptions::tint_argb`.
    STURDY_WINDOW_EFFECT_ACCENT_BLUR = 12,
    /// Windows 10 1803+: accent-policy acrylic (tint and its opacity in `tint_argb`).
    STURDY_WINDOW_EFFECT_ACCENT_ACRYLIC = 13,
    /// Windows 11: window corner rounding (`SturdyWindowEffectOptions::corner_preference`).
    STURDY_WINDOW_EFFECT_CORNER_PREFERENCE = 14,
    /// macOS: an `NSVisualEffectView` behind the content (the `mac_*` options).
    STURDY_WINDOW_EFFECT_VISUAL_EFFECT = 15,
    /// Whole-window opacity (`SturdyWindowEffectOptions::opacity`) on every platform: Windows layered window, macOS
    /// `alphaValue`, X11 `_NET_WM_WINDOW_OPACITY`, Wayland `wp_alpha_modifier_v1`.
    STURDY_WINDOW_EFFECT_OPACITY = 16,
    /// Windows: no minimize/maximize/restore animations (`DWMWA_TRANSITIONS_FORCEDISABLED`).
    STURDY_WINDOW_EFFECT_TRANSITIONS_DISABLED = 17,
    /// macOS: the title bar draws no background of its own.
    STURDY_WINDOW_EFFECT_TITLEBAR_TRANSPARENT = 18,
    /// macOS: the window casts a shadow (disable to remove it).
    STURDY_WINDOW_EFFECT_WINDOW_SHADOW = 19,
    /// macOS 26+: a Liquid Glass `NSGlassEffectView` (`mac_glass_style`, `tint_argb`, `mac_glass_corner_radius`).
    STURDY_WINDOW_EFFECT_GLASS_EFFECT = 20,
    /// Rounds the window outline (`SturdyWindowEffectOptions::window_corner_radius`), whatever its frame: a window
    /// region on Windows, the content layer on macOS, the X Shape extension on X11. Not available on Wayland.
    STURDY_WINDOW_EFFECT_CORNER_RADIUS = 21,
    STURDY_WINDOW_EFFECT_FORCE_U32 = 0x7fffffff
} SturdyWindowEffectKind;

/// Which Linux blur route a `STURDY_WINDOW_EFFECT_BLUR` request takes.
typedef enum SturdyLinuxBlurProtocol {
    /// `ext-background-effect-v1`, then KDE's `org_kde_kwin_blur`; on X11 the KDE blur property.
    STURDY_LINUX_BLUR_AUTOMATIC = 0,
    STURDY_LINUX_BLUR_EXT_BACKGROUND_EFFECT = 1,
    STURDY_LINUX_BLUR_KDE_BLUR = 2,
    /// X11 only: the `_KDE_NET_WM_BLUR_BEHIND_REGION` property.
    STURDY_LINUX_BLUR_KDE_X11 = 3,
    STURDY_LINUX_BLUR_PROTOCOL_FORCE_U32 = 0x7fffffff
} SturdyLinuxBlurProtocol;

/// Windows 11 `DWM_WINDOW_CORNER_PREFERENCE`.
typedef enum SturdyWindowCornerPreference {
    STURDY_WINDOW_CORNER_DEFAULT = 0,
    STURDY_WINDOW_CORNER_DO_NOT_ROUND = 1,
    STURDY_WINDOW_CORNER_ROUND = 2,
    STURDY_WINDOW_CORNER_ROUND_SMALL = 3,
    STURDY_WINDOW_CORNER_PREFERENCE_FORCE_U32 = 0x7fffffff
} SturdyWindowCornerPreference;

/// `NSVisualEffectMaterial` (macOS 10.14 semantic materials), in the engine's own order.
typedef enum SturdyMacMaterial {
    STURDY_MAC_MATERIAL_TITLEBAR = 0,
    STURDY_MAC_MATERIAL_SELECTION = 1,
    STURDY_MAC_MATERIAL_MENU = 2,
    STURDY_MAC_MATERIAL_POPOVER = 3,
    STURDY_MAC_MATERIAL_SIDEBAR = 4,
    STURDY_MAC_MATERIAL_HEADER_VIEW = 5,
    STURDY_MAC_MATERIAL_SHEET = 6,
    STURDY_MAC_MATERIAL_WINDOW_BACKGROUND = 7,
    STURDY_MAC_MATERIAL_HUD_WINDOW = 8,
    STURDY_MAC_MATERIAL_FULL_SCREEN_UI = 9,
    STURDY_MAC_MATERIAL_TOOL_TIP = 10,
    STURDY_MAC_MATERIAL_CONTENT_BACKGROUND = 11,
    STURDY_MAC_MATERIAL_UNDER_WINDOW_BACKGROUND = 12,
    STURDY_MAC_MATERIAL_UNDER_PAGE_BACKGROUND = 13,
    STURDY_MAC_MATERIAL_FORCE_U32 = 0x7fffffff
} SturdyMacMaterial;

/// `NSVisualEffectBlendingMode`.
typedef enum SturdyMacBlendingMode {
    STURDY_MAC_BLENDING_BEHIND_WINDOW = 0,
    STURDY_MAC_BLENDING_WITHIN_WINDOW = 1,
    STURDY_MAC_BLENDING_MODE_FORCE_U32 = 0x7fffffff
} SturdyMacBlendingMode;

/// `NSVisualEffectState`.
typedef enum SturdyMacEffectState {
    STURDY_MAC_STATE_FOLLOWS_WINDOW_ACTIVE_STATE = 0,
    STURDY_MAC_STATE_ACTIVE = 1,
    STURDY_MAC_STATE_INACTIVE = 2,
    STURDY_MAC_EFFECT_STATE_FORCE_U32 = 0x7fffffff
} SturdyMacEffectState;

/// `NSAppearanceName` override for the effect view.
typedef enum SturdyMacAppearance {
    STURDY_MAC_APPEARANCE_INHERIT = 0,
    STURDY_MAC_APPEARANCE_AQUA = 1,
    STURDY_MAC_APPEARANCE_DARK_AQUA = 2,
    STURDY_MAC_APPEARANCE_VIBRANT_LIGHT = 3,
    STURDY_MAC_APPEARANCE_VIBRANT_DARK = 4,
    STURDY_MAC_APPEARANCE_FORCE_U32 = 0x7fffffff
} SturdyMacAppearance;

/// `NSGlassEffectViewStyle` (macOS 26).
typedef enum SturdyMacGlassStyle {
    STURDY_MAC_GLASS_REGULAR = 0,
    STURDY_MAC_GLASS_CLEAR = 1,
    STURDY_MAC_GLASS_STYLE_FORCE_U32 = 0x7fffffff
} SturdyMacGlassStyle;

/// Everything beyond kind and on/off for `sturdy_window_set_effect_ex`. Populate with
/// `sturdy_window_effect_options_init` first: that sets `struct_size` and the defaults (full opacity, all accent borders,
/// the platform's own look). Each field applies to specific effects and is ignored by the rest.
///
/// Blur regions are not part of this struct: a blur covers the whole window (optionally with rounded corners).
typedef struct SturdyWindowEffectOptions {
    /// Set to `sizeof(SturdyWindowEffectOptions)` before the call.
    uint32_t struct_size;
    /// Linux `STURDY_WINDOW_EFFECT_BLUR`: which compositor protocol to use.
    SturdyLinuxBlurProtocol linux_blur_protocol;
    /// ARGB color for `BORDER_COLOR`, `CAPTION_COLOR` and `TEXT_COLOR`.
    uint32_t color_argb;
    /// `BLUR` (Linux/Windows): round the blurred region's corners by this many logical pixels (0 = square).
    float blur_corner_radius;
    /// `ACCENT_BLUR`, `ACCENT_ACRYLIC` and `GLASS_EFFECT`: tint color, ARGB. Acrylic and glass honor the alpha as tint
    /// opacity; glass with alpha 0 is untinted.
    uint32_t tint_argb;
    /// Accent effects: draw the window border on these sides.
    SturdyBool accent_border_left;
    SturdyBool accent_border_top;
    SturdyBool accent_border_right;
    SturdyBool accent_border_bottom;
    /// `BORDER_COLOR` (Windows 11): draw no border at all instead of using `color_argb`.
    SturdyBool hide_border;
    /// `CORNER_PREFERENCE` (Windows 11).
    SturdyWindowCornerPreference corner_preference;
    /// `VISUAL_EFFECT` (macOS).
    SturdyMacMaterial mac_material;
    SturdyMacBlendingMode mac_blending;
    SturdyMacEffectState mac_state;
    SturdyBool mac_emphasized;
    SturdyMacAppearance mac_appearance;
    /// `GLASS_EFFECT` (macOS 26): the glass variant and its corner radius in logical points (0 = square).
    SturdyMacGlassStyle mac_glass_style;
    float mac_glass_corner_radius;
    /// `OPACITY`: 0 (invisible) to 1 (opaque).
    float opacity;
    /// `CORNER_RADIUS`: the window outline's corner radius in logical pixels (0 = square).
    float window_corner_radius;
} SturdyWindowEffectOptions;

/// Screen-space hint for where an IME should draw its candidate/composition window, in window
/// coordinates (the same units as `SturdyWindowSnapshot::width`/`height` and mouse positions). `cursor_offset_x` is the caret's
/// offset from `x` within that area, for IMEs that anchor the popup to caret position rather than
/// the area's top-left corner.
typedef struct SturdyTextInputArea {
    float x;
    float y;
    float width;
    float height;
    float cursor_offset_x;
} SturdyTextInputArea;

/// Observed state of one window this frame.
///
/// `width`/`height` are window coordinates (the space mouse positions and `position_x/y` use) and
/// `framebuffer_width/height` are physical pixels. They are equal on Windows/X11 and differ on
/// macOS, scaled Wayland and the Web. Render with the framebuffer values. The display's UI scale is
/// separate; read it with `sturdy_window_content_scale`.
typedef struct SturdyWindowSnapshot {
    /// Set by the engine to `sizeof(SturdyWindowSnapshot)` as this build sees it.
    uint32_t struct_size;
    uint32_t reserved;
    /// Matches the `SturdySurface::id` handed to `request_render_frame`, so a frame callback can
    /// look up the window it is drawing into.
    uint64_t surface_id;
    uint32_t width;
    uint32_t height;
    uint32_t framebuffer_width;
    uint32_t framebuffer_height;
    int32_t position_x;
    int32_t position_y;
    float opacity;
    SturdyBool mouse_locked;
    SturdyBool focused;
    uint8_t reserved_tail[2];
} SturdyWindowSnapshot;

/// Returns how many windows the engine currently manages.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_window_count(SturdyEngine engine, uint32_t *out_count);

/// Reads the window at `index`.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_window_snapshot(SturdyEngine engine,
                                                               uint32_t index,
                                                               SturdyWindowSnapshot *out_snapshot);

/// Reads the primary window.
///
/// @return `STURDY_ERROR_NOT_AVAILABLE` when there is no primary window, which is the case during
///         teardown after it has closed.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_window_primary(SturdyEngine engine,
                                                              SturdyWindowSnapshot *out_snapshot);

/// Reads the window a surface belongs to.
///
/// @param surface Surface identifier, as handed to `request_render_frame`.
/// @return `STURDY_ERROR_NOT_AVAILABLE` when no managed window matches.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_window_find(SturdyEngine engine,
                                                           SturdySurface surface,
                                                           SturdyWindowSnapshot *out_snapshot);

/// Reads the UI scale the OS asks for on the display the window is on (1.0 at 100%, 2.0 at 200%).
/// Updated when the window moves to a display with a different scale.
///
/// @param surface Surface identifier, as handed to `request_render_frame`.
/// @return `STURDY_ERROR_NOT_AVAILABLE` when no managed window matches.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_window_content_scale(SturdyEngine engine,
                                                                    SturdySurface surface,
                                                                    float *out_scale);

// ---------------------------------------------------------------------------------------------
// Window requests
// ---------------------------------------------------------------------------------------------

/// Configuration for a new window, as handed to `sturdy_window_spawn` /
/// `sturdy_window_recreate_primary`. The window's graphics API always matches the engine's active
/// backend — there is no field for it here, since a second window using a different backend is not
/// something this engine supports.
typedef struct SturdyWindowConfig {
    /// Set to `sizeof(SturdyWindowConfig)` by `sturdy_window_config_init`.
    uint32_t struct_size;
    /// Copied by the engine before this call returns; the pointer need not outlive it. Null means
    /// "Sturdy Engine".
    const char *title;
    /// Client-area size in physical pixels on every platform.
    uint32_t width;
    uint32_t height;
    int32_t position_x;
    int32_t position_y;
    /// When true, `position_x`/`position_y` are ignored and the OS picks a placement.
    SturdyBool use_default_position;
    SturdyBool visible;
    SturdyBool resizable;
    SturdyBool decorated;
    /// Whether the window should render at the display's native pixel density rather than being
    /// upscaled. `SturdyWindowSnapshot::framebuffer_width/height` reflects the actual result.
    SturdyBool high_dpi;
    SturdyBool transparent;
    SturdyWindowMode mode;
} SturdyWindowConfig;

/// Fills `config` with the engine's default window configuration (1280x720, windowed, decorated,
/// visible, resizable, OS-placed).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_window_config_init(SturdyWindowConfig *config);

/// Requests a new, additional window.
///
/// Queued like every other request in this section: this only reports a bad engine handle,
/// argument, or struct-size mismatch. Whether the window was actually created is reported later
/// through `sturdy_window_take_completions`, keyed by `*out_request_id`.
///
/// @param out_request_id Receives an identifier for the queued request. May be null.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_window_spawn(SturdyEngine engine,
                                                             const SturdyWindowConfig *config,
                                                             uint64_t *out_request_id);

/// Requests that the primary window be destroyed and recreated with a new configuration —
/// changing decorations or transparency after creation on a platform where the window must be
/// recreated to do so, for instance.
///
/// Queued and completion-reported the same way as `sturdy_window_spawn`.
///
/// @param out_request_id Receives an identifier for the queued request. May be null.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_window_recreate_primary(SturdyEngine engine,
                                                                       const SturdyWindowConfig *config,
                                                                       uint64_t *out_request_id);

/// Which kind of window request a `SturdyWindowRequestCompletion` reports the outcome of.
typedef enum SturdyWindowRequestKind {
    STURDY_WINDOW_REQUEST_SPAWN = 0,
    STURDY_WINDOW_REQUEST_RECREATE_PRIMARY = 1,
    /// Also reported for `sturdy_window_request_close`, keyed by that call's own request id — most
    /// callers don't need to wait for it, since the window disappearing is its own confirmation.
    STURDY_WINDOW_REQUEST_CLOSE = 2,
    STURDY_WINDOW_REQUEST_FORCE_U32 = 0x7fffffff
} SturdyWindowRequestKind;

/// Outcome of one completed window request: `sturdy_window_spawn`, `sturdy_window_recreate_primary`,
/// or `sturdy_window_request_close`.
typedef struct SturdyWindowRequestCompletion {
    /// Matches the `out_request_id` the originating call produced.
    uint64_t request_id;
    SturdyWindowRequestKind kind;
    /// False when the request failed (window creation refused by the platform, runtime window
    /// management disabled, or a close naming a window that no longer exists); `surface` is not
    /// valid in that case.
    SturdyBool accepted;
    uint8_t reserved[3];
    SturdySurface surface;
} SturdyWindowRequestCompletion;

/// Copies up to `capacity` completed window requests into `out_completions` and reports the true
/// number available in `*out_count`, which may exceed `capacity` — completions beyond `capacity`
/// are dropped, not held for a later call, since window lifecycle events are rare enough that a
/// caller should simply pass a generously sized buffer (8 is enough for any realistic frame).
///
/// @param out_completions May be null only when `capacity` is 0, to just read `*out_count`.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_window_take_completions(
    SturdyEngine engine,
    SturdyWindowRequestCompletion *out_completions,
    uint32_t capacity,
    uint32_t *out_count);

/// Requests that a window close.
///
/// Queued rather than immediate: the engine applies window changes at a defined point in the frame
/// so a request made from a render callback cannot destroy the window being drawn. Every function
/// in this section behaves that way.
///
/// @param out_request_id Receives an identifier for the queued request. May be null.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_window_request_close(SturdyEngine engine,
                                                                    SturdySurface surface,
                                                                    uint64_t *out_request_id);

/// Requests a cursor shape for a window.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_window_set_cursor_icon(SturdyEngine engine,
                                                                      SturdySurface surface,
                                                                      SturdyCursorIcon icon);

/// Requests a windowed/fullscreen mode change.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_window_set_mode(SturdyEngine engine,
                                                               SturdySurface surface,
                                                               SturdyWindowMode mode);

/// Requests that a window show or hide its system decorations.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_window_set_decorated(SturdyEngine engine,
                                                                    SturdySurface surface,
                                                                    SturdyBool decorated);

/// Requests that a window become transparent or opaque.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_window_set_transparent(SturdyEngine engine,
                                                                      SturdySurface surface,
                                                                      SturdyBool transparent);

/// Requests relative mouse mode (the OS cursor is hidden and confined, and mouse motion reports
/// as unbounded deltas instead of absolute position) for a window — the mode a first-person
/// camera or any other mouse-look control needs. See `SturdyWindowSnapshot::mouse_locked` and
/// `sturdy_engine_mouse_delta` for reading the resulting state and motion.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_window_set_relative_mouse_mode(SturdyEngine engine,
                                                                              SturdySurface surface,
                                                                              SturdyBool enabled);

/// Requests that a window confine the cursor to its bounds while keeping it visible at an
/// absolute position — see `SturdyWindowSnapshot::mouse_locked` for the resulting state. Distinct
/// from `sturdy_window_set_relative_mouse_mode`, which also hides the cursor and switches to
/// unbounded motion deltas.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_window_set_mouse_locked(SturdyEngine engine,
                                                                       SturdySurface surface,
                                                                       SturdyBool locked);

/// Requests that a window grab (confine) or release the cursor at the OS level.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_window_set_cursor_grabbed(SturdyEngine engine,
                                                                         SturdySurface surface,
                                                                         SturdyBool grabbed);

/// Requests a platform-composited visual effect for a window (Windows' Mica/Acrylic/blur, etc.).
///
/// Queued like every other request in this section: this call only reports a bad engine handle or
/// argument. Whether the platform actually supports `kind` is decided when the request is applied,
/// and (like every other queued window request) that outcome is not currently reported back.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_window_set_effect(SturdyEngine engine,
                                                                 SturdySurface surface,
                                                                 SturdyWindowEffectKind kind,
                                                                 SturdyBool enabled);

/// Fills `options` with the defaults and the correct `struct_size`.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_window_effect_options_init(SturdyWindowEffectOptions *options);

/// `sturdy_window_set_effect` with every per-effect setting: colors, tint, corner preference, opacity, the macOS
/// material and glass options, and the Linux blur protocol. `options` may be null for the defaults. Queued the same way.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_window_set_effect_ex(SturdyEngine engine,
                                                                    SturdySurface surface,
                                                                    SturdyWindowEffectKind kind,
                                                                    SturdyBool enabled,
                                                                    const SturdyWindowEffectOptions *options);

// ---------------------------------------------------------------------------------------------
// Window control: the whole window abstraction
// ---------------------------------------------------------------------------------------------
//
// The window layer is the union of what its providers (SDL3, GLFW) can do, the way an RHI is the union of its backends.
// Every setter below queues a request, like the rest of this section, and returns at once: it reports only a bad engine
// or argument. The platform's verdict arrives later through `sturdy_window_operation_status` for the matching
// `SturdyWindowOperation`; `STURDY_WINDOW_ERROR_UNSUPPORTED` there means this provider or system cannot do it, which is
// not a bug. Ask first with `sturdy_window_feature`. Queries (clipboard text, key names, ...) work the same way: queue
// the call, then read the answer from the operation's output a frame later.

/// An integer rectangle in window or desktop coordinates (origin top-left).
typedef struct SturdyWindowRect {
    int32_t x;
    int32_t y;
    int32_t width;
    int32_t height;
} SturdyWindowRect;

/// A capability a window may or may not have on this provider, OS and session type.
typedef enum SturdyWindowFeature {
    STURDY_WINDOW_FEATURE_ALWAYS_ON_TOP = 0,
    STURDY_WINDOW_FEATURE_ASPECT_RATIO = 1,
    STURDY_WINDOW_FEATURE_MOUSE_PASSTHROUGH = 2,
    STURDY_WINDOW_FEATURE_FOCUSABLE = 3,
    STURDY_WINDOW_FEATURE_AUTO_MINIMIZE_ON_FOCUS_LOSS = 4,
    STURDY_WINDOW_FEATURE_PARENT_WINDOW = 5,
    STURDY_WINDOW_FEATURE_MODAL_WINDOW = 6,
    STURDY_WINDOW_FEATURE_KEYBOARD_GRAB = 7,
    STURDY_WINDOW_FEATURE_MOUSE_CONFINE_RECT = 8,
    STURDY_WINDOW_FEATURE_WARP_CURSOR = 9,
    STURDY_WINDOW_FEATURE_CUSTOM_CURSOR = 10,
    STURDY_WINDOW_FEATURE_FRAME_EXTENTS = 11,
    STURDY_WINDOW_FEATURE_SAFE_AREA = 12,
    STURDY_WINDOW_FEATURE_FULLSCREEN_TARGET = 13,
    STURDY_WINDOW_FEATURE_TEXT_INPUT_OPTIONS = 14,
    STURDY_WINDOW_FEATURE_SCREEN_KEYBOARD = 15,
    STURDY_WINDOW_FEATURE_CLIPBOARD_MIME_TYPES = 16,
    STURDY_WINDOW_FEATURE_TYPED_CLIPBOARD = 17,
    STURDY_WINDOW_FEATURE_HIT_TEST_REGIONS = 18,
    STURDY_WINDOW_FEATURE_SYSTEM_MENU = 19,
    STURDY_WINDOW_FEATURE_WINDOW_ICON = 20,
    STURDY_WINDOW_FEATURE_REQUEST_ATTENTION = 21,
    STURDY_WINDOW_FEATURE_TASKBAR_PROGRESS = 22,
    STURDY_WINDOW_FEATURE_SYSTEM_THEME = 23,
    STURDY_WINDOW_FEATURE_DISPLAY_LIST = 24,
    STURDY_WINDOW_FEATURE_DISPLAY_MODES = 25,
    STURDY_WINDOW_FEATURE_DISPLAY_EVENTS = 26,
    STURDY_WINDOW_FEATURE_LIVE_RESIZE_CALLBACK = 27,
    STURDY_WINDOW_FEATURE_WAIT_FOR_EVENTS = 28,
    STURDY_WINDOW_FEATURE_FILE_DROP = 29,
    STURDY_WINDOW_FEATURE_TEXT_DROP = 30,
    STURDY_WINDOW_FEATURE_WINDOW_TYPE_HINT = 31,
    STURDY_WINDOW_FEATURE_WINDOW_SHAPE = 32,
    STURDY_WINDOW_FEATURE_ANIMATED_CURSOR = 33,
    STURDY_WINDOW_FEATURE_KEYBOARD_QUERY = 34,
    STURDY_WINDOW_FEATURE_WARP_CURSOR_GLOBAL = 35,
    STURDY_WINDOW_FEATURE_MOUSE_CAPTURE = 36,
    STURDY_WINDOW_FEATURE_ICC_PROFILE = 37,
    STURDY_WINDOW_FEATURE_SYSTEM_TRAY = 38,
    STURDY_WINDOW_FEATURE_TOUCH_INPUT = 39,
    STURDY_WINDOW_FEATURE_PEN_INPUT = 40,
    STURDY_WINDOW_FEATURE_COUNT = 41,
    STURDY_WINDOW_FEATURE_FORCE_U32 = 0x7fffffff
} SturdyWindowFeature;

/// Whether a feature is available, with the reason when it is not (or only partly). `note` is a static string owned by the
/// engine: it stays valid for the life of the process; it is empty when the feature is fully supported.
typedef struct SturdyFeatureSupport {
    SturdyBool supported;
    const char *note;
} SturdyFeatureSupport;

/// How the window manager should treat a window.
typedef enum SturdyWindowType {
    STURDY_WINDOW_TYPE_NORMAL = 0,
    /// A tool palette: no taskbar entry, lighter frame.
    STURDY_WINDOW_TYPE_UTILITY = 1,
    STURDY_WINDOW_TYPE_TOOLTIP = 2,
    STURDY_WINDOW_TYPE_POPUP_MENU = 3,
    STURDY_WINDOW_TYPE_DROPDOWN_MENU = 4,
    STURDY_WINDOW_TYPE_DIALOG = 5,
    STURDY_WINDOW_TYPE_SPLASH = 6,
    STURDY_WINDOW_TYPE_FORCE_U32 = 0x7fffffff
} SturdyWindowType;

typedef enum SturdyAttentionRequest {
    STURDY_ATTENTION_CANCEL = 0,
    STURDY_ATTENTION_BRIEFLY = 1,
    STURDY_ATTENTION_UNTIL_FOCUSED = 2,
    STURDY_ATTENTION_REQUEST_FORCE_U32 = 0x7fffffff
} SturdyAttentionRequest;

typedef enum SturdyTaskbarProgress {
    STURDY_TASKBAR_PROGRESS_NONE = 0,
    STURDY_TASKBAR_PROGRESS_INDETERMINATE = 1,
    STURDY_TASKBAR_PROGRESS_NORMAL = 2,
    STURDY_TASKBAR_PROGRESS_PAUSED = 3,
    STURDY_TASKBAR_PROGRESS_ERROR = 4,
    STURDY_TASKBAR_PROGRESS_FORCE_U32 = 0x7fffffff
} SturdyTaskbarProgress;

typedef enum SturdyTextInputType {
    STURDY_TEXT_INPUT_TEXT = 0,
    STURDY_TEXT_INPUT_NAME = 1,
    STURDY_TEXT_INPUT_EMAIL = 2,
    STURDY_TEXT_INPUT_USERNAME = 3,
    STURDY_TEXT_INPUT_PASSWORD_HIDDEN = 4,
    STURDY_TEXT_INPUT_PASSWORD_VISIBLE = 5,
    STURDY_TEXT_INPUT_NUMBER = 6,
    STURDY_TEXT_INPUT_NUMBER_PASSWORD_HIDDEN = 7,
    STURDY_TEXT_INPUT_NUMBER_PASSWORD_VISIBLE = 8,
    STURDY_TEXT_INPUT_TYPE_FORCE_U32 = 0x7fffffff
} SturdyTextInputType;

typedef enum SturdyTextCapitalization {
    STURDY_TEXT_CAPITALIZATION_NONE = 0,
    STURDY_TEXT_CAPITALIZATION_SENTENCES = 1,
    STURDY_TEXT_CAPITALIZATION_WORDS = 2,
    STURDY_TEXT_CAPITALIZATION_LETTERS = 3,
    STURDY_TEXT_CAPITALIZATION_FORCE_U32 = 0x7fffffff
} SturdyTextCapitalization;

/// What kind of text a field takes, for IMEs and on-screen keyboards. Populate with `sturdy_text_input_options_init`.
typedef struct SturdyTextInputOptions {
    /// Set to `sizeof(SturdyTextInputOptions)` before the call.
    uint32_t struct_size;
    SturdyTextInputType type;
    SturdyTextCapitalization capitalization;
    SturdyBool autocorrect;
    SturdyBool multiline;
} SturdyTextInputOptions;

typedef enum SturdyDisplayOrientation {
    STURDY_DISPLAY_ORIENTATION_UNKNOWN = 0,
    STURDY_DISPLAY_ORIENTATION_LANDSCAPE = 1,
    STURDY_DISPLAY_ORIENTATION_LANDSCAPE_FLIPPED = 2,
    STURDY_DISPLAY_ORIENTATION_PORTRAIT = 3,
    STURDY_DISPLAY_ORIENTATION_PORTRAIT_FLIPPED = 4,
    STURDY_DISPLAY_ORIENTATION_FORCE_U32 = 0x7fffffff
} SturdyDisplayOrientation;

/// One video mode of a display.
typedef struct SturdyDisplayMode {
    uint32_t width;
    uint32_t height;
    float refresh_rate_hz;
    float pixel_density;
} SturdyDisplayMode;

/// The display and mode a fullscreen window uses. Unset fields mean "the window's current display" / "the desktop mode".
typedef struct SturdyFullscreenTarget {
    SturdyBool has_display;
    uint32_t display_id;
    SturdyBool has_mode;
    SturdyDisplayMode mode;
} SturdyFullscreenTarget;

/// The decoration thickness around the client area, in window units.
typedef struct SturdyFrameExtents {
    int32_t left;
    int32_t top;
    int32_t right;
    int32_t bottom;
} SturdyFrameExtents;

/// One connected monitor. Read with `sturdy_display_get`; the name and the modes come from their own calls.
typedef struct SturdyDisplayInfo {
    /// Set to `sizeof(SturdyDisplayInfo)` before the call.
    uint32_t struct_size;
    /// Stable for as long as the monitor stays connected; pass it as a fullscreen target's `display_id`.
    uint32_t id;
    SturdyWindowRect bounds;
    SturdyWindowRect usable_bounds;
    float content_scale;
    float refresh_rate_hz;
    SturdyBool hdr_enabled;
    SturdyBool primary;
    SturdyDisplayMode current_mode;
    /// How many modes `sturdy_display_mode` can read.
    uint32_t mode_count;
    /// Panel size in millimeters; 0 when the provider cannot tell.
    uint32_t physical_width_mm;
    uint32_t physical_height_mm;
    SturdyDisplayOrientation orientation;
} SturdyDisplayInfo;

/// Each operation a window can be asked to run; the key to `sturdy_window_operation_status`.
typedef enum SturdyWindowOperation {
    STURDY_WINDOW_OP_TITLE = 0,
    STURDY_WINDOW_OP_POSITION = 1,
    STURDY_WINDOW_OP_SIZE = 2,
    STURDY_WINDOW_OP_MINIMUM_SIZE = 3,
    STURDY_WINDOW_OP_MAXIMUM_SIZE = 4,
    STURDY_WINDOW_OP_RESIZABLE = 5,
    STURDY_WINDOW_OP_OPACITY = 6,
    STURDY_WINDOW_OP_MAXIMIZE = 7,
    STURDY_WINDOW_OP_MINIMIZE = 8,
    STURDY_WINDOW_OP_RESTORE = 9,
    STURDY_WINDOW_OP_RAISE = 10,
    STURDY_WINDOW_OP_FOCUS = 11,
    STURDY_WINDOW_OP_SHOW = 12,
    STURDY_WINDOW_OP_HIDE = 13,
    STURDY_WINDOW_OP_ALWAYS_ON_TOP = 14,
    STURDY_WINDOW_OP_ASPECT_RATIO = 15,
    STURDY_WINDOW_OP_MOUSE_PASSTHROUGH = 16,
    STURDY_WINDOW_OP_FOCUSABLE = 17,
    STURDY_WINDOW_OP_AUTO_MINIMIZE = 18,
    STURDY_WINDOW_OP_PARENT = 19,
    STURDY_WINDOW_OP_KEYBOARD_GRAB = 20,
    STURDY_WINDOW_OP_MOUSE_CONFINE_RECT = 21,
    STURDY_WINDOW_OP_CURSOR_POSITION = 22,
    STURDY_WINDOW_OP_GLOBAL_CURSOR_POSITION = 23,
    STURDY_WINDOW_OP_MOUSE_CAPTURE = 24,
    STURDY_WINDOW_OP_CUSTOM_CURSOR = 25,
    STURDY_WINDOW_OP_ANIMATED_CURSOR = 26,
    STURDY_WINDOW_OP_CLEAR_CUSTOM_CURSOR = 27,
    STURDY_WINDOW_OP_TEXT_INPUT_OPTIONS = 28,
    STURDY_WINDOW_OP_FULLSCREEN_TARGET = 29,
    STURDY_WINDOW_OP_WINDOW_TYPE = 30,
    STURDY_WINDOW_OP_SHAPE = 31,
    STURDY_WINDOW_OP_DISPLAY_GAMMA = 32,
    STURDY_WINDOW_OP_ICON = 33,
    STURDY_WINDOW_OP_ATTENTION = 34,
    STURDY_WINDOW_OP_TASKBAR_PROGRESS = 35,
    STURDY_WINDOW_OP_HIT_TEST_REGIONS = 36,
    STURDY_WINDOW_OP_SYSTEM_MENU = 37,
    /// Query: the text is the clipboard's text.
    STURDY_WINDOW_OP_CLIPBOARD_TEXT = 38,
    STURDY_WINDOW_OP_SET_CLIPBOARD_TEXT = 39,
    /// Query: the list is the MIME types on the clipboard.
    STURDY_WINDOW_OP_CLIPBOARD_MIME_TYPES = 40,
    /// Query: the bytes are the clipboard's data in the asked MIME type; the flag says whether it was there.
    STURDY_WINDOW_OP_CLIPBOARD_DATA = 41,
    STURDY_WINDOW_OP_SET_CLIPBOARD_DATA = 42,
    /// Query: the text is the key's name on the current layout.
    STURDY_WINDOW_OP_KEY_NAME = 43,
    /// Query: the flag says whether the key is held.
    STURDY_WINDOW_OP_KEY_DOWN = 44,
    /// Query: the bytes are the display's ICC profile.
    STURDY_WINDOW_OP_ICC_PROFILE = 45,
    /// A file dialog parented to the window (`sturdy_window_show_file_dialog`); the answer comes through its callback.
    STURDY_WINDOW_OP_FILE_DIALOG = 46,
    /// A message box over the window (`sturdy_window_show_message_box`); the pressed button is the status's `number`.
    STURDY_WINDOW_OP_MESSAGE_BOX = 47,
    STURDY_WINDOW_OP_COUNT = 48,
    STURDY_WINDOW_OP_FORCE_U32 = 0x7fffffff
} SturdyWindowOperation;

typedef enum SturdyWindowErrorKind {
    STURDY_WINDOW_ERROR_NONE = 0,
    /// The provider or system cannot do it. Not a bug: check `sturdy_window_feature` first.
    STURDY_WINDOW_ERROR_UNSUPPORTED = 1,
    STURDY_WINDOW_ERROR_INVALID_ARGUMENT = 2,
    STURDY_WINDOW_ERROR_FAILED = 3,
    STURDY_WINDOW_ERROR_KIND_FORCE_U32 = 0x7fffffff
} SturdyWindowErrorKind;

/// The outcome of the last run of one operation on one window.
typedef struct SturdyWindowOperationStatus {
    /// Set to `sizeof(SturdyWindowOperationStatus)` before the call.
    uint32_t struct_size;
    /// False until the operation has run once on that window.
    SturdyBool completed;
    SturdyBool ok;
    SturdyWindowErrorKind error;
    /// A query's boolean answer (`KEY_DOWN`, `CLIPBOARD_DATA`'s "was present").
    SturdyBool flag;
    /// Sizes of the query's outputs, for sizing the buffers passed to the `_output_` functions.
    uint32_t text_length;
    uint32_t bytes_size;
    uint32_t list_count;
    /// A numeric answer: the index of the button a message box returned (-1 when closed another way).
    int32_t number;
} SturdyWindowOperationStatus;

/// Rectangles of a custom title bar; see `sturdy_window_set_hit_test_regions`.
typedef struct SturdyHitTestRegions {
    /// Set to `sizeof(SturdyHitTestRegions)` before the call.
    uint32_t struct_size;
    SturdyBool enabled;
    /// Thickness of the invisible resize border, in window units.
    uint32_t resize_border;
    /// Areas that drag the window; `no_drag` areas inside them (buttons) do not.
    const SturdyWindowRect *drag;
    uint32_t drag_count;
    const SturdyWindowRect *no_drag;
    uint32_t no_drag_count;
} SturdyHitTestRegions;

/// One frame of an animated cursor: tightly packed RGBA8 (`width * height * 4` bytes, the size given to the call).
typedef struct SturdyCursorFrame {
    const uint8_t *rgba;
    uint32_t duration_ms;
} SturdyCursorFrame;

/// Creation-time window behavior, for `sturdy_window_spawn_ex`. Populate with `sturdy_window_creation_options_init`.
typedef struct SturdyWindowCreationOptions {
    /// Set to `sizeof(SturdyWindowCreationOptions)` before the call.
    uint32_t struct_size;
    SturdyBool always_on_top;
    SturdyBool maximized;
    SturdyBool minimized;
    /// False creates a window that never takes keyboard focus.
    SturdyBool focusable;
    SturdyBool mouse_passthrough;
    SturdyBool has_auto_minimize;
    SturdyBool auto_minimize_on_focus_loss;
    SturdyWindowType window_type;
    /// Make the window a child of `parent` (a live window's surface).
    SturdyBool has_parent;
    SturdySurface parent;
    SturdyBool modal;
    /// 0 leaves a dimension unconstrained.
    uint32_t min_width;
    uint32_t min_height;
    uint32_t max_width;
    uint32_t max_height;
    /// Width / height limits; 0 and 0 mean none.
    float aspect_min;
    float aspect_max;
    SturdyFullscreenTarget fullscreen_target;
} SturdyWindowCreationOptions;

STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_text_input_options_init(SturdyTextInputOptions *options);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_window_creation_options_init(SturdyWindowCreationOptions *options);

/// `sturdy_window_spawn` with creation-time behavior. `options` may be null for the defaults.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_window_spawn_ex(SturdyEngine engine,
                                                               const SturdyWindowConfig *config,
                                                               const SturdyWindowCreationOptions *options,
                                                               uint64_t *out_request_id);

/// Whether, and how fully, a window supports a feature. Reads the snapshot, so it is current as of the last frame.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_window_feature(SturdyEngine engine, SturdySurface surface, SturdyWindowFeature feature,
                                                              SturdyFeatureSupport *out_support);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_window_frame_extents(SturdyEngine engine, SturdySurface surface, SturdyFrameExtents *out_extents);
/// The part of the client area not under notches or system bars (the whole area on desktops).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_window_safe_area(SturdyEngine engine, SturdySurface surface, SturdyWindowRect *out_area);
/// The display the window is mostly on; `*out_has_display` is false when the provider cannot say.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_window_display_id(SturdyEngine engine, SturdySurface surface, SturdyBool *out_has_display,
                                                                 uint32_t *out_display_id);

/// How many monitors are connected (refreshed when the window system reports a change).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_display_count(SturdyEngine engine, uint32_t *out_count);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_display_get(SturdyEngine engine, uint32_t index, SturdyDisplayInfo *out_info);
/// The monitor's name. See the string-output convention above.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_display_name(SturdyEngine engine, uint32_t index, char *buffer, size_t capacity, size_t *out_length);
/// Mode `mode_index` (below `SturdyDisplayInfo::mode_count`) of monitor `index`.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_display_mode(SturdyEngine engine, uint32_t index, uint32_t mode_index, SturdyDisplayMode *out_mode);

/// The outcome of the last run of `operation` on a window. `completed` is false until it has run.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_window_operation_status(SturdyEngine engine, SturdySurface surface, SturdyWindowOperation operation,
                                                                       SturdyWindowOperationStatus *out_status);
/// The platform's message for a failed operation. See the string-output convention above.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_window_operation_message(SturdyEngine engine, SturdySurface surface, SturdyWindowOperation operation,
                                                                        char *buffer, size_t capacity, size_t *out_length);
/// A query's text output. See the string-output convention above.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_window_operation_text(SturdyEngine engine, SturdySurface surface, SturdyWindowOperation operation,
                                                                     char *buffer, size_t capacity, size_t *out_length);
/// A query's byte output: writes up to `capacity` bytes and sets `*out_size` to the full size.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_window_operation_bytes(SturdyEngine engine, SturdySurface surface, SturdyWindowOperation operation,
                                                                      uint8_t *buffer, size_t capacity, size_t *out_size);
/// Entry `index` of a query's list output. See the string-output convention above.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_window_operation_list_item(SturdyEngine engine, SturdySurface surface, SturdyWindowOperation operation,
                                                                          uint32_t index, char *buffer, size_t capacity, size_t *out_length);

// -- Basics --
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_window_set_title(SturdyEngine engine, SturdySurface surface, const char *title);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_window_set_position(SturdyEngine engine, SturdySurface surface, int32_t x, int32_t y);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_window_set_size(SturdyEngine engine, SturdySurface surface, uint32_t width, uint32_t height);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_window_set_minimum_size(SturdyEngine engine, SturdySurface surface, uint32_t width, uint32_t height);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_window_set_maximum_size(SturdyEngine engine, SturdySurface surface, uint32_t width, uint32_t height);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_window_set_resizable(SturdyEngine engine, SturdySurface surface, SturdyBool resizable);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_window_set_opacity(SturdyEngine engine, SturdySurface surface, float opacity);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_window_maximize(SturdyEngine engine, SturdySurface surface);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_window_minimize(SturdyEngine engine, SturdySurface surface);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_window_restore(SturdyEngine engine, SturdySurface surface);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_window_raise(SturdyEngine engine, SturdySurface surface);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_window_focus(SturdyEngine engine, SturdySurface surface);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_window_show(SturdyEngine engine, SturdySurface surface);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_window_hide(SturdyEngine engine, SturdySurface surface);

// -- Behavior --
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_window_set_always_on_top(SturdyEngine engine, SturdySurface surface, SturdyBool enabled);
/// Constrains resizing to width/height ratios in [min, max]; 0 and 0 remove the constraint. GLFW holds one exact ratio.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_window_set_aspect_ratio(SturdyEngine engine, SturdySurface surface, float min_ratio, float max_ratio);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_window_set_mouse_passthrough(SturdyEngine engine, SturdySurface surface, SturdyBool enabled);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_window_set_focusable(SturdyEngine engine, SturdySurface surface, SturdyBool enabled);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_window_set_auto_minimize_on_focus_loss(SturdyEngine engine, SturdySurface surface, SturdyBool enabled);
/// Makes the window a child of `parent`; null detaches. A modal child blocks its parent where the system allows.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_window_set_parent(SturdyEngine engine, SturdySurface surface, const SturdySurface *parent, SturdyBool modal);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_window_set_keyboard_grab(SturdyEngine engine, SturdySurface surface, SturdyBool enabled);
/// Confines the cursor to a client-area rectangle; null releases it.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_window_set_mouse_confine_rect(SturdyEngine engine, SturdySurface surface, const SturdyWindowRect *rect);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_window_set_cursor_position(SturdyEngine engine, SturdySurface surface, int32_t x, int32_t y);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_window_set_global_cursor_position(SturdyEngine engine, SturdySurface surface, int32_t x, int32_t y);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_window_set_mouse_capture(SturdyEngine engine, SturdySurface surface, SturdyBool enabled);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_window_set_fullscreen_target(SturdyEngine engine, SturdySurface surface, const SturdyFullscreenTarget *target);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_window_set_window_type(SturdyEngine engine, SturdySurface surface, SturdyWindowType type);
/// Sets a display's gamma (1.0 = unchanged); `has_display` false uses the window's display.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_window_set_display_gamma(SturdyEngine engine, SturdySurface surface, SturdyBool has_display,
                                                                        uint32_t display_id, float gamma);

// -- Cursor, shape, icon --
/// A cursor drawn from an RGBA8 image (`width * height * 4` bytes) with its hot spot in image pixels.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_window_set_custom_cursor(SturdyEngine engine, SturdySurface surface, uint32_t width, uint32_t height,
                                                                        const uint8_t *rgba, int32_t hot_x, int32_t hot_y);
/// A cursor cycling through `frame_count` same-sized frames; the hot spot is shared by every frame.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_window_set_animated_cursor(SturdyEngine engine, SturdySurface surface, uint32_t width, uint32_t height,
                                                                          const SturdyCursorFrame *frames, uint32_t frame_count, int32_t hot_x,
                                                                          int32_t hot_y);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_window_clear_custom_cursor(SturdyEngine engine, SturdySurface surface);
/// A non-rectangular outline from `width * height` coverage bytes (above 127 = inside). Null `coverage` restores the rectangle.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_window_set_shape(SturdyEngine engine, SturdySurface surface, uint32_t width, uint32_t height,
                                                                const uint8_t *coverage);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_window_set_icon(SturdyEngine engine, SturdySurface surface, uint32_t width, uint32_t height,
                                                               const uint8_t *rgba);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_window_request_attention(SturdyEngine engine, SturdySurface surface, SturdyAttentionRequest request);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_window_set_taskbar_progress(SturdyEngine engine, SturdySurface surface, SturdyTaskbarProgress state,
                                                                           float value);
/// Installs (or, with `enabled` false, removes) the drag and resize regions of a custom title bar.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_window_set_hit_test_regions(SturdyEngine engine, SturdySurface surface, const SturdyHitTestRegions *regions);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_window_show_system_menu(SturdyEngine engine, SturdySurface surface, int32_t x, int32_t y);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_window_start_text_input_ex(SturdyEngine engine, SturdySurface surface, const SturdyTextInputOptions *options);

// -- Clipboard and input queries --
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_window_query_clipboard_text(SturdyEngine engine, SturdySurface surface);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_window_set_clipboard_text(SturdyEngine engine, SturdySurface surface, const char *text);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_window_query_clipboard_mime_types(SturdyEngine engine, SturdySurface surface);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_window_query_clipboard_data(SturdyEngine engine, SturdySurface surface, const char *mime_type);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_window_set_clipboard_data(SturdyEngine engine, SturdySurface surface, const char *mime_type,
                                                                         const uint8_t *bytes, size_t size);
/// Asks for a key's name on the current layout. `key` is the `key_code` value input events report.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_window_query_key_name(SturdyEngine engine, SturdySurface surface, int32_t key);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_window_query_key_down(SturdyEngine engine, SturdySurface surface, int32_t key);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_window_query_icc_profile(SturdyEngine engine, SturdySurface surface);

// ---------------------------------------------------------------------------------------------
// Desktop services: process-wide, whatever the window provider
// ---------------------------------------------------------------------------------------------

typedef enum SturdyFileDialogKind {
    STURDY_FILE_DIALOG_OPEN_FILE = 0,
    STURDY_FILE_DIALOG_SAVE_FILE = 1,
    STURDY_FILE_DIALOG_OPEN_FOLDER = 2,
    STURDY_FILE_DIALOG_KIND_FORCE_U32 = 0x7fffffff
} SturdyFileDialogKind;

typedef struct SturdyFileFilter {
    const char *name;
    /// Extensions without the dot, separated by `;` ("png;jpg"), or "*".
    const char *pattern;
} SturdyFileFilter;

typedef struct SturdyFileDialogOptions {
    /// Set to `sizeof(SturdyFileDialogOptions)` before the call.
    uint32_t struct_size;
    SturdyFileDialogKind kind;
    const char *title;
    const char *accept_label;
    const char *cancel_label;
    const char *default_location;
    const SturdyFileFilter *filters;
    uint32_t filter_count;
    SturdyBool allow_multiple;
} SturdyFileDialogOptions;

/// Called once when the dialog closes, possibly on another thread. `paths` holds `count` strings valid only during the
/// call (none when `cancelled`); `filter_index` is the active filter or -1; `error` is null unless the dialog failed.
typedef void(STURDY_ABI_CALL *SturdyFileDialogCallback)(void *user, const char *const *paths, uint32_t count, int32_t filter_index,
                                                       SturdyBool cancelled, const char *error);

/// Opens a file or folder dialog and returns at once; `callback` reports the outcome.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_desktop_show_file_dialog(SturdyEngine engine, const SturdyFileDialogOptions *options,
                                                                        SturdyFileDialogCallback callback, void *user);

typedef enum SturdyMessageBoxKind {
    STURDY_MESSAGE_BOX_INFORMATION = 0,
    STURDY_MESSAGE_BOX_WARNING = 1,
    STURDY_MESSAGE_BOX_ERROR = 2,
    STURDY_MESSAGE_BOX_KIND_FORCE_U32 = 0x7fffffff
} SturdyMessageBoxKind;

typedef struct SturdyMessageBoxOptions {
    /// Set to `sizeof(SturdyMessageBoxOptions)` before the call.
    uint32_t struct_size;
    SturdyMessageBoxKind kind;
    const char *title;
    const char *message;
    /// Button labels, left to right; none gives a single "OK".
    const char *const *buttons;
    uint32_t button_count;
    /// Button chosen by Enter / Escape (an index), or -1.
    int32_t default_button;
    int32_t escape_button;
} SturdyMessageBoxOptions;

/// Shows a message box and blocks until it is dismissed; writes the pressed button's index (or -1). Main thread only.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_desktop_show_message_box(SturdyEngine engine, const SturdyMessageBoxOptions *options,
                                                                        int32_t *out_button);
/// `sturdy_desktop_show_file_dialog` as a child of a window: the dialog stays above it and is attached to it by the window
/// system. Queued like every window request; `callback` is called once when the dialog closes.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_window_show_file_dialog(SturdyEngine engine, SturdySurface surface, const SturdyFileDialogOptions *options,
                                                                       SturdyFileDialogCallback callback, void *user);
/// `sturdy_desktop_show_message_box` over a window. Queued: it blocks that window's thread until dismissed, and the
/// pressed button arrives as `sturdy_window_operation_status(..., STURDY_WINDOW_OP_MESSAGE_BOX, ...).number`.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_window_show_message_box(SturdyEngine engine, SturdySurface surface, const SturdyMessageBoxOptions *options);
/// Allows or inhibits the screen saver / display blanking (games turn it off).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_desktop_set_screensaver_enabled(SturdyBool enabled);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_desktop_screensaver_enabled(SturdyBool *out_enabled);
/// Delivers tray clicks for a program whose windows are not pumping SDL. Cheap when no tray exists.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_desktop_pump_events(void);

/// A notification-area / menu-bar icon. Owned: lives until `sturdy_tray_destroy`.
typedef struct SturdyTray {
    uint64_t token;
} SturdyTray;

/// Called on the main thread when a tray menu entry is clicked; `id` is the entry's `id`.
typedef void(STURDY_ABI_CALL *SturdyTrayCallback)(void *user, uint32_t id);

typedef struct SturdyTrayEntry {
    /// Reported to the callback; unique within the menu.
    uint32_t id;
    const char *label;
    SturdyBool separator;
    SturdyBool checkable;
    SturdyBool checked;
    SturdyBool enabled;
    /// A submenu of `submenu_count` entries; when non-zero the row opens it and `id` is not reported.
    const struct SturdyTrayEntry *submenu;
    uint32_t submenu_count;
} SturdyTrayEntry;

/// Creates a tray icon (RGBA8 `width * height * 4` bytes) with a menu. Fails with `STURDY_ERROR_NOT_AVAILABLE` when the system has no tray.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_tray_create(SturdyEngine engine, uint32_t width, uint32_t height, const uint8_t *rgba, const char *tooltip,
                                                           const SturdyTrayEntry *entries, uint32_t entry_count, SturdyTrayCallback callback, void *user,
                                                           SturdyTray *out_tray);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_tray_set_icon(SturdyTray tray, uint32_t width, uint32_t height, const uint8_t *rgba);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_tray_set_tooltip(SturdyTray tray, const char *tooltip);
/// Replaces the whole menu.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_tray_set_menu(SturdyTray tray, const SturdyTrayEntry *entries, uint32_t entry_count);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_tray_destroy(SturdyTray tray);

// ---------------------------------------------------------------------------------------------
// Gamepads and joysticks: process-wide, whatever the window provider
// ---------------------------------------------------------------------------------------------
//
// Pads keep reporting while no window has focus, and a program has the same pads whichever provider draws its windows.
// A pad with a gamepad mapping (`mapped`) follows the standard layout read by `sturdy_gamepad_state`; any other joystick
// (flight stick, wheel, pedals) is read raw with `sturdy_gamepad_raw_read`.

typedef enum SturdyGamepadKind {
    STURDY_GAMEPAD_KIND_UNKNOWN = 0,
    STURDY_GAMEPAD_KIND_STANDARD = 1,
    STURDY_GAMEPAD_KIND_XBOX360 = 2,
    STURDY_GAMEPAD_KIND_XBOX_ONE = 3,
    STURDY_GAMEPAD_KIND_PS3 = 4,
    STURDY_GAMEPAD_KIND_PS4 = 5,
    STURDY_GAMEPAD_KIND_PS5 = 6,
    STURDY_GAMEPAD_KIND_SWITCH_PRO = 7,
    STURDY_GAMEPAD_KIND_JOYCON_LEFT = 8,
    STURDY_GAMEPAD_KIND_JOYCON_RIGHT = 9,
    STURDY_GAMEPAD_KIND_JOYCON_PAIR = 10,
    STURDY_GAMEPAD_KIND_GAMECUBE = 11,
    STURDY_GAMEPAD_KIND_STEAM = 12,
    STURDY_GAMEPAD_KIND_FORCE_U32 = 0x7fffffff
} SturdyGamepadKind;

typedef enum SturdyGamepadConnection {
    STURDY_GAMEPAD_CONNECTION_UNKNOWN = 0,
    STURDY_GAMEPAD_CONNECTION_WIRED = 1,
    STURDY_GAMEPAD_CONNECTION_WIRELESS = 2,
    STURDY_GAMEPAD_CONNECTION_FORCE_U32 = 0x7fffffff
} SturdyGamepadConnection;

/// The standard layout's buttons; bit `n` of `SturdyGamepadState::buttons` is the button with value `n`.
typedef enum SturdyGamepadButton {
    STURDY_GAMEPAD_BUTTON_SOUTH = 0,
    STURDY_GAMEPAD_BUTTON_EAST = 1,
    STURDY_GAMEPAD_BUTTON_WEST = 2,
    STURDY_GAMEPAD_BUTTON_NORTH = 3,
    STURDY_GAMEPAD_BUTTON_BACK = 4,
    STURDY_GAMEPAD_BUTTON_GUIDE = 5,
    STURDY_GAMEPAD_BUTTON_START = 6,
    STURDY_GAMEPAD_BUTTON_LEFT_STICK = 7,
    STURDY_GAMEPAD_BUTTON_RIGHT_STICK = 8,
    STURDY_GAMEPAD_BUTTON_LEFT_SHOULDER = 9,
    STURDY_GAMEPAD_BUTTON_RIGHT_SHOULDER = 10,
    STURDY_GAMEPAD_BUTTON_DPAD_UP = 11,
    STURDY_GAMEPAD_BUTTON_DPAD_DOWN = 12,
    STURDY_GAMEPAD_BUTTON_DPAD_LEFT = 13,
    STURDY_GAMEPAD_BUTTON_DPAD_RIGHT = 14,
    STURDY_GAMEPAD_BUTTON_MISC1 = 15,
    STURDY_GAMEPAD_BUTTON_RIGHT_PADDLE1 = 16,
    STURDY_GAMEPAD_BUTTON_LEFT_PADDLE1 = 17,
    STURDY_GAMEPAD_BUTTON_RIGHT_PADDLE2 = 18,
    STURDY_GAMEPAD_BUTTON_LEFT_PADDLE2 = 19,
    STURDY_GAMEPAD_BUTTON_TOUCHPAD = 20,
    STURDY_GAMEPAD_BUTTON_MISC2 = 21,
    STURDY_GAMEPAD_BUTTON_MISC3 = 22,
    STURDY_GAMEPAD_BUTTON_MISC4 = 23,
    STURDY_GAMEPAD_BUTTON_MISC5 = 24,
    STURDY_GAMEPAD_BUTTON_MISC6 = 25,
    STURDY_GAMEPAD_BUTTON_FORCE_U32 = 0x7fffffff
} SturdyGamepadButton;

/// The standard layout's axes: the sticks run -1 to 1, the triggers 0 to 1.
typedef enum SturdyGamepadAxis {
    STURDY_GAMEPAD_AXIS_LEFT_X = 0,
    STURDY_GAMEPAD_AXIS_LEFT_Y = 1,
    STURDY_GAMEPAD_AXIS_RIGHT_X = 2,
    STURDY_GAMEPAD_AXIS_RIGHT_Y = 3,
    STURDY_GAMEPAD_AXIS_LEFT_TRIGGER = 4,
    STURDY_GAMEPAD_AXIS_RIGHT_TRIGGER = 5,
    STURDY_GAMEPAD_AXIS_FORCE_U32 = 0x7fffffff
} SturdyGamepadAxis;

typedef enum SturdyGamepadSensor {
    STURDY_GAMEPAD_SENSOR_ACCELEROMETER = 0,
    STURDY_GAMEPAD_SENSOR_GYROSCOPE = 1,
    STURDY_GAMEPAD_SENSOR_FORCE_U32 = 0x7fffffff
} SturdyGamepadSensor;

/// One connected device. Read with `sturdy_gamepad_get`; the name comes from `sturdy_gamepad_name`.
typedef struct SturdyGamepadInfo {
    /// Set to `sizeof(SturdyGamepadInfo)` before the call.
    uint32_t struct_size;
    /// Stable while the device stays connected; pass it to the other gamepad functions.
    uint32_t id;
    SturdyGamepadKind kind;
    uint16_t vendor;
    uint16_t product;
    SturdyGamepadConnection connection;
    /// The player slot (0-based), or -1.
    int32_t player_index;
    /// True when the device follows the standard layout (`sturdy_gamepad_state`); false for a raw joystick.
    SturdyBool mapped;
    SturdyBool has_rumble;
    SturdyBool has_trigger_rumble;
    SturdyBool has_led;
    SturdyBool has_accelerometer;
    SturdyBool has_gyroscope;
    SturdyBool has_touchpad;
    /// -1 when unknown.
    int32_t battery_percent;
    SturdyBool charging;
} SturdyGamepadInfo;

typedef struct SturdyGamepadState {
    /// Set to `sizeof(SturdyGamepadState)` before the call.
    uint32_t struct_size;
    /// Bit `n` is the `SturdyGamepadButton` with value `n`.
    uint32_t buttons;
    float axes[6];
} SturdyGamepadState;

typedef enum SturdyGamepadEventKind {
    STURDY_GAMEPAD_EVENT_CONNECTED = 0,
    STURDY_GAMEPAD_EVENT_DISCONNECTED = 1,
    STURDY_GAMEPAD_EVENT_KIND_FORCE_U32 = 0x7fffffff
} SturdyGamepadEventKind;

typedef struct SturdyGamepadEvent {
    SturdyGamepadEventKind kind;
    uint32_t id;
} SturdyGamepadEvent;

/// How many devices are connected (also starts the joystick subsystem on first use).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_gamepad_count(uint32_t *out_count);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_gamepad_get(uint32_t index, SturdyGamepadInfo *out_info);
/// The device's name. See the string-output convention above.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_gamepad_name(uint32_t index, char *buffer, size_t capacity, size_t *out_length);
/// The current state of a mapped gamepad (`STURDY_ERROR_NOT_AVAILABLE` for an unknown or unmapped device).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_gamepad_state(uint32_t id, SturdyGamepadState *out_state);
/// How many axes, buttons and hats a device reports raw.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_gamepad_raw_counts(uint32_t id, uint32_t *out_axes, uint32_t *out_buttons, uint32_t *out_hats);
/// A device as the hardware reports it. Each buffer may be null; axes are -1 to 1, buttons 0/1, hats a bit set (1 up,
/// 2 right, 4 down, 8 left).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_gamepad_raw_read(uint32_t id, float *axes, uint32_t axes_capacity, uint8_t *buttons,
                                                                uint32_t buttons_capacity, uint8_t *hats, uint32_t hats_capacity);
/// Devices connected or disconnected since the last call: writes up to `capacity` events and sets `*out_count`.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_gamepad_take_events(SturdyGamepadEvent *events, uint32_t capacity, uint32_t *out_count);
/// Motor strengths are 0..1; the rumble stops after `duration_ms`.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_gamepad_rumble(uint32_t id, float low_frequency, float high_frequency, uint32_t duration_ms);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_gamepad_rumble_triggers(uint32_t id, float left, float right, uint32_t duration_ms);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_gamepad_set_led(uint32_t id, uint8_t red, uint8_t green, uint8_t blue);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_gamepad_set_player_index(uint32_t id, int32_t player_index);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_gamepad_set_sensor_enabled(uint32_t id, SturdyGamepadSensor sensor, SturdyBool enabled);
/// x, y, z of an enabled sensor (m/s^2 for the accelerometer, rad/s for the gyroscope).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_gamepad_sensor(uint32_t id, SturdyGamepadSensor sensor, float out_xyz[3]);

// -- Per-tick input state for touch, pens and gamepads --
//
// The engine folds these into its input state each tick, like the keyboard and mouse. Touch and pen need nothing turned on
// (a window delivers them when the hardware and provider have them: see `STURDY_WINDOW_FEATURE_TOUCH_INPUT` and
// `..._PEN_INPUT`). Gamepads are sampled only after `sturdy_input_set_gamepads_enabled`, because sampling starts the joystick
// subsystem.

/// One finger on a touch screen or pad. A lifted finger is listed for the tick it lifted in, then disappears.
typedef struct SturdyTouchPoint {
    /// The window the finger is over (a `SturdySurface::id`).
    uint64_t window;
    uint64_t device;
    uint64_t finger;
    /// Window coordinates.
    float x;
    float y;
    /// Movement since the previous tick.
    float dx;
    float dy;
    float pressure;
    SturdyBool down;
    SturdyBool just_pressed;
    SturdyBool just_released;
    /// The system took the touch away (a palm, a gesture): treat it as released without activating anything.
    SturdyBool cancelled;
} SturdyTouchPoint;

/// One pen. Listed while in range, and for the tick it left range in.
typedef struct SturdyPenPoint {
    uint64_t window;
    uint32_t pen;
    float x;
    float y;
    SturdyBool in_range;
    /// The tip is on the surface.
    SturdyBool down;
    SturdyBool eraser;
    SturdyBool just_down;
    SturdyBool just_up;
    /// Pressure 0..1, tilt in degrees, distance 0..1, rotation in degrees, slider 0..1, barrel pressure 0..1.
    float pressure;
    float x_tilt;
    float y_tilt;
    float distance;
    float rotation;
    float slider;
    float tangential_pressure;
    /// Bit `n` is barrel button `n + 1`.
    uint32_t buttons;
} SturdyPenPoint;

/// One mapped gamepad as it is this tick; the masks hold the buttons that changed since the last tick.
typedef struct SturdyGamepadFrame {
    uint32_t id;
    /// Bit `n` is the `SturdyGamepadButton` with value `n`.
    uint32_t buttons;
    uint32_t pressed_this_tick;
    uint32_t released_this_tick;
    float axes[6];
} SturdyGamepadFrame;

STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_input_touch_count(SturdyEngine engine, uint32_t *out_count);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_input_touch_get(SturdyEngine engine, uint32_t index, SturdyTouchPoint *out_point);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_input_pen_count(SturdyEngine engine, uint32_t *out_count);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_input_pen_get(SturdyEngine engine, uint32_t index, SturdyPenPoint *out_point);
/// Starts (or stops) sampling gamepads every tick. Off by default.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_input_set_gamepads_enabled(SturdyEngine engine, SturdyBool enabled);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_input_gamepad_count(SturdyEngine engine, uint32_t *out_count);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_input_gamepad_get(SturdyEngine engine, uint32_t index, SturdyGamepadFrame *out_frame);
/// Pads plugged or unplugged since the previous tick.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_input_gamepad_event_count(SturdyEngine engine, uint32_t *out_count);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_input_gamepad_event_get(SturdyEngine engine, uint32_t index, SturdyGamepadEvent *out_event);

// -- Modern controller features --
//
// What a pad has and every feature of the Xbox, DualSense and Nintendo pads, the same call on every platform: adaptive triggers
// (with a fallback ladder for pads that lack them), touchpads, lights, motion, button labels per pad family, mappings for any
// layout, Steam Input, and named input actions with run-time rebinding. Features a pad lacks return STURDY_OK from the calls that
// are best-effort (`sturdy_gamepad_set_trigger_effect` says how it was done) and STURDY_ERROR_NOT_AVAILABLE from the ones that
// cannot be (`sturdy_gamepad_set_mic_light` on a pad without one).

typedef enum SturdyGamepadFamily {
    STURDY_GAMEPAD_FAMILY_UNKNOWN = 0,
    STURDY_GAMEPAD_FAMILY_XBOX = 1,
    STURDY_GAMEPAD_FAMILY_PLAYSTATION = 2,
    STURDY_GAMEPAD_FAMILY_NINTENDO = 3,
    STURDY_GAMEPAD_FAMILY_STEAM = 4,
    STURDY_GAMEPAD_FAMILY_GENERIC = 5,
    STURDY_GAMEPAD_FAMILY_FORCE_U32 = 0x7fffffff
} SturdyGamepadFamily;

typedef enum SturdyGamepadBackend {
    /// SDL, every platform.
    STURDY_GAMEPAD_BACKEND_SDL = 0,
    /// SDL, with Steam Input's own output features layered on.
    STURDY_GAMEPAD_BACKEND_SDL_WITH_STEAM_INPUT = 1,
    /// Windows GameInput.
    STURDY_GAMEPAD_BACKEND_GAME_INPUT = 2,
    STURDY_GAMEPAD_BACKEND_FORCE_U32 = 0x7fffffff
} SturdyGamepadBackend;

/// What a pad has. Read with `sturdy_gamepad_capabilities`.
typedef struct SturdyGamepadCapabilities {
    /// Set to `sizeof(SturdyGamepadCapabilities)` before the call.
    uint32_t struct_size;
    SturdyGamepadFamily family;
    SturdyGamepadKind kind;
    /// Bit `n` is the `SturdyGamepadButton` with value `n`: the buttons the pad really has.
    uint32_t buttons_present;
    SturdyBool rumble;
    /// Motors in the triggers (Xbox One family).
    SturdyBool trigger_rumble;
    /// Resistance motors in the triggers (DualSense family).
    SturdyBool adaptive_triggers;
    SturdyBool hd_haptics;
    SturdyBool rgb_led;
    SturdyBool mono_led;
    SturdyBool player_led;
    SturdyBool mic_led;
    SturdyBool accelerometer;
    SturdyBool gyroscope;
    SturdyBool battery;
    SturdyBool wireless;
    /// True when Steam Input owns this pad (its output goes through Steam).
    SturdyBool steam_input;
    uint32_t player_led_count;
    uint32_t touchpad_count;
    uint32_t touchpad_fingers;
    uint32_t firmware;
    /// Which service delivers the pad's input.
    SturdyGamepadBackend backend;
    /// Lights that can be colored separately: bit 0 left stick, 1 right stick, 2 d-pad, 3 face buttons, 4 center light, 5 keyboard keys, 6 and 7
    /// headset. A pad with one lightbar has bit 4.
    uint32_t lighting_groups;
    /// Motors `sturdy_gamepad_play_haptic` plays real waveforms on (GameInput pads).
    uint32_t haptic_motors;
} SturdyGamepadCapabilities;

STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_gamepad_capabilities(uint32_t id, SturdyGamepadCapabilities *out_capabilities);

/// Windows GameInput, the engine's own backend for Xbox-class pads (impulse triggers, Guide and Share buttons, background input): whether it
/// is running, and which GameInput API version (1 to 4) the engine was built against (0 when the build has none). Pads it serves have ids of
/// 0x80000000 and up and work with every `sturdy_gamepad_*` function; where GameInput and SDL both see a pad it is listed once, as GameInput's.
typedef struct SturdyGameInputStatus {
    /// Set to `sizeof(SturdyGameInputStatus)` before the call.
    uint32_t struct_size;
    /// The build has GameInput support (Windows, with `GameInput.h` found at configure time).
    SturdyBool built;
    /// The service started: it is installed, and the engine is reading pads through it.
    SturdyBool running;
    uint32_t api_version;
    /// Pads GameInput serves right now.
    uint32_t pad_count;
} SturdyGameInputStatus;

STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_gamepad_game_input_status(SturdyGameInputStatus *out_status);

typedef enum SturdyGamepadTriggerSide {
    STURDY_GAMEPAD_TRIGGER_LEFT = 0,
    STURDY_GAMEPAD_TRIGGER_RIGHT = 1,
    STURDY_GAMEPAD_TRIGGER_SIDE_FORCE_U32 = 0x7fffffff
} SturdyGamepadTriggerSide;

/// What a trigger does. The set is the DualSense's, the superset of what other pads can do.
typedef enum SturdyGamepadTriggerEffectKind {
    STURDY_GAMEPAD_TRIGGER_EFFECT_OFF = 0,
    /// Constant resistance from `position` to the end of the pull.
    STURDY_GAMEPAD_TRIGGER_EFFECT_FEEDBACK = 1,
    /// Resistance between `position` and `end_position`, then a click through, like a gun trigger.
    STURDY_GAMEPAD_TRIGGER_EFFECT_WEAPON = 2,
    /// Vibration from `position` to the end of the pull, `amplitude` at `frequency` Hz.
    STURDY_GAMEPAD_TRIGGER_EFFECT_VIBRATION = 3,
    /// Resistance that builds between `position` and `end_position`, then snaps (`snap_strength`).
    STURDY_GAMEPAD_TRIGGER_EFFECT_BOW = 4,
    /// Two beats per stride, like hooves.
    STURDY_GAMEPAD_TRIGGER_EFFECT_GALLOPING = 5,
    /// A fast alternation between `strength` and `snap_strength`, like a machine gun.
    STURDY_GAMEPAD_TRIGGER_EFFECT_MACHINE = 6,
    /// A resistance per tenth of the pull (`strengths`).
    STURDY_GAMEPAD_TRIGGER_EFFECT_MULTI_FEEDBACK = 7,
    /// Resistance that changes linearly from `start_strength` at `position` to `strength` at `end_position`.
    STURDY_GAMEPAD_TRIGGER_EFFECT_SLOPE = 8,
    /// A vibration amplitude per tenth of the pull (`amplitudes`), at `frequency`.
    STURDY_GAMEPAD_TRIGGER_EFFECT_MULTI_VIBRATION = 9,
    STURDY_GAMEPAD_TRIGGER_EFFECT_KIND_FORCE_U32 = 0x7fffffff
} SturdyGamepadTriggerEffectKind;

/// A trigger feel. Positions are 0 (released) to 1 (fully pulled), strengths and amplitudes 0 to 1, frequencies in Hz; they are
/// rounded to what the hardware can do (ten positions and eight strengths on a DualSense). Start from
/// `sturdy_gamepad_trigger_effect_init`.
typedef struct SturdyGamepadTriggerEffect {
    /// Set to `sizeof(SturdyGamepadTriggerEffect)` (the init function does).
    uint32_t struct_size;
    SturdyGamepadTriggerEffectKind kind;
    float position;
    float end_position;
    float strength;
    float start_strength;
    float snap_strength;
    float amplitude;
    float frequency;
    /// Machine: the length of one cycle in seconds.
    float period;
    /// Galloping: where in the stride the two beats fall, 0..1.
    float first_foot;
    float second_foot;
    float strengths[10];
    float amplitudes[10];
} SturdyGamepadTriggerEffect;

STURDY_ABI void STURDY_ABI_CALL sturdy_gamepad_trigger_effect_init(SturdyGamepadTriggerEffect *effect);

/// How a trigger's output is provided, best first.
typedef enum SturdyGamepadTriggerOutcome {
    /// The pad's own adaptive trigger motor.
    STURDY_GAMEPAD_TRIGGER_OUTCOME_NATIVE = 0,
    /// The trigger's impulse motor vibrating to suggest the effect: no resistance.
    STURDY_GAMEPAD_TRIGGER_OUTCOME_EMULATED_IMPULSE = 1,
    /// The body motors rumbling to suggest it.
    STURDY_GAMEPAD_TRIGGER_OUTCOME_EMULATED_BODY = 2,
    /// No output possible; `sturdy_gamepad_trigger_sample` still reports the feel in software so gameplay can follow it.
    STURDY_GAMEPAD_TRIGGER_OUTCOME_SOFTWARE_ONLY = 3,
    STURDY_GAMEPAD_TRIGGER_OUTCOME_FORCE_U32 = 0x7fffffff
} SturdyGamepadTriggerOutcome;

/// Sets a trigger's feel on any pad and says how it was done. Pads without adaptive triggers are driven each frame from the
/// trigger's pull (the engine does it while gamepads are enabled), so a game calls this on whatever is plugged in. Only an unknown
/// pad fails.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_gamepad_set_trigger_effect(uint32_t id, SturdyGamepadTriggerSide side,
                                                                        const SturdyGamepadTriggerEffect *effect,
                                                                        SturdyGamepadTriggerOutcome *out_outcome);

/// What an effect feels like at one pull (0..1) and time (seconds since it started), computed in software: the same on every pad.
typedef struct SturdyGamepadTriggerSample {
    float resistance;
    float vibration;
    float vibration_hz;
    /// The pull is past the effect's break point (a weapon's click, a bow's release).
    SturdyBool past_break;
} SturdyGamepadTriggerSample;

STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_gamepad_trigger_sample(const SturdyGamepadTriggerEffect *effect, float pull, float time_seconds,
                                                                     SturdyGamepadTriggerSample *out_sample);

/// One finger on a pad's touchpad; x and y are 0..1 across it, (0, 0) at the top left.
typedef struct SturdyGamepadTouchFinger {
    SturdyBool down;
    float x;
    float y;
    float pressure;
} SturdyGamepadTouchFinger;

STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_gamepad_touchpad(uint32_t id, uint32_t touchpad, SturdyGamepadTouchFinger *fingers,
                                                              uint32_t capacity, uint32_t *out_count);

/// The RGB lightbar, the player lights (a bitmask, bit 0 the first light) and the microphone-mute light (0 off, 1 on, 2 pulsing).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_gamepad_set_lightbar(uint32_t id, uint8_t red, uint8_t green, uint8_t blue);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_gamepad_set_player_lights(uint32_t id, uint8_t player_lights);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_gamepad_set_mic_light(uint32_t id, uint8_t mode);

/// The lights of a pad or keyboard that can be colored separately (`lighting_groups` bits, see `SturdyGamepadCapabilities`), a way to color
/// some of them, and a way to give them back to the system's pattern. A pad with one lightbar takes the color whichever groups are named.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_gamepad_lighting_groups(uint32_t id, uint32_t *out_groups);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_gamepad_set_lighting(uint32_t id, uint32_t groups, uint8_t red, uint8_t green, uint8_t blue);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_gamepad_reset_lighting(uint32_t id);

/// What sort of controller a device is, for choosing how to present it.
typedef enum SturdyGamepadDeviceClass {
    STURDY_GAMEPAD_CLASS_GAMEPAD = 0,
    STURDY_GAMEPAD_CLASS_WHEEL = 1,
    STURDY_GAMEPAD_CLASS_FLIGHT_STICK = 2,
    STURDY_GAMEPAD_CLASS_ARCADE_STICK = 3,
    STURDY_GAMEPAD_CLASS_THROTTLE = 4,
    STURDY_GAMEPAD_CLASS_GUITAR = 5,
    STURDY_GAMEPAD_CLASS_DRUM_KIT = 6,
    STURDY_GAMEPAD_CLASS_DANCE_PAD = 7,
    STURDY_GAMEPAD_CLASS_OTHER = 8,
    STURDY_GAMEPAD_CLASS_FORCE_U32 = 0x7fffffff
} SturdyGamepadDeviceClass;

STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_gamepad_device_class(uint32_t id, SturdyGamepadDeviceClass *out_class);

/// Where a haptic motor is.
typedef enum SturdyGamepadHapticMotor {
    STURDY_GAMEPAD_HAPTIC_ALL = 0,
    STURDY_GAMEPAD_HAPTIC_LEFT_GRIP = 1,
    STURDY_GAMEPAD_HAPTIC_RIGHT_GRIP = 2,
    STURDY_GAMEPAD_HAPTIC_LEFT_TRIGGER = 3,
    STURDY_GAMEPAD_HAPTIC_RIGHT_TRIGGER = 4,
    STURDY_GAMEPAD_HAPTIC_MOTOR_FORCE_U32 = 0x7fffffff
} SturdyGamepadHapticMotor;

typedef enum SturdyGamepadHapticOutcome {
    /// A real waveform on the motor's own channel: the motor follows the frequency.
    STURDY_GAMEPAD_HAPTIC_OUTCOME_WAVEFORM = 0,
    /// Mapped onto the rumble motors (low pitches to the heavy one, high to the light one).
    STURDY_GAMEPAD_HAPTIC_OUTCOME_RUMBLE = 1,
    STURDY_GAMEPAD_HAPTIC_OUTCOME_FORCE_U32 = 0x7fffffff
} SturdyGamepadHapticOutcome;

/// Plays a pulse on a haptic motor: `amplitude` 0..1, `frequency_hz` the pitch, for `duration_ms`. Pads whose service lets the engine play
/// waveforms on their motors (Xbox pads through GameInput) get the real thing; every other pad with rumble gets the closest thing its motors
/// can do. Fails only for an unknown pad or one with no motors at all.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_gamepad_play_haptic(uint32_t id, SturdyGamepadHapticMotor motor, float amplitude, float frequency_hz,
                                                                 uint32_t duration_ms, SturdyGamepadHapticOutcome *out_outcome);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_gamepad_stop_haptics(uint32_t id);

/// What a face button is printed as, for on-screen prompts. The pad's buttons are positional: `SOUTH` is the bottom button.
typedef enum SturdyGamepadLabel {
    STURDY_GAMEPAD_LABEL_UNKNOWN = 0,
    STURDY_GAMEPAD_LABEL_A = 1,
    STURDY_GAMEPAD_LABEL_B = 2,
    STURDY_GAMEPAD_LABEL_X = 3,
    STURDY_GAMEPAD_LABEL_Y = 4,
    STURDY_GAMEPAD_LABEL_CROSS = 5,
    STURDY_GAMEPAD_LABEL_CIRCLE = 6,
    STURDY_GAMEPAD_LABEL_SQUARE = 7,
    STURDY_GAMEPAD_LABEL_TRIANGLE = 8,
    STURDY_GAMEPAD_LABEL_FORCE_U32 = 0x7fffffff
} SturdyGamepadLabel;

STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_gamepad_button_label(SturdyGamepadKind kind, SturdyGamepadButton button, SturdyGamepadLabel *out_label);
/// "A", "Cross", "Share", "L1", "LB", ... for a button or axis on a pad of this kind.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_gamepad_button_name(SturdyGamepadKind kind, SturdyGamepadButton button, char *buffer, size_t capacity,
                                                                 size_t *out_length);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_gamepad_axis_name(SturdyGamepadKind kind, SturdyGamepadAxis axis, char *buffer, size_t capacity,
                                                               size_t *out_length);
/// The sensor's sample rate in Hz (0 when unknown).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_gamepad_sensor_rate(uint32_t id, SturdyGamepadSensor sensor, float *out_hz);

/// The mapping a pad uses (SDL's `guid,name,a:b0,...` text) and its GUID, and a way to give a pad another one: how any layout
/// works. Pass an empty string to `sturdy_gamepad_set_mapping` to go back to the default.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_gamepad_mapping(uint32_t id, char *buffer, size_t capacity, size_t *out_length);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_gamepad_guid(uint32_t id, char *buffer, size_t capacity, size_t *out_length);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_gamepad_set_mapping(uint32_t id, const char *mapping);
/// Adds a whole mapping database (`gamecontrollerdb.txt`, one mapping per line) for pads connected now or later.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_gamepad_add_mappings(const char *database_text, uint32_t *out_added);

/// Sends a raw output report to a pad's driver, for a pad family the engine does not know. The data layout is the driver's.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_gamepad_send_raw_effect(uint32_t id, const void *data, size_t size);

/// Starts (or stops) reading gyroscopes and accelerometers every tick and fusing them. Off by default.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_input_set_gamepad_motion_enabled(SturdyEngine engine, SturdyBool enabled);
/// Connects to Steam Input when the Steam client is there and pumps it every tick; `out_available` says whether it is (the game
/// carries on either way). Needs `sturdy_input_set_gamepads_enabled`.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_input_set_steam_input_enabled(SturdyEngine engine, SturdyBool enabled, SturdyBool *out_available);

/// A gamepad frame with its modern state: touchpad fingers (the first touchpad, up to two), motion, capabilities.
typedef struct SturdyGamepadFrameEx {
    /// Set to `sizeof(SturdyGamepadFrameEx)` before the call.
    uint32_t struct_size;
    SturdyGamepadFrame base;
    SturdyGamepadFamily family;
    SturdyBool has_motion;
    uint32_t touch_count;
    SturdyGamepadTouchFinger touch[2];
    /// rad/s and m/s^2, and the fused orientation (x, y, z, w) of the pad; `aim` is the turn since the previous tick (yaw, pitch,
    /// radians) with yaw taken around gravity.
    float gyro[3];
    float accel[3];
    float orientation[4];
    float aim[2];
} SturdyGamepadFrameEx;

STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_input_gamepad_get_ex(SturdyEngine engine, uint32_t index, SturdyGamepadFrameEx *out_frame);

// -- Steam Input --
//
// Reached at run time (the engine does not link the Steamworks SDK), so a build that never runs under Steam behaves as before.
// Everything below returns STURDY_ERROR_NOT_AVAILABLE until `sturdy_input_set_steam_input_enabled` succeeds.

typedef struct SturdySteamController {
    uint64_t handle;
    /// A Steam `ESteamInputType` value (13 = PlayStation 5, 3 = Xbox One, 10 = Switch Pro, 14 = Steam Deck, ...).
    uint32_t input_type;
    /// The XInput-style slot of the virtual pad Steam presents for it, or -1.
    int32_t gamepad_index;
} SturdySteamController;

STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_steam_input_controller_count(uint32_t *out_count);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_steam_input_controller_get(uint32_t index, SturdySteamController *out_controller);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_steam_input_action_set(const char *name, uint64_t *out_handle);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_steam_input_digital_action(const char *name, uint64_t *out_handle);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_steam_input_analog_action(const char *name, uint64_t *out_handle);
/// Makes `action_set` current for `controller` (0 for every controller). Layers stack on it.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_steam_input_activate_action_set(uint64_t controller, uint64_t action_set);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_steam_input_set_action_set_layer(uint64_t controller, uint64_t layer, SturdyBool active);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_steam_input_read_digital(uint64_t controller, uint64_t action, SturdyBool *out_active,
                                                                      SturdyBool *out_pressed);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_steam_input_read_analog(uint64_t controller, uint64_t action, SturdyBool *out_active, float *out_x,
                                                                     float *out_y);
/// Where the player put an action, as the names Steam shows ("A", "Cross", ...), joined by '\n'.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_steam_input_action_origins(uint64_t controller, uint64_t action_set, uint64_t action, SturdyBool analog,
                                                                        char *buffer, size_t capacity, size_t *out_length);
/// The path of a PNG glyph for the action's first origin.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_steam_input_action_glyph(uint64_t controller, uint64_t action_set, uint64_t action, SturdyBool analog,
                                                                      SturdyBool large, char *buffer, size_t capacity, size_t *out_length);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_steam_input_show_binding_panel(uint64_t controller);

// -- Which controller it is, for button glyphs --
//
// `sturdy_gamepad_identity` says which brand of pad it closest matches and which family of glyphs to draw its buttons with (from the USB
// ids, the product name and what the driver reported); `sturdy_gamepad_glyph_id` turns a glyph set and a button into a stable asset name
// ("playstation_5/cross") the app maps to its own art. The answer is the closest match, not a promise: `confidence` says how sure it is.

typedef enum SturdyControllerBrand {
    STURDY_CONTROLLER_BRAND_UNKNOWN = 0,
    STURDY_CONTROLLER_BRAND_MICROSOFT = 1,
    STURDY_CONTROLLER_BRAND_SONY = 2,
    STURDY_CONTROLLER_BRAND_NINTENDO = 3,
    STURDY_CONTROLLER_BRAND_VALVE = 4,
    STURDY_CONTROLLER_BRAND_EIGHT_BIT_DO = 5,
    STURDY_CONTROLLER_BRAND_LOGITECH = 6,
    STURDY_CONTROLLER_BRAND_RAZER = 7,
    STURDY_CONTROLLER_BRAND_POWER_A = 8,
    STURDY_CONTROLLER_BRAND_HORI = 9,
    STURDY_CONTROLLER_BRAND_PDP = 10,
    STURDY_CONTROLLER_BRAND_MAD_CATZ = 11,
    STURDY_CONTROLLER_BRAND_THRUSTMASTER = 12,
    STURDY_CONTROLLER_BRAND_GOOGLE = 13,
    STURDY_CONTROLLER_BRAND_AMAZON = 14,
    STURDY_CONTROLLER_BRAND_GAMESIR = 15,
    STURDY_CONTROLLER_BRAND_HYPERKIN = 16,
    STURDY_CONTROLLER_BRAND_OTHER = 17,
    STURDY_CONTROLLER_BRAND_FORCE_U32 = 0x7fffffff
} SturdyControllerBrand;

/// The button glyphs a pad's buttons are drawn with.
typedef enum SturdyGlyphSet {
    /// No better match: the Xbox layout.
    STURDY_GLYPH_SET_GENERIC = 0,
    STURDY_GLYPH_SET_XBOX_360 = 1,
    STURDY_GLYPH_SET_XBOX_ONE = 2,
    STURDY_GLYPH_SET_XBOX_SERIES = 3,
    STURDY_GLYPH_SET_PLAYSTATION_3 = 4,
    STURDY_GLYPH_SET_PLAYSTATION_4 = 5,
    STURDY_GLYPH_SET_PLAYSTATION_5 = 6,
    STURDY_GLYPH_SET_SWITCH_PRO = 7,
    STURDY_GLYPH_SET_JOYCON = 8,
    STURDY_GLYPH_SET_GAMECUBE = 9,
    STURDY_GLYPH_SET_STEAM_CONTROLLER = 10,
    STURDY_GLYPH_SET_STEAM_DECK = 11,
    STURDY_GLYPH_SET_STADIA = 12,
    STURDY_GLYPH_SET_LUNA = 13,
    STURDY_GLYPH_SET_FORCE_U32 = 0x7fffffff
} SturdyGlyphSet;

/// Where the four face buttons put their labels: the bottom one is A on Xbox, Cross on PlayStation, B on Nintendo.
typedef enum SturdyFaceLayout {
    STURDY_FACE_LAYOUT_XBOX = 0,
    STURDY_FACE_LAYOUT_PLAYSTATION = 1,
    STURDY_FACE_LAYOUT_NINTENDO = 2,
    STURDY_FACE_LAYOUT_FORCE_U32 = 0x7fffffff
} SturdyFaceLayout;

typedef enum SturdyIdentityConfidence {
    /// Nothing matched: the generic default.
    STURDY_IDENTITY_CONFIDENCE_GUESS = 0,
    /// The vendor id alone.
    STURDY_IDENTITY_CONFIDENCE_VENDOR = 1,
    /// The product name, or the pad kind the driver reported.
    STURDY_IDENTITY_CONFIDENCE_NAME = 2,
    /// The vendor and product ids are a known model.
    STURDY_IDENTITY_CONFIDENCE_EXACT = 3,
    STURDY_IDENTITY_CONFIDENCE_FORCE_U32 = 0x7fffffff
} SturdyIdentityConfidence;

typedef struct SturdyGamepadIdentity {
    /// Set to `sizeof(SturdyGamepadIdentity)` before the call.
    uint32_t struct_size;
    SturdyControllerBrand brand;
    SturdyGlyphSet glyphs;
    SturdyGamepadFamily family;
    SturdyFaceLayout layout;
    SturdyIdentityConfidence confidence;
    uint16_t vendor;
    uint16_t product;
    /// The pad presents as another brand's (an 8BitDo in Switch mode): `brand` is still the maker, `glyphs` what it presents as.
    SturdyBool emulates;
    /// "Sony", "Microsoft", ...; "" when unknown.
    char brand_name[32];
    /// "DualSense", "Xbox Series controller", ...; "" when the model is not known.
    char model[64];
    /// Why: which ids or name matched.
    char reason[160];
} SturdyGamepadIdentity;

/// The closest match for a connected pad.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_gamepad_identity(uint32_t id, SturdyGamepadIdentity *out_identity);
/// The closest match for a pad described by its ids, name and kind, with no device needed (`name` may be null).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_gamepad_identify(uint16_t vendor, uint16_t product, const char *name, SturdyGamepadKind kind,
                                                              SturdyGamepadIdentity *out_identity);
/// A stable name for one glyph of a set, to look an asset up by: "playstation_5/cross", "xbox_series/a", "switch_pro/b", "steam_deck/l4".
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_gamepad_glyph_button_id(SturdyGlyphSet glyphs, SturdyGamepadButton button, char *buffer, size_t capacity,
                                                                     size_t *out_length);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_gamepad_glyph_axis_id(SturdyGlyphSet glyphs, SturdyGamepadAxis axis, char *buffer, size_t capacity,
                                                                   size_t *out_length);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_gamepad_glyph_set_name(SturdyGlyphSet glyphs, char *buffer, size_t capacity, size_t *out_length);

// -- Asking the machine what input hardware it has --
//
// Answered from the system's own list when asked, so a device plugged in a moment ago is there. Keyboards, mice and touch devices can be
// listed only once a window provider has started the windowing system (`out_windowing_ready`); gamepads always can.

typedef enum SturdyTouchSurface {
    STURDY_TOUCH_SURFACE_UNKNOWN = 0,
    /// A touchscreen: a finger's position is a point in the window.
    STURDY_TOUCH_SURFACE_TOUCHSCREEN = 1,
    /// A trackpad reporting absolute positions on the pad.
    STURDY_TOUCH_SURFACE_TRACKPAD_ABSOLUTE = 2,
    /// A trackpad that moves the cursor.
    STURDY_TOUCH_SURFACE_TRACKPAD_RELATIVE = 3,
    STURDY_TOUCH_SURFACE_FORCE_U32 = 0x7fffffff
} SturdyTouchSurface;

typedef enum SturdyInputScheme {
    STURDY_INPUT_SCHEME_NONE = 0,
    STURDY_INPUT_SCHEME_KEYBOARD_MOUSE = 1,
    STURDY_INPUT_SCHEME_TOUCH = 2,
    STURDY_INPUT_SCHEME_GAMEPAD = 3,
    /// More than one of the above.
    STURDY_INPUT_SCHEME_MIXED = 4,
    STURDY_INPUT_SCHEME_FORCE_U32 = 0x7fffffff
} SturdyInputScheme;

typedef struct SturdyInputHardware {
    /// Set to `sizeof(SturdyInputHardware)` before the call.
    uint32_t struct_size;
    uint32_t keyboard_count;
    uint32_t mouse_count;
    uint32_t touch_device_count;
    uint32_t gamepad_count;
    SturdyBool has_keyboard;
    SturdyBool has_mouse;
    /// A touchscreen, as opposed to a trackpad.
    SturdyBool has_touchscreen;
    SturdyBool has_trackpad;
    SturdyBool has_gamepad;
    /// A pad with a gyroscope.
    SturdyBool has_motion_gamepad;
    SturdyBool has_screen_keyboard;
    /// False when the windowing system is not running, so keyboards, mice and touch could not be listed.
    SturdyBool windowing_ready;
    SturdyInputScheme scheme;
} SturdyInputHardware;

STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_input_hardware_query(SturdyInputHardware *out_hardware);

/// Which service describes a device. SDL's keyboards and mice are the ones events name as their source; GameInput's are described in more
/// detail and can be read raw, but their ids are GameInput's own (0x80000000 and up), so one physical keyboard can appear once from each.
typedef enum SturdyInputSource {
    STURDY_INPUT_SOURCE_SDL = 0,
    STURDY_INPUT_SOURCE_GAME_INPUT = 1,
    STURDY_INPUT_SOURCE_FORCE_U32 = 0x7fffffff
} SturdyInputSource;

typedef struct SturdyInputKeyboardInfo {
    /// The id keyboard events carry as their source (SDL's), or a GameInput id.
    uint32_t id;
    char name[128];
    SturdyInputSource source;
    /// GameInput only (0 when not told): keys, function keys, and how many can be held at once and still be told apart.
    uint32_t key_count;
    uint32_t function_key_count;
    uint32_t max_simultaneous_keys;
    /// 0 ANSI, 1 ISO, 2 Korean, 3 ABNT, 4 JIS, -1 unknown.
    int32_t layout_kind;
    uint16_t vendor;
    uint16_t product;
} SturdyInputKeyboardInfo;

typedef struct SturdyInputMouseInfo {
    uint32_t id;
    char name[128];
    SturdyInputSource source;
    /// GameInput only: buttons (up to 5), how often the mouse reports in Hz (0 when unknown), and which wheels it has.
    uint32_t button_count;
    uint32_t sample_rate_hz;
    SturdyBool has_wheel_x;
    SturdyBool has_wheel_y;
    uint16_t vendor;
    uint16_t product;
} SturdyInputMouseInfo;

typedef struct SturdyInputTouchDeviceInfo {
    uint64_t id;
    SturdyTouchSurface surface;
    /// Fingers on it right now.
    uint32_t fingers;
    char name[128];
    SturdyInputSource source;
    /// GameInput only: how many contacts the surface tracks, a touchpad's size in its own units, and the surface's index on its device.
    uint32_t max_contacts;
    uint32_t width;
    uint32_t height;
    uint32_t surface_index;
} SturdyInputTouchDeviceInfo;

/// A key held down on a GameInput keyboard, raw.
typedef struct SturdyRawKey {
    uint32_t scan_code;
    /// The character the key makes now (0 for none).
    uint32_t code_point;
    uint8_t virtual_key;
    SturdyBool dead_key;
} SturdyRawKey;

/// What a GameInput mouse did since the last call, raw and unaccelerated.
typedef struct SturdyRawMouseSample {
    /// Bit n is mouse button n + 1 (left, right, middle, side 1, side 2); bits 5 and 6 are wheel tilt left and right.
    uint32_t buttons;
    int64_t delta_x;
    int64_t delta_y;
    int64_t wheel_x;
    int64_t wheel_y;
} SturdyRawMouseSample;

/// The keys held on a GameInput keyboard: reads the hardware directly, so it sees keys while the window is in the background and every key of a
/// gaming keyboard's rollover. `out_count` is how many are down; `keys` takes up to `capacity` of them.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_input_raw_keyboard_keys(uint32_t keyboard_id, SturdyRawKey *keys, uint32_t capacity, uint32_t *out_count);
/// The raw motion of a GameInput mouse since the last call, with no pointer acceleration, at the mouse's own polling rate.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_input_raw_mouse_sample(uint32_t mouse_id, SturdyRawMouseSample *out_sample);

STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_input_keyboard_get(uint32_t index, SturdyInputKeyboardInfo *out_keyboard);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_input_mouse_get(uint32_t index, SturdyInputMouseInfo *out_mouse);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_input_touch_device_get(uint32_t index, SturdyInputTouchDeviceInfo *out_device);

/// What the key at a physical position is called on the player's layout ("Q" on QWERTY, "A" on AZERTY at the same place), for prompts like
/// "Press W to move"; the physical name is the same on every layout. `scancode` is the key event's scancode, `keycode` its key.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_input_key_name(int32_t scancode, char *buffer, size_t capacity, size_t *out_length);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_input_physical_key_name(int32_t scancode, char *buffer, size_t capacity, size_t *out_length);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_input_keycode_name(int32_t keycode, char *buffer, size_t capacity, size_t *out_length);

// -- What the player is using, and touch gestures --

typedef enum SturdyInputKind {
    STURDY_INPUT_KIND_NONE = 0,
    STURDY_INPUT_KIND_KEYBOARD = 1,
    STURDY_INPUT_KIND_MOUSE = 2,
    STURDY_INPUT_KIND_TOUCH = 3,
    STURDY_INPUT_KIND_PEN = 4,
    STURDY_INPUT_KIND_GAMEPAD = 5,
    STURDY_INPUT_KIND_FORCE_U32 = 0x7fffffff
} SturdyInputKind;

/// Where this tick's mouse events came from: the system turns a touch or a pen into mouse events, and a handler that reads touches itself
/// wants to ignore those.
typedef enum SturdyMouseOrigin {
    STURDY_MOUSE_ORIGIN_HARDWARE = 0,
    STURDY_MOUSE_ORIGIN_TOUCH = 1,
    STURDY_MOUSE_ORIGIN_PEN = 2,
    STURDY_MOUSE_ORIGIN_FORCE_U32 = 0x7fffffff
} SturdyMouseOrigin;

typedef struct SturdyInputLast {
    /// Set to `sizeof(SturdyInputLast)` before the call.
    uint32_t struct_size;
    /// What the player used last. Mouse events the system made from a touch or pen count as touch or pen.
    SturdyInputKind kind;
    /// The keyboard, mouse or gamepad id (0 when the source does not say).
    uint32_t device;
    /// Counts up each time the kind or device changes, so a UI can tell without remembering the last value.
    uint64_t serial;
    SturdyBool changed_this_tick;
    SturdyMouseOrigin mouse_origin;
    uint32_t last_keyboard;
    uint32_t last_mouse;
    /// When `kind` is the gamepad: the glyphs to show for it.
    SturdyGlyphSet glyphs;
    SturdyControllerBrand brand;
    SturdyFaceLayout layout;
    SturdyGamepadFamily family;
} SturdyInputLast;

STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_input_last(SturdyEngine engine, SturdyInputLast *out_last);

/// A finger with the surface it is on.
typedef struct SturdyTouchPointEx {
    uint64_t window;
    uint64_t device;
    uint64_t finger;
    float x;
    float y;
    float dx;
    float dy;
    float pressure;
    SturdyBool down;
    SturdyBool just_pressed;
    SturdyBool just_released;
    SturdyBool cancelled;
    SturdyTouchSurface surface;
} SturdyTouchPointEx;

STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_input_touch_get_ex(SturdyEngine engine, uint32_t index, SturdyTouchPointEx *out_point);

typedef enum SturdyGestureKind {
    /// A quick touch that barely moved; `taps` counts consecutive ones (2 = double tap).
    STURDY_GESTURE_TAP = 0,
    STURDY_GESTURE_LONG_PRESS = 1,
    STURDY_GESTURE_PAN_BEGIN = 2,
    /// One finger dragging; `dx`, `dy` is this tick's movement.
    STURDY_GESTURE_PAN = 3,
    STURDY_GESTURE_PAN_END = 4,
    /// A pan that ended fast; `vx`, `vy` is the speed it left at (pixels per second).
    STURDY_GESTURE_SWIPE = 5,
    /// Two fingers apart or together; `scale` is the size now over the size when they went down.
    STURDY_GESTURE_PINCH = 6,
    /// Two fingers turning; `rotation` is the angle since they went down (radians).
    STURDY_GESTURE_ROTATE = 7,
    STURDY_GESTURE_TWO_FINGER_TAP = 8,
    STURDY_GESTURE_KIND_FORCE_U32 = 0x7fffffff
} SturdyGestureKind;

typedef struct SturdyGesture {
    SturdyGestureKind kind;
    /// Where: the finger, or the middle of two.
    float x;
    float y;
    float dx;
    float dy;
    float vx;
    float vy;
    float scale;
    float scale_delta;
    float rotation;
    float rotation_delta;
    uint32_t taps;
    uint32_t fingers;
} SturdyGesture;

/// Tuning for the recognizer; start from `sturdy_gesture_config_init`.
typedef struct SturdyGestureConfig {
    /// Set to `sizeof(SturdyGestureConfig)` (the init function does).
    uint32_t struct_size;
    float tap_max_distance;
    float tap_max_seconds;
    float multi_tap_seconds;
    float multi_tap_distance;
    float long_press_seconds;
    float pan_start_distance;
    float swipe_min_speed;
    float rotate_threshold;
} SturdyGestureConfig;

STURDY_ABI void STURDY_ABI_CALL sturdy_gesture_config_init(SturdyGestureConfig *config);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_input_set_gesture_config(SturdyEngine engine, const SturdyGestureConfig *config);
/// Gestures recognized on touchscreen fingers this tick (a trackpad's fingers never make them).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_input_gesture_count(SturdyEngine engine, uint32_t *out_count);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_input_gesture_get(SturdyEngine engine, uint32_t index, SturdyGesture *out_gesture);

// -- Keyboard modifiers and locks --
//
// The same bits from every window provider, on every key event and in the live state. Shift, Control, Alt and Super are set when either key
// is down, and the `*_LEFT` / `*_RIGHT` bit says which where the provider can (SDL can, GLFW cannot). The locks are whether they are *on*, not
// whether the key is held: Caps Lock stays set while no key is down. Scroll Lock and AltGr come from SDL only.

typedef enum SturdyKeyModifier {
    STURDY_KEY_MOD_NONE = 0,
    STURDY_KEY_MOD_SHIFT = 1 << 0,
    STURDY_KEY_MOD_CONTROL = 1 << 1,
    STURDY_KEY_MOD_ALT = 1 << 2,
    /// The Windows / Command / Super key.
    STURDY_KEY_MOD_SUPER = 1 << 3,
    STURDY_KEY_MOD_CAPS_LOCK = 1 << 4,
    STURDY_KEY_MOD_NUM_LOCK = 1 << 5,
    STURDY_KEY_MOD_SHIFT_LEFT = 1 << 6,
    STURDY_KEY_MOD_SHIFT_RIGHT = 1 << 7,
    STURDY_KEY_MOD_CONTROL_LEFT = 1 << 8,
    STURDY_KEY_MOD_CONTROL_RIGHT = 1 << 9,
    STURDY_KEY_MOD_ALT_LEFT = 1 << 10,
    STURDY_KEY_MOD_ALT_RIGHT = 1 << 11,
    STURDY_KEY_MOD_SUPER_LEFT = 1 << 12,
    STURDY_KEY_MOD_SUPER_RIGHT = 1 << 13,
    /// The layout's third-level key; on most keyboards the right Alt.
    STURDY_KEY_MOD_ALT_GR = 1 << 14,
    STURDY_KEY_MOD_SCROLL_LOCK = 1 << 15,
    STURDY_KEY_MOD_FORCE_U32 = 0x7fffffff
} SturdyKeyModifier;

/// The modifier state this tick (`SturdyKeyModifier` bits): the window system's live state when it can be asked, else the latest key event's,
/// plus the modifier keys seen held.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_input_modifiers(SturdyEngine engine, uint32_t *out_modifiers);
/// Whether Caps Lock, Num Lock and Scroll Lock are on.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_input_lock_keys(SturdyEngine engine, SturdyBool *out_caps_lock, SturdyBool *out_num_lock,
                                                             SturdyBool *out_scroll_lock);
/// The modifier state straight from the window system, with no engine: `STURDY_ERROR_NOT_AVAILABLE` until a window provider has started it
/// (the GLFW provider cannot be asked; its key events still carry Caps Lock and Num Lock).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_input_current_modifiers(uint32_t *out_modifiers);

/// One key press, release or repeat this tick, with the modifiers at that moment.
typedef struct SturdyKeyEvent {
    /// The engine's key code (`WindowManager::KeyboardKey`), the same value `sturdy_input_inject_key` takes.
    int32_t key_code;
    /// The provider's character keycode and physical scancode.
    int32_t key;
    int32_t scancode;
    /// `SturdyKeyModifier` bits at the moment of the event; a modifier key's own event carries its own new state.
    uint32_t modifiers;
    SturdyBool pressed;
    SturdyBool repeat;
    /// The keyboard that produced it (see `sturdy_input_keyboard_get`), 0 when the provider does not say.
    uint32_t device;
    uint64_t timestamp_ns;
} SturdyKeyEvent;

STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_input_key_event_count(SturdyEngine engine, uint32_t *out_count);
/// Events are in the order they happened.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_input_key_event_get(SturdyEngine engine, uint32_t index, SturdyKeyEvent *out_event);
/// A key's state this tick.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_input_key_state(SturdyEngine engine, int32_t key_code, SturdyBool *out_down, SturdyBool *out_just_pressed,
                                                             SturdyBool *out_just_released);

// -- Input actions --
//
// Named actions bound to controls on any pad, however it is laid out: a mapped pad's buttons and axes, or the raw buttons, axes and
// hats of anything else (flight sticks, wheels, pedals, odd pads). A player can rebind any of it while the game runs
// (`sturdy_input_action_map_begin_capture`), and the bindings save to and load from text.

typedef struct SturdyInputActionMap {
    uint64_t token;
} SturdyInputActionMap;

typedef enum SturdyInputActionKind {
    STURDY_INPUT_ACTION_BUTTON = 0,
    STURDY_INPUT_ACTION_AXIS_1D = 1,
    STURDY_INPUT_ACTION_AXIS_2D = 2,
    STURDY_INPUT_ACTION_KIND_FORCE_U32 = 0x7fffffff
} SturdyInputActionKind;

typedef enum SturdyInputControlKind {
    STURDY_INPUT_CONTROL_NONE = 0,
    /// `index` is a `SturdyGamepadButton`.
    STURDY_INPUT_CONTROL_BUTTON = 1,
    /// `index` is a `SturdyGamepadAxis`.
    STURDY_INPUT_CONTROL_AXIS = 2,
    STURDY_INPUT_CONTROL_RAW_BUTTON = 3,
    STURDY_INPUT_CONTROL_RAW_AXIS = 4,
    /// `direction`: 1 up, 2 right, 4 down, 8 left.
    STURDY_INPUT_CONTROL_RAW_HAT = 5,
    /// `index` is the touchpad, `direction` 0 = x, 1 = y.
    STURDY_INPUT_CONTROL_TOUCHPAD_AXIS = 6,
    STURDY_INPUT_CONTROL_KIND_FORCE_U32 = 0x7fffffff
} SturdyInputControlKind;

/// One physical control bound to an action. Start from `sturdy_input_binding_init`.
typedef struct SturdyInputBinding {
    /// Set to `sizeof(SturdyInputBinding)` (the init function does).
    uint32_t struct_size;
    SturdyInputControlKind control_kind;
    uint32_t index;
    uint32_t direction;
    /// Axes: 0 the whole -1..1 range, +1 the positive half, -1 the negative half.
    int32_t half;
    SturdyBool invert;
    /// Raw axes: the range the hardware reaches, mapped onto -1..1.
    float range_min;
    float range_max;
    /// 0 = any device; otherwise the gamepad id.
    uint32_t device;
    /// 0 = any family; otherwise a `SturdyGamepadFamily`.
    SturdyGamepadFamily family;
    float scale;
    /// Axis2D actions: 0 binds the x direction, 1 the y direction.
    uint32_t axis;
} SturdyInputBinding;

STURDY_ABI void STURDY_ABI_CALL sturdy_input_binding_init(SturdyInputBinding *binding);

typedef struct SturdyInputActionState {
    SturdyBool down;
    SturdyBool just_pressed;
    SturdyBool just_released;
    float value;
    float x;
    float y;
    float held_seconds;
    /// The gamepad that drove it most strongly, or 0.
    uint32_t last_device;
} SturdyInputActionState;

STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_input_action_map_create(SturdyInputActionMap *out_map);
/// A map with the standard layout: Move and Look sticks, Jump, Confirm, Cancel, Action, Alt, Fire, Aim, tabs, Pause, Back, navigation.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_input_action_map_create_standard(SturdyInputActionMap *out_map);
STURDY_ABI void STURDY_ABI_CALL sturdy_input_action_map_destroy(SturdyInputActionMap map);
/// Adds or replaces an action. `dead_zone` 0.12, `outer_zone` 0.98, `curve` 1, press 0.5 / release 0.4 are good defaults.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_input_action_map_define(SturdyInputActionMap map, const char *name, SturdyInputActionKind kind,
                                                                     float dead_zone, float outer_zone, float curve, float press_threshold,
                                                                     float release_threshold);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_input_action_map_bind(SturdyInputActionMap map, const char *action, const SturdyInputBinding *binding);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_input_action_map_clear_bindings(SturdyInputActionMap map, const char *action);
/// Computes every action from the pads this tick (call once per frame after the engine's input update).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_input_action_map_update(SturdyInputActionMap map, SturdyEngine engine, float delta_seconds);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_input_action_map_state(SturdyInputActionMap map, const char *action, SturdyInputActionState *out_state);
/// Listens for the next control any pad moves; `sturdy_input_action_map_poll_capture` returns it as a binding (with `out_found`).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_input_action_map_begin_capture(SturdyInputActionMap map, float threshold);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_input_action_map_poll_capture(SturdyInputActionMap map, SturdyEngine engine, SturdyBool *out_found,
                                                                           SturdyInputBinding *out_binding, SturdyGamepadKind *out_device_kind);
/// A prompt for a binding as the pad prints it ("A", "Cross", "RT", "Axis 3", "Hat 0 Up").
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_input_binding_describe(const SturdyInputBinding *binding, SturdyGamepadKind kind, char *buffer,
                                                                   size_t capacity, size_t *out_length);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_input_action_map_save(SturdyInputActionMap map, char *buffer, size_t capacity, size_t *out_length);
/// Loads what `sturdy_input_action_map_save` wrote; `out_bad_lines` counts the lines that were skipped.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_input_action_map_load(SturdyInputActionMap map, const char *text, uint32_t *out_bad_lines);

/// Requests that a window start or stop IME text composition (on-screen keyboards, CJK input
/// methods, etc.). Most text fields need this active only while focused and editable.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_window_set_text_input_active(SturdyEngine engine,
                                                                            SturdySurface surface,
                                                                            SturdyBool active);

/// Hints the IME where to draw its candidate/composition window, in window coordinates.
/// Only meaningful while text input is active (see `sturdy_window_set_text_input_active`).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_window_set_text_input_area(SturdyEngine engine,
                                                                          SturdySurface surface,
                                                                          const SturdyTextInputArea *area);

// ---------------------------------------------------------------------------------------------
// RHI introspection
// ---------------------------------------------------------------------------------------------

/// Class of work a queue accepts.
typedef enum SturdyQueueClass {
    STURDY_QUEUE_CLASS_GRAPHICS = 0,
    STURDY_QUEUE_CLASS_COMPUTE = 1,
    STURDY_QUEUE_CLASS_TRANSFER = 2,
    STURDY_QUEUE_CLASS_SPARSE = 3,
    STURDY_QUEUE_CLASS_VIDEO_DECODE = 4,
    STURDY_QUEUE_CLASS_VIDEO_ENCODE = 5,
    STURDY_QUEUE_CLASS_FORCE_U32 = 0x7fffffff
} SturdyQueueClass;

/// Bit flags describing what a queue can do. Combined with bitwise OR in
/// `SturdyQueueInfo::capabilities`.
typedef enum SturdyQueueCapability {
    STURDY_QUEUE_CAPABILITY_NONE = 0,
    STURDY_QUEUE_CAPABILITY_GRAPHICS = 1 << 0,
    STURDY_QUEUE_CAPABILITY_COMPUTE = 1 << 1,
    STURDY_QUEUE_CAPABILITY_TRANSFER = 1 << 2,
    STURDY_QUEUE_CAPABILITY_PRESENT = 1 << 3,
    STURDY_QUEUE_CAPABILITY_SPARSE_BINDING = 1 << 4,
    STURDY_QUEUE_CAPABILITY_VIDEO_DECODE = 1 << 5,
    STURDY_QUEUE_CAPABILITY_VIDEO_ENCODE = 1 << 6,
    STURDY_QUEUE_CAPABILITY_FORCE_U32 = 0x7fffffff
} SturdyQueueCapability;

/// Numeric identity of the adapter the engine selected.
///
/// Text fields (name, vendor, driver version, API version, stable device id) are read separately
/// through `sturdy_rhi_adapter_string`, following the string-output convention above.
typedef struct SturdyAdapterInfo {
    /// Set by the engine to `sizeof(SturdyAdapterInfo)` as this build sees it.
    uint32_t struct_size;
    uint32_t vendor_id;
    uint32_t device_id;
    SturdyDeviceType device_type;
    SturdyBackend backend;
    SturdyBool is_discrete;
    uint8_t reserved[7];
} SturdyAdapterInfo;

/// Selects which of the adapter's text fields `sturdy_rhi_adapter_string` returns.
typedef enum SturdyAdapterString {
    STURDY_ADAPTER_STRING_NAME = 0,
    STURDY_ADAPTER_STRING_VENDOR = 1,
    STURDY_ADAPTER_STRING_DRIVER_VERSION = 2,
    STURDY_ADAPTER_STRING_API_VERSION = 3,
    /// Stable identifier for this physical device, suitable for persisting a user's GPU choice
    /// and passing back as configuration on a later run.
    STURDY_ADAPTER_STRING_PHYSICAL_DEVICE_ID = 4,
    STURDY_ADAPTER_STRING_FORCE_U32 = 0x7fffffff
} SturdyAdapterString;

/// Hardware limits of the active device.
typedef struct SturdyDeviceLimits {
    /// Set by the engine to `sizeof(SturdyDeviceLimits)` as this build sees it.
    uint32_t struct_size;
    uint32_t max_texture_dimension_2d;
    uint32_t max_texture_array_layers;
    uint32_t max_bind_groups;
    uint32_t max_push_constants_size;
    uint32_t max_vertex_buffers;
    uint32_t max_vertex_attributes;
    uint32_t max_color_attachments;
    uint32_t max_framebuffer_sample_count;
    /// Bit mask of supported sample counts, one bit per power of two.
    uint32_t framebuffer_sample_counts;
    uint32_t max_compute_workgroup_size_x;
    uint32_t max_compute_workgroup_size_y;
    uint32_t max_compute_workgroup_size_z;
    uint32_t timestamp_valid_bits;
    uint64_t min_uniform_buffer_offset_alignment;
    uint64_t min_storage_buffer_offset_alignment;
    float timestamp_period_ns;
    SturdyBool supports_minimum_depth_resolve;
    SturdyBool supports_bc_texture_compression;
    uint8_t reserved[2];
} SturdyDeviceLimits;

/// Description of one queue family the device exposes.
typedef struct SturdyQueueInfo {
    /// Set by the engine to `sizeof(SturdyQueueInfo)` as this build sees it.
    uint32_t struct_size;
    SturdyQueueClass queue_class;
    /// Bitwise OR of `SturdyQueueCapability` values.
    uint32_t capabilities;
    /// Number of independently submittable lanes in this class.
    uint32_t lane_count;
    /// Queues sharing a physical group contend for the same hardware, so submitting to two of them
    /// does not actually overlap.
    uint32_t physical_group;
    SturdyBool likely_parallel_with_graphics;
    SturdyBool dedicated;
    uint8_t reserved[2];
} SturdyQueueInfo;

/// Reports which graphics backend the engine actually created.
///
/// This is the resolved answer, never `STURDY_BACKEND_DEFAULT`.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_backend(SturdyEngine engine,
                                                           SturdyBackend *out_backend);

/// Reads the active adapter's numeric identity.
///
/// @param out_info Destination. Must not be null; `struct_size` is written by the engine.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_adapter_info(SturdyEngine engine,
                                                                SturdyAdapterInfo *out_info);

/// Reads one of the adapter's text fields. See the string-output convention above.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_adapter_string(SturdyEngine engine,
                                                                  SturdyAdapterString which,
                                                                  char *buffer,
                                                                  size_t capacity,
                                                                  size_t *out_length);

/// Reads the active device's hardware limits.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_device_limits(SturdyEngine engine,
                                                                 SturdyDeviceLimits *out_limits);

/// Returns how many RHI features exist in this engine build.
///
/// Features are addressed by index rather than by a mirrored C enum on purpose: the engine defines
/// several hundred of them and adds more over time, and restating that list here would guarantee
/// the two drift apart. Enumerate names with `sturdy_rhi_feature_name`, or resolve a known name to
/// its index once at startup with `sturdy_rhi_feature_index`.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_feature_count(uint32_t *out_count);

/// Reads the name of the feature at `index`. See the string-output convention above.
///
/// @param index Feature index, less than `sturdy_rhi_feature_count`.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_feature_name(uint32_t index,
                                                                char *buffer,
                                                                size_t capacity,
                                                                size_t *out_length);

/// Resolves a feature name to its index.
///
/// @param name Null-terminated feature name, matching `sturdy_rhi_feature_name` exactly.
/// @param out_index Receives the index.
///
/// @return `STURDY_ERROR_NOT_AVAILABLE` when this build has no feature by that name — which is
///         also how a binding detects that it is running against an older engine.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_feature_index(const char *name,
                                                                 uint32_t *out_index);

/// Reports whether the feature at `index` was actually enabled on the active device.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_feature_enabled(SturdyEngine engine,
                                                                   uint32_t index,
                                                                   SturdyBool *out_enabled);

/// Returns how many queue families the active device exposes.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_queue_count(SturdyEngine engine,
                                                               uint32_t *out_count);

/// Reads the queue family at `index`.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_queue_info(SturdyEngine engine,
                                                              uint32_t index,
                                                              SturdyQueueInfo *out_info);

/// Returns how many RHI extensions are enabled on the active device.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_extension_count(SturdyEngine engine,
                                                                   uint32_t *out_count);

/// Reads the enabled extension at `index` as `"<namespace>.<name>"`, with its version.
///
/// @param out_version Receives the extension version. May be null.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_extension_name(SturdyEngine engine,
                                                                  uint32_t index,
                                                                  char *buffer,
                                                                  size_t capacity,
                                                                  size_t *out_length,
                                                                  uint32_t *out_version);

// ---------------------------------------------------------------------------------------------
// RHI resources
// ---------------------------------------------------------------------------------------------
//
// Buffers, textures, samplers, shader modules, bind groups, pipelines (including mesh/task-shader
// pipelines), recorded command buffers, command encoding (including indirect draws and mesh-task
// dispatches, with and without a GPU-supplied count), and render bundles. Ray tracing
// (acceleration structures, ray tracing pipelines, shader binding tables, opacity micromaps) has
// its own "Ray tracing" section below — it is not part of this resource surface either.
// (Swapchain/surface/HDR control has its own "Presentation and HDR" section above.) The RHI is
// now fully covered; a caller needing something finer-grained than this ABI exposes reaches for
// `sturdy_native_*` and drives the backend directly.
//
// Resource handles (`SturdyBuffer`, `SturdyTexture`, ...) carry no scope of their own — like
// `SturdySurface`, they are informational identifiers the RHI device owns and validates until
// the matching `sturdy_rhi_destroy_*` call. `SturdyCommandEncoder`, `SturdyRenderPassEncoder`
// and `SturdyComputePassEncoder` are the exception: they are ABI-owned handles (like
// `SturdyGltfScene`) that live until `finish()`/`end()` releases them, because encoding a pass
// is inherently a multi-call sequence a foreign caller must be able to hold across calls.

/// Pixel format for a texture, or a vertex/color-target format reference.
///
/// Ordinal values are pinned to match the engine's internal `RHI::Format` and must stay in this
/// exact order; new formats are appended, never inserted.
typedef enum SturdyFormat {
    STURDY_FORMAT_UNDEFINED = 0,
    STURDY_FORMAT_R8_UNORM,
    STURDY_FORMAT_R8_SNORM,
    STURDY_FORMAT_R8_UINT,
    STURDY_FORMAT_R8_SINT,
    STURDY_FORMAT_RG8_UNORM,
    STURDY_FORMAT_RG8_SNORM,
    STURDY_FORMAT_RG8_UINT,
    STURDY_FORMAT_RG8_SINT,
    STURDY_FORMAT_RGBA8_UNORM,
    STURDY_FORMAT_RGBA8_UNORM_SRGB,
    STURDY_FORMAT_RGBA8_SNORM,
    STURDY_FORMAT_RGBA8_UINT,
    STURDY_FORMAT_RGBA8_SINT,
    STURDY_FORMAT_BGRA8_UNORM,
    STURDY_FORMAT_BGRA8_UNORM_SRGB,
    STURDY_FORMAT_RGB10A2_UNORM,
    STURDY_FORMAT_RG11B10_FLOAT,
    STURDY_FORMAT_R16_UINT,
    STURDY_FORMAT_R16_SINT,
    STURDY_FORMAT_R16_FLOAT,
    STURDY_FORMAT_RG16_UINT,
    STURDY_FORMAT_RG16_SINT,
    STURDY_FORMAT_RG16_FLOAT,
    STURDY_FORMAT_RGBA16_UINT,
    STURDY_FORMAT_RGBA16_SINT,
    STURDY_FORMAT_RGBA16_FLOAT,
    STURDY_FORMAT_R32_UINT,
    STURDY_FORMAT_R32_SINT,
    STURDY_FORMAT_R32_FLOAT,
    STURDY_FORMAT_RG32_UINT,
    STURDY_FORMAT_RG32_SINT,
    STURDY_FORMAT_RG32_FLOAT,
    STURDY_FORMAT_RGBA32_UINT,
    STURDY_FORMAT_RGBA32_SINT,
    STURDY_FORMAT_RGBA32_FLOAT,
    STURDY_FORMAT_D16_UNORM,
    STURDY_FORMAT_D24_UNORM_S8_UINT,
    STURDY_FORMAT_D32_FLOAT,
    STURDY_FORMAT_D32_FLOAT_S8_UINT,
    STURDY_FORMAT_BC1_UNORM,
    STURDY_FORMAT_BC1_UNORM_SRGB,
    STURDY_FORMAT_BC3_UNORM,
    STURDY_FORMAT_BC3_UNORM_SRGB,
    STURDY_FORMAT_BC4_UNORM,
    STURDY_FORMAT_BC5_UNORM,
    STURDY_FORMAT_BC7_UNORM,
    STURDY_FORMAT_BC7_UNORM_SRGB,
    STURDY_FORMAT_FORCE_U32 = 0x7fffffff
} SturdyFormat;

/// Bitwise-OR'd usage flags for `SturdyBufferDesc::usage`.
typedef uint32_t SturdyBufferUsage;
#define STURDY_BUFFER_USAGE_NONE ((SturdyBufferUsage)0)
#define STURDY_BUFFER_USAGE_TRANSFER_SRC ((SturdyBufferUsage)(1u << 0))
#define STURDY_BUFFER_USAGE_TRANSFER_DST ((SturdyBufferUsage)(1u << 1))
#define STURDY_BUFFER_USAGE_VERTEX ((SturdyBufferUsage)(1u << 2))
#define STURDY_BUFFER_USAGE_INDEX ((SturdyBufferUsage)(1u << 3))
#define STURDY_BUFFER_USAGE_UNIFORM ((SturdyBufferUsage)(1u << 4))
#define STURDY_BUFFER_USAGE_STORAGE ((SturdyBufferUsage)(1u << 5))
#define STURDY_BUFFER_USAGE_INDIRECT ((SturdyBufferUsage)(1u << 6))

/// Where a buffer's backing memory lives.
typedef enum SturdyMemoryLocation {
    STURDY_MEMORY_LOCATION_DEVICE_LOCAL = 0,
    STURDY_MEMORY_LOCATION_HOST_UPLOAD = 1,
    STURDY_MEMORY_LOCATION_HOST_READBACK = 2,
    STURDY_MEMORY_LOCATION_FORCE_U32 = 0x7fffffff
} SturdyMemoryLocation;

/// Handle to a GPU buffer. See the "RHI resources" section header for its lifetime rules.
typedef struct SturdyBuffer {
    uint64_t id;
} SturdyBuffer;

/// Describes a buffer to create.
typedef struct SturdyBufferDesc {
    /// Set to `sizeof(SturdyBufferDesc)` by `sturdy_rhi_buffer_desc_init`.
    uint32_t struct_size;
    uint32_t reserved;
    uint64_t size;
    /// Bitwise OR of `STURDY_BUFFER_USAGE_*`.
    SturdyBufferUsage usage;
    SturdyMemoryLocation memory;
    /// Optional debug label, copied at creation time. May be null.
    const char *label;
} SturdyBufferDesc;

/// Fills `desc` with `struct_size` and engine defaults (`STURDY_MEMORY_LOCATION_DEVICE_LOCAL`,
/// no usage flags, zero size).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_buffer_desc_init(SturdyBufferDesc *desc);

/// Creates a buffer on the engine's active device.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_create_buffer(SturdyEngine engine,
                                                                  const SturdyBufferDesc *desc,
                                                                  SturdyBuffer *out_buffer);

/// Destroys a buffer created by `sturdy_rhi_create_buffer`. A null/zero handle is a no-op.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_destroy_buffer(SturdyEngine engine, SturdyBuffer buffer);

/// Uploads `data` into `buffer` at `offset`, outside any command encoder. Suitable for
/// infrequent, host-visible writes; for per-frame or GPU-timed writes use
/// `sturdy_rhi_command_encoder_update_buffer` instead.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_write_buffer(SturdyEngine engine,
                                                                 SturdyBuffer buffer,
                                                                 uint64_t offset,
                                                                 const void *data,
                                                                 size_t data_size);

/// Maps `buffer` for host access. Only valid for a buffer created with a host-visible
/// `SturdyMemoryLocation`.
///
/// @param out_ptr Receives a pointer to the mapped range, valid until `sturdy_rhi_unmap_buffer`.
/// @param out_size Receives the mapped range's size in bytes. May be null.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_map_buffer(SturdyEngine engine,
                                                               SturdyBuffer buffer,
                                                               void **out_ptr,
                                                               size_t *out_size);

/// Unmaps a buffer previously mapped with `sturdy_rhi_map_buffer`.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_unmap_buffer(SturdyEngine engine, SturdyBuffer buffer);

/// Reads the GPU virtual address of `buffer`. Requires the buffer to have been created with
/// storage/indirect/acceleration-structure-input usage that publishes a device address on the
/// active backend.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_buffer_device_address(SturdyEngine engine,
                                                                          SturdyBuffer buffer,
                                                                          uint64_t *out_address);

/// Dimensionality of a texture.
typedef enum SturdyTextureDimension {
    STURDY_TEXTURE_DIMENSION_1D = 0,
    STURDY_TEXTURE_DIMENSION_2D = 1,
    STURDY_TEXTURE_DIMENSION_3D = 2,
    STURDY_TEXTURE_DIMENSION_FORCE_U32 = 0x7fffffff
} SturdyTextureDimension;

/// Bitwise-OR'd usage flags for `SturdyTextureDesc::usage`.
typedef uint32_t SturdyTextureUsage;
#define STURDY_TEXTURE_USAGE_NONE ((SturdyTextureUsage)0)
#define STURDY_TEXTURE_USAGE_TRANSFER_SRC ((SturdyTextureUsage)(1u << 0))
#define STURDY_TEXTURE_USAGE_TRANSFER_DST ((SturdyTextureUsage)(1u << 1))
#define STURDY_TEXTURE_USAGE_SAMPLED ((SturdyTextureUsage)(1u << 2))
#define STURDY_TEXTURE_USAGE_STORAGE ((SturdyTextureUsage)(1u << 3))
#define STURDY_TEXTURE_USAGE_COLOR_ATTACHMENT ((SturdyTextureUsage)(1u << 4))
#define STURDY_TEXTURE_USAGE_DEPTH_STENCIL_ATTACHMENT ((SturdyTextureUsage)(1u << 5))

/// Handle to a GPU texture. See the "RHI resources" section header for its lifetime rules.
typedef struct SturdyTexture {
    uint64_t id;
} SturdyTexture;

/// Describes a texture to create.
typedef struct SturdyTextureDesc {
    /// Set to `sizeof(SturdyTextureDesc)` by `sturdy_rhi_texture_desc_init`.
    uint32_t struct_size;
    SturdyTextureDimension dimension;
    SturdyFormat format;
    uint32_t width;
    uint32_t height;
    /// Depth for a 3D texture, array layer count for a 1D/2D texture.
    uint32_t depth_or_layers;
    uint32_t mip_levels;
    /// MSAA sample count. Must be 1 for anything but a 2D color/depth-stencil attachment.
    uint32_t samples;
    /// Bitwise OR of `STURDY_TEXTURE_USAGE_*`.
    SturdyTextureUsage usage;
    /// Optional debug label, copied at creation time. May be null.
    const char *label;
} SturdyTextureDesc;

/// Fills `desc` with `struct_size` and engine defaults (2D, `STURDY_FORMAT_UNDEFINED`, 1x1x1,
/// one mip level, one sample, no usage flags).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_texture_desc_init(SturdyTextureDesc *desc);

/// Creates a texture on the engine's active device.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_create_texture(SturdyEngine engine,
                                                                   const SturdyTextureDesc *desc,
                                                                   SturdyTexture *out_texture);

/// Destroys a texture created by `sturdy_rhi_create_texture`. A null/zero handle is a no-op.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_destroy_texture(SturdyEngine engine, SturdyTexture texture);

/// A block of device memory that placed textures share (aliasing). See `sturdy_rhi_create_memory_heap`.
typedef struct SturdyMemoryHeap { uint64_t id; } SturdyMemoryHeap;

/// Allocates a memory heap big enough, and of a memory type usable, for every texture description in `members` (the largest of each requirement).
/// Any member's description can then be placed on it with `sturdy_rhi_create_placed_texture`. Textures on one heap overlap in memory: only one may be
/// in use at a time, and the next user must start from the undefined layout (its contents are not preserved). Backends without placed memory return
/// `STURDY_ERROR_NOT_AVAILABLE`.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_create_memory_heap(SturdyEngine engine, const SturdyTextureDesc *members, uint32_t member_count, const char *label,
                                                                      SturdyMemoryHeap *out_heap);

/// Creates a texture with description `desc` on `heap`. `desc` must fit the memory the heap was allocated for (list it among the heap's members).
/// Destroy the texture with `sturdy_rhi_destroy_texture`, before its heap.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_create_placed_texture(SturdyEngine engine, SturdyMemoryHeap heap, const SturdyTextureDesc *desc,
                                                                         SturdyTexture *out_texture);

/// Destroys a heap. Destroy the textures placed on it first. A null/zero handle is a no-op.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_destroy_memory_heap(SturdyEngine engine, SturdyMemoryHeap heap);

/// How a texture view's subresources are addressed.
typedef enum SturdyTextureViewType {
    STURDY_TEXTURE_VIEW_TYPE_1D = 0,
    STURDY_TEXTURE_VIEW_TYPE_2D = 1,
    STURDY_TEXTURE_VIEW_TYPE_2D_ARRAY = 2,
    STURDY_TEXTURE_VIEW_TYPE_CUBE = 3,
    STURDY_TEXTURE_VIEW_TYPE_CUBE_ARRAY = 4,
    STURDY_TEXTURE_VIEW_TYPE_3D = 5,
    STURDY_TEXTURE_VIEW_TYPE_FORCE_U32 = 0x7fffffff
} SturdyTextureViewType;

/// Pass as `mip_level_count`/`array_layer_count` to cover every remaining level/layer from the
/// base one onward.
#define STURDY_ALL_REMAINING (~(uint32_t)0)

/// Handle to a texture view. See the "RHI resources" section header for its lifetime rules.
typedef struct SturdyTextureView {
    uint64_t id;
} SturdyTextureView;

/// Describes a texture view to create.
typedef struct SturdyTextureViewDesc {
    /// Set to `sizeof(SturdyTextureViewDesc)` by the caller.
    uint32_t struct_size;
    SturdyTextureViewType view_type;
    SturdyTexture texture;
    /// `STURDY_FORMAT_UNDEFINED` reuses the texture's own format.
    SturdyFormat format;
    uint32_t base_mip_level;
    uint32_t mip_level_count;
    uint32_t base_array_layer;
    uint32_t array_layer_count;
    /// Optional debug label, copied at creation time. May be null.
    const char *label;
} SturdyTextureViewDesc;

/// Creates a texture view. `desc->texture` must be a live handle from
/// `sturdy_rhi_create_texture`.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_create_texture_view(SturdyEngine engine,
                                                                        const SturdyTextureViewDesc *desc,
                                                                        SturdyTextureView *out_view);

/// Destroys a texture view created by `sturdy_rhi_create_texture_view`. A null/zero handle is a
/// no-op.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_destroy_texture_view(SturdyEngine engine,
                                                                         SturdyTextureView view);

typedef enum SturdyFilter {
    STURDY_FILTER_NEAREST = 0,
    STURDY_FILTER_LINEAR = 1,
    STURDY_FILTER_FORCE_U32 = 0x7fffffff
} SturdyFilter;

typedef enum SturdyMipmapMode {
    STURDY_MIPMAP_MODE_NEAREST = 0,
    STURDY_MIPMAP_MODE_LINEAR = 1,
    STURDY_MIPMAP_MODE_FORCE_U32 = 0x7fffffff
} SturdyMipmapMode;

typedef enum SturdyAddressMode {
    STURDY_ADDRESS_MODE_REPEAT = 0,
    STURDY_ADDRESS_MODE_MIRRORED_REPEAT = 1,
    STURDY_ADDRESS_MODE_CLAMP_TO_EDGE = 2,
    STURDY_ADDRESS_MODE_CLAMP_TO_BORDER = 3,
    STURDY_ADDRESS_MODE_FORCE_U32 = 0x7fffffff
} SturdyAddressMode;

typedef enum SturdyBorderColor {
    STURDY_BORDER_COLOR_TRANSPARENT_BLACK = 0,
    STURDY_BORDER_COLOR_OPAQUE_BLACK = 1,
    STURDY_BORDER_COLOR_OPAQUE_WHITE = 2,
    STURDY_BORDER_COLOR_FORCE_U32 = 0x7fffffff
} SturdyBorderColor;

/// Comparison used by depth tests, stencil tests, and comparison samplers.
typedef enum SturdyCompareOp {
    STURDY_COMPARE_OP_NEVER = 0,
    STURDY_COMPARE_OP_LESS = 1,
    STURDY_COMPARE_OP_EQUAL = 2,
    STURDY_COMPARE_OP_LESS_EQUAL = 3,
    STURDY_COMPARE_OP_GREATER = 4,
    STURDY_COMPARE_OP_NOT_EQUAL = 5,
    STURDY_COMPARE_OP_GREATER_EQUAL = 6,
    STURDY_COMPARE_OP_ALWAYS = 7,
    STURDY_COMPARE_OP_FORCE_U32 = 0x7fffffff
} SturdyCompareOp;

/// Handle to a sampler. See the "RHI resources" section header for its lifetime rules.
typedef struct SturdySampler {
    uint64_t id;
} SturdySampler;

/// Describes a sampler to create.
typedef struct SturdySamplerDesc {
    /// Set to `sizeof(SturdySamplerDesc)` by `sturdy_rhi_sampler_desc_init`.
    uint32_t struct_size;
    SturdyFilter min_filter;
    SturdyFilter mag_filter;
    SturdyMipmapMode mipmap_mode;
    SturdyAddressMode address_u;
    SturdyAddressMode address_v;
    SturdyAddressMode address_w;
    float mip_lod_bias;
    float min_lod;
    float max_lod;
    /// Zero disables anisotropic filtering.
    float max_anisotropy;
    SturdyBool compare_enable;
    uint8_t reserved[3];
    SturdyCompareOp compare;
    SturdyBorderColor border_color;
    /// Optional debug label, copied at creation time. May be null.
    const char *label;
} SturdySamplerDesc;

/// Fills `desc` with `struct_size` and engine defaults (linear filtering/mipmapping, repeat
/// addressing, LOD range [0, 1000], no anisotropy, no comparison).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_sampler_desc_init(SturdySamplerDesc *desc);

/// Creates a sampler on the engine's active device.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_create_sampler(SturdyEngine engine,
                                                                   const SturdySamplerDesc *desc,
                                                                   SturdySampler *out_sampler);

/// Destroys a sampler created by `sturdy_rhi_create_sampler`. A null/zero handle is a no-op.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_destroy_sampler(SturdyEngine engine, SturdySampler sampler);

/// Bytecode language a shader module was compiled to.
typedef enum SturdyShaderLanguage {
    STURDY_SHADER_LANGUAGE_SPIRV = 0,
    STURDY_SHADER_LANGUAGE_DXIL = 1,
    STURDY_SHADER_LANGUAGE_MSL = 2,
    STURDY_SHADER_LANGUAGE_WGSL = 3,
    STURDY_SHADER_LANGUAGE_FORCE_U32 = 0x7fffffff
} SturdyShaderLanguage;

/// Bitwise-OR'd shader stages. Used for pipeline entry points, bind-group-layout visibility, and
/// push-constant range visibility.
typedef uint32_t SturdyShaderStage;
#define STURDY_SHADER_STAGE_NONE ((SturdyShaderStage)0)
#define STURDY_SHADER_STAGE_VERTEX ((SturdyShaderStage)(1u << 0))
#define STURDY_SHADER_STAGE_FRAGMENT ((SturdyShaderStage)(1u << 1))
#define STURDY_SHADER_STAGE_COMPUTE ((SturdyShaderStage)(1u << 2))
#define STURDY_SHADER_STAGE_TASK ((SturdyShaderStage)(1u << 6))
#define STURDY_SHADER_STAGE_MESH ((SturdyShaderStage)(1u << 7))

/// Handle to a shader module compiled from raw backend bytecode (SPIR-V on Vulkan, DXIL on
/// D3D12). This is the low-level counterpart to `sturdy_render_load_shader`, which additionally
/// invokes the engine's Slang toolchain; use this one when bytecode was already compiled
/// offline. See the "RHI resources" section header for its lifetime rules.
typedef struct SturdyShaderModule {
    uint64_t id;
} SturdyShaderModule;

/// Describes a shader module to create from raw bytecode.
typedef struct SturdyShaderModuleDesc {
    /// Set to `sizeof(SturdyShaderModuleDesc)` by the caller.
    uint32_t struct_size;
    SturdyShaderLanguage language;
    const void *code;
    size_t code_size;
    /// Optional debug label, copied at creation time. May be null.
    const char *label;
} SturdyShaderModuleDesc;

/// Creates a shader module. `desc->language` must match what the active backend consumes
/// (`STURDY_SHADER_LANGUAGE_SPIRV` for Vulkan, `STURDY_SHADER_LANGUAGE_DXIL` for D3D12); check
/// `sturdy_rhi_backend` first if targeting both.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_create_shader_module(SturdyEngine engine,
                                                                         const SturdyShaderModuleDesc *desc,
                                                                         SturdyShaderModule *out_module);

/// Destroys a shader module created by `sturdy_rhi_create_shader_module`. A null/zero handle is
/// a no-op.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_destroy_shader_module(SturdyEngine engine,
                                                                          SturdyShaderModule module);

/// What a bind-group-layout entry binds.
typedef enum SturdyBindingType {
    STURDY_BINDING_TYPE_UNIFORM_BUFFER = 0,
    STURDY_BINDING_TYPE_STORAGE_BUFFER = 1,
    STURDY_BINDING_TYPE_READ_ONLY_STORAGE_BUFFER = 2,
    STURDY_BINDING_TYPE_SAMPLED_TEXTURE = 3,
    STURDY_BINDING_TYPE_STORAGE_TEXTURE = 4,
    STURDY_BINDING_TYPE_SAMPLER = 5,
    STURDY_BINDING_TYPE_COMBINED_IMAGE_SAMPLER = 6,
    STURDY_BINDING_TYPE_ACCELERATION_STRUCTURE = 7,
    STURDY_BINDING_TYPE_INPUT_ATTACHMENT = 8,
    STURDY_BINDING_TYPE_FORCE_U32 = 0x7fffffff
} SturdyBindingType;

/// Bitwise-OR'd flags for `SturdyBindGroupLayoutEntry::flags`.
typedef uint32_t SturdyBindingFlags;
#define STURDY_BINDING_FLAGS_NONE ((SturdyBindingFlags)0)
#define STURDY_BINDING_FLAGS_PARTIALLY_BOUND ((SturdyBindingFlags)(1u << 0))
#define STURDY_BINDING_FLAGS_UPDATE_AFTER_BIND ((SturdyBindingFlags)(1u << 1))
#define STURDY_BINDING_FLAGS_VARIABLE_DESCRIPTOR_COUNT ((SturdyBindingFlags)(1u << 2))

/// One binding slot within a bind group layout.
typedef struct SturdyBindGroupLayoutEntry {
    uint32_t binding;
    /// D3D-style shader register this binding compiles to. Ignored on Vulkan; leave at
    /// `0xffffffff` (the default) when only targeting Vulkan.
    uint32_t shader_register;
    SturdyBindingType type;
    /// Bitwise OR of `STURDY_SHADER_STAGE_*`.
    SturdyShaderStage visibility;
    /// Array size for this binding; 1 for a non-array binding.
    uint32_t count;
    SturdyBool has_dynamic_offset;
    uint8_t reserved[3];
    /// Bitwise OR of `STURDY_BINDING_FLAGS_*`.
    SturdyBindingFlags flags;
    /// Only meaningful when `type` is `STURDY_BINDING_TYPE_INPUT_ATTACHMENT`.
    uint32_t input_attachment_index;
} SturdyBindGroupLayoutEntry;

/// Handle to a bind group layout. See the "RHI resources" section header for its lifetime rules.
typedef struct SturdyBindGroupLayout {
    uint64_t id;
} SturdyBindGroupLayout;

/// Describes a bind group layout to create.
typedef struct SturdyBindGroupLayoutDesc {
    /// Set to `sizeof(SturdyBindGroupLayoutDesc)` by the caller.
    uint32_t struct_size;
    uint32_t entry_count;
    const SturdyBindGroupLayoutEntry *entries;
    /// Optional debug label, copied at creation time. May be null.
    const char *label;
} SturdyBindGroupLayoutDesc;

/// Creates a bind group layout. `desc->entries` is read synchronously and need not outlive the
/// call.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_create_bind_group_layout(
    SturdyEngine engine, const SturdyBindGroupLayoutDesc *desc, SturdyBindGroupLayout *out_layout);

/// Destroys a bind group layout created by `sturdy_rhi_create_bind_group_layout`. A null/zero
/// handle is a no-op.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_destroy_bind_group_layout(SturdyEngine engine,
                                                                              SturdyBindGroupLayout layout);

/// One resource binding within a bind group. Set the field matching `binding`'s type in the
/// layout it targets; unused fields are ignored.
typedef struct SturdyBindGroupEntry {
    uint32_t binding;
    /// Array element within the binding; 0 for a non-array binding.
    uint32_t array_element;
    SturdyBuffer buffer;
    uint64_t offset;
    /// Zero means the buffer's remaining size from `offset`.
    uint64_t size;
    /// Structured-buffer element stride. Only meaningful for a storage-buffer binding on
    /// backends that need it (D3D12 structured buffers); leave 0 otherwise.
    uint32_t structure_stride;
    uint32_t reserved;
    SturdyTextureView texture_view;
    SturdySampler sampler;
} SturdyBindGroupEntry;

/// Handle to a bind group. See the "RHI resources" section header for its lifetime rules.
typedef struct SturdyBindGroup {
    uint64_t id;
} SturdyBindGroup;

/// Describes a bind group to create.
typedef struct SturdyBindGroupDesc {
    /// Set to `sizeof(SturdyBindGroupDesc)` by the caller.
    uint32_t struct_size;
    SturdyBindGroupLayout layout;
    uint32_t entry_count;
    const SturdyBindGroupEntry *entries;
    /// Element count to reserve for the layout's trailing variable-count binding, if any.
    /// Zero when the layout has none.
    uint32_t variable_descriptor_count;
    /// Optional debug label, copied at creation time. May be null.
    const char *label;
} SturdyBindGroupDesc;

/// Creates a bind group. `desc->entries` is read synchronously and need not outlive the call.
/// The group is created persistent (not frame-transient); destroy it explicitly when done.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_create_bind_group(SturdyEngine engine,
                                                                      const SturdyBindGroupDesc *desc,
                                                                      SturdyBindGroup *out_group);

/// Destroys a bind group created by `sturdy_rhi_create_bind_group`. A null/zero handle is a
/// no-op.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_destroy_bind_group(SturdyEngine engine, SturdyBindGroup group);

/// One push-constant range within a pipeline layout.
typedef struct SturdyPushConstantRange {
    /// Bitwise OR of `STURDY_SHADER_STAGE_*`.
    SturdyShaderStage stages;
    uint32_t offset;
    uint32_t size;
    /// D3D-style register/space this range compiles to. Ignored on Vulkan.
    uint32_t shader_register;
    uint32_t register_space;
} SturdyPushConstantRange;

/// Handle to a pipeline layout. See the "RHI resources" section header for its lifetime rules.
typedef struct SturdyPipelineLayout {
    uint64_t id;
} SturdyPipelineLayout;

/// Describes a pipeline layout to create.
typedef struct SturdyPipelineLayoutDesc {
    /// Set to `sizeof(SturdyPipelineLayoutDesc)` by the caller.
    uint32_t struct_size;
    uint32_t bind_group_layout_count;
    const SturdyBindGroupLayout *bind_group_layouts;
    uint32_t push_constant_range_count;
    uint32_t reserved;
    const SturdyPushConstantRange *push_constant_ranges;
    /// Optional debug label, copied at creation time. May be null.
    const char *label;
} SturdyPipelineLayoutDesc;

/// Creates a pipeline layout. `desc->bind_group_layouts`/`push_constant_ranges` are read
/// synchronously and need not outlive the call.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_create_pipeline_layout(
    SturdyEngine engine, const SturdyPipelineLayoutDesc *desc, SturdyPipelineLayout *out_layout);

/// Destroys a pipeline layout created by `sturdy_rhi_create_pipeline_layout`. A null/zero handle
/// is a no-op.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_destroy_pipeline_layout(SturdyEngine engine,
                                                                            SturdyPipelineLayout layout);

/// Per-vertex-attribute data layout. Ordinal values are pinned to match the engine's internal
/// `RHI::VertexFormat` and must stay in this exact order.
typedef enum SturdyVertexFormat {
    STURDY_VERTEX_FORMAT_FLOAT32 = 0,
    STURDY_VERTEX_FORMAT_FLOAT32X2,
    STURDY_VERTEX_FORMAT_FLOAT32X3,
    STURDY_VERTEX_FORMAT_FLOAT32X4,
    STURDY_VERTEX_FORMAT_UINT32,
    STURDY_VERTEX_FORMAT_UINT32X2,
    STURDY_VERTEX_FORMAT_UINT32X3,
    STURDY_VERTEX_FORMAT_UINT32X4,
    STURDY_VERTEX_FORMAT_SINT32,
    STURDY_VERTEX_FORMAT_SINT32X2,
    STURDY_VERTEX_FORMAT_SINT32X3,
    STURDY_VERTEX_FORMAT_SINT32X4,
    STURDY_VERTEX_FORMAT_UINT8X4_UNORM,
    STURDY_VERTEX_FORMAT_SINT8X4_NORM,
    STURDY_VERTEX_FORMAT_UINT16X2_UNORM,
    STURDY_VERTEX_FORMAT_UINT16X4_UNORM,
    STURDY_VERTEX_FORMAT_FLOAT16X2,
    STURDY_VERTEX_FORMAT_FLOAT16X4,
    STURDY_VERTEX_FORMAT_FORCE_U32 = 0x7fffffff
} SturdyVertexFormat;

typedef enum SturdyVertexStepMode {
    STURDY_VERTEX_STEP_MODE_VERTEX = 0,
    STURDY_VERTEX_STEP_MODE_INSTANCE = 1,
    STURDY_VERTEX_STEP_MODE_FORCE_U32 = 0x7fffffff
} SturdyVertexStepMode;

/// One attribute within a vertex buffer layout.
typedef struct SturdyVertexAttribute {
    SturdyVertexFormat format;
    uint32_t offset;
    uint32_t shader_location;
    /// D3D-style input semantic name matching the shader's declared input (e.g. "NORMAL").
    /// Ignored on Vulkan, which matches by `shader_location` alone. Defaults to "TEXCOORD" if
    /// left null.
    const char *semantic_name;
    uint32_t semantic_index;
} SturdyVertexAttribute;

/// Describes one vertex buffer's layout within a render pipeline.
typedef struct SturdyVertexBufferLayout {
    uint64_t stride;
    SturdyVertexStepMode step_mode;
    uint32_t attribute_count;
    const SturdyVertexAttribute *attributes;
} SturdyVertexBufferLayout;

/// A shader module plus the stage and entry point a pipeline invokes it at.
typedef struct SturdyShaderEntry {
    SturdyShaderModule module;
    /// Defaults to "main" if left null.
    const char *entry_point;
    SturdyShaderStage stage;
} SturdyShaderEntry;

typedef enum SturdyPrimitiveTopology {
    STURDY_PRIMITIVE_TOPOLOGY_POINT_LIST = 0,
    STURDY_PRIMITIVE_TOPOLOGY_LINE_LIST = 1,
    STURDY_PRIMITIVE_TOPOLOGY_LINE_STRIP = 2,
    STURDY_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST = 3,
    STURDY_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP = 4,
    STURDY_PRIMITIVE_TOPOLOGY_FORCE_U32 = 0x7fffffff
} SturdyPrimitiveTopology;

typedef enum SturdyPolygonMode {
    STURDY_POLYGON_MODE_FILL = 0,
    /// Wireframe. A device feature on some backends; check before relying on it.
    STURDY_POLYGON_MODE_LINE = 1,
    STURDY_POLYGON_MODE_POINT = 2,
    STURDY_POLYGON_MODE_FORCE_U32 = 0x7fffffff
} SturdyPolygonMode;

typedef enum SturdyCullMode {
    STURDY_CULL_MODE_NONE = 0,
    STURDY_CULL_MODE_FRONT = 1,
    STURDY_CULL_MODE_BACK = 2,
    STURDY_CULL_MODE_FORCE_U32 = 0x7fffffff
} SturdyCullMode;

/// Winding considered front-facing by the rasterizer.
typedef enum SturdyFrontFace {
    STURDY_FRONT_FACE_COUNTER_CLOCKWISE = 0,
    STURDY_FRONT_FACE_CLOCKWISE = 1,
    STURDY_FRONT_FACE_FORCE_U32 = 0x7fffffff
} SturdyFrontFace;

/// Rasterizer fixed-function state.
typedef struct SturdyRasterizationState {
    SturdyPolygonMode polygon_mode;
    SturdyCullMode cull_mode;
    SturdyFrontFace front_face;
    SturdyBool depth_clamp_enable;
    uint8_t reserved[3];
    float depth_bias_constant;
    float depth_bias_slope_scale;
    float depth_bias_clamp;
    float line_width;
} SturdyRasterizationState;

typedef enum SturdyStencilOp {
    STURDY_STENCIL_OP_KEEP = 0,
    STURDY_STENCIL_OP_ZERO = 1,
    STURDY_STENCIL_OP_REPLACE = 2,
    STURDY_STENCIL_OP_INCREMENT_CLAMP = 3,
    STURDY_STENCIL_OP_DECREMENT_CLAMP = 4,
    STURDY_STENCIL_OP_INVERT = 5,
    STURDY_STENCIL_OP_INCREMENT_WRAP = 6,
    STURDY_STENCIL_OP_DECREMENT_WRAP = 7,
    STURDY_STENCIL_OP_FORCE_U32 = 0x7fffffff
} SturdyStencilOp;

/// Stencil behavior for one face (front or back).
typedef struct SturdyStencilFaceState {
    SturdyStencilOp fail_op;
    SturdyStencilOp depth_fail_op;
    SturdyStencilOp pass_op;
    SturdyCompareOp compare;
} SturdyStencilFaceState;

/// Depth/stencil fixed-function state. `format` names the attachment this pipeline targets;
/// `STURDY_FORMAT_UNDEFINED` means the pipeline has no depth/stencil attachment.
typedef struct SturdyDepthStencilState {
    SturdyFormat format;
    SturdyBool depth_test_enable;
    SturdyBool depth_write_enable;
    uint8_t reserved[2];
    SturdyCompareOp depth_compare;
    SturdyBool stencil_test_enable;
    uint8_t stencil_read_mask;
    uint8_t stencil_write_mask;
    uint8_t reserved2;
    SturdyStencilFaceState stencil_front;
    SturdyStencilFaceState stencil_back;
} SturdyDepthStencilState;

/// Multisample fixed-function state.
typedef struct SturdyMultisampleState {
    uint32_t samples;
    uint32_t sample_mask;
    SturdyBool alpha_to_coverage_enable;
    uint8_t reserved[3];
} SturdyMultisampleState;

typedef enum SturdyBlendFactor {
    STURDY_BLEND_FACTOR_ZERO = 0,
    STURDY_BLEND_FACTOR_ONE = 1,
    STURDY_BLEND_FACTOR_SRC_COLOR = 2,
    STURDY_BLEND_FACTOR_ONE_MINUS_SRC_COLOR = 3,
    STURDY_BLEND_FACTOR_DST_COLOR = 4,
    STURDY_BLEND_FACTOR_ONE_MINUS_DST_COLOR = 5,
    STURDY_BLEND_FACTOR_SRC_ALPHA = 6,
    STURDY_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA = 7,
    STURDY_BLEND_FACTOR_DST_ALPHA = 8,
    STURDY_BLEND_FACTOR_ONE_MINUS_DST_ALPHA = 9,
    STURDY_BLEND_FACTOR_CONSTANT_COLOR = 10,
    STURDY_BLEND_FACTOR_ONE_MINUS_CONSTANT_COLOR = 11,
    STURDY_BLEND_FACTOR_SRC_ALPHA_SATURATED = 12,
    STURDY_BLEND_FACTOR_FORCE_U32 = 0x7fffffff
} SturdyBlendFactor;

typedef enum SturdyBlendOp {
    STURDY_BLEND_OP_ADD = 0,
    STURDY_BLEND_OP_SUBTRACT = 1,
    STURDY_BLEND_OP_REVERSE_SUBTRACT = 2,
    STURDY_BLEND_OP_MIN = 3,
    STURDY_BLEND_OP_MAX = 4,
    STURDY_BLEND_OP_FORCE_U32 = 0x7fffffff
} SturdyBlendOp;

/// Bitwise-OR'd color channel mask for `SturdyColorTargetState::write_mask`.
typedef uint32_t SturdyColorWriteMask;
#define STURDY_COLOR_WRITE_MASK_NONE ((SturdyColorWriteMask)0)
#define STURDY_COLOR_WRITE_MASK_RED ((SturdyColorWriteMask)(1u << 0))
#define STURDY_COLOR_WRITE_MASK_GREEN ((SturdyColorWriteMask)(1u << 1))
#define STURDY_COLOR_WRITE_MASK_BLUE ((SturdyColorWriteMask)(1u << 2))
#define STURDY_COLOR_WRITE_MASK_ALPHA ((SturdyColorWriteMask)(1u << 3))
#define STURDY_COLOR_WRITE_MASK_ALL \
    ((SturdyColorWriteMask)(STURDY_COLOR_WRITE_MASK_RED | STURDY_COLOR_WRITE_MASK_GREEN | \
                             STURDY_COLOR_WRITE_MASK_BLUE | STURDY_COLOR_WRITE_MASK_ALPHA))

/// One color attachment's format and blend/write behavior. `blend_enable` false means a
/// straight overwrite; the blend fields are then ignored.
typedef struct SturdyColorTargetState {
    SturdyFormat format;
    SturdyBool blend_enable;
    uint8_t reserved[3];
    SturdyBlendFactor color_src_factor;
    SturdyBlendFactor color_dst_factor;
    SturdyBlendOp color_op;
    SturdyBlendFactor alpha_src_factor;
    SturdyBlendFactor alpha_dst_factor;
    SturdyBlendOp alpha_op;
    /// Bitwise OR of `STURDY_COLOR_WRITE_MASK_*`.
    SturdyColorWriteMask write_mask;
} SturdyColorTargetState;

/// Handle to a render pipeline. See the "RHI resources" section header for its lifetime rules.
typedef struct SturdyRenderPipeline {
    uint64_t id;
} SturdyRenderPipeline;

/// Everything needed to build a raster pipeline against dynamic rendering (no render-pass
/// object). Viewport/scissor are always dynamic, set per-draw on the render pass encoder, so
/// they are not part of this description. All array fields are read synchronously during
/// `sturdy_rhi_create_render_pipeline` and need not outlive the call.
///
/// Set `mesh` (and optionally `task`) for a mesh-shader pipeline, or set `vertex` for a
/// traditional vertex-input pipeline — not both. A mesh pipeline requires the `"mesh shaders"`
/// feature (check with `sturdy_rhi_feature_index`/`sturdy_rhi_feature_enabled`) and ignores
/// `vertex_buffers`/`topology`; a task stage additionally requires `"task/amplification shaders"`.
typedef struct SturdyRenderPipelineDesc {
    /// Set to `sizeof(SturdyRenderPipelineDesc)` by `sturdy_rhi_render_pipeline_desc_init`.
    uint32_t struct_size;
    SturdyPipelineLayout layout;
    SturdyShaderEntry vertex;
    /// Module may be the zero handle for a depth-only pipeline.
    SturdyShaderEntry fragment;
    uint32_t vertex_buffer_count;
    uint32_t reserved;
    const SturdyVertexBufferLayout *vertex_buffers;
    SturdyPrimitiveTopology topology;
    SturdyRasterizationState rasterization;
    SturdyMultisampleState multisample;
    /// `format` field `STURDY_FORMAT_UNDEFINED` means no depth/stencil attachment.
    SturdyDepthStencilState depth_stencil;
    uint32_t color_target_count;
    uint32_t reserved2;
    const SturdyColorTargetState *color_targets;
    /// Optional debug label, copied at creation time. May be null.
    const char *label;
    /// Amplification/task stage for a mesh-shader pipeline. Zero handle means no task stage.
    SturdyShaderEntry task;
    /// Mesh stage. A valid (nonzero) module here selects the mesh-shader pipeline path instead
    /// of `vertex`.
    SturdyShaderEntry mesh;
} SturdyRenderPipelineDesc;

/// Fills `desc` with `struct_size` and engine defaults (triangle list, fill/back-cull/CCW
/// rasterization, no multisampling, no depth/stencil, no color targets, zeroed shader entries).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_render_pipeline_desc_init(SturdyRenderPipelineDesc *desc);

/// Creates a render pipeline on the engine's active device.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_create_render_pipeline(
    SturdyEngine engine, const SturdyRenderPipelineDesc *desc, SturdyRenderPipeline *out_pipeline);

/// Destroys a render pipeline created by `sturdy_rhi_create_render_pipeline`. A null/zero handle
/// is a no-op.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_destroy_render_pipeline(SturdyEngine engine,
                                                                            SturdyRenderPipeline pipeline);

/// Handle to a compute pipeline. See the "RHI resources" section header for its lifetime rules.
typedef struct SturdyComputePipeline {
    uint64_t id;
} SturdyComputePipeline;

/// Describes a compute pipeline to create.
typedef struct SturdyComputePipelineDesc {
    /// Set to `sizeof(SturdyComputePipelineDesc)` by the caller.
    uint32_t struct_size;
    SturdyPipelineLayout layout;
    SturdyShaderEntry compute;
    /// Optional debug label, copied at creation time. May be null.
    const char *label;
} SturdyComputePipelineDesc;

/// Creates a compute pipeline on the engine's active device.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_create_compute_pipeline(
    SturdyEngine engine, const SturdyComputePipelineDesc *desc, SturdyComputePipeline *out_pipeline);

/// Destroys a compute pipeline created by `sturdy_rhi_create_compute_pipeline`. A null/zero
/// handle is a no-op.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_destroy_compute_pipeline(SturdyEngine engine,
                                                                             SturdyComputePipeline pipeline);

/// Load/store behavior for a render pass attachment.
typedef enum SturdyLoadOp {
    STURDY_LOAD_OP_LOAD = 0,
    STURDY_LOAD_OP_CLEAR = 1,
    STURDY_LOAD_OP_DONT_CARE = 2,
    STURDY_LOAD_OP_FORCE_U32 = 0x7fffffff
} SturdyLoadOp;

typedef enum SturdyStoreOp {
    STURDY_STORE_OP_STORE = 0,
    STURDY_STORE_OP_DONT_CARE = 1,
    STURDY_STORE_OP_FORCE_U32 = 0x7fffffff
} SturdyStoreOp;

typedef enum SturdyIndexFormat {
    STURDY_INDEX_FORMAT_UINT16 = 0,
    STURDY_INDEX_FORMAT_UINT32 = 1,
    STURDY_INDEX_FORMAT_FORCE_U32 = 0x7fffffff
} SturdyIndexFormat;

/// Rectangle in pixel space, top-left origin — used for both scissor rects and render-pass
/// render areas.
typedef struct SturdyRect2D {
    int32_t x;
    int32_t y;
    uint32_t width;
    uint32_t height;
} SturdyRect2D;

/// Floating-point viewport, top-left origin. See `RHI::Viewport`'s engine-side documentation for
/// the clip-space convention this maps into — it is identical on every backend from a shader's
/// point of view, so nothing here needs backend-specific handling.
typedef struct SturdyViewport {
    float x;
    float y;
    float width;
    float height;
    float min_depth;
    float max_depth;
} SturdyViewport;

/// One color attachment within a render pass.
typedef struct SturdyColorAttachment {
    SturdyTextureView view;
    /// Zero handle disables MSAA resolve for this attachment.
    SturdyTextureView resolve_view;
    SturdyLoadOp load_op;
    SturdyStoreOp store_op;
    float clear_color[4];
} SturdyColorAttachment;

/// The depth/stencil attachment within a render pass. `has_view` false means the pass has no
/// depth/stencil attachment and the rest of this struct is ignored.
typedef struct SturdyDepthStencilAttachment {
    SturdyBool has_view;
    uint8_t reserved[3];
    SturdyTextureView view;
    SturdyTextureView resolve_view;
    SturdyLoadOp depth_load_op;
    SturdyStoreOp depth_store_op;
    SturdyLoadOp stencil_load_op;
    SturdyStoreOp stencil_store_op;
    float clear_depth;
    uint32_t clear_stencil;
} SturdyDepthStencilAttachment;

/// Describes a render pass to begin.
typedef struct SturdyRenderPassDesc {
    /// Set to `sizeof(SturdyRenderPassDesc)` by `sturdy_rhi_render_pass_desc_init`.
    uint32_t struct_size;
    uint32_t color_attachment_count;
    const SturdyColorAttachment *color_attachments;
    SturdyDepthStencilAttachment depth_stencil;
    SturdyRect2D render_area;
    /// Must be true to call `sturdy_rhi_render_pass_execute_bundles` on the pass this creates.
    SturdyBool allow_bundles;
    /// Optional debug label, copied at creation time. May be null.
    const char *label;
} SturdyRenderPassDesc;

/// Fills `desc` with `struct_size` and zeroed contents (no color attachments, no depth/stencil
/// attachment, zero render area — set `color_attachments`/`render_area` before use).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_render_pass_desc_init(SturdyRenderPassDesc *desc);

/// Owned handle to an in-progress command recording, borrowed from the engine's active device.
/// Lives until `sturdy_rhi_command_encoder_finish` or `sturdy_rhi_command_encoder_release`.
typedef struct SturdyCommandEncoder {
    uint64_t token;
} SturdyCommandEncoder;

/// Describes a command encoder to create.
typedef struct SturdyCommandEncoderDesc {
    /// Set to `sizeof(SturdyCommandEncoderDesc)` by `sturdy_rhi_command_encoder_desc_init`.
    uint32_t struct_size;
    SturdyQueueClass queue_class;
    uint32_t queue_lane_index;
    /// Optional debug label, copied at creation time. May be null.
    const char *label;
} SturdyCommandEncoderDesc;

/// Fills `desc` with `struct_size` and engine defaults (graphics queue, lane 0).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_command_encoder_desc_init(SturdyCommandEncoderDesc *desc);

/// Begins recording a new command buffer.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_create_command_encoder(
    SturdyEngine engine, const SturdyCommandEncoderDesc *desc, SturdyCommandEncoder *out_encoder);

/// Abandons an in-progress recording without submitting it. Use `sturdy_rhi_command_encoder_finish`
/// instead when the recorded commands should actually run.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_command_encoder_release(SturdyCommandEncoder encoder);

/// Handle to a finished, submittable command buffer. See the "RHI resources" section header for
/// its lifetime rules.
typedef struct SturdyCommandBuffer {
    uint64_t id;
} SturdyCommandBuffer;

/// Ends recording and produces a submittable command buffer. `encoder` is consumed: its token is
/// invalid after this call, whether it succeeds or fails.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_command_encoder_finish(SturdyCommandEncoder encoder,
                                                                           SturdyCommandBuffer *out_buffer);

/// Destroys a command buffer produced by `sturdy_rhi_command_encoder_finish`, whether or not it
/// was submitted. A null/zero handle is a no-op.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_destroy_command_buffer(SturdyEngine engine,
                                                                           SturdyCommandBuffer buffer);

/// One buffer-to-buffer copy region.
typedef struct SturdyBufferCopy {
    uint64_t src_offset;
    uint64_t dst_offset;
    uint64_t size;
} SturdyBufferCopy;

/// Copies bytes between two buffers.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_command_encoder_copy_buffer_to_buffer(
    SturdyCommandEncoder encoder, SturdyBuffer src, SturdyBuffer dst, const SturdyBufferCopy *region);

/// Describes one buffer<->texture copy region.
///
/// @note The buffer-side row pitch in bytes (the tightly-packed value is `extent_width` times the
///       format's texel size, or `buffer_row_length` times it when nonzero) must be a multiple of
///       256 on D3D12 (`D3D12_TEXTURE_DATA_PITCH_ALIGNMENT`) — Vulkan has no such requirement, but
///       this is required for portability across both backends. Verified empirically: a 4-texel
///       (16-byte) row succeeds on Vulkan and reports failure on D3D12.
typedef struct SturdyBufferTextureCopy {
    uint64_t buffer_offset;
    /// Row length in texels; 0 means tightly packed.
    uint32_t buffer_row_length;
    /// Image height in rows; 0 means tightly packed.
    uint32_t buffer_image_height;
    uint32_t mip_level;
    uint32_t base_array_layer;
    uint32_t array_layer_count;
    int32_t texture_x;
    int32_t texture_y;
    int32_t texture_z;
    uint32_t extent_width;
    uint32_t extent_height;
    uint32_t extent_depth_or_layers;
} SturdyBufferTextureCopy;

/// Copies bytes from a buffer into a texture's subresources.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_command_encoder_copy_buffer_to_texture(
    SturdyCommandEncoder encoder, SturdyBuffer src, SturdyTexture dst, const SturdyBufferTextureCopy *region);

/// Copies texels from a texture's subresources into a buffer.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_command_encoder_copy_texture_to_buffer(
    SturdyCommandEncoder encoder, SturdyTexture src, SturdyBuffer dst, const SturdyBufferTextureCopy *region);

/// One texture-to-texture copy region. Source and destination subresources must have the same
/// dimensions.
typedef struct SturdyTextureCopy {
    uint32_t src_mip_level;
    uint32_t src_base_array_layer;
    uint32_t src_array_layer_count;
    int32_t src_x;
    int32_t src_y;
    int32_t src_z;
    uint32_t dst_mip_level;
    uint32_t dst_base_array_layer;
    uint32_t dst_array_layer_count;
    int32_t dst_x;
    int32_t dst_y;
    int32_t dst_z;
    uint32_t extent_width;
    uint32_t extent_height;
    uint32_t extent_depth_or_layers;
} SturdyTextureCopy;

/// Copies texels between two textures' subresources.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_command_encoder_copy_texture_to_texture(
    SturdyCommandEncoder encoder, SturdyTexture src, SturdyTexture dst, const SturdyTextureCopy *region);

/// Fills a byte range of `buffer` with repeated copies of `value`, outside any render/compute
/// pass.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_command_encoder_fill_buffer(
    SturdyCommandEncoder encoder, SturdyBuffer buffer, uint64_t offset, uint64_t size, uint32_t value);

/// Records a GPU-timed write of `data` into `buffer` at `offset`, outside any render/compute
/// pass. Prefer this over `sturdy_rhi_write_buffer` for a write that must be ordered against
/// other commands in the same encoder.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_command_encoder_update_buffer(
    SturdyCommandEncoder encoder, SturdyBuffer buffer, uint64_t offset, const void *data, size_t data_size);

/// Identifies the mip/array subrange a clear or barrier applies to.
typedef struct SturdyTextureSubresourceRange {
    uint32_t base_mip_level;
    /// `STURDY_ALL_REMAINING` covers every remaining mip level.
    uint32_t mip_level_count;
    uint32_t base_array_layer;
    /// `STURDY_ALL_REMAINING` covers every remaining array layer.
    uint32_t array_layer_count;
} SturdyTextureSubresourceRange;

/// Clears a color texture's subresources to a solid color, outside any render pass.
///
/// @note `texture` must have been created with `STURDY_TEXTURE_USAGE_COLOR_ATTACHMENT`. Vulkan's
///       `vkCmdClearColorImage` has no such requirement, but D3D12 clears through a render-target
///       view, so this is required for portability across both backends even though only one
///       enforces it — verified empirically against both.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_command_encoder_clear_color_texture(
    SturdyCommandEncoder encoder, SturdyTexture texture, const float color[4],
    const SturdyTextureSubresourceRange *range);

/// Clears a depth/stencil texture's subresources, outside any render pass.
///
/// @note `texture` should be created with `STURDY_TEXTURE_USAGE_DEPTH_STENCIL_ATTACHMENT`; by
///       symmetry with `sturdy_rhi_command_encoder_clear_color_texture` above, D3D12 likely clears
///       through a depth-stencil view the same way, though this has not been independently
///       verified against both backends the way the color case was.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_command_encoder_clear_depth_stencil_texture(
    SturdyCommandEncoder encoder, SturdyTexture texture, float depth, uint32_t stencil,
    const SturdyTextureSubresourceRange *range);

/// Pipeline stages a barrier waits on/blocks. Bitwise OR of `STURDY_PIPELINE_STAGE_*`; wider than
/// 32 bits, so these are macros rather than a C enum.
typedef uint64_t SturdyPipelineStage;
#define STURDY_PIPELINE_STAGE_NONE ((SturdyPipelineStage)0)
#define STURDY_PIPELINE_STAGE_DRAW_INDIRECT ((SturdyPipelineStage)(1ull << 0))
#define STURDY_PIPELINE_STAGE_VERTEX_INPUT ((SturdyPipelineStage)(1ull << 1))
#define STURDY_PIPELINE_STAGE_VERTEX_SHADER ((SturdyPipelineStage)(1ull << 2))
#define STURDY_PIPELINE_STAGE_FRAGMENT_SHADER ((SturdyPipelineStage)(1ull << 6))
#define STURDY_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS ((SturdyPipelineStage)(1ull << 7))
#define STURDY_PIPELINE_STAGE_LATE_FRAGMENT_TESTS ((SturdyPipelineStage)(1ull << 8))
#define STURDY_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT ((SturdyPipelineStage)(1ull << 9))
#define STURDY_PIPELINE_STAGE_COMPUTE_SHADER ((SturdyPipelineStage)(1ull << 10))
#define STURDY_PIPELINE_STAGE_TRANSFER ((SturdyPipelineStage)(1ull << 11))
#define STURDY_PIPELINE_STAGE_HOST ((SturdyPipelineStage)(1ull << 12))
#define STURDY_PIPELINE_STAGE_ALL_COMMANDS ((SturdyPipelineStage)~0ull)

/// Memory access kinds a barrier synchronizes. Bitwise OR of `STURDY_ACCESS_*`; wider than 32
/// bits, so these are macros rather than a C enum.
typedef uint64_t SturdyAccessFlags;
#define STURDY_ACCESS_NONE ((SturdyAccessFlags)0)
#define STURDY_ACCESS_INDIRECT_COMMAND_READ ((SturdyAccessFlags)(1ull << 0))
#define STURDY_ACCESS_INDEX_READ ((SturdyAccessFlags)(1ull << 1))
#define STURDY_ACCESS_VERTEX_ATTRIBUTE_READ ((SturdyAccessFlags)(1ull << 2))
#define STURDY_ACCESS_UNIFORM_READ ((SturdyAccessFlags)(1ull << 3))
#define STURDY_ACCESS_SHADER_READ ((SturdyAccessFlags)(1ull << 4))
#define STURDY_ACCESS_SHADER_WRITE ((SturdyAccessFlags)(1ull << 5))
#define STURDY_ACCESS_COLOR_ATTACHMENT_READ ((SturdyAccessFlags)(1ull << 6))
#define STURDY_ACCESS_COLOR_ATTACHMENT_WRITE ((SturdyAccessFlags)(1ull << 7))
#define STURDY_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ ((SturdyAccessFlags)(1ull << 8))
#define STURDY_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE ((SturdyAccessFlags)(1ull << 9))
#define STURDY_ACCESS_TRANSFER_READ ((SturdyAccessFlags)(1ull << 10))
#define STURDY_ACCESS_TRANSFER_WRITE ((SturdyAccessFlags)(1ull << 11))
#define STURDY_ACCESS_HOST_READ ((SturdyAccessFlags)(1ull << 12))
#define STURDY_ACCESS_HOST_WRITE ((SturdyAccessFlags)(1ull << 13))
#define STURDY_ACCESS_MEMORY_READ ((SturdyAccessFlags)(1ull << 16))
#define STURDY_ACCESS_MEMORY_WRITE ((SturdyAccessFlags)(1ull << 17))

/// A pipeline barrier with no specific resource — orders every matching access before/after it.
typedef struct SturdyGlobalBarrier {
    SturdyPipelineStage src_stage;
    SturdyAccessFlags src_access;
    SturdyPipelineStage dst_stage;
    SturdyAccessFlags dst_access;
} SturdyGlobalBarrier;

/// A pipeline barrier scoped to one buffer range.
typedef struct SturdyBufferBarrier {
    SturdyBuffer buffer;
    SturdyPipelineStage src_stage;
    SturdyAccessFlags src_access;
    SturdyPipelineStage dst_stage;
    SturdyAccessFlags dst_access;
    uint64_t offset;
    /// Zero means the buffer's remaining size from `offset`.
    uint64_t size;
} SturdyBufferBarrier;

/// Layout a texture is transitioned to/from by a barrier.
typedef enum SturdyTextureLayout {
    STURDY_TEXTURE_LAYOUT_UNDEFINED = 0,
    STURDY_TEXTURE_LAYOUT_GENERAL = 1,
    STURDY_TEXTURE_LAYOUT_COLOR_ATTACHMENT = 2,
    STURDY_TEXTURE_LAYOUT_DEPTH_STENCIL_ATTACHMENT = 3,
    STURDY_TEXTURE_LAYOUT_DEPTH_STENCIL_READ_ONLY = 4,
    STURDY_TEXTURE_LAYOUT_SHADER_READ_ONLY = 5,
    STURDY_TEXTURE_LAYOUT_TRANSFER_SRC = 6,
    STURDY_TEXTURE_LAYOUT_TRANSFER_DST = 7,
    STURDY_TEXTURE_LAYOUT_PRESENT = 8,
    STURDY_TEXTURE_LAYOUT_FORCE_U32 = 0x7fffffff
} SturdyTextureLayout;

/// A pipeline barrier scoped to one texture's subresources, optionally also transitioning its
/// layout.
typedef struct SturdyTextureBarrier {
    SturdyTexture texture;
    SturdyPipelineStage src_stage;
    SturdyAccessFlags src_access;
    SturdyPipelineStage dst_stage;
    SturdyAccessFlags dst_access;
    SturdyTextureLayout old_layout;
    SturdyTextureLayout new_layout;
    SturdyTextureSubresourceRange range;
} SturdyTextureBarrier;

/// Inserts a pipeline barrier. Any of the three arrays may be empty (count 0, pointer null).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_command_encoder_barrier(
    SturdyCommandEncoder encoder, uint32_t global_barrier_count, const SturdyGlobalBarrier *global_barriers,
    uint32_t buffer_barrier_count, const SturdyBufferBarrier *buffer_barriers, uint32_t texture_barrier_count,
    const SturdyTextureBarrier *texture_barriers);

/// Pushes a labeled debug group, for graphics-debugger capture readability.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_command_encoder_push_debug_group(SturdyCommandEncoder encoder,
                                                                                     const char *label);

/// Pops the most recently pushed debug group.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_command_encoder_pop_debug_group(SturdyCommandEncoder encoder);

/// Owned handle to an in-progress render pass, borrowed from its command encoder. Lives until
/// `sturdy_rhi_render_pass_end`. The parent `SturdyCommandEncoder` may not be used for anything
/// else while a pass is open.
typedef struct SturdyRenderPassEncoder {
    uint64_t token;
} SturdyRenderPassEncoder;

/// Begins a render pass. `desc->color_attachments` is read synchronously and need not outlive
/// the call.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_command_encoder_begin_render_pass(
    SturdyCommandEncoder encoder, const SturdyRenderPassDesc *desc, SturdyRenderPassEncoder *out_pass);

/// Sets the pipeline used by subsequent draws.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_render_pass_set_pipeline(SturdyRenderPassEncoder pass,
                                                                             SturdyRenderPipeline pipeline);

/// Binds a bind group at `index`. `dynamic_offsets` supplies one offset per dynamic-offset
/// binding in the group's layout, in declaration order; pass null/0 when the layout has none.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_render_pass_set_bind_group(
    SturdyRenderPassEncoder pass, uint32_t index, SturdyBindGroup bind_group, uint32_t dynamic_offset_count,
    const uint32_t *dynamic_offsets);

/// Binds a vertex buffer at `slot`, matching the pipeline's `vertex_buffers` layout array index.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_render_pass_set_vertex_buffer(SturdyRenderPassEncoder pass,
                                                                                  uint32_t slot,
                                                                                  SturdyBuffer buffer,
                                                                                  uint64_t offset);

/// Binds the index buffer used by subsequent indexed draws.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_render_pass_set_index_buffer(SturdyRenderPassEncoder pass,
                                                                                 SturdyBuffer buffer,
                                                                                 SturdyIndexFormat format,
                                                                                 uint64_t offset);

/// Writes push-constant bytes visible to `stages`.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_render_pass_set_push_constants(
    SturdyRenderPassEncoder pass, SturdyShaderStage stages, uint32_t offset, const void *data, size_t data_size);

STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_render_pass_set_viewport(SturdyRenderPassEncoder pass,
                                                                             const SturdyViewport *viewport);

STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_render_pass_set_scissor(SturdyRenderPassEncoder pass,
                                                                            const SturdyRect2D *scissor);

/// Sets the constant blend color used by `STURDY_BLEND_FACTOR_CONSTANT_COLOR`/
/// `STURDY_BLEND_FACTOR_ONE_MINUS_CONSTANT_COLOR`.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_render_pass_set_blend_constant(SturdyRenderPassEncoder pass,
                                                                                   const float color[4]);

STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_render_pass_set_stencil_reference(SturdyRenderPassEncoder pass,
                                                                                      uint32_t reference);

typedef struct SturdyDrawArgs {
    uint32_t vertex_count;
    uint32_t instance_count;
    uint32_t first_vertex;
    uint32_t first_instance;
} SturdyDrawArgs;

STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_render_pass_draw(SturdyRenderPassEncoder pass,
                                                                     const SturdyDrawArgs *args);

typedef struct SturdyDrawIndexedArgs {
    uint32_t index_count;
    uint32_t instance_count;
    uint32_t first_index;
    int32_t base_vertex;
    uint32_t first_instance;
} SturdyDrawIndexedArgs;

STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_render_pass_draw_indexed(SturdyRenderPassEncoder pass,
                                                                             const SturdyDrawIndexedArgs *args);

/// Draws using arguments read from `indirect_buffer` at `offset` (a single `SturdyDrawArgs`-shaped
/// record, engine-native layout matching the active backend's indirect-draw structure).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_render_pass_draw_indirect(SturdyRenderPassEncoder pass,
                                                                              SturdyBuffer indirect_buffer,
                                                                              uint64_t offset);

/// Issues `draw_count` draws read from consecutive `stride`-byte records in `indirect_buffer`
/// starting at `offset`. `draw_count` is fixed at record time; use
/// `sturdy_rhi_render_pass_draw_indirect_count` when the count itself comes from the GPU.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_render_pass_draw_indirect_multi(
    SturdyRenderPassEncoder pass, SturdyBuffer indirect_buffer, uint64_t offset, uint32_t draw_count,
    uint32_t stride);

/// Issues up to `max_draws` draws read from `indirect_buffer`, with the actual count read from a
/// 32-bit value in `count_buffer` at `count_offset` (clamped to `max_draws`). Backed by
/// `vkCmdDrawIndirectCount` on Vulkan and `ExecuteIndirect` with a counter resource on D3D12.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_render_pass_draw_indirect_count(
    SturdyRenderPassEncoder pass, SturdyBuffer indirect_buffer, uint64_t indirect_offset,
    SturdyBuffer count_buffer, uint64_t count_offset, uint32_t max_draws, uint32_t stride);

/// Indexed counterpart to `sturdy_rhi_render_pass_draw_indirect`.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_render_pass_draw_indexed_indirect(
    SturdyRenderPassEncoder pass, SturdyBuffer indirect_buffer, uint64_t offset);

/// Indexed counterpart to `sturdy_rhi_render_pass_draw_indirect_multi`.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_render_pass_draw_indexed_indirect_multi(
    SturdyRenderPassEncoder pass, SturdyBuffer indirect_buffer, uint64_t offset, uint32_t draw_count,
    uint32_t stride);

/// Indexed counterpart to `sturdy_rhi_render_pass_draw_indirect_count`.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_render_pass_draw_indexed_indirect_count(
    SturdyRenderPassEncoder pass, SturdyBuffer indirect_buffer, uint64_t indirect_offset,
    SturdyBuffer count_buffer, uint64_t count_offset, uint32_t max_draws, uint32_t stride);

/// Dispatch dimensions for `sturdy_rhi_render_pass_draw_mesh_tasks`, matching
/// `RHI::DrawMeshTasksArgs`.
typedef struct SturdyDrawMeshTasksArgs {
    uint32_t group_count_x;
    uint32_t group_count_y;
    uint32_t group_count_z;
} SturdyDrawMeshTasksArgs;

/// Dispatches the mesh (and, if present, task) shader stages of the currently bound pipeline,
/// which must have been created with `SturdyRenderPipelineDesc::mesh` set. Neither backend
/// clamps `group_count_*` against a device maximum here — an out-of-range value is a backend-
/// defined failure, the same as a C++ caller would see.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_render_pass_draw_mesh_tasks(
    SturdyRenderPassEncoder pass, const SturdyDrawMeshTasksArgs *args);

/// Mesh-shader counterpart to `sturdy_rhi_render_pass_draw_indirect`: dispatch dimensions are
/// read from a single `SturdyDrawMeshTasksArgs`-shaped record in `indirect_buffer` at `offset`.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_render_pass_draw_mesh_tasks_indirect(
    SturdyRenderPassEncoder pass, SturdyBuffer indirect_buffer, uint64_t offset);

/// Mesh-shader counterpart to `sturdy_rhi_render_pass_draw_indirect_count`.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_render_pass_draw_mesh_tasks_indirect_count(
    SturdyRenderPassEncoder pass, SturdyBuffer indirect_buffer, uint64_t indirect_offset,
    SturdyBuffer count_buffer, uint64_t count_offset, uint32_t max_draws, uint32_t stride);

/// Ends the render pass. `pass`'s token is invalid after this call, whether it succeeds or
/// fails. The parent command encoder may be used again afterward.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_render_pass_end(SturdyRenderPassEncoder pass);

// ---------------------------------------------------------------------------------------------
// Render bundles
// ---------------------------------------------------------------------------------------------
//
// A render bundle is a reusable, pre-recorded sequence of pipeline/bind-group/draw commands
// (Vulkan secondary command buffers, D3D12 bundles under the hood) that a render pass can replay
// with `sturdy_rhi_render_pass_execute_bundles` without re-encoding it every frame. Recording
// mirrors the render-pass command surface above minus what bundles cannot legally do: no
// occlusion queries, no shading-rate control, and no nesting another bundle.

/// Describes a render bundle to create. Bundles are format-only — they record against whatever
/// render pass later executes them, matching it by attachment formats/sample count/view mask
/// rather than by binding real attachments.
typedef struct SturdyRenderBundleDesc {
    /// Set to `sizeof(SturdyRenderBundleDesc)` by `sturdy_rhi_render_bundle_desc_init`.
    uint32_t struct_size;
    uint32_t color_format_count;
    const SturdyFormat *color_formats;
    SturdyFormat depth_stencil_format;
    /// Sample count as an integer (1, 2, 4, 8, or 16), matching `RHI::SampleCount`'s values.
    uint32_t samples;
    uint32_t view_mask;
    /// Optional debug label, copied at creation time. May be null.
    const char *label;
} SturdyRenderBundleDesc;

/// Fills `desc` with `struct_size` and zeroed contents (no color formats, no depth/stencil
/// format, `samples = 1`) — set `color_formats` before use.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_render_bundle_desc_init(SturdyRenderBundleDesc *desc);

/// Owned handle to an in-progress bundle recording, borrowed from the engine's active device.
/// Lives until `sturdy_rhi_render_bundle_encoder_finish` or `sturdy_rhi_render_bundle_encoder_release`.
typedef struct SturdyRenderBundleEncoder {
    uint64_t token;
} SturdyRenderBundleEncoder;

/// Handle to a finished, replayable render bundle. Unlike the encoder that produced it, this
/// carries no scope of its own — like `SturdyBuffer`, it is an informational identifier the RHI
/// device owns and validates until `sturdy_rhi_destroy_render_bundle`.
typedef struct SturdyRenderBundle {
    uint64_t id;
} SturdyRenderBundle;

/// Begins recording a render bundle.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_create_render_bundle_encoder(
    SturdyEngine engine, const SturdyRenderBundleDesc *desc, SturdyRenderBundleEncoder *out_encoder);

/// Abandons an in-progress bundle recording without finishing it. `encoder`'s token is invalid
/// after this call.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_render_bundle_encoder_release(
    SturdyRenderBundleEncoder encoder);

STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_render_bundle_set_pipeline(SturdyRenderBundleEncoder encoder,
                                                                               SturdyRenderPipeline pipeline);

/// Binds a bind group at `index`. Same `dynamic_offsets` convention as
/// `sturdy_rhi_render_pass_set_bind_group`.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_render_bundle_set_bind_group(
    SturdyRenderBundleEncoder encoder, uint32_t index, SturdyBindGroup bind_group,
    uint32_t dynamic_offset_count, const uint32_t *dynamic_offsets);

STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_render_bundle_set_vertex_buffer(
    SturdyRenderBundleEncoder encoder, uint32_t slot, SturdyBuffer buffer, uint64_t offset);

STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_render_bundle_set_index_buffer(
    SturdyRenderBundleEncoder encoder, SturdyBuffer buffer, SturdyIndexFormat format, uint64_t offset);

STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_render_bundle_set_push_constants(
    SturdyRenderBundleEncoder encoder, SturdyShaderStage stages, uint32_t offset, const void *data,
    size_t data_size);

STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_render_bundle_set_viewport(SturdyRenderBundleEncoder encoder,
                                                                               const SturdyViewport *viewport);

STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_render_bundle_set_scissor(SturdyRenderBundleEncoder encoder,
                                                                              const SturdyRect2D *scissor);

STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_render_bundle_set_blend_constant(
    SturdyRenderBundleEncoder encoder, const float color[4]);

STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_render_bundle_set_stencil_reference(
    SturdyRenderBundleEncoder encoder, uint32_t reference);

STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_render_bundle_draw(SturdyRenderBundleEncoder encoder,
                                                                       const SturdyDrawArgs *args);

STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_render_bundle_draw_indexed(
    SturdyRenderBundleEncoder encoder, const SturdyDrawIndexedArgs *args);

STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_render_bundle_draw_indirect(
    SturdyRenderBundleEncoder encoder, SturdyBuffer indirect_buffer, uint64_t offset);

STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_render_bundle_draw_indirect_multi(
    SturdyRenderBundleEncoder encoder, SturdyBuffer indirect_buffer, uint64_t offset, uint32_t draw_count,
    uint32_t stride);

STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_render_bundle_draw_indirect_count(
    SturdyRenderBundleEncoder encoder, SturdyBuffer indirect_buffer, uint64_t indirect_offset,
    SturdyBuffer count_buffer, uint64_t count_offset, uint32_t max_draws, uint32_t stride);

STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_render_bundle_draw_indexed_indirect(
    SturdyRenderBundleEncoder encoder, SturdyBuffer indirect_buffer, uint64_t offset);

STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_render_bundle_draw_indexed_indirect_multi(
    SturdyRenderBundleEncoder encoder, SturdyBuffer indirect_buffer, uint64_t offset, uint32_t draw_count,
    uint32_t stride);

STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_render_bundle_draw_indexed_indirect_count(
    SturdyRenderBundleEncoder encoder, SturdyBuffer indirect_buffer, uint64_t indirect_offset,
    SturdyBuffer count_buffer, uint64_t count_offset, uint32_t max_draws, uint32_t stride);

STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_render_bundle_draw_mesh_tasks(
    SturdyRenderBundleEncoder encoder, const SturdyDrawMeshTasksArgs *args);

/// D3D12 does not allow indirect draws of any kind — including mesh-tasks-indirect — inside a
/// bundle; this reports a backend failure there rather than an ABI-level rejection, matching how
/// the ordinary indirect-draw bundle restriction behaves.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_render_bundle_draw_mesh_tasks_indirect(
    SturdyRenderBundleEncoder encoder, SturdyBuffer indirect_buffer, uint64_t offset);

/// See `sturdy_rhi_render_bundle_draw_mesh_tasks_indirect`'s D3D12 caveat.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_render_bundle_draw_mesh_tasks_indirect_count(
    SturdyRenderBundleEncoder encoder, SturdyBuffer indirect_buffer, uint64_t indirect_offset,
    SturdyBuffer count_buffer, uint64_t count_offset, uint32_t max_draws, uint32_t stride);

/// Finishes recording, consuming `encoder` (its token is invalid after this call, whether it
/// succeeds or fails) and producing a replayable `SturdyRenderBundle`.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_render_bundle_encoder_finish(
    SturdyRenderBundleEncoder encoder, SturdyRenderBundle *out_bundle);

/// Destroys a bundle created by `sturdy_rhi_render_bundle_encoder_finish`. A null/zero handle is
/// a no-op.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_destroy_render_bundle(SturdyEngine engine,
                                                                          SturdyRenderBundle bundle);

/// Replays `bundles` into `pass`, which must have been created with
/// `SturdyRenderPassDesc::allow_bundles` set.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_render_pass_execute_bundles(
    SturdyRenderPassEncoder pass, uint32_t bundle_count, const SturdyRenderBundle *bundles);

/// Owned handle to an in-progress compute pass, borrowed from its command encoder. Lives until
/// `sturdy_rhi_compute_pass_end`. The parent `SturdyCommandEncoder` may not be used for anything
/// else while a pass is open.
typedef struct SturdyComputePassEncoder {
    uint64_t token;
} SturdyComputePassEncoder;

/// Begins a compute pass.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_command_encoder_begin_compute_pass(
    SturdyCommandEncoder encoder, const char *label, SturdyComputePassEncoder *out_pass);

STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_compute_pass_set_pipeline(SturdyComputePassEncoder pass,
                                                                              SturdyComputePipeline pipeline);

STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_compute_pass_set_bind_group(
    SturdyComputePassEncoder pass, uint32_t index, SturdyBindGroup bind_group, uint32_t dynamic_offset_count,
    const uint32_t *dynamic_offsets);

STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_compute_pass_set_push_constants(
    SturdyComputePassEncoder pass, SturdyShaderStage stages, uint32_t offset, const void *data, size_t data_size);

STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_compute_pass_dispatch(SturdyComputePassEncoder pass,
                                                                          uint32_t group_count_x,
                                                                          uint32_t group_count_y,
                                                                          uint32_t group_count_z);

/// Dispatches using group counts read from `indirect_buffer` at `offset` (three consecutive
/// `uint32_t`s), written by an earlier pass on the GPU.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_compute_pass_dispatch_indirect(SturdyComputePassEncoder pass,
                                                                                   SturdyBuffer indirect_buffer,
                                                                                   uint64_t offset);

/// Ends the compute pass. `pass`'s token is invalid after this call, whether it succeeds or
/// fails. The parent command encoder may be used again afterward.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_compute_pass_end(SturdyComputePassEncoder pass);

/// Handle to a timeline semaphore: a GPU-to-GPU (and GPU-to-host, via
/// `sturdy_rhi_wait_semaphore`) synchronization primitive that counts up through a sequence of
/// `u64` values rather than toggling once like a fence. Reach for this to order work across two
/// queues (e.g. an upload on the transfer queue that a graphics-queue submission must wait on);
/// use `SturdyFence` instead for the common "wait for this one submission to finish on the host"
/// case. See the "RHI resources" section header for its lifetime rules.
typedef struct SturdySemaphore {
    uint64_t id;
} SturdySemaphore;

/// Describes a semaphore to create.
typedef struct SturdySemaphoreDesc {
    /// Set to `sizeof(SturdySemaphoreDesc)` by the caller.
    uint32_t struct_size;
    uint32_t reserved;
    uint64_t initial_value;
    /// Optional debug label, copied at creation time. May be null.
    const char *label;
} SturdySemaphoreDesc;

/// Creates a semaphore on the engine's active device.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_create_semaphore(SturdyEngine engine,
                                                                     const SturdySemaphoreDesc *desc,
                                                                     SturdySemaphore *out_semaphore);

/// Destroys a semaphore created by `sturdy_rhi_create_semaphore`. A null/zero handle is a no-op.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_destroy_semaphore(SturdyEngine engine, SturdySemaphore semaphore);

/// Reads the semaphore's current counter value.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_semaphore_value(SturdyEngine engine, SturdySemaphore semaphore,
                                                                    uint64_t *out_value);

/// Blocks the calling host thread until `semaphore`'s counter reaches `value`.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_wait_semaphore(SturdyEngine engine, SturdySemaphore semaphore,
                                                                   uint64_t value, uint64_t timeout_ns);

/// Advances `semaphore`'s counter to `value` from the host. Rarely needed directly — a submission
/// with a signal entry (see `sturdy_rhi_submit`) is the usual way a semaphore advances.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_signal_semaphore(SturdyEngine engine, SturdySemaphore semaphore,
                                                                     uint64_t value);

/// One semaphore a submission waits on before its work begins.
typedef struct SturdySemaphoreWait {
    SturdySemaphore semaphore;
    uint64_t value;
    /// Pipeline stages of this submission that must wait; other stages may start immediately.
    /// Bitwise OR of `STURDY_PIPELINE_STAGE_*`.
    SturdyPipelineStage stages;
} SturdySemaphoreWait;

/// One semaphore a submission signals once its work completes.
typedef struct SturdySemaphoreSignal {
    SturdySemaphore semaphore;
    uint64_t value;
    /// Pipeline stages of this submission that must complete before signaling. Bitwise OR of
    /// `STURDY_PIPELINE_STAGE_*`.
    SturdyPipelineStage stages;
} SturdySemaphoreSignal;

/// Kind of work a query set records.
typedef enum SturdyQueryType {
    STURDY_QUERY_TYPE_OCCLUSION = 0,
    STURDY_QUERY_TYPE_TIMESTAMP = 1,
    STURDY_QUERY_TYPE_PIPELINE_STATISTICS = 2,
    STURDY_QUERY_TYPE_FORCE_U32 = 0x7fffffff
} SturdyQueryType;

/// Bitwise-OR'd pipeline-statistic counters. Only meaningful for
/// `STURDY_QUERY_TYPE_PIPELINE_STATISTICS`.
typedef uint32_t SturdyPipelineStatistic;
#define STURDY_PIPELINE_STATISTIC_NONE ((SturdyPipelineStatistic)0)
#define STURDY_PIPELINE_STATISTIC_INPUT_ASSEMBLY_VERTICES ((SturdyPipelineStatistic)(1u << 0))
#define STURDY_PIPELINE_STATISTIC_INPUT_ASSEMBLY_PRIMITIVES ((SturdyPipelineStatistic)(1u << 1))
#define STURDY_PIPELINE_STATISTIC_VERTEX_SHADER_INVOCATIONS ((SturdyPipelineStatistic)(1u << 2))
#define STURDY_PIPELINE_STATISTIC_GEOMETRY_SHADER_INVOCATIONS ((SturdyPipelineStatistic)(1u << 3))
#define STURDY_PIPELINE_STATISTIC_GEOMETRY_SHADER_PRIMITIVES ((SturdyPipelineStatistic)(1u << 4))
#define STURDY_PIPELINE_STATISTIC_CLIPPING_INVOCATIONS ((SturdyPipelineStatistic)(1u << 5))
#define STURDY_PIPELINE_STATISTIC_CLIPPING_PRIMITIVES ((SturdyPipelineStatistic)(1u << 6))
#define STURDY_PIPELINE_STATISTIC_FRAGMENT_SHADER_INVOCATIONS ((SturdyPipelineStatistic)(1u << 7))
#define STURDY_PIPELINE_STATISTIC_TESS_CONTROL_SHADER_PATCHES ((SturdyPipelineStatistic)(1u << 8))
#define STURDY_PIPELINE_STATISTIC_TESS_EVALUATION_SHADER_INVOCATIONS ((SturdyPipelineStatistic)(1u << 9))
#define STURDY_PIPELINE_STATISTIC_COMPUTE_SHADER_INVOCATIONS ((SturdyPipelineStatistic)(1u << 10))

/// Bitwise-OR'd flags controlling how `sturdy_rhi_get_query_set_results` reads results back.
typedef uint32_t SturdyQueryResultFlags;
#define STURDY_QUERY_RESULT_FLAGS_NONE ((SturdyQueryResultFlags)0)
/// Each result is a 64-bit value rather than 32-bit.
#define STURDY_QUERY_RESULT_FLAGS_RESULT_64_BIT ((SturdyQueryResultFlags)(1u << 0))
/// Block until every requested query is available rather than returning partial/stale data.
#define STURDY_QUERY_RESULT_FLAGS_WAIT ((SturdyQueryResultFlags)(1u << 1))
/// Append one extra value per query reporting whether it was available.
#define STURDY_QUERY_RESULT_FLAGS_WITH_AVAILABILITY ((SturdyQueryResultFlags)(1u << 2))
/// Accept whatever subset of queries is currently available instead of failing outright.
#define STURDY_QUERY_RESULT_FLAGS_PARTIAL ((SturdyQueryResultFlags)(1u << 3))

/// Handle to a query set. See the "RHI resources" section header for its lifetime rules.
typedef struct SturdyQuerySet {
    uint64_t id;
} SturdyQuerySet;

/// Describes a query set to create.
typedef struct SturdyQuerySetDesc {
    /// Set to `sizeof(SturdyQuerySetDesc)` by the caller.
    uint32_t struct_size;
    SturdyQueryType type;
    uint32_t count;
    /// Only meaningful for `STURDY_QUERY_TYPE_PIPELINE_STATISTICS`: bitwise OR of
    /// `STURDY_PIPELINE_STATISTIC_*`.
    SturdyPipelineStatistic statistics;
    /// Optional debug label, copied at creation time. May be null.
    const char *label;
} SturdyQuerySetDesc;

/// Creates a query set on the engine's active device.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_create_query_set(SturdyEngine engine,
                                                                     const SturdyQuerySetDesc *desc,
                                                                     SturdyQuerySet *out_query_set);

/// Destroys a query set created by `sturdy_rhi_create_query_set`. A null/zero handle is a no-op.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_destroy_query_set(SturdyEngine engine, SturdyQuerySet query_set);

/// Reads back `count` results starting at `first`, into `dst` (which must be at least
/// `count * stride` bytes). Blocks the host if `STURDY_QUERY_RESULT_FLAGS_WAIT` is set;
/// otherwise a query whose result is not yet available reads as undefined unless
/// `STURDY_QUERY_RESULT_FLAGS_PARTIAL` is also set.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_get_query_set_results(
    SturdyEngine engine, SturdyQuerySet query_set, uint32_t first, uint32_t count, void *dst, size_t dst_size,
    uint64_t stride, SturdyQueryResultFlags flags);

/// Resets `count` queries starting at `first` to the unavailable state, outside any command
/// encoder. Every query must be reset (via this or
/// `sturdy_rhi_command_encoder_reset_query_set`) before its first use.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_reset_query_set(SturdyEngine engine, SturdyQuerySet query_set,
                                                                    uint32_t first, uint32_t count);

/// Resets `count` queries starting at `first` to the unavailable state, recorded into the command
/// encoder.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_command_encoder_reset_query_set(SturdyCommandEncoder encoder,
                                                                                    SturdyQuerySet query_set,
                                                                                    uint32_t first, uint32_t count);

/// Writes a GPU timestamp for `query_set[index]` once every command before this point in the
/// encoder has reached `stage`. Only valid for a `STURDY_QUERY_TYPE_TIMESTAMP` query set.
///
/// @param stage A single `STURDY_PIPELINE_STAGE_*` value (not a combination) naming the point in
///        the pipeline to timestamp.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_command_encoder_write_timestamp(
    SturdyCommandEncoder encoder, SturdyPipelineStage stage, SturdyQuerySet query_set, uint32_t index);

/// Begins a pipeline-statistics query at `query_set[index]`, ended by
/// `sturdy_rhi_command_encoder_end_pipeline_statistics_query`. Only valid for a
/// `STURDY_QUERY_TYPE_PIPELINE_STATISTICS` query set.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_command_encoder_begin_pipeline_statistics_query(
    SturdyCommandEncoder encoder, SturdyQuerySet query_set, uint32_t index);

/// Ends the most recently begun pipeline-statistics query on this encoder.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_command_encoder_end_pipeline_statistics_query(
    SturdyCommandEncoder encoder);

/// Copies `count` query results starting at `first` from `query_set` into `dst` at `dst_offset`,
/// entirely on the GPU. Prefer this over `sturdy_rhi_get_query_set_results` when the results feed
/// a later GPU pass rather than the host (e.g. GPU-driven culling statistics).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_command_encoder_resolve_query_set(
    SturdyCommandEncoder encoder, SturdyQuerySet query_set, uint32_t first, uint32_t count, SturdyBuffer dst,
    uint64_t dst_offset, uint64_t stride, SturdyQueryResultFlags flags);

/// Begins an occlusion query at `query_set[index]`, ended by
/// `sturdy_rhi_render_pass_end_occlusion_query`. Only valid for a `STURDY_QUERY_TYPE_OCCLUSION`
/// query set.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_render_pass_begin_occlusion_query(SturdyRenderPassEncoder pass,
                                                                                      SturdyQuerySet query_set,
                                                                                      uint32_t index);

/// Ends the most recently begun occlusion query on this render pass.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_render_pass_end_occlusion_query(SturdyRenderPassEncoder pass);

/// Pass to `sturdy_rhi_wait_fences`' `timeout_ns` to block with no timeout.
#define STURDY_WAIT_FOREVER (~(uint64_t)0)

/// Handle to a fence: a GPU-to-host synchronization primitive signaled when a submission
/// completes. See the "RHI resources" section header for its lifetime rules.
typedef struct SturdyFence {
    uint64_t id;
} SturdyFence;

/// Describes a fence to create.
typedef struct SturdyFenceDesc {
    /// Set to `sizeof(SturdyFenceDesc)` by the caller.
    uint32_t struct_size;
    /// Whether the fence starts already signaled.
    SturdyBool signaled;
    uint8_t reserved[3];
    /// Optional debug label, copied at creation time. May be null.
    const char *label;
} SturdyFenceDesc;

/// Creates a fence on the engine's active device.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_create_fence(SturdyEngine engine, const SturdyFenceDesc *desc,
                                                                 SturdyFence *out_fence);

/// Destroys a fence created by `sturdy_rhi_create_fence`. A null/zero handle is a no-op.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_destroy_fence(SturdyEngine engine, SturdyFence fence);

/// Waits for one or more fences to become signaled — the correct way to know a specific
/// submission has finished. Prefer this over `sturdy_rhi_wait_idle`, which is a device-wide
/// barrier and unsafe to interleave with any other GPU work in flight, including the engine's own.
///
/// @param wait_all `STURDY_TRUE` to wait for every fence; `STURDY_FALSE` to return once any one is
///        signaled.
/// @param timeout_ns Maximum time to wait, in nanoseconds. `STURDY_WAIT_FOREVER` for no timeout.
/// @param out_signaled Receives whether the wait condition was met (`STURDY_FALSE` on timeout).
///        May be null.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_wait_fences(SturdyEngine engine, uint32_t fence_count,
                                                                const SturdyFence *fences, SturdyBool wait_all,
                                                                uint64_t timeout_ns, SturdyBool *out_signaled);

/// Resets one or more fences to unsignaled.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_reset_fences(SturdyEngine engine, uint32_t fence_count,
                                                                 const SturdyFence *fences);

/// Submits finished command buffers to a device queue for execution.
///
/// @param wait_count/waits Semaphores this submission's work waits on before starting. May be
///        0/null.
/// @param signal_count/signals Semaphores this submission signals once its work completes. May
///        be 0/null.
/// @param fence Optional; the zero handle submits with no fence. When supplied, it becomes
///        signaled once this submission's work completes — wait on it with
///        `sturdy_rhi_wait_fences` rather than `sturdy_rhi_wait_idle` to know when it is safe to
///        reuse or destroy the submitted command buffers. This is the one-shot GPU-work pattern:
///        create a fence, submit with it, wait on it, destroy the fence and command buffer.
/// @param one_shot Hints that these command buffers will not be resubmitted, letting the backend
///        release their recording resources as soon as this submission completes.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_submit(
    SturdyEngine engine, SturdyQueueClass queue_class, uint32_t queue_lane_index, uint32_t command_buffer_count,
    const SturdyCommandBuffer *command_buffers, uint32_t wait_count, const SturdySemaphoreWait *waits,
    uint32_t signal_count, const SturdySemaphoreSignal *signals, SturdyFence fence, SturdyBool one_shot);

/// Blocks until every queue on the active device has finished all submitted work. Expensive, and
/// unsafe to call while any other GPU work — including the engine's own internal one-shot
/// uploads — may still be in flight on this device. Intended for shutdown/resource-teardown
/// synchronization; wait on a specific submission with `sturdy_rhi_wait_fences` instead.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_wait_idle(SturdyEngine engine);

// ---------------------------------------------------------------------------------------------
// Presentation and HDR
// ---------------------------------------------------------------------------------------------
//
// Live control over a surface's swapchain policy: vsync/VRR/latency, transparent composition,
// image count, and real display HDR (distinct from `SturdyToneMappingSettings`'s
// `hdr_paper_white_nits`/`hdr_peak_nits`, which only shape the tone-mapping curve and never touch
// the swapchain's color space). A change here is queued the same way as a window request — it is
// picked up the next time that surface renders, not applied synchronously.

/// How the engine should schedule presentation relative to the display's refresh cycle, once
/// vsync/VRR/latency are taken into account. Matches `RHI::PresentStrategy`.
typedef enum SturdyPresentStrategy {
    STURDY_PRESENT_STRATEGY_UNSYNCHRONIZED = 0,
    STURDY_PRESENT_STRATEGY_TEAR_FREE_ORDERED,
    STURDY_PRESENT_STRATEGY_TEAR_FREE_LATEST,
    STURDY_PRESENT_STRATEGY_ADAPTIVE_TEARING,
    STURDY_PRESENT_STRATEGY_TEAR_FREE_LATEST_READY,
    STURDY_PRESENT_STRATEGY_VARIABLE_REFRESH,
    STURDY_PRESENT_STRATEGY_FORCE_U32 = 0x7fffffff
} SturdyPresentStrategy;

/// Concrete swapchain present mode a `SturdyPresentStrategy` resolved to on this backend. Matches
/// `RHI::PresentMode`.
typedef enum SturdyPresentMode {
    STURDY_PRESENT_MODE_FIFO = 0,
    STURDY_PRESENT_MODE_FIFO_RELAXED,
    STURDY_PRESENT_MODE_MAILBOX,
    STURDY_PRESENT_MODE_IMMEDIATE,
    STURDY_PRESENT_MODE_FIFO_LATEST_READY,
    STURDY_PRESENT_MODE_FORCE_U32 = 0x7fffffff
} SturdyPresentMode;

/// How the swapchain's alpha channel composites with what is behind the window. Matches
/// `RHI::CompositeAlphaMode`.
typedef enum SturdyCompositeAlphaMode {
    STURDY_COMPOSITE_ALPHA_MODE_AUTO = 0,
    STURDY_COMPOSITE_ALPHA_MODE_OPAQUE,
    STURDY_COMPOSITE_ALPHA_MODE_PREMULTIPLIED,
    STURDY_COMPOSITE_ALPHA_MODE_POST_MULTIPLIED,
    STURDY_COMPOSITE_ALPHA_MODE_INHERIT,
    STURDY_COMPOSITE_ALPHA_MODE_FORCE_U32 = 0x7fffffff
} SturdyCompositeAlphaMode;

/// Swapchain color space, including real display HDR transfer functions. Matches `RHI::ColorSpace`.
/// `STURDY_COLOR_SPACE_DOLBY_VISION` is declared for completeness but not implemented by either
/// backend yet; requesting it will not succeed.
typedef enum SturdyColorSpace {
    STURDY_COLOR_SPACE_SRGB_NONLINEAR = 0,
    STURDY_COLOR_SPACE_HDR10_ST2084,
    STURDY_COLOR_SPACE_SCRGB_LINEAR,
    STURDY_COLOR_SPACE_HDR10_HLG,
    STURDY_COLOR_SPACE_DOLBY_VISION,
    STURDY_COLOR_SPACE_ADOBE_RGB_LINEAR,
    STURDY_COLOR_SPACE_ADOBE_RGB_NONLINEAR,
    STURDY_COLOR_SPACE_DISPLAY_P3_LINEAR,
    STURDY_COLOR_SPACE_DISPLAY_P3_NONLINEAR,
    STURDY_COLOR_SPACE_BT2020_LINEAR,
    STURDY_COLOR_SPACE_FORCE_U32 = 0x7fffffff
} SturdyColorSpace;

/// Variable refresh rate policy. Matches `Core::VariableRefreshMode`.
typedef enum SturdyVariableRefreshMode {
    STURDY_VARIABLE_REFRESH_MODE_DISABLED = 0,
    STURDY_VARIABLE_REFRESH_MODE_AUTOMATIC,
    STURDY_VARIABLE_REFRESH_MODE_PREFERRED,
    STURDY_VARIABLE_REFRESH_MODE_FORCE_U32 = 0x7fffffff
} SturdyVariableRefreshMode;

/// Presentation latency policy. Matches `Core::LatencyMode`.
typedef enum SturdyLatencyMode {
    STURDY_LATENCY_MODE_NORMAL = 0,
    STURDY_LATENCY_MODE_LOW,
    STURDY_LATENCY_MODE_ULTRA,
    STURDY_LATENCY_MODE_FORCE_U32 = 0x7fffffff
} SturdyLatencyMode;

/// Overall presentation tuning goal. Matches `Core::PresentationPreference`.
typedef enum SturdyPresentationPreference {
    STURDY_PRESENTATION_PREFERENCE_AUTOMATIC = 0,
    STURDY_PRESENTATION_PREFERENCE_LOWEST_LATENCY,
    STURDY_PRESENTATION_PREFERENCE_SMOOTHEST,
    STURDY_PRESENTATION_PREFERENCE_POWER_EFFICIENT,
    STURDY_PRESENTATION_PREFERENCE_FORCE_U32 = 0x7fffffff
} SturdyPresentationPreference;

/// Real display HDR transfer function/color-space combination to present in, when
/// `SturdyPresentationSettings::hdr_enabled` is set. Matches `Core::HdrColorSpaceMode`.
typedef enum SturdyHdrColorSpaceMode {
    STURDY_HDR_COLOR_SPACE_MODE_HDR10_ST2084 = 0,
    STURDY_HDR_COLOR_SPACE_MODE_SCRGB_LINEAR,
    STURDY_HDR_COLOR_SPACE_MODE_HDR10_HLG,
    STURDY_HDR_COLOR_SPACE_MODE_DOLBY_VISION,
    STURDY_HDR_COLOR_SPACE_MODE_FORCE_U32 = 0x7fffffff
} SturdyHdrColorSpaceMode;

/// A display's reported HDR transfer function. Matches `RHI::HdrTransferFunction`.
typedef enum SturdyHdrTransferFunction {
    STURDY_HDR_TRANSFER_FUNCTION_UNKNOWN = 0,
    STURDY_HDR_TRANSFER_FUNCTION_SDR,
    STURDY_HDR_TRANSFER_FUNCTION_PQ_ST2084,
    STURDY_HDR_TRANSFER_FUNCTION_HLG,
    STURDY_HDR_TRANSFER_FUNCTION_LINEAR_EXTENDED,
    STURDY_HDR_TRANSFER_FUNCTION_FORCE_U32 = 0x7fffffff
} SturdyHdrTransferFunction;

/// A display's reported color gamut. Matches `RHI::HdrColorGamut`.
typedef enum SturdyHdrColorGamut {
    STURDY_HDR_COLOR_GAMUT_UNKNOWN = 0,
    STURDY_HDR_COLOR_GAMUT_REC709,
    STURDY_HDR_COLOR_GAMUT_DISPLAY_P3,
    STURDY_HDR_COLOR_GAMUT_REC2020,
    STURDY_HDR_COLOR_GAMUT_FORCE_U32 = 0x7fffffff
} SturdyHdrColorGamut;

/// Where reported HDR display metadata came from. Matches `RHI::HdrMetadataSource`.
typedef enum SturdyHdrMetadataSource {
    STURDY_HDR_METADATA_SOURCE_UNKNOWN = 0,
    STURDY_HDR_METADATA_SOURCE_GRAPHICS_API,
    STURDY_HDR_METADATA_SOURCE_OPERATING_SYSTEM,
    STURDY_HDR_METADATA_SOURCE_WINDOW_SYSTEM,
    STURDY_HDR_METADATA_SOURCE_EDID,
    STURDY_HDR_METADATA_SOURCE_USER_CALIBRATION,
    STURDY_HDR_METADATA_SOURCE_ENGINE_DEFAULT,
    STURDY_HDR_METADATA_SOURCE_FORCE_U32 = 0x7fffffff
} SturdyHdrMetadataSource;

/// How much to trust reported HDR display metadata. Matches `RHI::HdrMetadataConfidence`.
typedef enum SturdyHdrMetadataConfidence {
    STURDY_HDR_METADATA_CONFIDENCE_UNKNOWN = 0,
    STURDY_HDR_METADATA_CONFIDENCE_ESTIMATED,
    STURDY_HDR_METADATA_CONFIDENCE_REPORTED,
    STURDY_HDR_METADATA_CONFIDENCE_CALIBRATED,
    STURDY_HDR_METADATA_CONFIDENCE_MEASURED,
    STURDY_HDR_METADATA_CONFIDENCE_FORCE_U32 = 0x7fffffff
} SturdyHdrMetadataConfidence;

/// Outcome of a platform-level display/HDR query, distinct from `SturdyResult`: the call itself
/// succeeded (a device and surface exist), but the platform may still have nothing useful to
/// report. Matches `RHI::PlatformQueryStatus`.
typedef enum SturdyPlatformQueryStatus {
    STURDY_PLATFORM_QUERY_STATUS_OK = 0,
    STURDY_PLATFORM_QUERY_STATUS_UNSUPPORTED,
    STURDY_PLATFORM_QUERY_STATUS_NOT_AVAILABLE,
    STURDY_PLATFORM_QUERY_STATUS_INVALID_ARGUMENT,
    STURDY_PLATFORM_QUERY_STATUS_PLATFORM_ERROR,
    STURDY_PLATFORM_QUERY_STATUS_FORCE_U32 = 0x7fffffff
} SturdyPlatformQueryStatus;

/// The "FPS Limit" dial: how the render loop caps its own dispatch rate, independent of and
/// composing with whatever the resolved present mode is already doing. Matches
/// `Core::FrameRateLimitMode`.
typedef enum SturdyFrameRateLimitMode {
    /// No engine-imposed cap. Correct with a vsync-blocking present mode (Fifo/FifoLatestReady);
    /// with a non-blocking one (Mailbox/Immediate/FifoRelaxed) this really is uncapped dispatch,
    /// an explicit choice rather than something the engine silently overrides.
    STURDY_FRAME_RATE_LIMIT_MODE_UNLIMITED = 0,
    /// Cap dispatch to `SturdyPresentationSettings::frame_rate_limit_fps`, regardless of present mode.
    STURDY_FRAME_RATE_LIMIT_MODE_CUSTOM,
    /// Cap dispatch to the display's current refresh rate (queried per frame; a window can move between
    /// displays with different rates). Falls back to unlimited if the platform/window can't report one.
    STURDY_FRAME_RATE_LIMIT_MODE_MATCH_DISPLAY_REFRESH,
    STURDY_FRAME_RATE_LIMIT_MODE_FORCE_U32 = 0x7fffffff
} SturdyFrameRateLimitMode;

/// A surface's presentation policy. Mirrors `Core::PresentationSettings` field-for-field.
typedef struct SturdyPresentationSettings {
    /// Set to `sizeof(SturdyPresentationSettings)` by `sturdy_presentation_settings_init`.
    uint32_t struct_size;
    uint32_t reserved;
    SturdyVSync vsync;
    SturdyVariableRefreshMode variable_refresh;
    SturdyLatencyMode latency;
    SturdyPresentationPreference preference;
    /// Enables real display HDR output (not tone-mapping). Fails to take effect if the active
    /// backend/display cannot support it; check `sturdy_surface_presentation_resolution` after the
    /// next frame to see what was actually negotiated.
    SturdyBool hdr_enabled;
    SturdyHdrColorSpaceMode hdr_color_space;
    SturdyBool transparent_composition;
    /// Requested swapchain image count. Zero uses the engine's default.
    uint32_t swapchain_image_count;
    SturdyBool allow_present_from_compute;
    SturdyFrameRateLimitMode frame_rate_limit_mode;
    /// Target frames per second; meaningful only when `frame_rate_limit_mode ==
    /// STURDY_FRAME_RATE_LIMIT_MODE_CUSTOM`. A value `<= 0` behaves the same as
    /// `STURDY_FRAME_RATE_LIMIT_MODE_UNLIMITED`.
    double frame_rate_limit_fps;
    /// Headroom kept below the display's refresh rate while `variable_refresh` is engaged, in fps.
    /// Applied automatically whenever the display's current refresh rate can be queried, on top of
    /// (never loosening) whatever `frame_rate_limit_mode` otherwise picked -- including
    /// `STURDY_FRAME_RATE_LIMIT_MODE_UNLIMITED`, so enabling variable refresh alone is enough to get a
    /// safe cap. Defaults to 3.0 in `sturdy_presentation_settings_init`.
    double variable_refresh_margin_fps;
    /// A separate, usually lower cap applied while the window is not focused, to save power/heat.
    /// `<= 0` disables this. Only ever tightens an existing cap, never loosens one.
    double unfocused_frame_rate_limit_fps;
    /// On a fixed-refresh display, round a frame-rate limit below the refresh rate down to the nearest
    /// `refresh / n` so every frame is on screen for the same number of refreshes (144 Hz with a 60 fps
    /// limit -> 48 fps). Ignored under variable refresh. Defaults to true.
    SturdyBool snap_frame_rate_limit_to_refresh;
} SturdyPresentationSettings;

/// Fills `settings` with `struct_size` and the engine's defaults (vsync on, no HDR, opaque
/// composition, automatic image count).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_presentation_settings_init(SturdyPresentationSettings *settings);

/// Requests a change to `surface`'s presentation policy. Queued like a window request: applied the
/// next time `surface` renders, not synchronously.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_surface_set_presentation_settings(
    SturdyEngine engine,
    SturdySurface surface,
    const SturdyPresentationSettings *settings);

/// Reads `surface`'s current presentation policy: the last value
/// `sturdy_surface_set_presentation_settings` accepted, or the app-wide default if never
/// overridden.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_surface_presentation_settings(
    SturdyEngine engine,
    SturdySurface surface,
    SturdyPresentationSettings *out_settings);

/// What a `SturdyPresentationSettings` request actually resolved to on the active backend and
/// display, including whether the requested strategy, composite alpha, or full-screen-exclusive
/// state degraded to something else. Mirrors `RHI::PresentationResolution` field-for-field.
typedef struct SturdyPresentationResolution {
    uint32_t struct_size;
    uint32_t reserved;
    SturdyPresentStrategy strategy;
    SturdyPresentMode effective_mode;
    SturdyBool degraded;
    SturdyBool present_queue_is_compute;
    SturdyCompositeAlphaMode effective_composite_alpha;
    SturdyBool composite_alpha_degraded;
    SturdyBool via_composition_present;
    SturdyBool supports_completion_fence;
    SturdyBool full_screen_exclusive_active;
    SturdyFormat effective_format;
    SturdyColorSpace effective_color_space;
} SturdyPresentationResolution;

/// Reads what `surface`'s presentation policy actually resolved to.
///
/// @return `STURDY_ERROR_NOT_AVAILABLE` when `surface` has not rendered a frame yet (no swapchain
///         exists to report on).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_surface_presentation_resolution(
    SturdyEngine engine,
    SturdySurface surface,
    SturdyPresentationResolution *out_resolution);

/// A 1931 CIE xy chromaticity coordinate.
typedef struct SturdyChromaticity {
    float x;
    float y;
} SturdyChromaticity;

/// Real HDR display metadata (EDID-reported primaries/white point/luminance range, or a platform
/// fallback), as opposed to `SturdyToneMappingSettings`'s software tone-curve parameters.
typedef struct SturdyHdrDisplayMetadata {
    uint32_t struct_size;
    uint32_t reserved;
    SturdyChromaticity red_primary;
    SturdyChromaticity green_primary;
    SturdyChromaticity blue_primary;
    SturdyChromaticity white_point;
    float min_luminance_nits;
    float max_luminance_nits;
    float max_full_frame_luminance_nits;
    SturdyHdrMetadataSource source;
    SturdyHdrMetadataConfidence confidence;
} SturdyHdrDisplayMetadata;

/// One transfer-function/gamut combination a display can present in.
typedef struct SturdyHdrPresentationMode {
    SturdyHdrTransferFunction transfer;
    SturdyHdrColorGamut gamut;
    /// Whether the OS-level HDR toggle must be on for this mode to work, independent of what the
    /// application requests.
    SturdyBool requires_os_hdr_mode;
} SturdyHdrPresentationMode;

/// Real display HDR capabilities for a surface, as reported by the platform. Mirrors
/// `RHI::SurfaceHdrCapabilities` plus the outer query's `status`; diagnostic message text is not
/// surfaced here.
typedef struct SturdyHdrCapabilities {
    uint32_t struct_size;
    /// `STURDY_PLATFORM_QUERY_STATUS_OK` when the platform answered normally. A non-OK status
    /// means the rest of this struct (aside from `status` itself) is default-initialized, not
    /// meaningful.
    SturdyPlatformQueryStatus status;
    SturdyBool hdr_supported;
    SturdyBool hdr_enabled_by_os;
    SturdyBool hdr_metadata_output_supported;
    float sdr_white_nits;
    float edr_headroom;
    float max_edr_headroom;
    SturdyBool has_display_metadata;
    SturdyHdrDisplayMetadata display_metadata;
} SturdyHdrCapabilities;

/// Queries `surface`'s real HDR display capabilities and supported presentation modes.
///
/// @param out_capabilities Receives the capability summary. Must not be null.
/// @param out_modes Receives up to `modes_capacity` supported transfer-function/gamut
///        combinations. May be null if `modes_capacity` is 0.
/// @param out_mode_count Receives the number of modes the display actually supports, which may
///        exceed `modes_capacity`. May be null.
///
/// @return `STURDY_ERROR_NOT_AVAILABLE` when `surface` has not rendered a frame yet (no RHI
///         surface exists to query). A supported-but-empty answer is not an ABI error — see
///         `SturdyHdrCapabilities::status` for that.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_surface_query_hdr_capabilities(
    SturdyEngine engine,
    SturdySurface surface,
    SturdyHdrCapabilities *out_capabilities,
    SturdyHdrPresentationMode *out_modes,
    uint32_t modes_capacity,
    uint32_t *out_mode_count);

/// Updates HDR10 static content light level metadata (MaxCLL/MaxFALL) on `surface`'s live
/// swapchain, without recreating it.
///
/// @return `STURDY_ERROR_NOT_AVAILABLE` when `surface` has no live swapchain yet, or when the
///         active backend/driver cannot update this metadata live (e.g. Vulkan without
///         `VK_EXT_hdr_metadata`).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_surface_update_hdr_content_light_level(
    SturdyEngine engine,
    SturdySurface surface,
    float max_content_light_level_nits,
    float max_frame_average_light_level_nits);

// ---------------------------------------------------------------------------------------------
// Ray tracing
// ---------------------------------------------------------------------------------------------
//
// Acceleration structures, ray tracing pipelines, shader binding tables, and `trace_rays`.
// Opacity micromaps are declared here too, but D3D12 does not implement them
// (`create_opacity_micromap`/`opacity_micromap_build_sizes`/`sturdy_rhi_command_encoder_
// build_opacity_micromaps` report `STURDY_ERROR_NOT_AVAILABLE` there) — Vulkan implements the
// full surface via `VK_EXT_opacity_micromap`. Check `STURDY_FEATURE`-style support first with
// `sturdy_rhi_feature_index("opacity micromaps", ...)`/`sturdy_rhi_feature_enabled` if targeting
// both backends.
//
// Acceleration structures, ray tracing pipelines, and opacity micromaps are plain resource
// handles like `SturdyBuffer` — informational identifiers the device owns and validates until
// the matching `sturdy_rhi_destroy_*` call, not scope-bound tokens.

/// Ray tracing stages, added to `SturdyShaderStage`'s bitmask. Bit positions match
/// `RHI::ShaderStage`.
#define STURDY_SHADER_STAGE_RAY_GENERATION ((SturdyShaderStage)(1u << 8))
#define STURDY_SHADER_STAGE_ANY_HIT ((SturdyShaderStage)(1u << 9))
#define STURDY_SHADER_STAGE_CLOSEST_HIT ((SturdyShaderStage)(1u << 10))
#define STURDY_SHADER_STAGE_MISS ((SturdyShaderStage)(1u << 11))
#define STURDY_SHADER_STAGE_INTERSECTION ((SturdyShaderStage)(1u << 12))
#define STURDY_SHADER_STAGE_CALLABLE ((SturdyShaderStage)(1u << 13))

/// Whether an acceleration structure holds geometry (bottom-level) or instances of bottom-level
/// structures (top-level). Matches `RHI::AccelerationStructureType`.
typedef enum SturdyAccelerationStructureType {
    STURDY_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL = 0,
    STURDY_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL = 1,
    STURDY_ACCELERATION_STRUCTURE_TYPE_FORCE_U32 = 0x7fffffff
} SturdyAccelerationStructureType;

/// Bitwise-OR'd acceleration structure build flags. Matches `RHI::AccelerationStructureBuildFlags`.
typedef uint32_t SturdyAccelerationStructureBuildFlags;
#define STURDY_ACCELERATION_STRUCTURE_BUILD_FLAGS_NONE ((SturdyAccelerationStructureBuildFlags)0)
#define STURDY_ACCELERATION_STRUCTURE_BUILD_FLAGS_ALLOW_UPDATE ((SturdyAccelerationStructureBuildFlags)(1u << 0))
#define STURDY_ACCELERATION_STRUCTURE_BUILD_FLAGS_ALLOW_COMPACTION ((SturdyAccelerationStructureBuildFlags)(1u << 1))
#define STURDY_ACCELERATION_STRUCTURE_BUILD_FLAGS_PREFER_FAST_TRACE ((SturdyAccelerationStructureBuildFlags)(1u << 2))
#define STURDY_ACCELERATION_STRUCTURE_BUILD_FLAGS_PREFER_FAST_BUILD ((SturdyAccelerationStructureBuildFlags)(1u << 3))
#define STURDY_ACCELERATION_STRUCTURE_BUILD_FLAGS_MINIMIZE_MEMORY ((SturdyAccelerationStructureBuildFlags)(1u << 4))

/// Bitwise-OR'd per-geometry flags. Matches `RHI::AccelerationStructureGeometryFlags`.
typedef uint32_t SturdyAccelerationStructureGeometryFlags;
#define STURDY_ACCELERATION_STRUCTURE_GEOMETRY_FLAGS_NONE ((SturdyAccelerationStructureGeometryFlags)0)
#define STURDY_ACCELERATION_STRUCTURE_GEOMETRY_FLAGS_OPAQUE ((SturdyAccelerationStructureGeometryFlags)(1u << 0))
#define STURDY_ACCELERATION_STRUCTURE_GEOMETRY_FLAGS_NO_DUPLICATE_ANY_HIT_INVOCATION \
    ((SturdyAccelerationStructureGeometryFlags)(1u << 1))

/// Which member of `SturdyAccelerationStructureGeometryDesc` is meaningful. Matches
/// `RHI::AccelerationStructureGeometryType`.
typedef enum SturdyAccelerationStructureGeometryType {
    STURDY_ACCELERATION_STRUCTURE_GEOMETRY_TYPE_TRIANGLES = 0,
    STURDY_ACCELERATION_STRUCTURE_GEOMETRY_TYPE_AABBS = 1,
    STURDY_ACCELERATION_STRUCTURE_GEOMETRY_TYPE_INSTANCES = 2,
    STURDY_ACCELERATION_STRUCTURE_GEOMETRY_TYPE_FORCE_U32 = 0x7fffffff
} SturdyAccelerationStructureGeometryType;

/// Matches `RHI::AccelerationStructureCopyMode`.
typedef enum SturdyAccelerationStructureCopyMode {
    STURDY_ACCELERATION_STRUCTURE_COPY_MODE_CLONE = 0,
    STURDY_ACCELERATION_STRUCTURE_COPY_MODE_COMPACT = 1,
    STURDY_ACCELERATION_STRUCTURE_COPY_MODE_SERIALIZE = 2,
    STURDY_ACCELERATION_STRUCTURE_COPY_MODE_DESERIALIZE = 3,
    STURDY_ACCELERATION_STRUCTURE_COPY_MODE_FORCE_U32 = 0x7fffffff
} SturdyAccelerationStructureCopyMode;

/// Matches `RHI::RayTracingShaderGroupType`.
typedef enum SturdyRayTracingShaderGroupType {
    STURDY_RAY_TRACING_SHADER_GROUP_TYPE_GENERAL = 0,
    STURDY_RAY_TRACING_SHADER_GROUP_TYPE_TRIANGLES_HIT_GROUP = 1,
    STURDY_RAY_TRACING_SHADER_GROUP_TYPE_PROCEDURAL_HIT_GROUP = 2,
    STURDY_RAY_TRACING_SHADER_GROUP_TYPE_FORCE_U32 = 0x7fffffff
} SturdyRayTracingShaderGroupType;

/// Matches `RHI::OpacityMicromapFormat`.
typedef enum SturdyOpacityMicromapFormat {
    STURDY_OPACITY_MICROMAP_FORMAT_TWO_STATE = 0,
    STURDY_OPACITY_MICROMAP_FORMAT_FOUR_STATE = 1,
    STURDY_OPACITY_MICROMAP_FORMAT_FORCE_U32 = 0x7fffffff
} SturdyOpacityMicromapFormat;

/// Handle to an acceleration structure. See the "Ray tracing" section header for its lifetime
/// rules.
typedef struct SturdyAccelerationStructure {
    uint64_t id;
} SturdyAccelerationStructure;

/// Handle to an opacity micromap. Not supported on D3D12 — see the "Ray tracing" section header.
typedef struct SturdyOpacityMicromap {
    uint64_t id;
} SturdyOpacityMicromap;

/// Handle to a ray tracing pipeline.
typedef struct SturdyRayTracingPipeline {
    uint64_t id;
} SturdyRayTracingPipeline;

/// Describes an acceleration structure to create. `size` must come from
/// `sturdy_rhi_acceleration_structure_build_sizes`.
typedef struct SturdyAccelerationStructureDesc {
    uint32_t struct_size;
    SturdyAccelerationStructureType type;
    uint64_t size;
    /// Optional debug label, copied at creation time. May be null.
    const char *label;
} SturdyAccelerationStructureDesc;

STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_acceleration_structure_desc_init(
    SturdyAccelerationStructureDesc *desc);

STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_create_acceleration_structure(
    SturdyEngine engine, const SturdyAccelerationStructureDesc *desc,
    SturdyAccelerationStructure *out_structure);

/// Destroys an acceleration structure. A null/zero handle is a no-op.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_destroy_acceleration_structure(
    SturdyEngine engine, SturdyAccelerationStructure structure);

/// Reads the GPU virtual address of `structure`, for writing into
/// `SturdyAccelerationStructureInstance::acceleration_structure_device_address`.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_acceleration_structure_device_address(
    SturdyEngine engine, SturdyAccelerationStructure structure, uint64_t *out_address);

/// Triangle geometry within an acceleration structure build. `opacity_micromap` is a zero handle
/// unless `Feature`-gated opacity micromaps are used (Vulkan only).
typedef struct SturdyAccelerationStructureTrianglesDesc {
    SturdyBuffer vertex_buffer;
    uint64_t vertex_offset;
    SturdyVertexFormat vertex_format;
    uint64_t vertex_stride;
    uint32_t max_vertex;
    SturdyBuffer index_buffer;
    uint64_t index_offset;
    SturdyIndexFormat index_format;
    /// Zero handle means no per-instance transform.
    SturdyBuffer transform_buffer;
    uint64_t transform_offset;
    SturdyOpacityMicromap opacity_micromap;
    SturdyBuffer opacity_micromap_index_buffer;
    uint64_t opacity_micromap_index_offset;
    SturdyIndexFormat opacity_micromap_index_format;
} SturdyAccelerationStructureTrianglesDesc;

/// Procedural (AABB) geometry within an acceleration structure build.
typedef struct SturdyAccelerationStructureAabbsDesc {
    SturdyBuffer buffer;
    uint64_t offset;
    uint64_t stride;
} SturdyAccelerationStructureAabbsDesc;

/// Top-level instance geometry within an acceleration structure build.
typedef struct SturdyAccelerationStructureInstancesDesc {
    /// A buffer of `SturdyAccelerationStructureInstance` records, or of pointers to them if
    /// `array_of_pointers` is set.
    SturdyBuffer buffer;
    uint64_t offset;
    SturdyBool array_of_pointers;
} SturdyAccelerationStructureInstancesDesc;

/// One geometry entry in an acceleration structure build. `type` selects which of
/// `triangles`/`aabbs`/`instances` is meaningful; the other two are ignored. Mirrors
/// `RHI::AccelerationStructureGeometryDesc`, which carries all three as plain members rather than
/// a tagged union.
typedef struct SturdyAccelerationStructureGeometryDesc {
    SturdyAccelerationStructureGeometryType type;
    SturdyAccelerationStructureGeometryFlags flags;
    SturdyAccelerationStructureTrianglesDesc triangles;
    SturdyAccelerationStructureAabbsDesc aabbs;
    SturdyAccelerationStructureInstancesDesc instances;
} SturdyAccelerationStructureGeometryDesc;

/// How many primitives (and at what offsets) each geometry in a build contributes. Index-aligned
/// with the build's `geometries` array.
typedef struct SturdyAccelerationStructureBuildRangeInfo {
    uint32_t primitive_count;
    uint32_t primitive_offset;
    uint32_t first_vertex;
    uint32_t transform_offset;
} SturdyAccelerationStructureBuildRangeInfo;

/// Buffer sizes needed to build an acceleration structure, returned by
/// `sturdy_rhi_acceleration_structure_build_sizes`.
typedef struct SturdyAccelerationStructureBuildSizes {
    /// Pass to `SturdyAccelerationStructureDesc::size`.
    uint64_t acceleration_structure_size;
    /// Scratch buffer size needed for an initial build.
    uint64_t build_scratch_size;
    /// Scratch buffer size needed for an in-place update (only meaningful with
    /// `STURDY_ACCELERATION_STRUCTURE_BUILD_FLAGS_ALLOW_UPDATE`).
    uint64_t update_scratch_size;
} SturdyAccelerationStructureBuildSizes;

/// Describes one acceleration structure build (or update, if `src` is nonzero). `geometries`
/// must match what was passed to `sturdy_rhi_acceleration_structure_build_sizes` when `dst` was
/// sized.
typedef struct SturdyAccelerationStructureBuildDesc {
    SturdyAccelerationStructureType type;
    SturdyAccelerationStructureBuildFlags flags;
    SturdyAccelerationStructure dst;
    /// Zero handle for an initial build; the structure being updated for an in-place update.
    SturdyAccelerationStructure src;
    SturdyBuffer scratch_buffer;
    uint64_t scratch_offset;
    uint32_t geometry_count;
    const SturdyAccelerationStructureGeometryDesc *geometries;
    uint32_t range_count;
    const SturdyAccelerationStructureBuildRangeInfo *ranges;
} SturdyAccelerationStructureBuildDesc;

/// Queries the buffer sizes needed to build the acceleration structure described by `desc`.
/// `desc->dst`/`src` are ignored; only `type`, `flags`, and `geometries` matter for sizing.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_acceleration_structure_build_sizes(
    SturdyEngine engine, const SturdyAccelerationStructureBuildDesc *desc,
    SturdyAccelerationStructureBuildSizes *out_sizes);

/// Builds or updates `build_count` acceleration structures, recorded into the command encoder
/// outside any render/compute pass.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_command_encoder_build_acceleration_structures(
    SturdyCommandEncoder encoder, uint32_t build_count, const SturdyAccelerationStructureBuildDesc *builds);

typedef struct SturdyAccelerationStructureCopyDesc {
    SturdyAccelerationStructure src;
    SturdyAccelerationStructure dst;
    SturdyAccelerationStructureCopyMode mode;
} SturdyAccelerationStructureCopyDesc;

STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_command_encoder_copy_acceleration_structure(
    SturdyCommandEncoder encoder, const SturdyAccelerationStructureCopyDesc *copy);

/// One row of a top-level acceleration structure's instance buffer. Fixed 64-byte layout matching
/// `VkAccelerationStructureInstanceKHR`/`D3D12_RAYTRACING_INSTANCE_DESC` exactly (and
/// `RHI::AccelerationStructureInstance`) — write an array of these directly into a mapped/staged
/// buffer bound as `SturdyAccelerationStructureInstancesDesc::buffer`.
typedef struct SturdyAccelerationStructureInstance {
    /// Row-major 3x4 object-to-world transform (3 rows of 4 floats each).
    float transform[12];
    /// Packed via `sturdy_rhi_pack_instance_custom_index_and_mask`.
    uint32_t custom_index_and_mask;
    /// Packed via `sturdy_rhi_pack_instance_sbt_offset_and_flags`.
    uint32_t shader_binding_table_offset_and_flags;
    /// From `sturdy_rhi_acceleration_structure_device_address` on the referenced bottom-level
    /// structure.
    uint64_t acceleration_structure_device_address;
} SturdyAccelerationStructureInstance;

/// Packs a 24-bit custom index and 8-bit visibility mask into
/// `SturdyAccelerationStructureInstance::custom_index_and_mask`. Pure host-side bit packing —
/// takes no engine handle and cannot fail.
STURDY_ABI uint32_t STURDY_ABI_CALL sturdy_rhi_pack_instance_custom_index_and_mask(
    uint32_t custom_index, uint8_t mask);

/// Packs a 24-bit shader binding table offset and 8-bit instance flags into
/// `SturdyAccelerationStructureInstance::shader_binding_table_offset_and_flags`.
STURDY_ABI uint32_t STURDY_ABI_CALL sturdy_rhi_pack_instance_sbt_offset_and_flags(
    uint32_t sbt_offset, uint8_t flags);

/// One usage count entry within an opacity micromap build. Not supported on D3D12.
typedef struct SturdyOpacityMicromapUsageCount {
    uint32_t count;
    uint32_t subdivision_level;
    SturdyOpacityMicromapFormat format;
} SturdyOpacityMicromapUsageCount;

typedef struct SturdyOpacityMicromapDesc {
    uint32_t struct_size;
    uint32_t usage_count_count;
    const SturdyOpacityMicromapUsageCount *usage_counts;
    /// Optional debug label, copied at creation time. May be null.
    const char *label;
} SturdyOpacityMicromapDesc;

STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_opacity_micromap_desc_init(SturdyOpacityMicromapDesc *desc);

typedef struct SturdyOpacityMicromapBuildSizes {
    /// Pass to `sturdy_rhi_create_opacity_micromap`'s `size` parameter.
    uint64_t micromap_size;
    uint64_t build_scratch_size;
} SturdyOpacityMicromapBuildSizes;

/// @return `STURDY_ERROR_NOT_AVAILABLE` on D3D12.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_opacity_micromap_build_sizes(
    SturdyEngine engine, const SturdyOpacityMicromapDesc *desc, SturdyOpacityMicromapBuildSizes *out_sizes);

/// @return `STURDY_ERROR_NOT_AVAILABLE` on D3D12.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_create_opacity_micromap(
    SturdyEngine engine, const SturdyOpacityMicromapDesc *desc, uint64_t size, SturdyOpacityMicromap *out_micromap);

/// Destroys an opacity micromap. A null/zero handle is a no-op; always safe to call even on
/// D3D12, where it is a no-op regardless of the handle.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_destroy_opacity_micromap(
    SturdyEngine engine, SturdyOpacityMicromap micromap);

typedef struct SturdyOpacityMicromapBuildDesc {
    SturdyOpacityMicromap dst;
    SturdyBuffer scratch_buffer;
    uint64_t scratch_offset;
    SturdyBuffer data_buffer;
    uint64_t data_buffer_offset;
    uint32_t usage_count_count;
    const SturdyOpacityMicromapUsageCount *usage_counts;
} SturdyOpacityMicromapBuildDesc;

/// @return `STURDY_ERROR_NOT_AVAILABLE` on D3D12.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_command_encoder_build_opacity_micromaps(
    SturdyCommandEncoder encoder, uint32_t build_count, const SturdyOpacityMicromapBuildDesc *builds);

/// One shader group within a ray tracing pipeline. `type` selects which entries are meaningful:
/// `general` for a raygen/miss/callable group, `closest_hit`/`any_hit`/`intersection` for a hit
/// group (a triangles hit group leaves `intersection` zeroed).
typedef struct SturdyRayTracingShaderGroupDesc {
    SturdyRayTracingShaderGroupType type;
    SturdyShaderEntry general;
    SturdyShaderEntry closest_hit;
    SturdyShaderEntry any_hit;
    SturdyShaderEntry intersection;
} SturdyRayTracingShaderGroupDesc;

typedef struct SturdyRayTracingPipelineDesc {
    uint32_t struct_size;
    SturdyPipelineLayout layout;
    uint32_t group_count;
    const SturdyRayTracingShaderGroupDesc *groups;
    uint32_t max_ray_recursion_depth;
    /// Optional debug label, copied at creation time. May be null.
    const char *label;
} SturdyRayTracingPipelineDesc;

/// Fills `desc` with `struct_size` and engine defaults (`max_ray_recursion_depth = 1`, no groups).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_ray_tracing_pipeline_desc_init(
    SturdyRayTracingPipelineDesc *desc);

STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_create_ray_tracing_pipeline(
    SturdyEngine engine, const SturdyRayTracingPipelineDesc *desc, SturdyRayTracingPipeline *out_pipeline);

STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_destroy_ray_tracing_pipeline(
    SturdyEngine engine, SturdyRayTracingPipeline pipeline);

/// Reads `group_count` shader group handles starting at `first_group`, into `dst` (which must be
/// at least `group_count * sturdy_rhi_ray_tracing_properties`'s `shader_group_handle_size` bytes).
/// Write these into a shader binding table buffer at `shader_group_base_alignment`-aligned
/// offsets to build `SturdyShaderBindingTableRegion`s for `sturdy_rhi_command_encoder_trace_rays`.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_write_ray_tracing_shader_group_handles(
    SturdyEngine engine, SturdyRayTracingPipeline pipeline, uint32_t first_group, uint32_t group_count,
    void *dst, size_t dst_size);

/// Ray tracing device properties needed to size and align a shader binding table. Mirrors
/// `RHI::RayTracingProperties`.
typedef struct SturdyRayTracingProperties {
    uint32_t struct_size;
    uint32_t max_ray_recursion_depth;
    uint32_t shader_group_handle_size;
    uint32_t shader_group_base_alignment;
    uint32_t max_ray_hit_attribute_size;
    uint32_t max_acceleration_structure_geometry_count;
    uint32_t max_acceleration_structure_instance_count;
    uint64_t min_acceleration_structure_scratch_offset_alignment;
} SturdyRayTracingProperties;

STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_ray_tracing_properties(
    SturdyEngine engine, SturdyRayTracingProperties *out_properties);

/// Binds the ray tracing pipeline used by a subsequent `sturdy_rhi_command_encoder_trace_rays`.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_command_encoder_set_ray_tracing_pipeline(
    SturdyCommandEncoder encoder, SturdyRayTracingPipeline pipeline);

/// One shader binding table region: a byte range in a buffer holding shader group handles written
/// by `sturdy_rhi_write_ray_tracing_shader_group_handles`. `stride` is ignored for `raygen` (a
/// single record); `miss`/`hit`/`callable` are strided tables.
typedef struct SturdyShaderBindingTableRegion {
    SturdyBuffer buffer;
    uint64_t offset;
    uint64_t size;
    uint64_t stride;
} SturdyShaderBindingTableRegion;

typedef struct SturdyTraceRaysDesc {
    SturdyShaderBindingTableRegion raygen;
    SturdyShaderBindingTableRegion miss;
    SturdyShaderBindingTableRegion hit;
    SturdyShaderBindingTableRegion callable;
    uint32_t width;
    uint32_t height;
    uint32_t depth;
} SturdyTraceRaysDesc;

/// Dispatches rays against the pipeline bound by `sturdy_rhi_command_encoder_set_ray_tracing_pipeline`.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_command_encoder_trace_rays(
    SturdyCommandEncoder encoder, const SturdyTraceRaysDesc *desc);

/// Binds a bind group for the ray tracing pipeline set by `sturdy_rhi_command_encoder_set_ray_tracing_pipeline` (an encoder has no compute pass to bind
/// through). Call after setting the pipeline and before `sturdy_rhi_command_encoder_trace_rays`. Backends without ray tracing ignore it.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_command_encoder_set_ray_tracing_bind_group(
    SturdyCommandEncoder encoder, uint32_t index, SturdyBindGroup bind_group, uint32_t dynamic_offset_count, const uint32_t *dynamic_offsets);

/// Sets push constants for the ray tracing pipeline; `stages` are the ray tracing stages that read them.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_command_encoder_set_ray_tracing_push_constants(
    SturdyCommandEncoder encoder, SturdyShaderStage stages, uint32_t offset, const void *data, size_t data_size);

// ---------------------------------------------------------------------------------------------
// Native handles
// ---------------------------------------------------------------------------------------------

/// The engine's raw Vulkan objects.
///
/// Fields are `void *` rather than `VkInstance` and friends so this header stays standalone — it
/// must be includable by a caller that has no Vulkan SDK, and by one that has a different version
/// than the engine was built against. Cast each field to its documented type.
///
/// **Every handle is borrowed.** The engine owns them and destroys them at shutdown. Do not
/// destroy them, and do not use them after the engine is gone. Anything you do with them sits
/// outside the engine's own synchronization: if you submit work on these queues or record into the
/// device, you are responsible for not racing the engine's frame loop.
typedef struct SturdyVulkanHandles {
    /// Set by the engine to `sizeof(SturdyVulkanHandles)` as this build sees it.
    uint32_t struct_size;
    uint32_t reserved;
    /// `VkInstance`.
    void *instance;
    /// `VkPhysicalDevice`.
    void *physical_device;
    /// `VkDevice`.
    void *device;
    /// `VkQueue` for the primary graphics lane.
    void *graphics_queue;
} SturdyVulkanHandles;

/// The engine's raw D3D12 objects.
///
/// Fields are `void *` for the same reason as `SturdyVulkanHandles`, and carry the same borrowing
/// rules. These pointers are **not** `AddRef`'d on your behalf: call `AddRef` yourself if you
/// intend to hold one past the call.
typedef struct SturdyD3D12Handles {
    /// Set by the engine to `sizeof(SturdyD3D12Handles)` as this build sees it.
    uint32_t struct_size;
    uint32_t reserved;
    /// `IDXGIFactory6 *`.
    void *factory;
    /// `IDXGIAdapter4 *`.
    void *adapter;
    /// `ID3D12Device *`.
    void *device;
    /// `ID3D12CommandQueue *` for the primary graphics queue.
    void *graphics_queue;
} SturdyD3D12Handles;

/// The engine's raw WebGPU objects.
///
/// Fields are `void *` for the same reason as `SturdyVulkanHandles`/`SturdyD3D12Handles`, and carry
/// the same borrowing rules. Unlike those two, this deliberately stops at the WebGPU objects
/// themselves rather than reaching beneath them to whatever native API Dawn chose (Vulkan, Metal, or
/// D3D12) -- that is fundamentally unavailable on the Web target (a browser's WebGPU implementation
/// exposes no native handles to any embedder) and would defeat the point of the backend even on
/// native Dawn. Cast each field to its documented `webgpu.h` type. There is exactly one queue:
/// WebGPU has no separate graphics/compute/transfer queues to distinguish, so there is no
/// `sturdy_native_webgpu_queue` counterpart to `sturdy_native_vulkan_queue`.
typedef struct SturdyWebGpuHandles {
    /// Set by the engine to `sizeof(SturdyWebGpuHandles)` as this build sees it.
    uint32_t struct_size;
    uint32_t reserved;
    /// `WGPUInstance`.
    void *instance;
    /// `WGPUAdapter`.
    void *adapter;
    /// `WGPUDevice`.
    void *device;
    /// `WGPUQueue`, the one queue every WebGPU device exposes.
    void *queue;
} SturdyWebGpuHandles;

/// Reports whether raw native handles are available.
///
/// False when `SturdyRuntimeConfig::enable_native_access` was not set, or when the backend could
/// not publish them. Check this before calling the getters below rather than treating their
/// failure as fatal.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_native_available(SturdyEngine engine,
                                                                SturdyBool *out_available);

/// Reads the engine's raw Vulkan objects.
///
/// @return `STURDY_ERROR_NOT_AVAILABLE` when the active backend is not Vulkan, or when native
///         access was not enabled.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_native_vulkan(SturdyEngine engine,
                                                             SturdyVulkanHandles *out_handles);

/// Reads the `VkQueue` and queue family index backing one queue lane.
///
/// @param queue_class Class of queue to resolve.
/// @param lane_index Lane within that class.
/// @param out_queue Receives the `VkQueue`. May be null.
/// @param out_queue_family_index Receives the Vulkan queue family index, which is what you need to
///        create your own command pool against this queue. May be null.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_native_vulkan_queue(SturdyEngine engine,
                                                                   SturdyQueueClass queue_class,
                                                                   uint32_t lane_index,
                                                                   void **out_queue,
                                                                   uint32_t *out_queue_family_index);

/// Reads the engine's raw D3D12 objects.
///
/// @return `STURDY_ERROR_NOT_AVAILABLE` when the active backend is not D3D12, or when native
///         access was not enabled.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_native_d3d12(SturdyEngine engine,
                                                            SturdyD3D12Handles *out_handles);

/// Reads the `ID3D12CommandQueue *` backing one queue lane.
///
/// @param queue_class Class of queue to resolve.
/// @param lane_index Lane within that class.
/// @param out_queue Receives the queue. Must not be null. Not `AddRef`'d.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_native_d3d12_queue(SturdyEngine engine,
                                                                  SturdyQueueClass queue_class,
                                                                  uint32_t lane_index,
                                                                  void **out_queue);

/// Reads the engine's raw WebGPU objects.
///
/// @return `STURDY_ERROR_NOT_AVAILABLE` when the active backend is not WebGPU, or when native
///         access was not enabled.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_native_webgpu(SturdyEngine engine,
                                                             SturdyWebGpuHandles *out_handles);

// ---------------------------------------------------------------------------------------------
// Reflection
// ---------------------------------------------------------------------------------------------
//
// Runtime introspection over C++ types reflected via SFT_REFLECT_TYPE/FIELD/METHOD/EVENT — the
// actual modding surface: a foreign-language mod finds a type by name, reads/writes its fields,
// invokes its methods, and installs overrides/hooks/event listeners entirely through this
// section, without ever needing to know the type's real C++ definition.
//
// Independent of any running engine: `SFT::Reflection::TypeRegistry` is a process-wide singleton,
// not something owned by a `SturdyEngine` session, so every function below may be called before
// `sturdy_runtime_run`, after it returns, or concurrently with it, from any thread — the same
// shape as the logging section above. IDs are correspondingly **not** scope-bound handles like
// `SturdyEngine`/`SturdyFrame`: once a type/field/method/event is registered, its id is stable for
// the process lifetime (or until explicitly unregistered) and there is nothing to "expire".
//
// **Object pointers are the caller's responsibility.** `sturdy_reflection_get_field` and friends
// take a raw `void *object` — this ABI has no entity/handle system for arbitrary reflected C++
// objects (unlike ECS components, which live in archetype storage `sturdy_ecs_get_component`
// copies out of). A mod is expected to reach an object through some other part of this ABI that
// legitimately hands out a pointer (or to own the memory itself, for a type it registered via
// `sturdy_reflection_type_builder_*`). Passing a dangling or wrongly-typed pointer is exactly as
// unsafe here as it would be in C++ — this boundary cannot detect it.
//
// **A macro-reflected C++ type must already be registered before `sturdy_reflection_find_type`
// can see it.** `SFT_REFLECT_TYPE` only specializes a C++ template at compile time — by design,
// it performs no registration of its own (see the type's own header for why). Registration
// happens lazily, the first time C++ code calls `TypeRegistry::instance().type<T>()`/
// `try_register<T>()` — and *only* C++ code can do that, since it is a template requiring
// compile-time knowledge of `T` that a foreign caller fundamentally does not have. In practice
// this means: the game/engine's own C++ startup code must explicitly "touch" every type it wants
// moddable at least once (however briefly) before any mod can find it through this section — a
// type nobody ever asked about in C++ is invisible here, not because of a permissions boundary,
// but because it was never registered. Types built entirely at runtime through
// `sturdy_reflection_type_builder_*` have no such requirement — `_finish` registers them itself.

/// Identifies a reflected type, field, method, event, or enum. Derived from its canonical name
/// and stable for the process lifetime (or until unregistered) — the same shape as
/// `SturdyResourceId`, since both wrap the engine's underlying 128-bit name hash identically.
typedef struct SturdyReflectionId {
    uint64_t high;
    uint64_t low;
} SturdyReflectionId;

/// A reflected id known to be invalid — `{0, 0}` can never be produced by hashing a real name.
/// Useful for initializing an `out_*` parameter before a call that might fail.
///
/// @note Deliberately spelled as a bare brace-init-list, not a C99 compound-literal cast: this
///       form is valid as a declaration's initializer (`SturdyReflectionId id =
///       STURDY_REFLECTION_ID_NONE;`) in both C99 and C++, whereas a compound literal
///       (`(SturdyReflectionId){0, 0}`) is C-only and would not compile in a C++ translation
///       unit — this header must work as both. It is *not* valid as a bare function argument in
///       C (only in C++); pass a named variable instead if you need that.
#define STURDY_REFLECTION_ID_NONE {0, 0}

/// What the engine knows about a reflected field.
typedef struct SturdyReflectionFieldInfo {
    /// Set by the engine to `sizeof(SturdyReflectionFieldInfo)` as this build sees it.
    uint32_t struct_size;
    SturdyReflectionId field;
    /// Identifies the field's declared type. If this also resolves via
    /// `sturdy_reflection_find_type`/`_find_enum`, the field is a nested reflected struct/enum;
    /// otherwise it is a primitive or an opaque type this ABI does not further describe.
    SturdyReflectionId field_type;
    uint32_t size;
    uint32_t align;
    /// True for a static data member — access it with `sturdy_reflection_get_static_field`/
    /// `_set_static_field` instead of the instance versions.
    SturdyBool is_static;
    /// True when the field rejects writes (`sturdy_reflection_set_field` returns
    /// `STURDY_ERROR_INVALID_ARGUMENT`).
    SturdyBool is_read_only;
    /// True when the field is a recognized container (`std::vector<T>` with a trivially-copyable
    /// `T`, in the current engine) — see the container section below.
    SturdyBool is_container;
    uint8_t reserved;
} SturdyReflectionFieldInfo;

/// What the engine knows about a reflected method.
typedef struct SturdyReflectionMethodInfo {
    /// Set by the engine to `sizeof(SturdyReflectionMethodInfo)` as this build sees it.
    uint32_t struct_size;
    SturdyReflectionId method;
    SturdyReflectionId return_type;
    uint32_t param_count;
    /// True for a static member function — call it with `sturdy_reflection_invoke_static_method`
    /// instead of the instance version.
    SturdyBool is_static;
    uint8_t reserved[3];
} SturdyReflectionMethodInfo;

/// A type-erased method call/override/hook body: `object` is the receiver (null for a static
/// method), `args` is one already-typed, caller-marshalled pointer per parameter (see
/// `SturdyReflectionMethodInfo::param_count`), `out_return` is uninitialized storage for the
/// return value (ignored when the method returns nothing), `user_data` is whatever was passed to
/// `sturdy_reflection_register_override`.
typedef void(STURDY_ABI_CALL *SturdyReflectionMethodFn)(void *object,
                                                         const void *const *args,
                                                         void *out_return,
                                                         void *user_data);

/// A type-erased *observer* body — used for both a method before/after hook and an event
/// listener, which share this exact shape (unlike `SturdyReflectionMethodFn`, there is no
/// `out_return`: neither a hook nor an event listener produces a value, only observes `args`).
/// `object` is the method's receiver (null for a static method) or whatever
/// `sturdy_reflection_fire_event` was called with; `args` is one already-typed pointer per
/// parameter; `user_data` is whatever was passed to `_add_before_hook`/`_add_after_hook`/
/// `_subscribe_event`.
typedef void(STURDY_ABI_CALL *SturdyReflectionObserverFn)(void *object,
                                                           const void *const *args,
                                                           void *user_data);

/// Handle to an installed before-hook/after-hook/event-listener subscription, for later removal
/// with the matching `_remove_*`/`_unsubscribe_event` call. Not scope-bound — stays valid until
/// explicitly removed or the type it was installed on is unregistered.
typedef struct SturdyReflectionSubscription {
    uint64_t id;
} SturdyReflectionSubscription;

// ---- Type lookup ----

/// Looks up a reflected type by canonical name.
///
/// @return `STURDY_ERROR_NOT_AVAILABLE` when nothing is registered under that name.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_reflection_find_type(const char *name, SturdyReflectionId *out_type);

/// Reads a type's canonical name. See the string-output convention above.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_reflection_type_name(SturdyReflectionId type,
                                                                    char *buffer,
                                                                    size_t capacity,
                                                                    size_t *out_length);

/// Reads a type's instance size/alignment — what `object` must point at `size` bytes of, aligned
/// to `align`, for every instance-field/method call below.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_reflection_type_size(SturdyReflectionId type,
                                                                    uint32_t *out_size,
                                                                    uint32_t *out_align);

/// Unregisters a type, so no future `find_type`/field/method/event lookup can reach it — the
/// mod-unload primitive. See `TypeRegistry::unregister_type`'s C++ doc comment for the full
/// quiescence requirement: stop dispatching to this type (no calls in flight against it on any
/// thread) *before* calling this, and only unload any shared library it came from after.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_reflection_unregister_type(SturdyReflectionId type);

// ---- Field/method/event lookup ----

/// Looks up a field by name, walking `type`'s reflected base chain if not declared directly on it
/// (the same behavior as `TypeRegistry::find_field`).
///
/// @return `STURDY_ERROR_NOT_AVAILABLE` when no such field is declared on `type` or any ancestor.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_reflection_find_field(SturdyReflectionId type,
                                                                     const char *name,
                                                                     SturdyReflectionId *out_field);

/// Reads what the engine knows about a field.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_reflection_field_info(SturdyReflectionId type,
                                                                     SturdyReflectionId field,
                                                                     SturdyReflectionFieldInfo *out_info);

/// Looks up a method by name, walking `type`'s reflected base chain. See `sturdy_reflection_find_field`.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_reflection_find_method(SturdyReflectionId type,
                                                                      const char *name,
                                                                      SturdyReflectionId *out_method);

/// Reads what the engine knows about a method.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_reflection_method_info(SturdyReflectionId type,
                                                                      SturdyReflectionId method,
                                                                      SturdyReflectionMethodInfo *out_info);

/// Looks up a declared hook point by name, walking `type`'s reflected base chain. See
/// `sturdy_reflection_find_field`.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_reflection_find_event(SturdyReflectionId type,
                                                                     const char *name,
                                                                     SturdyReflectionId *out_event);

// ---- Field access ----

/// Copies a field's current value out of `object` into `out_data`.
///
/// @param size Must equal the field's registered size (`SturdyReflectionFieldInfo::size`) — a
///        mismatch is rejected rather than partially copied.
/// @return `STURDY_ERROR_INVALID_ARGUMENT` on a size mismatch or a field with no readable
///         representation (an opaque non-`Trivial`, non-container field this ABI cannot copy).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_reflection_get_field(SturdyReflectionId type,
                                                                    void *object,
                                                                    SturdyReflectionId field,
                                                                    void *out_data,
                                                                    uint32_t size);

/// Overwrites a field's value in place on `object`. See `sturdy_reflection_get_field`.
///
/// @return `STURDY_ERROR_INVALID_ARGUMENT` on a size mismatch, a `ReadOnly` field, or a field with
///         no writable representation.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_reflection_set_field(SturdyReflectionId type,
                                                                    void *object,
                                                                    SturdyReflectionId field,
                                                                    const void *data,
                                                                    uint32_t size);

/// Copies a static field's current value out. There is no per-instance object — the field has one
/// true address, tracked internally.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_reflection_get_static_field(SturdyReflectionId type,
                                                                           SturdyReflectionId field,
                                                                           void *out_data,
                                                                           uint32_t size);

/// Overwrites a static field's value. See `sturdy_reflection_get_static_field`.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_reflection_set_static_field(SturdyReflectionId type,
                                                                           SturdyReflectionId field,
                                                                           const void *data,
                                                                           uint32_t size);

// ---- Container access ----
//
// For a field where SturdyReflectionFieldInfo::is_container is true (currently: std::vector<T>
// with a trivially-copyable T — see Reflection/ContainerInfo.hpp's doc comment for why other
// shapes are not yet supported). `object` is the same field-owning instance
// sturdy_reflection_get_field/_set_field would take; element access goes through the field, not
// through a separate container handle.

/// Returns a container field's current element count.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_reflection_container_size(SturdyReflectionId type,
                                                                         void *object,
                                                                         SturdyReflectionId field,
                                                                         uint32_t *out_count);

/// Reads the element at `index` out of a container field.
///
/// @param element_size Must equal the container's declared element size.
/// @return `STURDY_ERROR_OUT_OF_RANGE` when `index >= sturdy_reflection_container_size(...)`.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_reflection_container_get_element(SturdyReflectionId type,
                                                                                void *object,
                                                                                SturdyReflectionId field,
                                                                                uint32_t index,
                                                                                void *out_data,
                                                                                uint32_t element_size);

/// Writes `data` into the element at `index` of a container field. See
/// `sturdy_reflection_container_get_element`.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_reflection_container_set_element(SturdyReflectionId type,
                                                                                void *object,
                                                                                SturdyReflectionId field,
                                                                                uint32_t index,
                                                                                const void *data,
                                                                                uint32_t element_size);

/// Resizes a container field to exactly `new_size` elements (default-constructing new ones,
/// destroying truncated ones).
///
/// @return `STURDY_ERROR_NOT_AVAILABLE` when the element type has no default constructor.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_reflection_container_resize(SturdyReflectionId type,
                                                                           void *object,
                                                                           SturdyReflectionId field,
                                                                           uint32_t new_size);

// ---- Method invocation ----

/// Calls an instance method on `object`, dispatching to a mod-installed override
/// (`sturdy_reflection_register_override`) instead of the real implementation when one is
/// present, and firing any before/after hooks around it either way.
///
/// @param args One already-typed pointer per parameter, in declared order
///        (`SturdyReflectionMethodInfo::param_count` entries). Pass null when `param_count` is 0.
/// @param out_return Receives the return value (`out_return_size` bytes), ignored when the method
///        returns nothing. May be null if you do not need it.
/// @return `STURDY_ERROR_INVALID_ARGUMENT` when `arg_count` does not match `param_count`.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_reflection_invoke_method(SturdyReflectionId type,
                                                                        void *object,
                                                                        SturdyReflectionId method,
                                                                        const void *const *args,
                                                                        uint32_t arg_count,
                                                                        void *out_return,
                                                                        uint32_t out_return_size);

/// Calls a static method. See `sturdy_reflection_invoke_method`; there is no receiver.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_reflection_invoke_static_method(SturdyReflectionId type,
                                                                               SturdyReflectionId method,
                                                                               const void *const *args,
                                                                               uint32_t arg_count,
                                                                               void *out_return,
                                                                               uint32_t out_return_size);

// ---- Overrides and hooks ----

/// Installs a full replacement for a method — `sturdy_reflection_invoke_method`/
/// `_invoke_static_method` call `override_fn` instead of the real implementation from this point
/// on. Only one override may be active per method; installing a second silently replaces the
/// first (there is no chain — a mod that wants "wrap, not replace" should call through the
/// before/after hooks instead, or capture and call the previous override itself before
/// installing its own).
///
/// @param override_fn Must not be null. Pass a null-checking no-op and call
///        `sturdy_reflection_clear_override` instead of passing null here to remove an override.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_reflection_register_override(SturdyReflectionId type,
                                                                            SturdyReflectionId method,
                                                                            SturdyReflectionMethodFn override_fn,
                                                                            void *user_data);

/// Removes a previously installed override, restoring the real implementation.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_reflection_clear_override(SturdyReflectionId type,
                                                                         SturdyReflectionId method);

/// Adds a listener that fires just before a method runs (with the same `args` the real call
/// receives), in addition to — not instead of — the real implementation/override. Unlike
/// `sturdy_reflection_register_override`, any number of mods may add hooks without clobbering
/// each other's.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_reflection_add_before_hook(SturdyReflectionId type,
                                                                          SturdyReflectionId method,
                                                                          SturdyReflectionObserverFn hook,
                                                                          void *user_data,
                                                                          SturdyReflectionSubscription *out_subscription);

/// Removes a hook added by `sturdy_reflection_add_before_hook`.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_reflection_remove_before_hook(SturdyReflectionId type,
                                                                             SturdyReflectionId method,
                                                                             SturdyReflectionSubscription subscription);

/// Adds a listener that fires just after a method returns. See `sturdy_reflection_add_before_hook`.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_reflection_add_after_hook(SturdyReflectionId type,
                                                                         SturdyReflectionId method,
                                                                         SturdyReflectionObserverFn hook,
                                                                         void *user_data,
                                                                         SturdyReflectionSubscription *out_subscription);

/// Removes a hook added by `sturdy_reflection_add_after_hook`.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_reflection_remove_after_hook(SturdyReflectionId type,
                                                                            SturdyReflectionId method,
                                                                            SturdyReflectionSubscription subscription);

// ---- Events ----

/// Subscribes a listener to a declared hook point (`SFT_REFLECT_EVENT`). Any number of mods may
/// subscribe to the same event independently.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_reflection_subscribe_event(SturdyReflectionId type,
                                                                          SturdyReflectionId event,
                                                                          SturdyReflectionObserverFn listener,
                                                                          void *user_data,
                                                                          SturdyReflectionSubscription *out_subscription);

/// Removes a listener added by `sturdy_reflection_subscribe_event`.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_reflection_unsubscribe_event(SturdyReflectionId type,
                                                                            SturdyReflectionId event,
                                                                            SturdyReflectionSubscription subscription);

/// Fires an event, calling every subscribed listener in registration order. A no-op — cheap, no
/// error — when nobody has subscribed.
///
/// @param args One already-typed pointer per event parameter. Pass null when the event takes none.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_reflection_fire_event(SturdyReflectionId type,
                                                                     void *object,
                                                                     SturdyReflectionId event,
                                                                     const void *const *args,
                                                                     uint32_t arg_count);

// ---- Dynamic type registration ----
//
// The mods-can-have-mods primitive: a foreign-language mod with no C++ type behind it at all (a
// scripted mod adding an item type, say) describes fields/methods by hand — offsets into a
// buffer it allocates and owns, plus type-erased accessor callbacks — instead of reflecting an
// existing struct. Once finished, the resulting type is indistinguishable from a macro-reflected
// one to every other mod: findable by name, readable/writable, invocable, hookable. Mirrors
// `SFT::Reflection::TypeInfoBuilder` exactly; see its C++ doc comment for the full rationale.

/// Handle to an in-progress type description. Owned by the caller — build it up with the
/// `_add_*` calls below, then either `_finish` it (consuming the builder, registering the type)
/// or `_discard` it (consuming the builder without registering anything).
typedef struct SturdyReflectionTypeBuilder {
    uint64_t token;
} SturdyReflectionTypeBuilder;

/// Same shape as `SturdyReflectionMethodFn`'s two data-access halves — a non-`Trivial` field's
/// copy-out implementation, called with `object` = the field-owning instance.
typedef void(STURDY_ABI_CALL *SturdyReflectionFieldGetFn)(const void *object, void *out_value);
/// Copy-in counterpart to `SturdyReflectionFieldGetFn`.
typedef void(STURDY_ABI_CALL *SturdyReflectionFieldSetFn)(void *object, const void *in_value);

/// Starts building a type descriptor.
///
/// @param canonical_name Stable name other code will look this type up by. Must not collide with
///        an already-registered name.
/// @param size Size in bytes of one instance.
/// @param align Required alignment of one instance.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_reflection_type_builder_create(const char *canonical_name,
                                                                              uint32_t size,
                                                                              uint32_t align,
                                                                              SturdyReflectionTypeBuilder *out_builder);

/// Sets the construct/destroy callbacks for the type being built.
///
/// @param move_construct Must not be null — every registered type needs a working move
///        constructor (used internally by the registry's own bookkeeping, independently of
///        whether your mod ever calls a "construct/destroy an instance" entry point itself).
/// @param destroy Must not be null — every registered type needs a working destructor.
/// @param default_construct May be null when the type does not support default construction.
/// @param copy_construct May be null when the type does not support copy construction.
typedef void(STURDY_ABI_CALL *SturdyReflectionMoveConstructFn)(void *destination, void *source, void *user_data);
typedef void(STURDY_ABI_CALL *SturdyReflectionDestroyFn)(void *object, void *user_data);
typedef void(STURDY_ABI_CALL *SturdyReflectionDefaultConstructFn)(void *destination, void *user_data);
typedef void(STURDY_ABI_CALL *SturdyReflectionCopyConstructFn)(void *destination, const void *source, void *user_data);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_reflection_type_builder_set_constructors(SturdyReflectionTypeBuilder builder,
                                                                                        SturdyReflectionMoveConstructFn move_construct,
                                                                                        SturdyReflectionDestroyFn destroy,
                                                                                        SturdyReflectionDefaultConstructFn default_construct,
                                                                                        SturdyReflectionCopyConstructFn copy_construct,
                                                                                        void *user_data);

/// Declares one field on the type being built.
///
/// @param is_trivial True when raw offset+memcpy access is safe (`copy_get`/`copy_set` are then
///        ignored and may be null); false requires both callbacks.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_reflection_type_builder_add_field(SturdyReflectionTypeBuilder builder,
                                                                                 const char *name,
                                                                                 uint32_t offset,
                                                                                 uint32_t size,
                                                                                 uint32_t align,
                                                                                 SturdyReflectionId field_type,
                                                                                 SturdyBool is_trivial,
                                                                                 SturdyReflectionFieldGetFn copy_get,
                                                                                 SturdyReflectionFieldSetFn copy_set);

/// Declares one method on the type being built.
///
/// @param param_types One id per parameter, in call order. May be null when `param_count` is 0.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_reflection_type_builder_add_method(SturdyReflectionTypeBuilder builder,
                                                                                  const char *name,
                                                                                  SturdyReflectionId return_type,
                                                                                  const SturdyReflectionId *param_types,
                                                                                  uint32_t param_count,
                                                                                  SturdyReflectionMethodFn invoke);

/// Declares one hook point on the type being built. See `SFT_REFLECT_EVENT`.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_reflection_type_builder_add_event(SturdyReflectionTypeBuilder builder,
                                                                                 const char *name,
                                                                                 const SturdyReflectionId *param_types,
                                                                                 uint32_t param_count);

/// Finishes building and registers the type, consuming `builder`.
///
/// @return `STURDY_ERROR_INVALID_ARGUMENT` when the descriptor is incomplete (no `destroy`
///         callback set) or `canonical_name` collides with a different, already-registered type.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_reflection_type_builder_finish(SturdyReflectionTypeBuilder builder,
                                                                              SturdyReflectionId *out_type);

/// Discards `builder` without registering anything. Safe to call on an already-finished or
/// already-discarded builder (a no-op).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_reflection_type_builder_discard(SturdyReflectionTypeBuilder builder);

// ---------------------------------------------------------------------------------------------
// Networking, files, processes and data parallelism (the engine's Tokio + Rayon)
// ---------------------------------------------------------------------------------------------
//
// Everything that waits returns an **operation** (`SturdyAsyncOp`): poll it, wait on it with a timeout, cancel it, or attach a
// completion callback. A finished operation holds a result — a status, an error, and some of {bytes, text, a number, named fields, a new
// object} whose meaning each function documents. Long-lived things (a connection, a server, a file) are **objects** (`SturdyAsyncObject`)
// that you release when done; releasing closes them. One model for every protocol, in every language.
//
// - Both handle kinds are owned by you and live until released, like `SturdyTask`. Tokens are never reused.
// - Completion callbacks run on a network or timer thread, **not** on the engine's frame thread: keep them short, never wait on an
//   operation inside one, and read results with the `sturdy_op_*` getters before returning.
// - Do not wait on an operation from a scheduler worker that the operation might depend on. `sturdy_op_wait` blocks the caller.
// - Option structs: zero-initialize, then set what you need. A null pointer means "all defaults". Zero in a numeric field means "the
//   default" where one is documented; booleans are named so that zero is the safe default (`no_http2`, not `http2`).
// - Strings you pass are copied. Strings and arrays the engine hands you in a callback are valid only during that callback.
// - Security defaults match the C++ API: TLS verifies the chain and host name unless you pin a certificate; there is no switch that
//   disables verification. `identify_peer_by_certificate_only` and `accept_any_client_certificate` are the two loud opt-ins for
//   peer-to-peer identity by key, and then **you** must check the peer's fingerprint.

/// A pending or finished operation. Owned until `sturdy_op_release`.
typedef struct SturdyAsyncOp {
    uint64_t token;
} SturdyAsyncOp;

/// A long-lived object (connection, listener, server, file, ...). Owned until `sturdy_object_release`, which closes it.
typedef struct SturdyAsyncObject {
    uint64_t token;
} SturdyAsyncObject;

/// Where an operation stands.
typedef enum SturdyOpStatus {
    STURDY_OP_PENDING = 0,
    /// Finished with a result.
    STURDY_OP_OK = 1,
    /// Finished with an error: see `sturdy_op_error_code` / `sturdy_op_error_message`.
    STURDY_OP_FAILED = 2,
    /// Stopped by `sturdy_op_cancel` (or by releasing what it was waiting on) before it finished.
    STURDY_OP_CANCELLED = 3,
    STURDY_OP_STATUS_FORCE_U32 = 0x7fffffff
} SturdyOpStatus;

/// Why an operation failed.
typedef enum SturdyIoError {
    STURDY_IO_NONE = 0,
    STURDY_IO_NOT_FOUND = 1,
    STURDY_IO_PERMISSION_DENIED = 2,
    STURDY_IO_ALREADY_EXISTS = 3,
    STURDY_IO_INVALID_ARGUMENT = 4,
    STURDY_IO_CONNECTION_REFUSED = 5,
    STURDY_IO_CONNECTION_RESET = 6,
    STURDY_IO_TIMED_OUT = 7,
    STURDY_IO_UNSUPPORTED = 8,
    STURDY_IO_UNKNOWN = 9,
    /// The peer closed the stream before a fixed-size read was satisfied.
    STURDY_IO_UNEXPECTED_EOF = 10,
    /// The local object was closed before or during the operation.
    STURDY_IO_CLOSED = 11,
    STURDY_IO_TLS_FAILURE = 12,
    /// A configured size or count limit was exceeded.
    STURDY_IO_LIMIT_EXCEEDED = 13,
    /// The peer violated the protocol.
    STURDY_IO_PROTOCOL_ERROR = 14,
    STURDY_IO_ERROR_FORCE_U32 = 0x7fffffff
} SturdyIoError;

/// A name/value pair (HTTP headers, environment variables). Both strings are null-terminated.
typedef struct SturdyKeyValue {
    const char *name;
    const char *value;
} SturdyKeyValue;

/// Optional parts of the build / machine, as a bit set from `sturdy_async_features`.
typedef enum SturdyAsyncFeature {
    STURDY_ASYNC_FEATURE_QUIC = 1,
    STURDY_ASYNC_FEATURE_HTTP2 = 2,
    STURDY_ASYNC_FEATURE_HTTP3 = 4,
    STURDY_ASYNC_FEATURE_IO_URING = 8,
    STURDY_ASYNC_FEATURE_PROCESS = 16,
    STURDY_ASYNC_FEATURE_GZIP = 32,
    STURDY_ASYNC_FEATURE_NATIVE_FILE_WATCH = 64,
    STURDY_ASYNC_FEATURE_FORCE_U32 = 0x7fffffff
} SturdyAsyncFeature;

/// Called when an operation finishes. Runs on a network, timer or worker thread. The op is still owned by you; read its result here or later.
/// Called exactly once for every registration — also when the op was released or cancelled meanwhile, so the `user_data` you attached can always
/// be freed here. In that case `op` is no longer a valid handle (its getters report an expired handle); check with `sturdy_op_status` first.
typedef void(STURDY_ABI_CALL *SturdyAsyncOpFn)(void *user_data, SturdyAsyncOp op);

// ---- operations --------------------------------------------------------------------------------

/// Bit set of `SturdyAsyncFeature`: which optional protocols this build contains and whether this machine supports them.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_async_features(uint32_t *out_features);

/// Reads an operation's status without blocking.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_op_status(SturdyAsyncOp op, SturdyOpStatus *out_status);

/// Waits until the operation finishes or `timeout_ms` passes (negative: no limit). `out_done` says which.
/// Blocks the calling thread; do not call it from a completion callback.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_op_wait(SturdyAsyncOp op, int64_t timeout_ms, SturdyBool *out_done);

/// Waits for the first of `ops` to finish. `out_index` is its position, or -1 when `timeout_ms` passed first.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_op_wait_any(const SturdyAsyncOp *ops, uint32_t count, int64_t timeout_ms, int32_t *out_index);

/// Asks the operation to stop. It then finishes as `STURDY_OP_CANCELLED` (or with its result, if it already had one). Harmless on a finished op.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_op_cancel(SturdyAsyncOp op);

/// Runs `callback` when the operation finishes — at once, on this thread, if it already has.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_op_on_complete(SturdyAsyncOp op, SturdyAsyncOpFn callback, void *user_data);

/// The failure kind of a `STURDY_OP_FAILED` op (`STURDY_IO_NONE` otherwise). `STURDY_ERROR_BUSY` while pending.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_op_error_code(SturdyAsyncOp op, SturdyIoError *out_code);

/// The failure message of a failed op (empty otherwise), following the string-output convention.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_op_error_message(SturdyAsyncOp op, char *buffer, size_t capacity, size_t *out_length);

/// The result's number (byte count, status code, port, ... — see the function that made the op).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_op_number(SturdyAsyncOp op, int64_t *out_number);

/// The result's text, following the string-output convention.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_op_text(SturdyAsyncOp op, char *buffer, size_t capacity, size_t *out_length);

/// The result's bytes. Pass a null buffer to learn the size; `out_length` always receives the full size, and
/// `STURDY_ERROR_BUFFER_TOO_SMALL` is returned (after copying what fits) when the buffer was smaller. No terminator is added.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_op_bytes(SturdyAsyncOp op, uint8_t *buffer, size_t capacity, size_t *out_length);

/// The object the operation produced (a connection, a file, ...), as a new handle you own. Calling it again returns the same handle.
/// `STURDY_ERROR_NOT_AVAILABLE` when the op produced none. The object lives until **both** its handle and the operation are released, so a
/// "permit" or a "mutex_guard" is only dropped once the op is released too — or release it explicitly with its own function.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_op_object(SturdyAsyncOp op, SturdyAsyncObject *out_object);

/// How many named fields the result has.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_op_field_count(SturdyAsyncOp op, uint32_t *out_count);

/// Name of field `index`, following the string-output convention.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_op_field_name(SturdyAsyncOp op, uint32_t index, char *buffer, size_t capacity, size_t *out_length);

/// Value of field `index`.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_op_field_value(SturdyAsyncOp op, uint32_t index, char *buffer, size_t capacity, size_t *out_length);

/// Value of the first field called `name` (HTTP header lookup is case-insensitive; other fields are exact).
/// `STURDY_ERROR_NOT_AVAILABLE` when there is none.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_op_field(SturdyAsyncOp op, const char *name, char *buffer, size_t capacity, size_t *out_length);

/// Releases an operation. A pending one keeps running; its result is dropped.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_op_release(SturdyAsyncOp op);

/// Releases an object, closing whatever it wraps. Operations still pending on it finish as closed or cancelled.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_object_release(SturdyAsyncObject object);

/// The object's kind ("tcp", "websocket", "quic_stream", ...), following the string-output convention.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_object_kind(SturdyAsyncObject object, char *buffer, size_t capacity, size_t *out_length);

// ---- timers, signals, DNS, STUN, identities ---------------------------------------------------

/// Finishes (OK) after `milliseconds`, without occupying a thread.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_timer_sleep(int64_t milliseconds, SturdyAsyncOp *out_op);

/// Finishes when the process receives SIGINT or SIGTERM (Ctrl+C / termination). Number: the signal.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_signal_shutdown(SturdyAsyncOp *out_op);

/// Resolves a host name. Fields: one `address` per result (numeric text).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_dns_resolve(const char *host, SturdyAsyncOp *out_op);

/// Asks a STUN server what public address this machine appears as. Text: host. Number: port. `server` null: stun.l.google.com:19302.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_stun_query(const char *server, uint16_t port, int64_t timeout_ms, SturdyAsyncOp *out_op);

/// Generates a self-signed ECDSA P-256 identity (for peers and dev servers). Returns an already-finished op with fields
/// `certificate_pem`, `private_key_pem`, `sha256`.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_tls_generate_identity(const char *common_name, uint32_t valid_days, SturdyAsyncOp *out_op);

/// Hex SHA-256 of the first certificate in `certificate_pem`.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_tls_certificate_sha256(const char *certificate_pem, char *buffer, size_t capacity, size_t *out_length);

/// How to verify a server (client side of TLS/QUIC/HTTPS/WSS). Chain and host name are always checked unless `pinned_sha256` names the
/// exact certificate(s) accepted.
typedef struct SturdyTlsClientOptions {
    /// Name sent as SNI and checked against the certificate; null: the host being connected to.
    const char *server_name;
    /// Do not trust the operating system's roots (use `ca_pem` only).
    SturdyBool no_system_roots;
    /// Extra trusted CA certificates, PEM (may hold several). May be null.
    const char *ca_pem;
    /// Hex SHA-256 of acceptable leaf certificates; when present they replace chain validation.
    const char *const *pinned_sha256;
    uint32_t pinned_sha256_count;
    /// Peer-to-peer opt-in: accept any certificate and let **you** compare `peer_sha256`. Never default.
    SturdyBool identify_peer_by_certificate_only;
    /// Client certificate for mutual TLS (both or neither).
    const char *client_certificate_pem;
    const char *client_private_key_pem;
    /// ALPN protocols to offer, most preferred first.
    const char *const *alpn;
    uint32_t alpn_count;
    /// Time allowed for the TLS handshake; 0: 10 s.
    uint32_t handshake_timeout_ms;
} SturdyTlsClientOptions;

/// How to present and check identities on the accepting side.
typedef struct SturdyTlsServerOptions {
    const char *certificate_pem;
    const char *private_key_pem;
    /// CAs whose client certificates are accepted (mutual TLS). May be null.
    const char *client_ca_pem;
    SturdyBool require_client_certificate;
    /// Peer-to-peer opt-in: accept any self-signed client certificate; authorise by `peer_sha256` yourself.
    SturdyBool accept_any_client_certificate;
    const char *const *pinned_client_sha256;
    uint32_t pinned_client_sha256_count;
    const char *const *alpn;
    uint32_t alpn_count;
    /// Time allowed for each client's TLS handshake; 0: 10 s.
    uint32_t handshake_timeout_ms;
} SturdyTlsServerOptions;

// ---- TCP and TLS streams ------------------------------------------------------------------------

/// Connects (resolving, trying each address). Object "tcp". `tls` null: plain TCP; otherwise a verified TLS handshake.
/// `timeout_ms` 0: 30 seconds.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_tcp_connect(const char *host, uint16_t port, const SturdyTlsClientOptions *tls, int64_t timeout_ms, SturdyAsyncOp *out_op);

/// Starts listening. Object "tcp_listener" (finished op). `tls` non-null: every accepted connection completes a TLS handshake first.
/// `backlog` is the pending-connection queue length; 0: 1024.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_tcp_listen(const char *host, uint16_t port, const SturdyTlsServerOptions *tls, int32_t backlog, SturdyAsyncOp *out_op);

/// Waits for the next connection. Object "tcp".
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_tcp_accept(SturdyAsyncObject listener, SturdyAsyncOp *out_op);

/// The port a listener is bound to.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_tcp_listener_port(SturdyAsyncObject listener, uint16_t *out_port);
/// "host:port" the listener is bound to, following the string-output convention.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_tcp_listener_address(SturdyAsyncObject listener, char *buffer, size_t capacity, size_t *out_length);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_tcp_listener_is_open(SturdyAsyncObject listener, SturdyBool *out_open);

/// Sends all of `data`. Number: bytes sent. The data is copied.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_tcp_send(SturdyAsyncObject connection, const uint8_t *data, size_t size, SturdyAsyncOp *out_op);

/// Receives 1..`max_bytes` bytes as soon as any arrive. Bytes: empty means the peer finished.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_tcp_receive(SturdyAsyncObject connection, size_t max_bytes, SturdyAsyncOp *out_op);

/// Receives exactly `count` bytes (`STURDY_IO_UNEXPECTED_EOF` if the peer closes first).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_tcp_receive_exact(SturdyAsyncObject connection, size_t count, SturdyAsyncOp *out_op);

/// Receives up to and including `delimiter` (a line, a header block); `STURDY_IO_LIMIT_EXCEEDED` past `max_bytes`.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_tcp_receive_until(SturdyAsyncObject connection, const char *delimiter, size_t max_bytes, SturdyAsyncOp *out_op);

/// Half-close: tells the peer no more data is coming while reads continue.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_tcp_shutdown_write(SturdyAsyncObject connection, SturdyAsyncOp *out_op);

/// Upgrades an open, quiet connection to TLS in place (STARTTLS, after an HTTP CONNECT). Client or server role.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_tcp_start_tls_client(SturdyAsyncObject connection, const char *host, const SturdyTlsClientOptions *tls, SturdyAsyncOp *out_op);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_tcp_start_tls_server(SturdyAsyncObject connection, const SturdyTlsServerOptions *tls, SturdyAsyncOp *out_op);

/// Closes now (the object is still released separately).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_tcp_close(SturdyAsyncObject connection);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_tcp_listener_close(SturdyAsyncObject listener);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_tcp_is_open(SturdyAsyncObject connection, SturdyBool *out_open);
/// Socket options; each finishes once applied (a failure is reported on the op).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_tcp_set_nodelay(SturdyAsyncObject connection, SturdyBool enabled, SturdyAsyncOp *out_op);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_tcp_set_keepalive(SturdyAsyncObject connection, SturdyBool enabled, SturdyAsyncOp *out_op);

/// Connection details as a finished op: fields `peer`, `local` ("host:port") and, over TLS, `protocol`, `cipher`, `alpn`, `peer_sha256`.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_tcp_info(SturdyAsyncObject connection, SturdyAsyncOp *out_op);

// ---- UDP ----------------------------------------------------------------------------------------

typedef struct SturdyUdpOptions {
    SturdyBool reuse_address;
    SturdyBool broadcast;
    /// Kernel socket buffer sizes in bytes; 0: the OS default.
    uint64_t receive_buffer;
    uint64_t send_buffer;
} SturdyUdpOptions;

/// Binds a UDP socket. Object "udp". `host` null/empty: all interfaces. `port` 0: any. `options` may be null.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_udp_bind(const char *host, uint16_t port, const SturdyUdpOptions *options, SturdyAsyncOp *out_op);

/// Fixes the peer: `sturdy_udp_send` then needs no address and only that peer's datagrams are received.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_udp_connect(SturdyAsyncObject socket, const char *host, uint16_t port, SturdyAsyncOp *out_op);

/// Sends one datagram on a connected socket. Number: bytes sent.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_udp_send(SturdyAsyncObject socket, const uint8_t *data, size_t size, SturdyAsyncOp *out_op);

/// Sends one datagram. Number: bytes sent.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_udp_send_to(SturdyAsyncObject socket, const char *host, uint16_t port, const uint8_t *data, size_t size, SturdyAsyncOp *out_op);

/// Receives the next datagram (at most `max_bytes`). Bytes: the datagram. Text: sender host. Number: sender port.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_udp_receive(SturdyAsyncObject socket, size_t max_bytes, SturdyAsyncOp *out_op);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_udp_port(SturdyAsyncObject socket, uint16_t *out_port);
/// "host:port" the socket is bound to, following the string-output convention.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_udp_address(SturdyAsyncObject socket, char *buffer, size_t capacity, size_t *out_length);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_udp_set_broadcast(SturdyAsyncObject socket, SturdyBool enabled, SturdyAsyncOp *out_op);
/// `interface_address` null/empty: the default interface.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_udp_join_multicast(SturdyAsyncObject socket, const char *group, const char *interface_address, SturdyAsyncOp *out_op);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_udp_leave_multicast(SturdyAsyncObject socket, const char *group, const char *interface_address, SturdyAsyncOp *out_op);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_udp_set_multicast_loopback(SturdyAsyncObject socket, SturdyBool enabled, SturdyAsyncOp *out_op);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_udp_set_multicast_ttl(SturdyAsyncObject socket, uint32_t hops, SturdyAsyncOp *out_op);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_udp_close(SturdyAsyncObject socket);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_udp_is_open(SturdyAsyncObject socket, SturdyBool *out_open);

// ---- HTTP client --------------------------------------------------------------------------------

typedef struct SturdyHttpClientOptions {
    /// Deadline for one request including redirects. 0: 30 s.
    int64_t timeout_ms;
    /// Redirects followed; -1: the default (5); 0: return the redirect itself.
    int32_t max_redirects;
    /// 0: 16 MiB. Larger responses fail with `STURDY_IO_LIMIT_EXCEEDED`.
    uint64_t max_response_body_bytes;
    SturdyBool no_keep_alive;
    /// Do not ask for or decode gzip/deflate.
    SturdyBool no_decompress;
    /// Keep and send cookies (a private jar per client).
    SturdyBool cookies;
    SturdyBool no_http2;
    /// Do not switch to HTTP/3 on `Alt-Svc`.
    SturdyBool no_http3;
    /// Try HTTP/3 first, before any `Alt-Svc` was seen.
    SturdyBool http3_prior_knowledge;
    const char *user_agent;
    /// `http://[user:password@]host:port`; https targets go through CONNECT and stay verified end to end.
    const char *proxy;
    const char *const *no_proxy;
    uint32_t no_proxy_count;
    SturdyTlsClientOptions tls;
    /// Follow an https -> http redirect (refused by default).
    SturdyBool allow_https_downgrade;
    /// 0: 64 KiB.
    uint32_t max_response_header_bytes;
    /// 0: 4.
    uint32_t max_idle_connections_per_host;
    /// 0: 30 s.
    int64_t idle_connection_timeout_ms;
    /// 0: 3 s before falling back from HTTP/3.
    int64_t http3_connect_timeout_ms;
    /// A "cookie_jar" to share or persist (implies `cookies`); the zero handle: a private jar when `cookies` is set.
    SturdyAsyncObject cookie_jar;
} SturdyHttpClientOptions;

/// Creates a client with a connection pool (HTTP/1.1 keep-alive, HTTP/2 multiplexing, HTTP/3 after `Alt-Svc`). Object "http_client".
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_http_client_create(const SturdyHttpClientOptions *options, SturdyAsyncObject *out_client);

/// Sends a request. Number: status. Fields: the response headers. Bytes: the body. Text: the final URL after redirects. Non-2xx
/// statuses are ordinary results; only transport, TLS, protocol, limit and timeout problems fail the op. `X-` headers etc. are yours;
/// `Host`, `Content-Length`, `Connection` and `Transfer-Encoding` are managed by the client and ignored if supplied.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_http_client_request(SturdyAsyncObject client,
                                                                  const char *method,
                                                                  const char *url,
                                                                  const SturdyKeyValue *headers,
                                                                  uint32_t header_count,
                                                                  const uint8_t *body,
                                                                  size_t body_size,
                                                                  SturdyAsyncOp *out_op);

/// Closes idle pooled connections.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_http_client_close_idle(SturdyAsyncObject client);

// ---- HTTP server --------------------------------------------------------------------------------

/// One request, valid only during the handler call (copy what you keep).
typedef struct SturdyHttpRequest {
    const char *method;
    const char *target;
    /// The client's address (IPv4-mapped IPv6 normalized).
    const char *remote_address;
    /// 11 = HTTP/1.1, 20 = HTTP/2, 30 = HTTP/3.
    uint32_t version;
    const SturdyKeyValue *headers;
    uint32_t header_count;
    const uint8_t *body;
    size_t body_size;
    /// When the server spools large uploads to disk (`spool_requests_above`): the temporary file holding the body (`body_size` is then 0).
    /// Deleted after the response is sent; null otherwise.
    const char *body_file;
    // Set when the request came through a router (null / 0 for a plain handler):
    /// The percent-decoded path without the query.
    const char *path;
    /// The raw query string without '?'.
    const char *query;
    /// `:name` / `*name` captures of the matched pattern.
    const SturdyKeyValue *params;
    uint32_t param_count;
} SturdyHttpRequest;

/// Answers one request. Owned until `sturdy_http_respond` (which consumes it); never release it otherwise.
typedef struct SturdyHttpResponder {
    uint64_t token;
} SturdyHttpResponder;

/// Called for every request, on a handler thread (not the network thread). Call `sturdy_http_respond` exactly once with `responder`,
/// now or later from any thread. A request that is never answered holds its connection until the client gives up.
typedef void(STURDY_ABI_CALL *SturdyHttpHandlerFn)(void *user_data, const SturdyHttpRequest *request, SturdyHttpResponder responder);

typedef struct SturdyHttpServerOptions {
    /// null: "0.0.0.0".
    const char *bind_address;
    /// 0: any free port.
    uint16_t port;
    /// PEM files; both or neither (neither: plain HTTP).
    const char *tls_certificate_chain_file;
    const char *tls_private_key_file;
    /// 0: a default sized to the machine.
    uint32_t handler_threads;
    /// 0: 256.
    uint32_t max_connections;
    /// 0: 1 MiB.
    uint64_t max_request_body_bytes;
    /// 0: 32 KiB.
    uint32_t max_request_header_bytes;
    /// 0: 8 MiB.
    uint64_t max_response_body_bytes;
    /// 0: unlimited.
    uint32_t max_connections_per_ip;
    SturdyBool no_http2;
    /// Also serve HTTP/3 over QUIC (needs TLS) and advertise it with Alt-Svc.
    SturdyBool enable_http3;
    /// UDP port for HTTP/3; 0: the same number as the TCP port.
    uint16_t http3_port;
    /// Reactor threads serving the sockets; 0: automatic.
    uint32_t io_threads;
    /// Time allowed to drain active sessions on stop; 0: 5 s.
    uint32_t shutdown_timeout_ms;
    /// Request bodies larger than this go to a temporary file (`SturdyHttpRequest::body_file`) instead of memory; 0: always in memory.
    uint64_t spool_requests_above;
    /// Largest spooled upload (bigger ones get 413); 0: 1 GiB.
    uint64_t max_spooled_body_bytes;
    /// Streams one HTTP/2 connection may have in flight; 0: 100.
    uint32_t http2_max_concurrent_streams;
    /// 0: 100 / 1024 connections / 64 per address.
    uint32_t http3_max_concurrent_streams;
    uint64_t http3_max_connections;
    uint64_t http3_max_connections_per_address;
    // WebSockets upgraded through `sturdy_http_server_on_websocket`:
    /// 0: 1 MiB.
    uint64_t websocket_max_message_bytes;
    /// 0: 4 MiB.
    uint64_t websocket_max_queued_send_bytes;
    /// 0: 60 s.
    int64_t websocket_idle_timeout_ms;
    SturdyBool websocket_compression;
    /// If non-empty, an upgrade request carrying an Origin header must match one exactly.
    const char *const *websocket_allowed_origins;
    uint32_t websocket_allowed_origin_count;
    /// Supported subprotocols, most preferred first.
    const char *const *websocket_subprotocols;
    uint32_t websocket_subprotocol_count;
    /// Upgraded sockets alive at once; 0: 1024.
    uint64_t max_websockets;
} SturdyHttpServerOptions;

/// Starts an HTTP(S) server. Object "http_server". Stops (and drains) when the object is released.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_http_server_start(const SturdyHttpServerOptions *options,
                                                                SturdyHttpHandlerFn handler,
                                                                void *user_data,
                                                                SturdyAsyncObject *out_server);

/// Sends the response for a request. `headers` may be null. CR/LF in a header makes the server answer 500 instead.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_http_respond(SturdyHttpResponder responder,
                                                           uint32_t status,
                                                           const SturdyKeyValue *headers,
                                                           uint32_t header_count,
                                                           const uint8_t *body,
                                                           size_t body_size);

STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_http_server_port(SturdyAsyncObject server, uint16_t *out_port);
/// 0 when HTTP/3 is not served.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_http_server_http3_port(SturdyAsyncObject server, uint16_t *out_port);
/// Counters as a finished op's fields (decimal text): connections_accepted, requests, responses_2xx..5xx, active_connections, ...
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_http_server_metrics(SturdyAsyncObject server, SturdyAsyncOp *out_op);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_http_server_stop(SturdyAsyncObject server);

/// Static server facts as a finished op's fields: `running`, `tls`, `http2` ("1"/"0"), `port`, `http3_port`.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_http_server_info(SturdyAsyncObject server, SturdyAsyncOp *out_op);

/// Creates a server without starting it, so WebSocket paths can be added first; `sturdy_http_server_begin` then starts it.
/// Object "http_server". `handler` answers every request that is not a WebSocket upgrade.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_http_server_create(const SturdyHttpServerOptions *options,
                                                                 SturdyHttpHandlerFn handler,
                                                                 void *user_data,
                                                                 SturdyAsyncObject *out_server);

/// Same, serving a router (see below). The router may be released afterwards: the server keeps an immutable snapshot of it.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_http_server_create_router(const SturdyHttpServerOptions *options,
                                                                        SturdyAsyncObject router,
                                                                        SturdyAsyncObject *out_server);

/// `sturdy_http_server_create_router` and `sturdy_http_server_begin` in one step.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_http_server_start_router(const SturdyHttpServerOptions *options,
                                                                       SturdyAsyncObject router,
                                                                       SturdyAsyncObject *out_server);

/// Called for each WebSocket upgraded on a path registered with `sturdy_http_server_on_websocket`, on a handler thread. `socket` is a new
/// "websocket" object **you own** (release it when done; releasing closes the connection). `request` is valid only during the call.
typedef void(STURDY_ABI_CALL *SturdyWebSocketFn)(void *user_data, SturdyAsyncObject socket, const SturdyHttpRequest *request);

/// Upgrades requests whose path (without query) equals `path` to WebSockets, on the same port and over TLS when the server uses it. Call
/// before `sturdy_http_server_begin`. `user_data` must stay valid until the server object is released.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_http_server_on_websocket(SturdyAsyncObject server, const char *path, SturdyWebSocketFn handler, void *user_data);

/// Opens the listener and starts serving.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_http_server_begin(SturdyAsyncObject server);

/// A complete response. Zero-initialize, then set what you need: a status, headers, and one body — bytes, a file, or a stream.
typedef struct SturdyHttpResponse {
    uint32_t status;
    const SturdyKeyValue *headers;
    uint32_t header_count;
    const uint8_t *body;
    size_t body_size;
    /// Send `Connection: close` and drop the connection afterwards.
    SturdyBool close_connection;
    /// Serve the body from this file (streamed from disk, never fully loaded) instead of `body`; null otherwise.
    const char *body_file;
    /// With `body_file`: start at this byte...
    uint64_t body_offset;
    /// ...and send this many (needs `limit_body_length`); otherwise to the end of the file.
    uint64_t body_length;
    SturdyBool limit_body_length;
    /// Stream the body with chunked transfer encoding: write chunks to the "http_body" object `sturdy_http_respond_ex` returns.
    SturdyBool stream;
    /// Server-Sent Events: implies `stream`, adds `Content-Type: text/event-stream`, `Cache-Control: no-cache` and `X-Accel-Buffering: no`.
    SturdyBool sse;
    /// Chunks buffered before a write waits for the client; 0: 16.
    uint32_t stream_queue;
} SturdyHttpResponse;

/// Sends a response. Fails (without spending `responder`) with `STURDY_ERROR_INVALID_ARGUMENT` if more than one body is given. For `stream`
/// or `sse` responses `out_body` receives the writer object (required then); otherwise it is ignored and may be null. The writer is yours to
/// release; releasing it ends the body.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_http_respond_ex(SturdyHttpResponder responder, const SturdyHttpResponse *response, SturdyAsyncObject *out_body);

typedef enum SturdyHttpResponseKind {
    /// `text/plain; charset=utf-8`.
    STURDY_HTTP_RESPONSE_TEXT = 0,
    /// `text/html; charset=utf-8`.
    STURDY_HTTP_RESPONSE_HTML = 1,
    /// `application/json`; `body` must already be valid JSON text.
    STURDY_HTTP_RESPONSE_JSON = 2,
    /// `body` is the Location.
    STURDY_HTTP_RESPONSE_REDIRECT = 3,
    STURDY_HTTP_RESPONSE_KIND_FORCE_U32 = 0x7fffffff
} SturdyHttpResponseKind;

/// Sends a canned response of `kind` with `status` (a redirect usually 302/301/307/308) and the null-terminated `body`.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_http_respond_canned(SturdyHttpResponder responder, SturdyHttpResponseKind kind, uint32_t status, const char *body);

// ---- streamed response bodies (the "http_body" object `sturdy_http_respond_ex` returns) ----

/// Queues a chunk. Finishes once it is accepted into the bounded queue (so a slow client paces the producer); fails with `STURDY_IO_CLOSED`
/// once the client is gone or the body was finished.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_http_body_write(SturdyAsyncObject body, const uint8_t *data, size_t size, SturdyAsyncOp *out_op);

/// One Server-Sent Event. Line breaks in `event` and `id` are dropped, so a hostile value cannot inject fields.
typedef struct SturdySseEvent {
    /// May contain newlines; each line becomes a `data:` field. Null-terminated.
    const char *data;
    /// Optional event name and last-event-id.
    const char *event;
    const char *id;
    /// Reconnect delay hint, sent when `has_retry`.
    uint32_t retry_ms;
    SturdyBool has_retry;
} SturdySseEvent;

STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_http_body_write_sse(SturdyAsyncObject body, const SturdySseEvent *event, SturdyAsyncOp *out_op);
/// Ends the body once queued chunks drain.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_http_body_finish(SturdyAsyncObject body);
/// Finishes when the client disconnected or the server stopped, so a producer can stop. Cancelling it finishes it as cancelled.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_http_body_closed(SturdyAsyncObject body, SturdyAsyncOp *out_op);

/// The wire format of one event, ending with the blank line that dispatches it (string-output convention).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_http_format_sse(const SturdySseEvent *event, char *buffer, size_t capacity, size_t *out_length);
/// Percent-decodes `text` (string-output convention); `STURDY_ERROR_INVALID_ARGUMENT` on a malformed escape or an encoded NUL.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_http_percent_decode(const char *text, SturdyBool plus_is_space, char *buffer, size_t capacity, size_t *out_length);

// ---- router -------------------------------------------------------------------------------------

/// Static file serving options. Zero means the default noted.
typedef struct SturdyStaticFilesOptions {
    /// Directory served; files outside it are unreachable, including through symlinks. Required.
    const char *root;
    /// Served for a request naming a directory; null: "index.html".
    const char *index_file;
    /// Sent as Cache-Control; null: "public, max-age=300".
    const char *cache_control;
    /// Files and directories starting with '.' are hidden (404) unless set.
    SturdyBool allow_dotfiles;
    /// Allow symlinks that point outside `root` (a link planted in the tree must not expose the disk).
    SturdyBool follow_symlinks;
    /// Do not serve `name.br` / `name.gz` siblings to clients that accept them.
    SturdyBool no_precompressed;
    /// Served (status 200) when nothing matches a GET — single-page-app routing. null: 404.
    const char *spa_fallback;
    /// Extra or overriding MIME mappings (name = extension with dot, value = type).
    const SturdyKeyValue *mime_types;
    uint32_t mime_type_count;
} SturdyStaticFilesOptions;

/// Creates a URL router. Patterns are '/'-separated literals, `:name` (one segment) and a final `*name` (the rest); literals beat
/// parameters, which beat wildcards. Object "router". HEAD requests reuse GET routes; unmatched methods on known paths get 405 with an
/// Allow header; malformed paths get 400.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_router_create(SturdyAsyncObject *out_router);
/// Adds a route (`method` upper-case, e.g. "GET"). `handler` runs on a handler thread, exactly like a server handler, with `path`, `query`
/// and `params` filled in. `user_data` must stay valid until every server serving this router is released.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_router_route(SturdyAsyncObject router, const char *method, const char *pattern, SturdyHttpHandlerFn handler, void *user_data);
/// Adds middleware that runs before every matching route. Call `sturdy_http_respond*` with the responder **before returning** to answer
/// the request yourself (auth, rate limits); return without answering to let it continue. Answering later is ignored.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_router_use(SturdyAsyncObject router, SturdyHttpHandlerFn middleware, void *user_data);
/// Serves files under `mount` (e.g. "/assets") from `options->root`, GET and HEAD only. `STURDY_ERROR_INVALID_ARGUMENT` when the root is not a directory.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_router_static_files(SturdyAsyncObject router, const char *mount, const SturdyStaticFilesOptions *options);
/// Replaces the default 404. The handler must answer before it returns.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_router_not_found(SturdyAsyncObject router, SturdyHttpHandlerFn handler, void *user_data);
/// Middleware answering 429 with Retry-After once one client address exceeds `rate_per_second` (bursts up to `burst`). `max_keys` 0: 10000.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_router_rate_limit(SturdyAsyncObject router, double rate_per_second, double burst, uint64_t max_keys);
/// Runs one request through the router synchronously (tests, in-process calls). Number: status. Fields: headers. Bytes: body (a streamed body is not collected).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_router_dispatch(SturdyAsyncObject router,
                                                              const char *method,
                                                              const char *target,
                                                              const char *remote_address,
                                                              const SturdyKeyValue *headers,
                                                              uint32_t header_count,
                                                              const uint8_t *body,
                                                              size_t body_size,
                                                              SturdyAsyncOp *out_op);

// ---- rate limiter and cookie jar ----------------------------------------------------------------

/// A keyed token bucket: each key may use `rate_per_second` operations per second on average, with bursts up to `burst`. Thread-safe; memory is
/// bounded by `max_keys` (0: 10000). Object "rate_limiter".
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rate_limiter_create(double rate_per_second, double burst, uint64_t max_keys, SturdyAsyncObject *out_limiter);
/// Takes `cost` tokens for `key` if available.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rate_limiter_try_acquire(SturdyAsyncObject limiter, const char *key, double cost, SturdyBool *out_acquired);
/// Milliseconds until `key` could take `cost` tokens (0 if it could now).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rate_limiter_retry_after_ms(SturdyAsyncObject limiter, const char *key, double cost, int64_t *out_ms);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rate_limiter_tracked_keys(SturdyAsyncObject limiter, uint64_t *out_keys);

/// One cookie (RFC 6265).
typedef struct SturdyCookie {
    const char *name;
    const char *value;
    /// Lowercase, no leading dot.
    const char *domain;
    /// null: "/".
    const char *path;
    /// The Domain attribute was given: subdomains receive it too. Off: only the exact host.
    SturdyBool domain_wide;
    /// Only sent over https.
    SturdyBool secure;
    SturdyBool http_only;
    /// Seconds since the Unix epoch; 0: a session cookie.
    int64_t expires_unix;
} SturdyCookie;

/// A thread-safe cookie store: a client fills it from `Set-Cookie` and sends matching cookies. A Domain attribute must cover the request
/// host and have at least two labels; IP hosts keep host-only cookies; the jar is capped (50 per domain, 3000 total). Object "cookie_jar".
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_cookie_jar_create(SturdyAsyncObject *out_jar);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_cookie_jar_add(SturdyAsyncObject jar, const SturdyCookie *cookie);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_cookie_jar_store_from_response(SturdyAsyncObject jar,
                                                                             const char *host,
                                                                             const char *path,
                                                                             SturdyBool https,
                                                                             const SturdyKeyValue *response_headers,
                                                                             uint32_t header_count);
/// "a=1; b=2" for the cookies that apply to a request (string-output convention; empty if none).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_cookie_jar_header_for(SturdyAsyncObject jar, const char *host, const char *path, SturdyBool https, char *buffer, size_t capacity, size_t *out_length);
/// Every stored cookie as a finished op's fields `name:N`, `value:N`, `domain:N`, `path:N`, `domain_wide:N`, `secure:N`, `http_only:N`, `expires:N` (N = 0, 1, ...).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_cookie_jar_all(SturdyAsyncObject jar, SturdyAsyncOp *out_op);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_cookie_jar_clear(SturdyAsyncObject jar);
/// The jar a client uses (shared, not a copy). `STURDY_ERROR_NOT_AVAILABLE` when cookies are off.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_http_client_cookie_jar(SturdyAsyncObject client, SturdyAsyncObject *out_jar);

// ---- WebSocket ----------------------------------------------------------------------------------

typedef struct SturdyWebSocketOptions {
    /// 0: 1 MiB. Bigger incoming messages close the socket with 1009.
    uint64_t max_message_bytes;
    /// 0: 4 MiB of unsent data before `send` fails with `STURDY_IO_LIMIT_EXCEEDED`.
    uint64_t max_queued_send_bytes;
    /// 0: 60 s without inbound traffic drops the connection (pings keep healthy idle links alive).
    int64_t idle_timeout_ms;
    /// Negotiate permessage-deflate (the inflated size is bounded by `max_message_bytes`).
    SturdyBool compression;
    /// Received messages buffered before reading pauses; 0: 16.
    uint64_t inbox_messages;
    /// Time allowed for the opening handshake; 0: 10 s.
    int64_t handshake_timeout_ms;
} SturdyWebSocketOptions;

typedef struct SturdyWebSocketClientOptions {
    SturdyWebSocketOptions socket;
    SturdyTlsClientOptions tls;
    const SturdyKeyValue *headers;
    uint32_t header_count;
    const char *const *subprotocols;
    uint32_t subprotocol_count;
    /// 0: 30 s for resolve + connect + TLS + upgrade.
    int64_t timeout_ms;
} SturdyWebSocketClientOptions;

typedef struct SturdyWebSocketServerOptions {
    const char *bind_address;
    uint16_t port;
    SturdyWebSocketOptions socket;
    /// Serve wss:// with `tls` instead of ws://.
    SturdyBool use_tls;
    SturdyTlsServerOptions tls;
    const char *const *allowed_origins;
    uint32_t allowed_origin_count;
    const char *const *paths;
    uint32_t path_count;
    const char *const *subprotocols;
    uint32_t subprotocol_count;
    /// 0: 1024.
    uint64_t max_connections;
    /// 0: 16 KiB.
    uint32_t max_request_header_bytes;
} SturdyWebSocketServerOptions;

/// Connects (`ws://` or `wss://`). Object "websocket". `options` may be null.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_websocket_connect(const char *url, const SturdyWebSocketClientOptions *options, SturdyAsyncOp *out_op);
/// Starts a WebSocket server. Object "ws_server" (finished op).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_websocket_server_listen(const SturdyWebSocketServerOptions *options, SturdyAsyncOp *out_op);
/// Waits for the next upgraded connection. Object "websocket".
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_websocket_accept(SturdyAsyncObject server, SturdyAsyncOp *out_op);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_websocket_server_port(SturdyAsyncObject server, uint16_t *out_port);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_websocket_server_close(SturdyAsyncObject server);
/// Queues a text message (UTF-8, `size` bytes; no terminator needed). The data is copied.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_websocket_send_text(SturdyAsyncObject socket, const char *text, size_t size, SturdyAsyncOp *out_op);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_websocket_send_binary(SturdyAsyncObject socket, const uint8_t *data, size_t size, SturdyAsyncOp *out_op);
/// Sends a ping (payload up to 125 bytes).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_websocket_ping(SturdyAsyncObject socket, const uint8_t *payload, size_t size, SturdyAsyncOp *out_op);
/// Next data message. Bytes: payload. Number: 1 for text, 0 for binary. Fails with `STURDY_IO_CLOSED` once the connection ended.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_websocket_receive(SturdyAsyncObject socket, SturdyAsyncOp *out_op);
/// Graceful close with an RFC 6455 code (1000 normal) and a reason of up to 123 bytes.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_websocket_close(SturdyAsyncObject socket, uint16_t code, const char *reason, SturdyAsyncOp *out_op);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_websocket_is_open(SturdyAsyncObject socket, SturdyBool *out_open);
/// Fields: `target`, `origin`, `subprotocol`, `header:<Name>` for each upgrade-request header, `peer` ("host:port"), the TLS fields over wss, and
/// once closed `close_code`, `close_reason` (a finished op).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_websocket_info(SturdyAsyncObject socket, SturdyAsyncOp *out_op);
/// Drops the connection without a closing handshake.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_websocket_abort(SturdyAsyncObject socket);

// ---- QUIC ---------------------------------------------------------------------------------------

/// Limits both QUIC endpoints advertise. Zero means the default noted.
typedef struct SturdyQuicLimits {
    /// 0: 30 s.
    int64_t idle_timeout_ms;
    /// Send keep-alives this often; 0: off. Keep it under the idle timeout and under your NAT's UDP timeout.
    int64_t keep_alive_ms;
    /// 0: 10 s.
    int64_t handshake_timeout_ms;
    /// Streams the peer may have open; 0: 100.
    uint32_t max_bidirectional_streams;
    uint32_t max_unidirectional_streams;
    /// Receive windows; 0: 256 KiB per stream, 2 MiB per connection. Memory is bounded by these.
    uint64_t stream_receive_window;
    uint64_t connection_receive_window;
    /// Do not offer unreliable datagrams.
    SturdyBool no_datagrams;
    /// Unacknowledged bytes one stream may buffer before `sturdy_quic_stream_send` waits; 0: 1 MiB.
    uint64_t stream_send_buffer;
    /// Datagrams buffered for `sturdy_quic_receive_datagram` / waiting to be sent; 0: 256 each.
    uint64_t datagram_receive_queue;
    uint64_t datagram_send_queue;
} SturdyQuicLimits;

typedef struct SturdyQuicClientOptions {
    SturdyQuicLimits limits;
    /// `alpn` is required.
    SturdyTlsClientOptions tls;
} SturdyQuicClientOptions;

typedef struct SturdyQuicServerOptions {
    SturdyQuicLimits limits;
    /// Certificate, key and `alpn` are required.
    SturdyTlsServerOptions tls;
    const char *bind_address;
    uint16_t port;
    /// 0: 1024.
    uint64_t max_connections;
    /// 0: 32.
    uint64_t max_connections_per_address;
    /// Skip the Retry round trip that proves client addresses are real (trusted networks only).
    SturdyBool no_address_validation;
} SturdyQuicServerOptions;

/// Connects and completes the TLS 1.3 handshake. Object "quic_conn". Datagrams and many streams, no head-of-line blocking.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_quic_connect(const char *host, uint16_t port, const SturdyQuicClientOptions *options, SturdyAsyncOp *out_op);
/// Starts a QUIC server. Object "quic_listener" (finished op).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_quic_listen(const SturdyQuicServerOptions *options, SturdyAsyncOp *out_op);
/// Next connection whose handshake completed. Object "quic_conn".
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_quic_accept(SturdyAsyncObject listener, SturdyAsyncOp *out_op);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_quic_listener_port(SturdyAsyncObject listener, uint16_t *out_port);
/// Counters as a finished op's fields: connections_accepted, retries_sent, rejected_limit, ...
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_quic_listener_metrics(SturdyAsyncObject listener, SturdyAsyncOp *out_op);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_quic_listener_stop(SturdyAsyncObject listener);
/// Opens a stream (waits if the peer's stream limit is reached). Object "quic_stream".
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_quic_open_stream(SturdyAsyncObject connection, SturdyBool bidirectional, SturdyAsyncOp *out_op);
/// Next stream the peer opened. Object "quic_stream".
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_quic_accept_stream(SturdyAsyncObject connection, SturdyAsyncOp *out_op);
/// Sends one unreliable datagram; it may be lost or reordered. `STURDY_ERROR_OUT_OF_RANGE` when larger than the current maximum,
/// `STURDY_ERROR_BUSY` when the send queue is full, `STURDY_ERROR_NOT_AVAILABLE` when the peer takes no datagrams.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_quic_send_datagram(SturdyAsyncObject connection, const uint8_t *data, size_t size);
/// Next received datagram. Bytes: the payload.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_quic_receive_datagram(SturdyAsyncObject connection, SturdyAsyncOp *out_op);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_quic_max_datagram_size(SturdyAsyncObject connection, size_t *out_size);
/// Closes the connection with an application error code (0 = clean).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_quic_close(SturdyAsyncObject connection, uint64_t error_code, const char *reason);
/// Finishes when the connection ends, for any reason. Number: the code. Text: the reason. Fields: `from_peer`, `application`, `timed_out` ("1"/"0").
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_quic_closed(SturdyAsyncObject connection, SturdyAsyncOp *out_op);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_quic_is_open(SturdyAsyncObject connection, SturdyBool *out_open);
/// Fields: `peer`, `local`, and once the handshake finished `protocol`, `alpn`, `peer_sha256`, `cipher` (a finished op).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_quic_info(SturdyAsyncObject connection, SturdyAsyncOp *out_op);
/// Fields (decimal): rtt_us, min_rtt_us, bytes_in_flight, cwnd, packets_lost, bytes_sent, bytes_received (a finished op).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_quic_stats(SturdyAsyncObject connection, SturdyAsyncOp *out_op);
/// Queues data on a stream; finishes once it fits under `stream_send_buffer` (so a slow peer paces the sender).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_quic_stream_send(SturdyAsyncObject stream, const uint8_t *data, size_t size, SturdyAsyncOp *out_op);
/// Ends the sending side cleanly after everything queued.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_quic_stream_finish(SturdyAsyncObject stream, SturdyAsyncOp *out_op);
/// 1..`max_bytes` bytes as they arrive. Bytes: empty means the peer finished. Reading is what grants the peer more credit.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_quic_stream_receive(SturdyAsyncObject stream, size_t max_bytes, SturdyAsyncOp *out_op);
/// Abruptly stops sending (the peer's reads fail with `error_code`) / asks the peer to stop sending.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_quic_stream_reset(SturdyAsyncObject stream, uint64_t error_code);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_quic_stream_stop_sending(SturdyAsyncObject stream, uint64_t error_code);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_quic_stream_id(SturdyAsyncObject stream, int64_t *out_id);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_quic_stream_is_bidirectional(SturdyAsyncObject stream, SturdyBool *out_bidirectional);

// ---- peer-to-peer, relay, NAT traversal ---------------------------------------------------------

typedef struct SturdyPeerOptions {
    /// Required: peers only talk to nodes with the same network id.
    const char *network_id;
    const char *display_name;
    /// Long-term identity (from `sturdy_tls_generate_identity`, persisted); both null: an ephemeral one.
    const char *identity_certificate_pem;
    const char *identity_private_key_pem;
    /// Do not accept inbound connections.
    SturdyBool no_listen;
    const char *bind_address;
    uint16_t port;
    /// 0: 64.
    uint64_t max_peers;
    /// 0: 1 MiB.
    uint64_t max_message_bytes;
    /// If non-empty, only these peer ids may connect or be connected to.
    const char *const *allowed_peers;
    uint32_t allowed_peer_count;
    SturdyBool no_peer_exchange;
    /// Announce on the local network (multicast + broadcast).
    SturdyBool lan_discovery;
    SturdyBool no_auto_connect;
    /// 0: 10 s.
    int64_t handshake_timeout_ms;
    /// Inbound links that may be mid-handshake at once; 0: 32.
    uint64_t max_pending_inbound;
    /// Keep-alive pings and the silence after which a link is dropped; 0: 15 s and 45 s.
    int64_t ping_interval_ms;
    int64_t idle_timeout_ms;
    /// Events buffered for `sturdy_peer_next_event`; 0: 1024.
    uint64_t event_queue;
    /// LAN discovery: UDP port (0: 47831), multicast group (null: "239.255.83.31") and announce period (0: 5 s).
    uint16_t discovery_port;
    const char *discovery_group;
    int64_t discovery_interval_ms;
} SturdyPeerOptions;

/// Starts a peer node: encrypted, mutually authenticated links with self-certifying ids. Object "peer"; text: our peer id.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_peer_start(const SturdyPeerOptions *options, SturdyAsyncOp *out_op);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_peer_id(SturdyAsyncObject peer, char *buffer, size_t capacity, size_t *out_length);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_peer_listen_port(SturdyAsyncObject peer, uint16_t *out_port);
/// The node's identity as a finished op: fields `certificate_pem`, `private_key_pem`, `sha256`. Persist it to keep the same id.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_peer_identity(SturdyAsyncObject peer, SturdyAsyncOp *out_op);
/// Dials a peer. `expected_id` non-null pins it (the link is refused if someone else answers). Fields of the linked peer: id, name,
/// address, inbound, listen_port.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_peer_connect(SturdyAsyncObject peer, const char *host, uint16_t port, const char *expected_id, SturdyAsyncOp *out_op);
/// Meets a peer through a relay when neither can be dialed. Both sides use the same `token` and opposite `dial`; the peer-to-peer TLS runs
/// through the relay end to end. `relay_tls` non-null: the hop to the relay itself uses TLS too.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_peer_connect_via_relay(SturdyAsyncObject peer,
                                                                     const char *relay_host,
                                                                     uint16_t relay_port,
                                                                     const char *token,
                                                                     SturdyBool dial,
                                                                     const char *expected_id,
                                                                     const SturdyTlsClientOptions *relay_tls,
                                                                     SturdyAsyncOp *out_op);
/// Sends a message on channel 0..0xFEFF to one peer.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_peer_send(SturdyAsyncObject peer, const char *peer_id, uint16_t channel, const uint8_t *data, size_t size, SturdyAsyncOp *out_op);
/// Sends to every connected peer, except `except_peer_id` when non-null (forwarding what that peer just sent). Number: how many links took it.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_peer_broadcast(SturdyAsyncObject peer, uint16_t channel, const uint8_t *data, size_t size, const char *except_peer_id, SturdyAsyncOp *out_op);
/// Next event. Number: 0 connected, 1 disconnected, 2 message, 3 discovered. Bytes: the message. Fields: peer, channel, name, address, reason, inbound.
/// Not consuming events eventually stalls the peers' readers.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_peer_next_event(SturdyAsyncObject peer, SturdyAsyncOp *out_op);
/// Connected peers as a finished op: fields `id:N`, `name:N`, `address:N`, `inbound:N`, `listen_port:N` for N = 0, 1, ...
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_peer_list(SturdyAsyncObject peer, SturdyAsyncOp *out_op);
/// Drops a peer; `reason` (null: "disconnected by application") is what the other side sees.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_peer_disconnect(SturdyAsyncObject peer, const char *peer_id, const char *reason);
/// Refuses the peer from now on and drops it if connected.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_peer_block(SturdyAsyncObject peer, const char *peer_id);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_peer_stop(SturdyAsyncObject peer);

typedef struct SturdyRelayOptions {
    const char *bind_address;
    uint16_t port;
    /// Wrap the hop to the relay in TLS (hides tokens and metadata from the network).
    SturdyBool use_tls;
    SturdyTlsServerOptions tls;
    /// 0: 1024 joined sessions / 1024 waiting connections / 16 waiting per address.
    uint64_t max_sessions;
    uint64_t max_waiting;
    uint64_t max_waiting_per_address;
    /// 0: 30 s a peer waits for its partner; 0: 120 s idle limit on a joined session.
    int64_t pair_timeout_ms;
    int64_t idle_timeout_ms;
    /// Cut a session after this many relayed bytes; 0: unlimited.
    uint64_t max_session_bytes;
    /// Longest rendezvous token accepted; 0: 128.
    uint64_t max_token_bytes;
} SturdyRelayOptions;

/// Lets the relay authenticate clients. Called on a network thread (answer quickly) with the rendezvous token and the client's address; return
/// non-zero to accept, zero to refuse. `user_data` must stay valid until the relay is released.
typedef SturdyBool(STURDY_ABI_CALL *SturdyRelayAuthorizeFn)(void *user_data, const char *token, const char *client_address);

/// Starts a rendezvous relay: pairs two connections that name the same token and forwards opaque bytes. It cannot read the peers' traffic
/// when they run TLS through it. Object "relay_server". `authorize` may be null (any token is accepted).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_relay_server_start(const SturdyRelayOptions *options, SturdyRelayAuthorizeFn authorize, void *user_data, SturdyAsyncObject *out_relay);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_relay_server_port(SturdyAsyncObject relay, uint16_t *out_port);
/// Counters as a finished op's fields: sessions_started, sessions_active, waiting, bytes_relayed, rejected, timed_out.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_relay_server_metrics(SturdyAsyncObject relay, SturdyAsyncOp *out_op);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_relay_server_stop(SturdyAsyncObject relay);
/// A fresh unguessable rendezvous token (32 hex characters).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_relay_random_token(char *buffer, size_t capacity, size_t *out_length);
/// Connects to a relay and waits for the partner. Object "tcp" connected to the partner: start TLS on it before sending anything private.
/// `relay_tls` non-null: TLS to the relay itself. `timeout_ms` 0: 35 s.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_relay_connect(const char *host,
                                                            uint16_t port,
                                                            const char *token,
                                                            SturdyBool dial,
                                                            const SturdyTlsClientOptions *relay_tls,
                                                            int64_t timeout_ms,
                                                            SturdyAsyncOp *out_op);

/// Router port-mapping options. Zero means the default noted.
typedef struct SturdyPortMapOptions {
    /// Router address; null: the default gateway (found on Linux only).
    const char *gateway;
    /// 0: one hour.
    int64_t lifetime_seconds;
    /// 0: the same number as the internal port.
    uint16_t external_port;
    /// Per method; 0: 3 s.
    int64_t timeout_ms;
    /// Bit set: 1 PCP, 2 NAT-PMP, 4 UPnP. 0: all three, in that order.
    uint32_t methods;
    /// 0: 5351.
    uint16_t gateway_port;
    /// UPnP discovery target; null: the SSDP multicast group.
    const char *ssdp_host;
    /// 0: 1900.
    uint16_t ssdp_port;
} SturdyPortMapOptions;

/// Asks the router to forward a public port to this machine (PCP, NAT-PMP or UPnP IGD). Object "mapping". Number: granted lifetime in
/// seconds (0: permanent — remove it yourself). Fields: external_host, external_port, method, gateway. Renew before half the lifetime.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_nat_map_port(SturdyBool tcp, uint16_t internal_port, const SturdyPortMapOptions *options, SturdyAsyncOp *out_op);
/// Removes a mapping made by `sturdy_nat_map_port`.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_nat_unmap_port(SturdyAsyncObject mapping, const SturdyPortMapOptions *options, SturdyAsyncOp *out_op);
/// The default gateway's address ("" when it cannot be determined).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_nat_default_gateway(char *buffer, size_t capacity, size_t *out_length);
/// UDP hole punching: both peers call this at once with the other's candidate addresses ("host:port") and a shared secret. Text/number: the
/// candidate that answered; keep using the same socket afterwards. Fails with `STURDY_IO_TIMED_OUT` (typical of symmetric NATs: use a relay).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_nat_punch_hole(SturdyAsyncObject udp_socket,
                                                             const char *const *candidates,
                                                             uint32_t candidate_count,
                                                             const char *shared_secret,
                                                             int64_t timeout_ms,
                                                             SturdyAsyncOp *out_op);

// ---- files, watching, processes -----------------------------------------------------------------

typedef enum SturdyFileMode {
    STURDY_FILE_READ = 1,
    STURDY_FILE_WRITE = 2,
    /// Create the file if missing (needs write or append).
    STURDY_FILE_CREATE = 4,
    STURDY_FILE_TRUNCATE = 8,
    /// Every write goes to the end.
    STURDY_FILE_APPEND = 16,
    /// Create, failing if it exists (atomic).
    STURDY_FILE_CREATE_NEW = 32,
    STURDY_FILE_MODE_FORCE_U32 = 0x7fffffff
} SturdyFileMode;

/// Opens a file for streaming and random access. Object "file". `mode` is a bit set of `SturdyFileMode`. Positional reads and writes use
/// io_uring on Linux when available; nothing occupies a worker thread while the kernel works.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_file_open(const char *path, uint32_t mode, SturdyAsyncOp *out_op);
/// Reads up to `max_bytes` at the cursor (advancing it). Bytes: empty at end of file.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_file_read(SturdyAsyncObject file, size_t max_bytes, SturdyAsyncOp *out_op);
/// Reads at `offset` without touching the cursor.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_file_read_at(SturdyAsyncObject file, uint64_t offset, size_t max_bytes, SturdyAsyncOp *out_op);
/// Reads from the cursor to the end; fails with `STURDY_IO_INVALID_ARGUMENT` if more than `max_bytes` remain.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_file_read_to_end(SturdyAsyncObject file, size_t max_bytes, SturdyAsyncOp *out_op);
/// Writes all of `data` at the cursor. Number: bytes written.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_file_write(SturdyAsyncObject file, const uint8_t *data, size_t size, SturdyAsyncOp *out_op);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_file_write_at(SturdyAsyncObject file, uint64_t offset, const uint8_t *data, size_t size, SturdyAsyncOp *out_op);
/// Moves the cursor (`origin`: 0 start, 1 current, 2 end). Number: the new position.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_file_seek(SturdyAsyncObject file, int64_t offset, int32_t origin, SturdyAsyncOp *out_op);
/// Number: the size in bytes.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_file_size(SturdyAsyncObject file, SturdyAsyncOp *out_op);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_file_set_len(SturdyAsyncObject file, uint64_t length, SturdyAsyncOp *out_op);
/// Flushes to stable storage (fsync, or fdatasync when `data_only`).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_file_sync(SturdyAsyncObject file, SturdyBool data_only, SturdyAsyncOp *out_op);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_file_close(SturdyAsyncObject file);

typedef struct SturdyWatchOptions {
    SturdyBool recursive;
    /// Bursts of writes within this window become one event; 0: 50 ms.
    int64_t debounce_ms;
    /// Use the portable polling backend even where the OS offers events.
    SturdyBool force_polling;
    /// The polling backend's scan period; 0: 250 ms.
    int64_t poll_interval_ms;
    /// Events buffered before an overflow event is reported; 0: 4096.
    uint64_t max_pending_events;
} SturdyWatchOptions;

/// Watches a path for changes (inotify on Linux, polling elsewhere). Object "watcher". `options` may be null.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_watch_path(const char *path, const SturdyWatchOptions *options, SturdyAsyncObject *out_watcher);
/// Whether the OS's event API is used (false: polling).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_watch_uses_native_backend(SturdyAsyncObject watcher, SturdyBool *out_native);
/// The remaining events as a "stream" object; each item is `sturdy_frames_pack` of {kind as decimal text, path, old_path, "1"/"0" for is_directory}.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_watch_events_stream(SturdyAsyncObject watcher, SturdyAsyncObject *out_stream);
/// Next change. Number: 0 created, 1 modified, 2 removed, 3 renamed, 4 overflow (rescan). Text: path. Fields: old_path, is_directory.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_watch_next(SturdyAsyncObject watcher, SturdyAsyncOp *out_op);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_watch_close(SturdyAsyncObject watcher);

typedef struct SturdyProcessOptions {
    /// Executable name (PATH lookup when it has no directory) or path.
    const char *program;
    const char *const *args;
    uint32_t arg_count;
    /// null: inherit.
    const char *working_directory;
    /// Added to (or, with `clear_environment`, replacing) the environment.
    const SturdyKeyValue *environment;
    uint32_t environment_count;
    SturdyBool clear_environment;
    /// Terminate the child when its object is released while it still runs.
    SturdyBool kill_on_release;
    /// What the child's standard streams connect to (`SturdyStdioMode`; 0 is a pipe). For `sturdy_process_spawn`; `sturdy_process_run`
    /// always pipes what it collects. A stream that is not a pipe cannot be read or written.
    uint32_t stdin_mode;
    uint32_t stdout_mode;
    uint32_t stderr_mode;
} SturdyProcessOptions;

typedef enum SturdyStdioMode {
    STURDY_STDIO_PIPE = 0,
    /// The null device (reads end at once, writes vanish).
    STURDY_STDIO_NULL = 1,
    /// Shared with this process.
    STURDY_STDIO_INHERIT = 2,
    STURDY_STDIO_MODE_FORCE_U32 = 0x7fffffff
} SturdyStdioMode;

/// Runs a program to completion, feeding `stdin_data` and collecting stdout/stderr (bounded; the child is killed past `max_output_bytes`
/// — 0: 16 MiB — or `timeout_ms` — 0: no limit). Bytes: stdout. Text: stderr. Number: exit code (the signal number if signalled).
/// Fields: `signaled`, `success`.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_process_run(const SturdyProcessOptions *options,
                                                          const uint8_t *stdin_data,
                                                          size_t stdin_size,
                                                          int64_t timeout_ms,
                                                          uint64_t max_output_bytes,
                                                          SturdyAsyncOp *out_op);
/// Starts a child (standard streams per the options, piped by default). Object "process".
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_process_spawn(const SturdyProcessOptions *options, SturdyAsyncObject *out_process);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_process_write_stdin(SturdyAsyncObject process, const uint8_t *data, size_t size, SturdyAsyncOp *out_op);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_process_close_stdin(SturdyAsyncObject process);
/// Bytes: up to `max_bytes` from the child's stdout / stderr (empty at end).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_process_read_stdout(SturdyAsyncObject process, size_t max_bytes, SturdyAsyncOp *out_op);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_process_read_stderr(SturdyAsyncObject process, size_t max_bytes, SturdyAsyncOp *out_op);
/// Number: exit code (the signal number if signalled). Fields: `signaled`, `success`, `signal`.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_process_wait(SturdyAsyncObject process, SturdyAsyncOp *out_op);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_process_id(SturdyAsyncObject process, int64_t *out_id);
/// Asks the child to exit (SIGTERM / a close request); `sturdy_process_kill` forces it.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_process_request_exit(SturdyAsyncObject process);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_process_kill(SturdyAsyncObject process);

// ---- data parallelism (Rayon) and thread pools --------------------------------------------------

/// Body of `sturdy_par_for`: called once per index, on any worker thread. Must not unwind.
typedef void(STURDY_ABI_CALL *SturdyParForFn)(void *user_data, uint64_t index);
/// Body of `sturdy_par_for_chunks`: called with consecutive `[begin, end)` ranges.
typedef void(STURDY_ABI_CALL *SturdyParChunkFn)(void *user_data, uint64_t begin, uint64_t end);

/// Element type for `sturdy_par_sort`.
typedef enum SturdyNumericType {
    STURDY_NUMERIC_F32 = 0,
    STURDY_NUMERIC_F64 = 1,
    STURDY_NUMERIC_I32 = 2,
    STURDY_NUMERIC_I64 = 3,
    STURDY_NUMERIC_U32 = 4,
    STURDY_NUMERIC_U64 = 5,
    STURDY_NUMERIC_TYPE_FORCE_U32 = 0x7fffffff
} SturdyNumericType;

/// Runs `body` for every index in `[0, count)` across the worker pool and returns when all are done (the caller helps, so it never
/// deadlocks the pool). `min_chunk` is the smallest run of indices handed to one task (0/1: let the engine decide). Calling it from inside
/// a body is fine.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_par_for(uint64_t count, uint64_t min_chunk, SturdyParForFn body, void *user_data);
/// Runs `body` over consecutive ranges of at most `chunk` indices (`chunk` must be positive).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_par_for_chunks(uint64_t count, uint64_t chunk, SturdyParChunkFn body, void *user_data);
/// Sorts `count` elements of `type` in place, ascending, in parallel.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_par_sort(SturdyNumericType type, void *data, uint64_t count);
/// Parallel sums. Float sums use SIMD and may differ from a sequential sum by rounding.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_par_sum_f32(const float *data, uint64_t count, float *out_sum);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_par_sum_f64(const double *data, uint64_t count, double *out_sum);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_par_sum_i64(const int64_t *data, uint64_t count, int64_t *out_sum);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_par_sum_u64(const uint64_t *data, uint64_t count, uint64_t *out_sum);
/// Parallel minimum and maximum. `STURDY_ERROR_OUT_OF_RANGE` when `count` is 0.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_par_min_max_f32(const float *data, uint64_t count, float *out_min, float *out_max);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_par_min_max_f64(const double *data, uint64_t count, double *out_min, double *out_max);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_par_min_max_i64(const int64_t *data, uint64_t count, int64_t *out_min, int64_t *out_max);

/// Creates a separate worker pool (Rayon's `ThreadPoolBuilder`): work run through it stays on its own threads, so a long job cannot
/// starve the engine's scheduler. `threads` 0: the machine's core count. Object "pool"; released objects shut their threads down.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_pool_create(uint32_t threads, const char *name, SturdyAsyncObject *out_pool);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_pool_threads(SturdyAsyncObject pool, uint32_t *out_threads);
/// `sturdy_par_for` on the pool's own threads.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_pool_par_for(SturdyAsyncObject pool, uint64_t count, uint64_t min_chunk, SturdyParForFn body, void *user_data);
/// Runs `task` on the pool and waits for it (anything it parallelizes stays on the pool).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_pool_run(SturdyAsyncObject pool, SturdyTaskFn task, void *user_data);

// ---- whole-file helpers, directories ------------------------------------------------------------

/// Reads a whole file on the IO lane. Bytes: the content; `STURDY_IO_INVALID_ARGUMENT` when it is larger than `max_bytes` (0: unlimited).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_fs_read_file(const char *path, uint64_t max_bytes, SturdyAsyncOp *out_op);
/// Reads `byte_count` bytes at `offset` (fewer at the end of the file). Bytes: the content.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_fs_read_range(const char *path, uint64_t offset, uint64_t byte_count, SturdyAsyncOp *out_op);
/// Creates or replaces the file with `data`, or appends to it.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_fs_write_file(const char *path, const uint8_t *data, size_t size, SturdyBool append, SturdyAsyncOp *out_op);
/// Number: the size in bytes.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_fs_size(const char *path, SturdyAsyncOp *out_op);
/// Number: 1 if the path exists, else 0.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_fs_exists(const char *path, SturdyAsyncOp *out_op);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_fs_create_directories(const char *path, SturdyAsyncOp *out_op);
/// Number: 1 if something was removed.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_fs_remove_file(const char *path, SturdyAsyncOp *out_op);
/// Removes a directory and everything in it. Number: 1 if something was removed.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_fs_remove_directory(const char *path, SturdyAsyncOp *out_op);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_fs_copy(const char *source, const char *destination, SturdyAsyncOp *out_op);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_fs_rename(const char *source, const char *destination, SturdyAsyncOp *out_op);
/// Entry paths of a directory. Bytes: the paths as packed frames (`sturdy_frames_count` / `sturdy_frames_get`). Number: how many.
/// At most `max_entries` (0: 4096); more fail with `STURDY_IO_INVALID_ARGUMENT`.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_fs_list(const char *path, uint64_t max_entries, SturdyBool recursive, SturdyAsyncOp *out_op);
/// Walks a directory entry by entry. Object "dir_iter".
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_dir_iter_create(const char *path, SturdyBool recursive, SturdyAsyncObject *out_iter);
/// Number: 1 and text: the next path, or number 0 at the end.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_dir_iter_next(SturdyAsyncObject iter, SturdyAsyncOp *out_op);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_file_is_open(SturdyAsyncObject file, SturdyBool *out_open);

/// A read-only view of bytes.
typedef struct SturdyBytesView {
    const uint8_t *data;
    size_t size;
} SturdyBytesView;

/// Several byte strings in one: a 32-bit little-endian count, then each as a 32-bit little-endian length and its bytes. Used where an
/// operation or stream item carries more than one value. Packs `count` views (bytes-output convention: null buffer to learn the size).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_frames_pack(const SturdyBytesView *frames, uint32_t count, uint8_t *buffer, size_t capacity, size_t *out_length);
/// How many frames `packed` holds; `STURDY_ERROR_INVALID_ARGUMENT` when it is malformed.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_frames_count(const uint8_t *packed, size_t size, uint32_t *out_count);
/// Frame `index` (bytes-output convention).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_frames_get(const uint8_t *packed, size_t size, uint32_t index, uint8_t *buffer, size_t capacity, size_t *out_length);

// ---- generic byte streams: copy, buffer, frame --------------------------------------------------
//
// Readers: "tcp", "file", "pipe_end", "memory_reader", "process" (stdout or stderr). Writers: "tcp", "file", "pipe_end", "memory_writer",
// "process" (stdin). A `SturdyProcessStream` says which pipe of a "process" is meant and is ignored for every other kind.

typedef enum SturdyProcessStream {
    STURDY_PROCESS_STDOUT = 0,
    STURDY_PROCESS_STDERR = 1,
    STURDY_PROCESS_STDIN = 2,
    STURDY_PROCESS_STREAM_FORCE_U32 = 0x7fffffff
} SturdyProcessStream;

typedef struct SturdyCopyOptions {
    /// 0: 64 KiB.
    uint64_t chunk_bytes;
    /// Stop after this many bytes; 0: until the reader ends.
    uint64_t limit;
    /// Shut the writer down (close a TCP write side, sync a file, close a process's stdin) when done.
    SturdyBool shutdown_writer;
} SturdyCopyOptions;

/// Copies until the reader ends, overlapping each read with the previous write. Number: bytes copied.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_io_copy(SturdyAsyncObject reader,
                                                      SturdyProcessStream reader_stream,
                                                      SturdyAsyncObject writer,
                                                      SturdyProcessStream writer_stream,
                                                      const SturdyCopyOptions *options,
                                                      SturdyAsyncOp *out_op);
/// Bytes: everything until the reader ends; `STURDY_IO_LIMIT_EXCEEDED` past `max_bytes` (0: unlimited).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_io_read_to_end(SturdyAsyncObject reader, SturdyProcessStream stream, uint64_t max_bytes, SturdyAsyncOp *out_op);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_io_write_all(SturdyAsyncObject writer, SturdyProcessStream stream, const uint8_t *data, size_t size, SturdyAsyncOp *out_op);

/// A reader over a copy of `data`. Object "memory_reader".
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_memory_reader_create(const uint8_t *data, size_t size, SturdyAsyncObject *out_reader);
/// A writer that collects what it is given. Object "memory_writer".
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_memory_writer_create(SturdyAsyncObject *out_writer);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_memory_writer_bytes(SturdyAsyncObject writer, uint8_t *buffer, size_t capacity, size_t *out_length);
/// Two connected in-memory ends ("pipe_end"): what one writes the other reads. `chunks`: messages buffered per direction (0: 8).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_memory_pipe_create(uint64_t chunks, SturdyAsyncObject *out_end_a, SturdyAsyncObject *out_end_b);

/// Adds read-ahead to a reader (lines, delimiters, exact counts). One operation at a time per object. Object "buffered_reader".
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_buffered_reader_create(SturdyAsyncObject reader, SturdyProcessStream stream, uint64_t chunk_bytes, SturdyAsyncObject *out_reader);
/// Bytes: up to `max_bytes` (empty at the end).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_buffered_read_some(SturdyAsyncObject reader, uint64_t max_bytes, SturdyAsyncOp *out_op);
/// Bytes: exactly `count`; `STURDY_IO_UNEXPECTED_EOF` when the stream ends first.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_buffered_read_exact(SturdyAsyncObject reader, uint64_t count, SturdyAsyncOp *out_op);
/// Number 1 and bytes: up to and including `delimiter`; number 0 at a clean end of stream; `STURDY_IO_LIMIT_EXCEEDED` past `max_bytes`.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_buffered_read_until(SturdyAsyncObject reader, const char *delimiter, uint64_t max_bytes, SturdyAsyncOp *out_op);
/// Number 1 and text: one line without its terminator (LF or CRLF); number 0 at a clean end of stream. `max_bytes` 0: 64 KiB.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_buffered_read_line(SturdyAsyncObject reader, uint64_t max_bytes, SturdyAsyncOp *out_op);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_buffered_reader_buffered(SturdyAsyncObject reader, uint64_t *out_bytes);
/// Batches small writes. Object "buffered_writer". `capacity` 0: 16 KiB.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_buffered_writer_create(SturdyAsyncObject writer, SturdyProcessStream stream, uint64_t capacity, SturdyAsyncObject *out_writer);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_buffered_write(SturdyAsyncObject writer, const uint8_t *data, size_t size, SturdyAsyncOp *out_op);
/// Sends what is pending.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_buffered_flush(SturdyAsyncObject writer, SturdyAsyncOp *out_op);
/// Flushes, then shuts the underlying writer down.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_buffered_shutdown(SturdyAsyncObject writer, SturdyAsyncOp *out_op);

typedef enum SturdyFrameCodec {
    /// A 4-byte big-endian length prefix, then the frame.
    STURDY_FRAME_LENGTH_DELIMITED = 0,
    /// One line per frame (no newline inside a frame).
    STURDY_FRAME_LINES = 1,
    STURDY_FRAME_CODEC_FORCE_U32 = 0x7fffffff
} SturdyFrameCodec;

/// Messages over a byte stream. `io` must read and write ("tcp", "file", "pipe_end"). `max_frame_bytes` 0: 8 MiB (64 KiB for lines).
/// Object "framed".
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_framed_create(SturdyAsyncObject io, SturdyFrameCodec codec, uint64_t max_frame_bytes, SturdyAsyncObject *out_framed);
/// Number 1 and bytes: the next frame; number 0 at a clean end of stream.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_framed_next(SturdyAsyncObject framed, SturdyAsyncOp *out_op);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_framed_send(SturdyAsyncObject framed, const uint8_t *data, size_t size, SturdyAsyncOp *out_op);
/// The remaining frames as a "stream" object (do not call `sturdy_framed_next` meanwhile).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_framed_stream(SturdyAsyncObject framed, SturdyAsyncObject *out_stream);

// ---- cancellation -------------------------------------------------------------------------------

/// A cancellation source and the tokens it hands out: cancel once, and everything armed on a token reacts. Objects "cancel_source" / "cancel_token".
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_cancel_source_create(SturdyAsyncObject *out_source);
/// Cancels. `out_first` (may be null) says whether this call was the first.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_cancel_source_cancel(SturdyAsyncObject source, SturdyBool *out_first);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_cancel_source_is_cancelled(SturdyAsyncObject source, SturdyBool *out_cancelled);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_cancel_source_token(SturdyAsyncObject source, SturdyAsyncObject *out_token);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_cancel_token_is_cancelled(SturdyAsyncObject token, SturdyBool *out_cancelled);
/// Finishes (OK) when the token is cancelled, at once if it already is.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_cancel_token_wait(SturdyAsyncObject token, SturdyAsyncOp *out_op);
/// Cancelling `token` cancels `op`.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_op_link_cancel(SturdyAsyncOp op, SturdyAsyncObject token);
/// A new op that finishes as `op` does, or fails with `STURDY_IO_TIMED_OUT` after `timeout_ms` — cancelling `op` then. Cancelling the new op cancels `op`.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_op_with_timeout(SturdyAsyncOp op, int64_t timeout_ms, SturdyAsyncOp *out_op);

// ---- message channels and synchronization (Tokio `sync`) ----------------------------------------
//
// Messages are byte strings. Waiting costs no thread. A "permit" or a guard unlocks when released — explicitly, or when its object *and* the op
// that produced it are both released.

/// Result of a non-blocking send or receive.
typedef enum SturdyTryStatus {
    STURDY_TRY_OK = 0,
    /// Full (send) / empty (receive): try again later.
    STURDY_TRY_WOULD_BLOCK = 1,
    STURDY_TRY_CLOSED = 2,
    STURDY_TRY_STATUS_FORCE_U32 = 0x7fffffff
} SturdyTryStatus;

/// Bounded multi-producer channel holding up to `capacity` messages (at least 1). Objects "channel_sender" / "channel_receiver". It closes when
/// the last sender is released or `sturdy_channel_close` is called on either end; buffered messages are still delivered.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_channel_create(uint64_t capacity, SturdyAsyncObject *out_sender, SturdyAsyncObject *out_receiver);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_channel_sender_clone(SturdyAsyncObject sender, SturdyAsyncObject *out_sender);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_channel_receiver_clone(SturdyAsyncObject receiver, SturdyAsyncObject *out_receiver);
/// Finishes once the message is buffered or handed to a receiver (waits while the channel is full); `STURDY_IO_CLOSED` when closed.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_channel_send(SturdyAsyncObject sender, const uint8_t *data, size_t size, SturdyAsyncOp *out_op);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_channel_try_send(SturdyAsyncObject sender, const uint8_t *data, size_t size, SturdyTryStatus *out_status);
/// Number 1 and bytes: the next message; number 0 once the channel is closed and drained.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_channel_recv(SturdyAsyncObject receiver, SturdyAsyncOp *out_op);
/// Takes a buffered message if there is one: `out_status` says whether, and on `STURDY_TRY_OK` `out_op` is a finished op whose bytes are the message
/// (otherwise `out_op` is the zero handle).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_channel_try_recv(SturdyAsyncObject receiver, SturdyAsyncOp *out_op, SturdyTryStatus *out_status);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_channel_close(SturdyAsyncObject end);

/// One-shot value hand-off. Objects "oneshot_sender" / "oneshot_receiver". A sender released without sending fails the receiver with `STURDY_IO_CLOSED`.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_oneshot_create(SturdyAsyncObject *out_sender, SturdyAsyncObject *out_receiver);
/// `out_first` (may be null) says whether this call set the value.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_oneshot_send(SturdyAsyncObject sender, const uint8_t *data, size_t size, SturdyBool *out_first);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_oneshot_fail(SturdyAsyncObject sender, const char *message, SturdyBool *out_first);
/// Bytes: the value. A receiver can be waited on once.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_oneshot_recv(SturdyAsyncObject receiver, SturdyAsyncOp *out_op);

/// A single value many tasks observe. Objects "watch_sender" / "watch_receiver"; each receiver tracks what it has seen on its own.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_watch_value_create(const uint8_t *initial, size_t size, SturdyAsyncObject *out_sender, SturdyAsyncObject *out_receiver);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_watch_value_send(SturdyAsyncObject sender, const uint8_t *data, size_t size);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_watch_value_subscribe(SturdyAsyncObject sender, SturdyAsyncObject *out_receiver);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_watch_value_receiver_clone(SturdyAsyncObject receiver, SturdyAsyncObject *out_receiver);
/// The current value (bytes-output convention); `_and_update` also marks it seen.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_watch_value_borrow(SturdyAsyncObject receiver, uint8_t *buffer, size_t capacity, size_t *out_length);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_watch_value_borrow_and_update(SturdyAsyncObject receiver, uint8_t *buffer, size_t capacity, size_t *out_length);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_watch_value_has_changed(SturdyAsyncObject receiver, SturdyBool *out_changed);
/// Finishes when the value changed since this receiver last looked; `STURDY_IO_CLOSED` once the sender is gone and nothing new remains.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_watch_value_changed(SturdyAsyncObject receiver, SturdyAsyncOp *out_op);

/// Every receiver sees every message; one that falls `capacity` behind is told how many it missed. Objects "broadcast_sender" / "broadcast_receiver".
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_broadcast_create(uint64_t capacity, SturdyAsyncObject *out_sender, SturdyAsyncObject *out_receiver);
/// `out_receivers` (may be null): the number of live receivers.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_broadcast_send(SturdyAsyncObject sender, const uint8_t *data, size_t size, uint64_t *out_receivers);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_broadcast_subscribe(SturdyAsyncObject sender, SturdyAsyncObject *out_receiver);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_broadcast_receiver_clone(SturdyAsyncObject receiver, SturdyAsyncObject *out_receiver);
/// Number 0 and bytes: a message; number 1 and field `skipped`: this receiver lagged; number 2: the sender is gone. Cannot be cancelled.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_broadcast_recv(SturdyAsyncObject receiver, SturdyAsyncOp *out_op);

/// A counting semaphore. Object "semaphore".
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_semaphore_create(uint64_t permits, SturdyAsyncObject *out_semaphore);
/// Waits for `count` permits. Object "permit". `STURDY_IO_CLOSED` if the semaphore closes first.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_semaphore_acquire(SturdyAsyncObject semaphore, uint64_t count, SturdyAsyncOp *out_op);
/// `out_permit` receives the zero handle when the permits are not available.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_semaphore_try_acquire(SturdyAsyncObject semaphore, uint64_t count, SturdyAsyncObject *out_permit);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_semaphore_add_permits(SturdyAsyncObject semaphore, uint64_t count);
/// Fails every waiter and every future acquire.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_semaphore_close(SturdyAsyncObject semaphore);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_semaphore_available(SturdyAsyncObject semaphore, uint64_t *out_permits);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_semaphore_is_closed(SturdyAsyncObject semaphore, SturdyBool *out_closed);
/// Returns the permits now.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_permit_release(SturdyAsyncObject permit);
/// Keeps the permits consumed forever (they are never returned).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_permit_forget(SturdyAsyncObject permit);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_permit_count(SturdyAsyncObject permit, uint64_t *out_count);

/// An async mutex / read-write lock protecting a byte-string value. Objects "async_mutex" / "async_rwlock".
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_async_mutex_create(const uint8_t *initial, size_t size, SturdyAsyncObject *out_mutex);
/// Waits for exclusive access. Object "mutex_guard".
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_async_mutex_lock(SturdyAsyncObject mutex, SturdyAsyncOp *out_op);
/// `out_guard` receives the zero handle when the mutex is held.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_async_mutex_try_lock(SturdyAsyncObject mutex, SturdyAsyncObject *out_guard);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_async_rwlock_create(const uint8_t *initial, size_t size, SturdyAsyncObject *out_lock);
/// Many readers or one writer; waiters queue in order, so a waiting writer is not starved. Objects "rwlock_read_guard" / "rwlock_write_guard".
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_async_rwlock_read(SturdyAsyncObject lock, SturdyAsyncOp *out_op);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_async_rwlock_write(SturdyAsyncObject lock, SturdyAsyncOp *out_op);
/// The protected value (bytes-output convention).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_guard_get(SturdyAsyncObject guard, uint8_t *buffer, size_t capacity, size_t *out_length);
/// Replaces the value (mutex and write guards only).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_guard_set(SturdyAsyncObject guard, const uint8_t *data, size_t size);
/// Unlocks now.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_guard_release(SturdyAsyncObject guard);

/// A wake-up signal with at most one stored permit. Object "notify".
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_notify_create(SturdyAsyncObject *out_notify);
/// Finishes when notified; a `sturdy_notify_one` that happened earlier with nobody waiting is consumed first.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_notify_notified(SturdyAsyncObject notify, SturdyAsyncOp *out_op);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_notify_one(SturdyAsyncObject notify);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_notify_waiters(SturdyAsyncObject notify);
/// A rendezvous of `parties` callers. Object "barrier"; `sturdy_barrier_wait` has number 1 for exactly one of them (the last to arrive).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_barrier_create(uint64_t parties, SturdyAsyncObject *out_barrier);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_barrier_wait(SturdyAsyncObject barrier, SturdyAsyncOp *out_op);

// ---- tasks --------------------------------------------------------------------------------------

/// Where a task's result is written from inside its callback (copied immediately).
typedef struct SturdyTaskOutput {
    /// Engine-private; do not touch.
    void *internal;
} SturdyTaskOutput;

/// Sets a task's result: a number, bytes and text; a non-null, non-empty `error` fails the task with that message.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_task_output_set(SturdyTaskOutput *output, int64_t number, const uint8_t *bytes, size_t size, const char *text, const char *error);

/// The work of a task, run on a worker thread. `cancel_token` (a "cancel_token", valid only during the call) turns cancelled when the task's op is
/// cancelled or its join set aborted: poll `sturdy_cancel_token_is_cancelled` to stop early. Fill `output` before returning. Must not unwind.
typedef void(STURDY_ABI_CALL *SturdyTaskWorkFn)(void *user_data, SturdyAsyncObject cancel_token, SturdyTaskOutput *output);

typedef enum SturdyTaskLane {
    /// The worker pool, for short work.
    STURDY_LANE_LIGHT = 0,
    /// The worker pool, for long work.
    STURDY_LANE_HEAVY = 1,
    /// The bounded blocking-IO lane, for work that waits on the OS.
    STURDY_LANE_BLOCKING = 2,
    STURDY_TASK_LANE_FORCE_U32 = 0x7fffffff
} SturdyTaskLane;

/// Runs `work` and reports its result as an op: number, bytes and text as set; a task error fails the op. `user_data` must stay valid until the
/// task finishes. Cancelling the op sets the token the work polls.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_task_spawn(SturdyTaskWorkFn work, void *user_data, SturdyTaskLane lane, SturdyAsyncOp *out_op);
/// Same, on a custom pool (`sturdy_pool_create`).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_task_spawn_on(SturdyAsyncObject pool, SturdyTaskWorkFn work, void *user_data, SturdyAsyncOp *out_op);

/// A dynamic set of tasks joined in completion order. Object "join_set".
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_join_set_create(SturdyAsyncObject *out_set);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_join_set_spawn(SturdyAsyncObject set, SturdyTaskWorkFn work, void *user_data, SturdyTaskLane lane);
/// Finishes with the next task to complete. Field `outcome` is "ok", "failed" (field `error` says why) or "empty" (nothing left); number, bytes
/// and text are the task's.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_join_set_join_next(SturdyAsyncObject set, SturdyAsyncOp *out_op);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_join_set_len(SturdyAsyncObject set, uint64_t *out_len);
/// Sets the cancel token of every running task in the set.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_join_set_abort_all(SturdyAsyncObject set);

/// Tasks that run only on the thread that pumps the set. Object "local_set".
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_local_set_create(SturdyAsyncObject *out_set);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_local_set_spawn(SturdyAsyncObject set, SturdyTaskWorkFn work, void *user_data, SturdyAsyncOp *out_op);
/// Runs queued tasks on the calling thread until none are left. `out_ran` (may be null): how many.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_local_set_run_pending(SturdyAsyncObject set, uint64_t *out_ran);
/// Runs queued tasks on the calling thread until `op` finishes (blocks).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_local_set_block_on(SturdyAsyncObject set, SturdyAsyncOp op);

/// A named thread that runs submitted work one at a time, in order. Object "dedicated_thread".
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_dedicated_thread_create(const char *name, SturdyAsyncObject *out_thread);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_dedicated_thread_run(SturdyAsyncObject thread, SturdyTaskWorkFn work, void *user_data, SturdyAsyncOp *out_op);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_dedicated_thread_pin_to_core(SturdyAsyncObject thread, uint32_t core_index, SturdyBool *out_pinned);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_dedicated_thread_pin_to_fastest_core(SturdyAsyncObject thread, SturdyBool *out_pinned);

/// A value that follows the flow of work: tasks spawned while it is bound inherit it. Object "task_local".
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_task_local_create(SturdyAsyncObject *out_local);
/// Runs `body` with `value` bound.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_task_local_scope(SturdyAsyncObject local, const uint8_t *value, size_t size, SturdyTaskFn body, void *user_data);
/// The bound value (bytes-output convention); `STURDY_ERROR_NOT_AVAILABLE` when none is bound here.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_task_local_get(SturdyAsyncObject local, uint8_t *buffer, size_t capacity, size_t *out_length);

/// Queues `fn` for the engine's main thread (run when it pumps). `user_data` must stay valid until `fn` has run.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_main_thread_run(SturdyTaskFn fn, void *user_data);
/// Runs the queued main-thread work on the calling thread.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_main_thread_pump(void);
/// Installs a callback run (on the posting thread) after every queued job, so a loop that blocks waiting for events can wake and pump. Null removes it.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_main_thread_set_wake_hook(SturdyTaskFn hook, void *user_data);

// ---- runtime, topology, timers, signals ---------------------------------------------------------

/// Starts the worker pool (0 workers: one per hardware thread). The engine starts it on first use; call this only to choose the size
/// first, or in a program that does not run the engine.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_scheduler_initialize(uint32_t workers);
/// Stops the worker pool. The engine owns it: only a standalone program should call this.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_scheduler_shutdown(void);
/// Tunes the blocking-IO lane (0 workers: automatic; 0 `max_pending`: 1024). `out_applied` says whether it took effect (false once it started).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_io_lane_configure(uint32_t workers, uint32_t max_pending, SturdyBool *out_applied);
/// Fields `backend`, `workers`, `pending`, `capacity` (a finished op).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_io_lane_stats(SturdyAsyncOp *out_op);
/// Sets the number of network reactor threads. `out_applied` says whether it took effect (false once the reactor is running).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_network_reactor_configure(uint32_t threads, SturdyBool *out_applied);
/// Logical (or physical) cores ranked fastest first (bytes-output convention in `uint32_t` units: `out_count` always receives the number).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_topology_ranked_cores(SturdyBool physical, uint32_t *buffer, size_t capacity, size_t *out_count);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_thread_pin_current(uint32_t core_index, SturdyBool *out_pinned);

/// Finishes at an absolute wall-clock time (milliseconds since the Unix epoch), at once if it has passed.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_timer_sleep_until(int64_t unix_ms, SturdyAsyncOp *out_op);
/// A periodic timer that does not drift. Object "interval"; `sturdy_interval_tick` finishes at each period boundary.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_interval_create(int64_t period_ms, SturdyAsyncObject *out_interval);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_interval_tick(SturdyAsyncObject interval, SturdyAsyncOp *out_op);
/// Number: the first of `signals` (SIGINT, SIGTERM, ...) delivered to the process.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_signal_wait(const int32_t *signals, uint32_t count, SturdyAsyncOp *out_op);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_signal_ctrl_c(SturdyAsyncOp *out_op);

// ---- streams of byte messages (the `Stream<T>` pipeline) ----------------------------------------
//
// A "stream" is consumed by the combinator or sink that takes it: using it afterwards fails with `STURDY_ERROR_INVALID_ARGUMENT`. Callbacks
// run on whichever thread completed the previous stage; keep them short. Sinks other than `sturdy_stream_next` also stop when their op is
// cancelled (as the next item arrives).

/// Where a stream callback writes the item it produces (copied immediately).
typedef struct SturdyBytesSink {
    /// Engine-private; do not touch.
    void *internal;
} SturdyBytesSink;
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_bytes_sink_set(SturdyBytesSink *sink, const uint8_t *data, size_t size);

typedef void(STURDY_ABI_CALL *SturdyStreamMapFn)(void *user_data, const uint8_t *data, size_t size, SturdyBytesSink *out);
/// Returns non-zero to keep the item.
typedef SturdyBool(STURDY_ABI_CALL *SturdyStreamPredicateFn)(void *user_data, const uint8_t *data, size_t size);
/// Returns non-zero to emit what was written to `out`, zero to drop the item.
typedef SturdyBool(STURDY_ABI_CALL *SturdyStreamFilterMapFn)(void *user_data, const uint8_t *data, size_t size, SturdyBytesSink *out);
typedef void(STURDY_ABI_CALL *SturdyStreamEachFn)(void *user_data, const uint8_t *data, size_t size);
typedef void(STURDY_ABI_CALL *SturdyStreamFoldFn)(void *user_data, const uint8_t *accumulator, size_t accumulator_size, const uint8_t *item, size_t item_size, SturdyBytesSink *out_accumulator);
/// Called for each pull on a blocking-lane thread (it may block). Write the next item to `out` and return non-zero, or return zero to end the stream.
typedef SturdyBool(STURDY_ABI_CALL *SturdyStreamSourceFn)(void *user_data, SturdyBytesSink *out);

/// Sources. Every callback's `user_data` must stay valid until the stream is finished with.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_stream_from_channel(SturdyAsyncObject receiver, SturdyAsyncObject *out_stream);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_stream_of_items(const SturdyBytesView *items, uint32_t count, SturdyAsyncObject *out_stream);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_stream_empty(SturdyAsyncObject *out_stream);
/// Items are 8-byte little-endian steady-clock nanoseconds, one per period.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_stream_interval(int64_t period_ms, SturdyAsyncObject *out_stream);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_stream_generate(SturdyStreamSourceFn source, void *user_data, SturdyAsyncObject *out_stream);
/// Adapters. Each takes (consumes) its input stream(s) and returns a new one.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_stream_map(SturdyAsyncObject stream, SturdyStreamMapFn fn, void *user_data, SturdyAsyncObject *out_stream);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_stream_filter(SturdyAsyncObject stream, SturdyStreamPredicateFn pred, void *user_data, SturdyAsyncObject *out_stream);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_stream_filter_map(SturdyAsyncObject stream, SturdyStreamFilterMapFn fn, void *user_data, SturdyAsyncObject *out_stream);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_stream_inspect(SturdyAsyncObject stream, SturdyStreamEachFn fn, void *user_data, SturdyAsyncObject *out_stream);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_stream_take(SturdyAsyncObject stream, uint64_t count, SturdyAsyncObject *out_stream);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_stream_skip(SturdyAsyncObject stream, uint64_t count, SturdyAsyncObject *out_stream);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_stream_take_while(SturdyAsyncObject stream, SturdyStreamPredicateFn pred, void *user_data, SturdyAsyncObject *out_stream);
/// Items become frames {index as 8-byte little-endian, item}.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_stream_enumerate(SturdyAsyncObject stream, SturdyAsyncObject *out_stream);
/// Items become packed frames of up to `count` items; the `_timeout` form also emits a partial batch once `max_wait_ms` passed since its first item.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_stream_chunks(SturdyAsyncObject stream, uint64_t count, SturdyAsyncObject *out_stream);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_stream_chunks_timeout(SturdyAsyncObject stream, uint64_t count, int64_t max_wait_ms, SturdyAsyncObject *out_stream);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_stream_chain(SturdyAsyncObject first, SturdyAsyncObject second, SturdyAsyncObject *out_stream);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_stream_merge(SturdyAsyncObject first, SturdyAsyncObject second, SturdyAsyncObject *out_stream);
/// Items become frames {a, b}.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_stream_zip(SturdyAsyncObject first, SturdyAsyncObject second, SturdyAsyncObject *out_stream);
/// Runs `fn` on the worker pool for up to `concurrency` items at once (0: twice the worker count); `ordered` keeps the input order.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_stream_map_concurrent(SturdyAsyncObject stream, SturdyStreamMapFn fn, void *user_data, uint64_t concurrency, SturdyBool ordered, SturdyAsyncObject *out_stream);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_stream_throttle(SturdyAsyncObject stream, int64_t period_ms, SturdyAsyncObject *out_stream);
/// An item that takes longer than `limit_ms` fails the next pull with `STURDY_IO_TIMED_OUT`.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_stream_timeout_each(SturdyAsyncObject stream, int64_t limit_ms, SturdyAsyncObject *out_stream);
/// Sinks. Number 1 and bytes: the next item; number 0 at the end. (Not consuming; cannot be cancelled — close the source to stop it.)
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_stream_next(SturdyAsyncObject stream, SturdyAsyncOp *out_op);
/// Drains the stream. Bytes: the items as packed frames. Number: how many.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_stream_collect(SturdyAsyncObject stream, SturdyAsyncOp *out_op);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_stream_for_each(SturdyAsyncObject stream, SturdyStreamEachFn fn, void *user_data, SturdyAsyncOp *out_op);
/// Bytes: the final accumulator.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_stream_fold(SturdyAsyncObject stream, const uint8_t *initial, size_t initial_size, SturdyStreamFoldFn fn, void *user_data, SturdyAsyncOp *out_op);
/// Number: how many items.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_stream_count(SturdyAsyncObject stream, SturdyAsyncOp *out_op);
/// Number 1 and bytes: the last item; number 0 for an empty stream.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_stream_last(SturdyAsyncObject stream, SturdyAsyncOp *out_op);
/// Sends every item into a channel (does not close it).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_stream_forward(SturdyAsyncObject stream, SturdyAsyncObject sender, SturdyAsyncOp *out_op);

// ---- more data parallelism ----------------------------------------------------------------------

typedef SturdyBool(STURDY_ABI_CALL *SturdyParPredicateFn)(void *user_data, uint64_t index);
typedef int64_t(STURDY_ABI_CALL *SturdyParMapI64Fn)(void *user_data, uint64_t index);
typedef int64_t(STURDY_ABI_CALL *SturdyParReduceI64Fn)(void *user_data, int64_t a, int64_t b);
typedef double(STURDY_ABI_CALL *SturdyParMapF64Fn)(void *user_data, uint64_t index);
typedef double(STURDY_ABI_CALL *SturdyParReduceF64Fn)(void *user_data, double a, double b);
/// Returns non-zero when the element at `a` sorts before the one at `b`.
typedef SturdyBool(STURDY_ABI_CALL *SturdyParLessFn)(void *user_data, const void *a, const void *b);
/// Body of `sturdy_par_scope`; `scope` ("par_scope") is valid until `sturdy_par_scope` returns.
typedef void(STURDY_ABI_CALL *SturdyParScopeFn)(void *user_data, SturdyAsyncObject scope);

/// The threads a parallel call can use right now.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_par_num_threads(uint32_t *out_threads);
/// Runs `a` and `b` in parallel and returns when both are done.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_par_join(SturdyTaskFn a, void *a_user_data, SturdyTaskFn b, void *b_user_data);
/// Runs `body` with a scope; every task spawned on the scope finishes before this returns.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_par_scope(SturdyParScopeFn body, void *user_data);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_par_scope_spawn(SturdyAsyncObject scope, SturdyTaskFn fn, void *user_data);
/// Calls `body(begin)` for every window start in `[0, count - window]`.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_par_for_windows(uint64_t count, uint64_t window, SturdyParForFn body, void *user_data);
/// Parallel predicates over `[0, count)`.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_par_any(uint64_t count, SturdyParPredicateFn pred, void *user_data, SturdyBool *out_result);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_par_all(uint64_t count, SturdyParPredicateFn pred, void *user_data, SturdyBool *out_result);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_par_count(uint64_t count, SturdyParPredicateFn pred, void *user_data, uint64_t *out_count);
/// The lowest index for which `pred` holds (-1: none) / any such index.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_par_find_first(uint64_t count, SturdyParPredicateFn pred, void *user_data, int64_t *out_index);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_par_find_any(uint64_t count, SturdyParPredicateFn pred, void *user_data, int64_t *out_index);
/// Maps every index and combines the results with an associative `reduce` that has `identity`.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_par_map_reduce_i64(uint64_t count, SturdyParMapI64Fn map, int64_t identity, SturdyParReduceI64Fn reduce, void *user_data, int64_t *out_result);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_par_map_reduce_f64(uint64_t count, SturdyParMapF64Fn map, double identity, SturdyParReduceF64Fn reduce, void *user_data, double *out_result);
/// Sorts `count` elements of `element_size` bytes in place with `less`; `stable` keeps equal elements in order.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_par_sort_by(void *data, uint64_t count, uint64_t element_size, SturdyBool stable, SturdyParLessFn less, void *user_data);

typedef enum SturdyReduction {
    STURDY_REDUCE_SUM = 0,
    STURDY_REDUCE_PRODUCT = 1,
    STURDY_REDUCE_MIN = 2,
    STURDY_REDUCE_MAX = 3,
    STURDY_REDUCTION_FORCE_U32 = 0x7fffffff
} SturdyReduction;

/// The result of `sturdy_par_reduce`: the field matching the element type (f32 and f64 use `f64`, i32 and i64 use `i64`, u32 and u64 use `u64`;
/// 32-bit sums are accumulated in 64 bits).
typedef struct SturdyNumericValue {
    double f64;
    int64_t i64;
    uint64_t u64;
} SturdyNumericValue;

/// Reduces a typed array in parallel. `out_has_value` is false for an empty array with min/max.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_par_reduce(SturdyNumericType type, SturdyReduction reduction, const void *data, uint64_t count, SturdyNumericValue *out_value, SturdyBool *out_has_value);

// ---- shared-state primitives: blocking mutex, SPSC ring, Arc, Promise, execution senders -------------------------------------
//
// The engine's own `Mutex<T>`, `SpscRingBuffer<T>`, `Arc<T>`, `Promise<T>` and `Execution` layer, specialized to byte strings so that code in
// any language can use the same primitive the C++ code does. (Rust, Java and C# have their own mutexes and reference counts; these are for
// state that must be shared *with the engine and with other languages*, and they show up in the profiler like the C++ ones.)

/// A blocking mutex around a byte-string value, named for the profiler. Object "sync_mutex". It blocks the calling thread: never lock it on
/// a network or timer thread, never hold it across a wait, and release a guard on the thread that locked it. (`sturdy_async_mutex_*` waits
/// without a thread.)
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_sync_mutex_create(const uint8_t *initial, size_t size, const char *debug_name, SturdyAsyncObject *out_mutex);
/// Blocks until the lock is free. Object "sync_guard": read and replace the value with `sturdy_guard_get` / `sturdy_guard_set`, unlock with
/// `sturdy_guard_release`.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_sync_mutex_lock(SturdyAsyncObject mutex, SturdyAsyncObject *out_guard);
/// `out_guard` receives the zero handle when the lock is held.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_sync_mutex_try_lock(SturdyAsyncObject mutex, SturdyAsyncObject *out_guard);

typedef enum SturdyRingStatus {
    STURDY_RING_OK = 0,
    /// A push found no room / a pop found nothing.
    STURDY_RING_FULL = 1,
    STURDY_RING_EMPTY = 2,
    /// The item is larger than the ring's slot size.
    STURDY_RING_TOO_LARGE = 3,
    STURDY_RING_STATUS_FORCE_U32 = 0x7fffffff
} SturdyRingStatus;

/// A wait-free single-producer single-consumer ring of byte messages. Object "spsc_ring". Exactly one thread may push and exactly one
/// (possibly another) may pop. Items are at most `max_item_bytes` (rounded up to 32, 128, 512, 2 Ki, 8 Ki or 64 Ki; 64 Ki is the limit); the
/// capacity (1..16 Mi items) is rounded up to a power of two.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_ring_create(uint64_t capacity, uint64_t max_item_bytes, SturdyAsyncObject *out_ring);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_ring_try_push(SturdyAsyncObject ring, const uint8_t *data, size_t size, SturdyRingStatus *out_status);
/// Pops the oldest item into `buffer`, which must hold at least `sturdy_ring_max_item_bytes` (a smaller one is refused before anything is
/// popped). `out_length` receives the item's size. `out_status` is `STURDY_RING_EMPTY` when there was nothing.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_ring_try_pop(SturdyAsyncObject ring, uint8_t *buffer, size_t capacity, size_t *out_length, SturdyRingStatus *out_status);
/// Pops up to `max_items` (0: all) as a finished op: bytes are the items as packed frames (`sturdy_frames_count` / `sturdy_frames_get`), number is how many.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_ring_drain(SturdyAsyncObject ring, uint64_t max_items, SturdyAsyncOp *out_op);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_ring_size(SturdyAsyncObject ring, uint64_t *out_size);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_ring_capacity(SturdyAsyncObject ring, uint64_t *out_capacity);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_ring_max_item_bytes(SturdyAsyncObject ring, uint64_t *out_bytes);

/// Frees a foreign pointer owned by an arc. Runs once, when the last reference goes away, on whichever thread dropped it.
typedef void(STURDY_ABI_CALL *SturdyArcDestroyFn)(void *pointer);

/// A shared, reference-counted value: every clone is another handle to the same data, which is destroyed with the last one. Object "arc".
/// This one holds a copy of `data` (immutable).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_arc_create(const uint8_t *data, size_t size, SturdyAsyncObject *out_arc);
/// An arc around a pointer of yours: share one native object (or a language runtime's handle to it) between languages and threads, with
/// `destroy` called exactly once when the last handle is released. `destroy` may be null.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_arc_create_foreign(void *pointer, SturdyArcDestroyFn destroy, SturdyAsyncObject *out_arc);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_arc_clone(SturdyAsyncObject arc, SturdyAsyncObject *out_arc);
/// How many references exist right now (a snapshot).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_arc_use_count(SturdyAsyncObject arc, uint64_t *out_count);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_arc_ptr_eq(SturdyAsyncObject a, SturdyAsyncObject b, SturdyBool *out_same);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_arc_bytes(SturdyAsyncObject arc, uint8_t *buffer, size_t capacity, size_t *out_length);
/// The foreign pointer (null for a bytes arc).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_arc_pointer(SturdyAsyncObject arc, void **out_pointer);

/// The producing half of an operation: something other than the engine finishes `out_future` by calling `sturdy_promise_set_*`. Object
/// "promise"; `out_future` is an ordinary op (wait on it, attach a callback, link or time it out). Only the first completion wins; a promise
/// released while pending fails its future with `STURDY_IO_CLOSED`.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_promise_create(SturdyAsyncObject *out_promise, SturdyAsyncOp *out_future);
/// Completes the future with a number, bytes and text. `out_first` (may be null) says whether this call completed it.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_promise_set_value(SturdyAsyncObject promise, int64_t number, const uint8_t *data, size_t size, const char *text, SturdyBool *out_first);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_promise_set_error(SturdyAsyncObject promise, SturdyIoError code, const char *message, SturdyBool *out_first);
/// Completes the future as cancelled.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_promise_cancel(SturdyAsyncObject promise, SturdyBool *out_first);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_promise_is_completed(SturdyAsyncObject promise, SturdyBool *out_completed);
/// An already-finished op (Tokio's `ready`): useful to answer an operation-shaped API without work.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_op_ready(int64_t number, const uint8_t *data, size_t size, const char *text, SturdyAsyncOp *out_op);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_op_failed(SturdyIoError code, const char *message, SturdyAsyncOp *out_op);

/// What the previous stage of an execution chain produced.
typedef struct SturdyTaskInput {
    int64_t number;
    const uint8_t *bytes;
    size_t size;
    const char *text;
} SturdyTaskInput;

/// A later stage of an execution chain: gets the previous stage's result and writes its own (see `sturdy_task_output_set`).
typedef void(STURDY_ABI_CALL *SturdyTaskThenFn)(void *user_data, SturdyAsyncObject cancel_token, const SturdyTaskInput *input, SturdyTaskOutput *output);

/// Lazy descriptions of work that compose and run later (the `Execution` layer). Object "exec_sender"; a sender may be started any number of
/// times. The `user_data` of every stage must stay valid until the sender is released and no run of it is still going.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_exec_just(SturdyTaskWorkFn work, void *user_data, SturdyTaskLane lane, SturdyAsyncObject *out_sender);
/// A sender that runs `then` on `lane` with the result of `sender`. A failure upstream skips it and propagates.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_exec_then(SturdyAsyncObject sender, SturdyTaskThenFn then, void *user_data, SturdyTaskLane lane, SturdyAsyncObject *out_sender);
/// Starts the chain. The op carries the last stage's number, bytes and text; cancelling it sets the token every stage receives.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_exec_submit(SturdyAsyncObject sender, SturdyAsyncOp *out_op);
/// Starts the chain and blocks for it; `out_op` is a finished op (OK, or failed with the stage's error). Never call it from a worker thread.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_exec_sync_wait(SturdyAsyncObject sender, SturdyAsyncOp *out_op);

// ---- scripts ------------------------------------------------------------------------------------------------------------------
//
// A *script* is a unit of game logic -- a module (see `SturdyGameModule`) -- written in any language, running next to scripts in other
// languages in one game. Where its code comes from depends on the language:
//
//  * Compiled languages (Rust, Java, C#, C++, Zig, Go ...): fill a `SturdyScriptInstance` with your callbacks and make a module of it with
//    `sturdy_script_module_create_native`. Nothing is interpreted.
//  * Interpreted languages (JavaScript, Lua, Python ...): the *application* brings the interpreter. Register a `SturdyScriptLanguage` adapter;
//    its `load` turns source text or bytecode into a `SturdyScriptInstance` whose callbacks run the script. The engine ships no interpreter,
//    only this seam; a script then loads by name (`sturdy_script_module_create`, `sturdy_script_load`) or by file extension.
//
// What a script may do: everything this header offers, with the `SturdyEngine` handle its callbacks receive. `update` runs at the engine's
// update boundary, when nothing else touches the world, so a script may spawn and destroy entities, change components and register systems
// directly rather than through command buffers.
//
// **Threading.** Every callback of every script runs with one lock held (the script lock): an interpreter that is not thread-safe never sees
// two threads at once. `start`, `update`, `on_message`, `call` and `stop` run on the thread that drives the engine's updates; `request_render_frame`
// may run on a render thread (it takes the same lock). A script that needs parallelism is a native module, which is never serialized.
//
// **Reload.** `sturdy_script_reload` loads the new version first (a parse error leaves the old one running), then asks the old one for its state
// (`save_state`), stops it, gives the state to the new one (`restore_state`) and starts it.
//
// **Hosting calls.** Scripts talk to the host application and to each other through byte strings: named host functions
// (`sturdy_script_register_host_function`), calls by script and function name (`sturdy_script_call`), and messages (`sturdy_script_send`,
// topics with `sturdy_script_publish` / `sturdy_script_subscribe`; delivered at the next update boundary, in send order). An adapter exposes
// those to its language however suits it.

/// Describes where a script comes from. Strings are copied unless noted.
typedef struct SturdyScriptSource {
    /// Set to `sizeof(SturdyScriptSource)`.
    uint32_t struct_size;
    uint32_t reserved;
    /// Unique, non-empty. The script is a module of this name.
    const char *name;
    /// The language adapter ("lua", "js"). Null or empty: chosen from `path`'s extension.
    const char *language;
    /// A file the adapter may read, and the extension that picks a language. May be null.
    const char *path;
    /// The source text or bytecode. Empty (null): the adapter loads `path`.
    const uint8_t *code;
    size_t code_size;
    /// Adapter-specific settings (a module root, strict mode, ...). May be null.
    const SturdyKeyValue *options;
    uint32_t option_count;
} SturdyScriptSource;

/// One engine update as a script sees it.
typedef struct SturdyScriptTick {
    double delta_seconds;
    double elapsed_seconds;
    uint64_t tick;
} SturdyScriptTick;

/// A message between scripts. Valid only during `on_message`.
typedef struct SturdyScriptMessage {
    /// The sending script; empty when the host application sent it.
    const char *from;
    const char *topic;
    const uint8_t *payload;
    size_t payload_size;
} SturdyScriptMessage;

/// A running script: callbacks plus the pointer they work on. Every callback may be null (a no-op). Fill it in `SturdyScriptLanguage::load`, or
/// pass it to `sturdy_script_module_create_native`. Callbacks must not unwind.
typedef struct SturdyScriptInstance {
    /// Set to `sizeof(SturdyScriptInstance)`.
    uint32_t struct_size;
    uint32_t reserved;
    /// Passed to every callback below.
    void *user_data;
    /// Runs once when the script starts. Return `STURDY_FALSE` to abort the load; write the reason to `error` (see `sturdy_bytes_sink_set`).
    SturdyBool(STURDY_ABI_CALL *start)(SturdyEngine engine, void *user_data, SturdyBytesSink *error);
    /// Runs once per engine update, at the update boundary, in module start order.
    void(STURDY_ABI_CALL *update)(SturdyEngine engine, const SturdyScriptTick *tick, void *user_data);
    /// Contributes to a frame exactly like `SturdyGameLogic::request_render_frame`. May run on a render thread.
    SturdyBool(STURDY_ABI_CALL *request_render_frame)(SturdyEngine engine, SturdySurface surface, const SturdyFrameInput *input, SturdyFrame frame, void *user_data);
    /// Runs once when the script is unloaded or replaced, after `save_state`.
    void(STURDY_ABI_CALL *stop)(SturdyEngine engine, void *user_data);
    /// Hot reload: write the state to hand to the replacement into `out` and return `STURDY_TRUE`, or return `STURDY_FALSE` for none.
    SturdyBool(STURDY_ABI_CALL *save_state)(void *user_data, SturdyBytesSink *out);
    /// Receives the previous version's state before `start`. Return `STURDY_FALSE` to refuse it (the reload fails and the script stays unloaded).
    SturdyBool(STURDY_ABI_CALL *restore_state)(void *user_data, const uint8_t *state, size_t size);
    /// Calls a function the script exposes. Write the result to `result` (or the reason to `error`) and return whether it worked.
    SturdyBool(STURDY_ABI_CALL *call)(void *user_data, const char *function, const uint8_t *args, size_t args_size, SturdyBytesSink *result, SturdyBytesSink *error);
    /// A message sent to this script or published on a topic it subscribed to.
    void(STURDY_ABI_CALL *on_message)(void *user_data, const SturdyScriptMessage *message);
    /// Releases `user_data`, exactly once, after `stop` (or if the script never started).
    void(STURDY_ABI_CALL *destroy)(void *user_data);
    /// Per-entity use (appended in ABI 0.58; a caller built against 0.57 leaves these three out and its `struct_size` says so). `sturdy_script_attach` gave the
    /// script an entity, with the bytes the caller chose: return `STURDY_FALSE` to refuse it (write the reason to `error`) and nothing is attached. After a hot
    /// reload the engine attaches every entity again with the same bytes before the new version's first update.
    SturdyBool(STURDY_ABI_CALL *attach)(SturdyEngine engine, SturdyEntity entity, const uint8_t *args, size_t args_size, void *user_data, SturdyBytesSink *error);
    /// The entity is no longer attached: detached on request, destroyed, or the script is being unloaded or replaced. The entity may already be dead.
    void(STURDY_ABI_CALL *detach)(SturdyEngine engine, SturdyEntity entity, void *user_data);
    /// Runs once per update for every attached entity, after `update`, at the update boundary.
    void(STURDY_ABI_CALL *update_entity)(SturdyEngine engine, SturdyEntity entity, const SturdyScriptTick *tick, void *user_data);
} SturdyScriptInstance;

/// A language adapter an application registers to run scripts in an interpreter it provides.
typedef struct SturdyScriptLanguage {
    /// Set to `sizeof(SturdyScriptLanguage)`.
    uint32_t struct_size;
    uint32_t reserved;
    /// The name `SturdyScriptSource::language` refers to. Copied.
    const char *name;
    /// File extensions with the dot (".lua") that select this language. May be null.
    const char *const *extensions;
    uint32_t extension_count;
    void *user_data;
    /// Parses or compiles `source` into `out_instance` (struct_size set by you). Return `STURDY_FALSE` with the reason in `error` when it does
    /// not load. The instance must not start running yet. Called with the script lock held.
    SturdyBool(STURDY_ABI_CALL *load)(void *user_data, const SturdyScriptSource *source, SturdyScriptInstance *out_instance, SturdyBytesSink *error);
    /// Releases `user_data` once the adapter is unregistered and every script it loaded is gone. May be null.
    void(STURDY_ABI_CALL *destroy)(void *user_data);
} SturdyScriptLanguage;

/// Registers a language adapter for the whole process (before the runtime starts, or while it runs).
/// @return `STURDY_ERROR_INVALID_ARGUMENT` when a language of that name already exists; nothing is taken then (you keep `user_data`).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_script_language_register(const SturdyScriptLanguage *language);
/// Forgets a language. Scripts already running keep working until they are unloaded.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_script_language_unregister(const char *name);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_script_language_count(uint32_t *out_count);
/// The name of language `index` (string-output convention).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_script_language_name(uint32_t index, char *buffer, size_t capacity, size_t *out_length);

/// A host function: scripts call it by name with a byte string and get a byte string back. Write the result to `result` (or the reason to
/// `error`) and return whether it worked. May be called on any thread a script runs on.
typedef SturdyBool(STURDY_ABI_CALL *SturdyScriptHostFn)(void *user_data, const uint8_t *args, size_t args_size, SturdyBytesSink *result, SturdyBytesSink *error);
/// Registers `function` under `name` for the whole process. `destroy` (may be null) releases `user_data` when the function is unregistered.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_script_register_host_function(const char *name, SturdyScriptHostFn function, void *user_data, void(STURDY_ABI_CALL *destroy)(void *user_data));
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_script_unregister_host_function(const char *name);
/// Calls a host function (what an adapter does on a script's behalf). Returns a finished op: bytes on success, a failure otherwise.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_script_call_host_function(const char *name, const uint8_t *args, size_t args_size, SturdyAsyncOp *out_op);

/// A script as a module: where it comes from and where it sits in the start order.
typedef struct SturdyScriptModuleDesc {
    /// Set to `sizeof(SturdyScriptModuleDesc)`.
    uint32_t struct_size;
    uint32_t reserved;
    SturdyScriptSource source;
    /// Modules that must start before this one (and shut down after it).
    const char *const *after;
    uint32_t after_count;
    /// Nonzero: the script may supply the scene for a frame; zero (the usual): it never replaces the scene.
    SturdyBool contributes_scene;
} SturdyScriptModuleDesc;

/// Makes the module for a script that loads through a registered language adapter when the game starts. Pass it to `sturdy_runtime_run_modules` or
/// `sturdy_module_request_load`, or release it with `sturdy_script_module_discard` if you never will. The strings inside `out_module` stay valid until then.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_script_module_create(const SturdyScriptModuleDesc *desc, SturdyGameModule *out_module);

/// A script built from callbacks directly (no language adapter): the way compiled languages write scripts.
typedef struct SturdyNativeScriptDesc {
    /// Set to `sizeof(SturdyNativeScriptDesc)`.
    uint32_t struct_size;
    uint32_t reserved;
    const char *name;
    /// Copied; its `destroy` runs exactly once.
    SturdyScriptInstance instance;
    const char *const *after;
    uint32_t after_count;
    SturdyBool contributes_scene;
} SturdyNativeScriptDesc;

STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_script_module_create_native(const SturdyNativeScriptDesc *desc, SturdyGameModule *out_module);
/// Destroys a module made by the functions above that was never handed to the engine.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_script_module_discard(SturdyGameModule *module);

/// `sturdy_script_module_create` and `sturdy_module_request_load` in one step: adds a script to the running game at the next update boundary.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_script_load(SturdyEngine engine, const SturdyScriptModuleDesc *desc);
/// Hot reload (see above). Takes effect at the next update boundary; a parse error is reported at once. Failures after that are reported through
/// `sturdy_module_take_failure`.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_script_reload(SturdyEngine engine, const SturdyScriptSource *source);
/// Hot reload of a script built from callbacks: `instance` replaces the running one.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_script_reload_native(SturdyEngine engine, const char *name, const SturdyScriptInstance *instance);
/// Removes a script (as `sturdy_module_request_unload`).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_script_unload(SturdyEngine engine, const char *name);

/// Attaches `entity` to the script `name`: the script now runs for it every update (its `update_entity` callback), until `sturdy_script_detach`, until the
/// entity is destroyed (the engine notices and detaches it), or until the script is unloaded. One loaded script, many entities: this is how "this goblin runs
/// this behaviour" is expressed. `args` (may be null with `args_size` 0) is handed to the script's `attach` callback and kept, so a hot reload can attach the entity
/// to the new version with the same bytes; an encoded `Value` is the usual choice (see Foundation/Value.hpp).
/// @return `STURDY_ERROR_ENTITY_NOT_ALIVE` for a dead entity; `STURDY_ERROR_NOT_AVAILABLE` when no such script is loaded, it is unhealthy, it does not support
///         entities, the entity is already attached to it, or it refused the entity (the reason is in the error message).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_script_attach(SturdyEngine engine, const char *name, SturdyEntity entity, const uint8_t *args, size_t args_size);
/// Detaches `entity` from the script `name` (the script's `detach` callback runs). `STURDY_ERROR_NOT_AVAILABLE` when it was not attached.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_script_detach(SturdyEngine engine, const char *name, SturdyEntity entity);
/// Detaches `entity` from every script it is attached to (a game does this just before destroying it if it wants its scripts told first). `out_count` receives
/// how many there were; it may be null.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_script_detach_all(SturdyEngine engine, SturdyEntity entity, uint32_t *out_count);
/// How many entities are attached to the script `name`, and entity `index` of them (in the order they were attached).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_script_attached_count(SturdyEngine engine, const char *name, uint32_t *out_count);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_script_attached_entity(SturdyEngine engine, const char *name, uint32_t index, SturdyEntity *out_entity);

/// Describes a registered host function as data, so an editor, a script or another language can list what it can call and the engine can check calls.
/// `signature_json` is `{"doc": "...", "params": [{"name": "amount", "type": "int", "doc": "..."}], "returns": "map"}`; types are `any`, `nil`, `bool`, `int`,
/// `float`, `number` (int or float), `string`, `bytes`, `array`, `map`. Arguments are then a `Value` map keyed by parameter name (see Foundation/Value.hpp).
/// The description replaces an earlier one and does not by itself make calls checked: it is information (a function registered with the C++ `add_described_function`
/// is checked). `STURDY_ERROR_NOT_AVAILABLE` when no function of that name is registered; `STURDY_ERROR_INVALID_ARGUMENT` for malformed JSON.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_script_describe_host_function(const char *name, const char *signature_json);
/// How many host functions are registered, the name of function `index` (alphabetical, string-output convention), and one's signature JSON (`{}` when it has
/// none; `STURDY_ERROR_NOT_AVAILABLE` for an unknown name).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_script_host_function_count(uint32_t *out_count);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_script_host_function_name(uint32_t index, char *buffer, size_t capacity, size_t *out_length);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_script_host_function_signature(const char *name, char *buffer, size_t capacity, size_t *out_length);

/// Declares a signal: a named event with a payload shape (the same signature JSON; `returns` is ignored). Scripts subscribe to its name with `sturdy_script_subscribe`
/// and are sent payloads by `sturdy_script_emit_signal`, which checks them. `STURDY_ERROR_INVALID_ARGUMENT` when the name is taken or the JSON is malformed.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_script_declare_signal(const char *name, const char *signature_json);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_script_remove_signal(const char *name);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_script_signal_count(uint32_t *out_count);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_script_signal_name(uint32_t index, char *buffer, size_t capacity, size_t *out_length);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_script_signal_signature(const char *name, char *buffer, size_t capacity, size_t *out_length);
/// Sends `payload` (an encoded `Value`, normally a map) to every script subscribed to the declared signal `name`, after checking it against the signal's
/// signature. Messages are delivered at the next update boundary like `sturdy_script_publish`. `out_receivers` (may be null) receives how many scripts will get it.
/// `STURDY_ERROR_INVALID_ARGUMENT` when the signal is not declared or the payload does not match; the reason is in the error message.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_script_emit_signal(SturdyEngine engine, const char *from, const char *name, const uint8_t *payload, size_t payload_size,
                                                                 uint32_t *out_receivers);

/// How many scripts are loaded, and the name of script `index` (start order, string-output convention).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_script_count(SturdyEngine engine, uint32_t *out_count);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_script_name(SturdyEngine engine, uint32_t index, char *buffer, size_t capacity, size_t *out_length);
/// A script's details as a finished op's fields: `language`, `path`, `generation` (1 + reloads), `healthy` ("1"/"0") and `failure`.
/// `STURDY_ERROR_NOT_AVAILABLE` for an unknown script.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_script_info(SturdyEngine engine, const char *name, SturdyAsyncOp *out_op);

/// Calls a function of a script now (taking the script lock, so it is safe from any thread). Returns a finished op: bytes on success, a failure
/// otherwise (an unknown script or function, or the script's own error).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_script_call(SturdyEngine engine, const char *script, const char *function, const uint8_t *args, size_t args_size, SturdyAsyncOp *out_op);

/// Queues a message for `to` (delivered at the next update boundary). `from` null: the host application. `STURDY_ERROR_NOT_AVAILABLE` when no such script is loaded.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_script_send(SturdyEngine engine, const char *from, const char *to, const char *topic, const uint8_t *payload, size_t size);
/// Queues a message for every script subscribed to `topic` except `from`. `out_receivers` (may be null) receives how many.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_script_publish(SturdyEngine engine, const char *from, const char *topic, const uint8_t *payload, size_t size, uint32_t *out_receivers);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_script_subscribe(SturdyEngine engine, const char *script, const char *topic);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_script_unsubscribe(SturdyEngine engine, const char *script, const char *topic);

// ---------------------------------------------------------------------------------------------
// Physics (Physics/): solver-agnostic helpers. None of these needs an engine handle.
// ---------------------------------------------------------------------------------------------
//
// Every object below is owned: it lives until its `_destroy` call. Objects are not internally synchronized; use one from a
// single thread at a time. Vectors are meters / meters per second in a right-handed world; quaternions are (x, y, z, w).

typedef struct SturdyVec3 {
    float x;
    float y;
    float z;
} SturdyVec3;

typedef struct SturdyQuat {
    float x;
    float y;
    float z;
    float w;
} SturdyQuat;

/// Fixed-timestep accumulator.
typedef struct SturdyPhysicsStepper {
    uint64_t token;
} SturdyPhysicsStepper;
/// Named collision layers and their symmetric collision matrix (up to 64 layers).
typedef struct SturdyPhysicsLayers {
    uint64_t token;
} SturdyPhysicsLayers;
/// A minimal analytic collision world (boxes and planes) for characters and tools.
typedef struct SturdyPhysicsWorld {
    uint64_t token;
} SturdyPhysicsWorld;
/// A kinematic capsule character mover.
typedef struct SturdyPhysicsCharacter {
    uint64_t token;
} SturdyPhysicsCharacter;
/// Turns a solver's contact stream into a sparse, budgeted event list.
typedef struct SturdyPhysicsContactFilter {
    uint64_t token;
} SturdyPhysicsContactFilter;
/// Indexed surface-material table shared by bullet penetration, impact sounds and effects.
typedef struct SturdyPhysicsSurfaces {
    uint64_t token;
} SturdyPhysicsSurfaces;
/// Position-based-dynamics cloth.
typedef struct SturdyPhysicsCloth {
    uint64_t token;
} SturdyPhysicsCloth;

// --- fixed stepper ---

/// `step_seconds` <= 0 selects 1/60; `max_steps_per_frame` 0 selects 8.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_physics_stepper_create(double step_seconds, uint32_t max_steps_per_frame, SturdyPhysicsStepper *out_stepper);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_physics_stepper_destroy(SturdyPhysicsStepper stepper);
/// Adds `delta_seconds` and reports how many fixed steps are now due (beyond the per-frame cap time is dropped).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_physics_stepper_advance(SturdyPhysicsStepper stepper, double delta_seconds, uint32_t *out_steps);
/// Interpolation factor in [0, 1) after `advance`.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_physics_stepper_alpha(SturdyPhysicsStepper stepper, double *out_alpha);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_physics_stepper_step(SturdyPhysicsStepper stepper, double *out_step_seconds);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_physics_stepper_total_steps(SturdyPhysicsStepper stepper, uint64_t *out_steps);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_physics_stepper_simulated_time(SturdyPhysicsStepper stepper, double *out_seconds);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_physics_stepper_dropped_seconds(SturdyPhysicsStepper stepper, double *out_seconds);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_physics_stepper_set_step(SturdyPhysicsStepper stepper, double step_seconds);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_physics_stepper_reset(SturdyPhysicsStepper stepper);
/// The pose to draw between two simulation states: positions lerp, rotations slerp the short way.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_physics_interpolate_pose(SturdyVec3 previous_position, SturdyQuat previous_rotation, SturdyVec3 current_position,
                                                                        SturdyQuat current_rotation, float alpha, SturdyVec3 *out_position, SturdyQuat *out_rotation);

// --- layers ---

STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_physics_layers_create(SturdyPhysicsLayers *out_layers);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_physics_layers_destroy(SturdyPhysicsLayers layers);
/// Registers `name` (idempotent) and returns its index; `STURDY_ERROR_NOT_AVAILABLE` when all 64 are taken. A new layer collides with every layer.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_physics_layers_add(SturdyPhysicsLayers layers, const char *name, uint32_t *out_index);
/// `STURDY_ERROR_NOT_AVAILABLE` for an unregistered name.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_physics_layers_find(SturdyPhysicsLayers layers, const char *name, uint32_t *out_index);
/// Layer name (string-output convention); empty for an unregistered index.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_physics_layers_name(SturdyPhysicsLayers layers, uint32_t index, char *buffer, size_t capacity, size_t *out_length);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_physics_layers_count(SturdyPhysicsLayers layers, uint32_t *out_count);
/// Union of the named layers' bits (unknown names are ignored).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_physics_layers_mask_of(SturdyPhysicsLayers layers, const char *const *names, uint32_t name_count, uint64_t *out_mask);
/// Every registered layer.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_physics_layers_all(SturdyPhysicsLayers layers, uint64_t *out_mask);
/// Symmetric. Indices past the registered layers are `STURDY_ERROR_INVALID_ARGUMENT`.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_physics_layers_set_collides(SturdyPhysicsLayers layers, uint32_t a, uint32_t b, SturdyBool collides);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_physics_layers_collides(SturdyPhysicsLayers layers, uint32_t a, uint32_t b, SturdyBool *out_collides);
/// The layers `layer` collides with, ready to hand to a solver as a filter mask.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_physics_layers_collision_mask(SturdyPhysicsLayers layers, uint32_t layer, uint64_t *out_mask);

// --- simple world + character controller ---

typedef struct SturdyPhysicsBox {
    SturdyVec3 min;
    SturdyVec3 max;
    uint64_t object;
    /// Reported to a character so it can ride the box.
    SturdyVec3 velocity;
} SturdyPhysicsBox;

typedef struct SturdyPhysicsPlane {
    SturdyVec3 normal;
    float offset;
    uint64_t object;
} SturdyPhysicsPlane;

STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_physics_world_create(SturdyPhysicsWorld *out_world);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_physics_world_destroy(SturdyPhysicsWorld world);
/// Appends a box; `out_index` (may be null) receives its index for `sturdy_physics_world_move_box`.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_physics_world_add_box(SturdyPhysicsWorld world, const SturdyPhysicsBox *box, uint32_t *out_index);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_physics_world_add_plane(SturdyPhysicsWorld world, const SturdyPhysicsPlane *plane);
/// Moves a box (a platform) by `delta`; an index past the boxes is `STURDY_ERROR_INVALID_ARGUMENT`.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_physics_world_move_box(SturdyPhysicsWorld world, uint32_t index, SturdyVec3 delta);
/// True when a vertical capsule (feet at `feet`) overlaps solid geometry.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_physics_world_overlaps_capsule(SturdyPhysicsWorld world, SturdyVec3 feet, float radius, float height, SturdyBool *out_overlaps);

typedef struct SturdyPhysicsSweepHit {
    float fraction;
    SturdyVec3 normal;
    SturdyVec3 point;
    uint64_t object;
    SturdyVec3 object_velocity;
} SturdyPhysicsSweepHit;

/// Sweeps a vertical capsule by `delta`. `out_hit_something` says whether `out_hit` (may be null) was filled.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_physics_world_sweep_capsule(SturdyPhysicsWorld world, SturdyVec3 feet, float radius, float height, SturdyVec3 delta,
                                                                           SturdyBool *out_hit_something, SturdyPhysicsSweepHit *out_hit);

typedef struct SturdyPhysicsCharacterSettings {
    uint32_t struct_size;
    float radius;
    float standing_height;
    float crouching_height;
    SturdyVec3 up;
    float gravity;
    float slope_limit_degrees;
    float step_height;
    float snap_distance;
    float skin_width;
    uint32_t max_slides;
    float jump_speed;
    float terminal_speed;
} SturdyPhysicsCharacterSettings;

/// Fills `settings` with the engine defaults and the correct `struct_size`.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_physics_character_settings_init(SturdyPhysicsCharacterSettings *settings);

typedef struct SturdyPhysicsMoveResult {
    /// Position change this call (feet), including platform carry.
    SturdyVec3 displacement;
    SturdyBool grounded;
    SturdyBool hit_ceiling;
    SturdyBool stepped_up;
    SturdyBool jumped;
    SturdyBool landed;
    float landing_speed;
} SturdyPhysicsMoveResult;

/// `settings` null selects the defaults.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_physics_character_create(const SturdyPhysicsCharacterSettings *settings, SturdyVec3 feet, SturdyPhysicsCharacter *out_character);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_physics_character_destroy(SturdyPhysicsCharacter character);
/// Moves for `dt` seconds toward `desired_velocity` (horizontal, world space) against `world`; `jump` launches when grounded.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_physics_character_move(SturdyPhysicsCharacter character, SturdyPhysicsWorld world, SturdyVec3 desired_velocity, float dt,
                                                                      SturdyBool jump, SturdyPhysicsMoveResult *out_result);
/// Crouches at once; standing up succeeds only with headroom. `out_crouching` (may be null) receives the resulting state.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_physics_character_set_crouching(SturdyPhysicsCharacter character, SturdyPhysicsWorld world, SturdyBool crouching,
                                                                               SturdyBool *out_crouching);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_physics_character_teleport(SturdyPhysicsCharacter character, SturdyVec3 feet);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_physics_character_add_impulse(SturdyPhysicsCharacter character, SturdyVec3 velocity_change);

typedef struct SturdyPhysicsCharacterState {
    SturdyVec3 position;
    SturdyVec3 velocity;
    SturdyVec3 ground_normal;
    uint64_t ground_object;
    float height;
    SturdyBool grounded;
    SturdyBool crouching;
} SturdyPhysicsCharacterState;

STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_physics_character_state(SturdyPhysicsCharacter character, SturdyPhysicsCharacterState *out_state);

// --- contact events ---

typedef struct SturdyPhysicsContactPoint {
    uint64_t body_a;
    uint64_t body_b;
    SturdyVec3 point;
    SturdyVec3 normal;
    /// Impulse along the normal (N*s).
    float normal_impulse;
    /// Closing speed along the normal and relative speed along the surface (m/s).
    float approach_speed;
    float slide_speed;
    /// Indices into a surface table; 0xFFFFFFFF for none.
    uint32_t material_a;
    uint32_t material_b;
} SturdyPhysicsContactPoint;

typedef enum SturdyPhysicsContactKind {
    STURDY_PHYSICS_CONTACT_IMPACT = 0,
    STURDY_PHYSICS_CONTACT_SCRAPE = 1,
    STURDY_PHYSICS_CONTACT_KIND_FORCE_U32 = 0x7fffffff
} SturdyPhysicsContactKind;

typedef struct SturdyPhysicsContactEvent {
    SturdyPhysicsContactPoint contact;
    SturdyPhysicsContactKind kind;
    /// 0..1, a perceptual mapping of the impulse for volume and effect intensity.
    float intensity;
} SturdyPhysicsContactEvent;

typedef struct SturdyPhysicsContactConfig {
    uint32_t struct_size;
    float min_impulse;
    float min_speed;
    float pair_cooldown_seconds;
    float merge_radius;
    uint32_t max_events_per_frame;
    float full_intensity_impulse;
} SturdyPhysicsContactConfig;

STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_physics_contact_config_init(SturdyPhysicsContactConfig *config);
/// `config` null selects the defaults.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_physics_contact_filter_create(const SturdyPhysicsContactConfig *config, SturdyPhysicsContactFilter *out_filter);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_physics_contact_filter_destroy(SturdyPhysicsContactFilter filter);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_physics_contact_filter_set_config(SturdyPhysicsContactFilter filter, const SturdyPhysicsContactConfig *config);
/// Clears last frame's events and sets the clock used for cooldowns.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_physics_contact_filter_begin_frame(SturdyPhysicsContactFilter filter, double time_seconds);
/// Offers a contact; `out_accepted` (may be null) says whether it became (or replaced) an event.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_physics_contact_filter_submit(SturdyPhysicsContactFilter filter, const SturdyPhysicsContactPoint *contact,
                                                                             SturdyBool *out_accepted);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_physics_contact_filter_event_count(SturdyPhysicsContactFilter filter, uint32_t *out_count);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_physics_contact_filter_event(SturdyPhysicsContactFilter filter, uint32_t index, SturdyPhysicsContactEvent *out_event);

// --- surfaces and ballistics ---

typedef struct SturdyPhysicsSurfaceMaterial {
    uint32_t struct_size;
    /// Null for no name.
    const char *name;
    /// Joules per meter spent travelling through the material.
    float penetration_resistance;
    /// Impact angles (from the surface) below which the projectile skips off.
    float ricochet_angle_degrees;
    float ricochet_energy_retained;
    float ricochet_scatter;
    float exit_deflection;
} SturdyPhysicsSurfaceMaterial;

STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_physics_surface_material_init(SturdyPhysicsSurfaceMaterial *material);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_physics_surfaces_create(SturdyPhysicsSurfaces *out_surfaces);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_physics_surfaces_destroy(SturdyPhysicsSurfaces surfaces);
/// Appends a material and returns its id.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_physics_surfaces_add(SturdyPhysicsSurfaces surfaces, const SturdyPhysicsSurfaceMaterial *material, uint32_t *out_id);
/// `STURDY_ERROR_NOT_AVAILABLE` for an unknown name.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_physics_surfaces_find(SturdyPhysicsSurfaces surfaces, const char *name, uint32_t *out_id);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_physics_surfaces_count(SturdyPhysicsSurfaces surfaces, uint32_t *out_count);
/// Fills `out_material` (its `name` is null here; use `sturdy_physics_surfaces_name`).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_physics_surfaces_get(SturdyPhysicsSurfaces surfaces, uint32_t id, SturdyPhysicsSurfaceMaterial *out_material);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_physics_surfaces_name(SturdyPhysicsSurfaces surfaces, uint32_t id, char *buffer, size_t capacity, size_t *out_length);

typedef struct SturdyPhysicsProjectile {
    SturdyVec3 position;
    /// Unit travel direction.
    SturdyVec3 direction;
    /// Kinetic energy in joules.
    float energy;
} SturdyPhysicsProjectile;

typedef enum SturdyPhysicsImpactOutcome {
    STURDY_PHYSICS_IMPACT_STOPPED = 0,
    STURDY_PHYSICS_IMPACT_PENETRATED = 1,
    STURDY_PHYSICS_IMPACT_RICOCHETED = 2,
    STURDY_PHYSICS_IMPACT_OUTCOME_FORCE_U32 = 0x7fffffff
} SturdyPhysicsImpactOutcome;

typedef struct SturdyPhysicsImpactResult {
    SturdyPhysicsImpactOutcome outcome;
    SturdyVec3 point;
    SturdyVec3 direction;
    float remaining_energy;
    float depth;
} SturdyPhysicsImpactResult;

/// Resolves one entry into one surface. `normal` faces the projectile; `thickness` is the distance the straight ray spends inside (very large for
/// terrain); `random` is two uniform values in [0, 1) for scatter (pass fixed values for deterministic replays).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_physics_resolve_impact(const SturdyPhysicsProjectile *projectile, const SturdyPhysicsSurfaceMaterial *material,
                                                                      SturdyVec3 entry_point, SturdyVec3 normal, float thickness, float random_x, float random_y,
                                                                      SturdyPhysicsImpactResult *out_result);

typedef struct SturdyPhysicsSurfaceHit {
    SturdyVec3 point;
    SturdyVec3 normal;
    /// Distance along the ray from its origin.
    float distance;
    /// Distance the straight ray stays inside the object after this point.
    float thickness;
    uint32_t material;
    uint64_t object;
} SturdyPhysicsSurfaceHit;

/// Casts a ray and reports the nearest hit within `max_distance`: write `out_hit` and return nonzero, or return zero for no hit.
typedef SturdyBool(STURDY_ABI_CALL *SturdyPhysicsRayQuery)(void *user, SturdyVec3 origin, SturdyVec3 direction, float max_distance, SturdyPhysicsSurfaceHit *out_hit);

typedef struct SturdyPhysicsShotOptions {
    uint32_t struct_size;
    float max_distance;
    uint32_t max_impacts;
    /// Energy below which the projectile is spent.
    float minimum_energy;
    uint64_t seed;
} SturdyPhysicsShotOptions;

STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_physics_shot_options_init(SturdyPhysicsShotOptions *options);

typedef struct SturdyPhysicsShotImpact {
    SturdyPhysicsSurfaceHit hit;
    SturdyPhysicsImpactResult result;
} SturdyPhysicsShotImpact;

/// Traces a projectile through the world (ray, impact, continue from the exit or ricochet). Writes up to `capacity` impacts and reports the total in
/// `out_count`; `STURDY_ERROR_BUFFER_TOO_SMALL` (with the first `capacity` filled) when there were more. `out_impacts` may be null to count only.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_physics_trace_shot(SturdyPhysicsSurfaces surfaces, const SturdyPhysicsProjectile *projectile, const SturdyPhysicsShotOptions *options,
                                                                  SturdyPhysicsRayQuery query, void *user, SturdyPhysicsShotImpact *out_impacts, uint32_t capacity,
                                                                  uint32_t *out_count);

// --- cloth ---

typedef struct SturdyPhysicsClothParams {
    uint32_t struct_size;
    SturdyVec3 gravity;
    float stretch_compliance;
    float bend_compliance;
    float damping;
    uint32_t substeps;
    float collision_thickness;
    float friction;
    SturdyVec3 wind;
    float drag;
} SturdyPhysicsClothParams;

STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_physics_cloth_params_init(SturdyPhysicsClothParams *params);

typedef struct SturdyPhysicsClothSphere {
    SturdyVec3 center;
    float radius;
} SturdyPhysicsClothSphere;

typedef struct SturdyPhysicsClothCapsule {
    SturdyVec3 a;
    SturdyVec3 b;
    float radius;
} SturdyPhysicsClothCapsule;

/// Plane through `normal * offset` facing `normal`; particles are kept on the positive side.
typedef struct SturdyPhysicsClothPlane {
    SturdyVec3 normal;
    float offset;
} SturdyPhysicsClothPlane;

typedef struct SturdyPhysicsClothColliders {
    const SturdyPhysicsClothSphere *spheres;
    uint32_t sphere_count;
    const SturdyPhysicsClothCapsule *capsules;
    uint32_t capsule_count;
    const SturdyPhysicsClothPlane *planes;
    uint32_t plane_count;
} SturdyPhysicsClothColliders;

/// A `columns x rows` sheet `spacing` apart from `origin`, extending along unit vectors `right` and `down`.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_physics_cloth_create_grid(uint32_t columns, uint32_t rows, float spacing, SturdyVec3 origin, SturdyVec3 right, SturdyVec3 down,
                                                                         float total_mass, SturdyPhysicsCloth *out_cloth);
/// Any triangle mesh: `positions` (vertex_count vec3) and `indices` (index_count, a multiple of 3).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_physics_cloth_create_from_triangles(const SturdyVec3 *positions, uint32_t vertex_count, const uint32_t *indices,
                                                                                   uint32_t index_count, float total_mass, SturdyPhysicsCloth *out_cloth);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_physics_cloth_destroy(SturdyPhysicsCloth cloth);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_physics_cloth_particle_count(SturdyPhysicsCloth cloth, uint32_t *out_count);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_physics_cloth_constraint_counts(SturdyPhysicsCloth cloth, uint32_t *out_stretch, uint32_t *out_bend);
/// Copies particle positions into `out_positions` (capacity vec3s); `out_count` (may be null) receives the particle count.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_physics_cloth_positions(SturdyPhysicsCloth cloth, SturdyVec3 *out_positions, uint32_t capacity, uint32_t *out_count);
/// Copies the triangle indices (capacity entries); `out_count` (may be null) receives the index count.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_physics_cloth_indices(SturdyPhysicsCloth cloth, uint32_t *out_indices, uint32_t capacity, uint32_t *out_count);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_physics_cloth_pin(SturdyPhysicsCloth cloth, uint32_t particle, SturdyBool pinned);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_physics_cloth_is_pinned(SturdyPhysicsCloth cloth, uint32_t particle, SturdyBool *out_pinned);
/// Moves a pinned particle (an attachment point following an animated body).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_physics_cloth_move_pinned(SturdyPhysicsCloth cloth, uint32_t particle, SturdyVec3 position);
/// Advances by `dt` seconds. `params` null selects the defaults; `colliders` may be null.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_physics_cloth_step(SturdyPhysicsCloth cloth, float dt, const SturdyPhysicsClothParams *params,
                                                                  const SturdyPhysicsClothColliders *colliders);
/// Smooth per-particle normals into `out_normals` (capacity vec3s); `out_count` (may be null) receives the particle count.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_physics_cloth_normals(SturdyPhysicsCloth cloth, SturdyVec3 *out_normals, uint32_t capacity, uint32_t *out_count);

// --- swing / twist joint maths ---

typedef struct SturdyPhysicsSwingTwistLimits {
    /// Unit twist axis in the joint's frame.
    SturdyVec3 axis;
    /// Half-angles of the elliptical swing cone, radians.
    float swing_y;
    float swing_z;
    float twist_min;
    float twist_max;
} SturdyPhysicsSwingTwistLimits;

/// Splits `rotation` into swing and twist about the unit `axis` (`rotation == swing * twist`).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_physics_decompose_swing_twist(SturdyQuat rotation, SturdyVec3 axis, SturdyQuat *out_swing, SturdyQuat *out_twist);
/// Signed twist angle in (-pi, pi] about `axis`.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_physics_twist_angle(SturdyQuat rotation, SturdyVec3 axis, float *out_angle);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_physics_within_limits(SturdyQuat rotation, const SturdyPhysicsSwingTwistLimits *limits, SturdyBool *out_within);
/// The closest rotation to `rotation` that satisfies `limits`.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_physics_clamp_to_limits(SturdyQuat rotation, const SturdyPhysicsSwingTwistLimits *limits, SturdyQuat *out_rotation);
/// Active-ragdoll PD drive: the angular velocity (rad/s, parent frame) that pulls a joint from `current` toward `target`.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_physics_pd_drive(SturdyQuat current, SturdyQuat target, SturdyVec3 angular_velocity, float stiffness, float damping,
                                                                SturdyVec3 *out_velocity);

// ---------------------------------------------------------------------------------------------
// Engine control: frame mode and redraw, synthetic input, drag-and-drop, render health, graphics device
// ---------------------------------------------------------------------------------------------

typedef enum SturdyFrameMode {
    /// Render every loop iteration, paced by the presentation settings (games).
    STURDY_FRAME_MODE_CONTINUOUS = 0,
    /// Render only when something asks (input, resize, a redraw request, a device change); otherwise the loop sleeps (tools, editors).
    STURDY_FRAME_MODE_ON_DEMAND = 1,
    STURDY_FRAME_MODE_FORCE_U32 = 0x7fffffff
} SturdyFrameMode;

STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_engine_set_frame_mode(SturdyEngine engine, SturdyFrameMode mode);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_engine_frame_mode(SturdyEngine engine, SturdyFrameMode *out_mode);
/// Renders a frame as soon as possible (`STURDY_FRAME_MODE_ON_DEMAND`; a no-op in continuous mode).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_engine_request_redraw(SturdyEngine engine);
/// Renders a frame no later than `delay_nanoseconds` from now (the earliest of all pending requests wins).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_engine_request_redraw_after(SturdyEngine engine, uint64_t delay_nanoseconds);

/// Synthetic input. Each call builds a platform-shaped window event and queues it exactly as a real device event, so the ECS input events,
/// `InputState` and the UI see it on the next update. Meant for replay, tests, remote control and scripting. `modifiers` / `buttons` use the
/// engine's modifier and mouse-button bit masks (the same values `SturdyWindowEvent` reports).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_input_inject_key(SturdyEngine engine, SturdySurface surface, int32_t key, SturdyBool pressed, uint32_t modifiers,
                                                                SturdyBool repeat);
/// Committed text (what a text-input method delivers after composition), UTF-8.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_input_inject_text(SturdyEngine engine, SturdySurface surface, const char *utf8);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_input_inject_mouse_move(SturdyEngine engine, SturdySurface surface, float x, float y, float delta_x, float delta_y,
                                                                       uint32_t buttons);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_input_inject_mouse_button(SturdyEngine engine, SturdySurface surface, SturdyMouseButton button, SturdyBool pressed,
                                                                         float x, float y, uint8_t clicks);
/// `x` / `y` are the scroll deltas, with the pointer at (`mouse_x`, `mouse_y`).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_input_inject_mouse_wheel(SturdyEngine engine, SturdySurface surface, float x, float y, float mouse_x, float mouse_y);

typedef enum SturdyDropKind {
    STURDY_DROP_BEGIN = 0,
    STURDY_DROP_HOVER = 1,
    /// A file was dropped; the data is its path.
    STURDY_DROP_FILE = 2,
    /// Text was dropped; the data is the text.
    STURDY_DROP_TEXT = 3,
    STURDY_DROP_COMPLETE = 4,
    STURDY_DROP_KIND_FORCE_U32 = 0x7fffffff
} SturdyDropKind;

typedef struct SturdyDropEvent {
    uint64_t window;
    SturdyDropKind kind;
    /// Pointer position in window coordinates (`HOVER`; best effort for the others).
    float x;
    float y;
    /// Bytes of data (path or text, without the terminator) read with `sturdy_engine_drop_event_data` into a buffer of at least `data_length + 1`.
    uint32_t data_length;
} SturdyDropEvent;

/// Pops the oldest drag-and-drop step in arrival order. `STURDY_ERROR_NOT_AVAILABLE` when none is waiting. The data (file path or text) of the event
/// is written into `data_buffer` (string-output convention; may be null with capacity 0 to skip it). When the buffer is too small the call fails
/// with `STURDY_ERROR_BUFFER_TOO_SMALL`, `out_event->data_length` and `out_length` say how much is needed, and the event stays queued.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_engine_next_drop_event(SturdyEngine engine, SturdyDropEvent *out_event, char *data_buffer, size_t capacity,
                                                                      size_t *out_length);

/// What frame rendering has done since startup. The frame callback keeps running when a frame fails, so an app that just switched device compares two
/// snapshots (or watches `consecutive_failures`) to learn that nothing is being drawn, and rolls back.
typedef struct SturdyRenderHealth {
    uint64_t frames_rendered;
    uint64_t frames_failed;
    /// Failures since the last successful frame; 0 means the latest frame rendered.
    uint64_t consecutive_failures;
} SturdyRenderHealth;

STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_engine_render_health(SturdyEngine engine, SturdyRenderHealth *out_health);
/// Message of the most recent frame failure (string-output convention); empty until one happens.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_engine_render_health_last_error(SturdyEngine engine, char *buffer, size_t capacity, size_t *out_length);

typedef enum SturdyAdapterPresentable {
    /// Not probed: only the running device can be asked.
    STURDY_ADAPTER_PRESENTABLE_UNKNOWN = 0,
    STURDY_ADAPTER_PRESENTABLE_YES = 1,
    STURDY_ADAPTER_PRESENTABLE_NO = 2,
    STURDY_ADAPTER_PRESENTABLE_FORCE_U32 = 0x7fffffff
} SturdyAdapterPresentable;

/// Number of times the graphics device has been replaced (a switch, a rollback, a device-loss recovery). GPU objects created through the raw RHI
/// stop being valid when it changes.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_engine_device_generation(SturdyEngine engine, uint64_t *out_generation);
/// The graphics APIs at least one discovered adapter can be driven through (reads the startup inventory; creates no device). Writes up to `capacity`
/// entries and reports the total in `out_count`; `STURDY_ERROR_BUFFER_TOO_SMALL` when there are more. `out_backends` may be null to count only.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_engine_available_backends(SturdyEngine engine, SturdyBackend *out_backends, uint32_t capacity, uint32_t *out_count);

/// One graphics API an adapter can be driven through.
typedef struct SturdyBackendOffer {
    SturdyBackend backend;
    char driver_version[64];
    char api_version[32];
    SturdyAdapterPresentable presentable;
    /// This offer is the device the engine runs on right now.
    SturdyBool active;
} SturdyBackendOffer;

/// One physical GPU, as a settings screen lists it. Text is truncated to the field size and always null-terminated.
typedef struct SturdyAdapterDescription {
    /// Stable across backends, driver updates and reboots: persist this and pass it to `sturdy_engine_switch_device`.
    char stable_id[32];
    char physical_device_id[96];
    char name[160];
    char vendor[64];
    uint32_t vendor_id;
    uint32_t device_id;
    SturdyDeviceType device_type;
    uint32_t backend_count;
} SturdyAdapterDescription;

STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_engine_adapter_count(SturdyEngine engine, uint32_t *out_count);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_engine_adapter_description(SturdyEngine engine, uint32_t adapter_index, SturdyAdapterDescription *out_adapter);
/// Backend `offer_index` of adapter `adapter_index` (`< backend_count`).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_engine_adapter_backend(SturdyEngine engine, uint32_t adapter_index, uint32_t offer_index,
                                                                      SturdyBackendOffer *out_offer);

typedef enum SturdyDevicePreference {
    STURDY_DEVICE_PREFERENCE_DEFAULT = 0,
    STURDY_DEVICE_PREFERENCE_HIGH_PERFORMANCE = 1,
    STURDY_DEVICE_PREFERENCE_LOW_POWER = 2,
    /// Only discrete GPUs are acceptable; no match is a failure, never a downgrade.
    STURDY_DEVICE_PREFERENCE_DISCRETE_ONLY = 3,
    STURDY_DEVICE_PREFERENCE_INTEGRATED_ONLY = 4,
    STURDY_DEVICE_PREFERENCE_FORCE_U32 = 0x7fffffff
} SturdyDevicePreference;

typedef struct SturdyDeviceRequest {
    uint32_t struct_size;
    /// `STURDY_BACKEND_DEFAULT`: keep the running backend when the chosen adapter supports it, else the first it does.
    SturdyBackend backend;
    /// A saved `stable_id` (or backend-specific `physical_device_id`); null or empty: no particular adapter. When it no longer exists the request falls
    /// back to `preference` and the outcome is `STURDY_DEVICE_SWITCH_FALLBACK`.
    const char *adapter_id;
    SturdyDevicePreference preference;
    /// Rebuild the device even when the request resolves to the one already running.
    SturdyBool force_recreate;
} SturdyDeviceRequest;

STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_device_request_init(SturdyDeviceRequest *request);

typedef enum SturdyDeviceSwitchOutcome {
    /// The device now matches the request exactly.
    STURDY_DEVICE_SWITCH_SWITCHED = 0,
    /// A device was created, but not the exact one asked for; `reason` says why.
    STURDY_DEVICE_SWITCH_FALLBACK = 1,
    /// Nothing changed (or the previous device was restored); `reason` says why. Never leaves a dead window.
    STURDY_DEVICE_SWITCH_FAILED = 2,
    STURDY_DEVICE_SWITCH_OUTCOME_FORCE_U32 = 0x7fffffff
} SturdyDeviceSwitchOutcome;

typedef struct SturdyDeviceSwitchResult {
    SturdyDeviceSwitchOutcome outcome;
    /// Backend running after the call (the previous one on failure).
    SturdyBackend backend;
    uint64_t generation;
    /// A replacement was attempted, failed, and the previous device was rebuilt.
    SturdyBool rolled_back;
    /// Empty for an exact switch; otherwise why the request was relaxed or refused.
    char reason[256];
    char adapter_name[160];
    char adapter_stable_id[32];
} SturdyDeviceSwitchResult;

/// Replaces the graphics device (API and/or adapter) while the app keeps running. Engine-managed handles (meshes, textures, materials, render targets,
/// window surfaces) are re-created in place; GPU objects created through the raw RHI are not (watch `sturdy_engine_device_generation`). Must be called
/// from the thread that owns frame submission, between frames - not from inside a render callback.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_engine_switch_device(SturdyEngine engine, const SturdyDeviceRequest *request, SturdyDeviceSwitchResult *out_result);

typedef enum SturdyDeviceChangeKind {
    /// About to be replaced: the old device is still alive, release GPU objects tied to it now.
    STURDY_DEVICE_CHANGE_SWITCHING = 0,
    /// The replacement is live (or the old one was restored after a failed switch).
    STURDY_DEVICE_CHANGE_SWITCHED = 1,
    /// The driver reported device loss and the engine rebuilt the device on the same request.
    STURDY_DEVICE_CHANGE_RECOVERED = 2,
    /// Device loss that could not be recovered; the renderer is unusable until the next successful switch.
    STURDY_DEVICE_CHANGE_LOST_UNRECOVERABLE = 3,
    STURDY_DEVICE_CHANGE_KIND_FORCE_U32 = 0x7fffffff
} SturdyDeviceChangeKind;

typedef struct SturdyDeviceChangeEvent {
    SturdyDeviceChangeKind kind;
    SturdyBackend backend;
    uint64_t generation;
    char adapter_name[160];
    char message[256];
} SturdyDeviceChangeEvent;

/// Pops the oldest device change (switch, rollback, automatic device-loss recovery) in order. `STURDY_ERROR_NOT_AVAILABLE` when none is waiting.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_engine_next_device_change(SturdyEngine engine, SturdyDeviceChangeEvent *out_event);

// ---------------------------------------------------------------------------------------------
// Debug draw
// ---------------------------------------------------------------------------------------------
//
// Lines, boxes, spheres, arrows and friends drawn over the world from anywhere in game code. Every call takes a `seconds` lifetime: 0 shows the
// shape until the next update (a call made every update draws a steady image), a positive value keeps it that long whatever the game does next.
// Safe to call from any thread. Matrices are 16 floats in column-major order (glm layout).

typedef struct SturdyVec4 {
    float x;
    float y;
    float z;
    float w;
} SturdyVec4;

typedef struct SturdyMat4 {
    float m[16];
} SturdyMat4;

typedef struct SturdyDebugDrawSettings {
    uint32_t struct_size;
    /// Test against the scene depth (when the frame has a scene).
    SturdyBool depth_test;
    /// Alpha multiplier for stretches behind geometry (0 hides them).
    float occluded_alpha;
    /// Segments beyond this are dropped.
    uint32_t max_lines;
} SturdyDebugDrawSettings;

STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_debug_draw_settings_init(SturdyDebugDrawSettings *settings);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_debug_draw_set_settings(SturdyEngine engine, const SturdyDebugDrawSettings *settings);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_debug_draw_settings(SturdyEngine engine, SturdyDebugDrawSettings *out_settings);
/// Master switch; with it off, calls are ignored and nothing is drawn.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_debug_draw_set_enabled(SturdyEngine engine, SturdyBool enabled);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_debug_draw_enabled(SturdyEngine engine, SturdyBool *out_enabled);
/// Line width, in pixels, of the shapes drawn after this call.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_debug_draw_set_width(SturdyEngine engine, float width_pixels);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_debug_draw_clear(SturdyEngine engine);
/// How many segments are alive now.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_debug_draw_line_count(SturdyEngine engine, uint64_t *out_count);

STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_debug_draw_line(SturdyEngine engine, SturdyVec3 a, SturdyVec3 b, SturdyVec4 color, float seconds);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_debug_draw_polyline(SturdyEngine engine, const SturdyVec3 *points, uint32_t point_count, SturdyVec4 color, SturdyBool closed,
                                                                   float seconds);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_debug_draw_cross(SturdyEngine engine, SturdyVec3 point, float size, SturdyVec4 color, float seconds);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_debug_draw_box(SturdyEngine engine, SturdyVec3 min, SturdyVec3 max, SturdyVec4 color, float seconds);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_debug_draw_oriented_box(SturdyEngine engine, SturdyMat4 transform, SturdyVec3 half_extents, SturdyVec4 color, float seconds);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_debug_draw_sphere(SturdyEngine engine, SturdyVec3 center, float radius, SturdyVec4 color, float seconds);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_debug_draw_circle(SturdyEngine engine, SturdyVec3 center, SturdyVec3 normal, float radius, SturdyVec4 color, float seconds);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_debug_draw_capsule(SturdyEngine engine, SturdyVec3 a, SturdyVec3 b, float radius, SturdyVec4 color, float seconds);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_debug_draw_cone(SturdyEngine engine, SturdyVec3 apex, SturdyVec3 direction, float length, float half_angle_radians,
                                                               SturdyVec4 color, float seconds);
/// `head_size` 0 picks a size from the arrow's length.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_debug_draw_arrow(SturdyEngine engine, SturdyVec3 from, SturdyVec3 to, SturdyVec4 color, float head_size, float seconds);
/// Red / green / blue axes of `transform`.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_debug_draw_axes(SturdyEngine engine, SturdyMat4 transform, float size, float seconds);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_debug_draw_frustum(SturdyEngine engine, SturdyMat4 inverse_view_projection, SturdyVec4 color, float seconds);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_debug_draw_grid(SturdyEngine engine, SturdyVec3 center, SturdyVec3 axis_u, SturdyVec3 axis_v, uint32_t half_cells, float cell_size,
                                                               SturdyVec4 color, float seconds);

// ---------------------------------------------------------------------------------------------
// Offscreen render targets
// ---------------------------------------------------------------------------------------------
//
// Images the engine renders into instead of a window: a UI image, an in-world monitor, a portal, a probe, a compute canvas. Set only `width`,
// `height` and `use` to get the best the device can do for that use; set any other field to take that decision over.

typedef struct SturdyRenderTarget {
    /// 0 is invalid.
    uint64_t value;
} SturdyRenderTarget;

typedef enum SturdyRenderTargetFormat {
    /// Chosen from `use` and what the device supports.
    STURDY_RENDER_TARGET_FORMAT_AUTO = 0,
    /// Display-encoded SDR, exactly what a window shows.
    STURDY_RENDER_TARGET_FORMAT_BGRA8_SRGB = 1,
    STURDY_RENDER_TARGET_FORMAT_RGBA8_SRGB = 2,
    /// Linear half-float, unclamped (1.0 = paper white).
    STURDY_RENDER_TARGET_FORMAT_RGBA16_FLOAT = 3,
    STURDY_RENDER_TARGET_FORMAT_RGB10A2 = 4,
    /// Display-encoded SDR in a plain (non-sRGB) 8-bit format: encoded by a shader, so sampling returns encoded values.
    STURDY_RENDER_TARGET_FORMAT_BGRA8 = 5,
    STURDY_RENDER_TARGET_FORMAT_RGBA8 = 6,
    /// Linear single-precision float, unclamped.
    STURDY_RENDER_TARGET_FORMAT_RGBA32_FLOAT = 7,
    STURDY_RENDER_TARGET_FORMAT_FORCE_U32 = 0x7fffffff
} SturdyRenderTargetFormat;

typedef enum SturdyRenderTargetUse {
    /// Shown at about its own size (a UI image): 8-bit, no mips, no anisotropy.
    STURDY_RENDER_TARGET_USE_SCREEN = 0,
    /// Mapped onto world geometry (an in-world monitor): 8-bit, the full mip chain, the device's highest anisotropy.
    STURDY_RENDER_TARGET_USE_WORLD = 1,
    /// Written by compute kernels: linear half-float with storage access when the device allows it.
    STURDY_RENDER_TARGET_USE_COMPUTE = 2,
    STURDY_RENDER_TARGET_USE_FORCE_U32 = 0x7fffffff
} SturdyRenderTargetUse;

typedef enum SturdyRenderTargetFeature {
    /// Decided by `use`.
    STURDY_RENDER_TARGET_FEATURE_AUTO = 0,
    STURDY_RENDER_TARGET_FEATURE_OFF = 1,
    /// On when the device supports it, otherwise off; never an error.
    STURDY_RENDER_TARGET_FEATURE_IF_SUPPORTED = 2,
    /// On, or creation fails with the reason.
    STURDY_RENDER_TARGET_FEATURE_REQUIRED = 3,
    STURDY_RENDER_TARGET_FEATURE_FORCE_U32 = 0x7fffffff
} SturdyRenderTargetFeature;

typedef enum SturdyRenderTargetFilter {
    STURDY_RENDER_TARGET_FILTER_LINEAR = 0,
    /// Pixel-exact.
    STURDY_RENDER_TARGET_FILTER_NEAREST = 1,
    STURDY_RENDER_TARGET_FILTER_FORCE_U32 = 0x7fffffff
} SturdyRenderTargetFilter;

typedef enum SturdyRenderTargetAddressMode {
    STURDY_RENDER_TARGET_ADDRESS_CLAMP_TO_EDGE = 0,
    STURDY_RENDER_TARGET_ADDRESS_REPEAT = 1,
    STURDY_RENDER_TARGET_ADDRESS_MIRRORED_REPEAT = 2,
    STURDY_RENDER_TARGET_ADDRESS_FORCE_U32 = 0x7fffffff
} SturdyRenderTargetAddressMode;

/// `mip_levels` value meaning "decided by `use`".
#define STURDY_RENDER_TARGET_AUTO_MIPS 0xFFFFFFFFu

typedef struct SturdyRenderTargetDesc {
    uint32_t struct_size;
    uint32_t width;
    uint32_t height;
    /// Null for no label.
    const char *label;
    SturdyRenderTargetFormat format;
    SturdyRenderTargetFilter filter;
    SturdyRenderTargetAddressMode address;
    /// Negative = decided by `use`; 0 or 1 = off; more = a request fitted to the device. Linear filter only.
    float max_anisotropy;
    /// `STURDY_RENDER_TARGET_AUTO_MIPS` = by `use`; 1 = none; 0 = the full chain; otherwise a count. Rebuilt from level 0 after every frame aimed at the target.
    uint32_t mip_levels;
    /// Lets compute kernels write the target.
    SturdyRenderTargetFeature storage;
    /// 0 = each frame's own setting; 1, 2, 4, 8, 16 = this many samples for every frame aimed at the target.
    uint32_t msaa_samples;
    SturdyRenderTargetUse use;
    /// Fail rather than fall back when an explicit value is beyond the device.
    SturdyBool strict;
} SturdyRenderTargetDesc;

/// Fills `desc` with the defaults (auto everything) and the correct `struct_size`.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_render_target_desc_init(SturdyRenderTargetDesc *desc);

/// Creates a target. On failure the error text says why (unsupported format, zero size, `strict` request the device cannot meet).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_render_target_create(SturdyEngine engine, const SturdyRenderTargetDesc *desc, SturdyRenderTarget *out_target);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_render_target_destroy(SturdyEngine engine, SturdyRenderTarget target);
/// Resizes in place; the handle and its texture stay valid and the contents are cleared.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_render_target_resize(SturdyEngine engine, SturdyRenderTarget target, uint32_t width, uint32_t height);
/// Changes size, format and/or sampling in place; the handle and texture stay valid. On failure the target is left as it was.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_render_target_reconfigure(SturdyEngine engine, SturdyRenderTarget target, const SturdyRenderTargetDesc *desc);
/// The description the target was last given. `out_desc->label` is null here; read it with `sturdy_render_target_label`.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_render_target_description(SturdyEngine engine, SturdyRenderTarget target, SturdyRenderTargetDesc *out_desc);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_render_target_label(SturdyEngine engine, SturdyRenderTarget target, char *buffer, size_t capacity, size_t *out_length);

/// What the request resolved to on the current device.
typedef struct SturdyRenderTargetConfig {
    uint32_t width;
    uint32_t height;
    /// Never `AUTO`.
    SturdyRenderTargetFormat format;
    uint32_t mip_levels;
    SturdyRenderTargetFilter filter;
    SturdyRenderTargetAddressMode address;
    float max_anisotropy;
    SturdyBool storage;
    uint32_t msaa_samples;
    /// How many explicit requests the device could not meet; read each with `sturdy_render_target_adjustment`.
    uint32_t adjustment_count;
} SturdyRenderTargetConfig;

STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_render_target_config(SturdyEngine engine, SturdyRenderTarget target, SturdyRenderTargetConfig *out_config);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_render_target_adjustment(SturdyEngine engine, SturdyRenderTarget target, uint32_t index, char *buffer, size_t capacity,
                                                                        size_t *out_length);
/// The target's backing texture (a renderer texture handle value, usable wherever the engine takes a texture, such as UI images). 0 for an unknown target.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_render_target_texture(SturdyEngine engine, SturdyRenderTarget target, uint64_t *out_texture);

/// Called inside `sturdy_render_target_render_view` to describe the view: fill the camera, lighting and render-graph settings of `frame` with the usual
/// `sturdy_frame_*` setters. The frame starts as the standard pipeline with the camera viewport set to the target's size. Return false to skip rendering.
typedef SturdyBool(STURDY_ABI_CALL *SturdyViewCallback)(SturdyEngine engine, const SturdyFrameInput *input, SturdyFrame frame, void *user);

/// Renders the ECS scene into `target` through the view `callback` describes, synchronously. Only renderables whose visibility mask intersects the
/// camera's culling mask appear, which keeps a viewer scene out of the window's own view. The target keeps per-target camera history for motion vectors
/// and blur. Needs the primary window to exist (the renderer's per-surface frame state is borrowed from it; nothing is presented to it).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_render_target_render_view(SturdyEngine engine, SturdyRenderTarget target, SturdyViewCallback callback, void *user);

/// Describes a view like `sturdy_render_target_render_view`, but does not render it now: the view is queued and renders as part of the next frame the engine
/// renders (ahead of that frame's own view), so a 3D view shown in a UI image needs no separate synchronous frame. The target's texture holds the previous
/// view until that frame starts. Each queued view is a complete frame of its own, submitted one after another, not merged into the next frame's graph.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_render_target_queue_view(SturdyEngine engine, SturdyRenderTarget target, SturdyViewCallback callback, void *user);

// ---------------------------------------------------------------------------------------------
// UI trees
// ---------------------------------------------------------------------------------------------
//
// A UI tree is an entity with a UI tree component. The engine lays every tree out once per update, after the update schedule, on the thread that
// updates; there is no UI thread to own. Each tree is independent (its own layout, widget state, input and output): a HUD, a docked editor and any
// number of in-world monitors are just several entities, addressed by `SturdyEntity`.
//
// A tree's builder is called to lay it out and builds with the ordinary `sturdy_ui_begin_element` / `sturdy_ui_end_element` / `sturdy_ui_text` /
// `sturdy_ui_hovered` / `sturdy_ui_clicked` calls (they act on that tree while its builder runs; the tree is not a `sturdy_ui_begin` frame).
// Unbalanced elements fail the build. The renderer always draws a tree's latest *finished* frame: a tree that is not rebuilt, or whose builder
// failed, keeps showing its last frame and never blocks a window. Builders run one at a time and must not spawn or destroy entities
// (queue that with `sturdy_engine_defer`) or call back into their own tree.

typedef enum SturdyUiTreeTargetKind {
    /// Drawn over a window's frames (`window` 0 = the primary window), fed from that window's events.
    STURDY_UI_TREE_TARGET_WINDOW = 0,
    /// Rendered into an off-screen target, at the target's size; sample `sturdy_render_target_texture` to show it in the world.
    STURDY_UI_TREE_TARGET_OFFSCREEN = 1,
    /// Laid out at `headless_width` x `headless_height` pixels and drawn nowhere (tests, measuring).
    STURDY_UI_TREE_TARGET_HEADLESS = 2,
    STURDY_UI_TREE_TARGET_FORCE_U32 = 0x7fffffff
} SturdyUiTreeTargetKind;

typedef struct SturdyUiTreeTarget {
    SturdyUiTreeTargetKind kind;
    uint64_t window;
    SturdyRenderTarget target;
    uint32_t headless_width;
    uint32_t headless_height;
} SturdyUiTreeTarget;

typedef enum SturdyUiRebuildPolicy {
    /// Every update (a HUD that shows live values).
    STURDY_UI_REBUILD_EVERY_UPDATE = 0,
    /// Only when input reached the tree, a rebuild was requested, or the extent changed (in-world panels, static tools).
    STURDY_UI_REBUILD_ON_DIRTY = 1,
    /// At most `rebuild_hz` times per second, plus the on-dirty triggers (a monitor showing a clock or a graph).
    STURDY_UI_REBUILD_FIXED_RATE = 2,
    STURDY_UI_REBUILD_FORCE_U32 = 0x7fffffff
} SturdyUiRebuildPolicy;

/// What a builder is handed each time its tree is laid out. Valid only inside the builder.
typedef struct SturdyUiTreeFrame {
    uint32_t struct_size;
    /// The entity that carries the tree.
    SturdyEntity entity;
    /// Framebuffer pixels the tree is laid out at (layout units are pixels divided by the tree's scale).
    float width;
    float height;
    /// Seconds since this tree was last laid out (a skipped tree sees the whole gap).
    float delta_seconds;
    /// How many times this tree has been laid out before.
    uint64_t build_index;
    /// Set true to lay the tree out again next update even under on-dirty / fixed-rate policies (an animation still running).
    SturdyBool request_rebuild;
} SturdyUiTreeFrame;

typedef void(STURDY_ABI_CALL *SturdyUiTreeBuilder)(SturdyEngine engine, SturdyUiTreeFrame *frame, void *user);

/// Asked once per update, on the update thread, before the tree's rebuild decision, with the tree's `user` pointer: returning true marks the
/// tree dirty so an on-dirty or fixed-rate tree is laid out this update. For trees that mirror other state. Must be cheap and must not call
/// back into the tree.
typedef SturdyBool(STURDY_ABI_CALL *SturdyUiTreeDirtyCheck)(void *user);

/// What decides where UI elements react to the pointer (`sturdy_ui_clicked`, `sturdy_ui_hovered`, a tree's widgets).
typedef enum SturdyUiHitTestMode {
    /// Like CSS: transforms move the reactive area with the drawing, `clip-path` cuts it, an element drawn above that draws something covers the
    /// ones below, and masks do not matter (a masked-out part still reacts). The default.
    STURDY_UI_HIT_TEST_CSS = 0,
    /// CSS's rules with masks made reactive: where a mask hides an element (alpha below 0.1) it does not react, so what you cannot see cannot be
    /// clicked. An image mask needs the texture's pixels (a texture made from data has them); without them that part stays reactive.
    STURDY_UI_HIT_TEST_FIXED = 1,
    STURDY_UI_HIT_TEST_FORCE_U32 = 0x7fffffff
} SturdyUiHitTestMode;

/// Chooses the hit-test mode of the window UI (the `sturdy_ui_begin` frames). Takes effect at the next `sturdy_ui_begin`. UI trees choose theirs in
/// `SturdyUiTreeDesc::hit_test_mode`.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_ui_set_hit_test_mode(SturdyEngine engine, SturdyUiHitTestMode mode);

typedef struct SturdyUiTreeDesc {
    uint32_t struct_size;
    /// For logs, stats and the overlay pass name; null for "ui".
    const char *name;
    SturdyUiTreeTarget target;
    SturdyUiRebuildPolicy rebuild;
    /// Fixed-rate policy only.
    float rebuild_hz;
    /// Stacking among trees on the same window: higher draws on top and gets the pointer first.
    int32_t layer;
    SturdyUiScaleMode scale_mode;
    /// Content scale for off-screen and headless trees (window trees follow their window's). 1 = a layout unit is a pixel.
    float content_scale;
    /// HDR displays only: scales the reference white the UI is composed at.
    float hdr_reference_white_scale;
    /// Window trees only: whether the engine feeds the tree from its window's mouse, keyboard and text events.
    SturdyBool window_input;
    /// Off-screen trees only: what the target is cleared to before the UI is drawn (straight-alpha linear RGBA).
    float clear_color[4];
    /// A build longer than this is counted in the stats and logged.
    float build_budget_ms;
    SturdyUiHitTestMode hit_test_mode;
    SturdyUiTreeBuilder builder;
    void *user;
    /// Lay this tree out on the engine's worker threads together with the other parallel trees, instead of one at a time on the update
    /// thread. Set it only when the builder (and everything it touches through `user`) is safe to run on another thread. Off by default.
    SturdyBool parallel_build;
    /// Marks the tree dirty each update it returns true for; null for none.
    SturdyUiTreeDirtyCheck dirty_check;
    /// Called once with `user` when the tree is gone and its builder can never run again. May be null.
    void(STURDY_ABI_CALL *release_user)(void *user);
} SturdyUiTreeDesc;

// ---------------------------------------------------------------------------------------------------------------------------------
// Retained UI nodes
//
// A UI node is an entity that carries one layout element; nodes link to a parent node, and a node tree lays out the nodes under a root
// whenever one of them changes. Where a UI tree's builder re-declares the whole UI every time it is laid out, a node tree is data: create,
// edit, reparent and destroy nodes from game logic and the UI follows. Like every world change, node calls belong between updates (a game
// logic callback, a system, `sturdy_engine_defer`), not inside a tree builder.
// ---------------------------------------------------------------------------------------------------------------------------------

/// One node. Initialize with `sturdy_ui_node_desc_init`.
typedef struct SturdyUiNodeDesc {
    /// Set to `sizeof(SturdyUiNodeDesc)`.
    uint32_t struct_size;
    /// The element: sizing, padding, colors, corner radii. A node with an `id` reports hover and click through `sturdy_ui_node_state`.
    SturdyUiElement element;
    /// An effect and per-corner shapes for the element.
    SturdyUiElementExtras extras;
    /// Drawn inside the element after its child nodes; null or empty for none.
    const char *text;
    SturdyUiTextStyle text_style;
    /// Siblings are laid out in ascending order, ties in creation order.
    int32_t order;
    /// Zero hides the node and everything under it.
    SturdyBool visible;
    /// The parent node; a zeroed entity for a root.
    SturdyEntity parent;
} SturdyUiNodeDesc;

/// What the last layout found for a node that has an `id`.
typedef struct SturdyUiNodeState {
    SturdyBool hovered;
    SturdyBool clicked;
} SturdyUiNodeState;

STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_ui_node_desc_init(SturdyUiNodeDesc *desc);

/// Creates a node entity.
///
/// @return `STURDY_ERROR_INVALID_ARGUMENT` for a parent that does not exist or an unknown effect id.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_ui_node_spawn(SturdyEngine engine, const SturdyUiNodeDesc *desc, SturdyEntity *out_node);

/// Replaces a node's data and parent (a zeroed `parent` makes it a root). Refuses a parent that would make a loop.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_ui_node_update(SturdyEngine engine, SturdyEntity node, const SturdyUiNodeDesc *desc);

/// Destroys a node. With `recursive` non-zero everything under it goes too; otherwise its children become roots.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_ui_node_destroy(SturdyEngine engine, SturdyEntity node, SturdyBool recursive);

STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_ui_node_state(SturdyEngine engine, SturdyEntity node, SturdyUiNodeState *out_state);

/// Tells every node tree that something changed which the engine cannot see on its own. Edits made through `sturdy_ui_node_update` need no
/// call; this is for code that changes node components some other way.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_ui_node_touch(void);

/// Spawns a UI tree that lays out the nodes under `root`, only when one of them changes. `desc` is read like `sturdy_ui_tree_spawn`'s
/// (target, layer, scale, ...), except that `builder` must be null and `rebuild` is forced to on-dirty.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_ui_node_tree_spawn(SturdyEngine engine,
                                                                  SturdyEntity root,
                                                                  const SturdyUiTreeDesc *desc,
                                                                  SturdyEntity *out_tree);

STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_ui_tree_desc_init(SturdyUiTreeDesc *desc);
/// Spawns an entity whose only component is the tree. `STURDY_ERROR_INVALID_ARGUMENT` for a null builder. Not callable from inside a builder.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_ui_tree_spawn(SturdyEngine engine, const SturdyUiTreeDesc *desc, SturdyEntity *out_entity);
/// Replaces the builder (and its `user` / `release_user`). The previous `release_user` runs once the old builder is no longer in use.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_ui_tree_set_builder(SturdyEngine engine, SturdyEntity entity, SturdyUiTreeBuilder builder, void *user,
                                                                   void(STURDY_ABI_CALL *release_user)(void *user));
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_ui_tree_set_target(SturdyEngine engine, SturdyEntity entity, const SturdyUiTreeTarget *target);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_ui_tree_target(SturdyEngine engine, SturdyEntity entity, SturdyUiTreeTarget *out_target);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_ui_tree_set_rebuild_policy(SturdyEngine engine, SturdyEntity entity, SturdyUiRebuildPolicy policy, float rebuild_hz);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_ui_tree_set_layer(SturdyEngine engine, SturdyEntity entity, int32_t layer);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_ui_tree_layer(SturdyEngine engine, SturdyEntity entity, int32_t *out_layer);
/// Lays the tree out at the next update whatever its policy. Any thread.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_ui_tree_request_rebuild(SturdyEngine engine, SturdyEntity entity);
/// Points at the tree: `has_uv` false = the pointer is not on it (cancels a press in progress); otherwise `u` / `v` in [0, 1] across it. `down` is the
/// primary button. The way to drive off-screen and headless trees.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_ui_tree_point_at(SturdyEngine engine, SturdyEntity entity, SturdyBool has_uv, float u, float v, SturdyBool down);
/// Scrolls the tree by `dx` / `dy`.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_ui_tree_scroll(SturdyEngine engine, SturdyEntity entity, float dx, float dy);
/// Types committed text (UTF-8) into the tree's focused field.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_ui_tree_add_text(SturdyEngine engine, SturdyEntity entity, const char *utf8);
/// Whether the pointer was over the tree (or dragging in it) at its last build: the "did the UI take this click" answer.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_ui_tree_pointer_consumed(SturdyEngine engine, SturdyEntity entity, SturdyBool *out_consumed);

typedef struct SturdyUiTreeStats {
    uint64_t builds;
    /// Updates in which the tree was not rebuilt because its policy said it was clean.
    uint64_t skipped;
    uint64_t over_budget;
    uint64_t failed_builds;
    /// Off-screen trees: frames rendered into the target.
    uint64_t target_renders;
    double last_build_ms;
    double max_build_ms;
    /// Extent of the latest finished frame (0 before the first).
    float last_width;
    float last_height;
} SturdyUiTreeStats;

STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_ui_tree_stats(SturdyEngine engine, SturdyEntity entity, SturdyUiTreeStats *out_stats);
/// Message of the last failed build (string-output convention); empty if none.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_ui_tree_last_error(SturdyEngine engine, SturdyEntity entity, char *buffer, size_t capacity, size_t *out_length);
/// How many trees the engine laid out at its last build.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_ui_tree_count(SturdyEngine engine, uint64_t *out_count);
/// Renders every off-screen tree that has a frame its target has not shown yet. The application loop does this after each update; an embedder driving
/// frames itself calls it at the same point. `out_rendered` (may be null) receives how many targets were rendered.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_ui_tree_render_targets(SturdyEngine engine, uint64_t *out_rendered);

// ---------------------------------------------------------------------------------------------
// Update boundary hooks, runtime settings, presentation timing
// ---------------------------------------------------------------------------------------------

/// Called at the start of an update, on the thread that updates. `engine` is valid only for the call.
typedef void(STURDY_ABI_CALL *SturdyDeferredAction)(SturdyEngine engine, void *user);
/// Queues `action` to run at the start of the next update, on the updating thread and before the update schedule runs, so it can do what is forbidden
/// while systems run (remove a system, replace a module, spawn or destroy entities from a UI builder). Callable from any thread, including from inside
/// a system or a frame callback. Actions run in the order queued; one queued by another action runs in the following update. `release_user` (may be
/// null) runs with `user` after the action ran.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_engine_defer(SturdyEngine engine, SturdyDeferredAction action, void *user, void(STURDY_ABI_CALL *release_user)(void *user));

/// Called at the start of every update with the scaled delta (after queued boundary actions and the clocks advanced, before transforms propagate and the
/// update schedule runs). Nothing else touches the world then, so a hook may spawn, destroy and change entities, and register or remove systems.
typedef void(STURDY_ABI_CALL *SturdyUpdateHook)(SturdyEngine engine, double delta_seconds, void *user);
/// Registers a hook; hooks run in registration order. Callable from any thread and from inside a hook (the new hook first runs next update).
/// `release_user` (may be null) runs with `user` once the hook is removed and can never run again.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_engine_add_update_hook(SturdyEngine engine, SturdyUpdateHook hook, void *user,
                                                                      void(STURDY_ABI_CALL *release_user)(void *user), uint64_t *out_hook);
/// Removes a hook; safe from inside the hook itself. `STURDY_ERROR_NOT_AVAILABLE` for an unknown id.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_engine_remove_update_hook(SturdyEngine engine, uint64_t hook);

/// Called for every device change, including `SWITCHING` while the old device is still alive (release GPU objects tied to it now). Runs on the
/// thread making the change and must not call `sturdy_engine_switch_device`. `event` is valid only for the call.
typedef void(STURDY_ABI_CALL *SturdyDeviceObserver)(SturdyEngine engine, const SturdyDeviceChangeEvent *event, void *user);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_engine_add_device_observer(SturdyEngine engine, SturdyDeviceObserver observer, void *user,
                                                                          void(STURDY_ABI_CALL *release_user)(void *user), uint64_t *out_observer);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_engine_remove_device_observer(SturdyEngine engine, uint64_t observer);

typedef enum SturdyRuntimeSettingApplyMode {
    STURDY_RUNTIME_SETTING_NO_CHANGE = 0,
    STURDY_RUNTIME_SETTING_HOT_APPLIED = 1,
    STURDY_RUNTIME_SETTING_SURFACE_RECREATED = 2,
    STURDY_RUNTIME_SETTING_DEVICE_RECREATED = 3,
    STURDY_RUNTIME_SETTING_BACKEND_RECREATED = 4,
    STURDY_RUNTIME_SETTING_UNSUPPORTED = 5,
    STURDY_RUNTIME_SETTING_FORCE_U32 = 0x7fffffff
} SturdyRuntimeSettingApplyMode;

typedef struct SturdyRuntimeSettingsResult {
    SturdyRuntimeSettingApplyMode mode;
    char message[256];
} SturdyRuntimeSettingsResult;

/// Applies the engine-level fields of `config` to the running engine, taking the cheapest route that works (hot-apply, recreate the surface, the device
/// or the backend). Uses `graphics_backend`, `physical_device_id`, `enable_raytracing`, `enable_shader_disk_cache`, `enable_native_access`,
/// `shaders_directory` and `app_name`; window fields are ignored. `surface` names the primary surface.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_engine_apply_runtime_settings(SturdyEngine engine, SturdySurface surface, const SturdyRuntimeConfig *config,
                                                                             SturdyRuntimeSettingsResult *out_result);

/// Display-clock feedback for a surface (refresh cycle, fixed or variable refresh, measured display intervals). `available` false: the backend cannot report
/// presentation timing and everything else is unknown.
typedef struct SturdyPresentTimingFeedback {
    SturdyBool available;
    /// Each optional value is meaningful only when its `has_` flag is set.
    SturdyBool has_refresh_duration;
    SturdyBool has_variable_refresh;
    SturdyBool variable_refresh_active;
    double refresh_duration_seconds;
    uint32_t sample_count;
    double mean_display_interval;
    /// Standard deviation of the display interval.
    double display_interval_jitter;
    double max_display_interval;
    /// Frames that stayed on screen more than 1.5 refresh cycles longer than intended on a fixed-refresh display.
    uint64_t missed_refreshes;
    uint64_t presents_reported;
    uint64_t last_present_id;
    /// `steady_clock` nanoseconds the newest reported present reached the display; 0 = none yet.
    uint64_t last_display_time_ns;
    /// Frame start to display, seconds (mean + 2 sigma over the recent window).
    double frame_to_display_estimate;
} SturdyPresentTimingFeedback;

STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_engine_present_timing_feedback(SturdyEngine engine, SturdySurface surface, SturdyPresentTimingFeedback *out_feedback);

// ---------------------------------------------------------------------------------------------
// Text documents
// ---------------------------------------------------------------------------------------------
//
// An editable, versioned rope of UTF-8 text with undo and redo, line and position mapping, word and bracket navigation and search: the model behind a
// code editor. Offsets are byte offsets into the UTF-8 text and must be on character boundaries (`sturdy_document_clip_offset` snaps one). Columns are
// Unicode scalar columns, or UTF-16 code unit columns in the `utf16` calls. Owned: a document lives until `sturdy_document_destroy`. Not internally
// synchronized: use one from a single thread at a time.

typedef struct SturdyDocument {
    uint64_t token;
} SturdyDocument;

typedef struct SturdyByteRange {
    uint64_t start;
    uint64_t end;
} SturdyByteRange;

typedef struct SturdyTextPoint {
    uint64_t line;
    /// A Unicode scalar column, or a UTF-16 code unit column for the `utf16` calls.
    uint64_t column;
} SturdyTextPoint;

typedef enum SturdyEditKind {
    /// A self-contained edit: its own undo step.
    STURDY_EDIT_STANDALONE = 0,
    /// Typing: consecutive typing edits merge into one undo step.
    STURDY_EDIT_TYPING = 1,
    /// Deleting: consecutive deletions merge into one undo step.
    STURDY_EDIT_DELETION = 2,
    STURDY_EDIT_KIND_FORCE_U32 = 0x7fffffff
} SturdyEditKind;

/// One edit: replace `range` with `replacement` (`replacement_size` bytes of UTF-8, no terminator needed).
typedef struct SturdyTextEdit {
    SturdyByteRange range;
    const char *replacement;
    size_t replacement_size;
} SturdyTextEdit;

typedef enum SturdyCharClass {
    STURDY_CHAR_CLASS_WHITESPACE = 0,
    STURDY_CHAR_CLASS_WORD = 1,
    STURDY_CHAR_CLASS_PUNCTUATION = 2,
    STURDY_CHAR_CLASS_FORCE_U32 = 0x7fffffff
} SturdyCharClass;

typedef enum SturdyLineEnding {
    STURDY_LINE_ENDING_LF = 0,
    STURDY_LINE_ENDING_CRLF = 1,
    STURDY_LINE_ENDING_FORCE_U32 = 0x7fffffff
} SturdyLineEnding;

typedef struct SturdyIndentStyle {
    /// True: tabs. False: `width` spaces.
    SturdyBool tabs;
    uint64_t width;
} SturdyIndentStyle;

typedef struct SturdyLineIndent {
    uint64_t whitespace_bytes;
    uint64_t whitespace_scalars;
    SturdyBool has_tabs;
    SturdyBool has_spaces;
} SturdyLineIndent;

typedef struct SturdyDocumentStats {
    uint64_t logical_bytes;
    uint64_t backing_storage_bytes;
    uint64_t tree_nodes;
    uint64_t pieces;
    uint64_t maximum_tree_depth;
    uint64_t undo_revisions;
    uint64_t redo_revisions;
    uint64_t scalars;
    uint64_t utf16_code_units;
    uint64_t newlines;
    SturdyBool ascii;
} SturdyDocumentStats;

/// What an applied edit, undo or redo changed. The per-change details are read with `sturdy_document_change` / `sturdy_document_change_text` until the next
/// edit.
typedef struct SturdyApplyResult {
    uint64_t revision_before;
    uint64_t revision_after;
    uint32_t change_count;
} SturdyApplyResult;

typedef struct SturdyDocumentChange {
    /// The replaced range in the old text and the range the new text occupies.
    SturdyByteRange old_range;
    SturdyByteRange new_range;
} SturdyDocumentChange;

typedef enum SturdyChangeText {
    STURDY_CHANGE_TEXT_INSERTED = 0,
    STURDY_CHANGE_TEXT_DELETED = 1,
    STURDY_CHANGE_TEXT_FORCE_U32 = 0x7fffffff
} SturdyChangeText;

/// `initial` may be null for an empty document. `STURDY_ERROR_INVALID_ARGUMENT` when it is not valid UTF-8.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_document_create(const char *initial, size_t initial_size, SturdyDocument *out_document);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_document_destroy(SturdyDocument document);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_document_revision(SturdyDocument document, uint64_t *out_revision);
/// The whole text / a byte range of it (string-output convention; the text may contain NUL bytes, `out_length` counts them).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_document_text(SturdyDocument document, char *buffer, size_t capacity, size_t *out_length);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_document_slice(SturdyDocument document, SturdyByteRange range, char *buffer, size_t capacity, size_t *out_length);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_document_line_count(SturdyDocument document, uint64_t *out_count);
/// Byte range of `line` (without its terminator); `STURDY_ERROR_OUT_OF_RANGE` past the last line.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_document_line_range(SturdyDocument document, uint64_t line, SturdyByteRange *out_range);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_document_stats(SturdyDocument document, SturdyDocumentStats *out_stats);

/// Applies `edit_count` replacements as one transaction (ranges in the current text, non-overlapping). On failure (invalid range or boundary,
/// overlap, invalid UTF-8) nothing changes and the error text names the reason.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_document_apply(SturdyDocument document, const SturdyTextEdit *edits, uint32_t edit_count, SturdyEditKind kind,
                                                              SturdyApplyResult *out_result);
/// `STURDY_ERROR_NOT_AVAILABLE` when there is nothing to undo / redo.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_document_undo(SturdyDocument document, SturdyApplyResult *out_result);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_document_redo(SturdyDocument document, SturdyApplyResult *out_result);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_document_change(SturdyDocument document, uint32_t index, SturdyDocumentChange *out_change);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_document_change_text(SturdyDocument document, uint32_t index, SturdyChangeText which, char *buffer, size_t capacity,
                                                                    size_t *out_length);

STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_document_offset_to_point(SturdyDocument document, uint64_t offset, SturdyTextPoint *out_point);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_document_offset_to_utf16(SturdyDocument document, uint64_t offset, SturdyTextPoint *out_point);
/// `STURDY_ERROR_OUT_OF_RANGE` for a position past the end of the line or document.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_document_point_to_offset(SturdyDocument document, SturdyTextPoint point, uint64_t *out_offset);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_document_utf16_to_offset(SturdyDocument document, SturdyTextPoint point, uint64_t *out_offset);
/// Snaps `offset` to a character boundary (after = round up, otherwise down) and into the text.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_document_clip_offset(SturdyDocument document, uint64_t offset, SturdyBool after, uint64_t *out_offset);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_document_char_class_at(SturdyDocument document, uint64_t offset, SturdyCharClass *out_class);
/// The word around `offset`; `STURDY_ERROR_NOT_AVAILABLE` when there is none.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_document_word_range_at(SturdyDocument document, uint64_t offset, SturdyByteRange *out_range);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_document_next_word_boundary(SturdyDocument document, uint64_t offset, uint64_t *out_offset);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_document_previous_word_boundary(SturdyDocument document, uint64_t offset, uint64_t *out_offset);
/// The bracket matching the one at `offset`; `STURDY_ERROR_NOT_AVAILABLE` when there is none.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_document_matching_bracket(SturdyDocument document, uint64_t offset, uint64_t *out_offset);
/// Searches from `from` forward or backward; `STURDY_ERROR_NOT_AVAILABLE` when there is no match.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_document_find(SturdyDocument document, const char *pattern, uint64_t from, SturdyBool forward, SturdyBool case_sensitive,
                                                             SturdyByteRange *out_range);
/// Every non-overlapping match. Writes up to `capacity` ranges and reports the total in `out_count`; `STURDY_ERROR_BUFFER_TOO_SMALL` when there are more.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_document_find_all(SturdyDocument document, const char *pattern, SturdyBool case_sensitive, SturdyByteRange *out_ranges,
                                                                 uint32_t capacity, uint32_t *out_count);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_document_is_line_blank(SturdyDocument document, uint64_t line, SturdyBool *out_blank);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_document_line_indent(SturdyDocument document, uint64_t line, SturdyLineIndent *out_indent);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_document_detect_indent(SturdyDocument document, SturdyIndentStyle *out_style);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_document_detect_line_ending(SturdyDocument document, SturdyLineEnding *out_ending);

// ---------------------------------------------------------------------------------------------
// Dock workspaces
// ---------------------------------------------------------------------------------------------
//
// A tabbed, splittable, drag-to-rearrange panel layout (editor-style docking). Owned: a workspace lives until `sturdy_dock_destroy`, persists across
// frames, and is driven once per frame from inside an open UI frame (a `sturdy_ui_begin` frame or a UI tree builder): `sturdy_dock_begin_frame`, then for
// each panel `sturdy_dock_begin_panel_content` ... `sturdy_ui_end_element`, then `sturdy_dock_end_frame`. Panels are identified by UTF-8 string ids.

typedef struct SturdyDockWorkspace {
    uint64_t token;
} SturdyDockWorkspace;

typedef enum SturdyDockZone {
    /// Add as a tab of the target leaf.
    STURDY_DOCK_ZONE_CENTER = 0,
    /// Split the target leaf and put the panel on that side.
    STURDY_DOCK_ZONE_LEFT = 1,
    STURDY_DOCK_ZONE_RIGHT = 2,
    STURDY_DOCK_ZONE_TOP = 3,
    STURDY_DOCK_ZONE_BOTTOM = 4,
    STURDY_DOCK_ZONE_FORCE_U32 = 0x7fffffff
} SturdyDockZone;

/// Where a panel goes. `has_placement` false lets the workspace pick (the focused leaf, else the root).
typedef struct SturdyDockPlacement {
    SturdyBool has_placement;
    /// A node id, such as `sturdy_dock_focused_leaf` reports.
    uint32_t target_node;
    SturdyDockZone zone;
} SturdyDockPlacement;

typedef struct SturdyDockPanelInfo {
    SturdyBool closable;
    /// Bytes of the title; read it with `sturdy_dock_panel_title`.
    uint32_t title_length;
} SturdyDockPanelInfo;

/// A tab drag in progress.
typedef struct SturdyDockTabDrag {
    uint32_t source_leaf;
    /// Pointer position in the workspace's own coordinate space.
    float pointer_x;
    float pointer_y;
    /// Bytes of the dragged panel's id; read it with `sturdy_dock_active_tab_drag_panel`.
    uint32_t panel_length;
} SturdyDockTabDrag;

/// What one frame asked for. The workspace does not act on these itself: a tear-off means "the user dragged this panel out", a close request "the user
/// clicked its close button"; the caller decides.
typedef struct SturdyDockEvents {
    uint32_t tear_off_count;
    uint32_t close_request_count;
} SturdyDockEvents;

/// `id_prefix` namespaces the element ids the workspace's chrome generates (tabs, dividers, close buttons): distinct per workspace. May be null.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_dock_create(const char *id_prefix, SturdyDockWorkspace *out_workspace);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_dock_destroy(SturdyDockWorkspace workspace);
/// Adds a panel (a tab). `STURDY_ERROR_COMPONENT_PRESENT` when `id` is already there, `STURDY_ERROR_INVALID_ARGUMENT` for an invalid placement.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_dock_add_panel(SturdyDockWorkspace workspace, const char *id, const char *title, SturdyBool closable,
                                                              const SturdyDockPlacement *placement);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_dock_remove_panel(SturdyDockWorkspace workspace, const char *id);
/// Moves panel `id` from `origin` into `target` (as the window coordinator does between two windows' workspaces): accepted by `target` at `placement`, then
/// removed from `origin`. Nothing changes when `origin` lacks the panel or `target` rejects it.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_dock_transfer_panel(SturdyDockWorkspace origin, SturdyDockWorkspace target, const char *id, const SturdyDockPlacement *placement);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_dock_has_panel(SturdyDockWorkspace workspace, const char *id, SturdyBool *out_has);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_dock_is_empty(SturdyDockWorkspace workspace, SturdyBool *out_empty);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_dock_panel_info(SturdyDockWorkspace workspace, const char *id, SturdyDockPanelInfo *out_info);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_dock_panel_title(SturdyDockWorkspace workspace, const char *id, char *buffer, size_t capacity, size_t *out_length);
/// The focused leaf's node id; `STURDY_ERROR_NOT_AVAILABLE` if none.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_dock_focused_leaf(SturdyDockWorkspace workspace, uint32_t *out_node);
/// `STURDY_ERROR_NOT_AVAILABLE` when no tab is being dragged.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_dock_active_tab_drag(SturdyDockWorkspace workspace, SturdyDockTabDrag *out_drag);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_dock_active_tab_drag_panel(SturdyDockWorkspace workspace, char *buffer, size_t capacity, size_t *out_length);
/// Straight-alpha sRGB.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_dock_set_content_background(SturdyDockWorkspace workspace, const float rgba[4]);

/// Saves the layout as text (string-output convention) and restores one. `restore` fails with `STURDY_ERROR_INVALID_ARGUMENT` for malformed text or a
/// layout that refers to panels the workspace does not have.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_dock_save_layout(SturdyDockWorkspace workspace, char *buffer, size_t capacity, size_t *out_length);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_dock_restore_layout(SturdyDockWorkspace workspace, const char *layout);

/// Lays out and draws the chrome into the rectangle (`x`, `y`, `width`, `height`, in the open UI layout's coordinate space) and processes this frame's tab
/// and divider drags. Needs an open UI frame (`STURDY_ERROR_BUSY` otherwise) and must come before any `sturdy_dock_begin_panel_content`.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_dock_begin_frame(SturdyDockWorkspace workspace, float x, float y, float width, float height, float delta_seconds);
/// Opens an element covering panel `id`'s content region (only if it is the active tab of its leaf this frame); add content as children and close it with
/// `sturdy_ui_end_element`. `STURDY_ERROR_NOT_AVAILABLE` (opening nothing) for a hidden or unknown panel.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_dock_begin_panel_content(SturdyDockWorkspace workspace, const char *id);
/// Finishes the frame (drop guides, deferred drops) and keeps its events for `sturdy_dock_tear_off` / `sturdy_dock_close_request` until the next frame ends.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_dock_end_frame(SturdyDockWorkspace workspace, SturdyDockEvents *out_events);
/// Panel id of tear-off `index` and the workspace-local drop position.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_dock_tear_off(SturdyDockWorkspace workspace, uint32_t index, float *out_x, float *out_y, char *buffer, size_t capacity,
                                                             size_t *out_length);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_dock_close_request(SturdyDockWorkspace workspace, uint32_t index, char *buffer, size_t capacity, size_t *out_length);

/// Drag preview of a panel dragged out of ANOTHER workspace over this one, inside an open UI frame. `local_pointer` is workspace-local. Reports the placement
/// the pointer currently targets (drawing the drop guide); `STURDY_ERROR_NOT_AVAILABLE` when it targets none.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_dock_preview_foreign_drag_target(SturdyDockWorkspace workspace, float local_x, float local_y,
                                                                               SturdyDockPlacement *out_placement);
/// Previews (and on `released`, drops) `foreign_panel` at the pointer. `out_applied` says whether the drop was applied.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_dock_preview_foreign_drag(SturdyDockWorkspace workspace, const char *foreign_panel, float local_x, float local_y,
                                                                         SturdyBool released, SturdyBool *out_applied);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_dock_clear_foreign_drag_preview(SturdyDockWorkspace workspace);

// ---------------------------------------------------------------------------------------------
// Ragdolls
// ---------------------------------------------------------------------------------------------
//
// A ragdoll definition for an animated humanoid: one capsule per major bone, joints with human-plausible swing/twist limits, masses from anthropometric
// fractions, all built from the entity's skeleton rest pose. The definition is solver-agnostic data: create the bodies and joints in your physics
// engine from it, simulate, then feed the body rotations back with `sturdy_ragdoll_apply_body_rotations`. Owned: lives until `sturdy_ragdoll_destroy`.

typedef struct SturdyRagdoll {
    uint64_t token;
} SturdyRagdoll;

typedef struct SturdyRagdollOptions {
    uint32_t struct_size;
    float total_mass;
    /// Capsule radius as a fraction of segment length for limbs / the torso.
    float limb_radius_ratio;
    float torso_radius_ratio;
} SturdyRagdollOptions;

STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_ragdoll_options_init(SturdyRagdollOptions *options);

typedef enum SturdyRagdollJointKind {
    STURDY_RAGDOLL_JOINT_BALL = 0,
    STURDY_RAGDOLL_JOINT_HINGE = 1,
    STURDY_RAGDOLL_JOINT_KIND_FORCE_U32 = 0x7fffffff
} SturdyRagdollJointKind;

/// One rigid capsule. Its frame is its skeleton joint's frame, so a solver can start it at `rest_rotation` and read its world rotation straight back.
typedef struct SturdyRagdollBody {
    /// Skeleton joint this body drives.
    uint32_t joint;
    /// Body of the nearest simulated ancestor; 0xFFFFFFFF for the root.
    uint32_t parent_body;
    /// Humanoid slot (the engine's humanoid bone ordering, Hips = 0).
    uint32_t humanoid_bone;
    float mass;
    float radius;
    /// Tip-to-tip segment length (capsule core, excluding the caps).
    float length;
    /// Capsule center relative to the joint, in the joint's frame, and the capsule axis (unit) in that frame.
    SturdyVec3 center_offset;
    SturdyVec3 axis;
    /// Joint position and orientation in model space at rest.
    SturdyVec3 rest_position;
    SturdyQuat rest_rotation;
} SturdyRagdollBody;

typedef struct SturdyRagdollJoint {
    /// The child body this joint attaches and its parent.
    uint32_t body;
    uint32_t parent_body;
    SturdyRagdollJointKind kind;
    /// Anchor on the parent body (its frame) where the child's origin is attached.
    SturdyVec3 anchor_in_parent;
    /// Ball joints: swing/twist limits in the child's frame, relative to the parent.
    SturdyPhysicsSwingTwistLimits limits;
    /// Hinge joints: rotation axis in the child's frame and its angle range in radians.
    SturdyVec3 hinge_axis;
    float hinge_min;
    float hinge_max;
    /// Active-ragdoll motor gains (see `sturdy_physics_pd_drive`): pull toward the animated pose.
    float drive_stiffness;
    float drive_damping;
} SturdyRagdollJoint;

/// Builds a definition for the humanoid skeleton of an animated entity (a skeleton animator or an animation-graph player). Fails with
/// `STURDY_ERROR_NOT_AVAILABLE` when the entity has no skeleton or the rig has no usable humanoid mapping (hips, both legs and both arms).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_ragdoll_build(SturdyEngine engine, SturdyEntity entity, const SturdyRagdollOptions *options, SturdyRagdoll *out_ragdoll);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_ragdoll_destroy(SturdyRagdoll ragdoll);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_ragdoll_body_count(SturdyRagdoll ragdoll, uint32_t *out_count);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_ragdoll_joint_count(SturdyRagdoll ragdoll, uint32_t *out_count);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_ragdoll_total_mass(SturdyRagdoll ragdoll, float *out_mass);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_ragdoll_body(SturdyRagdoll ragdoll, uint32_t index, SturdyRagdollBody *out_body);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_ragdoll_joint(SturdyRagdoll ragdoll, uint32_t index, SturdyRagdollJoint *out_joint);
/// The body driving skeleton joint `joint`; `STURDY_ERROR_NOT_AVAILABLE` when none does.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_ragdoll_body_for_joint(SturdyRagdoll ragdoll, uint32_t joint, uint32_t *out_body);
/// Model-space orientation each body should have to match the entity's current animation pose, one per body: the targets a drive or a kinematic follow
/// tracks. Writes up to `capacity` and reports the body count in `out_count`.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_ragdoll_target_body_rotations(SturdyEngine engine, SturdyRagdoll ragdoll, SturdyEntity entity, SturdyQuat *out_rotations,
                                                                             uint32_t capacity, uint32_t *out_count);
/// Writes simulated body orientations (model space, one per body) into the entity's current pose: every driven joint takes its body's rotation relative to
/// its skeleton parent, the others keep the animation's. The result is local joint rotations, one per skeleton joint, in `out_joint_rotations`.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_ragdoll_apply_body_rotations(SturdyEngine engine, SturdyRagdoll ragdoll, SturdyEntity entity, const SturdyQuat *body_rotations,
                                                                            uint32_t body_count, SturdyQuat *out_joint_rotations, uint32_t capacity, uint32_t *out_joint_count);

// ---------------------------------------------------------------------------------------------
// Render graph (node graph)
// ---------------------------------------------------------------------------------------------
//
// The engine's node render graph (plans/render-graph-v2.md): nodes with typed pins, connected into a graph that is compiled into an immutable plan and
// executed on the GPU. This section has two parts.
//
//  * Standalone graphs (`SturdyRenderGraph`): you build one from the engine's built-in node types, import your buffers by name, execute it and read the
//    exported textures back. A graph is bound to the engine's device: release it before the engine goes away.
//  * The engine's frame graph (`sturdy_frame_graph_*`): every frame feature of the engine's own frame (the G-buffer, lighting, bloom, tone mapping, ...)
//    as an `engine.<feature>` node, which you can switch on, inspect, edit the settings of and remove.
//
// Node types a foreign language would implement (a node's execute callback records onto the C++ render graph) and replacing a frame feature's
// implementation are C++ only.

/// A standalone node render graph. Owned: lives until `sturdy_render_graph_release`.
typedef struct SturdyRenderGraph {
    uint64_t token;
} SturdyRenderGraph;

/// A node of a standalone graph. Stale ids (a removed node) are rejected, never reused for another node.
typedef struct SturdyRenderGraphNode {
    uint32_t index;
    uint32_t generation;
} SturdyRenderGraphNode;

/// A connection between two pins of a standalone graph.
typedef struct SturdyRenderGraphEdge {
    uint32_t index;
    uint32_t generation;
} SturdyRenderGraphEdge;

typedef struct SturdyRenderGraphOptions {
    uint32_t struct_size;
    /// Transient textures of different formats and sizes whose use does not overlap share device memory (see `sturdy_rhi_create_memory_heap`). A device
    /// without placed memory allocates them separately.
    SturdyBool placed_aliasing;
    /// Record a GPU timestamp pair around every pass.
    SturdyBool gpu_timestamps;
    /// How many executions may be between "started" and "GPU complete" at once. 0 means 2.
    uint32_t max_in_flight;
} SturdyRenderGraphOptions;

/// Fills `options` with `struct_size` and the defaults (no placed aliasing, no timestamps, two executions in flight).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_render_graph_options_init(SturdyRenderGraphOptions *options);

/// Creates a standalone graph on the engine's device. `options` may be null for the defaults. When the engine has no device (headless, or before the
/// renderer started) the graph is still created: it can be edited, described, saved and loaded, and `sturdy_render_graph_execute`,
/// `sturdy_render_graph_import_buffer`, `sturdy_render_graph_wait_pipelines` and the export functions return `STURDY_ERROR_NOT_AVAILABLE`.
///
/// Registered node types: `rt.blas_build` and `rt.tlas_build` (acceleration structures from imported vertex/index buffers; config `size`, `vertex_count`,
/// `triangle_count`, `vertex_stride`, `indexed`, `transforms`), `rt.ray_query` and `rt.trace_rays` (a compute kernel with ray queries, or a ray-generation /
/// miss / closest-hit pipeline, tracing a `tlas` input into a `result` texture; config `shader_path`, `module_name`, `source`, `width`, `height`, `exported`,
/// ...). `sturdy_render_graph_node_types_json` lists what is registered. Needs a ray-tracing capable device for the `rt.*` nodes; others skip.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_render_graph_create(SturdyEngine engine, const SturdyRenderGraphOptions *options, SturdyRenderGraph *out_graph);

/// Waits for what is in flight, then destroys the graph and the GPU objects it made.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_render_graph_release(SturdyRenderGraph graph);

/// The registered node type names, as a JSON array of strings.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_render_graph_node_types_json(SturdyRenderGraph graph, char *buffer, size_t capacity, size_t *out_length);

/// Adds a node of `type` named `name` (names are unique in a graph). Configure it with the `sturdy_render_graph_set_property_*` setters.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_render_graph_add_node(SturdyRenderGraph graph, const char *type, const char *name, SturdyRenderGraphNode *out_node);
/// Removes a node and its connections.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_render_graph_remove_node(SturdyRenderGraph graph, SturdyRenderGraphNode node);
/// Finds a node by name. `STURDY_ERROR_NOT_AVAILABLE` when there is none.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_render_graph_find_node(SturdyRenderGraph graph, const char *name, SturdyRenderGraphNode *out_node);

/// Connects an output pin to an input pin, validating that both exist, point the right way, have compatible types and that the input is free. A
/// `temporal_frames` of N > 0 makes it a feedback edge that reads the output of N executions ago. `out_edge` may be null.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_render_graph_connect(SturdyRenderGraph graph, SturdyRenderGraphNode from, const char *from_pin, SturdyRenderGraphNode to,
                                                                    const char *to_pin, uint32_t temporal_frames, SturdyRenderGraphEdge *out_edge);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_render_graph_disconnect(SturdyRenderGraph graph, SturdyRenderGraphEdge edge);

/// Node properties. Changing one re-declares the node's pins (a pin's size or format can depend on a property) and keeps the connections that still fit.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_render_graph_set_property_bool(SturdyRenderGraph graph, SturdyRenderGraphNode node, const char *key, SturdyBool value);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_render_graph_set_property_int(SturdyRenderGraph graph, SturdyRenderGraphNode node, const char *key, int64_t value);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_render_graph_set_property_double(SturdyRenderGraph graph, SturdyRenderGraphNode node, const char *key, double value);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_render_graph_set_property_string(SturdyRenderGraph graph, SturdyRenderGraphNode node, const char *key, const char *value);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_render_graph_set_property_doubles(SturdyRenderGraph graph, SturdyRenderGraphNode node, const char *key, const double *values,
                                                                                 size_t count);

/// A root keeps the node (and everything it needs) in the compiled plan even when nothing reads its outputs.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_render_graph_set_root(SturdyRenderGraph graph, SturdyRenderGraphNode node, SturdyBool root);
/// A one-shot node is removed from the graph once an execution has included it (fire and forget).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_render_graph_set_one_shot(SturdyRenderGraph graph, SturdyRenderGraphNode node, SturdyBool one_shot);

/// Makes a buffer of yours available to nodes under `name`: a node whose pin is named "<name>" (for the build nodes, the output pin of a node named
/// `<name>`) reads it. `size` is the buffer's size in bytes. Buffers used by acceleration structure builds need the matching RHI usage flags.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_render_graph_import_buffer(SturdyRenderGraph graph, const char *name, SturdyBuffer buffer, uint64_t size);

typedef enum SturdyRenderGraphOutcome {
    STURDY_RENDER_GRAPH_OUTCOME_COMPLETE = 0,
    /// The execution failed; `sturdy_render_graph_last_message` and `sturdy_render_graph_diagnostics_json` say why.
    STURDY_RENDER_GRAPH_OUTCOME_FAILED = 1,
    STURDY_RENDER_GRAPH_OUTCOME_CANCELLED = 2,
    /// The GPU had not finished within the timeout (the execution carries on; the next execute queues behind it).
    STURDY_RENDER_GRAPH_OUTCOME_TIMED_OUT = 3,
    STURDY_RENDER_GRAPH_OUTCOME_FORCE_U32 = 0x7fffffff
} SturdyRenderGraphOutcome;

typedef struct SturdyRenderGraphResult {
    uint32_t struct_size;
    SturdyRenderGraphOutcome outcome;
    /// Nodes in the compiled plan.
    uint32_t scheduled_nodes;
    uint32_t error_count;
    uint32_t warning_count;
    /// Queue segments the plan was cut into (1 = a single queue).
    uint32_t queue_segments;
    /// Memory heaps / textures placed on them (`SturdyRenderGraphOptions::placed_aliasing`).
    uint32_t placed_heaps;
    uint32_t placed_textures;
} SturdyRenderGraphResult;

/// Compiles (incrementally) and executes the graph, then waits up to `timeout_ms` (0 means 10000) for the GPU to finish. The call succeeds when the
/// execution ran, whatever its outcome; read `out_result->outcome`. A node whose shader is still compiling is skipped this time (see
/// `sturdy_render_graph_wait_pipelines`). `out_result` may be null.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_render_graph_execute(SturdyRenderGraph graph, uint32_t timeout_ms, SturdyRenderGraphResult *out_result);
/// The message of the last execution (empty when it succeeded).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_render_graph_last_message(SturdyRenderGraph graph, char *buffer, size_t capacity, size_t *out_length);
/// The last execution's diagnostics as a JSON array of `{severity, code, node, pin, message}`.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_render_graph_diagnostics_json(SturdyRenderGraph graph, char *buffer, size_t capacity, size_t *out_length);
/// Waits up to `timeout_ms` (0 means 10000) for the shader and pipeline compiles the nodes asked for. `out_ready` says whether they all finished.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_render_graph_wait_pipelines(SturdyRenderGraph graph, uint32_t timeout_ms, SturdyBool *out_ready);

/// An output pin marked `exported` leaves its texture to you after an execution, under the name "<node>.<pin>". The texture stays valid until
/// `sturdy_render_graph_release_export` (or the next execution replaces it) and is in the general layout. `out_width` / `out_height` may be null.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_render_graph_exported_texture(SturdyRenderGraph graph, const char *name, SturdyTexture *out_texture, uint32_t *out_width,
                                                                             uint32_t *out_height);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_render_graph_release_export(SturdyRenderGraph graph, const char *name);

/// The graph as JSON: `{revision, nodes: [{name, type, root, one_shot, config}], edges: [{from, from_pin, to, to_pin, temporal_frames}]}`.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_render_graph_describe_json(SturdyRenderGraph graph, char *buffer, size_t capacity, size_t *out_length);
/// The graph in the engine's versioned save format (see `sturdy_render_graph_load_json`).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_render_graph_save_json(SturdyRenderGraph graph, char *buffer, size_t capacity, size_t *out_length);
/// Replaces the graph's contents with a saved one (every node type in it must be registered; newer format versions are refused). Waits for what is in
/// flight first; node and edge ids from before the load are no longer valid.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_render_graph_load_json(SturdyRenderGraph graph, const char *json);

// --- node types written in your language ---
//
// Everything a built-in node does, a node of yours can do. A node type is a name and two callbacks:
//
//  * `describe` runs whenever a node of the type is added or its properties change (on any thread; keep it a pure function of the properties). It declares the
//    node's pins, kind and requirements with the `sturdy_node_decl_*` functions.
//  * `execute` runs once per graph execution, with the pins connected. It declares the node's passes with the `sturdy_node_add_*_pass` functions, naming the
//    textures and buffers by the pin they came from; the engine orders the passes, inserts the barriers, aliases transient memory and records them (in
//    parallel where they are independent).
//  * A pass's `record` callback runs later, while the engine records the frame, on whichever thread records that pass (it must be thread safe). It receives the
//    engine's own encoder as an ordinary RHI handle, so every `sturdy_rhi_*` function that records commands (pipelines, bind groups, draws, dispatches, copies,
//    ray tracing) works inside it. Do not call `_end` or `_finish` on those encoders, and do not keep them past the callback. Textures and buffers are
//    resolved to RHI handles with `sturdy_node_record_texture` / `_buffer`; bind groups you create for the pass are handed to the engine with
//    `sturdy_node_record_adopt_bind_group` and freed when the GPU is done with the execution. Pipelines you create yourself belong to you.
//
// Do not call the graph's editing functions (`sturdy_render_graph_add_node`, ...) from inside a callback: describe runs under the graph's lock.
// A blit or render pass in a node needs `STURDY_NODE_KIND_GRAPHICS` (the engine refuses to run it on another queue).

typedef struct SturdyNodeDecl { uint64_t token; } SturdyNodeDecl;       ///< valid inside a describe callback
typedef struct SturdyNodeConfig { uint64_t token; } SturdyNodeConfig;   ///< a node's properties; valid inside the callback that received it
typedef struct SturdyNodeContext { uint64_t token; } SturdyNodeContext; ///< valid inside an execute callback
typedef struct SturdyNodeRecord { uint64_t token; } SturdyNodeRecord;   ///< valid inside a record callback

/// A graph texture / buffer a node's passes refer to, as returned by `sturdy_node_pin_texture` / `_buffer`. Not an RHI handle: resolve it inside a record callback.
typedef struct SturdyNodeTexture { uint32_t index; } SturdyNodeTexture;
typedef struct SturdyNodeBuffer { uint32_t index; } SturdyNodeBuffer;

typedef enum SturdyNodeKind {
    STURDY_NODE_KIND_GRAPHICS = 0,
    STURDY_NODE_KIND_COMPUTE = 1,
    STURDY_NODE_KIND_TRANSFER = 2,
    STURDY_NODE_KIND_RAY_TRACING = 3,
    /// CPU work only; needs no queue.
    STURDY_NODE_KIND_CPU = 4,
    STURDY_NODE_KIND_FORCE_U32 = 0x7fffffff
} SturdyNodeKind;

typedef enum SturdyNodeQueue {
    /// The compiler decides.
    STURDY_NODE_QUEUE_ANY = 0,
    STURDY_NODE_QUEUE_GRAPHICS = 1,
    STURDY_NODE_QUEUE_COMPUTE = 2,
    /// A compute node that is a good candidate for the async compute queue.
    STURDY_NODE_QUEUE_ASYNC_COMPUTE = 3,
    STURDY_NODE_QUEUE_TRANSFER = 4,
    STURDY_NODE_QUEUE_FORCE_U32 = 0x7fffffff
} SturdyNodeQueue;

typedef enum SturdyNodePinDirection {
    STURDY_NODE_PIN_INPUT = 0,
    STURDY_NODE_PIN_OUTPUT = 1,
    STURDY_NODE_PIN_DIRECTION_FORCE_U32 = 0x7fffffff
} SturdyNodePinDirection;

/// How a node touches a resource through a pin; the engine maps each to the pipeline stage, access and layout it needs.
typedef enum SturdyNodePinAccess {
    STURDY_NODE_ACCESS_SAMPLED_READ = 0,
    STURDY_NODE_ACCESS_STORAGE_READ = 1,
    STURDY_NODE_ACCESS_STORAGE_WRITE = 2,
    STURDY_NODE_ACCESS_STORAGE_READ_WRITE = 3,
    STURDY_NODE_ACCESS_COLOR_ATTACHMENT_WRITE = 4,
    STURDY_NODE_ACCESS_DEPTH_ATTACHMENT_WRITE = 5,
    STURDY_NODE_ACCESS_DEPTH_ATTACHMENT_READ = 6,
    STURDY_NODE_ACCESS_TRANSFER_READ = 7,
    STURDY_NODE_ACCESS_TRANSFER_WRITE = 8,
    STURDY_NODE_ACCESS_INDIRECT_READ = 9,
    STURDY_NODE_ACCESS_VERTEX_INDEX_READ = 10,
    STURDY_NODE_ACCESS_UNIFORM_READ = 11,
    STURDY_NODE_ACCESS_ACCELERATION_STRUCTURE_READ = 12,
    STURDY_NODE_ACCESS_ACCELERATION_STRUCTURE_BUILD = 13,
    STURDY_NODE_ACCESS_PRESENT = 14,
    STURDY_NODE_ACCESS_HOST_READ = 15,
    /// A pure ordering dependency; touches no GPU memory.
    STURDY_NODE_ACCESS_TOKEN = 16,
    STURDY_NODE_ACCESS_FORCE_U32 = 0x7fffffff
} SturdyNodePinAccess;

typedef enum SturdyNodeResourceKind {
    STURDY_NODE_RESOURCE_TEXTURE = 0,
    STURDY_NODE_RESOURCE_BUFFER = 1,
    STURDY_NODE_RESOURCE_ACCELERATION_STRUCTURE = 2,
    /// Carries only ordering; no GPU memory.
    STURDY_NODE_RESOURCE_VALUE = 3,
    STURDY_NODE_RESOURCE_FORCE_U32 = 0x7fffffff
} SturdyNodeResourceKind;

typedef enum SturdyNodeLifetime {
    /// From the producer's first use to the last consumer's last use; memory may be shared.
    STURDY_NODE_LIFETIME_TRANSIENT = 0,
    /// Kept across executions until released (history, simulation state, caches).
    STURDY_NODE_LIFETIME_PERSISTENT = 1,
    STURDY_NODE_LIFETIME_FORCE_U32 = 0x7fffffff
} SturdyNodeLifetime;

typedef enum SturdyNodeMissingShaderPolicy {
    STURDY_NODE_MISSING_SHADER_SKIP = 0,
    STURDY_NODE_MISSING_SHADER_USE_FALLBACK = 1,
    STURDY_NODE_MISSING_SHADER_USE_PREVIOUS = 2,
    STURDY_NODE_MISSING_SHADER_PRESERVE_OUTPUT = 3,
    STURDY_NODE_MISSING_SHADER_CLEAR_OUTPUT = 4,
    STURDY_NODE_MISSING_SHADER_DEFER = 5,
    STURDY_NODE_MISSING_SHADER_FORCE_U32 = 0x7fffffff
} SturdyNodeMissingShaderPolicy;

typedef enum SturdyNodeFailurePolicy {
    /// The whole execution fails.
    STURDY_NODE_FAILURE_FAIL_EXECUTION = 0,
    /// The node and what needs its output are skipped; everything else runs.
    STURDY_NODE_FAILURE_SKIP_NODE = 1,
    /// As skip, but dependents with the output as an optional input still run.
    STURDY_NODE_FAILURE_OPTIONAL_EFFECT = 2,
    STURDY_NODE_FAILURE_FORCE_U32 = 0x7fffffff
} SturdyNodeFailurePolicy;

/// A pin. Set `struct_size` and zero the rest, then fill in what applies.
typedef struct SturdyNodePinDesc {
    uint32_t struct_size;
    const char *name;
    SturdyNodePinDirection direction;
    /// The connection type, checked when pins are connected: "texture", "buffer", "acceleration_structure", "value", or any name you choose. Null means the
    /// default for `resource_kind`.
    const char *type;
    SturdyNodePinAccess access;
    /// Input: may stay unconnected (check `sturdy_node_pin_connected`); a required one is a validation error when unconnected.
    SturdyBool optional;
    /// Input: takes any number of connections.
    SturdyBool multi;
    /// Output: the application can take the resource out of the graph (it keeps the node alive).
    SturdyBool exported;
    /// In the frame graph: the frame's blackboard name this pin stands for (e.g. "sturdy.render.gbuffer-albedo"). Null or empty for none.
    const char *semantic;
    /// Output: names an input pin of this node whose resource this output updates in place.
    const char *in_place_of;

    // What an output produces.
    SturdyNodeResourceKind resource_kind;
    SturdyFormat format;
    uint32_t width;
    uint32_t height;
    /// Array layers; for a 3D texture the depth.
    uint32_t depth_or_layers;
    uint32_t mip_levels;
    SturdyTextureUsage texture_usage;
    uint64_t buffer_size;
    SturdyBufferUsage buffer_usage;
    /// Acceleration structures: false = bottom level (geometry), true = top level (instances).
    SturdyBool top_level;
    SturdyNodeLifetime lifetime;
    /// Never share this resource's memory with another.
    SturdyBool alias_forbidden;
    /// Nothing is allocated: the node creates the resource itself while it executes (frame features publish their own textures this way).
    SturdyBool late_bound;
    /// How many past executions a temporal edge may read.
    uint32_t history_depth;
} SturdyNodePinDesc;

/// Declares the node: pins, kind and requirements. `config` holds the node's current properties.
typedef void(STURDY_ABI_CALL *SturdyNodeDescribeCallback)(SturdyNodeDecl decl, SturdyNodeConfig config, void *user);
/// Declares the node's passes for one execution. Return `STURDY_OK`; anything else fails the node (the execution fails or skips it per its failure policy).
typedef SturdyResult(STURDY_ABI_CALL *SturdyNodeExecuteCallback)(SturdyNodeContext context, void *user);

/// Called once with a `user` pointer when the engine will never use it again, on whichever thread drops the last reference. This is how a language with
/// a garbage collector or managed closures knows when to unpin and free what it handed over.
typedef void(STURDY_ABI_CALL *SturdyNodeUserRelease)(void *user);

typedef struct SturdyNodeTypeDesc {
    uint32_t struct_size;
    /// The type name nodes are created with (`sturdy_render_graph_add_node`), e.g. "mygame.outline". Ignored by `sturdy_frame_graph_replace_feature`.
    const char *name;
    SturdyNodeDescribeCallback describe;
    SturdyNodeExecuteCallback execute;
    /// Passed back to both callbacks. The engine keeps it for as long as the type can still run: until the type is replaced or the graph is released,
    /// and until executions that already started with it have finished.
    void *user;
    /// Called with `user` when the engine is done with the type. May be null (nothing to free). Not called when registering the type fails.
    SturdyNodeUserRelease release;
} SturdyNodeTypeDesc;

/// Registers the type in the graph (replacing a type of the same name; existing nodes of that name pick the new type up). The callbacks must stay valid while
/// the graph exists.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_render_graph_register_node_type(SturdyRenderGraph graph, const SturdyNodeTypeDesc *desc);

// Inside a describe callback.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_node_decl_set_kind(SturdyNodeDecl decl, SturdyNodeKind kind);
/// `required`: the queue must be honoured or compilation reports an error (otherwise it is a preference).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_node_decl_set_queue(SturdyNodeDecl decl, SturdyNodeQueue queue, SturdyBool required);
/// Keeps the node alive even when nothing reads its outputs (a readback, a debug draw).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_node_decl_set_side_effect(SturdyNodeDecl decl, SturdyBool side_effect);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_node_decl_set_failure_policy(SturdyNodeDecl decl, SturdyNodeFailurePolicy policy);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_node_decl_set_missing_shader_policy(SturdyNodeDecl decl, SturdyNodeMissingShaderPolicy policy);
/// A backend capability the node needs ("ray_tracing", "ray_query", "ray_tracing_pipeline", "acceleration_structures", ...); a device without it invalidates the node.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_node_decl_add_required_feature(SturdyNodeDecl decl, const char *feature);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_node_decl_add_pin(SturdyNodeDecl decl, const SturdyNodePinDesc *pin);
/// Declares the `sequence_in` / `sequence_out` ordering pins. A node placed in the engine's frame graph (`sturdy_frame_graph_insert_after`) needs them, so its
/// place in the order the frame's nodes run in is explicit; a node that replaces a frame feature keeps the feature's own. Harmless in a standalone graph.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_node_decl_add_sequence_pins(SturdyNodeDecl decl);

// A node's properties (inside any callback that receives a `SturdyNodeConfig`).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_node_config_has(SturdyNodeConfig config, const char *key, SturdyBool *out_has);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_node_config_bool(SturdyNodeConfig config, const char *key, SturdyBool fallback, SturdyBool *out_value);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_node_config_int(SturdyNodeConfig config, const char *key, int64_t fallback, int64_t *out_value);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_node_config_double(SturdyNodeConfig config, const char *key, double fallback, double *out_value);
/// The empty string when the property is not a string or not set.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_node_config_string(SturdyNodeConfig config, const char *key, char *buffer, size_t capacity, size_t *out_length);
/// A number list property; writes up to `capacity` values and reports how many there are in `out_count` (0 when not set).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_node_config_doubles(SturdyNodeConfig config, const char *key, double *out_values, size_t capacity, size_t *out_count);

// Inside an execute callback.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_node_context_config(SturdyNodeContext context, SturdyNodeConfig *out_config);
/// The node's path in the graph (nodes of subgraphs are "outer/inner").
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_node_context_path(SturdyNodeContext context, char *buffer, size_t capacity, size_t *out_length);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_node_context_execution_index(SturdyNodeContext context, uint64_t *out_index);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_node_context_frame_index(SturdyNodeContext context, uint64_t *out_index);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_node_pin_connected(SturdyNodeContext context, const char *pin, SturdyBool *out_connected);
/// The graph texture / buffer behind a pin (`STURDY_ERROR_NOT_AVAILABLE` when the pin is not connected or is not backed by one).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_node_pin_texture(SturdyNodeContext context, const char *pin, SturdyNodeTexture *out_texture);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_node_pin_buffer(SturdyNodeContext context, const char *pin, SturdyNodeBuffer *out_buffer);

typedef struct SturdyNodeStorageTextureAccess {
    SturdyNodeTexture texture;
    SturdyBool read;
    SturdyBool write;
} SturdyNodeStorageTextureAccess;

typedef struct SturdyNodeBufferAccess {
    SturdyNodeBuffer buffer;
    SturdyPipelineStage stages;
    SturdyAccessFlags access;
    /// 0 for the whole buffer.
    uint64_t offset;
    uint64_t size;
    SturdyBool read;
    SturdyBool write;
} SturdyNodeBufferAccess;

/// Records into a compute pass (`pass` valid) or, for `raw_encoder`, onto the command encoder with no pass open (`pass` is zero): the form for acceleration
/// structure builds, copies and ray tracing.
typedef SturdyResult(STURDY_ABI_CALL *SturdyNodeComputeRecordCallback)(SturdyNodeRecord record, SturdyCommandEncoder encoder, SturdyComputePassEncoder pass, void *user);

typedef struct SturdyNodeComputePassDesc {
    uint32_t struct_size;
    const char *label;
    const SturdyNodeTexture *sampled_textures;
    uint32_t sampled_texture_count;
    const SturdyNodeStorageTextureAccess *storage_textures;
    uint32_t storage_texture_count;
    const SturdyNodeBufferAccess *buffers;
    uint32_t buffer_count;
    SturdyBool raw_encoder;
    /// The pass runs even when nothing reads what it writes.
    SturdyBool side_effect;
} SturdyNodeComputePassDesc;

/// Declares a compute pass. The pass records later, after the execute callback has returned, so `user` is kept by the engine until the pass can no longer
/// run; `release` (may be null) is then called with it. If this function fails, `release` is not called and `user` stays yours.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_node_add_compute_pass(SturdyNodeContext context, const SturdyNodeComputePassDesc *desc, SturdyNodeComputeRecordCallback record,
                                                                     void *user, SturdyNodeUserRelease release);

typedef struct SturdyNodeColorAttachment {
    SturdyNodeTexture texture;
    SturdyLoadOp load_op;
    SturdyStoreOp store_op;
    float clear_color[4];
} SturdyNodeColorAttachment;

typedef struct SturdyNodeDepthAttachment {
    SturdyNodeTexture texture;
    SturdyLoadOp load_op;
    SturdyStoreOp store_op;
    float clear_depth;
    uint32_t clear_stencil;
} SturdyNodeDepthAttachment;

/// Records into the render pass. Set the viewport, scissor, pipeline and draws with the `sturdy_rhi_render_pass_*` functions.
typedef SturdyResult(STURDY_ABI_CALL *SturdyNodeRenderRecordCallback)(SturdyNodeRecord record, SturdyRenderPassEncoder pass, void *user);

typedef struct SturdyNodeRenderPassDesc {
    uint32_t struct_size;
    const char *label;
    const SturdyNodeColorAttachment *color_attachments;
    uint32_t color_attachment_count;
    /// Null for none.
    const SturdyNodeDepthAttachment *depth_attachment;
    /// Textures the pass samples in its fragment shaders.
    const SturdyNodeTexture *sampled_textures;
    uint32_t sampled_texture_count;
    const SturdyNodeBufferAccess *buffers;
    uint32_t buffer_count;
    int32_t render_area_x;
    int32_t render_area_y;
    uint32_t render_area_width;
    uint32_t render_area_height;
} SturdyNodeRenderPassDesc;

/// Declares a render pass; `user` and `release` as for `sturdy_node_add_compute_pass`.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_node_add_render_pass(SturdyNodeContext context, const SturdyNodeRenderPassDesc *desc, SturdyNodeRenderRecordCallback record,
                                                                    void *user, SturdyNodeUserRelease release);
/// A texture copy between two textures of the same format and size.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_node_add_copy_pass(SturdyNodeContext context, const char *label, SturdyNodeTexture source, SturdyNodeTexture destination);
/// A blit (scales and converts format). Needs a graphics node.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_node_add_blit_pass(SturdyNodeContext context, const char *label, SturdyNodeTexture source, SturdyNodeTexture destination,
                                                                  SturdyBool linear_filter);

// Inside a record callback.
/// The RHI texture and its default view behind a graph texture, in the layout the pass declared. Usable with every `sturdy_rhi_*` function.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_node_record_texture(SturdyNodeRecord record, SturdyNodeTexture texture, SturdyTexture *out_texture, SturdyTextureView *out_view);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_node_record_buffer(SturdyNodeRecord record, SturdyNodeBuffer buffer, SturdyBuffer *out_buffer);
/// Hands a bind group you created for this pass (a frame-transient one) to the engine, which destroys it when the GPU has finished the execution.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_node_record_adopt_bind_group(SturdyNodeRecord record, SturdyBindGroup bind_group);

// --- the engine's frame graph ---

/// Whether the engine's frames run through the node graph (`engine.<feature>` nodes) rather than the flat feature list. Both produce the same frame.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_frame_graph_installed(SturdyEngine engine, SturdyBool *out_installed);
/// Builds the default frame graph from the renderer's feature pipeline and makes the renderer run its frames through it.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_frame_graph_install(SturdyEngine engine);
/// Gives the frame back to the flat feature list.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_frame_graph_uninstall(SturdyEngine engine);
/// Throws away your edits and rebuilds the default graph.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_frame_graph_rebuild(SturdyEngine engine);
/// Adds nodes for features that joined the pipeline since the graph was built; your edits are left alone.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_frame_graph_sync_features(SturdyEngine engine);
/// `{installed, scene: <graph>, post: <graph>}`, each graph as in `sturdy_render_graph_describe_json` plus a `stage` field.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_frame_graph_describe_json(SturdyEngine engine, char *buffer, size_t capacity, size_t *out_length);
/// Removes a feature's node (`"bloom"` removes `engine.bloom`); what read its outputs is fed by whatever fed it.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_frame_graph_remove_feature(SturdyEngine engine, const char *feature);
/// Edits a node's settings. `node` is a feature name or any node's name in either stage; `STURDY_ERROR_NOT_AVAILABLE` when there is none.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_frame_graph_set_property_bool(SturdyEngine engine, const char *node, const char *key, SturdyBool value);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_frame_graph_set_property_int(SturdyEngine engine, const char *node, const char *key, int64_t value);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_frame_graph_set_property_double(SturdyEngine engine, const char *node, const char *key, double value);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_frame_graph_set_property_string(SturdyEngine engine, const char *node, const char *key, const char *value);

typedef enum SturdyFrameGraphStage {
    /// Before the scene is shaded: culling, shadows, the G-buffer.
    STURDY_FRAME_GRAPH_STAGE_SCENE = 0,
    /// Lighting and everything after it: fog, bloom, tone mapping, overlays.
    STURDY_FRAME_GRAPH_STAGE_POST = 1,
    STURDY_FRAME_GRAPH_STAGE_FORCE_U32 = 0x7fffffff
} SturdyFrameGraphStage;

/// The node type names available to `sturdy_frame_graph_insert_after`, as a JSON array of strings: the `engine.<feature>` types, `ui.layer`,
/// `ui.world_panel`, `feature.run`, and every type registered with `sturdy_frame_graph_register_node_type`.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_frame_graph_node_types_json(SturdyEngine engine, char *buffer, size_t capacity, size_t *out_length);
/// Registers a node type written in your language (see "node types written in your language") for use in the frame graph. The engine adds the
/// `sequence_in` / `sequence_out` pins to its nodes after your describe callback when it did not declare them.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_frame_graph_register_node_type(SturdyEngine engine, const SturdyNodeTypeDesc *desc);
/// Replaces a frame feature's implementation with the callbacks in `desc` (`feature` is the pipeline's feature name, e.g. "bloom" or "tone_mapping"; its node
/// becomes your type and keeps the connections to pins that still exist). The pins your type declares with the feature's `semantic` names are how it reads
/// and writes the frame's textures. `desc->name` is ignored.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_frame_graph_replace_feature(SturdyEngine engine, const char *feature, const SturdyNodeTypeDesc *desc);
/// Adds a node named `name` of `type` (a registered type) to `stage`, right after `anchor` (a feature or node name) in the order the stage's nodes run.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_frame_graph_insert_after(SturdyEngine engine, const char *anchor, SturdyFrameGraphStage stage, const char *type, const char *name);
/// Removes any node of either stage by name; what read its outputs is reconnected to what fed the input of the same semantic.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_frame_graph_remove_node(SturdyEngine engine, const char *node);
/// Connects `from_pin` of one node to `to_pin` of another in the same stage (an input takes one connection: disconnect it first).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_frame_graph_connect(SturdyEngine engine, const char *from_node, const char *from_pin, const char *to_node, const char *to_pin);
/// Cuts whatever feeds an input pin.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_frame_graph_disconnect_input(SturdyEngine engine, const char *node, const char *pin);

// ---------------------------------------------------------------------------------------------
// UI in the 3D world
// ---------------------------------------------------------------------------------------------
//
// An entity with a UI tree drawing into an off-screen target (`sturdy_ui_tree_*`, target kind off-screen), a world transform and a world UI panel shows
// its UI in the scene as a flat or curved panel at the entity's transform: centered on it, facing its +Z, `width` x `height` meters, composited into the
// frame by the node graph and hidden by whatever stands in front of it. Pointer rays routed through the `sturdy_world_ui_point*` functions arrive at the
// nearest panel's UI tree as ordinary pointer input.

typedef struct SturdyWorldUiPanel {
    uint32_t struct_size;
    /// Size in world units (meters). Both must be positive.
    float width;
    float height;
    float opacity;
    /// Scales the UI's colors in the HDR scene (1 = the UI's white is the scene's 1.0).
    float brightness;
    /// 0 = flat; otherwise the angle in radians the width spans around a vertical cylinder (a wrap-around display).
    float curvature;
    SturdyBool double_sided;
    SturdyBool visible;
    /// The panel receives pointer input from the `sturdy_world_ui_point*` functions.
    SturdyBool interactive;
} SturdyWorldUiPanel;

/// What a ray found: the panel's entity, the position on its UI in the UI's pixels, and the distance along the ray (in units of the direction's length).
typedef struct SturdyWorldUiHit {
    SturdyEntity entity;
    float pixel_x;
    float pixel_y;
    float distance;
} SturdyWorldUiHit;

/// Fills `panel` with `struct_size` and the engine's defaults (1.6 x 0.9 m, flat, opaque, visible, interactive).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_world_ui_panel_init(SturdyWorldUiPanel *panel);
/// Gives the entity a panel, or replaces the one it has.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_world_ui_set_panel(SturdyEngine engine, SturdyEntity entity, const SturdyWorldUiPanel *panel);
/// `STURDY_ERROR_COMPONENT_MISSING` when the entity has none.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_world_ui_get_panel(SturdyEngine engine, SturdyEntity entity, SturdyWorldUiPanel *out_panel);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_world_ui_remove_panel(SturdyEngine engine, SturdyEntity entity);
/// Panels currently in the scene (as of the last engine update).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_world_ui_panel_count(SturdyEngine engine, uint32_t *out_count);
/// The nearest interactive panel a ray meets, without sending it any input. `origin` and `direction` are three floats each. `out_hit` may be null.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_world_ui_pick(SturdyEngine engine, const float *origin, const float *direction, SturdyWorldUiHit *out_hit,
                                                             SturdyBool *out_found);
/// Points at the nearest panel under the ray and drives its UI tree's pointer (`down` = the button is held); every other panel's pointer leaves.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_world_ui_point(SturdyEngine engine, const float *origin, const float *direction, SturdyBool down, SturdyWorldUiHit *out_hit,
                                                              SturdyBool *out_found);
/// The same through a camera: a pixel of a `frame_width` x `frame_height` framebuffer, `view_projection` the camera's matrix (16 floats, column-major).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_world_ui_point_from_screen(SturdyEngine engine, const float *view_projection, const float *camera_position, float screen_x,
                                                                          float screen_y, float frame_width, float frame_height, SturdyBool down, SturdyBool reversed_z,
                                                                          SturdyWorldUiHit *out_hit, SturdyBool *out_found);

// ---------------------------------------------------------------------------------------------
// Gaze and foveation
// ---------------------------------------------------------------------------------------------
//
// One gaze for every source: a headset's eye tracker (OpenXR eye gaze interaction), an eye tracker on a flat display, or samples a host feeds in. The engine
// keeps a process-wide service that picks the best live source, smooths it and says what the eyes are doing; `sturdy_gaze_get_state` reads it. A host with its own
// tracker (a vendor SDK, a network bridge) pushes measurements with `sturdy_gaze_submit` and every other consumer sees them. Foveation turns a gaze into per-tile
// shading rates for a render target. The service advances once per engine update; none of this needs an engine handle.

/// What produced a gaze sample.
typedef enum SturdyGazeSource {
    STURDY_GAZE_SOURCE_NONE = 0,
    STURDY_GAZE_SOURCE_SIMULATED = 1,
    /// An eye tracker looking at a flat display.
    STURDY_GAZE_SOURCE_DISPLAY = 2,
    /// A headset's tracker through OpenXR.
    STURDY_GAZE_SOURCE_HEADSET_OPENXR = 3,
    /// A headset's tracker through a vendor extension or SDK.
    STURDY_GAZE_SOURCE_HEADSET_VENDOR = 4,
    /// No eye tracker: the head's forward direction stands in.
    STURDY_GAZE_SOURCE_HEAD_FORWARD = 5,
    /// Samples handed in by a host.
    STURDY_GAZE_SOURCE_EXTERNAL = 6,
    STURDY_GAZE_SOURCE_FORCE_U32 = 0x7fffffff
} SturdyGazeSource;

/// The coordinate frame a sample's rays are in.
typedef enum SturdyGazeSpace {
    /// Only `screen_point` is meaningful (a display tracker).
    STURDY_GAZE_SPACE_SCREEN = 0,
    /// Relative to the head: +X right, +Y up, -Z forward.
    STURDY_GAZE_SPACE_HEAD = 1,
    /// The headset's tracking space (an OpenXR reference space).
    STURDY_GAZE_SPACE_TRACKING = 2,
    STURDY_GAZE_SPACE_WORLD = 3,
    STURDY_GAZE_SPACE_FORCE_U32 = 0x7fffffff
} SturdyGazeSpace;

/// What the eyes are doing.
typedef enum SturdyEyeState {
    /// No usable gaze.
    STURDY_EYE_STATE_LOST = 0,
    STURDY_EYE_STATE_BLINK = 1,
    /// At rest on a point: the time to resolve detail.
    STURDY_EYE_STATE_FIXATION = 2,
    /// A fast jump between fixations.
    STURDY_EYE_STATE_SACCADE = 3,
    /// Following a moving target slowly.
    STURDY_EYE_STATE_PURSUIT = 4,
    STURDY_EYE_STATE_FORCE_U32 = 0x7fffffff
} SturdyEyeState;

/// One eye's ray, or the combined (cyclopean) gaze.
typedef struct SturdyGazeEye {
    /// Where the ray starts, in the sample's space, metres; zero for sources that report none.
    float origin[3];
    /// A unit vector; (0, 0, -1) when invalid.
    float direction[3];
    /// 0 (closed) to 1 (wide open); 1 when the source does not report it.
    float openness;
    /// Millimetres; 0 when unknown.
    float pupil_diameter_mm;
    SturdyBool valid;
    uint8_t reserved[3];
} SturdyGazeEye;

/// One gaze measurement. Initialise with `sturdy_gaze_sample_init`.
typedef struct SturdyGazeSample {
    /// Set to `sizeof(SturdyGazeSample)`.
    uint32_t struct_size;
    SturdyGazeSource source;
    SturdyGazeSpace space;
    uint32_t display_id;
    /// When the eyes looked there, nanoseconds on the engine's monotonic clock; 0 lets the engine stamp the arrival time.
    int64_t timestamp_ns;
    SturdyGazeEye left;
    SturdyGazeEye right;
    SturdyGazeEye combined;
    /// Where the user looks on a flat display: normalized, (0,0) top-left, (1,1) bottom-right of display `display_id`. Meaningful when `has_screen_point`.
    float screen_point[2];
    /// Metres; 0 when unknown.
    float convergence_distance_m;
    /// 0 (unreliable) to 1 (excellent).
    float confidence;
    /// The measurement is usable at all.
    SturdyBool valid;
    SturdyBool has_screen_point;
    /// Both eyes closed, as the source reports.
    SturdyBool blink;
    uint8_t reserved;
} SturdyGazeSample;

/// The gaze as the service last resolved it. Initialise with `struct_size`.
typedef struct SturdyGazeState {
    /// Set to `sizeof(SturdyGazeState)`.
    uint32_t struct_size;
    SturdyEyeState eye_state;
    /// The filtered sample of the active source.
    SturdyGazeSample sample;
    /// The newest sample's time and age at the last update, nanoseconds.
    int64_t sample_time_ns;
    int64_t age_ns;
    /// Counts samples taken in; lets a reader tell a new sample from a re-read.
    uint64_t sequence;
    /// Degrees per second.
    float angular_velocity_dps;
    float fixation_duration_s;
    /// Rate of change of the combined direction, radians per second, for extrapolating a short way ahead.
    float direction_rate[3];
    /// Some source delivered a usable gaze recently.
    SturdyBool available;
    uint8_t reserved[3];
} SturdyGazeState;

/// Fills `sample` with `struct_size` and neutral defaults (looking straight ahead, full confidence, nothing valid).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_gaze_sample_init(SturdyGazeSample *sample);

/// The current gaze. Fails with `STURDY_ERROR_UNSUPPORTED_STRUCT_SIZE` when `out_state->struct_size` is smaller than this engine's struct.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_gaze_get_state(SturdyGazeState *out_state);

/// Feeds a measurement from a tracker the host owns; every consumer of gaze (including foveation) then sees it, ranked below the engine's own headset and
/// display trackers and above a simulation. The measurement is smoothed and classified like any other.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_gaze_submit(const SturdyGazeSample *sample);

/// Looks for Tobii's Stream Engine runtime and, if it is installed, registers the eye tracker on the flat display as the engine's display gaze source (below a headset's
/// tracker, above one a host feeds in). The engine neither bundles nor links Tobii's SDK: the library is opened at run time, so a machine without it is an ordinary
/// result, not an error. `library_path` names the library (null or empty tries `STURDY_TOBII_LIBRARY`, then the usual names); `display_id` is the display the tracker
/// is mounted to (`SturdyGazeSample::display_id`); `field_of_use` is 1 for interactive use (2, analytical, needs a Tobii licence). `out_enabled` (may be null) tells
/// whether a provider was registered; the reason it was not is written to the engine log.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_gaze_enable_tobii(const char *library_path, uint32_t display_id, int32_t field_of_use, SturdyBool *out_enabled);

/// A sample's combined ray in world space. `space_to_world` is 16 floats, column-major: the rig pose for a tracking-space sample, the head pose for a head-space
/// one (ignored for a world-space one). `out_origin` and `out_direction` are three floats each; `out_ok` is false for a screen-space or invalid sample.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_gaze_to_world(const SturdyGazeSample *sample, const float *space_to_world, float *out_origin, float *out_direction,
                                                             SturdyBool *out_ok);

/// A sample's gaze direction as seen from one view (an eye's, a camera's): the point the eyes converge on, expressed in that view's space. `space_to_view` is 16
/// floats, column-major, taking the sample's space to the view's; `fallback_distance_m` is used when the sample reports no convergence distance (2 is a good
/// default). `out_direction` is three floats (a unit vector; (0, 0, -1) for an invalid sample).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_gaze_direction_in_view(const SturdyGazeSample *sample, const float *space_to_view, float fallback_distance_m,
                                                                      float *out_direction);

/// How a view maps directions to pixels: the tangents of its four edge angles (signed like OpenXR's: `tan_left` and `tan_down` are negative for a centred view)
/// and its size. A flat display seen from a distance is the same thing with `tan_right = half_width / distance`.
typedef struct SturdyViewOptics {
    /// Set to `sizeof(SturdyViewOptics)`.
    uint32_t struct_size;
    float tan_left;
    float tan_right;
    float tan_up;
    float tan_down;
    uint32_t width_px;
    uint32_t height_px;
} SturdyViewOptics;

/// Optics of a flat display seen straight on. All lengths in millimetres.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_view_optics_from_display(float width_mm, float height_mm, float viewing_distance_mm, uint32_t width_px, uint32_t height_px,
                                                                        SturdyViewOptics *out_optics);

/// Optics of an HMD eye from OpenXR's field-of-view angles (radians) and the render-target size.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_view_optics_from_fov(float angle_left, float angle_right, float angle_up, float angle_down, uint32_t width_px,
                                                                    uint32_t height_px, SturdyViewOptics *out_optics);

/// One ring of a foveation profile: out to `radius_deg` from the gaze, fragments are `1 << log2_width` by `1 << log2_height` pixels.
typedef struct SturdyFoveationRing {
    float radius_deg;
    uint8_t log2_width;
    uint8_t log2_height;
    uint8_t reserved[2];
} SturdyFoveationRing;

/// A foveation profile. Fill with `sturdy_foveation_config_init` first.
typedef struct SturdyFoveationConfig {
    /// Set to `sizeof(SturdyFoveationConfig)`.
    uint32_t struct_size;
    /// From the inside out; a tile beyond the last ring uses `periphery`.
    SturdyFoveationRing rings[3];
    SturdyFoveationRing periphery;
    /// The coarsest fragment the hardware supports per axis (2 for 4x4, 1 for 2x2, 0 turns foveation off).
    uint8_t max_log2;
    uint8_t reserved[3];
    /// Added to every radius: the tracker's accuracy.
    float tracking_error_deg;
    /// Time between the gaze sample and the frame reaching the display; the eye may move `velocity * latency` meanwhile.
    float latency_ms;
    /// Radii grow by this factor during a saccade.
    float saccade_scale;
    /// With no usable gaze, a fixed profile centred on the view with radii scaled by this.
    float fallback_scale;
} SturdyFoveationConfig;

/// Fills `config` with `struct_size` and the engine's defaults (three rings at 6, 18 and 35 degrees, up to 4x4 in the periphery).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_foveation_config_init(SturdyFoveationConfig *config);

/// Builds the per-tile shading-rate map of a view for a gaze. Each output byte is `(log2_width << 2) | log2_height` for one tile, row-major with the top row
/// first. `gaze_direction` is three floats in the view's own space (see `sturdy_gaze_direction_in_view`), or null for "no usable gaze" (a fixed profile centred
/// on the view). `out_tiles_x`, `out_tiles_y` and `out_relative_cost` (mean of 1 / fragment area; 1 is full rate everywhere) are always written when not null;
/// `out_texels` (capacity `texel_capacity` bytes, may be null to only query the size) receives the map, and `STURDY_ERROR_BUFFER_TOO_SMALL` says it did not fit.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_foveation_build_rate_map(const SturdyViewOptics *optics, uint32_t tile_width_px, uint32_t tile_height_px,
                                                                        const float *gaze_direction, SturdyEyeState eye_state, float angular_velocity_dps,
                                                                        const SturdyFoveationConfig *config, uint8_t *out_texels, uint64_t texel_capacity,
                                                                        uint32_t *out_tiles_x, uint32_t *out_tiles_y, float *out_relative_cost);

/// One display of a headset (an eye) a foveation map is wanted for.
typedef struct SturdyFoveationTarget {
    /// Set to `sizeof(SturdyFoveationTarget)`.
    uint32_t struct_size;
    /// The display's field of view edges and render-target size.
    SturdyViewOptics optics;
    /// 16 floats, column-major: takes the gaze sample's space to this display's view space (an eye's view matrix for a tracking-space sample).
    float space_to_view[16];
} SturdyFoveationTarget;

/// Builds the foveation maps for every display of a headset from one gaze sample, projecting the gaze into each display separately through that display's own optics (an
/// eye whose field of view is clipped on the nose side centres its fine region where the gaze lands in its own image). When `layered_rate_images` is false (the device has
/// one shading-rate image for both eyes of a multiview pass) the maps are merged, finest rate winning, and `out_map_count` is 1. Maps are written back to back into
/// `out_texels`, each `ceil(width_px / tile_width_px) * ceil(height_px / tile_height_px)` bytes in target order (the merged map is one such block for the first
/// target). `fallback_distance_m` is the fixation distance assumed when the sample reports none (zero or less: direction only, which is right for an OpenXR eye gaze
/// pose). A sample with no usable ray (invalid, or screen-space) gives each display the fixed profile centred on its view. `out_texels` may be null to only query
/// `out_map_count` and `out_total_texels`; `STURDY_ERROR_BUFFER_TOO_SMALL` says it did not fit.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_foveation_plan_views(const SturdyFoveationTarget *targets, uint32_t target_count, const SturdyGazeSample *sample,
                                                                    SturdyEyeState eye_state, float angular_velocity_dps, const SturdyFoveationConfig *config,
                                                                    uint32_t tile_width_px, uint32_t tile_height_px, SturdyBool layered_rate_images,
                                                                    float fallback_distance_m, uint8_t *out_texels, uint64_t texel_capacity, uint32_t *out_map_count,
                                                                    uint64_t *out_total_texels);


// ---------------------------------------------------------------------------------------------
// Input event bus (appended in ABI 0.59)
//
// One stream of input events for keyboards, mice, pointers (mouse, touch, pen and 3D rays under one set of events), touch and its gestures, controllers,
// XR devices, drag and drop and window state, with listeners, pointer capture, state queries and injection. It sits beside the polled `InputState` API
// (`sturdy_input_*` above) and the rebindable actions; none of it needs the built-in UI.
//
// A listener is a function the engine calls for each matching event, on the thread that dispatches it (the engine's update thread for platform input).
// The `SturdyInputEvent` and what it points to are valid only during the call. Return `STURDY_TRUE` to consume the event: no later listener sees it.
// ---------------------------------------------------------------------------------------------

/// What an event is. The numbering is the engine's; new kinds are appended.
typedef enum SturdyInputEventType {
    STURDY_INPUT_EVENT_KEY_DOWN = 0,
    STURDY_INPUT_EVENT_KEY_UP = 1,
    STURDY_INPUT_EVENT_KEY_REPEAT = 2,
    STURDY_INPUT_EVENT_TEXT_INPUT = 3,
    STURDY_INPUT_EVENT_COMPOSITION_START = 4,
    STURDY_INPUT_EVENT_COMPOSITION_UPDATE = 5,
    STURDY_INPUT_EVENT_COMPOSITION_END = 6,
    STURDY_INPUT_EVENT_FOCUS_IN = 7,
    STURDY_INPUT_EVENT_FOCUS_OUT = 8,
    STURDY_INPUT_EVENT_MOUSE_MOVE = 9,
    STURDY_INPUT_EVENT_MOUSE_DOWN = 10,
    STURDY_INPUT_EVENT_MOUSE_UP = 11,
    STURDY_INPUT_EVENT_MOUSE_CLICK = 12,
    STURDY_INPUT_EVENT_MOUSE_DOUBLE_CLICK = 13,
    STURDY_INPUT_EVENT_MOUSE_ENTER = 14,
    STURDY_INPUT_EVENT_MOUSE_LEAVE = 15,
    STURDY_INPUT_EVENT_MOUSE_OVER = 16,
    STURDY_INPUT_EVENT_MOUSE_OUT = 17,
    STURDY_INPUT_EVENT_WHEEL = 18,
    STURDY_INPUT_EVENT_CONTEXT_MENU = 19,
    STURDY_INPUT_EVENT_POINTER_DOWN = 20,
    STURDY_INPUT_EVENT_POINTER_UP = 21,
    STURDY_INPUT_EVENT_POINTER_MOVE = 22,
    STURDY_INPUT_EVENT_POINTER_ENTER = 23,
    STURDY_INPUT_EVENT_POINTER_LEAVE = 24,
    STURDY_INPUT_EVENT_POINTER_OVER = 25,
    STURDY_INPUT_EVENT_POINTER_OUT = 26,
    STURDY_INPUT_EVENT_POINTER_CANCEL = 27,
    STURDY_INPUT_EVENT_POINTER_GOT_CAPTURE = 28,
    STURDY_INPUT_EVENT_POINTER_LOST_CAPTURE = 29,
    STURDY_INPUT_EVENT_TOUCH_START = 30,
    STURDY_INPUT_EVENT_TOUCH_MOVE = 31,
    STURDY_INPUT_EVENT_TOUCH_END = 32,
    STURDY_INPUT_EVENT_TOUCH_CANCEL = 33,
    STURDY_INPUT_EVENT_GESTURE_TAP = 34,
    STURDY_INPUT_EVENT_GESTURE_LONG_PRESS = 35,
    STURDY_INPUT_EVENT_GESTURE_PAN_BEGIN = 36,
    STURDY_INPUT_EVENT_GESTURE_PAN = 37,
    STURDY_INPUT_EVENT_GESTURE_PAN_END = 38,
    STURDY_INPUT_EVENT_GESTURE_SWIPE = 39,
    STURDY_INPUT_EVENT_GESTURE_PINCH = 40,
    STURDY_INPUT_EVENT_GESTURE_ROTATE = 41,
    STURDY_INPUT_EVENT_GESTURE_TWO_FINGER_TAP = 42,
    STURDY_INPUT_EVENT_CONTROLLER_CONNECTED = 43,
    STURDY_INPUT_EVENT_CONTROLLER_DISCONNECTED = 44,
    STURDY_INPUT_EVENT_CONTROLLER_BUTTON_DOWN = 45,
    STURDY_INPUT_EVENT_CONTROLLER_BUTTON_UP = 46,
    STURDY_INPUT_EVENT_CONTROLLER_BUTTON_HELD = 47,
    STURDY_INPUT_EVENT_CONTROLLER_BUTTON_REPEAT = 48,
    STURDY_INPUT_EVENT_CONTROLLER_AXIS = 49,
    STURDY_INPUT_EVENT_XR_DEVICE_CONNECTED = 50,
    STURDY_INPUT_EVENT_XR_DEVICE_DISCONNECTED = 51,
    STURDY_INPUT_EVENT_XR_BUTTON_DOWN = 52,
    STURDY_INPUT_EVENT_XR_BUTTON_UP = 53,
    STURDY_INPUT_EVENT_XR_AXIS = 54,
    STURDY_INPUT_EVENT_XR_POSE = 55,
    STURDY_INPUT_EVENT_XR_HAND_JOINTS = 56,
    STURDY_INPUT_EVENT_XR_HAND_GESTURE = 57,
    STURDY_INPUT_EVENT_XR_TRACKING_LOST = 58,
    STURDY_INPUT_EVENT_XR_TRACKING_RECOVERED = 59,
    STURDY_INPUT_EVENT_DEVICE_ADDED = 60,
    STURDY_INPUT_EVENT_DEVICE_REMOVED = 61,
    STURDY_INPUT_EVENT_DEVICE_RAW = 62,
    STURDY_INPUT_EVENT_CUSTOM = 63,
    STURDY_INPUT_EVENT_DRAG_ENTER = 64,
    STURDY_INPUT_EVENT_DRAG_OVER = 65,
    STURDY_INPUT_EVENT_DROP = 66,
    STURDY_INPUT_EVENT_DRAG_LEAVE = 67,
    STURDY_INPUT_EVENT_CLIPBOARD_CHANGED = 68,
    STURDY_INPUT_EVENT_WINDOW_FOCUS_GAINED = 69,
    STURDY_INPUT_EVENT_WINDOW_FOCUS_LOST = 70,
    STURDY_INPUT_EVENT_WINDOW_MINIMIZED = 71,
    STURDY_INPUT_EVENT_WINDOW_RESTORED = 72,
    STURDY_INPUT_EVENT_WINDOW_MAXIMIZED = 73,
    STURDY_INPUT_EVENT_WINDOW_SHOWN = 74,
    STURDY_INPUT_EVENT_WINDOW_HIDDEN = 75,
    STURDY_INPUT_EVENT_WINDOW_RESIZED = 76,
    STURDY_INPUT_EVENT_WINDOW_MOVED = 77,
    STURDY_INPUT_EVENT_WINDOW_CLOSE_REQUESTED = 78,
    STURDY_INPUT_EVENT_WINDOW_SCALE_CHANGED = 79,
    STURDY_INPUT_EVENT_WINDOW_FULLSCREEN_CHANGED = 80,
    STURDY_INPUT_EVENT_POINTER_LOCK_CHANGED = 81,
    STURDY_INPUT_EVENT_FORCE_U32 = 0x7fffffff
} SturdyInputEventType;

typedef enum SturdyInputDeviceKind {
    STURDY_INPUT_DEVICE_UNKNOWN = 0,
    STURDY_INPUT_DEVICE_KEYBOARD = 1,
    STURDY_INPUT_DEVICE_MOUSE = 2,
    STURDY_INPUT_DEVICE_TOUCH = 3,
    STURDY_INPUT_DEVICE_PEN = 4,
    STURDY_INPUT_DEVICE_GAMEPAD = 5,
    /// A joystick with no gamepad mapping (flight stick, wheel, pedals).
    STURDY_INPUT_DEVICE_JOYSTICK = 6,
    STURDY_INPUT_DEVICE_XR_CONTROLLER = 7,
    STURDY_INPUT_DEVICE_XR_HAND = 8,
    STURDY_INPUT_DEVICE_XR_HEADSET = 9,
    STURDY_INPUT_DEVICE_MIDI = 10,
    /// Any other device a backend feeds in.
    STURDY_INPUT_DEVICE_HID = 11,
    /// Nothing physical: a ray an application aims, a network peer, a script.
    STURDY_INPUT_DEVICE_VIRTUAL = 12,
    STURDY_INPUT_DEVICE_FORCE_U32 = 0x7fffffff
} SturdyInputDeviceKind;

typedef enum SturdyPointerType {
    STURDY_POINTER_MOUSE = 0,
    STURDY_POINTER_TOUCH = 1,
    STURDY_POINTER_PEN = 2,
    /// A pointing ray in the world (an XR controller, a hand, a cursor in 3D).
    STURDY_POINTER_XR_RAY = 3,
    STURDY_POINTER_VIRTUAL = 4,
    STURDY_POINTER_FORCE_U32 = 0x7fffffff
} SturdyPointerType;

/// Whether the hardware or the application made an event.
typedef enum SturdyInputTrust {
    STURDY_INPUT_TRUST_HARDWARE = 0,
    STURDY_INPUT_TRUST_SYNTHETIC = 1,
    STURDY_INPUT_TRUST_FORCE_U32 = 0x7fffffff
} SturdyInputTrust;

/// `SturdyInputEvent::flags`.
typedef enum SturdyInputEventFlags {
    /// The interaction ended abnormally (focus lost, device unplugged): a release with this set is not a click.
    STURDY_INPUT_FLAG_CANCELLED = 1u << 0,
    STURDY_INPUT_FLAG_REPEAT = 1u << 1,
    /// The engine made this event to clean up after another.
    STURDY_INPUT_FLAG_DERIVED = 1u << 2,
    /// The primary pointer of its type (the first finger, the mouse).
    STURDY_INPUT_FLAG_PRIMARY = 1u << 3,
    /// The pointer carries a world-space ray (`ray_origin`, `ray_direction`).
    STURDY_INPUT_FLAG_HAS_RAY = 1u << 4,
    STURDY_INPUT_FLAG_FORCE_U32 = 0x7fffffff
} SturdyInputEventFlags;

/// A device or joint pose in world space.
typedef struct SturdyInputPose {
    float position[3];
    /// x, y, z, w.
    float orientation[4];
    float linear_velocity[3];
    float angular_velocity[3];
    SturdyBool position_valid;
    SturdyBool orientation_valid;
    SturdyBool tracked;
    /// 0 to 1.
    float confidence;
} SturdyInputPose;

/// One input event. Only the fields of its kind mean anything; the rest are zero. Set `struct_size` to `sizeof(SturdyInputEvent)` for events you build.
typedef struct SturdyInputEvent {
    uint32_t struct_size;
    SturdyInputEventType type;
    SturdyInputTrust trust;
    /// `SturdyInputEventFlags`.
    uint32_t flags;
    /// Nanoseconds on the steady clock; 0 on an event you build is replaced with the time of dispatch.
    uint64_t timestamp_ns;
    /// Dispatch order, assigned by the engine.
    uint64_t sequence;
    SturdySurface surface;
    SturdyInputDeviceKind device_kind;
    uint32_t device_id;

    /// Keyboard: the layout's key (the engine's key code), the physical position, and the modifier mask.
    int32_t key;
    int32_t scancode;
    uint32_t modifiers;
    /// Text input and composition (UTF-8); null otherwise.
    const char *text;
    int32_t composition_cursor;
    int32_t composition_selection;

    /// Pointer, mouse, touch: window coordinates (logical pixels), motion since the last event, the button that changed and the mask held after it.
    uint32_t pointer_id;
    SturdyPointerType pointer_type;
    SturdyMouseButton button;
    uint32_t buttons;
    uint32_t click_count;
    float x;
    float y;
    float delta_x;
    float delta_y;
    float pressure;
    float tilt_x;
    float tilt_y;
    float twist;
    float contact_width;
    float contact_height;
    /// `WHEEL`: lines (x right, y up).
    float wheel_x;
    float wheel_y;
    float ray_origin[3];
    float ray_direction[3];

    /// Gestures: speed in pixels/s, pinch scale (now over start) and its change, twist since the start (radians, clockwise) and its change, consecutive taps, fingers.
    float velocity_x;
    float velocity_y;
    float scale;
    float scale_delta;
    float rotation;
    float rotation_delta;
    uint32_t taps;
    uint32_t fingers;

    /// Controllers and XR: the button/axis index, its value (dead-zoned for sticks) and as read, and for XR which hand (0 left, 1 right, 2 neither).
    uint32_t control;
    float value;
    float raw_value;
    uint32_t hand;
    SturdyInputPose pose;
    /// `XR_HAND_JOINTS`: the joints (26 in OpenXR order) and their count.
    const SturdyInputPose *joints;
    uint32_t joint_count;

    /// Window events: the new size.
    float window_width;
    float window_height;

    /// Custom and raw events: an application number and bytes (copied when you dispatch or inject).
    uint32_t custom_kind;
    const void *payload;
    uint64_t payload_size;
    /// When nonzero, only listeners of this owner receive the event (capture notices).
    uint64_t target_owner;
} SturdyInputEvent;

/// A listener. Return `STURDY_TRUE` to consume the event.
typedef SturdyBool(STURDY_ABI_CALL *SturdyInputListenerFn)(const SturdyInputEvent *event, void *user);

/// What a listener hears and when. A zeroed struct (with `struct_size`) is "everything, in the default phase, forever".
typedef struct SturdyInputListenerOptions {
    uint32_t struct_size;
    /// Higher runs first within a phase.
    int32_t priority;
    /// `STURDY_TRUE`: runs before the ordinary (bubble) listeners.
    SturdyBool capture_phase;
    /// Removed after its first call.
    SturdyBool once;
    /// Only this kind of device (`STURDY_INPUT_DEVICE_UNKNOWN` = any) and, when nonzero, this device id.
    SturdyInputDeviceKind device_kind;
    uint32_t device_id;
    /// Only this surface, when `surface.id` is nonzero.
    SturdySurface surface;
    /// Skip hardware input / skip application-made input.
    SturdyBool ignore_hardware;
    SturdyBool ignore_synthetic;
    /// A context from `sturdy_input_context_create` (0 = none): the listener runs only while it is active.
    uint32_t context;
    /// An owner from `sturdy_input_owner_new` (0 = none): captured pointers' events go to the capturing owner's listeners only.
    uint64_t owner;
    /// An observer that wants captured pointers' events too.
    SturdyBool ignore_capture;
} SturdyInputListenerOptions;

/// Registers a listener for the given event types (`type_count` 0 = every type). `release_user` (may be null) runs when the listener is removed or the engine
/// shuts down. Returns the id to remove it with.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_input_listener_add(SturdyEngine engine, const SturdyInputEventType *types, uint32_t type_count,
                                                                  const SturdyInputListenerOptions *options, SturdyInputListenerFn listener, void *user,
                                                                  void(STURDY_ABI_CALL *release_user)(void *user), uint64_t *out_listener);
/// A listener may remove itself or others while it runs.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_input_listener_remove(SturdyEngine engine, uint64_t listener);
/// A token for listeners and captures that belong together (a widget, a tool).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_input_owner_new(SturdyEngine engine, uint64_t *out_owner);
/// Removes every listener of the owner and releases its pointer captures.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_input_owner_remove(SturdyEngine engine, uint64_t owner);

/// A group of listeners that can be switched on and off together. A `modal` active context silences every context with a lower priority.
typedef struct SturdyInputContextOptions {
    uint32_t struct_size;
    int32_t priority;
    SturdyBool modal;
    SturdyBool active;
} SturdyInputContextOptions;
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_input_context_create(SturdyEngine engine, const char *name, const SturdyInputContextOptions *options,
                                                                    uint32_t *out_context);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_input_context_set_active(SturdyEngine engine, uint32_t context, SturdyBool active);
/// Removes the context and its listeners.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_input_context_destroy(SturdyEngine engine, uint32_t context);

/// `owner` takes `pointer_id`: its events go to that owner alone until it is released, the pointer is released or cancelled, or focus is lost. Fails
/// (`STURDY_ERROR_NOT_AVAILABLE`) for a pointer that is not active (a mouse with no button down).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_input_pointer_capture(SturdyEngine engine, uint32_t pointer_id, uint64_t owner);
/// `owner` 0 releases whoever holds it. The previous owner gets `POINTER_LOST_CAPTURE`.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_input_pointer_release(SturdyEngine engine, uint32_t pointer_id, uint64_t owner);
/// 0 when the pointer is not captured (or unknown).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_input_pointer_capture_owner(SturdyEngine engine, uint32_t pointer_id, uint64_t *out_owner);

/// Runs an event through the listeners with the trust it carries: how a device backend written in another language (a MIDI controller, a custom HID
/// device, an XR runtime) feeds the bus. `payload` and `text` are copied.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_input_publish(SturdyEngine engine, const SturdyInputEvent *event);
/// Runs an application-made event: marked synthetic. Mouse, key, text and wheel events also reach the engine's own input (so the built-in UI reacts); the
/// listeners hear them once.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_input_inject_event(SturdyEngine engine, const SturdyInputEvent *event);

/// State, as the events left it.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_input_state_key_down(SturdyEngine engine, int32_t key, SturdyBool *out_down);
/// By physical position (the same key on any layout).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_input_state_scancode_down(SturdyEngine engine, int32_t scancode, SturdyBool *out_down);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_input_state_controller_button_down(SturdyEngine engine, uint32_t controller, uint32_t button, SturdyBool *out_down);
/// True on the frame the button went down / up.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_input_state_controller_button_pressed(SturdyEngine engine, uint32_t controller, uint32_t button, SturdyBool *out_pressed);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_input_state_controller_button_released(SturdyEngine engine, uint32_t controller, uint32_t button, SturdyBool *out_released);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_input_state_controller_axis(SturdyEngine engine, uint32_t controller, uint32_t axis, float *out_value);
/// Who produced the newest event.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_input_state_last_device(SturdyEngine engine, SturdyInputDeviceKind *out_kind, uint32_t *out_id);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_input_state_events_dispatched(SturdyEngine engine, uint64_t *out_count);

typedef struct SturdyInputPointerInfo {
    uint32_t struct_size;
    uint32_t id;
    SturdyPointerType type;
    SturdyInputDeviceKind device_kind;
    uint32_t device_id;
    float x;
    float y;
    uint32_t buttons;
    /// A button, finger or pen tip is down.
    SturdyBool active;
    SturdyBool primary;
    SturdyBool inside_window;
    float pressure;
    /// 0 when not captured.
    uint64_t capture_owner;
} SturdyInputPointerInfo;
/// `STURDY_ERROR_NOT_AVAILABLE` for an unknown pointer.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_input_state_pointer(SturdyEngine engine, uint32_t pointer_id, SturdyInputPointerInfo *out_info);
/// The ids of the pointers the bus knows (the mouse, each finger on the screen, pens, rays), in ascending order (string-output style: pass null to count).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_input_state_pointer_ids(SturdyEngine engine, uint32_t *out_ids, uint32_t capacity, uint32_t *out_count);

// ---- Controller navigation of the engine's screen UI ----

typedef struct SturdyUiNavigation {
    uint64_t token;
} SturdyUiNavigation;

typedef enum SturdyNavDirection {
    STURDY_NAV_UP = 0,
    STURDY_NAV_DOWN = 1,
    STURDY_NAV_LEFT = 2,
    STURDY_NAV_RIGHT = 3,
    STURDY_NAV_FORCE_U32 = 0x7fffffff
} SturdyNavDirection;

/// One control on screen, as the UI laid it out: its id hash and box in the UI's pixels.
typedef struct SturdyUiNavTarget {
    uint32_t key;
    float x;
    float y;
    float width;
    float height;
} SturdyUiNavTarget;

typedef struct SturdyUiNavQuery {
    const SturdyUiNavTarget *targets;
    uint32_t target_count;
    /// The control the cursor is on, when `has_current`.
    SturdyBool has_current;
    uint32_t current;
    /// The cursor.
    float from_x;
    float from_y;
    SturdyNavDirection direction;
} SturdyUiNavQuery;

typedef enum SturdyUiNavDecision {
    /// Let the engine pick (the nearest control in that direction).
    STURDY_UI_NAV_DEFAULT = 0,
    /// Go to `*out_key`.
    STURDY_UI_NAV_GOTO = 1,
    /// Handled: stay where it is.
    STURDY_UI_NAV_STAY = 2,
    STURDY_UI_NAV_FORCE_U32 = 0x7fffffff
} SturdyUiNavDecision;

/// An application's rule for where a push goes; asked before the default.
typedef SturdyUiNavDecision(STURDY_ABI_CALL *SturdyUiNavOverrideFn)(const SturdyUiNavQuery *query, uint32_t *out_key, void *user);

typedef struct SturdyUiNavigationOptions {
    uint32_t struct_size;
    SturdyBool enabled;
    /// The left stick also moves between controls (the D-pad always does).
    SturdyBool use_left_stick;
    /// A stick past this (0..1) is a push; held, it repeats after `repeat_delay_seconds` every `repeat_interval_seconds`.
    float stick_threshold;
    float repeat_delay_seconds;
    float repeat_interval_seconds;
    /// While the activate button is held the stick drags the cursor freely at this many pixels per second.
    float drag_speed;
    /// A move past the last control wraps to the far side.
    SturdyBool wrap;
    /// How much a sideways offset costs against distance along the direction.
    float cross_axis_weight;
    /// Listener priority on the bus: lower runs later, so an application listener (higher) can consume a controller event first.
    int32_t listener_priority;
    /// Optional.
    SturdyUiNavOverrideFn override_move;
    void *user;
    void(STURDY_ABI_CALL *release_user)(void *user);
} SturdyUiNavigationOptions;

/// Starts controller navigation of the engine's screen UI (the one `sturdy_ui_*` draws): the D-pad and the left stick move a cursor between controls by where
/// they are on screen, South presses the control under it (and with the stick, drags), East sends Escape. Controls are found by what the UI asked the
/// pointer about each frame. Pass null options for the defaults. Owned: lives until `sturdy_ui_navigation_destroy`.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_ui_navigation_create(SturdyEngine engine, const SturdyUiNavigationOptions *options, SturdyUiNavigation *out_navigation);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_ui_navigation_destroy(SturdyUiNavigation navigation);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_ui_navigation_set_enabled(SturdyUiNavigation navigation, SturdyBool enabled);
/// One step; `out_moved` (may be null) says whether the cursor moved.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_ui_navigation_move(SturdyUiNavigation navigation, SturdyNavDirection direction, SturdyBool *out_moved);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_ui_navigation_activate(SturdyUiNavigation navigation, SturdyBool down);
/// The control the cursor is on (`out_has_current` false when none).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_ui_navigation_current(SturdyUiNavigation navigation, SturdyBool *out_has_current, uint32_t *out_key);

// ---------------------------------------------------------------------------------------------
// Touch in the screen UI (appended in ABI 0.60)
// ---------------------------------------------------------------------------------------------
//
// The widgets handle fingers by themselves (a drag inside a scroll area scrolls it, a tap presses on lift, a lifted finger hovers nothing). These
// settings tune that, and the queries read what the UI was fed this frame for a program that draws its own touch widgets. Positions are in the UI's
// framebuffer pixels, like `sturdy_ui_pointer_position`'s source. The raw touch and gesture events are on the input bus (SturdyInputEvent).

typedef struct SturdyUiScrollSettings {
    /// The mouse drags a scroll area's content.
    SturdyBool click_and_drag_scroll;
    SturdyBool smooth_scrolling;
    float smoothing_rate;
    float wheel_multiplier;
    /// A finger dragging inside a scroll area scrolls it, with momentum.
    SturdyBool touch_drag_scroll;
    /// How far (UI units) a finger may wander and still be a tap.
    float touch_slop;
    /// How long a finger may rest before it counts as a press and hold.
    float touch_hold_seconds;
} SturdyUiScrollSettings;

STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_ui_get_scroll_settings(SturdyEngine engine, SturdyUiScrollSettings *out_settings);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_ui_set_scroll_settings(SturdyEngine engine, const SturdyUiScrollSettings *settings);

/// One finger on the screen UI.
typedef struct SturdyUiTouch {
    uint64_t id;
    float x;
    float y;
    float delta_x;
    float delta_y;
    float pressure;
    SturdyBool down;
    SturdyBool pressed;
    SturdyBool released;
    /// The system took the finger away (a palm): not a release the user meant.
    SturdyBool cancelled;
} SturdyUiTouch;

/// What the fingers did this frame, summed over the events fed in.
typedef struct SturdyUiGesture {
    /// A two-finger pinch: this frame's multiplier (1 = no change) and the size now over the size at the start.
    float pinch_scale_delta;
    float pinch_scale;
    /// A two-finger twist, radians, clockwise on screen.
    float rotation_delta;
    float pan_delta_x;
    float pan_delta_y;
    float swipe_velocity_x;
    float swipe_velocity_y;
    /// Consecutive taps (2 = double tap) on the frame one lands, else 0.
    uint32_t taps;
    SturdyBool long_press;
    SturdyBool two_finger_tap;
    float center_x;
    float center_y;
    uint32_t fingers;
} SturdyUiGesture;

/// The pointer's state: where, whether held, and whether it is a finger or pen rather than a mouse (stays after the finger lifts, until the mouse moves).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_ui_pointer_is_touch(SturdyEngine engine, SturdyBool *out_touch);
/// The number of fingers the UI knows about this frame (the ones down, and the ones that lifted this frame).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_ui_touch_count(SturdyEngine engine, uint32_t *out_count);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_ui_touch_get(SturdyEngine engine, uint32_t index, SturdyUiTouch *out_touch);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_ui_gesture(SturdyEngine engine, SturdyUiGesture *out_gesture);


// ---------------------------------------------------------------------------------------------
// RAM accounting (appended in ABI 0.61)
// ---------------------------------------------------------------------------------------------
//
// The process's RAM as stack plus heap, measured from the OS and the allocators rather than estimated: every registered thread's stack (committed
// pages, reserved address space, and the current depth for the calling thread), mimalloc and the system allocator's heap, and the OS resident set,
// so what no one claims is visible as `other_bytes`. A subsystem (or a script) can claim a share of the heap by registering an account.
//
// Threads opt in: every thread the engine starts already has, and a foreign-language thread calls `sturdy_ram_track_current_thread` first thing.
// `os_thread_count` above `stack_count` means some threads are not registered and their stacks are missing from `stack_committed_bytes`.

/// One snapshot of the process's RAM, taken by `sturdy_ram_snapshot` and read through the calls below until `sturdy_ram_snapshot_release`.
typedef struct SturdyRamSnapshot {
    uint64_t id;
} SturdyRamSnapshot;

/// A registered RAM account (see `sturdy_ram_register_account`).
typedef struct SturdyRamAccount {
    uint64_t id;
} SturdyRamAccount;

/// The totals of a snapshot. Every figure is in bytes.
typedef struct SturdyRamSummary {
    /// Held by mimalloc (the engine's own allocations).
    uint64_t mimalloc_bytes;
    /// Handed out by the system allocator and not yet freed; zero when `system_heap_measured` is false.
    uint64_t system_heap_in_use_bytes;
    /// Taken from the OS by the system allocator, in use or not.
    uint64_t system_heap_committed_bytes;
    /// `mimalloc_bytes + system_heap_committed_bytes`: RAM held by heaps.
    uint64_t heap_bytes;
    /// Committed (RAM-backed) stack pages summed over the registered threads.
    uint64_t stack_committed_bytes;
    /// Address space reserved for those stacks.
    uint64_t stack_reserved_bytes;
    /// `heap_bytes + stack_committed_bytes`: the figure the engine accounts for.
    uint64_t tracked_bytes;
    /// The OS's resident set for the process.
    uint64_t resident_bytes;
    /// Resident memory that is neither heap nor registered stack: code and library images, mapped files, driver memory, unregistered stacks.
    uint64_t other_bytes;
    /// Sum of the registered accounts.
    uint64_t accounted_bytes;
    /// Heap no account claims.
    uint64_t unaccounted_heap_bytes;
    /// Threads the OS says the process has; zero when it cannot be asked.
    uint64_t os_thread_count;
    uint32_t stack_count;
    uint32_t account_count;
    /// False on a platform with no way to ask the system allocator.
    SturdyBool system_heap_measured;
} SturdyRamSummary;

/// One thread's stack.
typedef struct SturdyRamStack {
    uint64_t thread_id;
    uint64_t reserved_bytes;
    /// Pages backed by RAM; also the high-water mark, since touched stack pages stay resident.
    uint64_t committed_bytes;
    /// How deep the stack is now. Valid only when `depth_valid` (the snapshotting thread's own entry).
    uint64_t depth_bytes;
    SturdyBool depth_valid;
    /// False when the platform gave no bounds for the thread (the sizes are then zero).
    SturdyBool measured;
} SturdyRamStack;

/// Called when a snapshot is taken, from any thread. Returns the bytes the account owns right now.
typedef uint64_t (*SturdyRamMeasureCallback)(void *user_data);

/// Registers the calling thread's stack under `name` so snapshots include it. Idempotent per thread (a second call renames); the entry goes away
/// when the thread exits.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_ram_track_current_thread(const char *name);

/// The calling thread's own stack, including its current depth, whether or not it is registered. `name` receives its registered name (string-output
/// convention; null buffer to query the length), and may be null.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_ram_current_stack(SturdyRamStack *out_stack, char *name, size_t capacity, size_t *out_name_length);

/// Takes a snapshot of the process's RAM. Release it with `sturdy_ram_snapshot_release`.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_ram_snapshot(SturdyRamSnapshot *out_snapshot);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_ram_snapshot_release(SturdyRamSnapshot snapshot);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_ram_snapshot_summary(SturdyRamSnapshot snapshot, SturdyRamSummary *out_summary);
/// The stack at `index` (below `stack_count`) and its thread's name.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_ram_snapshot_stack(SturdyRamSnapshot snapshot, uint32_t index, SturdyRamStack *out_stack,
                                                                  char *name, size_t capacity, size_t *out_name_length);
/// The account at `index` (below `account_count`): its name and the bytes it reported.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_ram_snapshot_account(SturdyRamSnapshot snapshot, uint32_t index, uint64_t *out_bytes,
                                                                    char *name, size_t capacity, size_t *out_name_length);
/// A multi-line text report of a fresh snapshot, one line per stack and account (string-output convention).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_ram_report(char *buffer, size_t capacity, size_t *out_length);

/// Claims a share of the heap: every snapshot calls `measure(user_data)` and lists the result under `name`. `measure` runs on whichever thread takes
/// the snapshot and must not register or unregister accounts. `sturdy_ram_unregister_account` waits for a measurement in flight, so `user_data` is
/// safe to free after it returns.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_ram_register_account(const char *name, SturdyRamMeasureCallback measure, void *user_data,
                                                                    SturdyRamAccount *out_account);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_ram_unregister_account(SturdyRamAccount account);

/// How many reflected types are registered.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_reflection_type_count(uint64_t *out_count);

/// Lists the registered types that carry an attribute called `attribute_name` (a tag, `SFT_ATTR_*`).
///
/// @param buffer Receives up to `capacity` ids; null to only count.
/// @param out_count Receives how many types match, which may exceed `capacity`.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_reflection_find_types_with_attribute(const char *attribute_name, SturdyReflectionId *buffer,
                                                                                    size_t capacity, size_t *out_count);

/// Whether a `derived` object may be used where `base` is expected (same type, or `base` is among its bases, through any depth).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_reflection_is_assignable_from(SturdyReflectionId base, SturdyReflectionId derived, SturdyBool *out_assignable);

/// Writes an object's fields in declaration order as bytes (the engine's reflected binary format). Null `buffer` queries the size.
///
/// @return `STURDY_ERROR_BUFFER_TOO_SMALL` when `capacity` is short (nothing is written then), `STURDY_ERROR_NOT_AVAILABLE` for a field shape the format cannot hold.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_reflection_serialize(SturdyReflectionId type, const void *object, uint8_t *buffer, size_t capacity,
                                                                    size_t *out_length);

/// Writes an object as JSON text (string-output convention); `pretty` indents it.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_reflection_to_json(SturdyReflectionId type, const void *object, SturdyBool pretty, char *buffer,
                                                                  size_t capacity, size_t *out_length);

// ---- Enums (appended in ABI 0.62) ----

/// What a reflected enum is made of.
typedef struct SturdyReflectionEnumInfo {
    /// Size and alignment of the enum's storage.
    uint32_t size;
    uint32_t align;
    uint32_t enumerator_count;
    /// The id of the underlying integer type.
    SturdyReflectionId underlying_type;
} SturdyReflectionEnumInfo;

/// Looks up a reflected enum by canonical name. `STURDY_ERROR_NOT_AVAILABLE` when none is registered.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_reflection_find_enum(const char *name, SturdyReflectionId *out_enum);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_reflection_enum_info(SturdyReflectionId enum_type, SturdyReflectionEnumInfo *out_info);
/// The enum's canonical name (string-output convention).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_reflection_enum_name(SturdyReflectionId enum_type, char *buffer, size_t capacity, size_t *out_length);
/// The enumerator at `index` (below `enumerator_count`): its value and its name.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_reflection_enum_enumerator(SturdyReflectionId enum_type, uint32_t index, int64_t *out_value, char *name,
                                                                          size_t capacity, size_t *out_name_length);
/// The value of the enumerator called `name`. `STURDY_ERROR_NOT_AVAILABLE` when there is none.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_reflection_enum_value_of(SturdyReflectionId enum_type, const char *name, int64_t *out_value);
/// The name of the (first) enumerator with `value`. `STURDY_ERROR_NOT_AVAILABLE` when there is none.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_reflection_enum_name_of(SturdyReflectionId enum_type, int64_t value, char *name, size_t capacity,
                                                                       size_t *out_name_length);

// ---- Attributes and overlays (appended in ABI 0.62) ----

typedef enum SturdyReflectionAttributeKind {
    STURDY_REFLECTION_ATTRIBUTE_BOOL = 0,
    STURDY_REFLECTION_ATTRIBUTE_INT = 1,
    STURDY_REFLECTION_ATTRIBUTE_FLOAT = 2,
    STURDY_REFLECTION_ATTRIBUTE_STRING = 3
} SturdyReflectionAttributeKind;

/// An attribute's value. Only the member named by `kind` is meaningful; a string value travels beside this struct as text.
typedef struct SturdyReflectionAttribute {
    SturdyReflectionAttributeKind kind;
    SturdyBool bool_value;
    int64_t int_value;
    double float_value;
} SturdyReflectionAttribute;

/// How many attributes a type carries, overlays included (see `sturdy_reflection_add_type_attribute`).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_reflection_type_attribute_count(SturdyReflectionId type, uint32_t *out_count);
/// The attribute at `index`: its value, its name and (for a string) its text, each by the string-output convention. Either buffer may be null.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_reflection_type_attribute(SturdyReflectionId type, uint32_t index, SturdyReflectionAttribute *out_attribute,
                                                                         char *name, size_t name_capacity, size_t *out_name_length, char *text,
                                                                         size_t text_capacity, size_t *out_text_length);
/// Adds an attribute to a type without touching the type's own metadata (a mod's overlay). For a string value pass `text`.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_reflection_add_type_attribute(SturdyReflectionId type, const char *name, SturdyReflectionAttribute value,
                                                                             const char *text);
/// Renames a type for display; the canonical name is unchanged.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_reflection_set_type_name_override(SturdyReflectionId type, const char *name);
/// The type's display name: the override when set, else the canonical name.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_reflection_effective_type_name(SturdyReflectionId type, char *buffer, size_t capacity, size_t *out_length);
/// Drops every override on the type.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_reflection_clear_type_overlay(SturdyReflectionId type);
/// The same three for a field of `type`.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_reflection_set_field_name_override(SturdyReflectionId type, SturdyReflectionId field, const char *name);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_reflection_effective_field_name(SturdyReflectionId type, SturdyReflectionId field, char *buffer,
                                                                               size_t capacity, size_t *out_length);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_reflection_clear_field_overlay(SturdyReflectionId type, SturdyReflectionId field);

// ---- Reading objects back (appended in ABI 0.62) ----

/// The inverse of `sturdy_reflection_serialize`: fills `object` from `length` bytes and reports how many were used.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_reflection_deserialize(SturdyReflectionId type, void *object, const uint8_t *bytes, size_t length,
                                                                      size_t *out_consumed);
/// The inverse of `sturdy_reflection_to_json`: fills `object` from JSON text. A field missing from the text is left as it is.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_reflection_from_json(SturdyReflectionId type, void *object, const char *json, size_t length);

// ---------------------------------------------------------------------------------------------
// CPU topology, timing, watchdog and cache directory (appended in ABI 0.62)
// ---------------------------------------------------------------------------------------------

typedef enum SturdyCpuCoreType {
    STURDY_CPU_CORE_UNKNOWN = 0,
    STURDY_CPU_CORE_EFFICIENCY = 1,
    STURDY_CPU_CORE_PERFORMANCE = 2
} SturdyCpuCoreType;

typedef enum SturdySimdLevel {
    STURDY_SIMD_SCALAR = 0,
    STURDY_SIMD_AVX = 1,
    STURDY_SIMD_AVX2 = 2,
    STURDY_SIMD_AVX512 = 3,
    STURDY_SIMD_NEON = 4,
    STURDY_SIMD_RVV = 5
} SturdySimdLevel;

/// The instruction-set features of the CPU the process runs on (the flags a SIMD dispatcher would test). An x86 flag is false on ARM and the reverse.
typedef struct SturdyCpuFeatures {
    SturdyBool sse, sse2, sse3, ssse3, sse4_1, sse4_2, popcnt;
    SturdyBool avx, avx2, fma3, f16c, bmi1, bmi2;
    SturdyBool avx512f, avx512bw, avx512cd, avx512dq, avx512vl;
    /// The CPU mixes performance and efficiency cores.
    SturdyBool hybrid;
    /// The OS saves the wide registers, so the instructions are usable and not only present.
    SturdyBool os_supports_avx, os_supports_avx512;
    SturdyBool neon, sve, rvv;
    SturdySimdLevel best_simd_level;
    char vendor[16];
    char brand[64];
} SturdyCpuFeatures;

/// One logical core.
typedef struct SturdyCpuCore {
    uint64_t l1d_bytes, l1i_bytes, l2_bytes, l3_bytes;
    uint32_t x2apic_id;
    uint32_t logical_cpu;
    /// Windows processor group; zero elsewhere.
    uint32_t processor_group;
    /// The physical core this logical core belongs to (SMT siblings share it).
    uint32_t physical_core;
    SturdyCpuCoreType type;
    /// How many entries of the extension list (`sturdy_cpu_extension_name`) this core has.
    uint32_t extension_count;
    SturdyBool os_supports_avx, os_supports_avx512;
    /// True when the extensions were read on this core, false when they were inferred from another.
    SturdyBool per_thread_isa_detected;
} SturdyCpuCore;

STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_cpu_features(SturdyCpuFeatures *out_features);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_cpu_core_count(uint32_t *out_count);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_cpu_physical_core_count(uint32_t *out_count);
/// Whether the cores differ in type or in the extensions they support.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_cpu_is_hybrid(SturdyBool *out_hybrid);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_cpu_core(uint32_t logical_index, SturdyCpuCore *out_core);
/// The core the calling thread is on right now (it may move); `type` and `x2apic_id` are what the CPU reports.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_cpu_current_core(SturdyCpuCoreType *out_type, uint32_t *out_x2apic_id);
/// The names of every ISA extension the engine knows (x86, Arm and RISC-V), by index below `sturdy_cpu_extension_count`.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_cpu_extension_count(uint32_t *out_count);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_cpu_extension_name(uint32_t extension, char *buffer, size_t capacity, size_t *out_length);
/// Whether a logical core has an extension.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_cpu_core_has_extension(uint32_t logical_index, uint32_t extension, SturdyBool *out_has);

/// A monotonic stopwatch started when it is created.
typedef struct SturdyStopwatch {
    uint64_t id;
} SturdyStopwatch;

STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_stopwatch_create(SturdyStopwatch *out_stopwatch);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_stopwatch_elapsed_seconds(SturdyStopwatch stopwatch, double *out_seconds);
/// The elapsed time as the engine writes it in logs ("1s 234ms 56us"); string-output convention.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_stopwatch_elapsed_human(SturdyStopwatch stopwatch, char *buffer, size_t capacity, size_t *out_length);
/// Starts the stopwatch over.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_stopwatch_restart(SturdyStopwatch stopwatch);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_stopwatch_destroy(SturdyStopwatch stopwatch);

/// A watchdog: a thread that notices when the code that should be calling `sturdy_watchdog_beat` stops doing so.
typedef struct SturdyWatchdog {
    uint64_t id;
} SturdyWatchdog;

/// Called from the watchdog's own thread. `stage` is the text of the last beat (valid for the call only); `seconds` how long it has been silent; `count` how many stalls so far.
typedef void (*SturdyWatchdogStallCallback)(const char *stage, double seconds, uint64_t count, void *user_data);
/// Called when beats resume after a stall; `seconds` is how long the stall lasted.
typedef void (*SturdyWatchdogRecoverCallback)(double seconds, void *user_data);

typedef struct SturdyWatchdogSettings {
    uint32_t struct_size;
    /// Silence longer than this is a stall. Default 10.
    double stall_seconds;
    /// How often the watchdog checks. Default 0.25.
    double poll_seconds;
    /// Zero disables; otherwise the process is aborted (after `on_stall`) once silence reaches this long.
    double abort_after_seconds;
    /// Names the watchdog in its log lines; may be null.
    const char *name;
    /// Log stalls and recoveries. Default true.
    SturdyBool log;
    /// Any may be null.
    SturdyWatchdogStallCallback on_stall;
    SturdyWatchdogRecoverCallback on_recover;
    /// Called just before the process aborts for `abort_after_seconds`.
    SturdyWatchdogStallCallback on_abort;
    void *user_data;
} SturdyWatchdogSettings;

STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_watchdog_settings_init(SturdyWatchdogSettings *settings);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_watchdog_create(const SturdyWatchdogSettings *settings, SturdyWatchdog *out_watchdog);
/// Reports progress. `stage` names where the loop is; it must stay valid until the next beat (a string literal is right).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_watchdog_beat(SturdyWatchdog watchdog, const char *stage);
/// While suspended (a loading screen, a modal wait) silence is not a stall; resuming counts as a beat.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_watchdog_suspend(SturdyWatchdog watchdog, SturdyBool suspended);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_watchdog_stalls(SturdyWatchdog watchdog, uint64_t *out_stalls);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_watchdog_stalled(SturdyWatchdog watchdog, SturdyBool *out_stalled);
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_watchdog_destroy(SturdyWatchdog watchdog);

/// Where the engine keeps its caches (compiled shaders, pipelines, reflection, baked textures). Setting it moves every cache under `root`.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_cache_set_root(const char *root);
/// The root set by `sturdy_cache_set_root`; `STURDY_ERROR_NOT_AVAILABLE` when none is set (each cache then uses its own default).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_cache_root(char *buffer, size_t capacity, size_t *out_length);
/// The directory a named cache lives in: `<root>/<name>` when a root is set, else `legacy_default` (may be null for an empty path).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_cache_subdirectory(const char *name, const char *legacy_default, char *buffer, size_t capacity, size_t *out_length);

// ---- Device queries beside limits and features (appended in ABI 0.62) ----

/// What a device can do with a texture format.
typedef struct SturdyFormatCapabilities {
    SturdyBool sampled;
    /// Linear filtering when sampled.
    SturdyBool filterable;
    SturdyBool color_attachment;
    /// Blending when used as a color attachment.
    SturdyBool blendable;
    /// Read-write storage-image access from shaders.
    SturdyBool storage;
    /// Sample counts it supports as a multisampled color attachment, a mask whose bits are the counts (1 | 2 | 4 ...).
    uint32_t sample_counts;
} SturdyFormatCapabilities;

STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_format_capabilities(SturdyEngine engine, SturdyFormat format, SturdyFormatCapabilities *out_capabilities);

/// One range of a batched buffer write.
typedef struct SturdyBufferWrite {
    SturdyBuffer buffer;
    uint64_t offset;
    const void *data;
    size_t data_size;
} SturdyBufferWrite;

/// Uploads several ranges in one call (cheaper than `sturdy_rhi_write_buffer` in a loop: the backend may batch them into one submission).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_write_buffers(SturdyEngine engine, const SturdyBufferWrite *writes, size_t count);

/// One memory heap of the device as the operating system sees this process's use of it.
typedef struct SturdyMemoryHeapBudget {
    /// The heap's physical capacity.
    uint64_t size_bytes;
    /// How much of it this process may use before the OS starts paging its allocations.
    uint64_t budget_bytes;
    /// How much of it this process uses now. Zero when not measured.
    uint64_t usage_bytes;
    /// Fast memory the GPU reads directly (VRAM on a discrete GPU).
    SturdyBool device_local;
} SturdyMemoryHeapBudget;

/// The number of memory heaps the device reports, and whether budget and usage come from the operating system (`measured`) or only count what this device allocated.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_memory_heap_count(SturdyEngine engine, uint32_t *out_count, SturdyBool *out_measured);
/// The budget of the heap at `index` (below `sturdy_rhi_memory_heap_count`), taken now.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_memory_heap_budget(SturdyEngine engine, uint32_t index, SturdyMemoryHeapBudget *out_budget);
/// After a device loss: what the backend knows about why (string-output convention). Empty when the device is healthy.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_device_lost_report(SturdyEngine engine, char *buffer, size_t capacity, size_t *out_length);

// ---- Resizable BAR, memory report, feature negotiation (appended in ABI 0.62) ----

typedef enum SturdyHostVisibleMemoryKind {
    /// Fast memory is behind the bus and the CPU cannot map it: uploads to device-local buffers go through staging copies.
    STURDY_HOST_VISIBLE_MEMORY_NONE = 0,
    /// A small CPU-mappable window (typically 256 MiB) without Resizable BAR; the engine does not place data in it.
    STURDY_HOST_VISIBLE_MEMORY_SMALL_APERTURE = 1,
    /// Resizable BAR (Vulkan) or the GPU upload heap (D3D12): the CPU writes the GPU's memory directly.
    STURDY_HOST_VISIBLE_MEMORY_RESIZABLE_BAR = 2,
    /// One memory for CPU and GPU (an integrated GPU, Apple silicon).
    STURDY_HOST_VISIBLE_MEMORY_UNIFIED = 3
} SturdyHostVisibleMemoryKind;

typedef struct SturdyHostVisibleDeviceMemory {
    SturdyHostVisibleMemoryKind kind;
    /// Size of the CPU-mappable fast memory; zero when the backend cannot say.
    uint64_t bytes;
    /// Whether the engine uses it: device-local buffers are written directly instead of staged, and host-written buffers the GPU reads every frame
    /// (uniforms, vertex data) live in fast memory. False for `NONE` and `SMALL_APERTURE`, and when `STURDY_RHI_REBAR=0` is set.
    SturdyBool usable;
} SturdyHostVisibleDeviceMemory;

/// How the active device lets the CPU reach its fast memory (Resizable BAR and friends).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_host_visible_device_memory(SturdyEngine engine, SturdyHostVisibleDeviceMemory *out_memory);

/// The device's tracked GPU allocations, summed. `STURDY_ERROR_NOT_AVAILABLE` on a backend that does not track.
typedef struct SturdyMemoryReportSummary {
    uint64_t live_bytes;
    uint64_t live_count;
    uint64_t peak_bytes;
    /// Bytes the backend's own allocator reports; zero (and `allocator_measured` false) when it has no such accounting.
    uint64_t allocator_bytes;
    /// The part of `live_bytes` that came from the backend's allocator.
    uint64_t tracked_allocator_bytes;
    uint64_t swept_count;
    /// Bytes the allocator holds that no tracked allocation accounts for: the number a leak or a bypassed allocation shows up in.
    int64_t untracked_bytes;
    SturdyBool allocator_measured;
    /// How many kinds `sturdy_rhi_memory_report_kind` can be asked about.
    uint32_t kind_count;
} SturdyMemoryReportSummary;

typedef struct SturdyMemoryKindTotals {
    uint64_t live_count;
    uint64_t live_bytes;
    uint64_t peak_bytes;
    uint64_t allocated_count;
    uint64_t freed_count;
} SturdyMemoryKindTotals;

/// One live GPU allocation.
typedef struct SturdyTrackedAllocation {
    uint64_t id;
    uint64_t size_bytes;
    /// Index of the allocation's kind, as `sturdy_rhi_memory_report_kind` numbers them.
    uint32_t kind;
    /// In memory the GPU reads directly (VRAM on a discrete GPU) rather than host memory.
    SturdyBool device_local;
} SturdyTrackedAllocation;

STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_memory_report_summary(SturdyEngine engine, SturdyMemoryReportSummary *out_summary);
/// The totals of one kind (buffer, texture, render target, ...) and its name (string-output convention; may be null).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_memory_report_kind(SturdyEngine engine, uint32_t kind, SturdyMemoryKindTotals *out_totals, char *name,
                                                                      size_t capacity, size_t *out_name_length);
/// The live allocations. `buffer` receives up to `capacity` of them; `out_count` how many are live (it may exceed `capacity`).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_memory_report_allocations(SturdyEngine engine, SturdyTrackedAllocation *buffer, size_t capacity,
                                                                             size_t *out_count);
/// The label the creator gave the allocation with `id` (empty when it gave none). `STURDY_ERROR_NOT_AVAILABLE` when it is no longer live.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_memory_allocation_label(SturdyEngine engine, uint64_t id, char *buffer, size_t capacity,
                                                                           size_t *out_length);

/// What device creation did with one feature: asked for, got, or missing.
typedef struct SturdyFeatureStatus {
    SturdyBool supported;
    SturdyBool requested_required;
    SturdyBool requested_optional;
    SturdyBool enabled;
    /// Required but not available (device creation would have failed; seen when the report is read from a failed attempt).
    SturdyBool missing_required;
    /// Optional and not available: silently left off.
    SturdyBool unavailable_optional;
} SturdyFeatureStatus;

STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_feature_status(SturdyEngine engine, uint32_t index, SturdyFeatureStatus *out_status);

/// The numeric properties behind the features (ray tracing limits are also in `sturdy_rhi_ray_tracing_properties`). A property of a feature the device does not have is zero.
typedef struct SturdyFeatureProperties {
    uint32_t struct_size;
    uint32_t mesh_max_task_work_group_invocations;
    uint32_t mesh_max_mesh_work_group_invocations;
    uint32_t mesh_max_output_vertices;
    uint32_t mesh_max_output_primitives;
    uint32_t mesh_max_multiview_view_count;
    uint32_t mesh_max_payload_size;
    uint32_t shading_rate_min_tile_width;
    uint32_t shading_rate_min_tile_height;
    uint32_t shading_rate_max_tile_width;
    uint32_t shading_rate_max_tile_height;
    uint32_t subgroup_min_size;
    uint32_t subgroup_max_size;
    /// Bit masks of the shader stages and operation classes subgroups support, as the backend reports them.
    uint32_t subgroup_supported_stage_mask;
    uint32_t subgroup_supported_operation_mask;
    uint32_t descriptor_max_update_after_bind;
    uint32_t descriptor_max_variable_count;
    SturdyBool sparse_standard_2d_block_shape;
    SturdyBool sparse_standard_3d_block_shape;
    SturdyBool sparse_aligned_mip_size;
    SturdyBool sparse_non_resident_strict;
} SturdyFeatureProperties;

STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_rhi_feature_properties(SturdyEngine engine, SturdyFeatureProperties *out_properties);

// ---- Reflection: more of the builder, and enums from outside (appended in ABI 0.62) ----

/// Sets the type's reflected base, for assignability and inherited field lookup.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_reflection_type_builder_set_base(SturdyReflectionTypeBuilder builder, SturdyReflectionId base_type);
/// Sets the schema version the type reports (default 1); a change in version is how saved data tells its layout moved.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_reflection_type_builder_set_schema_version(SturdyReflectionTypeBuilder builder, uint32_t version);
/// Adds an attribute (a tag for tools and mods) to the type. For a string value pass `text`.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_reflection_type_builder_add_attribute(SturdyReflectionTypeBuilder builder, const char *name,
                                                                                    SturdyReflectionAttribute value, const char *text);

typedef struct SturdyReflectionEnumerator {
    const char *name;
    int64_t value;
} SturdyReflectionEnumerator;

/// Registers an enum described by a foreign caller (a Rust or Python enum a mod wants the engine's tools and serializers to know).
/// `size`/`align` are the storage's, `enumerators` is copied. The enum is found afterwards with `sturdy_reflection_find_enum`.
///
/// @return `STURDY_ERROR_INVALID_ARGUMENT` when the name is taken or the description is empty or malformed.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_reflection_register_enum(const char *canonical_name, uint32_t size, uint32_t align,
                                                                        const SturdyReflectionEnumerator *enumerators, uint32_t enumerator_count,
                                                                        SturdyReflectionId *out_enum);
/// Removes an enum registered by `sturdy_reflection_register_enum` (or any other); lookups no longer find it.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_reflection_unregister_enum(SturdyReflectionId enum_type);

// ---- Static members and constructors of a type built from outside (appended in ABI 0.62) ----

/// A parameterized constructor body: builds an instance in the uninitialized storage `destination` (which is `sturdy_reflection_type_size` bytes,
/// suitably aligned) from `args`, one already-typed pointer per parameter. `user_data` is always null (constructors have no override or hook
/// mechanism); it exists so the callback has the shape of the other reflection callbacks.
typedef void(STURDY_ABI_CALL *SturdyReflectionConstructorFn)(void *destination, const void *const *args, void *user_data);

/// Declares a static data member: `address` is where it lives for the life of the process, and is never owned by the type. A trivial field is
/// copied bytewise; otherwise `copy_get`/`copy_set` are called with a null object. Read and write it with `sturdy_reflection_get_static_field`
/// and `sturdy_reflection_set_static_field`.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_reflection_type_builder_add_static_field(SturdyReflectionTypeBuilder builder, const char *name,
                                                                                        void *address, uint32_t size, uint32_t align,
                                                                                        SturdyReflectionId field_type, SturdyBool is_trivial,
                                                                                        SturdyReflectionFieldGetFn copy_get,
                                                                                        SturdyReflectionFieldSetFn copy_set);
/// Declares a static method: `invoke` is called with a null `object`. Call it with `sturdy_reflection_invoke_static_method`.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_reflection_type_builder_add_static_method(SturdyReflectionTypeBuilder builder, const char *name,
                                                                                         SturdyReflectionId return_type,
                                                                                         const SturdyReflectionId *param_types, uint32_t param_count,
                                                                                         SturdyReflectionMethodFn invoke);
/// Declares a constructor taking `param_types`. Constructors are told apart by their parameter types, so two with the same list are the same.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_reflection_type_builder_add_constructor(SturdyReflectionTypeBuilder builder,
                                                                                       const SturdyReflectionId *param_types, uint32_t param_count,
                                                                                       SturdyReflectionConstructorFn invoke);

/// How many parameterized constructors a type has (those declared with `SFT_REFLECT_CONSTRUCTOR` or `add_constructor`; the default, copy and move
/// constructors are not among them).
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_reflection_constructor_count(SturdyReflectionId type, uint32_t *out_count);
/// The parameter types of the constructor at `index`. `buffer` receives up to `capacity`; `out_count` how many there are.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_reflection_constructor_params(SturdyReflectionId type, uint32_t index, SturdyReflectionId *buffer,
                                                                             uint32_t capacity, uint32_t *out_count);
/// Builds an instance of `type` in `destination` with the constructor whose parameter types are exactly `param_types`, from `args` (one pointer per
/// parameter). The caller owns the new object and destroys it as the type's destroy callback says.
///
/// @return `STURDY_ERROR_NOT_AVAILABLE` when the type has no constructor with that signature, `STURDY_ERROR_CALLBACK_FAILED` when it threw.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_reflection_construct(SturdyReflectionId type, void *destination, const SturdyReflectionId *param_types,
                                                                    uint32_t param_count, const void *const *args);

/// How much RAM one object of a reflected type occupies.
typedef struct SturdyReflectionFootprint {
    /// The object itself.
    uint64_t inline_bytes;
    /// What it owns on the heap, as the allocator sizes blocks (vector capacity, string buffers, pointer targets, ...).
    uint64_t heap_bytes;
    /// Values the walk could not look into (a type neither reflected nor reporting its own heap). Non-zero means the total is a lower bound.
    uint64_t opaque_values;
} SturdyReflectionFootprint;

/// Measures `object` (which must point at an instance of `type`, see `sturdy_reflection_type_size`) by walking its reflected fields. A type
/// registered through the builder has no native walker: it reports its size and `opaque_values` of 1.
STURDY_ABI SturdyResult STURDY_ABI_CALL sturdy_reflection_footprint(SturdyReflectionId type, const void *object, SturdyReflectionFootprint *out_footprint);

#ifdef __cplusplus
} // extern "C"
#endif

#endif // STURDY_FFI_STURDY_H
