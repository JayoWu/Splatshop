"""Explicitly registered, trusted local planners. A name never imports code."""
from __future__ import annotations

from copy import deepcopy
from dataclasses import dataclass
import math
import re
from typing import Callable

from ..client import Object
from .selection import BoxSelection, CurrentSelection, DepthSubject, Skill


@dataclass(frozen=True)
class _Entry:
    factory: Callable[..., Skill]
    description: str
    properties: Object
    required: tuple[str, ...]


class SkillRegistry:
    """Local allowlist of selection planners with a small parameter schema."""

    def __init__(self) -> None:
        self._entries: dict[str, _Entry] = {}

    def register(self, name: str, factory: Callable[..., Skill], description: str, *,
                 properties: Object | None = None, required: tuple[str, ...] = ()) -> None:
        if not isinstance(name, str) or not re.fullmatch(r"[a-z][a-z0-9_]{0,39}", name):
            raise ValueError("Invalid skill name.")
        if name in self._entries:
            raise ValueError(f"Duplicate skill: {name}")
        props = deepcopy(properties) if properties is not None else {}
        if not callable(factory) or not description or not set(required) <= props.keys():
            raise ValueError("Invalid skill registration.")
        for field, schema in props.items():
            if field == "id" or schema.get("type") not in ("number", "integer", "boolean", "string", "array"):
                raise ValueError(f"Unsupported skill parameter: {field}")
        self._entries[name] = _Entry(factory, description, props, tuple(required))

    def catalog(self) -> list[Object]:
        return [{"name": name, "description": item.description,
                 "inputSchema": {"type": "object", "properties": deepcopy(item.properties),
                                 "required": list(item.required), "additionalProperties": False}}
                for name, item in sorted(self._entries.items())]

    def create(self, name: str, parameters: Object | None = None) -> Skill:
        if not isinstance(name, str) or name not in self._entries:
            raise ValueError("Unknown selection skill. Check the local skill catalog.")
        item = self._entries[name]
        args = {} if parameters is None else deepcopy(parameters)
        if not isinstance(args, dict) or args.keys() - item.properties.keys() or not set(item.required) <= args.keys():
            raise ValueError(f"Unexpected or missing parameters for {name}.")
        for field, value in args.items():
            schema = item.properties[field]
            kind = schema["type"]
            valid = {"number": (float, int), "integer": (int,), "boolean": (bool,),
                     "string": (str,), "array": (list,)}[kind]
            if type(value) not in valid:
                raise ValueError(f"Invalid {field}.")
            if kind in ("number", "integer") and (
                not math.isfinite(value) or not schema.get("minimum", -math.inf) <= value <= schema.get("maximum", math.inf)
            ):
                raise ValueError(f"Invalid {field}.")
            if kind == "array" and not schema.get("minItems", 0) <= len(value) <= schema.get("maxItems", math.inf):
                raise ValueError(f"Invalid number of elements for {field}.")
        planner = item.factory(**args)
        if not callable(getattr(planner, "propose", None)):
            raise TypeError("A selection skill must implement propose().")
        return planner


def _boxes(boxes: list[Object]) -> BoxSelection:
    # Validate the whole proposal before requesting access to any images.
    for box in boxes:
        if (not isinstance(box, dict) or not {"center", "size"} <= box.keys() or
                box.keys() - {"center", "size", "degrees"}):
            raise ValueError("A box requires center, size and optional degrees.")
        for key, values in box.items():
            lo, hi = _limits[key]
            if (not isinstance(values, (tuple, list)) or len(values) != 3 or
                    any(type(x) not in (int, float) or not lo <= x <= hi for x in values)):
                raise ValueError(f"Invalid box {key}.")
    return BoxSelection(boxes)


_limits = {"center": (-1e9, 1e9), "size": (.0001, 1e9), "degrees": (-36000, 36000)}


def default_registry() -> SkillRegistry:
    registry = SkillRegistry()
    registry.register("current", CurrentSelection, "Use the active Gaussian selection without generating boxes.")
    registry.register("depth", DepthSubject, "Estimate a centered upright subject from three views. "
                      "Requires a known ground Z in world units.", properties={
                          "ground_z": {"type": "number"},
                          "clearance": {"type": "number", "minimum": 0},
                          "include_contacts": {"type": "boolean"},
                      }, required=("ground_z",))
    fields = {key: {"type": "array", "items": {"type": "number", "minimum": lo, "maximum": hi},
                    "minItems": 3, "maxItems": 3} for key, (lo, hi) in _limits.items()}
    registry.register("box", _boxes, "Use explicit world-space boxes, not image coordinates.",
                      properties={"boxes": {"type": "array", "minItems": 1, "maxItems": 31,
                                  "items": {"type": "object", "properties": fields,
                                      "required": ["center", "size"], "additionalProperties": False}}},
                      required=("boxes",))
    return registry
