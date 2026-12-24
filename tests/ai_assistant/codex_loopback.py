"""Optional real Codex CLI smoke test. Run from the repo root, no credentials needed."""
import base64
import json
import os
from pathlib import Path
import sys
import tempfile
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import threading
import time
from unittest.mock import Mock, patch

sys.path.insert(0, "scripts/ai_assistant")
from codex_client import Codex


class Fixture(BaseHTTPRequestHandler):
    def do_POST(self):
        assert self.path == "/v1/responses" and not self.headers.get("Authorization")
        body = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        self.server.count += 1
        idx = self.server.count
        def event(name, **data):
            return ("event: "+name+"\ndata: "+json.dumps(dict(type=name, **data))+"\n\n").encode()
        response = {"id":f"resp_{idx}", "object":"response", "status":"in_progress","output":[]}
        head = event("response.created", response=response)
        if idx == 4:
            assert any(tool.get("name") == "viewport_capture" for tool in body["tools"])
            item = {"type": "function_call", "id": "fc_capture", "call_id": "call_capture",
                    "name": "viewport_capture", "arguments": ""}
            head += event("response.output_item.added", output_index=0, item=item)
            item["arguments"] = '{"maxSide":640}'
            tail = event("response.function_call_arguments.delta", item_id=item["id"],
                         output_index=0, delta=item["arguments"])
        else:
            if idx == 5:
                self.server.outputs = [v for v in body["input"] if v.get("type") == "function_call_output"]
            text = f"local answer {idx}"
            item = {"type": "message", "id": f"msg_{idx}", "role": "assistant", "content": []}
            head += event("response.output_item.added", output_index=0, item=item)
            head += event("response.output_text.delta", item_id=item["id"], output_index=0, content_index=0, delta="local ")
            tail = event("response.output_text.delta", item_id=item["id"], output_index=0, content_index=0, delta=text[6:])
            item["content"] = [{"type":"output_text","text":text}]
        tail += event("response.output_item.done", output_index=0, item=item)
        response.update(status="completed",output=[item])
        tail += event("response.completed", response=response)
        self.send_response(200)
        self.send_header("Content-Type","text/event-stream")
        self.send_header("Content-Length",str(len(head)+len(tail)))
        self.end_headers()
        self.wfile.write(head)
        self.wfile.flush()
        time.sleep(.18)
        self.wfile.write(tail)


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(dir=Path("build").resolve(),ignore_cleanup_errors=True) as root, \
         ThreadingHTTPServer(("127.0.0.1",0),Fixture) as server:
        server.count = 0
        threading.Thread(target=server.serve_forever,daemon=True).start()
        os.environ["CODEX_HOME"] = root
        Path(root,"config.toml").write_text(f"""
model_provider = "fixture"
model = "gpt-5.4"
[model_providers.fixture]
name = "Loopback fixture"
base_url = "http://127.0.0.1:{server.server_port}/v1"
wire_api = "responses"
requires_openai_auth = false
supports_websockets = false
request_max_retries = 0
stream_max_retries = 0
""")
        # Authentication is mocked only for this local provider in an empty Codex home.
        events=[]
        with Codex({"model":"gpt-5.4"},lambda kind,**fields:events.append((kind,fields))) as client, \
             patch.object(client, "signed_in", return_value=True):
            history=[]
            ids=[]
            for n in (1,2,3):
                history.append({"role":"user","content":f"Local fixture {n}"})
                tools = [] if n<3 else [{"name":"editor_state","description":"Read layers",
                                          "inputSchema":{"type":"object","properties":{},"additionalProperties":False}}]
                answer=client.chat("Test only. Use only supplied editor tools.", history, tools, None)
                print(f"Turn {n} received {len(events)} deltas from process {client.process.pid}", flush=True)
                assert answer==f"local answer {n}" and ''.join(fields["text"] for kind,fields in events if kind=="delta")==answer
                history.append({"role":"assistant","content":answer})
                events.clear()
                ids.append(client.thread_id)
            assert ids[0]==ids[1]!=ids[2] and server.count==3
            # Use a small tracked JPEG. No desktop, editor or real provider is accessed.
            jpeg = base64.b64encode(Path("docs/newasset_3.jpg").read_bytes()).decode("ascii")
            capture = Mock(return_value={"content": [
                {"type": "image", "mimeType": "image/jpeg", "data": jpeg},
                {"type": "text", "text": "Local viewport fixture"}]})
            tools = [{"name": "viewport_capture", "description": "Read the local viewport fixture",
                      "inputSchema": {"type": "object", "properties": {"maxSide": {"type": "integer"}},
                                      "additionalProperties": False}}]
            history.append({"role": "user", "content": "Show the viewport."})
            answer = client.chat("Test only. Use only supplied editor tools.", history, tools, capture)
            capture.assert_called_once_with("viewport_capture", {"maxSide": 640})
            assert answer == "local answer 5" and server.count == 5
            assert len(server.outputs) == 1 and server.outputs[0]["call_id"] == "call_capture"
            parts = server.outputs[0]["output"]
            assert [p["text"] for p in parts if p["type"] == "input_text"] == ["Local viewport fixture"]
            assert [p["image_url"] for p in parts if p["type"] == "input_image"] == ["data:image/jpeg;base64," + jpeg]
        server.shutdown()
        print("Codex kept one app-server and reused the thread until the tool set changed.")
        print("The local Responses endpoint received the viewport JPEG via a Codex dynamic tool.")
