#!/usr/bin/env python3
"""Tests the hand-written Python layer over the render graph C ABI (`FFI/bindings/python/sturdy_graph.py`) without an engine.

A fake library plays the engine's part: it captures the C structs the wrapper builds, answers the calls, and invokes the callbacks the wrapper registered
exactly as the engine would (a describe callback with a declaration handle, a record callback with encoder handles, the release callback when the engine is
done). That checks the parts that are easy to get wrong across a C boundary: struct translation, callback trampolines, error handling, and that the Python
objects the engine holds are kept alive exactly until it releases them.

    python3 test_graph_wrapper.py            # exit code 0 when everything holds
"""

import ctypes
import io
import json
import sys
import unittest
from contextlib import redirect_stderr
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "bindings" / "python"))
import sturdy  # noqa: E402
import sturdy_graph as sg  # noqa: E402

OK = 0
INVALID_ARGUMENT = int(sturdy.SturdyResult.STURDY_ERROR_INVALID_ARGUMENT)
CALLBACK_FAILED = int(sturdy.SturdyResult.STURDY_ERROR_CALLBACK_FAILED)


def target(argument):
    """What a `ctypes.byref(x)` argument points at."""
    return argument._obj if hasattr(argument, "_obj") else argument


class FakeLibrary:
    """Enough of the engine for the wrapper: every function the tests reach, answering from the test's configuration."""

    def __init__(self):
        self.registered = []        # SturdyNodeTypeDesc copies
        self.frame_registered = []  # (feature or None, SturdyNodeTypeDesc)
        self.pins = []              # (name, SturdyNodePinDesc fields)
        self.decl_calls = []
        self.passes = []            # (kind, desc fields, record callback, user, release)
        self.calls = []
        self.fail = {}              # function name -> result code to return
        self.config = {"outputs": 3, "label": b"hello", "flag": True, "ratio": 2.5}
        self.released_graphs = []

    # -- helpers --
    def _result(self, name):
        self.calls.append(name)
        return self.fail.get(name, OK)

    def sturdy_last_error_message(self):
        return b"fake failure"

    def sturdy_last_error_trace_frame_count(self, count):
        target(count).value = 0
        return OK

    # -- graph --
    def sturdy_render_graph_options_init(self, options):
        target(options).struct_size = ctypes.sizeof(sturdy.SturdyRenderGraphOptions)
        return self._result("options_init")

    def sturdy_render_graph_create(self, engine, options, out_graph):
        self.options = target(options)
        target(out_graph).token = 42
        return self._result("create")

    def sturdy_render_graph_release(self, graph):
        # The engine drops everything the graph held: it releases each registered type's user data.
        for desc in self.registered:
            if desc.release and desc.user:
                desc.release(desc.user)
        self.released_graphs.append(graph.token)
        return self._result("release")

    def sturdy_render_graph_register_node_type(self, graph, desc):
        result = self._result("register")
        if result == OK:
            copy = sturdy.SturdyNodeTypeDesc()
            ctypes.memmove(ctypes.byref(copy), ctypes.byref(target(desc)), ctypes.sizeof(copy))
            self.registered.append(copy)
        return result

    def sturdy_render_graph_node_types_json(self, graph, buffer, capacity, length):
        return self._text(json.dumps(["rt.tlas_build", "mygame.fill"]), buffer, capacity, length)

    def _text(self, text, buffer, capacity, length):
        data = text.encode()
        target(length).value = len(data) + 1
        if buffer is not None:
            ctypes.memmove(buffer, data + b"\0", min(len(data) + 1, capacity))
        return OK

    def sturdy_render_graph_add_node(self, graph, node_type, name, out):
        self.last_added = (node_type, name)
        node = target(out)
        node.index, node.generation = 3, 1
        return self._result("add_node")

    def sturdy_render_graph_connect(self, graph, from_node, from_pin, to_node, to_pin, temporal, out_edge):
        self.last_connect = (from_node.index, from_pin, to_node.index, to_pin, temporal)
        target(out_edge).index = 9
        return self._result("connect")

    def _set(self, kind):
        def setter(graph, node, key, value, *rest):
            self.last_set = (kind, key, value if not rest else (value, rest))
            return self._result("set_" + kind)
        return setter

    def __getattr__(self, name):
        for kind in ("bool", "int", "double", "string", "doubles"):
            if name == f"sturdy_render_graph_set_property_{kind}":
                return self._set(kind)
        raise AttributeError(name)

    def sturdy_render_graph_execute(self, graph, timeout, out):
        result = target(out)
        result.outcome = int(sturdy.SturdyRenderGraphOutcome.STURDY_RENDER_GRAPH_OUTCOME_COMPLETE)
        result.scheduled_nodes, result.queue_segments, result.placed_heaps, result.placed_textures = 4, 2, 1, 2
        self.last_timeout = timeout
        return self._result("execute")

    def sturdy_render_graph_describe_json(self, graph, buffer, capacity, length):
        return self._text(json.dumps({"revision": 7, "nodes": [{"name": "fill", "type": "mygame.fill"}], "edges": []}), buffer, capacity, length)

    def sturdy_render_graph_load_json(self, graph, text):
        self.loaded = text
        return self._result("load")

    # -- decl / config / context --
    def sturdy_node_decl_set_kind(self, decl, kind):
        self.decl_calls.append(("kind", decl.token, kind))
        return self._result("decl_kind")

    def sturdy_node_decl_add_pin(self, decl, pin):
        raw = target(pin)
        self.pins.append({field: getattr(raw, field) for field, _ in sturdy.SturdyNodePinDesc._fields_})
        return self._result("add_pin")

    def sturdy_node_config_int(self, config, key, fallback, out):
        target(out).value = self.config.get(key.decode(), fallback)
        return OK

    def sturdy_node_config_bool(self, config, key, fallback, out):
        target(out).value = int(self.config.get(key.decode(), fallback))
        return OK

    def sturdy_node_config_double(self, config, key, fallback, out):
        target(out).value = float(self.config.get(key.decode(), fallback))
        return OK

    def sturdy_node_config_string(self, config, key, buffer, capacity, length):
        return self._text(self.config.get(key.decode(), b"").decode(), buffer, capacity, length)

    def sturdy_node_pin_texture(self, context, pin, out):
        target(out).index = 5
        return self._result("pin_texture")

    def sturdy_node_add_compute_pass(self, context, desc, record, user, release):
        result = self._result("add_compute")
        raw = target(desc)
        fields = {"label": raw.label, "sampled": raw.sampled_texture_count, "storage": raw.storage_texture_count, "buffers": raw.buffer_count,
                  "raw_encoder": raw.raw_encoder, "side_effect": raw.side_effect, "first_storage": (raw.storage_textures[0].texture.index, raw.storage_textures[0].read, raw.storage_textures[0].write) if raw.storage_texture_count else None}
        if result == OK:
            self.passes.append(("compute", fields, record, user.value, release))
        return result

    def sturdy_node_add_render_pass(self, context, desc, record, user, release):
        result = self._result("add_render")
        raw = target(desc)
        fields = {"label": raw.label, "colors": raw.color_attachment_count, "area": (raw.render_area_x, raw.render_area_y, raw.render_area_width, raw.render_area_height),
                  "clear": tuple(raw.color_attachments[0].clear_color) if raw.color_attachment_count else None, "depth": bool(raw.depth_attachment)}
        if result == OK:
            self.passes.append(("render", fields, record, user.value, release))
        return result

    def sturdy_node_record_texture(self, record, texture, out, view):
        target(out).id, target(view).id = 700 + texture.index, 800 + texture.index
        return OK

    def sturdy_node_record_adopt_bind_group(self, record, bind_group):
        self.adopted = bind_group.id
        return OK

    # -- frame graph --
    def sturdy_frame_graph_replace_feature(self, engine, feature, desc):
        result = self._result("replace_feature")
        if result == OK:
            copy = sturdy.SturdyNodeTypeDesc()
            ctypes.memmove(ctypes.byref(copy), ctypes.byref(target(desc)), ctypes.sizeof(copy))
            self.frame_registered.append((feature, copy))
        return result

    def sturdy_frame_graph_insert_after(self, engine, anchor, stage, node_type, name):
        self.last_insert = (anchor, stage, node_type, name)
        return OK


class Fill(sg.NodeType):
    """A node type the way an application would write one."""
    name = "mygame.fill"

    def __init__(self):
        self.describe_args = None
        self.record_calls = []

    def describe(self, decl, config):
        self.describe_args = (config.int("outputs", 1), config.string("label"), config.bool("flag"), config.float("ratio"))
        decl.set_kind(sg.NodeKind.COMPUTE)
        decl.add_pin(sg.Pin.input("color").access(sg.Access.SAMPLED_READ).optional())
        decl.add_pin(sg.Pin.output("out").texture(9, 256, 128, usage=0b10100).access(sg.Access.STORAGE_WRITE).exported().semantic("sturdy.render.fill")
                     .persistent(history_depth=2).no_aliasing())
        decl.add_pin(sg.Pin.output("scene").acceleration_structure(True, 4096))

    def execute(self, node):
        out = node.pin_texture("out")
        node.add_compute_pass("fill", self.record, storage=[(out, False, True)], side_effect=True)

    def record(self, record, encoders):
        texture, view = record.texture(sturdy.SturdyNodeTexture(index=5))
        record.adopt_bind_group(sturdy.SturdyBindGroup(id=99))
        self.record_calls.append((texture.id, view.id, encoders.encoder.token, None if encoders.pass_ is None else encoders.pass_.token))


class GraphWrapperTest(unittest.TestCase):
    def setUp(self):
        self.lib = FakeLibrary()
        self.engine = sturdy.SturdyEngine(token=1)
        self.baseline = sg.live_user_data()

    def tearDown(self):
        self.assertEqual(sg.live_user_data(), self.baseline, "every Python object the engine held was released")

    def graph(self):
        return sg.RenderGraph(self.lib, self.engine, placed_aliasing=True, max_in_flight=3)

    def test_options_reach_the_engine(self):
        with self.graph():
            pass
        self.assertEqual((self.lib.options.placed_aliasing, self.lib.options.gpu_timestamps, self.lib.options.max_in_flight), (1, 0, 3))
        self.assertEqual(self.lib.released_graphs, [42])

    def test_describe_callback_translates_pins_and_config(self):
        node = Fill()
        with self.graph() as graph:
            graph.register_node_type(node)
            desc = self.lib.registered[0]
            self.assertEqual(desc.name, b"mygame.fill")
            self.assertEqual(desc.struct_size, ctypes.sizeof(sturdy.SturdyNodeTypeDesc))
            desc.describe(sturdy.SturdyNodeDecl(token=11), sturdy.SturdyNodeConfig(token=12), desc.user)
            self.assertEqual(node.describe_args, (3, "hello", True, 2.5))
            self.assertEqual(self.lib.decl_calls, [("kind", 11, int(sg.NodeKind.COMPUTE))])
            color, out, scene = self.lib.pins
            self.assertEqual((color["name"], color["direction"], color["optional"], color["access"]), (b"color", 0, 1, 0))
            self.assertEqual((out["name"], out["direction"], out["exported"], out["resource_kind"], out["format"], out["width"], out["height"]), (b"out", 1, 1, 0, 9, 256, 128))
            self.assertEqual((out["texture_usage"], out["semantic"], out["lifetime"], out["history_depth"], out["alias_forbidden"], out["access"]), (0b10100, b"sturdy.render.fill", 1, 2, 1, 2))
            self.assertEqual((scene["resource_kind"], scene["top_level"], scene["buffer_size"]), (2, 1, 4096))
            self.assertTrue(all(p["struct_size"] == ctypes.sizeof(sturdy.SturdyNodePinDesc) for p in self.lib.pins))
        self.assertEqual(self.lib.released_graphs, [42])

    def test_execute_declares_passes_and_record_runs_with_encoders(self):
        node = Fill()
        with self.graph() as graph:
            graph.register_node_type(node)
            desc = self.lib.registered[0]
            self.assertEqual(desc.execute(sturdy.SturdyNodeContext(token=21), desc.user), OK)
            kind, fields, record, user, release = self.lib.passes[0]
            self.assertEqual((kind, fields["label"], fields["storage"], fields["first_storage"], fields["side_effect"], fields["raw_encoder"]), ("compute", b"fill", 1, (5, 0, 1), 1, 0))
            # The engine records later, on its own thread, after `execute` returned: Python still has the closure.
            before = sg.live_user_data()
            self.assertEqual(record(sturdy.SturdyNodeRecord(token=31), sturdy.SturdyCommandEncoder(token=32), sturdy.SturdyComputePassEncoder(token=33), user), OK)
            self.assertEqual(node.record_calls, [(705, 805, 32, 33)])
            self.assertEqual(self.lib.adopted, 99)
            self.assertEqual(sg.live_user_data(), before)
            release(user)  # the engine is done with the pass
            self.assertEqual(sg.live_user_data(), before - 1)

    def test_raw_encoder_pass_has_no_pass_handle(self):
        seen = []

        class Raw(sg.NodeType):
            name = "mygame.raw"

            def execute(self, node):
                node.add_compute_pass("raw", lambda record, encoders: seen.append(encoders.pass_), raw_encoder=True)

        with self.graph() as graph:
            graph.register_node_type(Raw())
            desc = self.lib.registered[0]
            desc.execute(sturdy.SturdyNodeContext(token=1), desc.user)
            _, fields, record, user, release = self.lib.passes[0]
            self.assertEqual(fields["raw_encoder"], 1)
            record(sturdy.SturdyNodeRecord(token=1), sturdy.SturdyCommandEncoder(token=2), sturdy.SturdyComputePassEncoder(token=0), user)
            self.assertEqual(seen, [None])
            release(user)

    def test_render_pass_translation(self):
        class Draw(sg.NodeType):
            name = "mygame.draw"

            def execute(self, node):
                target_texture = node.pin_texture("out")
                node.add_render_pass("draw", lambda record, pass_: None, width=64, height=32, x=1, y=2,
                                     colors=[sg.ColorAttachment(target_texture, clear_color=(0.25, 0.5, 0.75, 1.0))],
                                     depth=sg.DepthAttachment(target_texture))

        with self.graph() as graph:
            graph.register_node_type(Draw())
            desc = self.lib.registered[0]
            desc.execute(sturdy.SturdyNodeContext(token=1), desc.user)
            kind, fields, record, user, release = self.lib.passes[0]
            self.assertEqual((kind, fields["colors"], fields["area"], fields["clear"], fields["depth"]), ("render", 1, (1, 2, 64, 32), (0.25, 0.5, 0.75, 1.0), True))
            self.assertEqual(record(sturdy.SturdyNodeRecord(token=1), sturdy.SturdyRenderPassEncoder(token=77), user), OK)
            release(user)

    def test_exceptions_never_cross_into_the_engine(self):
        class Broken(sg.NodeType):
            name = "mygame.broken"

            def describe(self, decl, config):
                raise RuntimeError("describe blew up")

            def execute(self, node):
                node.add_compute_pass("p", lambda record, encoders: 1 / 0)
                raise ValueError("execute blew up")

        with self.graph() as graph:
            graph.register_node_type(Broken())
            desc = self.lib.registered[0]
            errors = io.StringIO()
            with redirect_stderr(errors):
                desc.describe(sturdy.SturdyNodeDecl(token=1), sturdy.SturdyNodeConfig(token=1), desc.user)  # swallowed, reported
                self.assertEqual(desc.execute(sturdy.SturdyNodeContext(token=1), desc.user), CALLBACK_FAILED)
                _, _, record, user, release = self.lib.passes[0]
                self.assertEqual(record(sturdy.SturdyNodeRecord(token=1), sturdy.SturdyCommandEncoder(token=1), sturdy.SturdyComputePassEncoder(token=1), user), CALLBACK_FAILED)
            report = errors.getvalue()
            self.assertIn("describe blew up", report)
            self.assertIn("execute blew up", report)
            self.assertIn("ZeroDivisionError", report)
            release(user)

    def test_a_refused_registration_or_pass_does_not_leak(self):
        with self.graph() as graph:
            self.lib.fail["register"] = INVALID_ARGUMENT
            with self.assertRaises(sturdy.SturdyError) as caught:
                graph.register_node_type(Fill())
            self.assertEqual(caught.exception.result, INVALID_ARGUMENT)
            self.assertEqual(sg.live_user_data(), self.baseline, "the refused type's Python data is dropped at once")
            del self.lib.fail["register"]

            graph.register_node_type(Fill())
            desc = self.lib.registered[0]
            self.lib.fail["add_compute"] = INVALID_ARGUMENT
            before = sg.live_user_data()
            with redirect_stderr(io.StringIO()):
                code = desc.execute(sturdy.SturdyNodeContext(token=1), desc.user)
            # The engine's refusal is raised inside `execute`, which the trampoline answers with the engine's own code instead of letting it cross the
            # boundary; the refused pass's closure must not have been kept.
            self.assertEqual(code, INVALID_ARGUMENT)
            self.assertEqual(sg.live_user_data(), before)
        self.assertEqual(self.lib.released_graphs, [42])

    def test_graph_editing_and_properties(self):
        with self.graph() as graph:
            node = graph.add_node("mygame.fill", "fill")
            self.assertEqual((node.index, node.generation), (3, 1))
            self.assertEqual(self.lib.last_added, (b"mygame.fill", b"fill"))
            edge = graph.connect(node, "out", node, "color", temporal_frames=2)
            self.assertEqual(edge.index, 9)
            self.assertEqual(self.lib.last_connect, (3, b"out", 3, b"color", 2))
            graph.set(node, "flag", True)
            self.assertEqual(self.lib.last_set[:2], ("bool", b"flag"))  # a bool is a bool, not an int
            graph.set(node, "outputs", 3)
            self.assertEqual(self.lib.last_set, ("int", b"outputs", 3))
            graph.set(node, "ratio", 0.5)
            self.assertEqual(self.lib.last_set, ("double", b"ratio", 0.5))
            graph.set(node, "label", "text")
            self.assertEqual(self.lib.last_set, ("string", b"label", b"text"))
            graph.set(node, "transforms", [1, 0, 0, 0])
            self.assertEqual(self.lib.last_set[:2], ("doubles", b"transforms"))
            self.assertEqual(graph.node_types(), ["rt.tlas_build", "mygame.fill"])
            self.assertEqual(graph.describe()["nodes"][0]["type"], "mygame.fill")
            report = graph.execute(timeout_ms=1234)
            self.assertEqual((report.outcome, report.scheduled_nodes, report.queue_segments, report.placed_heaps, report.placed_textures), (sg.Outcome.COMPLETE, 4, 2, 1, 2))
            self.assertEqual(self.lib.last_timeout, 1234)
            graph.load("{}")
            self.assertEqual(self.lib.loaded, b"{}")

    def test_engine_errors_become_exceptions_and_a_closed_graph_refuses(self):
        graph = self.graph()
        self.lib.fail["add_node"] = INVALID_ARGUMENT
        with self.assertRaises(sturdy.SturdyError) as caught:
            graph.add_node("x", "y")
        self.assertIn("fake failure", str(caught.exception))
        graph.close()
        graph.close()  # closing twice is harmless
        self.assertEqual(self.lib.released_graphs, [42])
        with self.assertRaises(ValueError):
            graph.describe()

    def test_frame_graph_replace_feature_has_no_name_of_its_own(self):
        frame = sg.FrameGraph(self.lib, self.engine)
        frame.replace_feature("tone_mapping", Fill())
        feature, desc = self.lib.frame_registered[0]
        self.assertEqual(feature, b"tone_mapping")
        self.assertFalse(desc.name, "a replacement takes the feature's name, not its own")
        frame.insert_after("bloom", sg.FrameStage.POST, "mygame.fill", "after_bloom")
        self.assertEqual(self.lib.last_insert, (b"bloom", 1, b"mygame.fill", b"after_bloom"))
        desc.release(desc.user)  # the engine is done with the replacement

    def test_a_nameless_type_is_refused_before_the_engine_sees_it(self):
        class Nameless(sg.NodeType):
            pass

        with self.graph() as graph, self.assertRaises(ValueError):
            graph.register_node_type(Nameless())
        self.assertEqual(self.lib.registered, [])


if __name__ == "__main__":
    unittest.main(verbosity=1)
