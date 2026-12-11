//! The node render graph from Rust: build and run graphs, and write node types of your own in Rust.
//!
//! Two things live here:
//!
//! * [`RenderGraph`], a standalone graph of the engine's built-in node types (ray tracing builds, ray queries and ray tracing pipelines) that you
//!   configure, connect, execute and read back.
//! * [`NodeType`], a node written in Rust. `describe` declares its pins; `execute` declares passes against them; each pass's closure records GPU work
//!   later, on whichever thread records it, with the engine's own encoders as RHI handles (use the `ffi::sturdy_rhi_*` functions inside it). Everything a
//!   built-in node can do, a node of yours can do.
//!
//! ```ignore
//! struct Outline;
//! impl NodeType for Outline {
//!     fn describe(&self, decl: &mut Decl<'_>, _config: &Config<'_>) {
//!         decl.set_kind(NodeKind::Compute);
//!         decl.add_pin(&Pin::input("color").access(Access::StorageRead)).ok();
//!         decl.add_pin(&Pin::output("out").texture(ffi::STURDY_FORMAT_RGBA8_UNORM, 1280, 720, STORAGE | SAMPLED).access(Access::StorageWrite)).ok();
//!     }
//!     fn execute(&self, node: &mut Execute<'_>) -> Result {
//!         let (input, output) = (node.pin_texture("color")?, node.pin_texture("out")?);
//!         node.add_compute_pass(
//!             &ComputePass::new("outline").storage(input, true, false).storage(output, false, true),
//!             move |record, encoders| {
//!                 let (_, _view) = record.texture(output)?;
//!                 // ... bind your pipeline and dispatch with ffi::sturdy_rhi_compute_pass_* on encoders.pass
//!                 Ok(())
//!             },
//!         )
//!     }
//! }
//! ```
//!
//! Threading: `describe` runs under the graph's lock on any thread; `execute` on the thread that compiles the graph; record closures on the threads that record
//! the frame (possibly several at once), so they must be `Send + Sync`. A panic in any of them is caught, reported to stderr and answered as a failure.

use core::ffi::{c_char, c_void};
use std::ffi::CString;
use std::panic::{catch_unwind, AssertUnwindSafe};

use crate::{ffi, Engine, Error, Result};

fn check(code: i32, what: &str) -> Result {
    if code == ffi::STURDY_OK { Ok(()) } else { Err(Error::new(code, what)) }
}

fn cstring(text: &str, what: &str) -> Result<CString> {
    CString::new(text).map_err(|_| Error::new(ffi::STURDY_ERROR_INVALID_ARGUMENT, format!("{what} must not contain a NUL byte")))
}

/// Reads a string the ABI hands out with the "ask for the size, then fetch" convention.
fn read_text(what: &str, fetch: impl Fn(*mut c_char, u64, *mut u64) -> i32) -> Result<String> {
    let mut length = 0u64;
    check(fetch(core::ptr::null_mut(), 0, &mut length), what)?;
    let mut buffer = vec![0u8; length as usize];
    check(fetch(buffer.as_mut_ptr().cast(), buffer.len() as u64, &mut length), what)?;
    buffer.truncate((length as usize).saturating_sub(1));
    String::from_utf8(buffer).map_err(|_| Error::new(ffi::STURDY_ERROR_INTERNAL, format!("{what}: the engine returned text that is not UTF-8")))
}

// ---- vocabulary -------------------------------------------------------------------------------------------------------------------

/// What kind of work a node does (decides the queue it may run on). Blits and render passes need [`NodeKind::Graphics`].
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum NodeKind {
    Graphics,
    Compute,
    Transfer,
    RayTracing,
    /// CPU work only; needs no queue.
    Cpu,
}

impl NodeKind {
    fn raw(self) -> i32 {
        match self {
            Self::Graphics => ffi::STURDY_NODE_KIND_GRAPHICS,
            Self::Compute => ffi::STURDY_NODE_KIND_COMPUTE,
            Self::Transfer => ffi::STURDY_NODE_KIND_TRANSFER,
            Self::RayTracing => ffi::STURDY_NODE_KIND_RAY_TRACING,
            Self::Cpu => ffi::STURDY_NODE_KIND_CPU,
        }
    }
}

/// How a node touches a resource through a pin.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Access {
    SampledRead,
    StorageRead,
    StorageWrite,
    StorageReadWrite,
    ColorAttachmentWrite,
    DepthAttachmentWrite,
    DepthAttachmentRead,
    TransferRead,
    TransferWrite,
    IndirectRead,
    VertexIndexRead,
    UniformRead,
    AccelerationStructureRead,
    AccelerationStructureBuild,
    Present,
    HostRead,
    /// A pure ordering dependency; touches no GPU memory.
    Token,
}

impl Access {
    fn raw(self) -> i32 {
        match self {
            Self::SampledRead => ffi::STURDY_NODE_ACCESS_SAMPLED_READ,
            Self::StorageRead => ffi::STURDY_NODE_ACCESS_STORAGE_READ,
            Self::StorageWrite => ffi::STURDY_NODE_ACCESS_STORAGE_WRITE,
            Self::StorageReadWrite => ffi::STURDY_NODE_ACCESS_STORAGE_READ_WRITE,
            Self::ColorAttachmentWrite => ffi::STURDY_NODE_ACCESS_COLOR_ATTACHMENT_WRITE,
            Self::DepthAttachmentWrite => ffi::STURDY_NODE_ACCESS_DEPTH_ATTACHMENT_WRITE,
            Self::DepthAttachmentRead => ffi::STURDY_NODE_ACCESS_DEPTH_ATTACHMENT_READ,
            Self::TransferRead => ffi::STURDY_NODE_ACCESS_TRANSFER_READ,
            Self::TransferWrite => ffi::STURDY_NODE_ACCESS_TRANSFER_WRITE,
            Self::IndirectRead => ffi::STURDY_NODE_ACCESS_INDIRECT_READ,
            Self::VertexIndexRead => ffi::STURDY_NODE_ACCESS_VERTEX_INDEX_READ,
            Self::UniformRead => ffi::STURDY_NODE_ACCESS_UNIFORM_READ,
            Self::AccelerationStructureRead => ffi::STURDY_NODE_ACCESS_ACCELERATION_STRUCTURE_READ,
            Self::AccelerationStructureBuild => ffi::STURDY_NODE_ACCESS_ACCELERATION_STRUCTURE_BUILD,
            Self::Present => ffi::STURDY_NODE_ACCESS_PRESENT,
            Self::HostRead => ffi::STURDY_NODE_ACCESS_HOST_READ,
            Self::Token => ffi::STURDY_NODE_ACCESS_TOKEN,
        }
    }
}

/// A pin to declare. Build it with [`Pin::input`] / [`Pin::output`] and the chained setters.
#[derive(Clone, Debug)]
pub struct Pin {
    name: String,
    output: bool,
    type_name: Option<String>,
    semantic: Option<String>,
    in_place_of: Option<String>,
    access: Access,
    optional: bool,
    multi: bool,
    exported: bool,
    resource_kind: i32,
    format: i32,
    width: u32,
    height: u32,
    depth_or_layers: u32,
    mip_levels: u32,
    texture_usage: u32,
    buffer_size: u64,
    buffer_usage: u32,
    top_level: bool,
    persistent: bool,
    alias_forbidden: bool,
    late_bound: bool,
    history_depth: u32,
}

impl Pin {
    fn new(name: &str, output: bool) -> Self {
        Self {
            name: name.to_owned(),
            output,
            type_name: None,
            semantic: None,
            in_place_of: None,
            access: Access::SampledRead,
            optional: false,
            multi: false,
            exported: false,
            resource_kind: ffi::STURDY_NODE_RESOURCE_TEXTURE,
            format: 0,
            width: 1,
            height: 1,
            depth_or_layers: 1,
            mip_levels: 1,
            texture_usage: 0,
            buffer_size: 0,
            buffer_usage: 0,
            top_level: false,
            persistent: false,
            alias_forbidden: false,
            late_bound: false,
            history_depth: 0,
        }
    }
    /// An input pin (a texture unless it connects to something else).
    pub fn input(name: &str) -> Self {
        Self::new(name, false)
    }
    /// An output pin; describe what it produces with [`Pin::texture`], [`Pin::buffer`], [`Pin::acceleration_structure`] or [`Pin::value`].
    pub fn output(name: &str) -> Self {
        Self::new(name, true)
    }
    pub fn access(mut self, access: Access) -> Self {
        self.access = access;
        self
    }
    /// The connection type pins are matched by ("texture", "buffer", "acceleration_structure", "value", or your own name).
    pub fn type_name(mut self, name: &str) -> Self {
        self.type_name = Some(name.to_owned());
        self
    }
    /// An input that may stay unconnected.
    pub fn optional(mut self) -> Self {
        self.optional = true;
        self
    }
    /// An input that takes any number of connections.
    pub fn multi(mut self) -> Self {
        self.multi = true;
        self
    }
    /// An output the application can take out of the graph.
    pub fn exported(mut self) -> Self {
        self.exported = true;
        self
    }
    /// In the frame graph: the frame's blackboard name this pin stands for.
    pub fn semantic(mut self, name: &str) -> Self {
        self.semantic = Some(name.to_owned());
        self
    }
    /// An output that updates the named input's resource in place.
    pub fn in_place_of(mut self, input: &str) -> Self {
        self.in_place_of = Some(input.to_owned());
        self
    }
    /// A 2D texture output. `usage` is a bitwise OR of `ffi::STURDY_TEXTURE_USAGE_*`.
    pub fn texture(mut self, format: ffi::SturdyFormat, width: u32, height: u32, usage: u32) -> Self {
        self.resource_kind = ffi::STURDY_NODE_RESOURCE_TEXTURE;
        self.format = format;
        self.width = width;
        self.height = height;
        self.texture_usage = usage;
        self
    }
    /// Array layers (or depth for a 3D texture) and mip levels of a texture output.
    pub fn layers_and_mips(mut self, depth_or_layers: u32, mip_levels: u32) -> Self {
        self.depth_or_layers = depth_or_layers;
        self.mip_levels = mip_levels;
        self
    }
    /// A buffer output of `size` bytes. `usage` is a bitwise OR of `ffi::STURDY_BUFFER_USAGE_*`.
    pub fn buffer(mut self, size: u64, usage: u32) -> Self {
        self.resource_kind = ffi::STURDY_NODE_RESOURCE_BUFFER;
        self.buffer_size = size;
        self.buffer_usage = usage;
        self
    }
    /// A ray tracing acceleration structure output of `size` bytes (top level = instances, otherwise geometry).
    pub fn acceleration_structure(mut self, top_level: bool, size: u64) -> Self {
        self.resource_kind = ffi::STURDY_NODE_RESOURCE_ACCELERATION_STRUCTURE;
        self.top_level = top_level;
        self.buffer_size = size;
        self
    }
    /// An output that only carries ordering.
    pub fn value(mut self) -> Self {
        self.resource_kind = ffi::STURDY_NODE_RESOURCE_VALUE;
        self
    }
    /// Kept across executions instead of transient; `history_depth` past executions stay readable through temporal edges.
    pub fn persistent(mut self, history_depth: u32) -> Self {
        self.persistent = true;
        self.history_depth = history_depth;
        self
    }
    /// Never share this resource's memory with another.
    pub fn no_aliasing(mut self) -> Self {
        self.alias_forbidden = true;
        self
    }
    /// The node creates the resource itself while it executes.
    pub fn late_bound(mut self) -> Self {
        self.late_bound = true;
        self
    }
}

/// A graph texture a node's pass refers to (see [`Execute::pin_texture`]). Resolve it to RHI handles inside a record closure.
#[derive(Clone, Copy)]
pub struct NodeTexture(ffi::SturdyNodeTexture);

/// A graph buffer a node's pass refers to (see [`Execute::pin_buffer`]).
#[derive(Clone, Copy)]
pub struct NodeBuffer(ffi::SturdyNodeBuffer);

impl PartialEq for NodeTexture {
    fn eq(&self, other: &Self) -> bool {
        self.0.index == other.0.index
    }
}
impl Eq for NodeTexture {}
impl core::fmt::Debug for NodeTexture {
    fn fmt(&self, f: &mut core::fmt::Formatter<'_>) -> core::fmt::Result {
        write!(f, "NodeTexture({})", self.0.index)
    }
}
impl PartialEq for NodeBuffer {
    fn eq(&self, other: &Self) -> bool {
        self.0.index == other.0.index
    }
}
impl Eq for NodeBuffer {}
impl core::fmt::Debug for NodeBuffer {
    fn fmt(&self, f: &mut core::fmt::Formatter<'_>) -> core::fmt::Result {
        write!(f, "NodeBuffer({})", self.0.index)
    }
}

// ---- declaring a node -------------------------------------------------------------------------------------------------------------

/// A node's declaration, valid inside [`NodeType::describe`].
pub struct Decl<'a> {
    raw: ffi::SturdyNodeDecl,
    _scope: core::marker::PhantomData<&'a ()>,
}

impl Decl<'_> {
    pub fn set_kind(&mut self, kind: NodeKind) {
        let _ = unsafe { ffi::sturdy_node_decl_set_kind(self.raw, kind.raw()) };
    }
    /// Keeps the node alive even when nothing reads its outputs.
    pub fn set_side_effect(&mut self, side_effect: bool) {
        let _ = unsafe { ffi::sturdy_node_decl_set_side_effect(self.raw, side_effect as u8) };
    }
    /// Declares the `sequence_in` / `sequence_out` ordering pins a node placed in the engine's frame needs. Types registered with the frame graph get them
    /// added automatically when you do not; this is for declaring them yourself, or for a standalone graph.
    pub fn add_sequence_pins(&mut self) -> Result {
        check(unsafe { ffi::sturdy_node_decl_add_sequence_pins(self.raw) }, "sturdy_node_decl_add_sequence_pins failed")
    }
    /// A backend capability the node needs ("ray_query", "ray_tracing_pipeline", ...); a device without it invalidates the node.
    pub fn require_feature(&mut self, feature: &str) -> Result {
        let feature = cstring(feature, "feature")?;
        check(unsafe { ffi::sturdy_node_decl_add_required_feature(self.raw, feature.as_ptr()) }, "sturdy_node_decl_add_required_feature failed")
    }
    pub fn add_pin(&mut self, pin: &Pin) -> Result {
        let name = cstring(&pin.name, "pin name")?;
        let type_name = pin.type_name.as_deref().map(|t| cstring(t, "pin type")).transpose()?;
        let semantic = pin.semantic.as_deref().map(|t| cstring(t, "pin semantic")).transpose()?;
        let in_place_of = pin.in_place_of.as_deref().map(|t| cstring(t, "pin in_place_of")).transpose()?;
        let mut raw = ffi::SturdyNodePinDesc::default();
        raw.struct_size = core::mem::size_of::<ffi::SturdyNodePinDesc>() as u32;
        raw.name = name.as_ptr();
        raw.direction = if pin.output { ffi::STURDY_NODE_PIN_OUTPUT } else { ffi::STURDY_NODE_PIN_INPUT };
        raw.r#type = type_name.as_ref().map_or(core::ptr::null(), |t| t.as_ptr());
        raw.access = pin.access.raw();
        raw.optional = pin.optional as u8;
        raw.multi = pin.multi as u8;
        raw.exported = pin.exported as u8;
        raw.semantic = semantic.as_ref().map_or(core::ptr::null(), |t| t.as_ptr());
        raw.in_place_of = in_place_of.as_ref().map_or(core::ptr::null(), |t| t.as_ptr());
        raw.resource_kind = pin.resource_kind;
        raw.format = pin.format;
        raw.width = pin.width;
        raw.height = pin.height;
        raw.depth_or_layers = pin.depth_or_layers;
        raw.mip_levels = pin.mip_levels;
        raw.texture_usage = pin.texture_usage;
        raw.buffer_size = pin.buffer_size;
        raw.buffer_usage = pin.buffer_usage;
        raw.top_level = pin.top_level as u8;
        raw.lifetime = if pin.persistent { ffi::STURDY_NODE_LIFETIME_PERSISTENT } else { ffi::STURDY_NODE_LIFETIME_TRANSIENT };
        raw.alias_forbidden = pin.alias_forbidden as u8;
        raw.late_bound = pin.late_bound as u8;
        raw.history_depth = pin.history_depth;
        check(unsafe { ffi::sturdy_node_decl_add_pin(self.raw, &raw) }, "sturdy_node_decl_add_pin failed")
    }
}

/// A node's properties.
pub struct Config<'a> {
    raw: ffi::SturdyNodeConfig,
    _scope: core::marker::PhantomData<&'a ()>,
}

impl Config<'_> {
    pub fn has(&self, key: &str) -> bool {
        let Ok(key) = CString::new(key) else { return false };
        let mut has = 0u8;
        let code = unsafe { ffi::sturdy_node_config_has(self.raw, key.as_ptr(), &mut has) };
        code == ffi::STURDY_OK && has != 0
    }
    pub fn bool(&self, key: &str, fallback: bool) -> bool {
        let Ok(key) = CString::new(key) else { return fallback };
        let mut value = fallback as u8;
        if unsafe { ffi::sturdy_node_config_bool(self.raw, key.as_ptr(), fallback as u8, &mut value) } == ffi::STURDY_OK { value != 0 } else { fallback }
    }
    pub fn int(&self, key: &str, fallback: i64) -> i64 {
        let Ok(key) = CString::new(key) else { return fallback };
        let mut value = fallback;
        if unsafe { ffi::sturdy_node_config_int(self.raw, key.as_ptr(), fallback, &mut value) } == ffi::STURDY_OK { value } else { fallback }
    }
    pub fn float(&self, key: &str, fallback: f64) -> f64 {
        let Ok(key) = CString::new(key) else { return fallback };
        let mut value = fallback;
        if unsafe { ffi::sturdy_node_config_double(self.raw, key.as_ptr(), fallback, &mut value) } == ffi::STURDY_OK { value } else { fallback }
    }
    /// The empty string when the property is not set or not a string.
    pub fn string(&self, key: &str) -> String {
        let Ok(key) = CString::new(key) else { return String::new() };
        read_text("sturdy_node_config_string failed", |buffer, capacity, length| unsafe { ffi::sturdy_node_config_string(self.raw, key.as_ptr(), buffer, capacity, length) })
            .unwrap_or_default()
    }
    /// A number list property (empty when not set).
    pub fn numbers(&self, key: &str) -> Vec<f64> {
        let Ok(key) = CString::new(key) else { return Vec::new() };
        let mut count = 0u64;
        if unsafe { ffi::sturdy_node_config_doubles(self.raw, key.as_ptr(), core::ptr::null_mut(), 0, &mut count) } != ffi::STURDY_OK || count == 0 {
            return Vec::new();
        }
        let mut values = vec![0.0f64; count as usize];
        if unsafe { ffi::sturdy_node_config_doubles(self.raw, key.as_ptr(), values.as_mut_ptr(), count, &mut count) } != ffi::STURDY_OK {
            return Vec::new();
        }
        values
    }
}

// ---- executing a node -------------------------------------------------------------------------------------------------------------

/// A storage access to a texture in a compute pass.
#[derive(Clone, Copy, Debug)]
pub struct StorageAccess {
    pub texture: NodeTexture,
    pub read: bool,
    pub write: bool,
}

/// A buffer access in a pass (stages and access are `ffi::STURDY_PIPELINE_STAGE_*` / `STURDY_ACCESS_*` bit flags).
#[derive(Clone, Copy, Debug)]
pub struct BufferAccess {
    pub buffer: NodeBuffer,
    pub stages: u64,
    pub access: u64,
    pub offset: u64,
    /// 0 for the whole buffer.
    pub size: u64,
    pub read: bool,
    pub write: bool,
}

/// A compute pass to declare. With [`ComputePass::raw_encoder`] the closure records on the command encoder with no pass open.
#[derive(Clone, Debug, Default)]
pub struct ComputePass {
    label: String,
    sampled: Vec<NodeTexture>,
    storage: Vec<StorageAccess>,
    buffers: Vec<BufferAccess>,
    raw_encoder: bool,
    side_effect: bool,
}

impl ComputePass {
    pub fn new(label: &str) -> Self {
        Self { label: label.to_owned(), ..Self::default() }
    }
    pub fn sampled(mut self, texture: NodeTexture) -> Self {
        self.sampled.push(texture);
        self
    }
    pub fn storage(mut self, texture: NodeTexture, read: bool, write: bool) -> Self {
        self.storage.push(StorageAccess { texture, read, write });
        self
    }
    pub fn buffer(mut self, access: BufferAccess) -> Self {
        self.buffers.push(access);
        self
    }
    pub fn raw_encoder(mut self) -> Self {
        self.raw_encoder = true;
        self
    }
    pub fn side_effect(mut self) -> Self {
        self.side_effect = true;
        self
    }
}

/// A colour attachment of a render pass.
#[derive(Clone, Copy, Debug)]
pub struct ColorAttachment {
    pub texture: NodeTexture,
    pub load_op: ffi::SturdyLoadOp,
    pub store_op: ffi::SturdyStoreOp,
    pub clear_color: [f32; 4],
}

impl ColorAttachment {
    /// Clears to `clear_color` and stores.
    pub fn clear(texture: NodeTexture, clear_color: [f32; 4]) -> Self {
        Self { texture, load_op: ffi::STURDY_LOAD_OP_CLEAR, store_op: ffi::STURDY_STORE_OP_STORE, clear_color }
    }
}

/// A depth attachment of a render pass.
#[derive(Clone, Copy, Debug)]
pub struct DepthAttachment {
    pub texture: NodeTexture,
    pub load_op: ffi::SturdyLoadOp,
    pub store_op: ffi::SturdyStoreOp,
    pub clear_depth: f32,
    pub clear_stencil: u32,
}

/// A render pass to declare.
#[derive(Clone, Debug, Default)]
pub struct RenderPass {
    label: String,
    colors: Vec<ColorAttachment>,
    depth: Option<DepthAttachment>,
    sampled: Vec<NodeTexture>,
    buffers: Vec<BufferAccess>,
    area: (i32, i32, u32, u32),
}

impl RenderPass {
    /// A pass over the render area `width` x `height` at the origin.
    pub fn new(label: &str, width: u32, height: u32) -> Self {
        Self { label: label.to_owned(), area: (0, 0, width, height), ..Self::default() }
    }
    pub fn color(mut self, attachment: ColorAttachment) -> Self {
        self.colors.push(attachment);
        self
    }
    pub fn depth(mut self, attachment: DepthAttachment) -> Self {
        self.depth = Some(attachment);
        self
    }
    /// A texture the pass samples in its fragment shaders.
    pub fn sampled(mut self, texture: NodeTexture) -> Self {
        self.sampled.push(texture);
        self
    }
    pub fn buffer(mut self, access: BufferAccess) -> Self {
        self.buffers.push(access);
        self
    }
    pub fn area(mut self, x: i32, y: i32, width: u32, height: u32) -> Self {
        self.area = (x, y, width, height);
        self
    }
}

/// The engine's encoders inside a compute pass's record closure, as RHI handles for the `ffi::sturdy_rhi_*` functions. Do not end or finish them.
#[derive(Clone, Copy)]
pub struct ComputeEncoders {
    pub encoder: ffi::SturdyCommandEncoder,
    /// `None` for a [`ComputePass::raw_encoder`] pass.
    pub pass: Option<ffi::SturdyComputePassEncoder>,
}

/// Valid inside a pass's record closure: resolves graph textures and buffers to RHI handles.
pub struct Record<'a> {
    raw: ffi::SturdyNodeRecord,
    _scope: core::marker::PhantomData<&'a ()>,
}

impl Record<'_> {
    /// The RHI texture and its default view behind a graph texture, in the layout the pass declared.
    pub fn texture(&self, texture: NodeTexture) -> Result<(ffi::SturdyTexture, ffi::SturdyTextureView)> {
        let mut out = ffi::SturdyTexture::default();
        let mut view = ffi::SturdyTextureView::default();
        check(unsafe { ffi::sturdy_node_record_texture(self.raw, texture.0, &mut out, &mut view) }, "sturdy_node_record_texture failed")?;
        Ok((out, view))
    }
    pub fn buffer(&self, buffer: NodeBuffer) -> Result<ffi::SturdyBuffer> {
        let mut out = ffi::SturdyBuffer::default();
        check(unsafe { ffi::sturdy_node_record_buffer(self.raw, buffer.0, &mut out) }, "sturdy_node_record_buffer failed")?;
        Ok(out)
    }
    /// Hands a frame-transient bind group you created for this pass to the engine, which destroys it when the GPU is done with the execution.
    pub fn adopt_bind_group(&self, bind_group: ffi::SturdyBindGroup) -> Result {
        check(unsafe { ffi::sturdy_node_record_adopt_bind_group(self.raw, bind_group) }, "sturdy_node_record_adopt_bind_group failed")
    }
}

type ComputeRecord = Box<dyn Fn(&Record<'_>, ComputeEncoders) -> Result + Send + Sync>;
type RenderRecord = Box<dyn Fn(&Record<'_>, ffi::SturdyRenderPassEncoder) -> Result + Send + Sync>;

fn to_result(outcome: std::thread::Result<Result>, what: &str) -> i32 {
    match outcome {
        Ok(Ok(())) => ffi::STURDY_OK,
        Ok(Err(error)) => {
            eprintln!("sturdy-plugin: {what} failed: {error}");
            if error.code == ffi::STURDY_OK { ffi::STURDY_ERROR_INTERNAL } else { error.code }
        }
        Err(_) => {
            eprintln!("sturdy-plugin: {what} panicked");
            ffi::STURDY_ERROR_CALLBACK_FAILED
        }
    }
}

unsafe extern "C" fn compute_record_trampoline(record: ffi::SturdyNodeRecord, encoder: ffi::SturdyCommandEncoder, pass: ffi::SturdyComputePassEncoder, user: *mut c_void) -> i32 {
    let closure = unsafe { &*(user as *const ComputeRecord) };
    let outcome = catch_unwind(AssertUnwindSafe(|| {
        let encoders = ComputeEncoders { encoder, pass: if pass.token == 0 { None } else { Some(pass) } };
        closure(&Record { raw: record, _scope: core::marker::PhantomData }, encoders)
    }));
    to_result(outcome, "a compute pass record closure")
}

unsafe extern "C" fn render_record_trampoline(record: ffi::SturdyNodeRecord, pass: ffi::SturdyRenderPassEncoder, user: *mut c_void) -> i32 {
    let closure = unsafe { &*(user as *const RenderRecord) };
    let outcome = catch_unwind(AssertUnwindSafe(|| closure(&Record { raw: record, _scope: core::marker::PhantomData }, pass)));
    to_result(outcome, "a render pass record closure")
}

unsafe extern "C" fn release_compute_record(user: *mut c_void) {
    drop(unsafe { Box::from_raw(user as *mut ComputeRecord) });
}

unsafe extern "C" fn release_render_record(user: *mut c_void) {
    drop(unsafe { Box::from_raw(user as *mut RenderRecord) });
}

fn raw_buffers(buffers: &[BufferAccess]) -> Vec<ffi::SturdyNodeBufferAccess> {
    buffers
        .iter()
        .map(|b| ffi::SturdyNodeBufferAccess { buffer: b.buffer.0, stages: b.stages, access: b.access, offset: b.offset, size: b.size, read: b.read as u8, write: b.write as u8 })
        .collect()
}

/// What a node's `execute` works with: its connected pins, and the passes it declares.
pub struct Execute<'a> {
    raw: ffi::SturdyNodeContext,
    _scope: core::marker::PhantomData<&'a ()>,
}

impl Execute<'_> {
    pub fn config(&self) -> Result<Config<'_>> {
        let mut raw = ffi::SturdyNodeConfig::default();
        check(unsafe { ffi::sturdy_node_context_config(self.raw, &mut raw) }, "sturdy_node_context_config failed")?;
        Ok(Config { raw, _scope: core::marker::PhantomData })
    }
    /// The node's path in the graph (nodes of subgraphs are "outer/inner").
    pub fn path(&self) -> String {
        read_text("sturdy_node_context_path failed", |buffer, capacity, length| unsafe { ffi::sturdy_node_context_path(self.raw, buffer, capacity, length) }).unwrap_or_default()
    }
    pub fn execution_index(&self) -> u64 {
        let mut index = 0u64;
        let _ = unsafe { ffi::sturdy_node_context_execution_index(self.raw, &mut index) };
        index
    }
    pub fn frame_index(&self) -> u64 {
        let mut index = 0u64;
        let _ = unsafe { ffi::sturdy_node_context_frame_index(self.raw, &mut index) };
        index
    }
    pub fn pin_connected(&self, pin: &str) -> bool {
        let Ok(pin) = CString::new(pin) else { return false };
        let mut connected = 0u8;
        let code = unsafe { ffi::sturdy_node_pin_connected(self.raw, pin.as_ptr(), &mut connected) };
        code == ffi::STURDY_OK && connected != 0
    }
    /// The graph texture behind a pin (an error when the pin is not connected or has no texture).
    pub fn pin_texture(&self, pin: &str) -> Result<NodeTexture> {
        let pin = cstring(pin, "pin")?;
        let mut out = ffi::SturdyNodeTexture::default();
        check(unsafe { ffi::sturdy_node_pin_texture(self.raw, pin.as_ptr(), &mut out) }, "sturdy_node_pin_texture failed")?;
        Ok(NodeTexture(out))
    }
    pub fn pin_buffer(&self, pin: &str) -> Result<NodeBuffer> {
        let pin = cstring(pin, "pin")?;
        let mut out = ffi::SturdyNodeBuffer::default();
        check(unsafe { ffi::sturdy_node_pin_buffer(self.raw, pin.as_ptr(), &mut out) }, "sturdy_node_pin_buffer failed")?;
        Ok(NodeBuffer(out))
    }

    /// Declares a compute pass. `record` runs later, while the engine records the frame (on any thread).
    pub fn add_compute_pass(&mut self, pass: &ComputePass, record: impl Fn(&Record<'_>, ComputeEncoders) -> Result + Send + Sync + 'static) -> Result {
        let label = cstring(&pass.label, "pass label")?;
        let sampled: Vec<ffi::SturdyNodeTexture> = pass.sampled.iter().map(|t| t.0).collect();
        let storage: Vec<ffi::SturdyNodeStorageTextureAccess> =
            pass.storage.iter().map(|s| ffi::SturdyNodeStorageTextureAccess { texture: s.texture.0, read: s.read as u8, write: s.write as u8 }).collect();
        let buffers = raw_buffers(&pass.buffers);
        let mut desc = ffi::SturdyNodeComputePassDesc::default();
        desc.struct_size = core::mem::size_of::<ffi::SturdyNodeComputePassDesc>() as u32;
        desc.label = label.as_ptr();
        desc.sampled_textures = sampled.as_ptr();
        desc.sampled_texture_count = sampled.len() as u32;
        desc.storage_textures = storage.as_ptr();
        desc.storage_texture_count = storage.len() as u32;
        desc.buffers = buffers.as_ptr();
        desc.buffer_count = buffers.len() as u32;
        desc.raw_encoder = pass.raw_encoder as u8;
        desc.side_effect = pass.side_effect as u8;
        let user = Box::into_raw(Box::new(Box::new(record) as ComputeRecord)).cast::<c_void>();
        let code = unsafe { ffi::sturdy_node_add_compute_pass(self.raw, &desc, Some(compute_record_trampoline), user, Some(release_compute_record)) };
        if code != ffi::STURDY_OK {
            drop(unsafe { Box::from_raw(user as *mut ComputeRecord) }); // the engine did not take it
        }
        check(code, "sturdy_node_add_compute_pass failed")
    }

    /// Declares a render pass. `record` runs later with the render pass encoder.
    pub fn add_render_pass(&mut self, pass: &RenderPass, record: impl Fn(&Record<'_>, ffi::SturdyRenderPassEncoder) -> Result + Send + Sync + 'static) -> Result {
        let label = cstring(&pass.label, "pass label")?;
        let colors: Vec<ffi::SturdyNodeColorAttachment> = pass
            .colors
            .iter()
            .map(|c| ffi::SturdyNodeColorAttachment { texture: c.texture.0, load_op: c.load_op, store_op: c.store_op, clear_color: c.clear_color })
            .collect();
        let depth = pass.depth.map(|d| ffi::SturdyNodeDepthAttachment {
            texture: d.texture.0,
            load_op: d.load_op,
            store_op: d.store_op,
            clear_depth: d.clear_depth,
            clear_stencil: d.clear_stencil,
        });
        let sampled: Vec<ffi::SturdyNodeTexture> = pass.sampled.iter().map(|t| t.0).collect();
        let buffers = raw_buffers(&pass.buffers);
        let mut desc = ffi::SturdyNodeRenderPassDesc::default();
        desc.struct_size = core::mem::size_of::<ffi::SturdyNodeRenderPassDesc>() as u32;
        desc.label = label.as_ptr();
        desc.color_attachments = colors.as_ptr();
        desc.color_attachment_count = colors.len() as u32;
        desc.depth_attachment = depth.as_ref().map_or(core::ptr::null(), |d| d as *const _);
        desc.sampled_textures = sampled.as_ptr();
        desc.sampled_texture_count = sampled.len() as u32;
        desc.buffers = buffers.as_ptr();
        desc.buffer_count = buffers.len() as u32;
        (desc.render_area_x, desc.render_area_y, desc.render_area_width, desc.render_area_height) = pass.area;
        let user = Box::into_raw(Box::new(Box::new(record) as RenderRecord)).cast::<c_void>();
        let code = unsafe { ffi::sturdy_node_add_render_pass(self.raw, &desc, Some(render_record_trampoline), user, Some(release_render_record)) };
        if code != ffi::STURDY_OK {
            drop(unsafe { Box::from_raw(user as *mut RenderRecord) });
        }
        check(code, "sturdy_node_add_render_pass failed")
    }

    /// A texture copy between two textures of the same format and size.
    pub fn add_copy_pass(&mut self, label: &str, source: NodeTexture, destination: NodeTexture) -> Result {
        let label = cstring(label, "pass label")?;
        check(unsafe { ffi::sturdy_node_add_copy_pass(self.raw, label.as_ptr(), source.0, destination.0) }, "sturdy_node_add_copy_pass failed")
    }
    /// A blit (scales and converts format). The node must be [`NodeKind::Graphics`].
    pub fn add_blit_pass(&mut self, label: &str, source: NodeTexture, destination: NodeTexture, linear_filter: bool) -> Result {
        let label = cstring(label, "pass label")?;
        check(unsafe { ffi::sturdy_node_add_blit_pass(self.raw, label.as_ptr(), source.0, destination.0, linear_filter as u8) }, "sturdy_node_add_blit_pass failed")
    }
}

/// A node type written in Rust. Register it with [`RenderGraph::register_node_type`] (or [`register_frame_node_type`] /
/// [`replace_frame_feature`] for the engine's frame graph).
pub trait NodeType: Send + Sync + 'static {
    /// Declares the node's pins, kind and requirements. Runs whenever a node of the type is added or its properties change; keep it a pure function of `config`.
    fn describe(&self, decl: &mut Decl<'_>, config: &Config<'_>);
    /// Declares the node's passes for one execution.
    fn execute(&self, node: &mut Execute<'_>) -> Result;
}

unsafe extern "C" fn describe_trampoline<T: NodeType>(decl: ffi::SturdyNodeDecl, config: ffi::SturdyNodeConfig, user: *mut c_void) {
    let node = unsafe { &*(user as *const T) };
    let outcome = catch_unwind(AssertUnwindSafe(|| {
        node.describe(&mut Decl { raw: decl, _scope: core::marker::PhantomData }, &Config { raw: config, _scope: core::marker::PhantomData });
    }));
    if outcome.is_err() {
        eprintln!("sturdy-plugin: a node type's describe panicked");
    }
}

unsafe extern "C" fn execute_trampoline<T: NodeType>(context: ffi::SturdyNodeContext, user: *mut c_void) -> i32 {
    let node = unsafe { &*(user as *const T) };
    let outcome = catch_unwind(AssertUnwindSafe(|| node.execute(&mut Execute { raw: context, _scope: core::marker::PhantomData })));
    to_result(outcome, "a node type's execute")
}

unsafe extern "C" fn release_node<T: NodeType>(user: *mut c_void) {
    drop(unsafe { Box::from_raw(user as *mut T) });
}

/// Hands `node` to the engine as a node type and calls `register`; on failure the engine did not take it, so it is dropped here.
fn register_with<T: NodeType>(name: Option<&CString>, node: T, register: impl FnOnce(&ffi::SturdyNodeTypeDesc) -> i32, what: &str) -> Result {
    let user = Box::into_raw(Box::new(node)).cast::<c_void>();
    let mut desc = ffi::SturdyNodeTypeDesc::default();
    desc.struct_size = core::mem::size_of::<ffi::SturdyNodeTypeDesc>() as u32;
    desc.name = name.map_or(core::ptr::null(), |n| n.as_ptr());
    desc.describe = Some(describe_trampoline::<T>);
    desc.execute = Some(execute_trampoline::<T>);
    desc.user = user;
    desc.release = Some(release_node::<T>);
    let code = register(&desc);
    if code != ffi::STURDY_OK {
        drop(unsafe { Box::from_raw(user as *mut T) });
    }
    check(code, what)
}

// ---- a standalone graph -----------------------------------------------------------------------------------------------------------

/// Options for [`RenderGraph::new`].
#[derive(Clone, Copy, Debug)]
pub struct Options {
    /// Transient textures of different formats and sizes whose use does not overlap share device memory.
    pub placed_aliasing: bool,
    /// Record a GPU timestamp pair around every pass.
    pub gpu_timestamps: bool,
    /// How many executions may be in flight at once (0 means 2).
    pub max_in_flight: u32,
}

impl Default for Options {
    fn default() -> Self {
        Self { placed_aliasing: false, gpu_timestamps: false, max_in_flight: 2 }
    }
}

/// A node of a [`RenderGraph`].
#[derive(Clone, Copy)]
pub struct Node(ffi::SturdyRenderGraphNode);

impl PartialEq for Node {
    fn eq(&self, other: &Self) -> bool {
        self.0.index == other.0.index && self.0.generation == other.0.generation
    }
}
impl Eq for Node {}
impl core::fmt::Debug for Node {
    fn fmt(&self, f: &mut core::fmt::Formatter<'_>) -> core::fmt::Result {
        write!(f, "Node({}, gen {})", self.0.index, self.0.generation)
    }
}

/// A connection of a [`RenderGraph`].
#[derive(Clone, Copy)]
pub struct Edge(ffi::SturdyRenderGraphEdge);

/// How an execution ended.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Outcome {
    Complete,
    Failed,
    Cancelled,
    /// The GPU had not finished within the timeout.
    TimedOut,
}

/// What [`RenderGraph::execute`] reports.
#[derive(Clone, Copy, Debug)]
pub struct ExecutionReport {
    pub outcome: Outcome,
    pub scheduled_nodes: u32,
    pub error_count: u32,
    pub warning_count: u32,
    pub queue_segments: u32,
    pub placed_heaps: u32,
    pub placed_textures: u32,
}

/// A standalone node graph bound to the engine's device. Release (drop) it before the engine goes away.
pub struct RenderGraph {
    raw: ffi::SturdyRenderGraph,
}

impl RenderGraph {
    /// Creates a graph. Without a device (a headless engine) the graph can be built, described and saved but not executed.
    pub fn new(engine: &Engine<'_>, options: Options) -> Result<Self> {
        let mut raw_options = ffi::SturdyRenderGraphOptions::default();
        check(unsafe { ffi::sturdy_render_graph_options_init(&mut raw_options) }, "sturdy_render_graph_options_init failed")?;
        raw_options.placed_aliasing = options.placed_aliasing as u8;
        raw_options.gpu_timestamps = options.gpu_timestamps as u8;
        raw_options.max_in_flight = options.max_in_flight;
        let mut raw = ffi::SturdyRenderGraph::default();
        check(unsafe { ffi::sturdy_render_graph_create(engine.raw(), &raw_options, &mut raw) }, "sturdy_render_graph_create failed")?;
        Ok(Self { raw })
    }

    /// Registers a node type written in Rust (replacing a type of the same name).
    pub fn register_node_type<T: NodeType>(&self, name: &str, node: T) -> Result {
        let name = cstring(name, "node type name")?;
        register_with(Some(&name), node, |desc| unsafe { ffi::sturdy_render_graph_register_node_type(self.raw, desc) }, "sturdy_render_graph_register_node_type failed")
    }

    pub fn node_types(&self) -> Result<String> {
        read_text("sturdy_render_graph_node_types_json failed", |b, c, l| unsafe { ffi::sturdy_render_graph_node_types_json(self.raw, b, c, l) })
    }
    pub fn add_node(&self, node_type: &str, name: &str) -> Result<Node> {
        let (node_type, name) = (cstring(node_type, "node type")?, cstring(name, "node name")?);
        let mut node = ffi::SturdyRenderGraphNode::default();
        check(unsafe { ffi::sturdy_render_graph_add_node(self.raw, node_type.as_ptr(), name.as_ptr(), &mut node) }, "sturdy_render_graph_add_node failed")?;
        Ok(Node(node))
    }
    pub fn find_node(&self, name: &str) -> Result<Node> {
        let name = cstring(name, "node name")?;
        let mut node = ffi::SturdyRenderGraphNode::default();
        check(unsafe { ffi::sturdy_render_graph_find_node(self.raw, name.as_ptr(), &mut node) }, "sturdy_render_graph_find_node failed")?;
        Ok(Node(node))
    }
    pub fn remove_node(&self, node: Node) -> Result {
        check(unsafe { ffi::sturdy_render_graph_remove_node(self.raw, node.0) }, "sturdy_render_graph_remove_node failed")
    }
    /// Connects an output pin to an input pin. `temporal_frames` > 0 makes a feedback edge reading the output of that many executions ago.
    pub fn connect(&self, from: Node, from_pin: &str, to: Node, to_pin: &str, temporal_frames: u32) -> Result<Edge> {
        let (from_pin, to_pin) = (cstring(from_pin, "pin")?, cstring(to_pin, "pin")?);
        let mut edge = ffi::SturdyRenderGraphEdge::default();
        check(
            unsafe { ffi::sturdy_render_graph_connect(self.raw, from.0, from_pin.as_ptr(), to.0, to_pin.as_ptr(), temporal_frames, &mut edge) },
            "sturdy_render_graph_connect failed",
        )?;
        Ok(Edge(edge))
    }
    pub fn disconnect(&self, edge: Edge) -> Result {
        check(unsafe { ffi::sturdy_render_graph_disconnect(self.raw, edge.0) }, "sturdy_render_graph_disconnect failed")
    }
    pub fn set_bool(&self, node: Node, key: &str, value: bool) -> Result {
        let key = cstring(key, "key")?;
        check(unsafe { ffi::sturdy_render_graph_set_property_bool(self.raw, node.0, key.as_ptr(), value as u8) }, "sturdy_render_graph_set_property_bool failed")
    }
    pub fn set_int(&self, node: Node, key: &str, value: i64) -> Result {
        let key = cstring(key, "key")?;
        check(unsafe { ffi::sturdy_render_graph_set_property_int(self.raw, node.0, key.as_ptr(), value) }, "sturdy_render_graph_set_property_int failed")
    }
    pub fn set_float(&self, node: Node, key: &str, value: f64) -> Result {
        let key = cstring(key, "key")?;
        check(unsafe { ffi::sturdy_render_graph_set_property_double(self.raw, node.0, key.as_ptr(), value) }, "sturdy_render_graph_set_property_double failed")
    }
    pub fn set_string(&self, node: Node, key: &str, value: &str) -> Result {
        let (key, value) = (cstring(key, "key")?, cstring(value, "value")?);
        check(unsafe { ffi::sturdy_render_graph_set_property_string(self.raw, node.0, key.as_ptr(), value.as_ptr()) }, "sturdy_render_graph_set_property_string failed")
    }
    pub fn set_numbers(&self, node: Node, key: &str, values: &[f64]) -> Result {
        let key = cstring(key, "key")?;
        check(
            unsafe { ffi::sturdy_render_graph_set_property_doubles(self.raw, node.0, key.as_ptr(), values.as_ptr(), values.len() as u64) },
            "sturdy_render_graph_set_property_doubles failed",
        )
    }
    pub fn set_root(&self, node: Node, root: bool) -> Result {
        check(unsafe { ffi::sturdy_render_graph_set_root(self.raw, node.0, root as u8) }, "sturdy_render_graph_set_root failed")
    }
    pub fn set_one_shot(&self, node: Node, one_shot: bool) -> Result {
        check(unsafe { ffi::sturdy_render_graph_set_one_shot(self.raw, node.0, one_shot as u8) }, "sturdy_render_graph_set_one_shot failed")
    }
    /// Makes a buffer of yours available to nodes under `name`.
    pub fn import_buffer(&self, name: &str, buffer: ffi::SturdyBuffer, size: u64) -> Result {
        let name = cstring(name, "name")?;
        check(unsafe { ffi::sturdy_render_graph_import_buffer(self.raw, name.as_ptr(), buffer, size) }, "sturdy_render_graph_import_buffer failed")
    }
    /// Compiles and executes the graph and waits up to `timeout_ms` (0 means 10 seconds) for the GPU.
    pub fn execute(&self, timeout_ms: u32) -> Result<ExecutionReport> {
        let mut raw = ffi::SturdyRenderGraphResult::default();
        check(unsafe { ffi::sturdy_render_graph_execute(self.raw, timeout_ms, &mut raw) }, "sturdy_render_graph_execute failed")?;
        let outcome = match raw.outcome {
            ffi::STURDY_RENDER_GRAPH_OUTCOME_COMPLETE => Outcome::Complete,
            ffi::STURDY_RENDER_GRAPH_OUTCOME_CANCELLED => Outcome::Cancelled,
            ffi::STURDY_RENDER_GRAPH_OUTCOME_TIMED_OUT => Outcome::TimedOut,
            _ => Outcome::Failed,
        };
        Ok(ExecutionReport {
            outcome,
            scheduled_nodes: raw.scheduled_nodes,
            error_count: raw.error_count,
            warning_count: raw.warning_count,
            queue_segments: raw.queue_segments,
            placed_heaps: raw.placed_heaps,
            placed_textures: raw.placed_textures,
        })
    }
    /// The message of the last execution (empty when it succeeded).
    pub fn last_message(&self) -> Result<String> {
        read_text("sturdy_render_graph_last_message failed", |b, c, l| unsafe { ffi::sturdy_render_graph_last_message(self.raw, b, c, l) })
    }
    /// The last execution's diagnostics as a JSON array.
    pub fn diagnostics_json(&self) -> Result<String> {
        read_text("sturdy_render_graph_diagnostics_json failed", |b, c, l| unsafe { ffi::sturdy_render_graph_diagnostics_json(self.raw, b, c, l) })
    }
    /// Waits for the shader and pipeline compiles nodes asked for; `true` when they all finished.
    pub fn wait_pipelines(&self, timeout_ms: u32) -> Result<bool> {
        let mut ready = 0u8;
        check(unsafe { ffi::sturdy_render_graph_wait_pipelines(self.raw, timeout_ms, &mut ready) }, "sturdy_render_graph_wait_pipelines failed")?;
        Ok(ready != 0)
    }
    /// A texture an exported output pin left to you, named "<node>.<pin>", and its size.
    pub fn exported_texture(&self, name: &str) -> Result<(ffi::SturdyTexture, u32, u32)> {
        let name = cstring(name, "name")?;
        let (mut texture, mut width, mut height) = (ffi::SturdyTexture::default(), 0u32, 0u32);
        check(
            unsafe { ffi::sturdy_render_graph_exported_texture(self.raw, name.as_ptr(), &mut texture, &mut width, &mut height) },
            "sturdy_render_graph_exported_texture failed",
        )?;
        Ok((texture, width, height))
    }
    pub fn release_export(&self, name: &str) -> Result {
        let name = cstring(name, "name")?;
        check(unsafe { ffi::sturdy_render_graph_release_export(self.raw, name.as_ptr()) }, "sturdy_render_graph_release_export failed")
    }
    /// The graph as JSON (nodes, properties, connections).
    pub fn describe(&self) -> Result<String> {
        read_text("sturdy_render_graph_describe_json failed", |b, c, l| unsafe { ffi::sturdy_render_graph_describe_json(self.raw, b, c, l) })
    }
    /// The graph in the engine's versioned save format.
    pub fn save(&self) -> Result<String> {
        read_text("sturdy_render_graph_save_json failed", |b, c, l| unsafe { ffi::sturdy_render_graph_save_json(self.raw, b, c, l) })
    }
    /// Replaces the graph's contents with a saved one; node and edge handles from before are no longer valid.
    pub fn load(&self, json: &str) -> Result {
        let json = cstring(json, "json")?;
        check(unsafe { ffi::sturdy_render_graph_load_json(self.raw, json.as_ptr()) }, "sturdy_render_graph_load_json failed")
    }
}

impl Drop for RenderGraph {
    fn drop(&mut self) {
        let _ = unsafe { ffi::sturdy_render_graph_release(self.raw) };
    }
}

// ---- the engine's frame graph -----------------------------------------------------------------------------------------------------

/// The stage of the engine's frame graph a node lives in.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum FrameStage {
    /// Before the scene is shaded: culling, shadows, the G-buffer.
    Scene,
    /// Lighting and everything after it.
    Post,
}

/// Registers a node type written in Rust with the engine's frame graph.
pub fn register_frame_node_type<T: NodeType>(engine: &Engine<'_>, name: &str, node: T) -> Result {
    let name = cstring(name, "node type name")?;
    register_with(Some(&name), node, |desc| unsafe { ffi::sturdy_frame_graph_register_node_type(engine.raw(), desc) }, "sturdy_frame_graph_register_node_type failed")
}

/// Replaces a frame feature's implementation (`"bloom"`, `"tone_mapping"`, ...) with a node written in Rust. Install the frame graph first.
pub fn replace_frame_feature<T: NodeType>(engine: &Engine<'_>, feature: &str, node: T) -> Result {
    let feature = cstring(feature, "feature")?;
    register_with(None, node, |desc| unsafe { ffi::sturdy_frame_graph_replace_feature(engine.raw(), feature.as_ptr(), desc) }, "sturdy_frame_graph_replace_feature failed")
}

/// Adds a node of a registered type to a stage, right after `anchor` (a feature or node name).
pub fn insert_frame_node_after(engine: &Engine<'_>, anchor: &str, stage: FrameStage, node_type: &str, name: &str) -> Result {
    let (anchor, node_type, name) = (cstring(anchor, "anchor")?, cstring(node_type, "node type")?, cstring(name, "name")?);
    let stage = match stage {
        FrameStage::Scene => ffi::STURDY_FRAME_GRAPH_STAGE_SCENE,
        FrameStage::Post => ffi::STURDY_FRAME_GRAPH_STAGE_POST,
    };
    check(
        unsafe { ffi::sturdy_frame_graph_insert_after(engine.raw(), anchor.as_ptr(), stage, node_type.as_ptr(), name.as_ptr()) },
        "sturdy_frame_graph_insert_after failed",
    )
}

/// Makes the engine run its frames through the frame graph (`true`) or the flat feature list (`false`).
pub fn set_frame_graph_installed(engine: &Engine<'_>, installed: bool) -> Result {
    let code = unsafe { if installed { ffi::sturdy_frame_graph_install(engine.raw()) } else { ffi::sturdy_frame_graph_uninstall(engine.raw()) } };
    check(code, "sturdy_frame_graph_install / uninstall failed")
}
