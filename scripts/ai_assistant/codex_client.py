"""Codex app-server client. Login and token refresh belong to the official CLI."""
import json
import os
import queue
import shutil
import subprocess
import tempfile
import threading
import time
from urllib.parse import urlsplit
import webbrowser

from providers import ProviderError, content


class Codex:
    def __init__(self, request, emit):
        self.model = request.get("model", "").strip()
        self.emit = emit
        self.events = queue.Queue()
        self.next_id = 0
        self.process = None

    def __enter__(self):
        exe = shutil.which(os.getenv("SPLATSHOP_CODEX") or "codex")
        if not exe:
            raise ProviderError("Install Codex CLI or set SPLATSHOP_CODEX to the executable.")
        self.work = tempfile.TemporaryDirectory(prefix="splatshop-", ignore_cleanup_errors=True)
        try:
            env = os.environ.copy()
            for key in ("OPENAI_API_KEY", "CODEX_API_KEY", "SPLATSHOP_MCP_TOKEN"):
                env.pop(key, None)
            self.process = subprocess.Popen(
                [exe, "app-server", "--stdio"], cwd=self.work.name, env=env,
                stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL,
                creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0))
            threading.Thread(target=self.read, daemon=True).start()
            self.rpc("initialize", {"clientInfo": {"name": "splatshop", "title": "Splatshop",
                     "version": "1.0.0"}, "capabilities": {"experimentalApi": True}})
            self.send({"method": "initialized", "params": {}})
            return self
        except Exception:
            self.__exit__()
            raise

    def __exit__(self, *_):
        if self.process:
            self.process.stdin.close()
            try:
                self.process.wait(timeout=1)
            except subprocess.TimeoutExpired:
                self.process.kill()
                self.process.wait()
            self.process.stdout.close()
        self.work.cleanup()

    def send(self, data):
        self.process.stdin.write(json.dumps(data, allow_nan=False).encode() + b"\n")
        self.process.stdin.flush()

    def read(self):
        try:
            for line in self.process.stdout:
                self.events.put(json.loads(line))
        finally:
            self.events.put(None)

    def receive(self, deadline, call=None):
        while True:
            try:
                msg = self.events.get(timeout=max(0, deadline - time.monotonic()))
            except queue.Empty:
                raise ProviderError("Codex timed out. Check your connection and retry.") from None
            if msg is None:
                raise ProviderError("Codex exited. Check your Codex CLI installation and version.")
            if "method" not in msg or "id" not in msg:
                return msg
            if msg["method"] != "item/tool/call" or call is None:
                self.send({"id": msg["id"], "error": {"code": -32601, "message": "Unsupported"}})
                continue
            params = msg["params"]
            result = call(params["tool"], params["arguments"])
            text, images = content(result)
            items = [{"type": "inputText", "text": text}]
            items.extend({"type": "inputImage", "imageUrl": url} for url in images)
            self.send({"id": msg["id"], "result": {"contentItems": items,
                       "success": not result.get("isError", False)}})

    def rpc(self, method, params):
        self.next_id += 1
        self.send({"id": self.next_id, "method": method, "params": params})
        deadline = time.monotonic() + 45
        while True:
            msg = self.receive(deadline)
            if msg.get("id") == self.next_id:
                if "error" in msg:
                    raise ProviderError(f"Codex rejected {method}. Check the CLI version and settings.")
                return msg["result"]

    def signed_in(self):
        account = self.rpc("account/read", {"refreshToken": False}).get("account")
        return bool(account and account.get("type") == "chatgpt")

    def connect(self, login):
        if not self.signed_in():
            if not login:
                raise ProviderError("Sign in with ChatGPT to use Codex.")
            info = self.rpc("account/login/start", {"type": "chatgpt"})
            url = urlsplit(info["authUrl"])
            if url.scheme != "https" or url.hostname not in ("auth.openai.com", "chatgpt.com"):
                raise ProviderError("Unexpected Codex login URL. Use codex login in your terminal.")
            if not webbrowser.open(info["authUrl"]):
                raise ProviderError("Could not launch browser. Run codex login in your terminal.")
            self.emit("progress", text="Complete the ChatGPT sign-in in your browser.")
            deadline = time.monotonic() + 180
            while True:
                msg = self.receive(deadline)
                if msg.get("method") == "account/login/completed":
                    if not msg["params"]["success"] or not self.signed_in():
                        raise ProviderError("ChatGPT sign-in was not completed.")
                    break
        models = self.rpc("model/list", {"limit": 100})["data"]
        models.sort(key=lambda m: not m.get("isDefault"))
        return [m.get("model") or m["id"] for m in models], "Signed in with ChatGPT"

    def chat(self, instructions, messages, tools, call):
        if not self.signed_in():
            raise ProviderError("Sign in with ChatGPT first.")
        params = {"ephemeral": True, "isolatedDynamicTools": True, "environments": [],
                  "baseInstructions": "You assist users in a 3D scene editor.",
                  "developerInstructions": instructions,
                  "dynamicTools": [dict(type="function", name=t["name"], description=t["description"],
                                        inputSchema=t["inputSchema"]) for t in tools]}
        if self.model:
            params["model"] = self.model
        thread = self.rpc("thread/start", params)
        if thread.get("isolatedDynamicTools") is not True:
            raise ProviderError("Codex CLI does not confirm tool isolation. Update Codex CLI.")
        text = messages[-1]["content"]
        if len(messages) > 1:
            text = ("Earlier conversation (context only):\n" + json.dumps(messages[:-1], ensure_ascii=False)
                    + "\nCurrent user request:\n" + text)
        self.rpc("turn/start", {"threadId": thread["thread"]["id"],
                               "input": [{"type": "text", "text": text}]})
        answer = ""
        deadline = time.monotonic() + 300
        while True:
            msg = self.receive(deadline, call)
            params = msg.get("params", {})
            if msg.get("method") == "item/completed":
                item = params["item"]
                if item["type"] == "agentMessage":
                    answer = item["text"]
            if msg.get("method") == "turn/completed":
                if params["turn"]["status"] != "completed":
                    raise ProviderError("Codex did not complete. Check login, model and usage limits.")
                return answer
