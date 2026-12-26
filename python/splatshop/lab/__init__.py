"""File-backed experiment API. Never execute scripts supplied via EditorApi or MCP."""

from __future__ import annotations

import json
import os
from pathlib import Path
import re
import subprocess
import sys
import time
import uuid

from . import supervisor
from .skills import SkillStore, code_hash, create_environment, folder, name_of
from .supervisor import clean_env, digest, plain, read, save


class Lab:
    """Use a dedicated output root shared with the local editor.

    The caller controls approval. This is process separation, not an OS sandbox.
    Scripts run with user privileges. Only start code you trust.
    """

    def __init__(self, root=None, *, editor=None, python=None, approve=None, assistant=False):
        output = root or os.getenv("SPLATSHOP_MCP_OUTPUT_ROOT")
        if not output:
            raise ValueError("Configure SPLATSHOP_MCP_OUTPUT_ROOT for local experiments")
        self.output = Path(output).resolve(strict=True)
        self.root = folder(self.output, "splatshop-lab", create=True)
        self.jobs = folder(self.root, "runs", create=True)
        self.skills = SkillStore(self.root)
        self.editor, self.approve = editor, approve
        self.python = Path(python or os.getenv("SPLATSHOP_LAB_PYTHON") or sys.executable).absolute()
        self._children = {}
        self._assistant = assistant

    def create_environment(self, name):
        return create_environment(self.root, name)

    def _editor(self):
        if self.editor is None:
            from ..client import Editor

            self.editor = Editor()
        return self.editor

    def _job(self, job):
        if not isinstance(job, str) or not re.fullmatch("[a-f0-9]{32}", job):
            raise ValueError("Invalid experiment ID")
        directory = folder(self.jobs, job)
        if not directory.is_dir():
            raise ValueError("Unknown experiment ID")
        return directory

    def _authorize(self, operation, **details):
        if self.approve is None or self.approve({"operation": operation, **details}) is not True:
            raise PermissionError("Explicit approval required for " + operation)

    def capture(self, layer, *, width=640, height=360, yaw=(0, -120, 120)):
        snapshots = folder(self.root, "snapshots", create=True)
        target = snapshots / uuid.uuid4().hex
        result = self._editor().call(
            "experiment_snapshot",
            id=layer,
            path=target.relative_to(self.output).as_posix(),
            width=width,
            height=height,
            yawDegrees=list(yaw),
        )
        if read(plain(target / "manifest.json")) != result:
            raise ValueError("Snapshot mismatch. Use the editor's output root.")
        return target

    def start(
        self,
        snapshot,
        code,
        *,
        params=None,
        device="cpu",
        timeout=300,
        max_bytes=1024**3,
        threads=2,
        model="",
        environment=None,
        origin=None,
        resume=None,
    ):
        snapshot = Path(snapshot).resolve(strict=True)
        if snapshot.parent != self.root / "snapshots":
            raise ValueError("Use an input snapshot from this workspace")
        manifest = read(plain(snapshot / "manifest.json"))
        if manifest.get("format") != "splatshop.rows.v1":
            raise ValueError("Unknown snapshot format")
        if plain(snapshot / "rows.bin").stat().st_size != manifest["count"] * manifest["stride"]:
            raise ValueError("Truncated snapshot")
        if device not in ("cpu", "cuda") or type(timeout) != int or not 1 <= timeout <= 86400:
            raise ValueError("Expected cpu/cuda and a timeout of 1 to 86400 seconds")
        if (
            type(threads) != int
            or not 1 <= threads <= 64
            or type(max_bytes) != int
            or not 1 <= max_bytes <= 64 * 1024**3
        ):
            raise ValueError("Invalid resource limits")
        if not isinstance(model, str) or len(model) > 128 or (model and not model.isprintable()):
            raise ValueError("Provide a model identifier")
        if params is None:
            params = {}
        if not isinstance(params, dict) or len(json.dumps(params, allow_nan=False)) > 32768:
            raise ValueError("Expected a small parameter object")
        python = (
            self.python
            if not environment
            else folder(self.root, "envs", name_of(environment))
            / ("Scripts/python.exe" if os.name == "nt" else "bin/python")
        )
        if not python.is_file():
            raise ValueError("Configure a local Python interpreter")
        spec = dict(
            input=str(snapshot),
            stamp=manifest["stamp"],
            layer=manifest["id"],
            python=str(python),
            timeout=timeout,
            maxBytes=max_bytes,
            threads=threads,
            device=device,
            model=model,
            environment=environment,
            origin=origin,
            sha256=code_hash(code),
            created=time.time(),
        )
        if resume:
            previous = self._job(resume)
            if self.status(resume)["status"] not in ("failed", "timed_out", "cancelled", "interrupted"):
                raise ValueError("Only interrupted or failed work can be resumed")
            spec["parent"] = resume
            checkpoint = previous / "output" / "checkpoint.bin"
            if checkpoint.exists():
                spec["resume"] = str(plain(checkpoint))
        self._authorize("run_python", code=code, params=params, **spec)
        job = uuid.uuid4().hex
        directory = folder(self.jobs, job, create=True)
        (directory / "output").mkdir()
        (directory / "run.py").write_bytes(code.encode())
        save(directory / "params.json", params)
        spec["paramsHash"] = digest(directory / "params.json")
        save(directory / "spec.json", spec)
        save(directory / "state.json", {"status": "queued"})
        try:
            flags = getattr(subprocess, "CREATE_NO_WINDOW", 0)
            if self._assistant and os.name == "nt":
                # The approved supervisor must survive provider/worker restarts.
                flags |= subprocess.CREATE_BREAKAWAY_FROM_JOB
            self._children[job] = subprocess.Popen(
                [sys.executable, "-I", "-B", str(Path(supervisor.__file__).absolute()), str(directory)],
                env=clean_env(),
                cwd=directory,
                stdin=subprocess.DEVNULL,
                stdout=subprocess.DEVNULL,
                stderr=subprocess.DEVNULL,
                start_new_session=os.name != "nt",
                creationflags=flags,
            )
        except OSError:
            save(directory / "state.json", {"status": "failed", "error": "Cannot launch supervisor"})
            raise
        return job

    def status(self, job):
        directory = self._job(job)
        spec = read(directory / "spec.json")
        state = read(directory / "state.json")
        child = self._children.get(job)
        if child and child.poll() is not None:
            self._children.pop(job)
        if state["status"] in ("queued", "running"):
            heartbeat = directory / "heartbeat"
            last = heartbeat.stat().st_mtime if heartbeat.exists() else spec["created"]
            if time.time() - last > 30:
                state = dict(
                    status="interrupted", error="No worker heartbeat. Checkpoint may be available."
                )
        progress = directory / "output/progress.json"
        if state["status"] == "running" and progress.exists():
            # A script may be replacing its progress file while we read it.
            try:
                value = read(plain(progress))["fraction"]
                if type(value) in (float, int) and 0 <= value <= 1:
                    state["progress"] = value
            except (OSError, KeyError, TypeError, ValueError):
                pass
        review = directory / "review.json"
        if review.exists():
            state["review"] = read(review)
        return dict(
            id=job,
            created=spec["created"],
            device=spec["device"],
            model=spec["model"],
            origin=spec.get("origin"),
            checkpoint=(directory / "output/checkpoint.bin").is_file(),
            **state,
        )

    def list(self, limit=20):
        entries = (p for p in self.jobs.iterdir() if (p / "state.json").is_file())
        items = []
        for p in sorted(entries, key=lambda p: p.stat().st_mtime, reverse=True)[:limit]:
            if not re.fullmatch("[a-f0-9]{32}", p.name):
                continue
            try:
                items.append(self.status(p.name))
            except (KeyError, TypeError, OSError, ValueError):
                items.append({"id": p.name, "status": "unreadable"})
        return items

    def wait(self, job, timeout=300):
        end = time.monotonic() + timeout
        while (state := self.status(job))["status"] in ("queued", "running"):
            if time.monotonic() > end:
                raise TimeoutError("Still running. Query the same experiment ID.")
            time.sleep(0.15)
        if job in self._children:
            self._children.pop(job).wait(timeout=5)
        return state

    def cancel(self, job):
        if self.status(job)["status"] in ("queued", "running"):
            (self._job(job) / "cancel").touch()
        return self.status(job)

    def _source(self, job):
        directory = self._job(job)
        spec = read(plain(directory / "spec.json"))
        code = plain(directory / "run.py").read_bytes().decode("utf8")
        if (
            code_hash(code) != spec["sha256"]
            or digest(plain(directory / "params.json")) != spec["paramsHash"]
        ):
            raise ValueError("Stored source or parameters changed")
        return spec, code, read(directory / "params.json")

    def resume(self, job, *, timeout=None, model=None):
        spec, code, params = self._source(job)
        return self.start(
            spec["input"],
            code,
            params=params,
            device=spec["device"],
            timeout=spec["timeout"] if timeout is None else timeout,
            max_bytes=spec["maxBytes"],
            threads=spec["threads"],
            model=spec["model"] if model is None else model,
            environment=spec["environment"],
            origin=spec["origin"],
            resume=job,
        )

    def preview(self, job):
        state = self.status(job)
        if (
            state["status"] != "succeeded"
            or state["kind"] == "analysis"
            or state.get("review", {}).get("status") in ("pending", "accepted")
        ):
            raise ValueError("Expected an uncommitted candidate")
        spec, _, _ = self._source(job)
        path = plain(self._job(job) / "output/candidate.bin")
        if digest(path) != state["candidateHash"]:
            raise ValueError("Candidate changed after completion")
        with self._editor().transaction("Lab " + job[:12], review=True) as tx:
            tx.call(
                "experiment_apply",
                id=spec["layer"],
                stamp=spec["stamp"],
                kind=state["kind"],
                path=path.relative_to(self.output).as_posix(),
            )
        result = tx.result
        review = {
            "status": "pending" if result["changed"] else "unchanged",
            "reviewId": result.get("reviewId"),
            "result": result["results"][0],
        }
        save(self._job(job) / "review.json", review)
        return review

    def finish(self, job, action):
        if action not in ("accept", "discard", "undo"):
            raise ValueError("Unknown review action")
        review = self.status(job).get("review", {})
        if review.get("status") != ("accepted" if action == "undo" else "pending"):
            raise ValueError("Review is not in the expected state")
        spec = read(self._job(job) / "spec.json")
        if self._editor().call("experiment_session")["session"] != spec["stamp"].split("-")[0]:
            raise ValueError("The editor restarted. Review has expired.")
        if action == "undo":
            self._editor().call("history_step", action="undo", expectedEditId=review["reviewId"])
        else:
            self._editor().call("transaction_finish", reviewId=review["reviewId"], action=action)
        review["status"] = {"accept": "accepted", "discard": "discarded", "undo": "undone"}[action]
        save(self._job(job) / "review.json", review)
        return review

    def publish(self, job, name, description, *, defaults=None, instructions=""):
        state = self.status(job)
        if state["status"] != "succeeded" or (
            state["kind"] != "analysis"
            and state.get("review", {}).get("status") not in ("accepted", "unchanged")
        ):
            raise ValueError("Validate the experiment before publishing it")
        spec, code, _ = self._source(job)
        # Parameters may contain scene IDs or client data. Save only explicitly
        # chosen reusable defaults. Never bundle snapshots or run credentials.
        self._authorize(
            "publish_skill",
            name=name,
            description=description,
            job=job,
            code=code,
            defaults=defaults,
            instructions=instructions,
        )
        return self.skills.publish(
            name,
            description,
            code,
            defaults or {},
            instructions=instructions,
            origin={"job": job, "sha256": spec["sha256"]},
        )

    def run_skill(self, name, snapshot, *, version=None, params=None, **options):
        if params is not None and not isinstance(params, dict):
            raise ValueError("Expected skill parameters as an object")
        skill = self.skills.load(name, version)
        return self.start(
            snapshot,
            skill["code"],
            params={**skill["defaults"], **(params or {})},
            origin={"skill": name, "version": skill["version"]},
            **options,
        )
