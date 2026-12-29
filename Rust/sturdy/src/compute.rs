//! Compute on any GPU, from any thread, with no window.
//!
//! The engine's own graphics device belongs to its renderer and its loop, and there is one of it. A [`ComputeDevice`] is another: a device of
//! its own on a GPU you choose, made without a window, so **any number of them can exist at once, on different GPUs or the same one**, each
//! doing its own work whatever the others (or the renderer) are doing.
//!
//! # Threads
//!
//! A [`ComputeDevice`] can be used from any thread, and any number of threads at once:
//!
//! * Where the graphics API allows it (the backend says so: [`ComputeDevice::is_queued`] is false), a call runs on the calling thread, one at a
//!   time, under a lock.
//! * Where it does not (Vulkan, as the engine uses it, wants every graphics call on the thread that made the device), the device has a thread of
//!   its own and a call from another thread is **queued** to it, run there in the order queued, and its result handed back. The caller blocks
//!   for it ([`ComputeDevice::with`]), or does not ([`ComputeDevice::spawn`], [`ComputeDevice::submit`]).
//!
//! Either way the caller does not have to know which: the same calls work, and a shader run from two threads simply happens one after the other.
//!
//! # What there is
//!
//! * [`ComputeDevice::with`] runs any RHI work (buffers, pipelines, command encoding: everything [`crate::rhi::Rhi`] has) on the device.
//! * [`ComputeDevice::shader`] and [`ComputeShader::run`] are the common case done for you: load a compute shader, hand it buffers, get buffers back.
//!
//! Only Vulkan can make a device without a window so far; the other graphics APIs report [`ComputeError`].

use crate::device::{enumerate_adapters, Adapter};
use crate::rhi::{
    AccessFlags, BindGroupDesc, BindGroupEntry, BindGroupHandle, BindGroupLayoutDesc, BindGroupLayoutEntry, BindGroupLayoutHandle, BindingType, BufferBarrier, BufferCopy, BufferDesc, BufferHandle,
    BufferUsage, CommandEncoderDesc, ComputePipelineDesc, ComputePipelineHandle, Format, MemoryLocation, PipelineLayoutDesc, PipelineLayoutHandle, PipelineStage, QueueClass, Rhi, ShaderEntry, ShaderLanguage,
    ShaderModuleDesc, ShaderModuleHandle, ShaderStage, StorageTextureAccess,
};
use cxx::UniquePtr;
use std::cell::Cell;
use std::fmt;
use std::panic::{catch_unwind, resume_unwind, AssertUnwindSafe};
use std::sync::mpsc::{self, Receiver, Sender};
use std::sync::{Arc, Mutex};
use std::thread::{self, JoinHandle};
use sturdy_sys::compute::ffi;

/// Why a compute device or a shader run failed.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct ComputeError(pub String);

impl fmt::Display for ComputeError {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        f.write_str(&self.0)
    }
}

impl std::error::Error for ComputeError {}

fn err(what: &str, e: impl fmt::Debug) -> ComputeError {
    ComputeError(format!("{what}: {e:?}"))
}

/// Which GPU a [`ComputeDevice`] is made on.
#[derive(Debug, Clone, Default)]
pub struct ComputeRequest {
    /// A GPU's [`Adapter::stable_id`], its [`Adapter::physical_device_id`], or part of its name (any case). `None`: the best one, preferring a
    /// discrete GPU.
    pub adapter: Option<String>,
}

impl ComputeRequest {
    pub fn adapter(id: impl Into<String>) -> Self {
        ComputeRequest { adapter: Some(id.into()) }
    }

    /// The adapter this names among `adapters`.
    pub fn resolve<'a>(&self, adapters: &'a [Adapter]) -> Result<&'a Adapter, ComputeError> {
        match self.adapter.as_deref().map(str::trim).filter(|s| !s.is_empty()) {
            Some(q) => adapters
                .iter()
                .find(|a| a.stable_id == q || a.physical_device_id == q)
                .or_else(|| adapters.iter().find(|a| a.name.to_lowercase().contains(&q.to_lowercase())))
                .ok_or_else(|| ComputeError(format!("no GPU matches `{q}`: there are {}", adapters.iter().map(|a| a.name.as_str()).collect::<Vec<_>>().join(", ")))),
            None => adapters
                .iter()
                .find(|a| a.device_type.to_lowercase().contains("discrete"))
                .or_else(|| adapters.first())
                .ok_or_else(|| ComputeError("this machine has no GPU".into())),
        }
    }
}

/// A unit of work for a device's own thread.
type Task = Box<dyn for<'a> FnOnce(&mut Rhi<'a>) + Send + 'static>;

/// The C++ device and the RHI pointer into it. Moved between threads only when the backend says its calls need no particular thread.
struct Context {
    device: UniquePtr<ffi::ComputeContext>,
    rhi: *mut sturdy_sys::rhi::ffi::RhiDevice,
}

// SAFETY: a `Context` is moved to another thread only for a backend whose threading capabilities say graphics calls need no owner thread, and is
// only used by one thread at a time (a lock, or the one thread that owns it).
unsafe impl Send for Context {}

impl Context {
    fn rhi(&mut self) -> Rhi<'_> {
        Rhi::new(self.rhi)
    }
}

enum Mode {
    /// Calls run on the calling thread, one at a time.
    Shared(Mutex<Context>),
    /// Calls are sent to the device's thread.
    Queued { tx: Mutex<Option<Sender<Task>>>, thread: Mutex<Option<JoinHandle<()>>>, id: u64 },
}

struct Inner {
    mode: Mode,
    adapter: Adapter,
    name: String,
}

impl Drop for Inner {
    fn drop(&mut self) {
        if let Mode::Queued { tx, thread, .. } = &self.mode {
            // closing the queue ends the thread's loop; the device goes with it, after the GPU has finished what it was given
            tx.lock().unwrap().take();
            if let Some(t) = thread.lock().unwrap().take() {
                let _ = t.join();
            }
        }
    }
}

thread_local! {
    /// The device whose thread this is, if it is one.
    static OWNER_OF: Cell<u64> = const { Cell::new(0) };
}

static NEXT_ID: std::sync::atomic::AtomicU64 = std::sync::atomic::AtomicU64::new(1);

/// A graphics device for compute, with no window, usable from any thread. Cloning gives another handle to the same device.
#[derive(Clone)]
pub struct ComputeDevice {
    inner: Arc<Inner>,
}

impl fmt::Debug for ComputeDevice {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        f.debug_struct("ComputeDevice").field("gpu", &self.inner.name).field("queued", &self.is_queued()).finish()
    }
}

impl ComputeDevice {
    /// Makes a device on the GPU `request` names.
    pub fn open(request: &ComputeRequest) -> Result<ComputeDevice, ComputeError> {
        let adapters = enumerate_adapters();
        let adapter = request.resolve(&adapters)?.clone();
        ComputeDevice::open_adapter(&adapter)
    }

    /// Makes a device on `adapter`.
    pub fn open_adapter(adapter: &Adapter) -> Result<ComputeDevice, ComputeError> {
        let physical = adapter.physical_device_id.clone();
        // The device is made on a thread of its own: if it turns out it must stay there, that thread is its thread.
        let id = NEXT_ID.fetch_add(1, std::sync::atomic::Ordering::Relaxed);
        let (ready_tx, ready_rx) = mpsc::channel::<Result<(bool, String), ComputeError>>();
        let (task_tx, task_rx) = mpsc::channel::<Task>();
        let (context_tx, context_rx) = mpsc::channel::<Context>();
        let thread = thread::Builder::new()
            .name(format!("sturdy-compute-{id}"))
            .spawn(move || {
                OWNER_OF.with(|o| o.set(id));
                let mut message = String::new();
                let mut device = ffi::open_compute(1, &physical, &mut message);
                if device.is_null() {
                    let _ = ready_tx.send(Err(ComputeError(if message.is_empty() { "the device could not be made".into() } else { message })));
                    return;
                }
                let rhi = ffi::compute_rhi_device(device.pin_mut()) as *mut sturdy_sys::rhi::ffi::RhiDevice;
                let queued = ffi::compute_threading(&device).requires_owner_thread || rhi.is_null();
                let name = ffi::compute_adapter_name(&device);
                let mut context = Context { device, rhi };
                if rhi.is_null() {
                    let _ = ready_tx.send(Err(ComputeError("the backend has no RHI device".into())));
                    return;
                }
                let _ = ready_tx.send(Ok((queued, name)));
                if queued {
                    // this thread is the device's: it runs what is sent until the queue closes
                    while let Ok(task) = task_rx.recv() {
                        let mut rhi = context.rhi();
                        task(&mut rhi);
                    }
                    ffi::compute_wait_idle(context.device.pin_mut());
                } else {
                    // the backend needs no particular thread: hand the device over and let this one go
                    let _ = context_tx.send(context);
                }
            })
            .map_err(|e| ComputeError(format!("could not start a thread for the device: {e}")))?;
        let (queued, name) = ready_rx.recv().map_err(|_| ComputeError("the device's thread stopped before it was ready".into()))??;
        let mode = if queued {
            Mode::Queued { tx: Mutex::new(Some(task_tx)), thread: Mutex::new(Some(thread)), id }
        } else {
            let context = context_rx.recv().map_err(|_| ComputeError("the device was lost on its way out of its thread".into()))?;
            let _ = thread.join();
            Mode::Shared(Mutex::new(context))
        };
        Ok(ComputeDevice { inner: Arc::new(Inner { mode, adapter: adapter.clone(), name: if name.is_empty() { adapter.name.clone() } else { name } }) })
    }

    /// The GPU this device is on.
    pub fn adapter(&self) -> &Adapter {
        &self.inner.adapter
    }

    pub fn name(&self) -> &str {
        &self.inner.name
    }

    /// Whether calls from other threads are queued to a thread of the device's own (the backend needs its graphics calls on one thread) rather than
    /// run on the caller's.
    pub fn is_queued(&self) -> bool {
        matches!(self.inner.mode, Mode::Queued { .. })
    }

    /// Runs `f` with the device and returns what it returns, from any thread. If the device has a thread of its own the call is queued to it and
    /// this waits for it (behind whatever was queued before). A panic in `f` comes out here.
    ///
    /// # Panics
    /// If called from inside work already running on this device's own thread (it would wait for itself).
    pub fn with<R: Send>(&self, f: impl FnOnce(&mut Rhi<'_>) -> R + Send) -> R {
        match &self.inner.mode {
            Mode::Shared(context) => {
                let mut context = context.lock().unwrap();
                f(&mut context.rhi())
            }
            Mode::Queued { tx, id, .. } => {
                assert!(OWNER_OF.with(|o| o.get()) != *id, "ComputeDevice::with called from work running on the same device: it would wait for itself");
                let (done_tx, done_rx) = mpsc::channel::<thread::Result<R>>();
                let job: Box<dyn for<'a> FnOnce(&mut Rhi<'a>) + Send + '_> = Box::new(move |rhi| {
                    let result = catch_unwind(AssertUnwindSafe(|| f(rhi)));
                    let _ = done_tx.send(result);
                });
                // SAFETY: `f` may borrow from the caller's stack. This function does not return until the job has run (the result comes through
                // `done_rx`) or it has been dropped unrun (the queue closed, so `done_rx` reports it), and the job cannot be run later than that.
                let job: Task = unsafe { std::mem::transmute(job) };
                {
                    let tx = tx.lock().unwrap();
                    let Some(sender) = tx.as_ref() else { panic!("the compute device has been shut down") };
                    if sender.send(job).is_err() {
                        panic!("the compute device's thread has stopped");
                    }
                }
                match done_rx.recv() {
                    Ok(Ok(value)) => value,
                    Ok(Err(panic)) => resume_unwind(panic),
                    Err(_) => panic!("the compute device's thread stopped before the work ran"),
                }
            }
        }
    }

    /// Queues `f` to run on the device and returns at once. (On a backend with no thread of its own it runs on the caller's thread, before this
    /// returns.) Work queued from one thread runs in the order it was queued.
    pub fn spawn(&self, f: impl FnOnce(&mut Rhi<'_>) + Send + 'static) {
        match &self.inner.mode {
            Mode::Shared(_) => self.with(f),
            Mode::Queued { tx, .. } => {
                let tx = tx.lock().unwrap();
                if let Some(sender) = tx.as_ref() {
                    let _ = sender.send(Box::new(f));
                }
            }
        }
    }

    /// [`spawn`](Self::spawn) with the result: wait for it with [`Pending::wait`] whenever it is wanted.
    pub fn submit<R: Send + 'static>(&self, f: impl FnOnce(&mut Rhi<'_>) -> R + Send + 'static) -> Pending<R> {
        let (tx, rx) = mpsc::channel();
        self.spawn(move |rhi| {
            let _ = tx.send(catch_unwind(AssertUnwindSafe(|| f(rhi))));
        });
        Pending(rx)
    }

    /// Waits until the GPU has finished everything handed to it so far.
    pub fn wait_idle(&self) {
        self.with(|rhi| rhi.wait_idle());
    }

    /// Loads a compute shader (SPIR-V) whose resources are the storage buffers in `bindings`, all in set 0.
    pub fn shader(&self, spirv: &[u8], entry_point: &str, label: &str, bindings: &[Binding]) -> Result<ComputeShader, ComputeError> {
        let (spirv, entry, name, list) = (spirv.to_vec(), entry_point.to_string(), label.to_string(), bindings.to_vec());
        let built = self.with(move |rhi| build_shader(rhi, spirv, &entry, &name, &list))?;
        Ok(ComputeShader { device: self.clone(), state: Arc::new(Mutex::new(ShaderState { built, buffers: Vec::new(), group: None })), bindings: bindings.to_vec(), label: label.to_string() })
    }
}

/// Work queued with [`ComputeDevice::submit`], not yet waited for.
pub struct Pending<R>(Receiver<thread::Result<R>>);

impl<R> Pending<R> {
    /// Blocks until the work has run and returns its result (a panic in it comes out here).
    pub fn wait(self) -> R {
        match self.0.recv() {
            Ok(Ok(value)) => value,
            Ok(Err(panic)) => resume_unwind(panic),
            Err(_) => panic!("the compute device stopped before the work ran"),
        }
    }

    /// The result if the work has finished, else the pending work back.
    pub fn try_wait(self) -> Result<R, Pending<R>> {
        match self.0.try_recv() {
            Ok(Ok(value)) => Ok(value),
            Ok(Err(panic)) => resume_unwind(panic),
            Err(mpsc::TryRecvError::Empty) => Err(self),
            Err(mpsc::TryRecvError::Disconnected) => panic!("the compute device stopped before the work ran"),
        }
    }
}

// ---------------------------------------------------------------------------------------------------------------- shaders

/// What a shader does with a storage buffer.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Access {
    /// The shader only reads it: you give it bytes.
    Read,
    /// The shader only writes it: you get bytes back.
    Write,
    /// The shader reads and writes it: you give it bytes and get the result back in the same place.
    ReadWrite,
    /// Working memory for the shader: nothing is uploaded and nothing comes back, and what it holds between runs is not defined.
    Scratch,
}

/// A storage buffer of a shader: its binding number (set 0) and what the shader does with it.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct Binding {
    pub binding: u32,
    pub access: Access,
}

impl Binding {
    pub const fn new(binding: u32, access: Access) -> Self {
        Binding { binding, access }
    }
}

/// One buffer for one run of a shader, in the order of its bindings.
pub enum Arg<'a> {
    /// The contents of a [`Access::Read`] buffer.
    In(&'a [u8]),
    /// Receives a [`Access::Write`] buffer: its length is the size of the buffer.
    Out(&'a mut [u8]),
    /// The contents of an [`Access::ReadWrite`] buffer, replaced by what the shader left in it.
    InOut(&'a mut [u8]),
    /// An [`Access::Scratch`] buffer of this many bytes.
    Scratch(usize),
}

struct Built {
    module: ShaderModuleHandle,
    layout: BindGroupLayoutHandle,
    pipeline_layout: PipelineLayoutHandle,
    pipeline: ComputePipelineHandle,
}

/// The device-side buffers of one binding, grown when a run needs more.
struct BufferSet {
    capacity: usize,
    buffer: BufferHandle,
    /// For what the shader wrote and the caller wants back.
    readback: Option<BufferHandle>,
}

struct ShaderState {
    built: Built,
    buffers: Vec<Option<BufferSet>>,
    group: Option<BindGroupHandle>,
}

/// A compute shader loaded on a [`ComputeDevice`]. Cloning is not offered: share it behind an `Arc`. It can be run from any thread; runs are one
/// after another.
pub struct ComputeShader {
    device: ComputeDevice,
    state: Arc<Mutex<ShaderState>>,
    bindings: Vec<Binding>,
    label: String,
}

fn build_shader(rhi: &mut Rhi<'_>, spirv: Vec<u8>, entry: &str, label: &str, bindings: &[Binding]) -> Result<Built, ComputeError> {
    let module = rhi.create_shader_module(&ShaderModuleDesc { language: ShaderLanguage::SpirV, code: spirv, label: format!("{label} (compute)") }).map_err(|e| err("shader module", e))?;
    let entries = bindings
        .iter()
        .map(|b| BindGroupLayoutEntry {
            binding: b.binding,
            shader_register: u32::MAX,
            kind: if b.access == Access::Read { BindingType::ReadOnlyStorageBuffer } else { BindingType::StorageBuffer },
            visibility: ShaderStage::COMPUTE.bits(),
            count: 1,
            has_dynamic_offset: false,
            flags: 0,
            storage_format: Format::Undefined,
            storage_access: StorageTextureAccess::WriteOnly,
            sampler_is_comparison: false,
            sampled_texture_is_depth: false,
            sampled_texture_is_multisampled: false,
        })
        .collect();
    let layout = rhi.create_bind_group_layout(&BindGroupLayoutDesc { entries, label: format!("{label} layout") }).map_err(|e| err("bind group layout", e))?;
    let pipeline_layout = rhi.create_pipeline_layout(&PipelineLayoutDesc { bind_group_layouts: vec![layout], push_constant_ranges: vec![], label: format!("{label} pipeline layout") }).map_err(|e| err("pipeline layout", e))?;
    let pipeline = rhi
        .create_compute_pipeline(&ComputePipelineDesc { layout: pipeline_layout, compute: ShaderEntry { module, entry_point: entry.into(), stage: ShaderStage::COMPUTE.bits() }, label: format!("{label} pipeline") })
        .map_err(|e| err("compute pipeline", e))?;
    Ok(Built { module, layout, pipeline_layout, pipeline })
}

impl ComputeShader {
    pub fn bindings(&self) -> &[Binding] {
        &self.bindings
    }

    /// Runs the shader over `groups` workgroups with `args` (one per binding, in the binding order given to [`ComputeDevice::shader`]): inputs are
    /// uploaded, the shader runs, outputs are read back into the slices given. Callable from any thread; if the device has a thread of its own the
    /// run is queued to it and this waits for it.
    pub fn run(&self, groups: [u32; 3], args: &mut [Arg<'_>]) -> Result<(), ComputeError> {
        if args.len() != self.bindings.len() {
            return Err(ComputeError(format!("{}: the shader has {} buffers and {} were given", self.label, self.bindings.len(), args.len())));
        }
        for (b, a) in self.bindings.iter().zip(args.iter()) {
            let fits = matches!((b.access, a), (Access::Read, Arg::In(_)) | (Access::Write, Arg::Out(_)) | (Access::ReadWrite, Arg::InOut(_)) | (Access::Scratch, Arg::Scratch(_)));
            if !fits {
                return Err(ComputeError(format!("{}: binding {} is {:?} and was given the other kind of buffer", self.label, b.binding, b.access)));
            }
        }
        let (state, bindings, label) = (&self.state, &self.bindings, &self.label);
        self.device.with(|rhi| run_shader(rhi, &mut state.lock().unwrap(), bindings, label, groups, args))
    }
}

impl Drop for ComputeShader {
    fn drop(&mut self) {
        let state = self.state.clone();
        // freed on the device, behind whatever is still running on it; if the device is already gone there is nothing left to free
        self.device.spawn(move |rhi| {
            let mut s = state.lock().unwrap();
            rhi.wait_idle();
            if let Some(g) = s.group.take() {
                rhi.destroy_bind_group(g);
            }
            for set in s.buffers.drain(..).flatten() {
                rhi.destroy_buffer(set.buffer);
                if let Some(r) = set.readback {
                    rhi.destroy_buffer(r);
                }
            }
            rhi.destroy_compute_pipeline(s.built.pipeline);
            rhi.destroy_pipeline_layout(s.built.pipeline_layout);
            rhi.destroy_bind_group_layout(s.built.layout);
            rhi.destroy_shader_module(s.built.module);
        });
    }
}

fn arg_len(a: &Arg<'_>) -> usize {
    match a {
        Arg::In(d) => d.len(),
        Arg::Out(d) | Arg::InOut(d) => d.len(),
        Arg::Scratch(n) => *n,
    }
}

fn run_shader(rhi: &mut Rhi<'_>, s: &mut ShaderState, bindings: &[Binding], label: &str, groups: [u32; 3], args: &mut [Arg<'_>]) -> Result<(), ComputeError> {
    if s.buffers.len() < bindings.len() {
        s.buffers.resize_with(bindings.len(), || None);
    }
    // buffers big enough for what is given: a bigger one replaces a smaller (the GPU is let finish with the old first), and the bind group with it
    for (i, (b, a)) in bindings.iter().zip(args.iter()).enumerate() {
        let need = arg_len(a).max(4);
        if s.buffers[i].as_ref().is_some_and(|set| set.capacity >= need) {
            continue;
        }
        if let Some(old) = s.buffers[i].take() {
            rhi.wait_idle();
            rhi.destroy_buffer(old.buffer);
            if let Some(r) = old.readback {
                rhi.destroy_buffer(r);
            }
        }
        if let Some(g) = s.group.take() {
            rhi.wait_idle();
            rhi.destroy_bind_group(g);
        }
        let capacity = need.next_power_of_two().max(256);
        let mut make = |usage: BufferUsage, memory: MemoryLocation, what: &str| rhi.create_buffer(&BufferDesc { size: capacity as u64, usage: usage.bits(), memory, label: format!("{label} {what} {}", b.binding) }).map_err(|e| err(what, e));
        let (buffer, readback) = match b.access {
            Access::Read => (make(BufferUsage::STORAGE, MemoryLocation::HostUpload, "input")?, None),
            Access::Write => (make(BufferUsage::STORAGE | BufferUsage::TRANSFER_SRC, MemoryLocation::DeviceLocal, "output")?, Some(make(BufferUsage::TRANSFER_DST, MemoryLocation::HostReadback, "readback")?)),
            Access::ReadWrite => (make(BufferUsage::STORAGE | BufferUsage::TRANSFER_SRC, MemoryLocation::HostUpload, "inout")?, Some(make(BufferUsage::TRANSFER_DST, MemoryLocation::HostReadback, "readback")?)),
            Access::Scratch => (make(BufferUsage::STORAGE, MemoryLocation::DeviceLocal, "scratch")?, None),
        };
        s.buffers[i] = Some(BufferSet { capacity, buffer, readback });
    }
    // inputs
    for (set, a) in s.buffers.iter().zip(args.iter()) {
        let set = set.as_ref().expect("made above");
        match a {
            Arg::In(d) => rhi.write_buffer(set.buffer, 0, d).map_err(|e| err("upload", e))?,
            Arg::InOut(d) => rhi.write_buffer(set.buffer, 0, d).map_err(|e| err("upload", e))?,
            Arg::Out(_) | Arg::Scratch(_) => {}
        }
    }
    let group = match s.group {
        Some(g) => g,
        None => {
            let entries = bindings
                .iter()
                .zip(s.buffers.iter())
                .map(|(b, set)| {
                    let set = set.as_ref().expect("made above");
                    BindGroupEntry { binding: b.binding, buffer: set.buffer, offset: 0, size: set.capacity as u64, ..Default::default() }
                })
                .collect();
            let g = rhi
                .create_bind_group(&BindGroupDesc { layout: s.built.layout, entries, variable_descriptor_count: 0, lifetime: crate::rhi::BindGroupLifetime::Persistent, label: format!("{label} bindings") })
                .map_err(|e| err("bind group", e))?;
            s.group = Some(g);
            g
        }
    };
    let mut enc = rhi.create_command_encoder(&CommandEncoderDesc { queue: QueueClass::Graphics, label: format!("{label} run") }).map_err(|e| err("encoder", e))?;
    {
        let mut pass = enc.begin_compute_pass(label).map_err(|e| err("compute pass", e))?;
        pass.set_pipeline(s.built.pipeline);
        pass.set_bind_group(0, group, &[]);
        pass.dispatch(groups[0], groups[1], groups[2]);
    }
    // what comes back: from the shader's writes to a copy into host memory
    let outputs: Vec<usize> = bindings.iter().enumerate().filter(|(_, b)| matches!(b.access, Access::Write | Access::ReadWrite)).map(|(i, _)| i).collect();
    let barriers: Vec<BufferBarrier> = outputs
        .iter()
        .map(|i| {
            let set = s.buffers[*i].as_ref().unwrap();
            BufferBarrier { buffer: set.buffer, src_stage: PipelineStage::COMPUTE_SHADER.bits(), src_access: AccessFlags::SHADER_WRITE.bits(), dst_stage: PipelineStage::TRANSFER.bits(), dst_access: AccessFlags::TRANSFER_READ.bits(), ownership: Default::default(), offset: 0, size: arg_len(&args[*i]).max(4) as u64 }
        })
        .collect();
    if !barriers.is_empty() {
        enc.barrier(&[], &barriers, &[]);
    }
    for i in &outputs {
        let set = s.buffers[*i].as_ref().unwrap();
        enc.copy_buffer_to_buffer(set.buffer, set.readback.expect("outputs have a readback"), &BufferCopy { src_offset: 0, dst_offset: 0, size: arg_len(&args[*i]).max(4) as u64 });
    }
    let cb = enc.finish().map_err(|e| err("finish", e))?;
    let submitted = rhi.submit(&[cb]).map_err(|e| err("submit", e));
    rhi.wait_idle();
    // a command buffer is not freed by running it: every run of the shader would otherwise leave one behind
    rhi.destroy_command_buffer(cb);
    submitted?;
    for i in outputs {
        let set = s.buffers[i].as_ref().unwrap();
        let readback = set.readback.expect("outputs have a readback");
        let mapped = rhi.map_buffer(readback).map_err(|e| err("map", e))?;
        match &mut args[i] {
            Arg::Out(d) | Arg::InOut(d) => {
                let n = d.len();
                d.copy_from_slice(&mapped[..n]);
            }
            Arg::In(_) | Arg::Scratch(_) => {}
        }
    }
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn a_request_names_a_gpu_by_id_or_by_part_of_its_name_and_prefers_a_discrete_one() {
        let adapter = |name: &str, kind: &str| Adapter { stable_id: format!("s-{name}"), physical_device_id: format!("p-{name}"), name: name.into(), vendor: String::new(), vendor_id: 0, device_id: 0, device_type: kind.into(), backends: Vec::new() };
        let all = vec![adapter("Ryzen iGPU", "Integrated GPU"), adapter("Radeon Card", "Discrete GPU")];
        assert_eq!(ComputeRequest::default().resolve(&all).unwrap().name, "Radeon Card");
        assert_eq!(ComputeRequest::adapter("s-Ryzen iGPU").resolve(&all).unwrap().name, "Ryzen iGPU");
        assert_eq!(ComputeRequest::adapter("p-Radeon Card").resolve(&all).unwrap().name, "Radeon Card");
        assert_eq!(ComputeRequest::adapter("ryzen").resolve(&all).unwrap().name, "Ryzen iGPU");
        assert!(ComputeRequest::adapter("nvidia").resolve(&all).unwrap_err().0.contains("Ryzen iGPU"));
        assert!(ComputeRequest::default().resolve(&[]).is_err());
        assert_eq!(ComputeRequest::default().resolve(&all[..1]).unwrap().name, "Ryzen iGPU", "any GPU when none is discrete");
    }
}
