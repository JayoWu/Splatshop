"""OpenAI Responses and OpenAI-compatible Chat Completions adapters."""
import http.client
import json
import os
import select
import socket
from urllib.parse import urlsplit

from streaming import MAX_BYTES, ProviderError, chat_stream, responses_stream

MAX_TOOL_CALLS = 24


def model_rounds(specs):
    # Several rounds of polling and preview refinement can exceed 16 requests.
    # Leave room for a final answer after the last permitted editor action.
    return MAX_TOOL_CALLS + 1 if any(t["name"] == "selector_preview" for t in specs) else 16


def endpoint(base):
    base = base.strip().rstrip("/")
    if "\\" in base or any(ord(c) <= 32 for c in base):
        raise ProviderError("Invalid Base URL.")
    try:
        url = urlsplit(base)
        port = url.port
    except ValueError:
        raise ProviderError("Invalid host or port.") from None
    if not url.hostname or url.username is not None or url.password is not None or url.query or url.fragment:
        raise ProviderError("Use a Base URL without credentials, query or fragment.")
    local = url.hostname in ("localhost", "127.0.0.1", "::1")
    if url.scheme != "https" and not (url.scheme == "http" and local):
        raise ProviderError("Use HTTPS, or HTTP for a local server on loopback.")
    path = url.path
    for suffix in ("/chat/completions", "/responses", "/models"):
        if path.endswith(suffix):
            path = path[:-len(suffix)]
            break
    return url.scheme, url.hostname, port, path


def decode_args(raw):
    try:
        return json.loads(raw)
    except (TypeError, ValueError):
        raise ProviderError("The model returned invalid tool arguments.") from None


def content(result):
    text, images = [], []
    for part in result.get("content", []):
        if part["type"] == "text":
            text.append(part["text"])
        elif part["type"] == "image":
            images.append("data:" + part["mimeType"] + ";base64," + part["data"])
    joined = "\n".join(text)
    if len(joined) > 65536:
        joined = joined[:65536] + "\n[Truncated. Request a smaller result.]"
    return joined, images


class ApiProvider:
    def __init__(self, request, emit):
        self.emit = emit
        self.model = request.get("model", "").strip()
        official = request["provider"] == "openai"
        if not official and request["provider"] != "custom":
            raise ProviderError("Unknown provider.")
        self.responses = official or request.get("protocol") == "responses"
        self.connection = None
        self.stream = True
        self.custom = not official
        self.url = endpoint("https://api.openai.com/v1" if official else request["base"])
        # Never forward the official key, even as a fallback, to a custom URL.
        self.key = request.get("key", "").strip()
        if official:
            self.key = self.key or os.getenv("OPENAI_API_KEY", "").strip()
            if not self.key:
                raise ProviderError("Enter an OpenAI API key or set OPENAI_API_KEY.")
        if self.key and (not self.key.isascii() or not all(33 <= ord(c) <= 126 for c in self.key)):
            raise ProviderError("Invalid API key format.")

    def __enter__(self):
        return self

    def __exit__(self, *_):
        self.close_connection()
        self.key = ""

    def close_connection(self):
        if self.connection:
            self.connection.close()
            self.connection = None

    def request(self, suffix, body=None):
        scheme, host, port, path = self.url
        cls = http.client.HTTPSConnection if scheme == "https" else http.client.HTTPConnection
        # A server can time out an idle keep-alive socket between prompts.
        # Discard it before sending. Never replay an accepted POST on failure.
        if self.connection and self.connection.sock is not None:
            sock = self.connection.sock
            if isinstance(sock, socket.socket) and select.select([sock], [], [], 0)[0]:
                self.close_connection()
        if not self.connection:
            self.connection = cls(host, port, timeout=90)
        conn = self.connection
        streaming = body is not None and self.stream
        headers = {"Accept": "text/event-stream, application/json" if streaming else "application/json",
                   "Content-Type": "application/json"}
        if self.key:
            headers["Authorization"] = "Bearer " + self.key
        try:
            payload = None if body is None else json.dumps(
                dict(body, stream=True) if streaming else body, allow_nan=False).encode()
            conn.request("GET" if body is None else "POST", path + suffix, payload, headers)
            res = conn.getresponse()
            if res.status != 200:
                # Some compatible endpoints explicitly reject the stream option.
                # Only retry this pre-generation validation error, once.
                if self.custom and streaming and res.status in (400, 422):
                    reason = res.read(4096).lower()
                    if b"stream" in reason and any(x in reason for x in
                            (b"unsupported", b"not supported", b"unknown parameter", b"not permitted")):
                        self.close_connection()
                        self.stream = False
                        return self.request(suffix, body)
                detail = {400: "Check model and tool support.", 401: "Check the key.",
                          403: "Access denied.", 404: "Check Base URL and model.",
                          429: "Check quota or retry later."}.get(res.status, "Check the service.")
                raise ProviderError(f"HTTP {res.status}. {detail}")
            mime = res.getheader("Content-Type", "")
            if isinstance(mime, str) and mime.split(";")[0].strip().lower() == "text/event-stream":
                reader = responses_stream if self.responses else chat_stream
                result = reader(res, self.emit)
                if res.will_close:
                    self.close_connection()
                elif not res.isclosed() and len(res.read(MAX_BYTES + 1)) > MAX_BYTES:
                    raise ProviderError("Model response is too large.")
                return result
            raw = res.read(MAX_BYTES + 1)
            if len(raw) > MAX_BYTES:
                raise ProviderError("Model response is too large.")
            return json.loads(raw)
        except Exception:
            self.close_connection()
            raise

    def connect(self, _login):
        data = self.request("/models")
        models = sorted({m["id"] for m in data["data"] if isinstance(m.get("id"), str)})
        return models, "Connected" if models else "Connected. Enter a model ID."

    def chat(self, instructions, messages, tools, call):
        if not self.model:
            raise ProviderError("Choose or enter a model ID.")
        specs = [{"name": t["name"], "description": t["description"], "parameters": t["inputSchema"]}
                 for t in tools]
        if self.responses:
            return self.respond(instructions, messages, specs, call)
        return self.completions(instructions, messages, specs, call)

    def respond(self, instructions, messages, specs, call):
        items = list(messages)
        tools = [dict(t, type="function", strict=False) for t in specs]
        for _ in range(model_rounds(specs)):
            reply = self.request("/responses", {"model": self.model, "instructions": instructions,
                "input": items, **({"tools": tools} if tools else {}),
                "store": False, "include": ["reasoning.encrypted_content"]})
            if reply.get("status") not in (None, "completed"):
                raise ProviderError("Response incomplete. Check the model and API limits.")
            output = reply["output"]
            calls = [v for v in output if v.get("type") == "function_call"]
            if not calls:
                return "\n".join(part["text"] for item in output if item["type"] == "message"
                                 for part in item["content"] if part["type"] == "output_text")
            items.extend(output)
            for item in calls:
                text, images = content(call(item["name"], decode_args(item["arguments"])))
                value = text
                if images:
                    value = [{"type": "input_text", "text": text}]
                    value.extend({"type": "input_image", "image_url": img} for img in images)
                items.append({"type": "function_call_output", "call_id": item["call_id"], "output": value})
        raise ProviderError("Reached the model round limit.")

    def completions(self, instructions, messages, specs, call):
        items = [{"role": "system", "content": instructions}, *messages]
        tools = [{"type": "function", "function": spec} for spec in specs]
        for _ in range(model_rounds(specs)):
            reply = self.request("/chat/completions", {"model": self.model, "messages": items,
                                 **({"tools": tools} if tools else {})})
            msg = reply["choices"][0]["message"]
            calls = msg.get("tool_calls", [])
            if not calls:
                return msg.get("content") or ""
            items.append(msg)
            attachments = []
            for item in calls:
                fn = item["function"]
                text, images = content(call(fn["name"], decode_args(fn["arguments"])))
                items.append({"role": "tool", "tool_call_id": item["id"], "content": text})
                attachments.extend({"type": "image_url", "image_url": {"url": img}} for img in images)
            if attachments:
                items.append({"role": "user", "content": attachments})
        raise ProviderError("Reached the model round limit.")
