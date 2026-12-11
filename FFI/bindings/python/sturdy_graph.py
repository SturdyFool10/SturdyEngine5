"""The node render graph from Python: build and run graphs, and write node types and frame features of your own in Python.

Hand-written, on top of the generated `sturdy.py` (which stays the complete, mechanical binding). It adds what ctypes cannot give you on its own:
callbacks that are ordinary Python methods and closures, user data that is kept alive exactly as long as the engine can still call back with it, and
exceptions instead of result codes.

    import sturdy
    import sturdy_graph as sg

    lib = sturdy.load()

    class Fill(sg.NodeType):
        name = "mygame.fill"

        def describe(self, decl, config):
            decl.set_kind(sg.NodeKind.COMPUTE)
            decl.add_pin(sg.Pin.output("out").texture(sturdy.SturdyFormat.STURDY_FORMAT_RGBA8_UNORM, 256, 256, usage=STORAGE | SAMPLED)
                         .access(sg.Access.STORAGE_WRITE).exported())

        def execute(self, node):
            out = node.pin_texture("out")

            def record(record, encoders):                      # runs later, while the engine records the frame (any thread)
                texture, view = record.texture(out)
                # bind your pipeline and dispatch with lib.sturdy_rhi_compute_pass_* on encoders.pass_

            node.add_compute_pass("fill", record, storage=[(out, False, True)])

    with sg.RenderGraph(lib, engine) as graph:
        graph.register_node_type(Fill())
        graph.add_node("mygame.fill", "fill")
        report = graph.execute()

Return values: `execute` and record callbacks return None for success. They fail by raising (a `SturdyError` from an engine call you made is answered
with the engine's own result code, anything else as a generic callback failure); a callback that returns an int is answering with that result code.

Threading: `describe` runs under the graph's lock on any thread, `execute` on the thread that compiles the graph, record callbacks on the threads that
record the frame (possibly several at once). ctypes takes the GIL for every callback, so Python code runs one at a time, but a record callback can run
concurrently with your own threads: keep shared state thread-safe. An exception in any callback is printed with its traceback and answered as a
failure; it never crosses into the engine.
"""

import ctypes
import enum
import json
import sys
import threading
import traceback
from dataclasses import dataclass

import sturdy

__all__ = [
    "Access", "BufferAccess", "ColorAttachment", "ComputeEncoders", "DepthAttachment", "Decl", "Config", "Execute", "FrameGraph", "FrameStage", "NodeKind", "NodeType",
    "Outcome", "Pin", "Record", "RenderGraph", "Report", "SturdyError",
]

SturdyError = sturdy.SturdyError

_OK = int(sturdy.SturdyResult.STURDY_OK)
_CALLBACK_FAILED = int(sturdy.SturdyResult.STURDY_ERROR_CALLBACK_FAILED)
_INTERNAL = int(sturdy.SturdyResult.STURDY_ERROR_INTERNAL)


# ---- vocabulary (the generated enums, under short names) ------------------------------------------------------------------------------


class NodeKind(enum.IntEnum):
    """What kind of work a node does. Blits and render passes need GRAPHICS."""
    GRAPHICS = 0
    COMPUTE = 1
    TRANSFER = 2
    RAY_TRACING = 3
    CPU = 4


class Access(enum.IntEnum):
    """How a node touches a resource through a pin."""
    SAMPLED_READ = 0
    STORAGE_READ = 1
    STORAGE_WRITE = 2
    STORAGE_READ_WRITE = 3
    COLOR_ATTACHMENT_WRITE = 4
    DEPTH_ATTACHMENT_WRITE = 5
    DEPTH_ATTACHMENT_READ = 6
    TRANSFER_READ = 7
    TRANSFER_WRITE = 8
    INDIRECT_READ = 9
    VERTEX_INDEX_READ = 10
    UNIFORM_READ = 11
    ACCELERATION_STRUCTURE_READ = 12
    ACCELERATION_STRUCTURE_BUILD = 13
    PRESENT = 14
    HOST_READ = 15
    TOKEN = 16


class FrameStage(enum.IntEnum):
    SCENE = 0
    POST = 1


class Outcome(enum.IntEnum):
    COMPLETE = 0
    FAILED = 1
    CANCELLED = 2
    TIMED_OUT = 3


_RESOURCE_TEXTURE, _RESOURCE_BUFFER, _RESOURCE_AS, _RESOURCE_VALUE = 0, 1, 2, 3


# ---- user data: kept alive until the engine releases it -------------------------------------------------------------------------------

_entries = {}
_entries_lock = threading.Lock()
_next_key = 1


@dataclass
class _Entry:
    lib: object
    payload: object


def _keep(lib, payload):
    """Registers `payload` and returns the integer the engine will hand back as `user`."""
    global _next_key
    with _entries_lock:
        key = _next_key
        _next_key += 1
        _entries[key] = _Entry(lib, payload)
    return key


def _drop(key):
    with _entries_lock:
        _entries.pop(key, None)


def _lookup(key):
    """The entry for the `user` value the engine passed back (None when it is null or was already released)."""
    if not key:
        return None
    with _entries_lock:
        return _entries.get(int(key))


def live_user_data():
    """How many Python objects the engine still holds on to (callbacks and node types). Useful in tests: it is 0 once everything was released."""
    with _entries_lock:
        return len(_entries)


def _report(what):
    sys.stderr.write(f"sturdy_graph: {what} raised:\n{traceback.format_exc()}")
    sys.stderr.flush()


@sturdy.SturdyNodeUserRelease
def _release_trampoline(user):
    if user:
        _drop(int(user))


# ---- declaring a node -----------------------------------------------------------------------------------------------------------------


class Pin:
    """A pin to declare. Build it with `Pin.input(name)` / `Pin.output(name)` and the chained setters."""

    def __init__(self, name, output):
        self._name = name
        self._output = output
        self._type = None
        self._semantic = None
        self._in_place_of = None
        self._access = Access.SAMPLED_READ
        self._optional = False
        self._multi = False
        self._exported = False
        self._resource_kind = _RESOURCE_TEXTURE
        self._format = 0
        self._width = self._height = self._depth_or_layers = self._mip_levels = 1
        self._texture_usage = 0
        self._buffer_size = 0
        self._buffer_usage = 0
        self._top_level = False
        self._persistent = False
        self._alias_forbidden = False
        self._late_bound = False
        self._history_depth = 0

    @classmethod
    def input(cls, name):
        return cls(name, False)

    @classmethod
    def output(cls, name):
        """An output; say what it produces with `.texture(...)`, `.buffer(...)`, `.acceleration_structure(...)` or `.value()`."""
        return cls(name, True)

    def access(self, access):
        self._access = Access(access)
        return self

    def type_name(self, name):
        """The connection type pins are matched by ("texture", "buffer", "acceleration_structure", "value", or your own name)."""
        self._type = name
        return self

    def optional(self):
        self._optional = True
        return self

    def multi(self):
        self._multi = True
        return self

    def exported(self):
        """An output the application can take out of the graph."""
        self._exported = True
        return self

    def semantic(self, name):
        """In the frame graph: the frame's blackboard name this pin stands for."""
        self._semantic = name
        return self

    def in_place_of(self, input_pin):
        self._in_place_of = input_pin
        return self

    def texture(self, format, width, height, usage=0, depth_or_layers=1, mip_levels=1):
        self._resource_kind = _RESOURCE_TEXTURE
        self._format, self._width, self._height, self._texture_usage = int(format), width, height, int(usage)
        self._depth_or_layers, self._mip_levels = depth_or_layers, mip_levels
        return self

    def buffer(self, size, usage=0):
        self._resource_kind = _RESOURCE_BUFFER
        self._buffer_size, self._buffer_usage = size, int(usage)
        return self

    def acceleration_structure(self, top_level, size):
        self._resource_kind = _RESOURCE_AS
        self._top_level, self._buffer_size = top_level, size
        return self

    def value(self):
        self._resource_kind = _RESOURCE_VALUE
        return self

    def persistent(self, history_depth=0):
        self._persistent, self._history_depth = True, history_depth
        return self

    def no_aliasing(self):
        self._alias_forbidden = True
        return self

    def late_bound(self):
        self._late_bound = True
        return self

    def _to_c(self):
        """The C struct, and the byte strings it points into (keep them alive for the call)."""
        raw = sturdy.SturdyNodePinDesc()
        raw.struct_size = ctypes.sizeof(raw)
        keep = [_bytes(self._name)]
        raw.name = keep[0]
        raw.direction = 1 if self._output else 0
        for field_name, value in (("type", self._type), ("semantic", self._semantic), ("in_place_of", self._in_place_of)):
            if value is not None:
                keep.append(_bytes(value))
                setattr(raw, field_name, keep[-1])
        raw.access = int(self._access)
        raw.optional, raw.multi, raw.exported = int(self._optional), int(self._multi), int(self._exported)
        raw.resource_kind = self._resource_kind
        raw.format = self._format
        raw.width, raw.height, raw.depth_or_layers, raw.mip_levels = self._width, self._height, self._depth_or_layers, self._mip_levels
        raw.texture_usage = self._texture_usage
        raw.buffer_size, raw.buffer_usage = self._buffer_size, self._buffer_usage
        raw.top_level = int(self._top_level)
        raw.lifetime = 1 if self._persistent else 0
        raw.alias_forbidden, raw.late_bound, raw.history_depth = int(self._alias_forbidden), int(self._late_bound), self._history_depth
        return raw, keep


def _bytes(text):
    return text if isinstance(text, bytes) else str(text).encode("utf-8")


def _text(function, *leading):
    """Reads a string from the engine's "ask for the size, then fetch" convention."""
    length = ctypes.c_uint64(0)
    result = function(*leading, None, 0, ctypes.byref(length))
    if result != _OK:
        return None, result
    buffer = ctypes.create_string_buffer(max(length.value, 1))
    result = function(*leading, buffer, len(buffer), ctypes.byref(length))
    return buffer.value.decode("utf-8", "replace"), result


class Decl:
    """A node's declaration; valid inside `NodeType.describe`."""

    def __init__(self, lib, handle):
        self._lib, self._handle = lib, handle

    def set_kind(self, kind):
        sturdy.check(self._lib, self._lib.sturdy_node_decl_set_kind(self._handle, int(kind)))

    def set_side_effect(self, side_effect=True):
        """Keeps the node alive even when nothing reads its outputs."""
        sturdy.check(self._lib, self._lib.sturdy_node_decl_set_side_effect(self._handle, int(side_effect)))

    def add_sequence_pins(self):
        """Declares `sequence_in` / `sequence_out` (frame graph types get them added automatically when you do not)."""
        sturdy.check(self._lib, self._lib.sturdy_node_decl_add_sequence_pins(self._handle))

    def require_feature(self, feature):
        """A backend capability the node needs ("ray_query", "ray_tracing_pipeline", ...)."""
        sturdy.check(self._lib, self._lib.sturdy_node_decl_add_required_feature(self._handle, _bytes(feature)))

    def add_pin(self, pin):
        raw, keep = pin._to_c()
        sturdy.check(self._lib, self._lib.sturdy_node_decl_add_pin(self._handle, ctypes.byref(raw)))
        del keep


class Config:
    """A node's properties."""

    def __init__(self, lib, handle):
        self._lib, self._handle = lib, handle

    def has(self, key):
        out = ctypes.c_uint8(0)
        sturdy.check(self._lib, self._lib.sturdy_node_config_has(self._handle, _bytes(key), ctypes.byref(out)))
        return bool(out.value)

    def bool(self, key, fallback=False):
        out = ctypes.c_uint8(0)
        sturdy.check(self._lib, self._lib.sturdy_node_config_bool(self._handle, _bytes(key), int(fallback), ctypes.byref(out)))
        return bool(out.value)

    def int(self, key, fallback=0):
        out = ctypes.c_int64(0)
        sturdy.check(self._lib, self._lib.sturdy_node_config_int(self._handle, _bytes(key), fallback, ctypes.byref(out)))
        return out.value

    def float(self, key, fallback=0.0):
        out = ctypes.c_double(0)
        sturdy.check(self._lib, self._lib.sturdy_node_config_double(self._handle, _bytes(key), fallback, ctypes.byref(out)))
        return out.value

    def string(self, key):
        """The empty string when the property is not set or not a string."""
        text, result = _text(self._lib.sturdy_node_config_string, self._handle, _bytes(key))
        sturdy.check(self._lib, result)
        return text

    def numbers(self, key):
        count = ctypes.c_uint64(0)
        sturdy.check(self._lib, self._lib.sturdy_node_config_doubles(self._handle, _bytes(key), None, 0, ctypes.byref(count)))
        if count.value == 0:
            return []
        values = (ctypes.c_double * count.value)()
        sturdy.check(self._lib, self._lib.sturdy_node_config_doubles(self._handle, _bytes(key), values, count.value, ctypes.byref(count)))
        return list(values)


# ---- executing a node -----------------------------------------------------------------------------------------------------------------


@dataclass(frozen=True)
class BufferAccess:
    """A buffer access in a pass (`stages` / `access` are the `STURDY_PIPELINE_STAGE_*` / `STURDY_ACCESS_*` bit flags; size 0 means the whole buffer)."""
    buffer: object
    stages: int = 0
    access: int = 0
    offset: int = 0
    size: int = 0
    read: bool = True
    write: bool = False


@dataclass(frozen=True)
class ColorAttachment:
    texture: object
    load_op: int = 1  # STURDY_LOAD_OP_CLEAR
    store_op: int = 0  # STURDY_STORE_OP_STORE
    clear_color: tuple = (0.0, 0.0, 0.0, 1.0)


@dataclass(frozen=True)
class DepthAttachment:
    texture: object
    load_op: int = 1
    store_op: int = 0
    clear_depth: float = 1.0
    clear_stencil: int = 0


@dataclass(frozen=True)
class ComputeEncoders:
    """The engine's encoders inside a compute pass's record callback, as RHI handle structs for `lib.sturdy_rhi_*`. Do not end or finish them."""
    encoder: object
    pass_: object  # None for a raw-encoder pass


def _buffer_array(buffers):
    raw = (sturdy.SturdyNodeBufferAccess * max(len(buffers), 1))()
    for i, b in enumerate(buffers):
        raw[i].buffer = b.buffer
        raw[i].stages, raw[i].access, raw[i].offset, raw[i].size = b.stages, b.access, b.offset, b.size
        raw[i].read, raw[i].write = int(b.read), int(b.write)
    return raw


def _texture_array(textures):
    raw = (sturdy.SturdyNodeTexture * max(len(textures), 1))()
    for i, t in enumerate(textures):
        raw[i] = t
    return raw


class Record:
    """Valid inside a pass's record callback: resolves graph textures and buffers to RHI handles."""

    def __init__(self, lib, handle):
        self._lib, self._handle = lib, handle

    def texture(self, texture):
        """(`SturdyTexture`, `SturdyTextureView`) behind a graph texture, in the layout the pass declared."""
        out, view = sturdy.SturdyTexture(), sturdy.SturdyTextureView()
        sturdy.check(self._lib, self._lib.sturdy_node_record_texture(self._handle, texture, ctypes.byref(out), ctypes.byref(view)))
        return out, view

    def buffer(self, buffer):
        out = sturdy.SturdyBuffer()
        sturdy.check(self._lib, self._lib.sturdy_node_record_buffer(self._handle, buffer, ctypes.byref(out)))
        return out

    def adopt_bind_group(self, bind_group):
        """Hands a frame-transient bind group you made for this pass to the engine, which destroys it when the GPU is done."""
        sturdy.check(self._lib, self._lib.sturdy_node_record_adopt_bind_group(self._handle, bind_group))


def _result_of(callback_name, call):
    try:
        outcome = call()
        return _OK if outcome is None else int(outcome)
    except SturdyError as error:
        _report(callback_name)
        return int(error.result) if int(getattr(error, "result", 0)) != _OK else _INTERNAL
    except BaseException:  # noqa: BLE001 - nothing may cross into the engine
        _report(callback_name)
        return _CALLBACK_FAILED


@sturdy.SturdyNodeComputeRecordCallback
def _compute_record_trampoline(record, encoder, pass_, user):
    entry = _lookup(user)
    if entry is None:
        return _CALLBACK_FAILED
    pass_value = pass_ if pass_.token != 0 else None
    return _result_of("a compute pass record callback", lambda: entry.payload(Record(entry.lib, record), ComputeEncoders(encoder, pass_value)))


@sturdy.SturdyNodeRenderRecordCallback
def _render_record_trampoline(record, pass_, user):
    entry = _lookup(user)
    if entry is None:
        return _CALLBACK_FAILED
    return _result_of("a render pass record callback", lambda: entry.payload(Record(entry.lib, record), pass_))


class Execute:
    """What a node's `execute` works with: its connected pins, and the passes it declares."""

    def __init__(self, lib, handle):
        self._lib, self._handle = lib, handle

    def config(self):
        out = sturdy.SturdyNodeConfig()
        sturdy.check(self._lib, self._lib.sturdy_node_context_config(self._handle, ctypes.byref(out)))
        return Config(self._lib, out)

    def path(self):
        text, result = _text(self._lib.sturdy_node_context_path, self._handle)
        sturdy.check(self._lib, result)
        return text

    def execution_index(self):
        out = ctypes.c_uint64(0)
        sturdy.check(self._lib, self._lib.sturdy_node_context_execution_index(self._handle, ctypes.byref(out)))
        return out.value

    def frame_index(self):
        out = ctypes.c_uint64(0)
        sturdy.check(self._lib, self._lib.sturdy_node_context_frame_index(self._handle, ctypes.byref(out)))
        return out.value

    def pin_connected(self, pin):
        out = ctypes.c_uint8(0)
        sturdy.check(self._lib, self._lib.sturdy_node_pin_connected(self._handle, _bytes(pin), ctypes.byref(out)))
        return bool(out.value)

    def pin_texture(self, pin):
        """The graph texture behind a pin (`SturdyNodeTexture`); resolve it with `Record.texture` inside a record callback."""
        out = sturdy.SturdyNodeTexture()
        sturdy.check(self._lib, self._lib.sturdy_node_pin_texture(self._handle, _bytes(pin), ctypes.byref(out)))
        return out

    def pin_buffer(self, pin):
        out = sturdy.SturdyNodeBuffer()
        sturdy.check(self._lib, self._lib.sturdy_node_pin_buffer(self._handle, _bytes(pin), ctypes.byref(out)))
        return out

    def add_compute_pass(self, label, record, *, sampled=(), storage=(), buffers=(), raw_encoder=False, side_effect=False):
        """Declares a compute pass. `record(record, encoders)` runs later, while the engine records the frame (on any thread).

        `storage` is a list of `(texture, read, write)`. With `raw_encoder` the callback records on the command encoder with no pass open
        (`encoders.pass_` is None): the form for acceleration structure builds, copies and ray tracing.
        """
        label_bytes = _bytes(label)
        sampled_raw = _texture_array(list(sampled))
        storage = list(storage)
        storage_raw = (sturdy.SturdyNodeStorageTextureAccess * max(len(storage), 1))()
        for i, (texture, read, write) in enumerate(storage):
            storage_raw[i].texture, storage_raw[i].read, storage_raw[i].write = texture, int(read), int(write)
        buffers = list(buffers)
        buffers_raw = _buffer_array(buffers)
        desc = sturdy.SturdyNodeComputePassDesc()
        desc.struct_size = ctypes.sizeof(desc)
        desc.label = label_bytes
        desc.sampled_textures, desc.sampled_texture_count = ctypes.cast(sampled_raw, ctypes.POINTER(sturdy.SturdyNodeTexture)), len(list(sampled))
        desc.storage_textures, desc.storage_texture_count = ctypes.cast(storage_raw, ctypes.POINTER(sturdy.SturdyNodeStorageTextureAccess)), len(storage)
        desc.buffers, desc.buffer_count = ctypes.cast(buffers_raw, ctypes.POINTER(sturdy.SturdyNodeBufferAccess)), len(buffers)
        desc.raw_encoder, desc.side_effect = int(raw_encoder), int(side_effect)
        key = _keep(self._lib, record)
        result = self._lib.sturdy_node_add_compute_pass(self._handle, ctypes.byref(desc), _compute_record_trampoline, ctypes.c_void_p(key), _release_trampoline)
        if result != _OK:
            _drop(key)  # the engine did not take it
        sturdy.check(self._lib, result)

    def add_render_pass(self, label, record, *, width, height, colors=(), depth=None, sampled=(), buffers=(), x=0, y=0):
        """Declares a render pass over `width` x `height`. `record(record, pass_)` runs later with the engine's render pass encoder."""
        colors = list(colors)
        colors_raw = (sturdy.SturdyNodeColorAttachment * max(len(colors), 1))()
        for i, c in enumerate(colors):
            colors_raw[i].texture, colors_raw[i].load_op, colors_raw[i].store_op = c.texture, int(c.load_op), int(c.store_op)
            for k in range(4):
                colors_raw[i].clear_color[k] = c.clear_color[k]
        depth_raw = None
        if depth is not None:
            depth_raw = sturdy.SturdyNodeDepthAttachment()
            depth_raw.texture, depth_raw.load_op, depth_raw.store_op = depth.texture, int(depth.load_op), int(depth.store_op)
            depth_raw.clear_depth, depth_raw.clear_stencil = depth.clear_depth, depth.clear_stencil
        sampled = list(sampled)
        sampled_raw = _texture_array(sampled)
        buffers = list(buffers)
        buffers_raw = _buffer_array(buffers)
        desc = sturdy.SturdyNodeRenderPassDesc()
        desc.struct_size = ctypes.sizeof(desc)
        desc.label = _bytes(label)
        desc.color_attachments, desc.color_attachment_count = ctypes.cast(colors_raw, ctypes.POINTER(sturdy.SturdyNodeColorAttachment)), len(colors)
        desc.depth_attachment = ctypes.pointer(depth_raw) if depth_raw is not None else None
        desc.sampled_textures, desc.sampled_texture_count = ctypes.cast(sampled_raw, ctypes.POINTER(sturdy.SturdyNodeTexture)), len(sampled)
        desc.buffers, desc.buffer_count = ctypes.cast(buffers_raw, ctypes.POINTER(sturdy.SturdyNodeBufferAccess)), len(buffers)
        desc.render_area_x, desc.render_area_y, desc.render_area_width, desc.render_area_height = x, y, width, height
        key = _keep(self._lib, record)
        result = self._lib.sturdy_node_add_render_pass(self._handle, ctypes.byref(desc), _render_record_trampoline, ctypes.c_void_p(key), _release_trampoline)
        if result != _OK:
            _drop(key)
        sturdy.check(self._lib, result)

    def add_copy_pass(self, label, source, destination):
        """A texture copy between two textures of the same format and size."""
        sturdy.check(self._lib, self._lib.sturdy_node_add_copy_pass(self._handle, _bytes(label), source, destination))

    def add_blit_pass(self, label, source, destination, linear_filter=False):
        """A blit (scales and converts format). The node must be GRAPHICS."""
        sturdy.check(self._lib, self._lib.sturdy_node_add_blit_pass(self._handle, _bytes(label), source, destination, int(linear_filter)))


class NodeType:
    """Subclass this, set `name`, and implement `describe` and `execute`; register it with `RenderGraph.register_node_type`."""

    name = ""

    def describe(self, decl, config):
        """Declares the node's pins, kind and requirements. Runs whenever a node of the type is added or its properties change; keep it a pure
        function of `config`."""

    def execute(self, node):
        """Declares the node's passes for one execution."""


@sturdy.SturdyNodeDescribeCallback
def _describe_trampoline(decl, config, user):
    entry = _lookup(user)
    if entry is None:
        return
    try:
        entry.payload.describe(Decl(entry.lib, decl), Config(entry.lib, config))
    except BaseException:  # noqa: BLE001
        _report("a node type's describe")


@sturdy.SturdyNodeExecuteCallback
def _execute_trampoline(context, user):
    entry = _lookup(user)
    if entry is None:
        return _CALLBACK_FAILED
    return _result_of("a node type's execute", lambda: entry.payload.execute(Execute(entry.lib, context)))


def _type_desc(lib, node_type, name):
    """The C description of a node type, and the key under which Python keeps it alive until the engine releases it."""
    key = _keep(lib, node_type)
    desc = sturdy.SturdyNodeTypeDesc()
    desc.struct_size = ctypes.sizeof(desc)
    desc.name = _bytes(name) if name else None
    desc.describe, desc.execute = _describe_trampoline, _execute_trampoline
    desc.user = key
    desc.release = _release_trampoline
    return desc, key


def _register(lib, node_type, name, call):
    desc, key = _type_desc(lib, node_type, name)
    result = call(ctypes.byref(desc))
    if result != _OK:
        _drop(key)  # a refused registration does not take the data
    sturdy.check(lib, result)


# ---- a standalone graph ---------------------------------------------------------------------------------------------------------------


@dataclass
class Report:
    outcome: Outcome
    scheduled_nodes: int = 0
    error_count: int = 0
    warning_count: int = 0
    queue_segments: int = 0
    placed_heaps: int = 0
    placed_textures: int = 0


class RenderGraph:
    """A standalone node graph bound to the engine's device. Use it as a context manager (or call `close()`) before the engine goes away.

    Without a device (a headless engine) the graph can be built, described and saved but not executed.
    """

    def __init__(self, lib, engine, *, placed_aliasing=False, gpu_timestamps=False, max_in_flight=2):
        self._lib = lib
        options = sturdy.SturdyRenderGraphOptions()
        sturdy.check(lib, lib.sturdy_render_graph_options_init(ctypes.byref(options)))
        options.placed_aliasing, options.gpu_timestamps, options.max_in_flight = int(placed_aliasing), int(gpu_timestamps), max_in_flight
        self._graph = sturdy.SturdyRenderGraph()
        sturdy.check(lib, lib.sturdy_render_graph_create(engine, ctypes.byref(options), ctypes.byref(self._graph)))

    def __enter__(self):
        return self

    def __exit__(self, *exc):
        self.close()
        return False

    def close(self):
        """Waits for what is in flight and destroys the graph; the engine then releases the Python data the graph's node types held."""
        if self._graph is not None:
            graph, self._graph = self._graph, None
            sturdy.check(self._lib, self._lib.sturdy_render_graph_release(graph))

    def _g(self):
        if self._graph is None:
            raise ValueError("the graph is closed")
        return self._graph

    def register_node_type(self, node_type):
        """Registers a `NodeType` (replacing a type of the same name)."""
        if not node_type.name:
            raise ValueError("a node type needs a name")
        _register(self._lib, node_type, node_type.name, lambda desc: self._lib.sturdy_render_graph_register_node_type(self._g(), desc))

    def node_types(self):
        text, result = _text(self._lib.sturdy_render_graph_node_types_json, self._g())
        sturdy.check(self._lib, result)
        return json.loads(text)

    def add_node(self, node_type, name):
        node = sturdy.SturdyRenderGraphNode()
        sturdy.check(self._lib, self._lib.sturdy_render_graph_add_node(self._g(), _bytes(node_type), _bytes(name), ctypes.byref(node)))
        return node

    def find_node(self, name):
        node = sturdy.SturdyRenderGraphNode()
        sturdy.check(self._lib, self._lib.sturdy_render_graph_find_node(self._g(), _bytes(name), ctypes.byref(node)))
        return node

    def remove_node(self, node):
        sturdy.check(self._lib, self._lib.sturdy_render_graph_remove_node(self._g(), node))

    def connect(self, from_node, from_pin, to_node, to_pin, temporal_frames=0):
        """Connects an output pin to an input pin; `temporal_frames` > 0 makes a feedback edge reading that many executions back."""
        edge = sturdy.SturdyRenderGraphEdge()
        sturdy.check(self._lib, self._lib.sturdy_render_graph_connect(self._g(), from_node, _bytes(from_pin), to_node, _bytes(to_pin), temporal_frames, ctypes.byref(edge)))
        return edge

    def disconnect(self, edge):
        sturdy.check(self._lib, self._lib.sturdy_render_graph_disconnect(self._g(), edge))

    def set(self, node, key, value):
        """Sets a node property: a bool, int, float, str, or a list of numbers."""
        lib, graph, key = self._lib, self._g(), _bytes(key)
        if isinstance(value, bool):
            result = lib.sturdy_render_graph_set_property_bool(graph, node, key, int(value))
        elif isinstance(value, int):
            result = lib.sturdy_render_graph_set_property_int(graph, node, key, value)
        elif isinstance(value, float):
            result = lib.sturdy_render_graph_set_property_double(graph, node, key, value)
        elif isinstance(value, str):
            result = lib.sturdy_render_graph_set_property_string(graph, node, key, _bytes(value))
        else:
            numbers = [float(v) for v in value]
            array = (ctypes.c_double * max(len(numbers), 1))(*numbers)
            result = lib.sturdy_render_graph_set_property_doubles(graph, node, key, array, len(numbers))
        sturdy.check(lib, result)

    def set_root(self, node, root=True):
        sturdy.check(self._lib, self._lib.sturdy_render_graph_set_root(self._g(), node, int(root)))

    def set_one_shot(self, node, one_shot=True):
        sturdy.check(self._lib, self._lib.sturdy_render_graph_set_one_shot(self._g(), node, int(one_shot)))

    def import_buffer(self, name, buffer, size):
        """Makes a buffer of yours (a `SturdyBuffer`) available to nodes under `name`."""
        sturdy.check(self._lib, self._lib.sturdy_render_graph_import_buffer(self._g(), _bytes(name), buffer, size))

    def execute(self, timeout_ms=0):
        """Compiles and executes the graph, waits up to `timeout_ms` (0 means 10 s) for the GPU, and reports how it ended."""
        raw = sturdy.SturdyRenderGraphResult()
        sturdy.check(self._lib, self._lib.sturdy_render_graph_execute(self._g(), timeout_ms, ctypes.byref(raw)))
        return Report(Outcome(raw.outcome), raw.scheduled_nodes, raw.error_count, raw.warning_count, raw.queue_segments, raw.placed_heaps, raw.placed_textures)

    def last_message(self):
        text, result = _text(self._lib.sturdy_render_graph_last_message, self._g())
        sturdy.check(self._lib, result)
        return text

    def diagnostics(self):
        text, result = _text(self._lib.sturdy_render_graph_diagnostics_json, self._g())
        sturdy.check(self._lib, result)
        return json.loads(text)

    def wait_pipelines(self, timeout_ms=0):
        """Waits for the shader and pipeline compiles nodes asked for; True when they all finished."""
        ready = ctypes.c_uint8(0)
        sturdy.check(self._lib, self._lib.sturdy_render_graph_wait_pipelines(self._g(), timeout_ms, ctypes.byref(ready)))
        return bool(ready.value)

    def exported_texture(self, name):
        """(`SturdyTexture`, width, height) of an exported output pin, named "<node>.<pin>"."""
        texture, width, height = sturdy.SturdyTexture(), ctypes.c_uint32(0), ctypes.c_uint32(0)
        sturdy.check(self._lib, self._lib.sturdy_render_graph_exported_texture(self._g(), _bytes(name), ctypes.byref(texture), ctypes.byref(width), ctypes.byref(height)))
        return texture, width.value, height.value

    def release_export(self, name):
        sturdy.check(self._lib, self._lib.sturdy_render_graph_release_export(self._g(), _bytes(name)))

    def describe(self):
        """The graph as a dict: revision, nodes (name, type, config, flags) and edges."""
        text, result = _text(self._lib.sturdy_render_graph_describe_json, self._g())
        sturdy.check(self._lib, result)
        return json.loads(text)

    def save(self):
        """The graph in the engine's versioned save format (a JSON string)."""
        text, result = _text(self._lib.sturdy_render_graph_save_json, self._g())
        sturdy.check(self._lib, result)
        return text

    def load(self, text):
        """Replaces the graph's contents with a saved one; node and edge handles from before are no longer valid."""
        sturdy.check(self._lib, self._lib.sturdy_render_graph_load_json(self._g(), _bytes(text)))


# ---- the engine's frame graph ---------------------------------------------------------------------------------------------------------


class FrameGraph:
    """The engine's own frame as nodes (`engine.<feature>`): inspect it, edit settings, remove features, add nodes, and replace a feature's
    implementation with a `NodeType` written in Python."""

    def __init__(self, lib, engine):
        self._lib, self._engine = lib, engine

    @property
    def installed(self):
        out = ctypes.c_uint8(0)
        sturdy.check(self._lib, self._lib.sturdy_frame_graph_installed(self._engine, ctypes.byref(out)))
        return bool(out.value)

    def install(self):
        """Makes the engine run its frames through the node graph."""
        sturdy.check(self._lib, self._lib.sturdy_frame_graph_install(self._engine))

    def uninstall(self):
        sturdy.check(self._lib, self._lib.sturdy_frame_graph_uninstall(self._engine))

    def rebuild(self):
        sturdy.check(self._lib, self._lib.sturdy_frame_graph_rebuild(self._engine))

    def sync_features(self):
        sturdy.check(self._lib, self._lib.sturdy_frame_graph_sync_features(self._engine))

    def describe(self):
        text, result = _text(self._lib.sturdy_frame_graph_describe_json, self._engine)
        sturdy.check(self._lib, result)
        return json.loads(text)

    def node_types(self):
        text, result = _text(self._lib.sturdy_frame_graph_node_types_json, self._engine)
        sturdy.check(self._lib, result)
        return json.loads(text)

    def register_node_type(self, node_type):
        if not node_type.name:
            raise ValueError("a node type needs a name")
        _register(self._lib, node_type, node_type.name, lambda desc: self._lib.sturdy_frame_graph_register_node_type(self._engine, desc))

    def replace_feature(self, feature, node_type):
        """Replaces a frame feature (`"bloom"`, `"tone_mapping"`, ...) with `node_type`; it keeps the feature's connections and its place in the order."""
        _register(self._lib, node_type, None, lambda desc: self._lib.sturdy_frame_graph_replace_feature(self._engine, _bytes(feature), desc))

    def insert_after(self, anchor, stage, node_type, name):
        sturdy.check(self._lib, self._lib.sturdy_frame_graph_insert_after(self._engine, _bytes(anchor), int(stage), _bytes(node_type), _bytes(name)))

    def remove_node(self, node):
        sturdy.check(self._lib, self._lib.sturdy_frame_graph_remove_node(self._engine, _bytes(node)))

    def remove_feature(self, feature):
        sturdy.check(self._lib, self._lib.sturdy_frame_graph_remove_feature(self._engine, _bytes(feature)))

    def connect(self, from_node, from_pin, to_node, to_pin):
        sturdy.check(self._lib, self._lib.sturdy_frame_graph_connect(self._engine, _bytes(from_node), _bytes(from_pin), _bytes(to_node), _bytes(to_pin)))

    def disconnect_input(self, node, pin):
        sturdy.check(self._lib, self._lib.sturdy_frame_graph_disconnect_input(self._engine, _bytes(node), _bytes(pin)))

    def set(self, node, key, value):
        """Edits a node's setting (a bool, int, float or str)."""
        lib, engine, node, key = self._lib, self._engine, _bytes(node), _bytes(key)
        if isinstance(value, bool):
            result = lib.sturdy_frame_graph_set_property_bool(engine, node, key, int(value))
        elif isinstance(value, int):
            result = lib.sturdy_frame_graph_set_property_int(engine, node, key, value)
        elif isinstance(value, float):
            result = lib.sturdy_frame_graph_set_property_double(engine, node, key, value)
        else:
            result = lib.sturdy_frame_graph_set_property_string(engine, node, key, _bytes(value))
        sturdy.check(lib, result)
