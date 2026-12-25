"""Translate the assistant's in-process dispatcher into SDK responses."""
from __future__ import annotations

import json
from typing import Callable

from . import EditorError, Object, _remaining


class PipeTransport:
    """All calls pass through the owning C++ session's authorization checks."""

    def __init__(self, dispatch: Callable[[str, Object], Object],
                 describe: Callable[[], list[Object]] | None = None) -> None:
        self._dispatch = dispatch
        self._describe = describe

    def request(self, method: str, params: Object, deadline: float | None = None) -> Object:
        if deadline is not None:
            _remaining(deadline)
        if method == "tools/list" and self._describe is not None:
            return {"tools": self._describe()}
        if method != "tools/call":
            raise EditorError("Unsupported assistant request.")
        result = self._dispatch(params["name"], params["arguments"])
        if not isinstance(result, dict):
            raise EditorError("Invalid assistant response.")
        text = next((p.get("text") for p in result.get("content", [])
                     if isinstance(p, dict) and p.get("type") == "text"), None)
        if result.get("isError"):
            raise EditorError(text or "Editor operation failed.")
        # A pipe reply contains one JSON text part. Do not duplicate large depth
        # arrays or images in an additional serialized structuredContent field.
        if "structuredContent" not in result:
            try:
                result = dict(result, structuredContent=json.loads(text))
            except (TypeError, ValueError, RecursionError) as exc:
                raise EditorError("Invalid assistant result.") from exc
        return result
