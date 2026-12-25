"""Reusable selection planners. A skill gets observations, never an editor or an eval hook."""
from __future__ import annotations

from dataclasses import dataclass
import math
from typing import Protocol, Sequence

from ..client import Object
from ..depth import contact_boxes, estimate_box
from ..vision import Observation


class Skill(Protocol):
    """Return world-space select_box arguments, [] for the current selection, or None to stop."""

    def propose(self, views: Sequence[Observation], feedback: Sequence[str]) -> Sequence[Object] | None: ...


@dataclass(frozen=True)
class CurrentSelection:
    """Review what the user or GaussianSelector has already selected."""

    def propose(self, views: Sequence[Observation], feedback: Sequence[str]) -> list[Object] | None:
        return None if feedback else []


@dataclass(frozen=True)
class BoxSelection:
    """Use one or more existing world-space boxes as the foreground."""

    boxes: Sequence[Object]

    def propose(self, views: Sequence[Observation], feedback: Sequence[str]) -> Sequence[Object] | None:
        if not self.boxes:
            raise ValueError("Provide at least one box.")
        return None if feedback else self.boxes


@dataclass(frozen=True)
class DepthSubject:
    """Estimate a centered, upright subject from orbit depth in a Z-up scene.

    Increase the margin on a second attempt only if the first selection was
    too small. Never silently fall back to selecting a whole layer.
    """

    ground_z: float
    clearance: float = 0.13
    include_contacts: bool = True

    def propose(self, views: Sequence[Observation], feedback: Sequence[str]) -> list[Object] | None:
        if feedback and not all("insufficient projected grid coverage" in text for text in feedback):
            return None
        box = estimate_box(views, ground_z=self.ground_z, clearance=self.clearance)
        # A low-resolution grid samples surface interiors. Expand horizontally
        # and at the top by one sample, leaving the clearance plane fixed.
        camera = views[0].camera
        spacing = 2 * camera["radius"] * math.tan(math.radians(camera["fovY"])/2) / views[0].depth["height"]
        pad = spacing * (1.25 if feedback else .6)
        for axis in (0, 1):
            delta = abs(box["center"][axis] - camera["target"][axis])
            if delta < spacing:
                # Sampling can miss the far edge of a centered subject.
                box["center"][axis] = camera["target"][axis]
                box["size"][axis] += 2 * delta
        box["center"][2] += pad / 2
        box["size"] = [x + scale * pad for x, scale in zip(box["size"], (2, 2, 1))]
        contacts = contact_boxes(views, box, ground_z=self.ground_z,
                                 clearance=self.clearance) if self.include_contacts else []
        return [box, *contacts]
