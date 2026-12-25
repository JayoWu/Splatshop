"""Review a static Gaussian selection across desktop viewpoints.

Projection counts include occluded centers. Depth belongs to the whole scene,
so agreement with the coarse projected mask does not establish visibility or
object identity. Keep the images for visual review before destructive edits.
"""
from __future__ import annotations

from dataclasses import dataclass, field
import math
from statistics import median
from typing import Iterable

from .client import Editor, EditorError, Object


@dataclass(frozen=True)
class Observation:
    image: bytes = field(repr=False)
    evidence: Object = field(repr=False)
    camera: Object
    depth: Object = field(repr=False)

    def summary(self) -> Object:
        """Compact, JSON-ready diagnostics, excluding images and dense arrays."""
        return {"camera": self.camera,
                "evidence": {k: v for k, v in self.evidence.items() if k not in ("mask", "camera")},
                "depth": {k: v for k, v in self.depth.items() if k != "values"}}


def _identity(evidence: Object) -> tuple:
    return tuple(evidence[key] for key in ("id", "signature", "live", "selected"))


def _projection(evidence: Object) -> float:
    """Validate the native top-left grid and return the in-frustum fraction."""
    layer, signature, live, selected = _identity(evidence)
    projected = evidence["projected"]
    if (not all(type(n) is int for n in (layer, live, selected, projected))
            or not 0 <= projected <= selected <= live or not isinstance(signature, str) or not signature):
        raise EditorError("Invalid layer, selection signature or projected counts.")
    gw, gh, mask = evidence["gridWidth"], evidence["gridHeight"], evidence["mask"]
    if ((gw, gh) != (64, 36) or not isinstance(mask, list) or len(mask) != gh or
            any(not isinstance(row, str) or len(row) != gw or set(row) - {"0", "1"} for row in mask)):
        raise EditorError("Invalid selection projection grid.")
    occupied = sum(row.count("1") for row in mask)
    if (bool(occupied) != bool(projected) or occupied > projected
            or not math.isclose(evidence["coverage"], occupied / (gw * gh), abs_tol=1e-6)):
        raise EditorError("Grid coverage and projected counts disagree.")
    rect = evidence["rect"]
    if projected and (not isinstance(rect, list) or len(rect) != 4 or
                      not (0 <= rect[0] <= rect[2] <= 1 and 0 <= rect[1] <= rect[3] <= 1)):
        raise EditorError("Missing or invalid projected selection bounds.")
    return projected / selected if selected else 0.0


def _depth_stats(depth: Object, evidence: Object) -> Object:
    width, height, values = depth["width"], depth["height"], depth["values"]
    if (type(width) is not int or type(height) is not int or not 1 <= min(width, height)
            or max(width, height) > 96 or len(values) != width * height):
        raise EditorError("Depth raster dimensions do not match its values.")
    gw, gh, mask = evidence["gridWidth"], evidence["gridHeight"], evidence["mask"]
    hits, overlap = [], []
    samples = 0
    for index, z in enumerate(values):
        if type(z) not in (float, int) or not math.isfinite(z) or z < 0:
            raise EditorError("Depth must contain finite camera Z or zero for missing samples.")
        y, x = divmod(index, width)
        # Map depth sample centers to the mask, both in top-left row order.
        covered = mask[(2*y+1)*gh // (2*height)][(2*x+1)*gw // (2*width)] == "1"
        samples += covered
        if z > 0:
            hits.append(z)
            if covered:
                overlap.append(z)
    if depth.get("validPixels", len(hits)) != len(hits):
        raise EditorError("Depth valid-pixel count does not match its values.")
    return dict(validFraction=len(hits) / len(values), medianDepth=median(hits) if hits else None,
                maskSamples=samples, maskValidPixels=len(overlap),
                maskDepthFraction=len(overlap) / samples if samples else 0.0,
                maskMedianDepth=median(overlap) if overlap else None)


def _check_scene(state: Object, layer_id: int) -> None:
    layer = next((item for item in state["scene"]["layers"] if item["id"] == layer_id), None)
    if not layer or layer["kind"] != "3dgs" or not layer["visible"] or layer["loading"]:
        raise EditorError("A visible, loaded static 3DGS layer is required.")
    render = state["render"]
    if render["renderer"] != "3dgs" or render["multiview"]["enabled"] or state["camera"]["studio"]["open"]:
        raise EditorError("Use single-view desktop 3DGS with Camera Studio closed.")


def _observe(editor: Editor, layer_id: int, state: Object, max_side: int) -> Observation:
    # The server dispatches at most one request per rendered frame. Bracket the
    # two captures with both scene metadata and the selection-specific digest.
    evidence = editor.call("selection_inspect", id=layer_id)
    if evidence["id"] != layer_id or evidence["camera"] != state["camera"]:
        raise EditorError("Unexpected selection layer or rendered camera.")
    projected_fraction = _projection(evidence)
    image = editor.capture(max_side)
    depth = editor.call("depth_capture", maxSide=96, values=True)
    if evidence != editor.call("selection_inspect", id=layer_id) or state != editor.state():
        raise EditorError("Selection, camera or scene changed during capture.")
    render = state["render"]
    if (depth["sourceWidth"], depth["sourceHeight"]) != (render["width"], render["height"]):
        raise EditorError("Depth and viewport resolutions disagree.")
    return Observation(image, dict(evidence, projectedFraction=projected_fraction), state["camera"],
                       dict(depth, **_depth_stats(depth, evidence)))


def observe(editor: Editor, layer_id: int, *, max_side: int = 960) -> Observation:
    """Capture one stable view. An empty selection is valid for initial observation."""
    state = editor.state()
    _check_scene(state, layer_id)
    return _observe(editor, layer_id, state, max_side)


def _distinct(a: Object, b: Object) -> bool:
    # Compare orbit directions, not raw yaw. Full turns and polar views can
    # otherwise provide duplicate evidence even when the yaw values differ.
    pa, pb = a["pitch"], b["pitch"]
    dot = math.sin(pa)*math.sin(pb) + math.cos(pa)*math.cos(pb)*math.cos(a["yaw"] - b["yaw"])
    return dot <= math.cos(math.radians(10)) + 1e-12


def scan_views(editor: Editor, layer_id: int, *,
               offsets: Iterable[float] = (0.0, 2.0943951024, -2.0943951024),
               max_side: int = 960) -> list[Observation]:
    """Orbit relative to the initial yaw in radians. Require 10° between directions."""
    baseline = editor.state()
    _check_scene(baseline, layer_id)
    initial = baseline["camera"]
    cameras = []
    for offset in offsets:
        if type(offset) not in (int, float) or not math.isfinite(offset):
            raise ValueError("Yaw offsets must be finite radians.")
        camera = dict(initial, yaw=initial["yaw"] + offset)
        if abs(camera["yaw"]) > 10_000 or any(not _distinct(camera, c) for c in cameras):
            raise ValueError("Use valid camera angles at least 10 degrees apart.")
        cameras.append(camera)
    if len(cameras) < 2:
        raise ValueError("Provide at least two distinct yaw offsets.")

    # Check the native interaction guard before moving the camera. A pending
    # GaussianSelector preview would otherwise be invalidated by the first move.
    original = editor.call("selection_inspect", id=layer_id)
    if original["id"] != layer_id or original["camera"] != initial:
        raise EditorError("Selection or camera changed before the scan.")
    views: list[Observation] = []
    with editor.preserve_camera():
        previous = baseline
        for camera in cameras:
            if editor.state() != previous:
                raise EditorError("Scene or camera changed between views.")
            editor.camera_set(yaw=camera["yaw"])
            # Observe the next rendered frame, not the return value of camera_set.
            state = editor.state()
            if state != dict(baseline, camera=camera):
                raise EditorError("The scene or rendered camera does not match the requested view.")
            view = _observe(editor, layer_id, state, max_side)
            if _identity(view.evidence) != _identity(original):
                raise EditorError("The layer or selection changed between views.")
            views.append(view)
            previous = state
    return views


def verify_views(views: Iterable[Observation], *, min_coverage: float = 0.005,
                 min_projected: float = 0.7) -> list[str]:
    """Return rejection reasons. Passing these checks does not prove semantic accuracy."""
    if not 0 <= min_coverage <= 1 or not 0 <= min_projected <= 1:
        raise ValueError("Verification thresholds must be between zero and one.")
    reasons: list[str] = []
    cameras: list[Object] = []
    identity = None
    for i, view in enumerate(views):
        prefix = f"View {i + 1}: "
        try:
            evidence = view.evidence
            fraction = _projection(evidence)
            stats = _depth_stats(view.depth, evidence)
            if evidence["camera"] != view.camera or not all(
                    math.isfinite(view.camera[key]) for key in ("yaw", "pitch")):
                reasons.append(prefix + "invalid or inconsistent camera.")
            if identity is None:
                identity = _identity(evidence)
            if _identity(evidence) != identity:
                reasons.append(prefix + "selection signature, layer or counts changed.")
            if not view.image:
                reasons.append(prefix + "missing viewport image.")
            if not evidence["selected"]:
                reasons.append(prefix + "empty selection.")
            if not fraction or fraction < min_projected:
                reasons.append(prefix + "insufficient projected selection.")
            if not evidence["coverage"] or evidence["coverage"] < min_coverage:
                reasons.append(prefix + "insufficient projected grid coverage.")
            if not stats["validFraction"] or not stats["maskDepthFraction"]:
                reasons.append(prefix + "no valid scene depth in the projected mask.")
            if any(not _distinct(view.camera, c) for c in cameras):
                reasons.append(prefix + "view direction is less than 10 degrees from another view.")
            cameras.append(view.camera)
        except (EditorError, TypeError, ValueError, KeyError, IndexError) as exc:
            reasons.append(prefix + f"invalid observation ({exc}).")
    if len(cameras) < 2:
        reasons.append("At least two valid viewpoints are required.")
    return reasons
