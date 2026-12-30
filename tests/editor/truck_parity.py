"""Exact Truck edit parity on the GPU. No live editor, mouse, credentials or cloud model."""
import http.client
import json
import os
from pathlib import Path
import sys
import tempfile
import threading
import time
from http.server import ThreadingHTTPServer

from truck_sdk import KEEP, N, PRESET, ROOT, main, truck_boxes

sys.path.insert(0, str(ROOT / "tests/ai_assistant"))
from loopback import Fixture

OUT = ROOT / "build/editor-selection-parity"


class Model(Fixture):
    """Fix just the model's choice. Session, worker, approval, dispatch and GPU are real."""
    protocol_version = "HTTP/1.0"

    def log_request(self, *args):
        pass

    def do_POST(self):
        body = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        results = [m for m in body["messages"] if m["role"] == "tool"]
        if results:
            assert len(results) == 1
            self.server.result = json.loads(results[0]["content"])
            message = {"role": "assistant", "content": "Done"}
        else:
            call = self.server.command
            names = {x["function"]["name"] for x in body["tools"]}
            assert call["name"] in names, names
            function = {"name": call["name"], "arguments": json.dumps(call["arguments"])}
            message = {"role": "assistant", "content": None,
                       "tool_calls": [{"type": "function", "id": "step", "function": function}]}
        self.send({"choices": [{"message": message}]})


class Harness:
    def __init__(self, directory, model):
        self.directory, self.model = directory, model
        self.sequence = 0

    def request(self, **request):
        tmp = self.directory / "request.tmp"
        tmp.write_text(json.dumps(request), encoding="utf8")
        tmp.rename(self.directory / f"{self.sequence}.cmd")
        reply = self.directory / f"{self.sequence}.done"
        self.sequence += 1
        end = time.monotonic() + 45
        while not reply.exists():
            if time.monotonic() > end:
                raise TimeoutError(f"No response to {request}. Check SplatEditorParity.exe and {OUT}/editor.log")
            time.sleep(.01)
        result = json.loads(reply.read_text(encoding="utf8"))
        assert "error" not in result, result
        return result

    def snapshot(self, key):
        stats = self.request(snapshot=key)
        flags = (self.directory / "flags.bin").read_bytes()
        assert len(flags) == N
        return stats, flags

    def assistant(self, call):
        self.model.command, self.model.result = call, None
        names = [call["name"], *(x["name"] for x in call["arguments"].get("commands", []))]
        prompt = "全选" if names == ["selection_all"] else "Run " + " ".join(dict.fromkeys(names))
        result = self.request(call=call, prompt=prompt, port=self.model.server_port)
        assert result == {"status": "Ready", "last": "Done", "approvals": 1}, (names, result)
        assert isinstance(self.model.result, dict), self.model.result
        return self.model.result


def direct_mcp(transport, call):
    # Share only the ephemeral endpoint with the SDK. Do the wire protocol independently.
    connection = http.client.HTTPConnection("127.0.0.1", transport._port, timeout=45)
    try:
        body = json.dumps({"jsonrpc": "2.0", "id": 1, "method": "tools/call", "params": call})
        connection.request("POST", "/mcp", body, {"Content-Type": "application/json",
                           "Authorization": "Bearer " + transport._token})
        response = connection.getresponse()
        assert response.status == 200, response.status
        data = json.loads(response.read())
        assert data["id"] == 1 and not data["result"].get("isError"), data
        return data["result"]["structuredContent"]
    finally:
        connection.close()


def sdk(editor, call):
    name, args = call["name"], call["arguments"]
    if name == "select_rectangle":
        return editor.select_rectangle(**args)
    if name == "select_sphere":
        return editor.select_sphere(**args)
    if name == "select_brush":
        brush = args.copy()
        return editor.select_brush(radius_px=brush.pop("radiusPx"),
                                   min_splat_size_px=brush.pop("minSplatSizePx", 0), **brush)
    if name == "history_step":
        return editor.undo() if args["action"] == "undo" else editor.redo()
    if name == "editor_transaction":
        with editor.transaction(args["label"]) as tx:
            for step in args["commands"]:
                tx.call(step["name"], **step["arguments"])
        return tx.result
    return editor.call(name, **args)


def workflow(editor, path, harness):
    config = json.loads(PRESET.read_text())
    layer = editor.import_scene(path.name, timeout=90)
    key = layer["id"]
    assert layer["count"] == N
    editor.layer_set(key, transform=config["worldRows"])
    editor.camera_set(target=config["target"], yaw=config["yaw"], pitch=config["pitch"], radius=config["radius"]*1.65)
    editor.call("render_set", grid=False, axes=False, renderer="3dgs")

    def command(name, **args):
        return {"name": name, "arguments": args}

    boxes = [command("select_box", **box) for box in truck_boxes(key, config)]
    select = command("editor_transaction", label="Select Truck", commands=boxes)
    initial, empty = harness.snapshot(key)
    assert empty == bytes(N)
    sdk(editor, select)
    _, truck = harness.snapshot(key)
    assert truck.count(1) == KEEP and truck.count(0) == N-KEEP
    signature = editor.call("selection_inspect", id=key)["signature"]
    editor.undo()
    keep = command("selection_keep", id=key, expectedSelected=KEEP, expectedLive=N, expectedSignature=signature)
    clear = command("selection_clear", id=key)
    isolate = command("editor_transaction", label="Isolate Truck", commands=[*boxes, keep, clear])
    commands = {"boxes": select, "keep": keep, "isolate": isolate, "clear": clear}
    commands.update({op: command("selection_"+op, id=key) for op in ("all", "invert", "restore", "delete")})
    commands.update({op: command("history_step", action=op) for op in ("undo", "redo")})

    def mask(background, foreground):
        return truck.translate(bytes.maketrans(bytes([0, 1]), bytes([background, foreground])))

    # The expected result of every step is independent of the implementation of undo.
    # Each byte encodes selected (1) and deleted (2), even on soft-deleted rows.
    deleted, inverted, restored = mask(0, 2), mask(1, 2), mask(1, 0)
    kept, isolated = mask(2, 1), mask(2, 0)
    # operation, expected rows, relative undo depth, redo depth, revision increment
    scenario = [
        ("boxes", truck, 1, 0, 0), ("delete", deleted, 2, 0, 1),
        ("invert", inverted, 3, 0, 0), ("restore", restored, 4, 0, 1),
        ("undo", inverted, 3, 1, 1), ("redo", restored, 4, 0, 1),
        ("undo", inverted, 3, 1, 1), ("undo", deleted, 2, 2, 0), ("undo", truck, 1, 3, 1),
        ("keep", kept, 2, 0, 1), ("undo", truck, 1, 1, 1), ("redo", kept, 2, 0, 1),
        ("clear", isolated, 3, 0, 0), ("all", kept, 4, 0, 0), ("all", kept, 4, 0, 0),
        ("undo", isolated, 3, 1, 0), ("undo", kept, 2, 2, 0), ("undo", truck, 1, 3, 1),
        ("undo", empty, 0, 4, 0), ("clear", empty, 0, 4, 0), ("restore", empty, 0, 4, 0),
        ("redo", truck, 1, 3, 0), ("undo", empty, 0, 4, 0),
        ("isolate", isolated, 1, 0, 1), ("undo", empty, 0, 1, 1),
        ("redo", isolated, 1, 0, 1), ("undo", empty, 0, 1, 1),
    ]

    routes = {"python": lambda call: sdk(editor, call),
              "mcp": lambda call: direct_mcp(editor._transport, call),
              "assistant": harness.assistant}
    report = {"model": path.name, "count": N, "foreground": KEEP, "manual_ui": None,
              "provider": "deterministic loopback", "runs": {}}
    reference = []
    for route in [*routes, "mixed"]:
        base, rows = harness.snapshot(key)
        assert rows == empty and base["undo"] == initial["undo"]
        revision = base["revision"]
        steps = []
        for index, (op, expected, depth, redo, changed) in enumerate(scenario):
            via = route
            if route == "mixed":
                # Use the native command handlers too, without driving the desktop.
                via = {"boxes": "mcp", "keep": "python", "isolate": "assistant"}.get(op, "native")
                if op in ("undo", "redo"):
                    via = ("python", "mcp", "native", "assistant")[index % 4]
            start = time.perf_counter()
            if via == "native":
                harness.request(native=("selection_"+op if op not in ("undo", "redo") else op))
            else:
                result = routes[via](commands[op])
                if route == "python":
                    reference.append(result)
                else:
                    assert result == reference[index], (via, op, result, reference[index])
                if "selected" in result:
                    assert result["selected"] == expected.count(1), (op, result)
                if op in ("undo", "redo"):
                    assert (result["undoSteps"], result["redoSteps"]) == (base["undo"]+depth, redo)
            elapsed = round((time.perf_counter()-start)*1000, 1)
            stats, actual = harness.snapshot(key)
            revision += changed
            assert stats == dict(undo=base["undo"]+depth, redo=redo, revision=revision,
                                 epoch=initial["epoch"]), (route, index, op, stats, revision)
            if actual != expected:
                row = next(i for i in range(N) if actual[i] != expected[i])
                raise AssertionError((route, index, op, row, actual[row], expected[row]))
            steps.append(dict(via=via, operation=op, ms=elapsed, selected=actual.count(1),
                              deleted=actual.count(2), **stats))
            if op == "isolate":
                (OUT / f"{route}-isolated.jpg").write_bytes(editor.capture(1280))
        report["runs"][route] = steps
        print(f"{route}: {len(steps)} row masks, revision, undo and redo matched", flush=True)
    assert editor.selection_state(key)["live"] == N and editor.selection_state(key)["selected"] == 0

    # One desktop gesture can contain many preview frames. Compare the actual
    # GPU masks with the SDK, MCP and Assistant one-shot command on every row.
    center = editor.call("depth_pick", x=.5, y=.5)["world"]
    rect = [.3125, .375, .625, .6875]
    path_points = [[.375, .5], [.5, .4375], [.5, .4375], [.625, .5]]
    brush = dict(id=key, points=path_points, radiusPx=24, mode="add")
    spatial = [command("select_rectangle", id=key, rect=rect),
               command("select_rectangle", id=key, rect=rect, intersection="border"),
               command("select_brush", **brush),
               command("select_brush", **brush, intersection="border", minSplatSizePx=2),
               command("select_sphere", id=key, center=center, radius=.25, mode="add")]
    report["spatial"] = []
    for call in spatial:
        base, before = harness.snapshot(key)
        assert before == empty
        native = harness.request(gesture=call)
        changed, reference = harness.snapshot(key)
        hits = reference.count(1)
        assert 0 < hits < N and native["highlighted"] == hits, (call, hits, native)
        assert changed == dict(base, undo=base["undo"]+1, redo=0), (call, changed, base)
        harness.request(gesture=call)
        assert harness.snapshot(key) == (changed, reference), "native no-op created history"
        editor.undo()
        undone, rows = harness.snapshot(key)
        assert rows == before and undone == dict(base, redo=1)
        for route, run in routes.items():
            result = run(call)
            assert result == {"selected": hits, "affected": hits}, (route, call, result, hits)
            assert harness.snapshot(key) == (changed, reference), (route, call)
            assert run(call) == {"selected": hits, "affected": 0}
            assert harness.snapshot(key) == (changed, reference), "no-op created history"
            editor.undo()
            assert harness.snapshot(key) == (undone, before)
            editor.redo()
            assert harness.snapshot(key) == (changed, reference)
            editor.undo()
        report["spatial"].append(dict(call=call, selected=hits, routes=["native", *routes]))
        print(f"{call['name']} {hits:,} hits, preview and four routes matched", flush=True)

    # Eraser and restore are desktop-only modes. Erasing a selected Gaussian
    # preserves its selection bit. Restore must undo both bits in one action.
    harness.request(gesture=spatial[2])
    selected_stats, selected_rows = harness.snapshot(key)
    harness.request(gesture=command("erase_brush", **brush))
    erased_stats, erased_rows = harness.snapshot(key)
    assert erased_rows == selected_rows.replace(b"\x01", b"\x03")
    assert erased_stats["revision"] == selected_stats["revision"]+1
    harness.request(gesture=command("restore_brush", **brush))
    restored_stats, restored_rows = harness.snapshot(key)
    assert restored_rows == empty and restored_stats["revision"] == erased_stats["revision"]+1
    for expected in (erased_rows, selected_rows, empty):
        editor.undo()
        assert harness.snapshot(key)[1] == expected
    for expected in (selected_rows, erased_rows, empty):
        editor.redo()
        assert harness.snapshot(key)[1] == expected
    for _ in range(3):
        editor.undo()
    assert harness.snapshot(key)[1] == empty
    print("Brush eraser/restore preserved both bits across undo and redo", flush=True)
    (OUT / "restored.jpg").write_bytes(editor.capture(1280))
    (OUT / "report.json").write_text(json.dumps(report, indent=2), encoding="utf8")
    print(f"PASS: {N:,} rows, {KEEP:,} kept, {N-KEEP:,} soft-deleted. Scene restored.", flush=True)


if __name__ == "__main__":
    OUT.mkdir(parents=True, exist_ok=True)
    os.environ.setdefault("SPLATSHOP_EXECUTABLE", str(ROOT / "build/Release/SplatEditorParity.exe"))
    if Path(os.environ["SPLATSHOP_EXECUTABLE"]).name != "SplatEditorParity.exe":
        sys.exit("Set SPLATSHOP_EXECUTABLE to the isolated SplatEditorParity.exe test build.")
    with tempfile.TemporaryDirectory(dir=OUT) as tmp, ThreadingHTTPServer(("127.0.0.1", 0), Model) as server:
        os.environ["SPLATSHOP_PARITY_DIR"] = tmp
        harness = Harness(Path(tmp), server)
        threading.Thread(target=server.serve_forever, daemon=True).start()
        try:
            main(lambda editor, path: workflow(editor, path, harness), OUT)
        finally:
            server.shutdown()
