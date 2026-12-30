"""GPU workflow test using the public Python SDK and an isolated editor, never a live project."""
import argparse
import json
import math
import os
from pathlib import Path
import secrets
import socket
import subprocess
import sys
import time

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "python"))
from splatshop import Editor, EditorError

OUT = ROOT / "build/editor-sdk-results"
PRESET = ROOT / "examples/mesh_proxy/truck.json"
N = 2_541_226
KEEP = 464_854


def image(client, name):
    data = client.capture(1280)
    assert data.startswith(b"\xff\xd8") and data.endswith(b"\xff\xd9")
    (OUT / f"{name}.jpg").write_bytes(data)


def truck_boxes(layer_id, config):
    # Reproducible geometry fixture, separate from the seed-based selector job below.
    for i, coords in enumerate([config["min"] + config["max"], *config["includeBoxes"]]):
        pairs = list(zip(coords[:3], coords[3:]))
        yield dict(id=layer_id, center=[(a+b)/2 for a, b in pairs],
                   size=[b-a for a, b in pairs], mode="add" if i else "replace")


def select_truck(tx, layer_id, config):
    for box in truck_boxes(layer_id, config):
        tx.call("select_box", **box)


def verify_transactions(client, key, config):
    def scene():
        return client.state()["scene"]

    initial = scene()
    assert client.selection_state(key)["selected"] == 0
    with client.transaction("Truck body and wheels") as tx:
        select_truck(tx, key, config)
    assert tx.result["changed"] and len(tx.result["results"]) == 5
    selected = client.selection_state(key)
    assert selected["selected"] == KEEP and selected["live"] == N
    assert scene()["undoSteps"] == initial["undoSteps"] + 1
    image(client, "selected")
    before_noop = scene()
    with client.transaction("Zero paint and identity transform") as noop:
        noop.call("paint_color", id=key, color=[0, 0, 0], strength=0)
        noop.call("selection_transform", id=key, offset=[0, 0, 0])
    assert not noop.result["changed"] and scene() == before_noop
    undone = client.undo()
    assert client.selection_state(key)["selected"] == 0 and undone["redoSteps"] == 1

    # Valid schemas, deliberately wrong count on the sixth command. The five
    # earlier GPU edits must be rolled back without invalidating redo.
    try:
        with client.transaction("Deliberate mismatch") as tx:
            select_truck(tx, key, config)
            tx.call("selection_keep", id=key, expectedSelected=KEEP+1, expectedLive=N)
    except EditorError as err:
        assert "selection_keep" in str(err) and "count" in str(err), err
    else:
        raise AssertionError("Wrong foreground count accepted")
    assert scene() == undone
    assert client.selection_state(key)["selected"] == 0
    with client.transaction("No changes") as empty:
        empty.call("selection_clear", id=key)
        empty.call("layer_rename", id=key, name=undone["layers"][0]["name"])
        empty.call("layer_set", id=key, transform=undone["layers"][0]["transform"])
    assert not empty.result["changed"] and scene() == undone
    try:
        with client.transaction("Layer rollback") as tx:
            tx.call("layer_create", name="Temporary")
            tx.call("layer_rename", id=key, name="Temporary name")
            tx.call("layer_lock", id=key, locked=True)
            tx.call("layer_rename", id=key, name="Cannot rename a locked layer")
    except EditorError as err:
        assert "layer_rename" in str(err) and "locked" in str(err), err
        assert scene() == undone
    else:
        raise AssertionError("Expected locked layer to abort the transaction")
    for name, args in (("history_step", {"action":"undo"}), ("layer_set", {"id":key, "visible":False}),
                       ("select_box", {"id":key, "bad":1}), ("viewport_capture", {})):
        try:
            with client.transaction("Preflight") as tx:
                tx.call("layer_rename", id=key, name="Must not run")
                tx.call(name, **args)
        except EditorError:
            assert scene() == undone
        else:
            raise AssertionError("Invalid command was accepted")
    client.redo()
    assert client.selection_state(key) == selected
    print("Five commands, one undo step. Rollback, preflight and preserved redo passed.", flush=True)
    return selected


def verify_selection_scope(client, key):
    before = client.state()["scene"]
    foreground = client.selection_state(key)
    try:
        client.call("selection_keep", id=key, expectedLive=N, expectedSelected=KEEP,
                    expectedSignature="stale-at-same-count")
    except EditorError as error:
        assert "signature" in str(error).lower(), error
    else:
        raise AssertionError("Stale selection accepted")
    assert client.state()["scene"] == before

    other = client.call("selection_duplicate", id=key, name="Scope fixture")["id"]
    copy = client.selection_state(other)
    assert copy["live"] == KEEP
    for guard in ("hidden", "locked"):
        if guard == "hidden":
            client.layer_set(other, visible=False)
        else:
            client.call("layer_lock", id=other, locked=True)
        guarded = client.state()["scene"]
        try:
            client.call("selection_all", id=other)
        except EditorError as error:
            assert "visible, unlocked" in str(error), error
        else:
            raise AssertionError("Edited a protected layer")
        assert client.state()["scene"] == guarded
        assert client.call("selection_invert")["affected"] == N
        assert client.selection_state(other) == copy
        client.undo()
        if guard == "hidden":
            client.layer_set(other, visible=True)
        else:
            client.undo()  # unlock

    depth = client.state()["scene"]["undoSteps"]
    assert client.call("selection_invert")["affected"] == N+KEEP
    assert client.state()["scene"]["undoSteps"] == depth+1
    assert client.selection_state(key)["selected"] == N-KEEP
    assert client.selection_state(other)["selected"] == KEEP-copy["selected"]
    client.undo()
    assert client.selection_state(other) == copy and client.selection_state(key) == foreground
    client.undo()  # remove the duplicate, preserving the original selection
    assert client.state()["scene"]["undoSteps"] == before["undoSteps"]
    assert client.state()["scene"]["layers"] == before["layers"]
    print("Stale signature, hidden and locked layers, multi-layer undo passed.", flush=True)


def verify_jobs(client, key, config):
    # Mesh uses the selected body and wheels. Cancelling suppresses publication
    # while the worker drains. Terminal handles must not cancel a later job.
    params = dict(source="selection", resolution=config["resolution"], opacity=config["threshold"])
    cancelled = client.start_job("mesh_proxy_build", **params)
    state = cancelled.cancel()
    end = time.monotonic() + 90
    while state["status"] == "cancelling":
        assert time.monotonic() < end, state
        time.sleep(.05)
        state = cancelled.state()
    assert state["status"] == "cancelled", state
    mesh = client.start_job("mesh_proxy_build", **params)
    assert cancelled.cancel()["id"] == cancelled.id
    finished = mesh.wait(timeout=90)
    result = finished["result"]
    assert finished["progress"] == 1 and result["phase"] == "preview"
    assert result["selected"] == KEEP and result["vertices"] > 0 and result["triangles"] > 0
    client.call("mesh_proxy_finish", action="discard")
    print("Proxy cancelled and rebuilt", result["vertices"], result["triangles"], flush=True)
    client.undo()
    assert client.selection_state(key)["selected"] == 0
    if "selector_preview" in {item["name"] for item in client.tools()}:
        seeds = dict(roi=[.26, .42, .43, .76], foreground=[[.33, .54], [.348, .57]],
                     background=[[.28, .65], [.4, .72]])
        task = client.start_job("selector_preview", **seeds)
        assert task.cancel()["status"] == "cancelled"
        assert client.call("selector_state")["phase"] == "Inactive"
        task = client.start_job("selector_preview", **seeds)
        ready = task.wait(timeout=90)["result"]
        assert ready["id"] == key and ready["ready"] and ready["previewSelected"] > 0
        image(client, "selector-preview")
        applied = client.call("selector_finish", action="replace", expectedRequest=ready["request"])
        assert applied["sceneSelected"] == ready["previewSelected"]
        result = client.call("selection_inspect", id=key)["signature"]
        client.undo()
        assert client.selection_state(key)["selected"] == 0
        client.redo()
        assert client.call("selection_inspect", id=key)["signature"] == result
        client.undo()
        assert client.selection_state(key)["selected"] == 0
        print("Selector cancelled, restarted and applied", ready["previewSelected"], flush=True)
    jobs = client.jobs()
    assert [j["status"] for j in jobs] == ["succeeded", "cancelled"] * (len(jobs)//2)
    return jobs


def run(client, truck):
    assert not client.state()["scene"]["layers"]
    names = {item["name"] for item in client.tools()}
    assert {"editor_transaction", "job_start", "job_state", "job_cancel", "job_list"} <= names
    layer = client.import_scene(truck.name, timeout=90)
    assert layer["count"] == N and layer["kind"] == "3dgs", layer
    key = layer["id"]
    config = json.loads(PRESET.read_text())
    client.layer_set(key, transform=config["worldRows"])
    client.camera_set(target=config["target"], yaw=config["yaw"], pitch=config["pitch"],
                      radius=config["radius"]*1.65)
    client.call("render_set", grid=False, axes=False, renderer="3dgs")
    print("Loaded", layer["count"], "Gaussians with", len(names), "operations", flush=True)
    image(client, "before")
    selected = verify_transactions(client, key, config)
    verify_selection_scope(client, key)
    jobs = verify_jobs(client, key, config)
    before = client.state()
    with client.transaction("Isolate Truck") as tx:
        select_truck(tx, key, config)
        tx.call("selection_keep", id=key, expectedSelected=KEEP, expectedLive=N)
        tx.call("selection_clear", id=key)
    isolated = client.selection_state(key)
    assert isolated["live"] == KEEP and isolated["deleted"] == N - KEEP and not isolated["selected"]
    assert client.state()["scene"]["undoSteps"] == before["scene"]["undoSteps"] + 1
    with client.preserve_camera():
        image(client, "truck")
        client.camera_set(yaw=config["yaw"]+math.pi)
        image(client, "reverse")
    assert client.state()["camera"] == before["camera"]
    client.undo()
    restored = client.selection_state(key)
    assert restored["live"] == N and restored["deleted"] == restored["selected"] == 0
    client.redo()
    assert client.selection_state(key) == isolated
    client.undo()
    assert client.selection_state(key) == restored
    report = dict(operations=len(names), selected=selected["selected"], transaction=tx.result["label"],
                  isolated=isolated, restored=restored, jobs=jobs)
    (OUT / "report.json").write_text(json.dumps(report, indent=2), encoding="utf8")
    print("Seven edits, one undo. Camera restored. Final live count", restored["live"], flush=True)


def main(workflow=run, output=OUT, *, experiment_root=None):
    parser = argparse.ArgumentParser()
    parser.add_argument("truck", type=Path, help="Original Tanks and Temples Truck iteration_30000 PLY")
    args = parser.parse_args()
    path = args.truck.resolve(strict=True)
    default = ROOT / ("build/Release/SplatEditor.exe" if os.name == "nt" else "build/SplatEditor")
    exe = Path(os.getenv("SPLATSHOP_EXECUTABLE", default)).resolve(strict=True)
    output.mkdir(parents=True, exist_ok=True)
    with socket.socket() as sock:
        sock.bind(("127.0.0.1", 0))
        port = sock.getsockname()[1]
    token = secrets.token_hex(32)
    env = dict(os.environ, SPLATSHOP_MCP_TOKEN=token, SPLATSHOP_MCP_PORT=str(port),
               SPLATSHOP_MCP_ASSET_ROOT=str(path.parent))
    env.setdefault("SPLATSHOP_TEST_DISPLAY", "secondary")
    env.pop("SPLATSHOP_MCP_OUTPUT_ROOT", None)
    env.pop("SPLATSHOP_LAB", None)
    if experiment_root is not None:
        env.update(SPLATSHOP_MCP_OUTPUT_ROOT=str(experiment_root), SPLATSHOP_LAB="1")
    with (output / "editor.log").open("w") as log:
        process = subprocess.Popen([str(exe), "--mcp"], cwd=ROOT, env=env, stdout=log, stderr=subprocess.STDOUT)
        try:
            end = time.monotonic() + 120
            while process.poll() is None and time.monotonic() < end:
                with socket.socket() as probe:
                    probe.settimeout(.3)
                    if probe.connect_ex(("127.0.0.1", port)) == 0:
                        break
                time.sleep(.1)
            else:
                raise RuntimeError(f"Editor unavailable. See {log.name}")
            workflow(Editor(port=port, token=token), path)
        finally:
            if process.poll() is None:
                process.terminate()
                process.wait(timeout=10)


if __name__ == "__main__":
    main()
