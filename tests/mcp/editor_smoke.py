"""Run against an isolated, newly spawned editor. No Python packages required."""
import argparse
import base64
import json
import os
from pathlib import Path
import secrets
import socket
import subprocess
import sys
import time
import tempfile

ROOT = Path(__file__).resolve().parents[2]
OUT = ROOT / "build/mcp-results"
BRIDGE = ROOT / "scripts/splatshop_mcp_bridge.py"


class Client:
    def __init__(self, proc):
        self.proc = proc
        self.seq = 0

    def rpc(self, method, params=None, notify=False):
        msg = {"jsonrpc": "2.0", "method": method, "params": params or {}}
        if not notify:
            self.seq += 1
            msg["id"] = self.seq
        self.proc.stdin.write(json.dumps(msg) + "\n")
        self.proc.stdin.flush()
        if notify:
            return
        reply = json.loads(self.proc.stdout.readline())
        assert reply.get("id") == self.seq and "result" in reply, reply
        return reply["result"]

    def call(self, tool, expect_error=False, **args):
        result = self.rpc("tools/call", {"name": tool, "arguments": args})
        assert result["isError"] == expect_error, result.get("content", [])[-1:]
        if not expect_error:
            return result["structuredContent"]

    def capture(self, name):
        result = self.rpc("tools/call", {"name": "viewport_capture", "arguments": {"maxSide": 1280}})
        image = result["content"][0]
        assert image["type"] == "image" and image["mimeType"] == "image/jpeg", image.get("text")
        data = base64.b64decode(image["data"], validate=True)
        assert data.startswith(b"\xff\xd8") and data.endswith(b"\xff\xd9")
        (OUT / (name + ".jpg")).write_bytes(data)

    def read(self, path):
        result = self.rpc("resources/read", {"uri": "splatshop://" + path})
        return json.loads(result["contents"][0]["text"])


def wait_for(read, ready, seconds=60):
    end = time.monotonic() + seconds
    while True:
        value = read()
        if ready(value):
            return value
        if time.monotonic() > end:
            raise TimeoutError(value)
        time.sleep(0.1)


def exercise(c, truck, output=None, editing=False, p1=False, p2=False):
    setup = c.rpc("initialize", {"protocolVersion": "2025-11-25", "capabilities": {},
                                 "clientInfo": {"name": "truck-test", "version": "1"}})
    c.rpc("notifications/initialized", notify=True)
    tools = c.rpc("tools/list")["tools"]
    resources = c.rpc("resources/list")["resources"]
    print(setup["serverInfo"], len(tools), "tools,", len(resources), "resources", flush=True)
    assert len({t["name"] for t in tools}) == len(tools)
    initial = c.call("editor_state")
    for layer in initial["scene"]["layers"]:
        if layer["kind"] == "tsog":
            key = layer["id"]
            mid = layer["playback"]["duration"] / 2
            paused = c.call("tsog_playback", id=key, seconds=mid, playing=False, rate=1.25, loop=True)
            assert paused["seconds"] == mid and not paused["playing"]
            assert c.call("tsog_playback", id=key, playing=True)["playing"]
            print("TSOG seek, pause, play and speed passed", flush=True)
        c.call("layer_set", id=layer["id"], visible=False)
    c.call("scene_import", path="../", expect_error=True)
    c.call("scene_import", path=truck.name)
    layer = wait_for(lambda: next(x for x in c.read("scene/state")["layers"] if x["selected"]),
                     lambda item: not item["loading"])
    print("Loaded", layer["name"], layer["count"], flush=True)
    assert layer["kind"] == "3dgs" and layer["count"] == 2541226
    config = json.loads((ROOT / "examples/mesh_proxy/truck.json").read_text())
    c.call("layer_set", id=layer["id"], transform=config["worldRows"])
    c.call("camera_set", target=config["target"], yaw=config["yaw"], pitch=config["pitch"],
           radius=config["radius"] * 1.65)
    c.call("render_set", grid=False, axes=False, renderer="3dgs")
    assert not c.read("render/state")["grid"]
    c.call("camera_studio", action="open")
    c.call("camera_studio", action="add")
    c.call("camera_set", yaw=config["yaw"] + 0.1)
    c.call("camera_studio", action="add")
    assert c.call("camera_studio", action="play")["studio"]["playing"]
    assert c.call("camera_studio", action="pause")["studio"]["keyframes"] == 2
    c.call("camera_studio", action="close")
    c.call("camera_set", yaw=config["yaw"])
    assert not c.read("camera/state")["studio"]["open"]
    print("Camera Studio keyframes and playback passed", flush=True)
    names = [t["name"] for t in tools]
    if p2:
        from p2_checks import exercise_p2
        p2_report = exercise_p2(c, OUT, layer, names, wait_for)
    boxes = []
    for item in [config["min"] + config["max"], *config["includeBoxes"]]:
        boxes.append({"center": [(a+b)/2 for a,b in zip(item[:3], item[3:])],
                      "size": [b-a for a,b in zip(item[:3], item[3:])]})
    expected = 464854
    result = c.call("mesh_proxy_boxes", boxes=boxes)
    assert result["selected"] == expected and result["ready"], result
    c.capture("truck-boxes")
    counts = {"preset": expected}
    for key, value in [("center", [0.7, 0.1, 1.2]), ("size", [3, 1, 1]), ("degrees", [0, 0, 35])]:
        changed = [dict(boxes[0], **{key: value}), *boxes[1:]]
        n = c.call("mesh_proxy_boxes", boxes=changed)["selected"]
        assert 0 < n != expected, n
        counts[key] = n
    print("Selection counts", counts, flush=True)
    c.call("mesh_proxy_boxes", boxes=boxes, active=15, expect_error=True)
    assert c.read("mesh-proxy/state")["selected"] == counts["degrees"]
    c.call("mesh_proxy_boxes", boxes=boxes)
    c.call("mesh_proxy_build", resolution=config["resolution"], opacity=config["threshold"])
    result = wait_for(lambda: c.call("mesh_proxy_state"), lambda s: s["phase"] != "building")
    assert result["phase"] == "preview" and result["selected"] == expected, result
    assert (result["vertices"], result["triangles"]) == (8037, 16312), result
    c.call("mesh_proxy_preview", bend=config["bend"], twist=config["twist"], strength=0.72,
           alternatePlane=True, direction=config["lightDirection"], cast=True, shadows=True)
    preview = c.call("mesh_proxy_state")
    assert preview["ready"] and preview["preview"]["cast"] and preview["preview"]["bend"] < -1
    c.capture("truck-preview")
    assert (OUT / "truck-boxes.jpg").read_bytes() != (OUT / "truck-preview.jpg").read_bytes()
    print("Mesh Proxy build, preview, shadows and capture passed", flush=True)
    before = len(c.read("scene/state")["layers"])
    c.call("mesh_proxy_finish", action="keep")
    assert len(c.read("scene/state")["layers"]) == before+1
    assert len(c.call("history_step", action="undo")["layers"]) == before
    assert len(c.call("history_step", action="redo")["layers"]) == before+1
    c.call("history_step", action="undo")
    print("New layer and history passed", flush=True)
    selection = {}
    if any(t["name"] == "selector_preview" for t in tools):
        c.call("selector_preview", roi=[0.26, 0.42, 0.43, 0.76],
               foreground=[[0.33, 0.54], [0.348, 0.57]], background=[[0.28, 0.65], [0.4, 0.72]])
        selection = wait_for(lambda: c.call("selector_state"),
                             lambda s: s["ready"] or s["phase"] in ("Stale", "Failed", "Cancelled"))
        assert selection["ready"], selection
        assert selection["id"] == layer["id"] and 0 < selection["previewSelected"] <= selection["scoped"]
        c.call("selector_finish", action="replace", expectedRequest=selection["request"]+1, expect_error=True)
        applied = c.call("selector_finish", action="replace", expectedRequest=selection["request"])
        print("Selector preview and apply", applied, flush=True)
        assert applied["applied"] and applied["sceneSelected"] == selection["previewSelected"]
        selection["applied"] = applied["sceneSelected"]
        c.call("history_step", action="undo")
    report = {"selector": selection, "tools": names, "resources": [r["uri"] for r in resources],
              "total": layer["count"], "selected": counts, "vertices": result["vertices"],
              "triangles": result["triangles"], "inputLayers": [x["kind"] for x in initial["scene"]["layers"]]}
    if p2:
        report["p2"] = p2_report
    if p1:
        from p1_checks import exercise_p1
        report["p1"] = exercise_p1(c, output, OUT, layer, boxes, report["tools"], wait_for)
    if editing:
        from editing_checks import exercise_edits
        report["editing"] = exercise_edits(c, output, layer, report["tools"], wait_for)
    (OUT / "validation.json").write_text(json.dumps(report, indent=2))


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("truck", type=Path, help="Original iteration_30000 Truck PLY")
    parser.add_argument("extra", nargs="*", type=Path, help="Optional TSOG, point cloud or mesh fixtures")
    parser.add_argument("--editing", action="store_true", help="Also test editing, selection guards and depth picking")
    parser.add_argument("--p1", action="store_true", help="Test the 17 selection, paint, alignment and camera tools")
    parser.add_argument("--p2", action="store_true", help="Test 9 hybrid, measurement, depth and render tools")
    args = parser.parse_args()
    truck = args.truck.resolve(strict=True)
    with socket.socket() as sock:
        sock.bind(("127.0.0.1", 0))
        port = sock.getsockname()[1]
    default = ROOT / ("build/Release/SplatEditor.exe" if os.name == "nt" else "build/SplatEditor")
    exe = Path(os.environ.get("SPLATSHOP_EXECUTABLE", default)).resolve(strict=True)
    env = dict(os.environ, SPLATSHOP_EXECUTABLE=str(exe), SPLATSHOP_MCP_PORT=str(port),
               SPLATSHOP_MCP_TOKEN=secrets.token_hex(32), SPLATSHOP_MCP_ASSET_ROOT=str(truck.parent))
    env.setdefault("SPLATSHOP_TEST_DISPLAY", "secondary")
    OUT.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="editing-", dir=OUT) as tmp, (OUT / "editor.log").open("w") as log:
        if args.p2:
            from p2_checks import make_assets
            env["SPLATSHOP_MCP_ASSET_ROOT"] = str(make_assets(Path(tmp), truck))
        if args.editing or args.p1 or args.p2:
            env["SPLATSHOP_MCP_OUTPUT_ROOT"] = tmp
        app = subprocess.Popen([str(exe), "--mcp", *[str(x.resolve(strict=True)) for x in args.extra]],
                               cwd=ROOT, env=env, stdout=log, stderr=subprocess.STDOUT)
        try:
            def listening():
                if app.poll() is not None:
                    raise RuntimeError(f"Editor exited with {app.returncode}. See {log.name}")
                with socket.socket() as probe:
                    return probe.connect_ex(("127.0.0.1", port)) == 0
            wait_for(listening, bool, 100)
            with subprocess.Popen([sys.executable, str(BRIDGE), "--no-launch"], cwd=ROOT, env=env,
                                  stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True) as proc:
                exercise(Client(proc), truck, Path(tmp), args.editing, args.p1, args.p2)
                proc.stdin.close()
                assert proc.wait(timeout=5) == 0
        finally:
            if app.poll() is None:
                app.terminate()
                app.wait(timeout=10)


if __name__ == "__main__":
    main()
