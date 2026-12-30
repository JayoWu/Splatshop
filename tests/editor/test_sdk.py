"""Exercise the Python SDK against a local HTTP fixture. No credentials or GPU required."""
import base64
from http.server import BaseHTTPRequestHandler, HTTPServer
import json
import os
from pathlib import Path
import sys
import threading
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "python"))
from splatshop import Editor, EditorError, Job

TOKEN = "fixture-" * 5


def result(**fields):
    return {"result": {"structuredContent": fields, "isError": False}}


class Fixture(BaseHTTPRequestHandler):
    def log_message(self, *args):
        pass

    def do_POST(self):
        message = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        self.server.calls.append((message["method"], message["params"]))
        if self.path != "/mcp" or self.headers.get("Host") != f"127.0.0.1:{self.server.server_port}":
            self.send_error(404)
            return
        if self.headers.get("Authorization") != "Bearer " + TOKEN:
            self.send_error(401)
            return
        if not self.server.replies:
            self.send_error(500)
            return
        reply = self.server.replies.pop(0)
        if isinstance(reply, int):
            self.send_response(reply)
            self.send_header("Location", "/unexpected")
            self.end_headers()
            return
        data = json.dumps({"jsonrpc": "2.0", "id": message["id"], **reply}).encode()
        self.send_response(200)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)


class SdkTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.server = HTTPServer(("127.0.0.1", 0), Fixture)
        cls.thread = threading.Thread(target=cls.server.serve_forever, args=(.02,), daemon=True)
        cls.thread.start()

    @classmethod
    def tearDownClass(cls):
        cls.server.shutdown()
        cls.server.server_close()
        cls.thread.join()

    def setUp(self):
        self.server.calls = self.calls = []
        self.server.replies = self.replies = []
        self.editor = Editor(port=self.server.server_port, token=TOKEN)

    def test_discovery_and_image(self):
        data = b"\xff\xd8fixture\xff\xd9"
        tools = [{"name": "viewport_capture"}]
        self.replies.extend([{"result": {"tools": tools}},
                             {"result": {"content": [{"type": "image", "mimeType": "image/jpeg",
                                                     "data": base64.b64encode(data).decode()}]}}])
        with patch.dict(os.environ, SPLATSHOP_MCP_PORT=str(self.server.server_port),
                        SPLATSHOP_MCP_TOKEN=TOKEN):
            editor = Editor()
            self.assertEqual(editor.tools(), tools)
            self.assertEqual(editor.capture(800), data)
        self.assertEqual(self.calls, [("tools/list", {}), ("tools/call", {
            "name": "viewport_capture", "arguments": {"maxSide": 800}})])

    def test_auth_and_no_replay_or_redirect(self):
        with patch.dict(os.environ, SPLATSHOP_MCP_TOKEN=""), \
                patch.object(Path, "read_text", return_value=TOKEN + "\n"):
            client = Editor(port=self.server.server_port)
        self.replies.extend([302, 503, {"id": 999}])
        for pattern in ("302", "503", "Unexpected editor reply"):
            with self.assertRaisesRegex(EditorError, pattern):
                client.undo()
        self.assertEqual(len(self.calls), 3)
        with self.assertRaisesRegex(EditorError, "authorization"):
            Editor(port=self.server.server_port, token="wrong" * 8).state()
        with self.assertRaises(EditorError):
            Editor(token=TOKEN + "\r\nInjected: header")

    def test_protocol_errors_and_invalid_input(self):
        self.replies.extend([{"error": {"message": "unknown method " + TOKEN}},
                             {"result": {"isError": True, "content": [{"type": "text", "text": "locked"}]}},
                             {"result": {}}, {"result": {"content": [{"type": "image",
                                "mimeType": "image/jpeg", "data": "*"}]}}])
        with self.assertRaisesRegex(EditorError, "unknown method") as error:
            self.editor.state()
        self.assertNotIn(TOKEN, str(error.exception))
        with self.assertRaisesRegex(EditorError, "locked"):
            self.editor.layer_set(4, visible=False)
        with self.assertRaisesRegex(EditorError, "structured"):
            self.editor.state()
        with self.assertRaisesRegex(EditorError, "JPEG"):
            self.editor.capture()
        with self.assertRaisesRegex(EditorError, "256 KiB"):
            self.editor.call("layer_rename", name="X" * (256 * 1024))
        with self.assertRaises(ValueError):
            self.editor.camera_set(yaw=float("nan"))
        self.assertEqual(len(self.calls), 4)

    def test_import_tracks_id_and_camera_restores_after_exception(self):
        layer = {"id": 4, "selected": True, "loading": True}
        loaded = dict(layer, selected=False, loading=False)
        camera = {"target": [0, 1, 2], "yaw": 0.1, "pitch": -0.5, "radius": 5}
        self.replies.extend([result(layers=[layer]),
                             result(scene={"layers": [dict(layer, id=5), loaded]}),
                             result(camera=dict(camera, fovY=47)), result(yaw=1.1),
                             result(fovY=51), result(fovY=47)])
        self.assertEqual(self.editor.import_scene("卡车.ply", poll_interval=.001), loaded)
        self.assertEqual(self.calls[0][1]["arguments"], {"path": "卡车.ply"})
        with self.assertRaisesRegex(ValueError, "aborted"):
            with self.editor.preserve_camera():
                self.editor.camera_set(yaw=1.1)
                raise ValueError("aborted")
        self.assertEqual(self.calls[-2][1], {"name": "camera_set", "arguments": camera})
        self.assertEqual(self.calls[-1][1], {"name": "camera_fov", "arguments": {"degrees": 47}})

    def test_spatial_selection_and_render_backends(self):
        backends = [{"id": "example", "available": True, "supports": {"selectionEvidence": True}}]
        self.replies.extend([result(render={"backends": backends}), result(renderer="example"),
                             result(selected=1), result(selected=2), result(selected=3)])
        self.assertEqual(self.editor.render_backends(), backends)
        self.assertEqual(self.editor.set_renderer("example")["renderer"], "example")
        self.editor.select_rectangle(4, (0, 0, 1, .6))
        self.editor.select_brush(4, [(40, 50)], 10, "add", units="pixels",
                                 intersection="border", min_splat_size_px=2)
        self.editor.select_sphere(4, (1, 2, 3), .25)
        self.assertEqual([c[1]["name"] for c in self.calls],
                         ["editor_state", "render_set", "select_rectangle", "select_brush", "select_sphere"])
        self.assertEqual(self.calls[2][1]["arguments"]["intersection"], "center")
        self.assertEqual(self.calls[3][1]["arguments"],
                         dict(id=4, points=[[40, 50]], radiusPx=10, mode="add", units="pixels",
                              intersection="border", minSplatSizePx=2))
        self.assertEqual(self.calls[4][1]["arguments"]["center"], [1, 2, 3])

    def test_transaction_snapshot_and_commit(self):
        self.replies.append(result(label="Truck", changed=True, results=[{"selected": 19}, {}]))
        center = [0, 0, 0]
        with self.editor.transaction("Truck") as tx:
            tx.call("select_box", id=4, center=center, size=[5, 1, 2])
            center[1] = 100
            tx.call("layer_rename", id=4, name="Truck")
            self.assertIsNone(tx.result)
            self.assertFalse(self.calls)
        self.assertTrue(tx.result["changed"])
        self.assertEqual(tx.result["results"][0]["selected"], 19)
        self.assertEqual(self.calls, [("tools/call", {"name": "editor_transaction", "arguments": {
            "label": "Truck", "commands": [
                {"name": "select_box", "arguments": {"id": 4, "center": [0, 0, 0], "size": [5, 1, 2]}},
                {"name": "layer_rename", "arguments": {"id": 4, "name": "Truck"}}]}})])
        with self.assertRaisesRegex(EditorError, "closed"):
            tx.call("selection_clear")

    def test_typed_operations_preserve_explicit_zero_and_false(self):
        self.replies.extend([result(), result(), result(selected=3), result(selected=3)])
        self.editor.layer_set(7, visible=False)
        self.editor.camera_set(yaw=0, frameLayer=7)
        self.editor.select_box(7, (0, 1, 2), (3, 4, 5), degrees=(0, 15, 20))
        self.assertEqual(self.editor.selection_state(7)["selected"], 3)
        self.assertEqual([params for _, params in self.calls], [
            {"name": "layer_set", "arguments": {"id": 7, "visible": False}},
            {"name": "camera_set", "arguments": {"yaw": 0, "frameLayer": 7}},
            {"name": "select_box", "arguments": {"id": 7, "mode": "replace", "center": [0, 1, 2],
                                                  "size": [3, 4, 5], "degrees": [0, 15, 20]}},
            {"name": "selection_state", "arguments": {"id": 7}}])

    def test_discard_on_error_and_no_bypass(self):
        with self.assertRaisesRegex(ValueError, "aborted"):
            with self.editor.transaction() as tx:
                tx.call("layer_rename", id=4, name="Truck")
                for method in (self.editor.undo, self.editor.capture, self.editor.tools,
                               Job(self.editor, 1).cancel):
                    with self.assertRaisesRegex(EditorError, "tx.call"):
                        method()
                with self.assertRaisesRegex(EditorError, "Nested"):
                    with self.editor.transaction():
                        self.fail("nested transaction entered")
                with self.assertRaisesRegex(EditorError, "Nested"):
                    tx.call("editor_transaction", commands=[])
                raise ValueError("aborted")
        with self.editor.transaction() as noop:
            pass
        self.assertFalse(noop.result["changed"])
        self.assertFalse(self.calls)
        self.replies.append(result(undoSteps=1))
        self.assertEqual(self.editor.redo()["undoSteps"], 1)

    def test_jobs(self):
        done = {"id": 13, "status": "succeeded", "result": {"ready": True}}
        self.replies.extend([result(id=13), result(id=13, status="running", progress=.25),
                             result(**done), result(jobs=[done]), result(id=14, status="cancelling"),
                             result(id=14, status="cancelled"), result(id=15, status="failed", message="stale")])
        job = self.editor.start_job("mesh_proxy_build", source="selection")
        self.assertEqual(self.calls[0][1]["arguments"], {"name": "mesh_proxy_build", "arguments": {
            "source": "selection"}})
        self.assertEqual(job.id, 13)
        self.assertEqual(job.wait(poll_interval=.001), done)
        self.assertEqual(self.editor.jobs(), [done])
        other = Job(self.editor, 14)
        self.assertEqual(other.cancel()["status"], "cancelling")
        with self.assertRaisesRegex(EditorError, "cancelled"):
            other.wait()
        with self.assertRaisesRegex(EditorError, "stale"):
            Job(self.editor, 15).wait()

    @patch("splatshop.client.time")
    def test_wait_timeout_does_not_cancel(self, clock):
        clock.monotonic.side_effect = [0, 0, .5, 2]
        self.replies.append(result(id=7, status="running"))
        with patch("splatshop.transports.time", clock), self.assertRaises(TimeoutError):
            Job(self.editor, 7).wait(timeout=1, poll_interval=2)
        clock.sleep.assert_called_once_with(.5)
        self.assertEqual(self.calls, [("tools/call", {"name": "job_state", "arguments": {"id": 7}})])


if __name__ == "__main__":
    unittest.main()
