#pragma once

/// Internal plumbing shared by every C ABI entry point: the exception firewall, the thread-local
/// error slot, and the scope-bound handle table.
///
/// Nothing here is part of the ABI. It exists so that `Sturdy.h`'s guarantees — no exception
/// escapes, no stale handle is dereferenced — are implemented once rather than restated in every
/// exported function.

#include <Foundation/Foundation.hpp>

#include <exception>
#include <functional>

#include <Engine/GameLogic.hpp>
#include <new>
#include <string>
#include <string_view>
#include <utility>

#include <FFI/Sturdy.h>

namespace SFT::Engine {
    class Engine;
} // namespace SFT::Engine

namespace SFT::Ffi {

    /// Records `message` as the calling thread's most recent error and returns `result` so callers
    /// can `return set_error(...)` directly.
    ///
    /// @param result Status to return. Passing `STURDY_OK` is a contradiction and is never done;
    ///        use `clear_error()` for the success path.
    /// @param message Human-readable detail, copied into thread-local storage.
    ///
    /// @return `result`, unchanged.
    /// @note This function does not throw exceptions. If copying `message` would allocate and
    ///       fail, the stored detail is truncated or dropped rather than propagating.
    SturdyResult set_error(SturdyResult result, std::string_view message) noexcept;

    /// A callback that is about to report failure through a bare boolean (an `on_engine_initialized`) may leave the reason here; the code that
    /// invoked it adds it to the error it builds. Per thread; taking it clears it.
    void set_callback_failure_detail(std::string message) noexcept;
    [[nodiscard]] std::string take_callback_failure_detail() noexcept;

    /// Like `set_error`, for a failure that arrived as a C++ exception: the trace includes the engine scopes the exception unwound through
    /// (the logical stack at the throw), which are gone by the time a `catch` runs.
    SturdyResult set_exception_error(SturdyResult result, std::string_view message) noexcept;

    /// Marks the start of an ABI call on this thread: forgets any error origin recorded by earlier, already-handled failures, so the trace of
    /// a failure is always one that happened during the call that is reporting it.
    void begin_call() noexcept;

    /// Clears the calling thread's error slot. Called on every successful path so a stale message
    /// from an earlier failure is never mistaken for detail about the current call.
    ///
    /// @note This function does not throw exceptions.
    void clear_error() noexcept;

    /// Kinds a handle token can refer to. Stored alongside every token so a `SturdyFrame` passed
    /// where a `SturdyEngine` is expected is rejected rather than reinterpreted — the two are
    /// structurally identical at the ABI, so this is the only thing that can tell them apart.
    enum class HandleKind : u32 {
        Engine = 1,
        Frame = 2,
        Commands = 3,
        /// Unlike the others, a scene handle is owned by the caller and lives until it is
        /// explicitly released rather than dying with a callback scope.
        GltfScene = 4,
        /// Also owned: a task outlives the call that spawned it.
        Task = 5,
        /// Also owned: recording spans multiple calls, so the encoder must outlive each of them.
        /// Lives until `sturdy_rhi_command_encoder_finish`/`_release`.
        CommandEncoder = 6,
        /// Also owned, scoped to the render pass it records. Lives until `sturdy_rhi_render_pass_end`.
        RenderPassEncoder = 7,
        /// Also owned, scoped to the compute pass it records. Lives until `sturdy_rhi_compute_pass_end`.
        ComputePassEncoder = 8,
        /// Also owned: a caller-managed ring-buffer data series for `sturdy_ui_graph_draw`, meant to
        /// outlive any single frame (e.g. live telemetry). Lives until
        /// `sturdy_ui_graph_series_release`.
        GraphSeries = 9,
        /// Also owned: recording spans multiple calls, like `CommandEncoder`. Lives until
        /// `sturdy_rhi_render_bundle_encoder_finish`/`_release`. The bundle it produces is a plain
        /// resource handle (`SturdyRenderBundle`), not a token, so it needs no `HandleKind` of its
        /// own — same split as `CommandEncoder` (owned) vs. `SturdyCommandBuffer` (resource).
        RenderBundleEncoder = 10,
        /// Also owned: an in-progress `SFT::Reflection::TypeInfoBuilder`. Lives until
        /// `sturdy_reflection_type_builder_finish`/`_discard`.
        ReflectionTypeBuilder = 11,
        /// Also owned: animation loaded from a file on its own. Lives until `sturdy_animation_set_release`.
        AnimationSet = 12,
        /// Also owned (audio): sounds, voices, streams, sinks and captures live until their release/stop call.
        AudioSound = 13,
        AudioVoice = 14,
        AudioStream = 15,
        AudioSink = 16,
        AudioCapture = 17,
        /// Also owned: a native plugin library and the modules it added. Lives until `sturdy_plugin_release`.
        Plugin = 18,
        /// Also owned (async I/O): operations, the objects they produce, and one-shot HTTP responders. Live until their release / respond call.
        AsyncOp = 19,
        AsyncObject = 20,
        HttpResponder = 21,
        /// Also owned: a tray icon. Lives until `sturdy_tray_destroy`.
        Tray = 22,
        /// Also owned (physics): each lives until its `_destroy` call.
        PhysicsStepper = 23,
        PhysicsLayers = 24,
        PhysicsWorld = 25,
        PhysicsCharacter = 26,
        PhysicsContactFilter = 27,
        PhysicsSurfaces = 28,
        PhysicsCloth = 29,
        /// Also owned: a text document, until `sturdy_document_destroy`.
        Document = 30,
        /// Also owned: a dock workspace, until `sturdy_dock_destroy`.
        DockWorkspace = 31,
        /// Also owned: a ragdoll definition, until `sturdy_ragdoll_destroy`.
        Ragdoll = 32,
        /// Also owned: a set of input actions and their bindings, until `sturdy_input_action_map_destroy`.
        InputActionMap = 33,
        /// Also owned (audio nodes): an effect, a source (custom, or a graph playing as one), a routing graph and a set of game parameters. Each lives
        /// until it is handed to the engine (which takes ownership of effects, sources and graphs) or released.
        AudioEffect = 34,
        AudioSource = 35,
        AudioGraph = 36,
        AudioParameters = 37,
        /// Also owned (audio acoustics): a material table, a voxel grid, the BVH built from one, a solved room response, a physical reverb and a
        /// live spectrum analyzer. Each lives until its release call.
        AudioMaterials = 38,
        AudioVoxelGrid = 39,
        AudioVoxelScene = 40,
        AudioRoomResponse = 41,
        AudioPhysicalReverb = 42,
        AudioSpectrum = 43,
        /// Also owned: a standalone audio system (an `AudioWorld` with no engine behind it), until `sturdy_audio_system_release`.
        AudioSystem = 44,
        /// Also owned (audio media): a streaming encoder, a recorder, a loudness meter, an RTP sender and receiver and a network output sink.
        AudioEncoder = 45,
        AudioRecorder = 46,
        AudioLoudness = 47,
        AudioRtpSender = 48,
        AudioRtpReceiver = 49,
        AudioNetworkSink = 50,
        /// Also owned: a standalone node render graph (definition, scheduler, backend), until `sturdy_render_graph_release`.
        RenderGraph = 51,
        /// Scoped to the callback that receives it (like a frame handle): a node declaration, a node's properties, an execute context and a record context
        /// of a node type written in a foreign language.
        NodeDecl = 52,
        NodeConfig = 53,
        NodeContext = 54,
        NodeRecord = 55,
        /// Also owned: controller navigation of the screen UI, until `sturdy_ui_navigation_destroy`.
        UiNavigation = 56,
        /// Also owned (standalone animation library): each lives until its release call.
        AnimSkeleton = 57,
        AnimClip = 58,
        AnimMorphSet = 59,
        AnimGraph = 60,
        AnimGraphInstance = 61,
        /// Also owned (audio tools): a tempo map, a music player, a sound cue and the player that plays cues. Each lives until its release call.
        AudioTempoMap = 62,
        AudioMusicPlayer = 63,
        AudioCue = 64,
        AudioCuePlayer = 65,
    };

    /// Mints a token referring to `pointer`, valid until `revoke_handle`.
    ///
    /// Tokens come from a monotonically increasing 64-bit counter and are never reused. That is
    /// what makes a stale token safe: it can only ever resolve to "expired", never to a different
    /// object that happens to occupy the same slot.
    ///
    /// @param kind Kind the token refers to.
    /// @param pointer Borrowed object. Must outlive the matching `revoke_handle` call.
    ///
    /// @return The new token, never 0.
    /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
    [[nodiscard]] u64 mint_handle(HandleKind kind, void *pointer);

    /// Invalidates `token`. Subsequent resolution reports `STURDY_ERROR_HANDLE_EXPIRED`.
    ///
    /// @param token Token previously returned by `mint_handle`. Unknown tokens are ignored.
    /// @note This function does not throw exceptions.
    void revoke_handle(u64 token) noexcept;

    /// Resolves `token` to the object it refers to.
    ///
    /// @param token Token to resolve.
    /// @param kind Kind the caller expects.
    /// @param out_pointer Receives the borrowed pointer on success.
    ///
    /// @return `STURDY_OK`; `STURDY_ERROR_HANDLE_EXPIRED` when the token was valid but its scope
    ///         has ended; `STURDY_ERROR_INVALID_HANDLE` when it was never minted or carries a
    ///         different kind.
    /// @note This function does not throw exceptions. The error slot is populated on failure.
    [[nodiscard]] SturdyResult resolve_handle(u64 token, HandleKind kind, void **out_pointer) noexcept;

    /// Resolves an engine handle to the engine it refers to.
    ///
    /// Shared by every `sturdy_engine_*`, `sturdy_rhi_*`, and `sturdy_native_*` entry point, so the
    /// scope and kind checks behave identically across all of them.
    ///
    /// @param engine Handle supplied to a game-logic callback.
    /// @param out_engine Receives the borrowed engine on success.
    ///
    /// @return `STURDY_OK`, or the handle failure `resolve_handle` reported.
    /// @note This function does not throw exceptions. The error slot is populated on failure.
    [[nodiscard]] SturdyResult resolve_engine(SturdyEngine engine, Engine::Engine **out_engine) noexcept;

    /// A completion callback for a live module change that remembers a failure for `sturdy_module_take_failure`.
    [[nodiscard]] std::function<void(Engine::GameLogicResult)> module_failure_recorder(Engine::Engine &engine);


    /// Writes `text` into a caller-supplied buffer following the ABI's string-output convention.
    ///
    /// @param text Source text, not required to be null-terminated.
    /// @param buffer Destination, or null to query the required size.
    /// @param capacity Bytes available in `buffer`.
    /// @param out_length Receives the required size including the null terminator. May be null.
    ///
    /// @return `STURDY_OK`, or `STURDY_ERROR_BUFFER_TOO_SMALL` when `text` did not fit — in which
    ///         case `buffer` still receives a truncated but null-terminated result, so a caller
    ///         that ignores the status gets a short string rather than an unterminated one.
    /// @note This function does not throw exceptions.
    [[nodiscard]] SturdyResult copy_string_out(std::string_view text,
                                               char *buffer,
                                               usize capacity,
                                               usize *out_length) noexcept;

    /// Mints a handle for the duration of a scope and revokes it on the way out.
    ///
    /// This is what enforces `Sturdy.h`'s rule that a handle is only usable inside the callback
    /// that received it: the token dies with the C++ scope that owns the referenced object,
    /// whether the callback returned normally or the stack is unwinding.
    class ScopedHandle {
      public:
        /// Mints a token for `pointer`.
        ///
        /// @param kind Kind to mint.
        /// @param pointer Borrowed object, which must outlive this guard.
        ///
        /// @note This function has no separate failure status; exceptions raised by operations it invokes propagate to the caller.
        ScopedHandle(HandleKind kind, void *pointer) : token_(mint_handle(kind, pointer)) {}

        /// Revokes the token.
        ///
        /// @note This function does not throw exceptions.
        ~ScopedHandle() { revoke_handle(token_); }

        /// Disables this construction form for `ScopedHandle`.
        ///
        /// @note This overload is deleted; attempting to call it is a compile-time error.
        ScopedHandle(const ScopedHandle &) = delete;
        /// Assigns a new value to this `ScopedHandle`.
        ///
        /// @return Returns `*this` so the operation can be chained.
        /// @note This overload is deleted; attempting to call it is a compile-time error.
        ScopedHandle &operator=(const ScopedHandle &) = delete;

        /// Returns the minted token.
        ///
        /// @return Returns the current token value.
        /// @note This function does not throw exceptions.
        [[nodiscard]] u64 token() const noexcept { return token_; }

      private:
        u64 token_;
    };

    /// Runs `body` behind the ABI's exception firewall.
    ///
    /// Every exported function routes through this. C++ exception unwinding has no defined
    /// behavior across a C ABI — and the Microsoft and Itanium ABIs disagree about its mechanics
    /// anyway — so nothing may escape, including from destructors running during unwind.
    ///
    /// @param body Callable returning `SturdyResult`.
    ///
    /// @return `body`'s result, or an error status describing the exception it raised.
    /// @note This function does not throw exceptions.
    template <typename Body>
    [[nodiscard]] SturdyResult guarded(Body &&body) noexcept {
        begin_call();
        try {
            const SturdyResult result = std::forward<Body>(body)();
            if (result == STURDY_OK) {
                clear_error();
            }
            return result;
        } catch (const std::bad_alloc &) {
            return set_exception_error(STURDY_ERROR_OUT_OF_MEMORY, "allocation failed");
        } catch (const std::exception &error) {
            return set_exception_error(STURDY_ERROR_INTERNAL, error.what());
        } catch (...) {
            return set_exception_error(STURDY_ERROR_INTERNAL,
                                       "an unrecognized C++ exception reached the ABI boundary");
        }
    }

    /// Releases UI state the ABI created for the engine (see Ui.cpp). Safe to call when there is none.
    void release_ui_state() noexcept;

} // namespace SFT::Ffi
