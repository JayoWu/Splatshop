"""Estimate an axis-aligned foreground box from orbit-camera depth observations."""
from __future__ import annotations

from collections import defaultdict
import math
from statistics import median
from typing import Iterable

from .vision import Observation

_SEARCH_RADIUS = 0.55  # Fraction of orbit radius around the shared target.


def _unproject(view: Observation, index: int, floor: float):
    """Reproduce depth_capture sampling and OrbitControls::update in world space."""
    camera, depth = view.camera, view.depth
    tx, ty, tz = camera["target"]
    yaw, pitch, radius, fov = (camera[k] for k in ("yaw", "pitch", "radius", "fovY"))
    w, h = depth["width"], depth["height"]
    sw, sh = depth.get("sourceWidth", w), depth.get("sourceHeight", h)
    if (not all(math.isfinite(v) for v in (tx, ty, tz, yaw, pitch, radius, fov))
            or radius <= 0 or not 0 < fov < 180 or abs(math.cos(pitch)) < 0.1
            or not all(type(n) is int and n > 0 for n in (w, h, sw, sh))
            or w > sw or h > sh or len(depth["values"]) != w*h):
        raise ValueError("Invalid orbit camera or depth dimensions.")
    cy, sy = math.cos(yaw), math.sin(yaw)
    cp, sp = math.cos(pitch), math.sin(pitch)
    tangent = math.tan(math.radians(fov)/2)
    spacing = 2*radius*tangent/h
    samples = []
    for i, z in enumerate(depth["values"]):
        if type(z) not in (int, float) or not math.isfinite(z) or z < 0:
            raise ValueError("Depth must be finite camera Z, or zero for a missing hit.")
        if not z:
            continue
        row, col = divmod(i, w)
        px, py = (2*col+1)*sw//(2*w), (2*row+1)*sh//(2*h)
        # Camera Z is axial depth, so do not normalize this ray. The flip in
        # OrbitControls maps (right, up, radius-z) to (right, z-radius, up).
        right = (2*px+1-sw)*tangent*z/sh
        up = (sh-2*py-1)*tangent*z/sh
        forward = cp*(z-radius) - sp*up
        height = sp*(z-radius) + cp*up
        if tz+height <= floor or math.hypot(right, forward, height) >= _SEARCH_RADIUS*radius:
            continue
        central = z <= radius+spacing and math.hypot(col+.5-w/2, row+.5-h/2) <= max(2, h*.06)
        samples.append((tx+cy*right-sy*forward, ty+sy*right+cy*forward, tz+height, index, central))
    return spacing, samples


def _components(columns):
    # Connected XY columns join different visible faces of a solid even when
    # the camera cannot see the intervening roof. Ignore isolated depth hits.
    remaining = {key for key, points in columns.items() if len(points) >= 2}
    while remaining:
        stack = [remaining.pop()]
        group = []
        while stack:
            x, y = stack.pop()
            group.extend(columns[x, y])
            for i in range(x-1, x+2):
                for j in range(y-1, y+2):
                    if (i, j) in remaining:
                        remaining.remove((i, j))
                        stack.append((i, j))
        yield group


def contact_boxes(views: Iterable[Observation], body: dict, *, ground_z: float, clearance: float) -> list[dict]:
    """Extend the bottom only where dense depth samples suggest separated supports."""
    if not clearance:
        return []
    floor = ground_z + clearance
    clouds = [_unproject(view, i, floor) for i, view in enumerate(views)]
    spacing = median(step for step, _ in clouds)
    cx, cy, _ = body["center"]
    sx, sy, _ = body["size"]
    # Downsample before connecting nearby points so even a flat, dense
    # floor just above the cutoff has bounded work per occupied cell.
    cells = defaultdict(list)
    for _, samples in clouds:
        for x, y, z, *_ in samples:
            if z < floor + 1.2*spacing and abs(x-cx) < sx/2 and abs(y-cy) < sy/2:
                cells[round(x/spacing), round(y/spacing)].append((x, y))
    supports = []
    while cells:
        frontier = [next(iter(cells))]
        group = []
        while frontier:
            cell = frontier.pop()
            if cell not in cells:
                continue
            points = cells.pop(cell)
            group.extend(points)
            x, y = cell
            for i in range(-3, 4):
                for j in range(-3, 4):
                    adjacent = cells.get((x+i, y+j))
                    if adjacent and any(math.dist(a, b) <= 2.8*spacing for a in points for b in adjacent):
                        frontier.append((x+i, y+j))
        if len(group) < 4:
            continue
        xs, ys = zip(*group)
        w, h = max(xs)-min(xs)+2*spacing, max(ys)-min(ys)+2*spacing
        if w*h > .15*sx*sy:
            continue
        # Keep a small gap above the ground to avoid a thin carpet of floor hits.
        bottom = ground_z + min(.2*clearance, .2*spacing)
        supports.append(dict(center=[(min(xs)+max(xs))/2, (min(ys)+max(ys))/2, (floor+bottom)/2],
                             size=[w, h, floor-bottom]))
    return supports if len(supports) <= 12 else []


def estimate_box(views: Iterable[Observation], *, ground_z: float, clearance: float = 0.13) -> dict:
    """Propose select_box arguments for one centered, ground-supported object.

    Use at least three orbit directions surrounding the same target. The lower
    face is ground_z + clearance in world units. Only scene depth is used, so
    inspect the resulting selection before keeping it. Ambiguous estimates
    raise ValueError and never change the editor.
    """
    views = list(views)
    if (len(views) < 3 or not math.isfinite(ground_z) or not math.isfinite(clearance)
            or clearance < 0):
        raise ValueError("Need at least three views, a finite ground plane and nonnegative clearance.")
    tx, ty, tz = views[0].camera["target"]
    bottom = ground_z + clearance
    if tz <= bottom or any(tuple(v.camera["target"]) != (tx, ty, tz) for v in views):
        raise ValueError("Orbit views must share a target above the box floor.")
    angles = sorted(v.camera["yaw"] % math.tau for v in views)
    gaps = [b-a for a, b in zip(angles, angles[1:]+[angles[0]+math.tau])]
    if min(gaps) < math.radians(10)-1e-9 or max(gaps) > math.radians(200):
        raise ValueError("Need distinct orbit directions surrounding the target.")

    # Filter ground noise more aggressively for fitting than for the final box.
    floor = max(bottom, ground_z + .32*(tz-ground_z))
    clouds = [_unproject(view, i, floor) for i, view in enumerate(views)]
    spacing = median(s for s, _ in clouds)
    cell = 1.75*spacing
    columns = defaultdict(list)
    for _, points in clouds:
        for p in points:
            columns[math.floor((p[0]-tx)/cell), math.floor((p[1]-ty)/cell)].append(p)
    candidates = []
    for group in _components(columns):
        seeds = [0]*len(views)
        for _, _, _, i, central in group:
            seeds[i] += central
        if min(seeds) >= 3 and len(group) >= 16*len(views):
            candidates.append(group)
    if len(candidates) != 1:
        raise ValueError("No unique connected foreground supported by every central view.")

    group = candidates[0]
    # A wall or an unbounded patch of scenery can touch every center ray.
    # Reject support cut off by the search sphere instead of fitting its rim.
    rim = sum(math.dist(point[:3], (tx, ty, tz)) >= .95*_SEARCH_RADIUS*views[point[3]].camera["radius"]
              for point in group)
    if rim > .04*len(group):
        raise ValueError("Foreground extends beyond the search region. Reframe the object.")

    # Trim isolated edge depths and compensate for low-resolution sampling.
    trim = max(1, int(.015*len(group)))
    lower, upper = [], []
    for axis, target in enumerate((tx, ty, tz)):
        coords = sorted(p[axis] for p in group)
        lo = bottom if axis == 2 else coords[trim] - .5*spacing
        hi = coords[-trim-1] + .5*spacing
        if not lo < target < hi or hi-lo < 3*spacing:
            raise ValueError("Foreground does not enclose the target or is too small to resolve.")
        lower.append(lo)
        upper.append(hi)
    return {"center": [(a+b)/2 for a, b in zip(lower, upper)],
            "size": [b-a for a, b in zip(lower, upper)]}
