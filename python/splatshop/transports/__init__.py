"""Request boundary shared by the private worker and standalone SDK."""
from __future__ import annotations

import math
import time
from typing import Any, Protocol

Object = dict[str, Any]


class EditorError(RuntimeError):
    """Editor operation, protocol or connection failure."""


def _positive(seconds: float) -> float:
    if not math.isfinite(seconds) or seconds <= 0:
        raise ValueError("Timeout and poll interval must be finite and positive.")
    return seconds


def _remaining(deadline: float) -> float:
    remaining = deadline - time.monotonic()
    if remaining <= 0:
        raise TimeoutError("Editor wait timed out. The operation was not cancelled.")
    return remaining


class Transport(Protocol):
    def request(self, method: str, params: Object, deadline: float | None = None) -> Object: ...
