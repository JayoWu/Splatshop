"""Drive the compiled C++ session through a deterministic Chat Completions endpoint."""
import json
import os
import subprocess
import sys
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer


class Fixture(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def stream(self, prompt, messages):
        if prompt == "first":
            self.server.first_socket = self.connection
        if prompt == "second":
            assert self.connection is self.server.first_socket
            assert messages[-2] == {"role": "assistant", "content": "first reply"}
        if prompt == "recovered":
            assert self.connection is not self.server.first_socket
            assert "cut" not in [m.get("content") for m in messages]
        if prompt == "fresh":
            assert len(messages) == 2 and messages[0]["role"] == "system"

        def chunk(piece, finish=None):
            data = {"choices": [{"delta": {"content": piece}, "finish_reason": finish}]}
            return ("data: " + json.dumps(data) + "\r\n\r\n").encode()

        start = chunk(prompt)
        end = b"" if prompt == "cut" else chunk(" reply", "stop") + b"data: [DONE]\n\n"
        self.send_response(200)
        self.send_header("Content-Type", "text/event-stream; charset=utf-8")
        chunked = prompt == "first"
        if chunked:
            self.send_header("Transfer-Encoding", "chunked")
        else:
            self.send_header("Content-Length", str(len(start) + len(end)))
        self.end_headers()
        def write(data):
            if chunked:
                data = f"{len(data):x}\r\n".encode() + data + b"\r\n"
            self.wfile.write(data)
        write(start[:12])
        write(start[12:])
        self.wfile.flush()
        if end:
            time.sleep(.3 if prompt in ("first", "cancel-stream") else .02)
            try:
                write(end)
                if chunked:
                    write(b"")
            except (ConnectionResetError, ConnectionAbortedError, BrokenPipeError):
                assert prompt == "cancel-stream"

    def send(self, payload):
        if self.headers.get("Authorization") != "Bearer fixture-only":
            self.send_error(401)
            return
        data = json.dumps(payload).encode()
        self.send_response(200)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)

    def do_GET(self):
        assert self.path == "/v1/models"
        self.send({"data": [{"id": "fixture"}]})

    def do_POST(self):
        assert self.path == "/v1/chat/completions"
        body = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        assert body["model"] == "fixture"
        assert body["stream"] is True
        prompt = [m["content"] for m in body["messages"]
                  if m["role"] == "user" and isinstance(m.get("content"), str)][-1]
        if prompt in ("first", "second", "cut", "recovered", "cancel-stream", "fresh"):
            return self.stream(prompt, body["messages"])
        if prompt in ("chat", "all"):
            if prompt == "chat":
                assert "tools" not in body
            else:
                assert len(body["tools"]) == 11
            self.send({"choices": [{"message": {"role": "assistant", "content": "mode ok"}}]})
            return
        if prompt.startswith("选中这个车，把周围环境删掉"):
            assert "review_selection_views" in {t["function"]["name"] for t in body["tools"]}
            calls = [
                ("editor_state", {}), ("viewport_capture", {}), ("selector_preview", {}),
                ("selector_state", {}), ("viewport_capture", {}),
                ("selector_finish", {"action": "replace"}), ("review_selection_views", {"id": 5}),
                ("selection_keep", {"id": 5, "expectedSelected": 20, "expectedLive": 150,
                                    "expectedSignature": "mask-a"})]
            results = [m for m in body["messages"] if m["role"] == "tool"]
            if len(results) >= 7:
                assert "拒绝" not in prompt
                urls = [part["image_url"]["url"] for m in body["messages"] if isinstance(m.get("content"), list)
                        for part in m["content"] if part["type"] == "image_url"]
                assert urls[-2:] == ["data:image/jpeg;base64,YWJj", "data:image/jpeg;base64,eHl6"]
                report = json.loads(results[6]["content"])
                assert report["keep"]["expectedSignature"] == "mask-a"
                calls[7][1]["reviewToken"] = report["keep"]["reviewToken"]
            if len(results) == len(calls):
                msg = {"role": "assistant", "content": "vision ok"}
            else:
                name, args = calls[len(results)]
                msg = {"role": "assistant", "content": None, "tool_calls": [{"id": f"call_{len(results)}",
                       "type": "function", "function": {"name": name, "arguments": json.dumps(args)}}]}
            self.send({"choices": [{"message": msg}]})
            return
        if prompt == "batch":
            if body["messages"][-1]["role"] == "tool":
                assert json.loads(body["messages"][-1]["content"]) == {"changed": True}
                msg = {"role": "assistant", "content": "batch ok"}
            else:
                ops = [{"name": "layer_lock", "arguments": {}} for _ in range(2)]
                msg = {"role": "assistant", "content": None, "tool_calls": [{
                    "id": "batch_call", "type": "function", "function": {
                        "name": "editor_transaction", "arguments": json.dumps({"commands": ops})}}]}
            self.send({"choices": [{"message": msg}]})
            return
        names = {t["function"]["name"] for t in body["tools"]}
        assert names == {"editor_state", "find_editor_tools", "call_editor_tool"}, names
        # Declined or stopped prompts must not carry over to the next request.
        assert len([m for m in body["messages"] if m["role"] == "user" and isinstance(m["content"], str)]) == 1
        calls = [
            ("editor_state", {}),
            ("find_editor_tools", {"group": "render"}),
            ("call_editor_tool", {"name": "render_set", "arguments": {}}),
            ("find_editor_tools", {"group": "depth_capture_measure"}),
            ("call_editor_tool", {"name": "viewport_capture", "arguments": {}}),
            ("call_editor_tool", {"name": "depth_capture", "arguments": {}})]
        results = [m for m in body["messages"] if m["role"] == "tool"]
        if len(results) == len(calls):
            assert json.loads(results[0]["content"]) == {"layers": 7}
            assert [t["name"] for t in json.loads(results[1]["content"])] == ["render_set"]
            assert json.loads(results[2]["content"]) == {"grid": False}
            assert {t["name"] for t in json.loads(results[3]["content"])} == {"viewport_capture","depth_capture"}
            urls = [part["image_url"]["url"] for m in body["messages"] if isinstance(m.get("content"), list)
                    for part in m["content"] if part["type"] == "image_url"]
            assert urls == ["data:image/jpeg;base64,YWJj", "data:image/png;base64,ZGVm"]
            msg = {"role": "assistant", "content": "success"}
        else:
            name, args = calls[len(results)]
            msg = {"role": "assistant", "content": None, "tool_calls": [{"id": f"call_{len(results)}",
                   "type": "function", "function": {"name": name, "arguments": json.dumps(args)}}]}
        self.send({"choices": [{"message": msg}]})


if __name__ == "__main__":
    with ThreadingHTTPServer(("127.0.0.1", 0), Fixture) as server:
        threading.Thread(target=server.serve_forever, daemon=True).start()
        try:
            env = dict(os.environ, OPENAI_API_KEY="never-send-this", SPLATSHOP_PYTHON=sys.executable)
            subprocess.run([sys.argv[1], f"http://127.0.0.1:{server.server_port}/v1"], env=env,
                           timeout=32, check=True)
        finally:
            server.shutdown()
