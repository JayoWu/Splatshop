"""Standalone supervisor. Always launched with -I, with no editor connection."""

from __future__ import annotations

import contextlib
import ctypes
import hashlib
import json
import math
import re
import os
from pathlib import Path
import signal
import subprocess
import sys
import time
import uuid


def read(path):
    if path.is_symlink() or path.stat().st_size > 1024 * 1024:
        raise ValueError("Invalid metadata file")
    return json.loads(path.read_text(encoding="utf8"))


def save(path, data):
    tmp = path.with_name(uuid.uuid4().hex + ".tmp")
    with tmp.open("x", encoding="utf8") as f:
        json.dump(data, f, ensure_ascii=False, allow_nan=False, indent=2)
    os.replace(tmp, path)


def digest(path):
    h = hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(1024 * 1024), b""):
            h.update(chunk)
    return h.hexdigest()


def plain(path):
    if not path.is_file() or path.is_symlink() or path.resolve() != path or path.stat().st_nlink != 1:
        raise ValueError("Expected a regular workspace file")
    return path


def clean_env():
    # Do not forward API keys, MCP tokens, global Python hooks or proxy credentials.
    keys = (
        "SYSTEMROOT",
        "WINDIR",
        "TEMP",
        "TMP",
        "TMPDIR",
        "PATH",
        "LANG",
        "LC_ALL",
        "CUDA_PATH",
        "LD_LIBRARY_PATH",
        "COMSPEC",
        "PATHEXT",
        "SYSTEMDRIVE",
    )
    return {k: os.environ[k] for k in keys if k in os.environ}


@contextlib.contextmanager
def allocation(root, device):
    # A kernel file lock is released even when the supervisor crashes.
    if device == "cpu":
        yield
        return
    with (root / "gpu.lock").open("a+b") as f:
        try:
            if os.name == "nt":
                import msvcrt

                f.seek(0)
                msvcrt.locking(f.fileno(), msvcrt.LK_NBLCK, 1)
            else:
                import fcntl

                fcntl.flock(f, fcntl.LOCK_EX | fcntl.LOCK_NB)
        except OSError as exc:
            raise RuntimeError("GPU busy in this workspace") from exc
        yield


def windows_group():
    """Kill descendants when this supervisor exits, including on editor shutdown."""
    from ctypes import wintypes as w

    kernel = ctypes.WinDLL("kernel32", use_last_error=True)
    kernel.CreateJobObjectW.argtypes = [ctypes.c_void_p, w.LPCWSTR]
    kernel.CreateJobObjectW.restype = w.HANDLE
    kernel.SetInformationJobObject.argtypes = [w.HANDLE, w.INT, ctypes.c_void_p, w.DWORD]
    kernel.AssignProcessToJobObject.argtypes = [w.HANDLE, w.HANDLE]
    kernel.CloseHandle.argtypes = [w.HANDLE]

    class Basic(ctypes.Structure):
        _fields_ = [
            ("times", ctypes.c_int64 * 2),
            ("flags", w.DWORD),
            ("min", ctypes.c_size_t),
            ("max", ctypes.c_size_t),
            ("limit", w.DWORD),
            ("affinity", ctypes.c_size_t),
            ("priority", w.DWORD),
            ("scheduling", w.DWORD),
        ]

    class Limits(ctypes.Structure):
        _fields_ = [("basic", Basic), ("io", ctypes.c_uint64 * 6), ("memory", ctypes.c_size_t * 4)]

    info = Limits()
    info.basic.flags = 0x2000  # JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE
    handle = kernel.CreateJobObjectW(None, None)
    if not handle or not kernel.SetInformationJobObject(
        handle, 9, ctypes.byref(info), ctypes.sizeof(info)
    ):
        raise ctypes.WinError(ctypes.get_last_error())
    return kernel, handle


def execute(directory, spec):
    out = directory / "output"
    env = clean_env()
    env.update(
        SPLATSHOP_INPUT=spec["input"],
        SPLATSHOP_OUTPUT=str(out),
        SPLATSHOP_PARAMS=str(directory / "params.json"),
        SPLATSHOP_DEVICE=spec["device"],
        SPLATSHOP_MODEL=spec["model"],
        CUDA_VISIBLE_DEVICES="0" if spec["device"] == "cuda" else "",
        OMP_NUM_THREADS=str(spec["threads"]),
        MKL_NUM_THREADS=str(spec["threads"]),
        OPENBLAS_NUM_THREADS=str(spec["threads"]),
    )
    if spec.get("resume"):
        env["SPLATSHOP_CHECKPOINT"] = spec["resume"]
    script = plain(directory / "run.py")
    if digest(script) != spec["sha256"] or digest(plain(directory / "params.json")) != spec["paramsHash"]:
        raise ValueError("Run changed after approval")
    start = time.monotonic()
    with (directory / "run.log").open("xb") as log:
        group = windows_group() if os.name == "nt" else None
        # The child waits for our signal before executing the approved code.
        boot = (
            "import sys,pathlib; sys.stdin.buffer.read(1)==b'1' or sys.exit(1); "
            "p=pathlib.Path('run.py').absolute(); sys.argv=[str(p)]; "
            "exec(compile(p.read_text(encoding='utf8'),str(p),'exec'),"
            "{'__name__':'__main__','__file__':str(p)})"
        )
        proc = None
        try:
            proc = subprocess.Popen(
                [spec["python"], "-I", "-B", "-u", "-c", boot],
                cwd=directory,
                stdin=subprocess.PIPE,
                stdout=log,
                stderr=log,
                env=env,
                start_new_session=os.name != "nt",
                creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0),
            )
            if group and not group[0].AssignProcessToJobObject(group[1], int(proc._handle)):
                raise ctypes.WinError(ctypes.get_last_error())
            proc.stdin.write(b"1")
            proc.stdin.close()
            while True:
                now = time.monotonic()
                if (directory / "cancel").exists():
                    return {"status": "cancelled"}
                if now - start > spec["timeout"]:
                    return {"status": "timed_out"}
                size = (directory / "run.log").stat().st_size
                size += sum(
                    f.stat().st_size for f in out.rglob("*") if f.is_file() and not f.is_symlink()
                )
                if size > spec["maxBytes"]:
                    raise RuntimeError("Output budget exceeded")
                code = proc.poll()
                if code is not None:
                    if code:
                        raise RuntimeError(f"Worker exit {code}. Inspect local run.log")
                    break
                (directory / "heartbeat").touch()
                time.sleep(0.2)
        finally:
            if group:
                group[0].CloseHandle(group[1])
            elif proc:
                with contextlib.suppress(ProcessLookupError):
                    os.killpg(proc.pid, signal.SIGKILL)
            if proc and proc.poll() is None:
                proc.kill()
                proc.wait(timeout=5)
    receipt = read(plain(out / "result.json"))
    kind = receipt["kind"]
    if kind not in ("selection", "layer", "analysis"):
        raise ValueError("Unsupported result kind")
    result = {"status": "succeeded", "kind": kind, "elapsed": round(time.monotonic() - start, 3)}
    # A bounded summary can be shared with the model. Never send run.log,
    # full result files or arbitrary text produced by a script.
    if "metrics" in receipt:
        metrics = receipt["metrics"]
        if (
            not isinstance(metrics, dict)
            or len(metrics) > 32
            or any(
                not re.fullmatch("[A-Za-z][A-Za-z0-9_]{0,47}", k)
                or type(v) not in (float, int)
                or not math.isfinite(v)
                for k, v in metrics.items()
            )
        ):
            raise ValueError("Expected up to 32 finite numeric metrics")
        result["metrics"] = metrics
    if kind != "analysis":
        candidate = plain(out / "candidate.bin")
        manifest = read(Path(spec["input"]) / "manifest.json")
        n = candidate.stat().st_size
        if (
            not n
            or (kind == "selection" and n != manifest["count"])
            or (kind == "layer" and n % manifest["stride"])
        ):
            raise ValueError("Candidate has the wrong size")
        result.update(bytes=n, candidateHash=digest(candidate))
    return result


def supervise(directory):
    state = directory / "state.json"
    try:
        spec = read(directory / "spec.json")
        with allocation(directory.parent, spec["device"]):
            (directory / "heartbeat").touch()
            save(state, {"status": "running", "started": time.time()})
            result = execute(directory, spec)
    except Exception as exc:
        result = {"status": "failed", "error": str(exc)[:500]}
    save(state, dict(result, finished=time.time()))


if __name__ == "__main__":
    supervise(Path(sys.argv[1]).resolve(strict=True))
