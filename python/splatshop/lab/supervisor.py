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


_WINDOWS = os.name == "nt"


def _metadata_io(operation):
    # Windows readers and an atomic replace can briefly deny each other's
    # opens. Retry only the metadata I/O, never the job or a scene write.
    for delay in (0.01, 0.02, 0.04, 0.08, 0.16):
        try:
            return operation()
        except PermissionError:
            if not _WINDOWS:
                raise
            time.sleep(delay)
    return operation()


def read(path):
    def load():
        if path.is_symlink() or path.stat().st_size > 1024 * 1024:
            raise ValueError("Invalid metadata file")
        return json.loads(path.read_text(encoding="utf8"))

    return _metadata_io(load)


def save(path, data):
    tmp = path.with_name(uuid.uuid4().hex + ".tmp")
    stream = tmp.open("x", encoding="utf8")
    try:
        with stream:
            json.dump(data, stream, ensure_ascii=False, allow_nan=False, indent=2)
        _metadata_io(lambda: os.replace(tmp, path))
    except Exception:
        tmp.unlink(missing_ok=True)
        raise


def spec_hash(spec):
    # Pin the complete approved job, including the executable and source path.
    return hashlib.sha256(json.dumps(spec, allow_nan=False).encode()).hexdigest()


def digest(path, check=None):
    h = hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(1024 * 1024), b""):
            if check:
                check()
            h.update(chunk)
    return h.hexdigest()


def fingerprint(path, kind, check=None):
    """Hash file content and relative names, without following dataset links."""
    if kind == "file":
        return dict(sha256=digest(plain(path), check), files=1, bytes=path.stat().st_size)
    if kind not in ("dataset", "snapshot") or not path.is_dir() or path.resolve() != path:
        raise ValueError("Expected a local dataset or snapshot directory")
    tree = hashlib.sha256()
    count = size = 0
    pending = [path]
    while pending:
        for entry in sorted(pending.pop().iterdir()):
            if check:
                check()
            if entry.is_symlink() or entry.resolve() != entry:
                raise ValueError("Links are not allowed in an asset")
            relative = entry.relative_to(path).as_posix().encode()
            if entry.is_dir():
                tree.update(b"d" + relative + b"\0")
                pending.append(entry)
            else:
                tree.update(b"f" + relative + b"\0" + bytes.fromhex(digest(plain(entry), check)))
                count += 1
                size += entry.stat().st_size
    return dict(sha256=tree.hexdigest(), files=count, bytes=size)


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
        SPLATSHOP_INPUT_KIND=spec.get("inputKind", "snapshot"),
        CUDA_VISIBLE_DEVICES="0" if spec["device"] == "cuda" else "",
        OMP_NUM_THREADS=str(spec["threads"]),
        MKL_NUM_THREADS=str(spec["threads"]),
        OPENBLAS_NUM_THREADS=str(spec["threads"]),
    )
    if spec.get("resume"):
        env["SPLATSHOP_CHECKPOINT"] = spec["resume"]
    start = time.monotonic()
    if "inputHash" in spec:
        last = start

        def check():
            nonlocal last
            now = time.monotonic()
            if now - last >= 0.2:
                if (directory / "cancel").exists():
                    raise InterruptedError()
                if now - start > spec["timeout"]:
                    raise TimeoutError()
                (directory / "heartbeat").touch()
                last = now

        try:
            source = fingerprint(Path(spec["input"]), spec["inputKind"], check)
        except InterruptedError:
            return {"status": "cancelled"}
        except TimeoutError:
            return {"status": "timed_out"}
        if source["sha256"] != spec["inputHash"]:
            raise ValueError("Input changed. Register a new version or capture a new snapshot.")
    if (directory / "cancel").exists():
        return {"status": "cancelled"}
    if time.monotonic() - start > spec["timeout"]:
        return {"status": "timed_out"}
    script = plain(directory / "run.py")
    if digest(script) != spec["sha256"] or digest(plain(directory / "params.json")) != spec["paramsHash"]:
        raise ValueError("Run changed after approval")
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
    if "expectedOutput" in spec and kind != spec["expectedOutput"]:
        raise ValueError("Provider did not return its declared output")
    if kind not in ("selection", "layer", "analysis") and not (
        kind == "file" and spec.get("expectedOutput") == "file"
    ):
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
    if kind in ("selection", "layer"):
        if spec.get("inputKind", "snapshot") != "snapshot":
            raise ValueError("A scene candidate requires a snapshot")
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
    if "expectedOutput" in spec:
        artifact = {"analysis": "result.json", "file": "artifact.bin"}.get(kind, "candidate.bin")
        path = plain(out / artifact)
        result["artifact"] = dict(
            file=artifact, bytes=path.stat().st_size, sha256=result.get("candidateHash") or digest(path)
        )
    return result


def supervise(directory, approved_hash):
    state = directory / "state.json"
    try:
        spec = read(plain(directory / "spec.json"))
        if spec_hash(spec) != approved_hash:
            raise ValueError("Run specification changed after approval")
        with allocation(directory.parent, spec["device"]):
            (directory / "heartbeat").touch()
            save(state, {"status": "running", "started": time.time()})
            result = execute(directory, spec)
    except Exception as exc:
        result = {"status": "failed", "error": str(exc)[:500]}
    save(state, dict(result, finished=time.time()))


if __name__ == "__main__":
    supervise(Path(sys.argv[1]).resolve(strict=True), sys.argv[2])
