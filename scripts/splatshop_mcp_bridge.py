"""Native Splatshop MCP over stdio, using only the Python standard library."""

from __future__ import annotations

import argparse
import http.client
import json
import os
from pathlib import Path
import socket
import subprocess
import sys
import time

ROOT = Path(__file__).resolve().parents[1]
HOST = "127.0.0.1"
MAX_MESSAGE = 256 * 1024


def executable() -> Path:
    if override := os.environ.get("SPLATSHOP_EXECUTABLE"):
        return Path(override).expanduser().resolve(strict=True)
    name = "SplatEditor.exe" if os.name == "nt" else "SplatEditor"
    for folder in ("build/Release", "build", "build/RelWithDebInfo", "build/Debug"):
        candidate = ROOT / folder / name
        if candidate.is_file():
            return candidate
    raise RuntimeError("Build SplatEditor with SPLATSHOP_ENABLE_MCP=ON or set SPLATSHOP_EXECUTABLE.")


def token() -> str:
    if value := os.environ.get("SPLATSHOP_MCP_TOKEN"):
        return value
    if os.name == "nt":
        folder = Path(os.environ["LOCALAPPDATA"]) / "Splatshop"
    else:
        folder = Path.home() / ".config" / "splatshop"
    return (folder / "mcp.token").read_text(encoding="ascii").strip()


def transport(port: int, message: dict) -> dict:
    # Direct loopback only. Do not forward authentication to a proxy or redirect.
    conn = http.client.HTTPConnection(HOST, port, timeout=90)
    try:
        conn.request("POST", "/mcp", json.dumps(message, ensure_ascii=False).encode("utf-8"),
                     {"Content-Type": "application/json", "Authorization": "Bearer " + token(),
                      "Accept": "application/json, text/event-stream"})
        response = conn.getresponse()
        if response.status == 401:
            raise RuntimeError("MCP authorization failed. Check the editor and bridge token settings.")
        if response.status != 200:
            raise RuntimeError(f"Editor returned HTTP {response.status}. Check its Dev panel.")
        result = json.load(response)
        if result.get("id") != message["id"] or result.get("jsonrpc") != "2.0":
            raise RuntimeError("Unexpected editor reply.")
        return result
    finally:
        conn.close()


class Bridge:
    def __init__(self, allow_launch: bool):
        self.exe = executable()
        self.port = int(os.environ.get("SPLATSHOP_MCP_PORT", "45678"))
        if not 1 <= self.port <= 65535:
            raise ValueError("Invalid SPLATSHOP_MCP_PORT")
        self.allow_launch = allow_launch
        self.attached = False
        self.initialized = False
        self.child = None
        # Discovery uses the actual C++ registry without opening a window or
        # initializing a GPU. Cold start is deferred until the first live call.
        metadata = subprocess.check_output([str(self.exe), "--mcp-catalog"], cwd=ROOT,
                                           stdin=subprocess.DEVNULL, timeout=15,
                                           creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0))
        self.catalog = json.loads(metadata)

    def connect(self) -> None:
        if self.attached:
            return
        deadline = time.monotonic() + 90
        while True:
            try:
                with socket.create_connection((HOST, self.port), timeout=1):
                    pass
                break
            except (ConnectionRefusedError, TimeoutError):
                # On Windows a closed loopback port can time out instead of
                # returning ECONNREFUSED within the one-second probe.
                if not self.allow_launch:
                    raise RuntimeError("Open Dev > Start local MCP or start SplatEditor with --mcp.")
                if self.child is None:
                    self.child = subprocess.Popen([str(self.exe), "--mcp"], cwd=ROOT,
                                                  stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL,
                                                  stderr=subprocess.DEVNULL,
                                                  creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0))
                if self.child.poll() is not None or time.monotonic() >= deadline:
                    raise RuntimeError("Editor startup failed or timed out. Check --mcp and the configured port.")
                time.sleep(0.2)
        # Never auto-restart a stopped session or repeat an edit after I/O failure.
        self.attached = True

    def handle(self, request):
        if (not isinstance(request, dict) or request.get("jsonrpc") != "2.0"
                or not isinstance(request.get("method"), str)):
            return error(None, -32600, "Invalid request")
        if "id" not in request:
            return None
        identifier, method = request["id"], request["method"]
        if type(identifier) not in (str, int):
            return error(None, -32600, "Invalid request id")
        params = request.get("params", {})
        if not isinstance(params, dict):
            return error(identifier, -32602, "Expected params object")
        if method == "initialize":
            version = params.get("protocolVersion")
            if not isinstance(version, str):
                return error(identifier, -32602, "Missing protocolVersion")
            result = self.catalog["initialize"].copy()
            if version in self.catalog["versions"]:
                result["protocolVersion"] = version
            self.initialized = True
        elif method == "ping":
            result = {}
        elif not self.initialized:
            return error(identifier, -32002, "Initialize first")
        elif method in ("resources/list", "tools/list"):
            key = method.split("/")[0]
            result = {key: self.catalog[key]}
        elif method == "resources/templates/list":
            result = {"resourceTemplates": []}
        elif method in ("tools/call", "resources/read"):
            self.connect()
            return transport(self.port, request)
        else:
            return error(identifier, -32601, "Method not found")
        return {"jsonrpc": "2.0", "id": identifier, "result": result}


def error(identifier, code, message):
    return {"jsonrpc": "2.0", "id": identifier, "error": {"code": code, "message": message}}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--no-launch", action="store_true", help="Only attach to an already enabled editor")
    bridge = Bridge(not parser.parse_args().no_launch)
    for line in sys.stdin.buffer:
        req = None
        try:
            if len(line) > MAX_MESSAGE:
                raise ValueError("Message too large")
            req = json.loads(line)
            reply = bridge.handle(req)
        except (UnicodeError, ValueError, RecursionError):
            reply = error(None, -32700, "Malformed or oversized message")
        except (OSError, RuntimeError, http.client.HTTPException) as exc:
            reply = error(req.get("id") if isinstance(req, dict) else None, -32000, str(exc))
        if reply is not None:
            print(json.dumps(reply, separators=(",", ":")), flush=True)


if __name__ == "__main__":
    main()
