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
        assert len(body["tools"]) == 3
        # Declined or stopped prompts must not carry over to the next request.
        assert len([m for m in body["messages"] if m["role"] == "user" and isinstance(m["content"], str)]) == 1
        tools = ["editor_state", "render_set", "viewport_capture"]
        results = [m for m in body["messages"] if m["role"] == "tool"]
        if len(results) == 3:
            assert json.loads(results[0]["content"]) == {"layers": 7}
            assert json.loads(results[1]["content"]) == {"grid": False}
            url = body["messages"][-1]["content"][0]["image_url"]["url"]
            assert url == "data:image/jpeg;base64,YWJj"
            msg = {"role": "assistant", "content": "success"}
        else:
            name = tools[len(results)]
            msg = {"role": "assistant", "content": None, "tool_calls": [{"id": name,
                   "type": "function", "function": {"name": name, "arguments": "{}"}}]}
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
