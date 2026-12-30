"""Exercise the compiled assistant session and worker against an isolated Truck GPU editor.

The test forwards native calls over loopback only at the EditorApi fixture boundary.
The production assistant itself uses its private pipes, with no MCP token or model.
"""
import json
import os
from pathlib import Path
import sys
import threading
from http.server import ThreadingHTTPServer

from truck_sdk import N, PRESET, ROOT, main
from splatshop import Agent

sys.path.insert(0, str(ROOT / "tests/ai_assistant"))
from skill_session import drive
from loopback import Fixture

OUT = Path(os.getenv("SPLATSHOP_SKILL_RESULTS", ROOT / "build/editor-skills-results"))


class LocalModel(Fixture):
    """Check function schemas, three real images and a matching token. No cloud API."""
    protocol_version = "HTTP/1.0"

    def do_POST(self):
        body = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        names = {x["function"]["name"] for x in body["tools"]}
        assert {"preview_skill_depth", "apply_reviewed_skill"} <= names, names
        assert "/skills" not in json.dumps(body["messages"])
        results = [json.loads(m["content"]) for m in body["messages"] if m["role"] == "tool"]
        if not results:
            name, args = "preview_skill_depth", {"id": self.server.layer, "ground_z": 0}
        elif len(results) == 1:
            images = [p["image_url"]["url"] for m in body["messages"] if isinstance(m["content"], list)
                      for p in m["content"] if p["type"] == "image_url"]
            assert len(set(images)) == 3 and all(x.startswith("data:image/jpeg;base64,") for x in images)
            assert results[0]["status"] == "preview" and results[0]["selected"] == self.server.count
            name, args = "apply_reviewed_skill", {"reviewToken": results[0]["reviewToken"]}
        else:
            assert len(results) == 2 and results[1]["status"] == "isolated", results[-1]
            return self.send({"choices": [{"message": {"role": "assistant", "content": "Three views checked."}}]})
        self.send({"choices": [{"message": {"role": "assistant", "content": None, "tool_calls": [
            {"type": "function", "id": str(len(results)), "function": {"name": name, "arguments": json.dumps(args)}}
        ]}}]})


def run(editor, path):
    config = json.loads(PRESET.read_text())
    layer = editor.import_scene(path.name, timeout=90)
    key = layer["id"]
    assert layer["count"] == N
    editor.layer_set(key, transform=config["worldRows"])
    editor.camera_set(target=config["target"], yaw=config["yaw"], pitch=config["pitch"],
                      radius=config["radius"] * 1.65)
    editor.call("render_set", grid=False, axes=False, renderer="3dgs")
    initial = editor.state()
    (OUT / "before.jpg").write_bytes(editor.capture(1280))
    agent = Agent(editor)
    catalog = agent.list_skills()
    assert {s["name"] for s in catalog} >= {"box", "depth", "current"}
    preview = agent.run("depth", key, parameters={"ground_z": 0})
    assert preview.status == "preview" and editor.state() == initial
    evidence = preview.candidate[0].evidence
    assert 400000 < evidence["selected"] < 500000
    print("SDK preview restored. Selected", evidence["selected"], flush=True)

    def dispatch(name, args):
        # Preserve the exact shape of a native image result for Session::dispatch.
        reply = editor._rpc("tools/call", {"name": name, "arguments": args})
        result = reply["structuredContent"]
        for part in reply["content"]:
            if part["type"] == "image":
                result["_image"] = part
        return result

    approvals = []

    def decide(index, proposal):
        name = proposal["name"]
        args = proposal["arguments"]
        approvals.append([index, name])
        if name == "selection_skill":
            assert args["id"] == key and not args["shareImages"] and args["skill"] == "depth"
            assert editor.state() == initial
            return "allow"
        assert name == "editor_transaction" and args["review"]
        keep = args["commands"][-1]
        assert keep["name"] == "selection_keep"
        assert keep["arguments"]["expectedSignature"] == evidence["signature"]
        assert keep["arguments"]["expectedSelected"] == evidence["selected"]
        return "reject" if index == 2 else "allow"

    runner = Path(os.getenv("SPLATSHOP_SKILL_TEST_HOST", ROOT / "build/Release/assistant_skill_session.exe"))
    if panel := os.getenv("SPLATSHOP_PANEL_TEST_HOST"):
        ui, = drive(Path(panel).resolve(strict=True), editor.tools(), dispatch, ["preview"], decide)
        assert ui == {"panel": "preview", "resumed": True, "images": 3}, ui
        assert editor.state() == initial and editor.selection_state(key)["selected"] == 0
        print("ImGui task panel started, paused, resumed, drew three views and restored the scene.", flush=True)
    isolate = '/skill depth {"ground_z":0,"mode":"isolate"}'
    answers = drive(runner.resolve(strict=True), editor.tools(), dispatch,
                    ["/skills", '/skill depth {"ground_z":0}', isolate, isolate], decide,
                    controls={1: ["pause"]})
    assert answers[1]["paused"] and answers[1]["task"]["images"] == [3, 3, 0]
    assert answers[2]["task"]["state"] == "declined", answers[2]
    task = answers[3]["task"]
    assert task["state"] == "isolated" and task["images"] == [3, 3, 3] and task["editId"] > 0, answers[3]
    assert task["candidatePassed"] and task["resultPassed"] and task["selected"] == evidence["selected"]
    print("Private pipe replies", [x["last"] for x in answers[1:]], flush=True)
    assert "current" in answers[0]["last"] and "preview" in answers[1]["last"]
    assert "declined" in answers[2]["last"] and "isolated" in answers[3]["last"]
    assert approvals == [[1, "selection_skill"], [2, "selection_skill"], [2, "editor_transaction"],
                         [3, "selection_skill"], [3, "editor_transaction"]]
    state = editor.state()
    isolated = editor.selection_state(key)
    assert isolated["live"] == isolated["selected"] == evidence["selected"]
    assert state["camera"] == initial["camera"]
    assert state["scene"]["undoSteps"] == initial["scene"]["undoSteps"] + 1
    (OUT / "isolated.jpg").write_bytes(editor.capture(1280))
    editor.undo()
    restored = editor.selection_state(key)
    assert restored["live"] == N and not restored["selected"]
    assert initial["camera"] == editor.state()["camera"]
    # A real model protocol exchange, using a deterministic local endpoint.
    model_steps = []

    def confirm(index, event):
        assert index == 1
        name, args = event["name"], event["arguments"]
        model_steps.append(name)
        if name == "selection_skill":
            assert args["shareImages"] == (args["mode"] == "preview")
        else:
            assert name == "editor_transaction" and args["commands"][-1]["arguments"]["expectedSignature"] == evidence["signature"]
        return "allow"

    with ThreadingHTTPServer(("127.0.0.1", 0), LocalModel) as server:
        server.layer, server.count = key, evidence["selected"]
        threading.Thread(target=server.serve_forever, daemon=True).start()
        try:
            chat = drive(runner.resolve(strict=True), editor.tools(), dispatch,
                         ["/skills", "只保留卡车，地面 Z=0，删掉周围环境。"], confirm, port=server.server_port)
        finally:
            server.shutdown()
    assert chat[-1]["last"] == "Three views checked.", chat
    assert model_steps == ["selection_skill", "selection_skill", "editor_transaction"], model_steps
    assert editor.selection_state(key) == isolated and editor.state()["camera"] == initial["camera"]
    editor.undo()
    assert editor.selection_state(key) == restored
    print("Loopback chat verified three different JPEGs, single-use token, matching result and undo.", flush=True)

    # Exercise the same native controls used by the Tasks panel. A later manual
    # edit must never be undone by an old task receipt.
    edits = []

    def control_dispatch(name, args):
        if name == "history_step":
            assert args["action"] == "undo" and args["expectedEditId"] > 0
            before_undo = editor.selection_state(key)
            if not edits:
                assert before_undo["live"] == N and before_undo["selected"] == evidence["selected"]
                (OUT / "takeover.jpg").write_bytes(editor.capture(1280))
            else:
                assert before_undo == isolated
            if len(edits) == 2:
                editor.call("layer_rename", id=key, name="Later manual edit")
            edits.append(args["expectedEditId"])
        return dispatch(name, args)

    def control_decision(index, event):
        if event["name"] == "selection_skill":
            assert editor.selection_state(key) == restored and editor.state()["camera"] == initial["camera"]
            return "allow"
        assert event["name"] == "editor_transaction"
        return "select" if index == 1 else "allow"

    controls = drive(runner, editor.tools(), control_dispatch, [isolate] * 4, control_decision,
                     controls={0: ["takeover"], 1: ["undo"], 2: ["pause", "undo"], 3: ["undo"]})
    assert controls[0]["paused"] and controls[0]["task"]["state"] == "taken over"
    assert controls[1]["task"]["state"] == "taken over" and controls[1]["undone"]
    assert controls[2]["paused"] and controls[2]["undone"] and controls[2]["task"]["resultPassed"]
    assert not controls[3]["undone"] and "latest edit" in controls[3]["undoMessage"], controls[3]
    assert editor.state()["scene"]["layers"][0]["name"] == "Later manual edit"
    assert editor.selection_state(key) == isolated
    editor.undo()
    editor.undo()
    assert editor.selection_state(key) == restored and editor.state()["camera"] == initial["camera"]
    print("Paused, resumed, took over the selection, undid exact edits and refused stale undo.", flush=True)
    (OUT / "report.json").write_text(json.dumps(dict(answers=answers, approvals=approvals,
        modelSteps=model_steps, controls=controls, skills=catalog, isolated=isolated, restored=restored),
        indent=2), encoding="utf-8")
    print("Private pipe matched SDK, rejection left history intact, one undo restored", N, flush=True)


if __name__ == "__main__":
    main(run, OUT)
