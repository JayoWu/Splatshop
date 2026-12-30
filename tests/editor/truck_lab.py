"""Truck acceptance: external experiment -> reviewed Skill -> new assistant -> layer -> undo."""

import json
import os
from pathlib import Path
import shutil
import threading
from http.server import ThreadingHTTPServer
import sys
import tempfile

from truck_sdk import KEEP, N, PRESET, ROOT, main, select_truck
from splatshop import EditorError
from splatshop.lab import Lab

sys.path.insert(0, str(ROOT / "tests/ai_assistant"))
from skill_session import drive
from loopback import Fixture

OUT = ROOT / "build/editor-lab-results"


def model_workflow(lab, source, editor, runner):
    # Deterministic model endpoint. The real editor, provider, process boundary,
    # tool routing and approval policy stay in use. No cloud credentials.
    script = """
import os, json, time
from pathlib import Path
info=json.loads((Path(os.environ["SPLATSHOP_INPUT"])/"manifest.json").read_text())
assert "OPENAI_API_KEY" not in os.environ and "SPLATSHOP_MCP_TOKEN" not in os.environ
time.sleep(2)
result={"kind":"analysis","metrics":{"rows":info["count"]},"private":"only-on-disk"}
(Path(os.environ["SPLATSHOP_OUTPUT"])/"result.json").write_text(json.dumps(result))
"""
    proposal = dict(action="start", arguments=dict(code=script, snapshot=source.name, timeout=30))

    class Model(Fixture):
        protocol_version = "HTTP/1.0"

        def do_POST(self):
            body = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
            assert "lab_experiment" in {t["function"]["name"] for t in body["tools"]}
            last = body["messages"][-1]
            if last["role"] == "tool":
                assert "only-on-disk" not in last["content"]
                message = dict(role="assistant", content=last["content"])
            else:
                call = dict(name="lab_experiment", arguments=json.dumps(proposal))
                message = dict(
                    role="assistant",
                    content=None,
                    tool_calls=[dict(id="job", type="function", function=call)],
                )
            self.send(dict(choices=[dict(message=message)]))

    approvals = []

    def confirm(idx, request):
        assert request["name"] == "local_experiment"
        args = request["arguments"]
        if proposal["action"] == "compute":
            assert args["origin"]["provider"] == "gaussian.inspect"
            assert args["origin"]["snapshot"] == source.name
            assert args["inputKind"] == "snapshot" and args["expectedOutput"] == "analysis"
        else:
            assert args["code"] == script
        approvals.append(args["operation"])
        return "reject" if len(approvals) in (1, 3) else "allow"

    with ThreadingHTTPServer(("127.0.0.1", 0), Model) as server:
        thread = threading.Thread(target=server.serve_forever, daemon=True)
        thread.start()

        def ask(prompt):
            return drive(
                runner,
                editor.tools(),
                lambda name, args: editor.call(name, **args),
                [prompt],
                confirm,
                port=server.server_port,
            )[0]

        try:
            before = lab.list()
            declined = ask("Run a Python experiment and count the rows.")
            assert "declined" in declined["done"].lower() and lab.list() == before, declined
            started = ask("Run a Python experiment and count the rows.")
            assert started["done"] == "Ready", started
            state = json.loads(started["last"])
            assert state["status"] in ("queued", "running"), state
            # The originating C++ session and worker have both closed by now.
            final = lab.wait(state["id"], timeout=12)
            assert final["status"] == "succeeded" and final["metrics"] == {"rows": N}, final
            proposal = dict(action="status", arguments=dict(job=state["id"]))
            report = ask("Read the experiment status.")
            assert json.loads(report["last"])["metrics"] == {"rows": N}, report
            assert approvals == ["run_python", "run_python"]
            proposal = dict(action="providers", arguments={"capability": "gaussian.inspect"})
            providers = json.loads(ask("List compute providers.")["last"])
            assert any(p["name"] == "gaussian.inspect" for p in providers), providers
            proposal = dict(action="compute", arguments=dict(
                capability="gaussian.inspect", snapshot=source.name, wait=25))
            before = lab.list()
            declined = ask("Compute gaussian.inspect on the Truck snapshot.")
            assert "declined" in declined["done"].lower() and lab.list() == before, declined
            computed = json.loads(ask("Compute gaussian.inspect on the Truck snapshot.")["last"])
            assert computed["status"] == "succeeded", computed
            assert computed["metrics"] == dict(rows=N, live=N, selected=0, deleted=0), computed
            assert computed["origin"]["provider"] == "gaussian.inspect"
            assert approvals == ["run_python"] * 4
            print("Assistant provider discovery, refusal and approved Truck analysis:", computed["metrics"],
                  flush=True)
        finally:
            server.shutdown()
            thread.join()
    print(
        "Model tool approval, refusal, background execution and status after restart passed.", flush=True
    )


def run(editor, truck):
    config = json.loads(PRESET.read_text())
    layer = editor.import_scene(truck.name, timeout=90)
    key = layer["id"]
    assert layer["count"] == N
    editor.layer_set(key, transform=config["worldRows"])
    editor.camera_set(
        target=config["target"], yaw=config["yaw"], pitch=config["pitch"], radius=config["radius"] * 1.65
    )
    editor.call("render_set", grid=False, axes=False, renderer="3dgs")
    initial = editor.state()
    device = os.getenv("SPLATSHOP_TEST_DEVICE", "cpu")
    box = (ROOT / "examples/lab/select_boxes.py").read_text(encoding="utf8")
    extract = (ROOT / "examples/lab/extract_selected.py").read_text(encoding="utf8")
    params = {"boxes": [config["min"] + config["max"], *config["includeBoxes"]]}

    def trusted(proposal):
        return proposal["code"] in (box, extract)

    lab = Lab(editor=editor, approve=trusted)
    source = lab.capture(key, yaw=())
    print("Captured source", source.name, flush=True)
    runner = Path(os.environ["SPLATSHOP_SKILL_TEST_HOST"])
    model_workflow(lab, source, editor, runner)
    current = editor.state()
    assert current == initial, {k: (initial[k], current[k]) for k in initial if initial[k] != current[k]}

    def done(job):
        state = lab.wait(job, timeout=90)
        log = lab.jobs / job / "run.log"
        assert state["status"] == "succeeded", (
            state,
            log.read_text(errors="replace")[-1400:] if log.exists() else "",
        )
        return state

    job = lab.start(source, box, params=params, device=device, timeout=75)
    stats = done(job)
    gpu = json.loads((lab.jobs / job / "output/result.json").read_text())["device"]
    mask = (lab.jobs / job / "output/candidate.bin").read_bytes()
    count = mask.count(1)
    assert len(mask) == N and count == KEEP, count
    print("Worker", gpu, count, flush=True)
    preview = lab.preview(job)
    assert preview["result"]["selected"] == count
    lab.finish(job, "discard")
    current = editor.state()
    assert current == initial, {k: (initial[k], current[k]) for k in initial if initial[k] != current[k]}
    lab.preview(job)
    lab.finish(job, "accept")
    selected = editor.call("selection_inspect", id=key)["signature"]
    package = lab.publish(
        job,
        "choose-boxes",
        "Select a subject using world-space boxes.",
        defaults=params,
        instructions=(
            "Use Splatshop Lab with a fresh static Gaussian snapshot. The saved boxes match the Truck "
            "iteration_30000 scene with the transform from examples/mesh_proxy/truck.json. For other "
            "scenes, supply params.boxes as [xmin,ymin,zmin,xmax,ymax,zmax] arrays in world coordinates. "
            "Use device cpu for the standard library or cuda with NumPy and PyTorch. Check the candidate "
            "from several angles, especially around ground contact. Ask before accepting any change."
        ),
    )
    assert package["version"] == 1
    # Publish a small, reusable artifact alongside the report. Exclude all raw
    # scene data and temporary job files.
    with tempfile.TemporaryDirectory(dir=OUT) as tmp:
        exported = lab.skills.export("choose-boxes", tmp)
        assert lab.skills.inspect(exported)["sha256"] == package["sha256"]
        shutil.make_archive(str(OUT / "choose-boxes"), "zip", tmp, exported.name)
    lab.finish(job, "undo")
    assert editor.selection_state(key)["selected"] == 0
    print("Preview, reject, accept, publish and guarded undo passed.", flush=True)

    # Re-open the persistent catalog in a fresh process, using the production
    # session, worker, approval and private pipe. Only EditorApi is relayed.
    def dispatch(name, args):
        return editor.call(name, **args)

    approvals = []

    def decide(index, proposal):
        name, args = proposal["name"], proposal["arguments"]
        approvals.append(name)
        if name == "local_experiment":
            assert args["code"] == box and args["operation"] == "run_python"
        else:
            assert name in ("editor_transaction", "transaction_finish")
        return "allow"

    cmd = "/skill choose-boxes " + json.dumps(dict(snapshot=source.name, device=device, wait=50))
    listed, applied = drive(runner, editor.tools(), dispatch, ["/skills", cmd], decide)
    assert "choose-boxes" in listed["last"], listed
    assert applied["done"] == "Ready", applied
    repeat = json.loads(applied["last"])
    assert repeat["status"] == "succeeded", repeat
    assert repeat["candidateHash"] == stats["candidateHash"]
    again = repeat["id"]
    replies = drive(
        runner,
        editor.tools(),
        dispatch,
        ["/lab " + a + " " + json.dumps({"job": again}) for a in ("preview", "accept")],
        decide,
    )
    assert all(x["done"] == "Ready" for x in replies), replies
    assert json.loads(replies[-1]["last"])["status"] == "accepted", replies
    assert editor.call("selection_inspect", id=key)["signature"] == selected
    assert approvals == ["local_experiment", "editor_transaction", "transaction_finish"], approvals
    print("New assistant discovered, reran and accepted Skill v1 with identical mask.", flush=True)
    if panel := os.getenv("SPLATSHOP_PANEL_TEST_HOST"):
        os.environ["SPLATSHOP_SKILL_RESULTS"] = str(OUT)
        (state,) = drive(Path(panel), editor.tools(), dispatch, ["experiments"], decide)
        assert (
            state == {"panel": "experiments"}
            and editor.call("selection_inspect", id=key)["signature"] == selected
        )
        print(
            "Experiment panel discovered the Skill, showed the accepted job and respected a declined undo.",
            flush=True,
        )

    # Inspect the triplet before generating a different-size candidate.
    before = editor.state()
    triplet = lab.capture(key)
    info = json.loads((triplet / "manifest.json").read_text())
    assert editor.state() == before and len(info["views"]) == 3
    assert info["count"] == N and info["selected"] == count
    visible = []
    for view in info["views"]:
        stem = view["stem"]

        def data(ext):
            return (triplet / (stem + ext)).read_bytes()

        assert data(".png").startswith(b"\x89PNG")
        shutil.copyfile(triplet / (stem + ".png"), OUT / (stem + ".png"))
        ids = memoryview(data(".ids.u32")).cast("I")
        depths = memoryview(data(".depth.f32")).cast("f")
        hits = data(".mask.u8")
        assert len(ids) == len(depths) == len(hits) == view["width"] * view["height"]
        assert view["valid"] == sum(row < N for row in ids) > 0
        assert all(
            (z > 0 and row < N and flag == 255 * mask[row]) or (row == 0xFFFFFFFF and z == flag == 0)
            for row, z, flag in zip(ids, depths, hits)
        )
        assert view["K"][0][0] > 0 and len(view["worldToCamera"]) == 4 and hits.count(255) > 0
        visible.append(hits.count(255))
    print("Three calibrated views, per-pixel masks", visible, flush=True)
    candidate = lab.start(triplet, extract)
    done(candidate)
    preview = lab.preview(candidate)
    assert preview["result"]["count"] == count and editor.selection_state(key)["live"] == count
    (OUT / "isolated.jpg").write_bytes(editor.capture(1280))
    isolated = lab.capture(key, yaw=[0])
    shutil.copyfile(isolated / "view-0.png", OUT / "isolated.png")
    lab.finish(candidate, "accept")
    lab.finish(candidate, "undo")
    assert editor.call("selection_inspect", id=key)["signature"] == selected
    assert editor.selection_state(key)["live"] == N
    editor.redo()
    assert editor.selection_state(key)["live"] == count
    editor.undo()
    try:
        lab.preview(candidate)
    except EditorError as exc:
        assert "stale" in str(exc), exc
    else:
        raise AssertionError("Stale layer candidate accepted")
    editor.undo()
    assert editor.selection_state(key)["selected"] == 0
    assert editor.selection_state(key)["live"] == N and editor.state()["camera"] == initial["camera"]
    with editor.transaction("Native control") as tx:
        select_truck(tx, key, config)
    assert editor.selection_state(key)["selected"] == KEEP
    assert editor.call("selection_inspect", id=key)["signature"] == selected
    editor.undo()
    if device == "cuda":
        cpu = done(lab.run_skill("choose-boxes", source, device="cpu", timeout=75))
        assert cpu["candidateHash"] == stats["candidateHash"]
        print("Portable CPU and CUDA scripts produced the same row mask.", flush=True)
    result = dict(
        rows=N,
        foreground=count,
        native=KEEP,
        worker=gpu,
        visible=visible,
        approvals=approvals,
        maskHash=stats["candidateHash"],
        skill=package["name"],
        version=1,
        restored=N,
        nativeSignature=selected,
        comparedCpuAndCuda=device == "cuda",
        tools=len(editor.tools()),
        views=len(visible),
    )
    (OUT / "report.json").write_text(json.dumps(result, indent=2), encoding="utf8")
    print("PASS: full layer replacement, stale result rejection, undo, redo, restoration.", flush=True)


if __name__ == "__main__":
    OUT.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=OUT) as root:
        os.environ.update(SPLATSHOP_LAB="1", SPLATSHOP_MCP_OUTPUT_ROOT=root)
        main(run, OUT, experiment_root=Path(root))
