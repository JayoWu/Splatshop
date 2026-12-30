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


CONTRACT = json.loads(Path(__file__).with_name("mcp_contract.json").read_text(encoding="utf-8"))
SELECTOR = {"selector_preview", "selector_finish", "selector_state"}
SELECTOR_URI = "splatshop://selector/state"


def check_names(label, actual, expected):
    names = set(actual)
    if len(names) != len(actual):
        raise RuntimeError(f"{label}: duplicate entries")
    if names != expected:
        raise RuntimeError(f"{label}: missing {sorted(expected - names)}, unexpected {sorted(names - expected)}")


def validate_catalog(catalog, selector=None):
    """Check the public contract, including builds deliberately omitting GaussianSelector."""
    tools = {item["name"]: item for item in catalog["tools"]}
    if selector is None:
        selector = bool(SELECTOR.intersection(tools))
    excluded = set() if selector else SELECTOR
    expected = set(CONTRACT["readOnly"] + CONTRACT["writes"] + CONTRACT["destructive"]) - excluded
    check_names("tools", [item["name"] for item in catalog["tools"]], expected)
    check_names("resources", [item["uri"] for item in catalog["resources"]],
                set(CONTRACT["resources"]) - (set() if selector else {SELECTOR_URI}))
    for name, tool in tools.items():
        flags = tool["annotations"]
        if (flags["readOnlyHint"] is not (name in CONTRACT["readOnly"]) or
                flags["destructiveHint"] is not (name in CONTRACT["destructive"]) or
                flags["openWorldHint"] is not False):
            raise RuntimeError(f"{name}: unexpected editor permissions")
        schema = tool["inputSchema"]
        if (not tool["description"].strip() or schema["type"] != "object" or
                schema["additionalProperties"] is not False or
                not set(schema["required"]) <= schema["properties"].keys()):
            raise RuntimeError(f"{name}: invalid tool schema")
    tx = tools["editor_transaction"]["inputSchema"]["properties"]["commands"]["items"]
    check_names("transaction commands", tx["properties"]["name"]["enum"], set(CONTRACT["transactions"]))
    jobs = tools["job_start"]["inputSchema"]["properties"]["name"]
    check_names("job commands", jobs["enum"], set(CONTRACT["jobs"]) - excluded)


def compare_catalogs(expected, actual):
    for key, field in (("tools", "name"), ("resources", "uri")):
        reference = {entry[field]: entry for entry in expected[key]}
        check_names(key, [entry[field] for entry in actual[key]], set(reference))
        for entry in actual[key]:
            if entry != reference[entry[field]]:
                raise RuntimeError(f"{entry[field]}: definition differs from --mcp-catalog")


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
        try:
            self.catalog = json.loads(metadata)
            validate_catalog(self.catalog)
        except (KeyError, TypeError, ValueError, RuntimeError) as exc:
            raise RuntimeError(f"Incompatible Splatshop catalog from {self.exe}: {exc}. "
                               "Rebuild the editor or set SPLATSHOP_EXECUTABLE, then reconnect MCP.") from exc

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
        # An already-running editor can be from another build. Check it once,
        # before forwarding any command. Never retry a state-changing request.
        try:
            live = {}
            for key in ("tools", "resources"):
                reply = transport(self.port, {"jsonrpc": "2.0", "id": f"bridge-{key}",
                                              "method": f"{key}/list", "params": {}})
                live[key] = reply["result"][key]
            compare_catalogs(self.catalog, live)
        except (KeyError, TypeError, RuntimeError) as exc:
            raise RuntimeError(f"Cannot verify editor on port {self.port} against {self.exe}: {exc}. "
                               "Check the port and restart the matching editor.") from exc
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
    parser.add_argument("--check", action="store_true", help="Validate the compiled catalog without opening the editor")
    options = parser.parse_args()
    bridge = Bridge(not options.no_launch)
    if options.check:
        print(json.dumps({"executable": str(bridge.exe), "tools": len(bridge.catalog["tools"]),
                          "resources": len(bridge.catalog["resources"])}))
        return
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
