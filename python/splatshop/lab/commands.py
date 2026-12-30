"""Shared command surface for local /lab commands, models and the CLI."""

from __future__ import annotations

import re
import time

from . import Lab


def _wait_option(args):
    wait = args.pop("wait", 0)
    if type(wait) != int or not 0 <= wait <= 60:
        raise ValueError("wait must be between 0 and 60 seconds")
    return wait


def _poll(lab, job, wait):
    end = time.monotonic() + wait
    state = lab.status(job)
    while state["status"] in ("queued", "running") and time.monotonic() < end:
        time.sleep(0.2)
        state = lab.status(job)
    return state


def execute(lab: Lab, action: str, args: dict):
    if type(args) is not dict:
        raise ValueError("Expected JSON object")
    p = dict(args)
    if action == "skills":
        return lab.skills.catalog()
    if action == "list":
        return lab.list()
    if action == "capabilities":
        return lab.providers.capabilities()
    if action == "providers":
        return lab.providers.catalog(**p)
    if action == "assets":
        return lab.assets.catalog()
    if action == "asset":
        return lab.assets.inspect(**p)
    if action == "compute":
        wait = _wait_option(p)
        allowed = {
            "capability",
            "provider",
            "version",
            "asset",
            "snapshot",
            "params",
            "device",
            "environment",
            "timeout",
            "threads",
            "max_bytes",
        }
        if set(p) - allowed:
            raise ValueError("Unknown compute options")
        return _poll(lab, lab.compute(**p), wait)
    if action in ("capture", "start", "skill"):
        snapshot = p.pop("snapshot", None)
        if snapshot is None:
            layer = p.pop("id", None)
            if layer is None:
                selected = [
                    x["id"]
                    for x in lab._editor().state()["scene"]["layers"]
                    if x["kind"] == "3dgs" and x["selected"] and x["visible"] and not x["loading"]
                ]
                if len(selected) != 1:
                    raise ValueError("Select a single Gaussian layer or provide id")
                layer = selected[0]
            snapshot = lab.capture(
                layer,
                width=p.pop("width", 640),
                height=p.pop("height", 360),
                yaw=p.pop("yaw", [0, -120, 120]),
            ).name
        if not isinstance(snapshot, str) or not re.fullmatch("[0-9a-f]{32}", snapshot):
            raise ValueError("Invalid snapshot ID")
        if action == "capture":
            return {"snapshot": snapshot}
        source = lab.root / "snapshots" / snapshot
        wait = _wait_option(p)
        options = {
            k: p.pop(k)
            for k in ("params", "device", "model", "timeout", "threads", "max_bytes", "environment")
            if k in p
        }
        if action == "skill":
            name, version = p.pop("name"), p.pop("version", None)
            if p:
                raise ValueError("Unknown skill options")
            job = lab.run_skill(name, source, version=version, **options)
        else:
            if set(p) != {"code"}:
                raise ValueError("Provide code and valid run options")
            job = lab.start(source, p["code"], **options)
        return dict(_poll(lab, job, wait), snapshot=snapshot)
    job = p.pop("job")
    if action == "status":
        return lab.status(job)
    if action == "cancel":
        lab._authorize("cancel", job=job)
        return lab.cancel(job)
    if action == "resume":
        return lab.status(lab.resume(job, **p))
    if action == "preview":
        return lab.preview(job)
    if action in ("accept", "discard", "undo"):
        return lab.finish(job, action)
    if action == "publish":
        return lab.publish(job, **p)
    raise ValueError("Unknown experiment action")
