"""Drive the C++ assistant through its normal approval and private pipe paths."""
import base64
import json
import os
from pathlib import Path
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tests/editor"))
sys.path.insert(0, str(ROOT / "python"))
from splatshop import EditorError


def drive(exe, tools, dispatch, commands, decide, *, port=None, controls=None):
    env = dict(os.environ, SPLATSHOP_PYTHON=sys.executable)
    for key in ("OPENAI_API_KEY", "SPLATSHOP_MCP_TOKEN", "SPLATSHOP_MCP_PORT"):
        env.pop(key, None)
    process = subprocess.Popen([str(exe)], cwd=ROOT, env=env, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                               text=True, encoding="utf-8")

    def send(value):
        process.stdin.write(json.dumps(value, separators=(",", ":")) + "\n")
        process.stdin.flush()

    try:
        send({"tools": tools, "commands": commands, "port": port, "controls": controls or {}})
        answers = []
        for line in process.stdout:
            event = json.loads(line)
            if "call" in event:
                try:
                    send({"result": dispatch(event["call"], event["args"])})
                except EditorError as exc:
                    send({"error": str(exc)})
            elif "approve" in event:
                send(decide(len(answers), event["approve"]))
            else:
                answers.append(event)
        assert process.wait(timeout=5) == 0
        assert len(answers) == len(commands), answers
        return answers
    finally:
        if process.poll() is None:
            process.kill()
            process.wait(timeout=10)
        process.stdin.close()
        process.stdout.close()


def main(exe):
    from test_agent import ReviewScene

    scene = ReviewScene()
    scene.scene["layers"][0].update(locked=False, selected=True)
    original = scene.state(), scene.evidence
    names = ["selection_inspect", "editor_state", "camera_set", "select_box", "viewport_capture",
             "depth_capture", "editor_transaction", "transaction_finish", "selection_keep"]
    tools = [dict(name=n, inputSchema={"type": "object", "properties": {}, "additionalProperties": True},
                  annotations={"readOnlyHint": n in names[:2] or n.endswith("_capture")}) for n in names]

    def dispatch(name, args):
        if name == "editor_state":
            return scene.state()
        if name == "camera_set":
            scene.camera_set(**args)
            return scene.camera
        if name == "viewport_capture":
            return {"_image": {"type": "image", "mimeType": "image/jpeg",
                               "data": base64.b64encode(scene.capture(args["maxSide"])).decode("ascii")}}
        return scene.call(name, **args)

    events = []

    def decide(index, proposal):
        name = proposal["name"]
        events.append((index, name))
        if name == "selection_skill":
            assert proposal["arguments"]["shareImages"] is False
            return "reject" if index == 2 else "allow"
        assert name == "transaction_finish" and index in (3, 4)
        return "stop" if index == 3 else "reject"

    box = '/skill box {"boxes":[{"center":[0,0,0],"size":[1,1,1]}],"mode":"select"}'
    answers = drive(exe, tools, dispatch, ["/skills", "/skill current", "/skill current", box, box, box], decide,
                    controls={1: ["pause"], 5: ["takeover"]})
    assert answers[1]["paused"] and answers[1]["task"]["candidatePassed"], answers
    assert answers[1]["task"]["images"] == [3, 3, 0]
    assert [x["task"]["state"] for x in answers[1:]] == [
        "preview", "declined", "stopped", "declined", "taken over"], answers
    assert answers[5]["paused"] and answers[5]["task"]["images"] == [3, 2, 0]
    assert "depth" in answers[0]["last"] and "current / preview / 3 views" in answers[1]["last"], answers
    assert "declined" in answers[2]["last"] and "Stopped" in answers[3]["done"], answers
    assert "declined" in answers[4]["last"], answers
    assert events == [(1, "selection_skill"), (2, "selection_skill"), (3, "selection_skill"),
                      (3, "transaction_finish"), (4, "selection_skill"), (4, "transaction_finish"),
                      (5, "selection_skill")], events
    assert scene.decisions == ["discard"] * 3 and scene.pending is None, scene.decisions
    assert (scene.state(), scene.evidence) == original
    print("Offline skill discovery, selection preview, reject and stop restored the camera and history.")


if __name__ == "__main__":
    main(Path(sys.argv[1]).resolve(strict=True))
