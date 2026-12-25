"""Authenticated, loopback-only MCP transport. Never retry an ambiguous write."""
from __future__ import annotations

import http.client
import itertools
import json
import os
from pathlib import Path
import re

from . import EditorError, Object, _positive, _remaining


def _token() -> str:
    if token := os.getenv("SPLATSHOP_MCP_TOKEN"):
        return token
    try:
        folder = (Path(os.environ["LOCALAPPDATA"]) / "Splatshop" if os.name == "nt"
                  else Path.home() / ".config" / "splatshop")
        return (folder / "mcp.token").read_text(encoding="ascii").strip()
    except (KeyError, OSError, UnicodeError):
        raise EditorError("Start local MCP or set SPLATSHOP_MCP_TOKEN.") from None


class McpHttpTransport:

    def __init__(self, *, port: int | None = None, token: str | None = None,
                 timeout: float = 90.0) -> None:
        self._port = port if port is not None else int(os.getenv("SPLATSHOP_MCP_PORT", "45678"))
        if type(self._port) is not int or not 1 <= self._port <= 65535:
            raise ValueError("Invalid editor port.")
        self._timeout = _positive(timeout)
        self._token = _token() if token is None else token
        if not re.fullmatch(r"[a-zA-Z0-9._~+/=-]{32,256}", self._token):
            raise EditorError("Invalid editor token. Check SPLATSHOP_MCP_TOKEN.")
        self._ids = itertools.count(1)

    def request(self, method: str, params: Object, deadline: float | None = None) -> Object:
        seq = next(self._ids)
        data = json.dumps({"jsonrpc": "2.0", "id": seq, "method": method, "params": params},
                          ensure_ascii=False, allow_nan=False, separators=(",", ":")).encode()
        if len(data) > 256 * 1024:
            raise EditorError("Request exceeds the editor's 256 KiB limit.")
        timeout = self._timeout if deadline is None else min(_remaining(deadline), self._timeout)
        conn = http.client.HTTPConnection("127.0.0.1", self._port, timeout=timeout)
        try:
            conn.request("POST", "/mcp", data, {"Content-Type": "application/json",
                                                 "Host": f"127.0.0.1:{self._port}",
                                                 "Authorization": "Bearer " + self._token})
            response = conn.getresponse()
            if response.status == 401:
                raise EditorError("Editor authorization failed. Check the MCP token.")
            if response.status != 200:
                raise EditorError(f"Editor returned HTTP {response.status}.")
            limit = 32 * 1024 * 1024
            raw = response.read(limit + 1)
            if len(raw) > limit:
                raise EditorError("Editor response exceeds 32 MiB.")
            reply = json.loads(raw)
        except TimeoutError:
            raise TimeoutError("No response in time. Check editor state before retrying.") from None
        except (OSError, http.client.HTTPException):
            raise EditorError("Editor connection failed. Check the local MCP listener and port.") from None
        except (ValueError, RecursionError):
            raise EditorError("Malformed editor response.") from None
        finally:
            conn.close()
        if not isinstance(reply, dict) or reply.get("jsonrpc") != "2.0" or reply.get("id") != seq:
            raise EditorError("Unexpected editor reply.")
        if isinstance(reply.get("error"), dict):
            raise EditorError(str(reply["error"].get("message", "RPC error")).replace(self._token, "***"))
        result = reply.get("result")
        if not isinstance(result, dict):
            raise EditorError("Missing editor result.")
        if result.get("isError"):
            text = next((p.get("text") for p in result.get("content", [])
                         if isinstance(p, dict) and p.get("type") == "text"), None)
            raise EditorError(str(text or "Editor operation failed.").replace(self._token, "***"))
        return result
