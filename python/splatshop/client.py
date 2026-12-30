"""Typed shortcuts and generic commands over the editor's authenticated local API."""
from __future__ import annotations

import base64
from contextlib import contextmanager
from copy import deepcopy
from dataclasses import dataclass
from pathlib import Path
import time
from typing import Any, Iterator, Literal, Sequence

from .transports import EditorError, Object, Transport, _positive, _remaining
from .transports.mcp_http import McpHttpTransport

Mode = Literal["replace", "add", "subtract", "intersect"]
ScreenUnits = Literal["normalized", "pixels"]
Intersection = Literal["center", "border"]


class Transaction:
    """Deferred commands. Read result after leaving the editor.transaction() block."""

    def __init__(self) -> None:
        self._commands: list[Object] = []
        self._closed = False
        self.result: Object | None = None

    def call(self, name: str, /, **args: Any) -> None:
        """Queue a snapshot of an undoable operation. Nothing runs until commit."""
        if self._closed:
            raise EditorError("Transaction already closed.")
        if name == "editor_transaction":
            raise EditorError("Nested transactions are unsupported.")
        self._commands.append({"name": name, "arguments": deepcopy(args)})


@dataclass(frozen=True)
class Job:
    """A handle to work owned by the editor. A wait timeout never cancels it."""

    _editor: Editor
    id: int

    def state(self) -> Object:
        return self._editor.call("job_state", id=self.id)

    def cancel(self) -> Object:
        return self._editor.call("job_cancel", id=self.id)

    def wait(self, timeout: float = 60.0, poll_interval: float = 0.1) -> Object:
        """Return a successful final snapshot or raise EditorError on failure/cancellation."""
        deadline = time.monotonic() + _positive(timeout)
        _positive(poll_interval)
        while True:
            snapshot = self._editor._call("job_state", {"id": self.id}, deadline)
            status = snapshot.get("status")
            if status == "succeeded":
                return snapshot
            if status not in ("running", "cancelling", "queued"):
                raise EditorError(f"Job {self.id} {status}: {snapshot.get('message', '')}")
            time.sleep(min(poll_interval, _remaining(deadline)))


class Editor:
    """One synchronous client per workflow. The default transport uses local MCP.

    Requests go directly to 127.0.0.1. No automatic launch, redirect or retry.
    A lost reply can mean an edit took effect. Check the scene before retrying.
    """

    def __init__(self, *, port: int | None = None, token: str | None = None,
                 timeout: float = 90.0, transport: Transport | None = None) -> None:
        if transport is not None and (port is not None or token is not None):
            raise ValueError("Do not combine an explicit transport with MCP credentials.")
        self._transport = (transport if transport is not None else
                           McpHttpTransport(port=port, token=token, timeout=timeout))
        self._deferred = False

    def _rpc(self, method: str, params: Object, deadline: float | None = None) -> Object:
        if self._deferred:
            raise EditorError("Use tx.call() inside a transaction. Read results after commit.")
        return self._transport.request(method, params, deadline)

    def _call(self, name: str, args: Object, deadline: float | None = None) -> Object:
        result = self._rpc("tools/call", {"name": name, "arguments": args}, deadline)
        value = result.get("structuredContent")
        if not isinstance(value, dict):
            raise EditorError(f"Missing structured result for {name}.")
        return value

    def call(self, name: str, /, **args: Any) -> Object:
        """Send any registered command and return its structured content."""
        return self._call(name, args)

    def tools(self) -> list[Object]:
        """Return current tool definitions with schemas and annotations."""
        return self._rpc("tools/list", {})["tools"]

    def state(self) -> Object:
        return self.call("editor_state")

    def render_backends(self) -> list[Object]:
        """Return registered backend IDs, availability at this resolution and supported features."""
        return self.state()["render"]["backends"]

    def set_renderer(self, renderer: str) -> Object:
        """Select a registered renderer ID and return the effective render settings."""
        return self.call("render_set", renderer=renderer)

    def capture(self, max_side: int = 1100) -> bytes:
        """Capture the editor viewport including overlays as JPEG bytes."""
        result = self._rpc("tools/call", {"name": "viewport_capture", "arguments": {"maxSide": max_side}})
        for part in result.get("content", []):
            if part.get("type") == "image" and part.get("mimeType") == "image/jpeg":
                try:
                    return base64.b64decode(part["data"], validate=True)
                except (KeyError, TypeError, ValueError):
                    break
        raise EditorError("Missing or invalid viewport JPEG.")

    def import_scene(self, path: str | Path, timeout: float = 60.0, poll_interval: float = 0.1) -> Object:
        """Append an asset relative to SPLATSHOP_MCP_ASSET_ROOT. Return the loaded layer."""
        deadline = time.monotonic() + _positive(timeout)
        _positive(poll_interval)
        scene = self._call("scene_import", {"path": str(path)}, deadline)
        layer = next((item for item in scene["layers"] if item["selected"]), None)
        while layer is not None and layer["loading"]:
            layer_id = layer["id"]
            time.sleep(min(poll_interval, _remaining(deadline)))
            scene = self._call("editor_state", {}, deadline)["scene"]
            layer = next((item for item in scene["layers"] if item["id"] == layer_id), None)
        if layer is None:
            raise EditorError("Imported layer unavailable.")
        return layer

    def layer_set(self, id: int, *, transform: Sequence[Sequence[float]] | None = None,
                  visible: bool | None = None, select: bool | None = None) -> Object:
        """Patch visibility, active layer or a 3x4 local affine transform."""
        args: Object = {k: v for k, v in (("select", select), ("visible", visible)) if v is not None}
        if transform is not None:
            args["transform"] = [list(row) for row in transform]
        return self.call("layer_set", id=id, **args)

    def camera_set(self, *, target: Sequence[float] | None = None, radius: float | None = None,
                   yaw: float | None = None, pitch: float | None = None, frameLayer: int | None = None) -> Object:
        """Set target, radius, yaw/pitch in radians, or frameLayer by ID."""
        values = {"yaw": yaw, "pitch": pitch, "radius": radius, "frameLayer": frameLayer}
        args: Object = {k: v for k, v in values.items() if v is not None}
        if target is not None:
            args["target"] = list(target)
        return self.call("camera_set", **args)

    @contextmanager
    def preserve_camera(self) -> Iterator[None]:
        """Restore desktop orbit and field of view even if the body raises."""
        before = self.state()["camera"]
        try:
            yield
        finally:
            camera = self.camera_set(**{k: before[k] for k in ("yaw", "pitch", "radius", "target")})
            if camera["fovY"] != before["fovY"]:
                self.call("camera_fov", degrees=before["fovY"])

    def selection_state(self, id: int | None = None) -> Object:
        return self.call("selection_state", **({} if id is None else {"id": id}))

    def select_box(self, id: int, center: Sequence[float], size: Sequence[float],
                   mode: Mode = "replace", *, degrees: Sequence[float] | None = None) -> Object:
        """Select by world center, full XYZ size and optional rotation in degrees."""
        args: Object = {"id": id, "center": list(center), "size": list(size), "mode": mode}
        if degrees is not None:
            args["degrees"] = list(degrees)
        return self.call("select_box", **args)

    def select_rectangle(self, id: int, rect: Sequence[float], mode: Mode = "replace", *,
                         units: ScreenUnits = "normalized", intersection: Intersection = "center") -> Object:
        """Select through the scene with [left, top, right, bottom] from the top-left."""
        return self.call("select_rectangle", id=id, rect=list(rect), mode=mode,
                         units=units, intersection=intersection)

    def select_brush(self, id: int, points: Sequence[Sequence[float]], radius_px: float,
                     mode: Mode = "replace", *, units: ScreenUnits = "normalized",
                     intersection: Intersection = "center", min_splat_size_px: float = 0) -> Object:
        """Select along a stroke. Brush radius and minimum projected major radius use native pixels."""
        return self.call("select_brush", id=id, points=[list(p) for p in points], radiusPx=radius_px,
                         mode=mode, units=units, intersection=intersection, minSplatSizePx=min_splat_size_px)

    def select_sphere(self, id: int, center: Sequence[float], radius: float, mode: Mode = "replace") -> Object:
        """Select by world-space center and radius."""
        return self.call("select_sphere", id=id, center=list(center), radius=radius, mode=mode)

    def undo(self) -> Object:
        return self.call("history_step", action="undo")

    def redo(self) -> Object:
        return self.call("history_step", action="redo")

    @contextmanager
    def transaction(self, label: str = "Edit", *, review: bool = False,
                    expected_selection: Object | None = None) -> Iterator[Transaction]:
        """Batch tx.call() operations into one undo step on normal exit.

        Nested transactions and direct calls on this client are blocked inside the
        block. A Python exception discards the buffer without sending a request.
        Review edits are visible immediately. Finish a changed review by its ID
        to accept or discard it while it is still the latest history entry.
        """
        if self._deferred:
            raise EditorError("Nested transactions are unsupported.")
        options: Object = {}
        if review:
            options["review"] = True
        if expected_selection is not None:
            options["expectedSelection"] = {k: expected_selection[k] for k in ("id", "signature")}
        tx = Transaction()
        self._deferred = True
        try:
            yield tx
        finally:
            self._deferred = False
            tx._closed = True
        if tx._commands:
            tx.result = self.call("editor_transaction", label=label, commands=tx._commands, **options)
        else:
            tx.result = {"label": label, "changed": False, "results": []}

    def finish_review(self, review_id: int, *, accept: bool) -> Object:
        """Finish only this provisional edit. A stale ID never undoes a later edit."""
        if type(accept) is not bool:
            raise ValueError("accept must be True or False.")
        return self.call("transaction_finish", reviewId=review_id, action="accept" if accept else "discard")

    def start_job(self, name: Literal["selector_preview", "mesh_proxy_build"], /, **args: Any) -> Job:
        """Submit one background operation to the running editor."""
        snapshot = self.call("job_start", name=name, arguments=args)
        return Job(self, snapshot["id"])

    def jobs(self) -> list[Object]:
        return self.call("job_list")["jobs"]
