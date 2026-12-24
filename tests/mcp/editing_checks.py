"""P0 editor checks. Run via editor_smoke.py --editing against a disposable instance."""
from collections import Counter
import json
import math
import shutil
import struct

TOOLS = set("""scene_save scene_export scene_open layer_create layer_delete layer_rename layer_duplicate
layer_merge layer_lock selection_delete selection_keep selection_clear selection_invert selection_transform
selection_duplicate depth_pick""".split())


def first_row(path, count, degree):
    with path.open("rb") as file:
        header = []
        for line in file:
            header.append(line.decode("ascii").strip())
            if header[-1] == "end_header":
                break
        values = 17 + 3 * ((degree+1)**2-1)
        assert any(s.startswith("element vertex ") and int(s.split()[-1]) == count for s in header)
        assert sum(s.startswith("property float ") for s in header) == values
        assert path.stat().st_size == file.tell() + 4 * count * values
        return struct.unpack(f"<{values}f", file.read(4*values))


def check_copied_rows(original, copy, degree):
    # The CUDA filter allocates destination indices with atomicAdd. The first
    # row can change, and valid Gaussians may have zero higher-order SH terms.
    stride = 4 * (17 + 3 * ((degree+1)**2-1))

    def rows(path):
        with path.open("rb") as file:
            for line in file:
                if line.strip() == b"end_header":
                    break
            while row := file.read(stride):
                assert len(row) == stride
                yield row

    counts = Counter(rows(original))
    counts.subtract(rows(copy))
    assert not any(counts.values()), "Duplicate must preserve every Gaussian and its SH coefficients"


def exercise_edits(c, root, layer, names, wait_for):
    assert TOOLS <= set(names), TOOLS - set(names)
    key = layer["id"]
    def find(i):
        return next(x for x in c.read("scene/state")["layers"] if x["id"] == i)
    def undo():
        return c.call("history_step", action="undo")
    def redo():
        return c.call("history_step", action="redo")
    def ids():
        return [x["id"] for x in c.read("scene/state")["layers"]]
    assert layer["shDegree"] == 3
    for extra in list(c.read("scene/state")["layers"]):
        if extra["kind"] not in ("points", "mesh", "tsog"):
            continue
        clone = c.call("layer_duplicate", id=extra["id"])
        assert clone["kind"] == extra["kind"] and clone["count"] == extra["count"]
        c.call("layer_delete", id=clone["id"])
    pick = c.call("depth_pick", x=.5, y=.5)
    assert pick["hit"] and pick["depth"] > 0 and all(map(math.isfinite, pick["world"])), pick
    x, y = pick["pixel"]
    native = c.call("depth_pick", x=x, y=y, units="pixels")
    assert math.dist(native["world"], pick["world"]) < .001
    c.call("depth_pick", x=1.1, y=0, expect_error=True)
    c.call("depth_pick", x=pick["width"], y=0, units="pixels", expect_error=True)
    c.call("layer_set", id=key, visible=False)
    assert not c.call("depth_pick", x=.5, y=.5)["hit"]
    c.call("layer_set", id=key, visible=True, select=True)
    print("Depth hit, pixel agreement and miss passed", pick, flush=True)
    assert c.call("selection_clear", id=key)["selected"] == 0
    c.call("selection_keep", id=key, expectedSelected=1, expectedLive=layer["count"], expect_error=True)
    assert c.call("selection_invert", id=key)["selected"] == layer["count"]
    c.call("selection_keep", id=key, expectedSelected=layer["count"], expectedLive=layer["count"], expect_error=True)
    assert c.call("selection_clear", id=key)["affected"] == layer["count"]
    c.call("selection_delete", id=key, expect_error=True)
    c.call("selection_duplicate", id=key, expect_error=True)
    c.call("selection_transform", offset=[0, 1, 0], expect_error=True)
    c.call("selector_preview", roi=[.26, .42, .43, .76],
           foreground=[[.33, .54], [.348, .57]], background=[[.28, .65], [.4, .72]])
    wait_for(lambda: c.call("selector_state"), lambda s: s["ready"])
    applied = c.call("selector_finish", action="replace")["sceneSelected"]
    assert 0 < applied < layer["count"]
    def export(name, **options):
        result = c.call("scene_export", path=name, **options)
        assert result["count"] == applied, result
        return first_row(root/name, applied, 3)
    before = export("initial.ply", id=key, selectedOnly=True)
    assert any(abs(v) > 1e-8 for v in before[9:54])
    c.call("scene_export", path="initial.ply", expect_error=True)
    c.call("scene_export", path="../outside.ply", expect_error=True)
    c.call("scene_export", path="bad.txt", expect_error=True)
    assert c.call("selection_transform", id=key, offset=[.25, 0, 0])["affected"] == applied
    moved = export("moved.ply", id=key, selectedOnly=True)
    assert math.dist(moved[:3], [before[0]+.25, *before[1:3]]) < .0001, (before[:3], moved[:3])
    undo()
    assert export("restored.ply", id=key, selectedOnly=True) == before
    redo()
    assert export("redone.ply", id=key, selectedOnly=True) == moved
    undo()
    c.call("selection_transform", id=key, degrees=[10, 0, 25], scale=[1.1, .95, 1])
    undo()
    assert export("unscaled.ply", id=key, selectedOnly=True) == before
    copied = c.call("selection_duplicate", name="Truck selection", id=key)
    assert copied["count"] == applied and copied["shDegree"] == 3
    export("copied.ply", id=copied["id"])
    check_copied_rows(root/"initial.ply", root/"copied.ply", 3)

    # A second visible layer is active. Only the explicitly reviewed layer may change.
    original = c.call("selection_state", id=key)
    other = c.call("selection_state", id=copied["id"])
    keep = dict(id=key, expectedSelected=original["selected"], expectedLive=original["live"])
    for missing in keep:
        c.call("selection_keep", expect_error=True, **{k: v for k, v in keep.items() if k != missing})
    for field in ("expectedSelected", "expectedLive"):
        c.call("selection_keep", expect_error=True, **{**keep, field: keep[field]+1})
    assert c.call("selection_state", id=key) == original
    result = c.call("selection_keep", **keep)
    assert result["affected"] == layer["count"]-applied and result["id"] == key
    kept = c.call("selection_state", id=key)
    assert kept["selected"] == kept["live"] == applied and kept["bounds"] == original["bounds"]
    assert c.call("selection_state", id=copied["id"]) == other
    undo()
    assert c.call("selection_state", id=key) == original
    redo()
    assert c.call("selection_state", id=key) == kept
    undo()
    print("Selection keep count guards, layer scope and one-step undo/redo passed", result, flush=True)

    deleted = c.call("selection_delete", id=key)
    assert deleted["affected"] == applied
    c.call("scene_export", path="empty.ply", id=key, selectedOnly=True, expect_error=True)
    assert c.call("selection_invert", id=key)["selected"] == layer["count"] - applied
    undo()
    undo()
    assert export("undeleted.ply", id=key, selectedOnly=True) == before
    c.call("selection_clear", id=key)
    print("Selection edits, exact undo/redo and third-order SH export passed", applied, flush=True)

    empty = c.call("layer_create", name="Scratch")
    dst = empty["id"]
    assert empty["count"] == 0
    assert c.call("layer_rename", id=dst, name="Truck copy")["name"] == "Truck copy"
    c.call("layer_rename", id=dst, name="../escape", expect_error=True)
    assert c.call("layer_lock", id=dst, locked=True)["locked"]
    for op in ["layer_delete", "layer_duplicate", "selection_invert"]:
        c.call(op, id=dst, expect_error=True)
    c.call("layer_lock", id=dst, locked=False)
    duplicate = c.call("layer_duplicate", id=copied["id"], name="Spare")
    assert duplicate["count"] == applied
    src = duplicate["id"]
    c.call("layer_merge", id=src, target=src, expect_error=True)
    order = ids()
    merged = c.call("layer_merge", id=src, target=dst)
    assert merged["id"] == dst and merged["count"] == applied and src not in ids()
    undo()
    assert ids() == order and find(dst)["count"] == 0
    redo()
    assert find(dst)["count"] == applied and src not in ids()
    export("merged.ply", id=dst)
    both = c.call("layer_merge", id=copied["id"], target=dst)
    assert both["count"] == 2 * applied and both["shDegree"] == 3
    undo()
    assert find(dst)["count"] == applied and find(copied["id"])["count"] == applied
    c.call("layer_delete", id=dst)
    assert dst not in ids()
    undo()
    assert find(dst)["name"] == "Truck copy"
    redo()
    assert dst not in ids()
    c.call("layer_lock", id=copied["id"], locked=True)
    c.call("layer_set", id=copied["id"], visible=False)
    c.call("layer_create", name="Empty")
    c.call("layer_set", id=key, select=True)
    print("Layer creation, lock, duplication, merge, rename and deletion passed", flush=True)
    original = c.call("editor_state")
    expected = original["scene"]["layers"]
    saved_pick = c.call("depth_pick", x=.5, y=.5)
    assert saved_pick["hit"] and math.dist(saved_pick["world"], pick["world"]) < .001
    result = c.call("scene_save", path="project")
    assert result["layers"] == len(expected) and result["gaussians"] == layer["count"]+applied, result
    c.call("scene_save", path="project", expect_error=True)
    c.call("scene_save", path="../escape", expect_error=True)
    c.call("scene_open", path="project", expect_error=True)
    (root/"invalid.json").write_text('{"camera":{}}')
    c.call("scene_open", path="invalid.json", replace=True, expect_error=True)
    bad = json.loads((root/"project/scene.json").read_text())
    bad["layers"][0]["file"] = "../initial.ply"
    (root/"project/bad.json").write_text(json.dumps(bad))
    c.call("scene_open", path="project/bad.json", replace=True, expect_error=True)
    assert ids() == [x["id"] for x in expected]
    c.call("layer_delete", id=key)
    c.call("camera_set", radius=2.)
    if "camera_fov" in names:
        c.call("camera_fov", degrees=73 if original["camera"]["fovY"] != 73 else 62)
    # Legacy projects have only a camera in scene.json and discover layers in splats/.
    legacy = root/"legacy"
    (legacy/"splats").mkdir(parents=True)
    (legacy/"assets").mkdir()
    shutil.copyfile(root/"initial.ply", legacy/"splats"/"saved.ply")
    legacy_camera = {k: original["camera"][k] for k in ("radius", "yaw", "pitch", "target")}
    (legacy/"scene.json").write_text(json.dumps({"camera": legacy_camera}))
    c.call("scene_open", path="legacy/scene.json", replace=True)
    legacy_layer = wait_for(lambda: c.read("scene/state")["layers"][0], lambda s: not s["loading"])
    assert legacy_layer["count"] == applied and legacy_layer["name"] == "saved"
    print("Legacy project and malformed project rejection passed", flush=True)
    c.call("scene_open", path="project", replace=True)
    state = wait_for(lambda: c.call("editor_state"), lambda s: all(not x["loading"] for x in s["scene"]["layers"]))
    actual = state["scene"]["layers"]
    assert len(actual) == len(expected) and not state["scene"]["undoSteps"]
    for old, new in zip(expected, actual):
        for field in ("kind", "name", "locked", "visible", "selected", "count", "transform", "shDegree", "material", "pixelSize"):
            assert old.get(field) == new.get(field), (field, old, new)
    for field in ("radius", "yaw", "pitch", "target"):
        assert state["camera"][field] == original["camera"][field]
    if "camera_fov" in names:
        assert state["camera"]["fovY"] == original["camera"]["fovY"]
    # Check the first available frame too. SH color caching must not change depth.
    picks = [c.call("depth_pick", x=.5, y=.5) for _ in range(4)]
    for probe in picks:
        assert probe["hit"] and math.dist(probe["world"], saved_pick["world"]) < .001, probe
    again = picks[0]
    c.capture("truck-reopened")
    print("Saved and reopened project", result, flush=True)
    return {"tools": sorted(TOOLS), "pick": pick, "reopenedPick": again, "reopenedDepths": [p["depth"] for p in picks], "edited": applied,
            "project": result, "legacyCount": legacy_layer["count"], "reopenedLayers": [n["kind"] for n in actual]}
