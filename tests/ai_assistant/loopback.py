"""Drive the compiled C++ session through a deterministic Chat Completions endpoint."""
import json
import os
import subprocess
import sys
import threading
from http.server import BaseHTTPRequestHandler, HTTPServer


class Fixture(BaseHTTPRequestHandler):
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
        prompt = [m["content"] for m in body["messages"]
                  if m["role"] == "user" and isinstance(m.get("content"), str)][-1]
        if prompt in ("chat", "all"):
            if prompt == "chat":
                assert "tools" not in body
            else:
                assert len(body["tools"]) == 10
            self.send({"choices": [{"message": {"role": "assistant", "content": "mode ok"}}]})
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
    with HTTPServer(("127.0.0.1", 0), Fixture) as server:
        threading.Thread(target=server.serve_forever, daemon=True).start()
        try:
            env = dict(os.environ, OPENAI_API_KEY="never-send-this", SPLATSHOP_PYTHON=sys.executable)
            subprocess.run([sys.argv[1], f"http://127.0.0.1:{server.server_port}/v1"], env=env,
                           timeout=32, check=True)
        finally:
            server.shutdown()
