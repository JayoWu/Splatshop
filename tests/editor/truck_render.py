"""Run real Gaussian adapters against Truck through an isolated editor's MCP endpoint."""
import json
import math
import time

from truck_sdk import N, PRESET, ROOT, main
from splatshop import EditorError

OUT = ROOT / "build/editor-render-results"


def read_render(editor):
    data = editor._rpc("resources/read", {"uri": "splatshop://render/state"})
    return json.loads(data["contents"][0]["text"])


def reject(editor, name, **params):
    before = read_render(editor)
    try:
        editor.call(name, **params)
    except EditorError:
        assert read_render(editor) == before, f"{name} mutated render settings on error"
    else:
        raise AssertionError(f"Unexpected success for {name} {params}")


def verify_inversphere(editor, layer, initial):
    # Sample an empty point beside the truck. The orbit camera looks toward
    # that point from the hemisphere containing the vehicle.
    key = layer["id"]
    center, radius = [0, -3.6, 2.2], 1.95
    fov = math.radians(initial["camera"]["fovY"])
    distance = radius * math.hypot(1, 1 / (.82 * math.tan(fov / 2)))
    with editor.preserve_camera():
        editor.camera_set(target=center, yaw=math.pi, pitch=.23, radius=distance)
        settings = dict(center=center, radius=radius, farDistance=0, compression=10, amount=1, glass=.8)
        state = editor.call("render_set", inversphere=settings)
        assert state == read_render(editor)
        values = state["inversphere"]
        assert values["style"] == "natural"
        assert all(math.isclose(x, y, rel_tol=1e-6) for x, y in zip(values["center"], center))
        for name in settings.keys() - {"center"}:
            assert math.isclose(values[name], settings[name], rel_tol=1e-6), values
        for invalid in ({"style": "bad"}, {"radius": 0}, {"farDistance": 1}, {"center": [0, 0]},
                        {"compression": -1}, {"glass": 1.2}, {"amount": -.01}, {"unexpected": 1}):
            reject(editor, "render_set", renderer="3dgs", grid=True, inversphere=invalid)
        reject(editor, "depth_pick", x=.5, y=.5)
        reject(editor, "depth_capture", source="framebuffer", maxSide=96)
        reject(editor, "select_rectangle", id=key, rect=[0, 0, 1, 1])
        reject(editor, "select_brush", id=key, points=[[.5, .5]], radiusPx=20)
        reject(editor, "selection_inspect", id=key)
        seen = set()
        for label, patch in [
            ("inversphere", {}), ("glass", {"style": "glass"}), ("bare", {"glass": 0}),
            ("classical", {"style": "natural", "compression": 0}),
            ("finite", {"farDistance": 9}), ("blend", {"amount": .5}), ("unfold", {"amount": 0}),
        ]:
            if patch:
                result = editor.call("render_set", inversphere=patch)
                assert result == read_render(editor) and result["renderer"] == "inversphere"
            frame = editor.capture(1280)
            assert frame.startswith(b"\xff\xd8") and frame not in seen, label
            seen.add(frame)
            (OUT / f"{label}.jpg").write_bytes(frame)
        reject(editor, "render_set", inversphere={"radius": 9})
        editor.call("render_set", inversphere=settings)
        editor.camera_set(yaw=math.pi - .45)
        reverse = editor.capture(1280)
        assert reverse not in seen
        (OUT / "orbit.jpg").write_bytes(reverse)
    assert editor.state()["scene"] == initial["scene"]
    assert editor.state()["camera"] == initial["camera"]
    print("Inversphere orbit, controls, rejection and unchanged scene passed.", flush=True)


def run(editor, path):
    tools = {t["name"]: t for t in editor.tools()}
    ids = tools["render_set"]["inputSchema"]["properties"]["renderer"]["enum"]
    assert ids == ["3dgs", "perspective", "sort_free", "inversphere"], ids
    editor.call("render_set", renderer="3dgs", grid=False, axes=False)
    editor.call("render_resolution", preset="720p")
    deadline = time.monotonic() + 15
    while True:
        state = read_render(editor)
        if (state["width"], state["height"]) == (1280, 720):
            break
        assert time.monotonic() < deadline, state
        time.sleep(.05)
    assert [b["id"] for b in state["backends"]] == ids
    assert editor.render_backends() == state["backends"]
    capabilities = {b["id"]: b["supports"] for b in state["backends"]}
    assert all(b["available"] for b in state["backends"])
    assert capabilities["3dgs"]["selectorCoverage"] == ("selector_preview" in tools)
    assert capabilities["3dgs"]["calibratedViews"] and capabilities["sort_free"]["measurementDepth"]
    assert not capabilities["perspective"]["measurementDepth"]
    reject(editor, "render_set", renderer="unknown", grid=True)

    layer = editor.import_scene(path.name, timeout=90)
    assert layer["kind"] == "3dgs" and layer["count"] == N, layer
    config = json.loads(PRESET.read_text())
    editor.layer_set(layer["id"], transform=config["worldRows"])
    editor.camera_set(target=config["target"], yaw=config["yaw"], pitch=config["pitch"],
                      radius=config["radius"] * 1.65)
    initial = editor.state()
    assert initial["render"] == state
    frames, depths = set(), {}
    for renderer in ids:
        result = editor.set_renderer(renderer)
        assert result == read_render(editor) == editor.state()["render"]
        assert result["renderer"] == renderer and result["mode"] == "color"
        if renderer == "inversphere":
            assert not any(capabilities[renderer].values())
            verify_inversphere(editor, layer, initial)
            continue
        frame = editor.capture(1280)
        assert frame.startswith(b"\xff\xd8") and frame.endswith(b"\xff\xd9")
        assert frame not in frames, f"Unchanged viewport after switching to {renderer}"
        frames.add(frame)
        (OUT / f"{renderer}.jpg").write_bytes(frame)
        source = "measurement" if capabilities[renderer]["measurementDepth"] else "framebuffer"
        depth = editor.call("depth_capture", maxSide=96, source=source)
        # This Truck view includes background. A missing core fragment must
        # not turn the clear depth into a finite FLT_MAX hit.
        assert 0 < depth["validPixels"] < depth["width"] * depth["height"], depth
        assert 0 < depth["minDepth"] <= depth["maxDepth"] < 1e6, depth
        depths[renderer] = {name: depth[name] for name in ("source", "validPixels", "minDepth", "maxDepth")}
        if renderer == "perspective":
            reject(editor, "render_resolution", preset="4k")
        if capabilities[renderer]["selectionEvidence"]:
            assert editor.call("selection_inspect", id=layer["id"])["live"] == N
        else:
            reject(editor, "selection_inspect", id=layer["id"])
        print(renderer, depths[renderer], flush=True)

    # Each advanced operation should choose a capable backend, then release
    # its incompatible settings when switching back to the alternative.
    for action, feature, params in (
        ("render_multiview", "multiview", {"enabled": True, "pipeline": "independent"}),
        ("render_core_tail", "coreTail", {"enabled": True, "k": 8}),
        ("render_rade", "rade", {"mode": "normal"}),
    ):
        active = editor.call(action, **params)
        assert active["renderer"] == "3dgs" and active[feature]["enabled"], active
        assert active == read_render(editor)
        off = editor.call("render_set", renderer="sort_free")
        assert off["mode"] == "color" and not any(off[k]["enabled"] for k in ("multiview", "coreTail", "rade"))
    editor.call("render_set", renderer="3dgs")
    final = editor.state()
    assert final["camera"] == initial["camera"] and final["scene"] == initial["scene"]
    assert editor.call("selection_inspect", id=layer["id"])["live"] == N
    report = {"backends": state["backends"], "depths": depths, "gaussians": N}
    (OUT / "report.json").write_text(json.dumps(report, indent=2), encoding="utf8")
    print("Four distinct renderers, depth, capability checks and unchanged scene passed.", flush=True)


if __name__ == "__main__":
    main(run, OUT)
