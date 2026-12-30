"""Run real Gaussian adapters against Truck through an isolated editor's MCP endpoint."""
import json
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


def run(editor, path):
    tools = {t["name"]: t for t in editor.tools()}
    ids = tools["render_set"]["inputSchema"]["properties"]["renderer"]["enum"]
    assert ids == ["3dgs", "perspective", "sort_free"], ids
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
    print("Three distinct renderers, depth, capability checks and unchanged scene passed.", flush=True)


if __name__ == "__main__":
    main(run, OUT)
