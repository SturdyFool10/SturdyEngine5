//! Raw `cxx` bindings for devices that compute without a window (`Core/ComputeContext.hpp`): a graphics device of its own on the GPU you
//! choose, independent of the engine's renderer. The safe side is `sturdy::compute`.

#[cxx::bridge(namespace = "sturdy_rs::compute")]
pub mod ffi {
    /// What the backend allows in the way of threads (`RHI::RenderThreadingCapabilities`).
    #[derive(Debug, Clone, Copy, PartialEq, Eq)]
    struct ComputeThreading {
        /// Graphics calls may only come from the thread that made the device.
        requires_owner_thread: bool,
        platform_allows_threads: bool,
        allows_dedicated_render_thread: bool,
        allows_parallel_command_recording: bool,
    }

    unsafe extern "C++" {
        include!("sturdy_rs/compute.hpp");

        /// `Core::ComputeContext`, owned by whichever `UniquePtr` holds it.
        type ComputeContext;

        /// `backend`: 0 Auto, 1 Vulkan, 2 D3D12, 3 Metal, 4 WebGPU. Null, with the reason in `message`, when no device could be made.
        fn open_compute(backend: u8, physical_device_id: &str, message: &mut String) -> UniquePtr<ComputeContext>;
        /// The `RHI::RhiDevice*` as an integer: the RHI bridge (`sturdy_sys::rhi`) owns that type.
        fn compute_rhi_device(context: Pin<&mut ComputeContext>) -> usize;
        fn compute_threading(context: &ComputeContext) -> ComputeThreading;
        fn compute_adapter_name(context: &ComputeContext) -> String;
        fn compute_wait_idle(context: Pin<&mut ComputeContext>);
    }
}
