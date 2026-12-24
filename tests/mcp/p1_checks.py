"""Run via editor_smoke.py --p1 against a disposable GPU editor."""
import json
import math
import shutil
import struct

from editing_checks import first_row

TOOLS = set("""select_brush select_rectangle select_sphere select_box selection_state paint_color
color_correction selection_restore align_three_points camera_keyframes camera_keyframe_update
camera_keyframe_delete camera_path_save camera_path_load camera_record camera_record_settings camera_fov""".split())


def check_avi(file, frames, width, height, fps):
    data = file.read_bytes()
    assert data[:4] == b"RIFF" and data[8:12] == b"AVI " and b"MJPG" in data
    assert struct.unpack_from("<I", data, 4)[0] == len(data)-8
    avih = data.index(b"avih")+8
    assert struct.unpack_from("<I", data, avih)[0] == 1000000//fps
    assert struct.unpack_from("<I", data, avih+16)[0] == frames
    assert struct.unpack_from("<II", data, avih+32) == (width, height)
    pos = data.index(b"movi")+4
    images = []
    for _ in range(frames):
        assert data[pos:pos+4] == b"00dc"
        size = struct.unpack_from("<I", data, pos+4)[0]
        frame = data[pos+8:pos+8+size]
        assert frame.startswith(b"\xff\xd8") and frame.endswith(b"\xff\xd9")
        images.append(frame)
        pos += 8 + size + size % 2
    assert data[pos:pos+4] == b"idx1" and struct.unpack_from("<I", data, pos+4)[0] == frames*16
    return images


def exercise_p1(c, root, out, layer, boxes, names, wait_for):
    assert TOOLS <= set(names), TOOLS-set(names)
    key = layer["id"]
    def call(tool, **kw):
        return c.call(tool, id=key, **kw)
    def state():
        return call("selection_state")
    def undo():
        c.call("history_step", action="undo")
    def redo():
        c.call("history_step", action="redo")
    initial = state()
    assert initial["live"] == layer["count"] and initial["selected"] == 0 and initial["bounds"] is None
    call("select_rectangle", rect=[.6, .5, .4, .8], expect_error=True)
    call("select_brush", points=[[1.5, .5]], radiusPx=20, expect_error=True)
    rect = [.26, .42, .43, .76]
    rectangle = call("select_rectangle", rect=rect)["selected"]
    assert 0 < rectangle < layer["count"]
    view = c.read("render/state")
    pixels = [v*view[dim] for v, dim in zip(rect, ["width", "height"]*2)]
    same = call("select_rectangle", rect=pixels, units="pixels")
    assert abs(same["selected"]-rectangle) <= 2, same
    stroke = [[.33, .54], [.348, .57]]
    brush = call("select_brush", points=stroke, radiusPx=24, mode="intersect")["selected"]
    assert 0 < brush < rectangle
    assert call("select_brush", points=stroke, radiusPx=24, mode="subtract")["selected"] == 0
    undo()
    assert state()["selected"] == brush
    redo()
    assert state()["selected"] == 0
    picked = c.call("depth_pick", x=.5, y=.5)["world"]
    sphere = call("select_sphere", center=picked, radius=.25)["selected"]
    assert 0 < sphere < layer["count"]
    stats = state()
    for point in [stats["center"], stats["centroid"]]:
        assert math.dist(point, picked) <= .25
    assert stats["layers"][0]["selected"] == sphere
    for i, box in enumerate(boxes):
        union = call("select_box", **box, mode="add" if i else "replace")["selected"]
    assert union == 464854, union
    before = state()
    kept = call("selection_keep", expectedSelected=before["selected"], expectedLive=before["live"])
    assert kept["selected"] == kept["live"] == union and kept["affected"] == kept["deleted"] == 2076372
    assert state()["live"] == union
    call("selection_clear")
    c.capture("truck-kept")
    undo()
    undo()
    assert state() == before
    rotated = call("select_box", **boxes[0], degrees=[0, 0, 35])["selected"]
    assert 0 < rotated < union
    call("layer_lock", locked=True)
    call("selection_keep", expectedSelected=rotated, expectedLive=before["live"], expect_error=True)
    call("select_sphere", center=picked, radius=.25, expect_error=True)
    call("paint_color", color=[1, 0, 0], expect_error=True)
    assert state()["selected"] == rotated
    call("layer_lock", locked=False)
    print("Rectangle, brush, sphere, rotated box and selection state passed", rectangle, brush, sphere, union, flush=True)

    call("select_sphere", center=picked, radius=.25)
    assert call("selection_delete")["affected"] == sphere
    assert state()["deleted"] == sphere
    assert call("selection_restore")["affected"] == sphere
    assert state()["live"] == layer["count"]
    undo()
    assert state()["deleted"] == sphere
    redo()
    assert state()["deleted"] == 0
    assert call("select_sphere", center=picked, radius=.25)["selected"] == sphere
    def sample(name):
        path = name+".ply"
        assert call("scene_export", selectedOnly=True, path=path)["count"] == sphere
        return first_row(root/path, sphere, 3)
    original = sample("unpainted")
    call("paint_color", color=[2, 0, 0], expect_error=True)
    assert call("paint_color", color=[.5, .5, .5])["affected"] == sphere
    gray = sample("gray")
    assert gray[6:9] == (0., 0., 0.) and gray[9:] == original[9:]
    assert call("color_correction", brightness=30, contrast=5, gamma=1.1, hue=20,
                saturation=.1, lightness=.03)["affected"] == sphere
    corrected = sample("corrected")
    assert all(map(math.isfinite, corrected)) and corrected[6:9] != gray[6:9] and corrected[9:] == gray[9:]
    undo()
    assert sample("undo-color") == gray
    undo()
    assert sample("undo-paint") == original
    redo()
    assert sample("redo-paint") == gray
    undo()
    call("color_correction", gamma=0, expect_error=True)
    c.call("color_correction", brightness=1, selectedOnly=False, expect_error=True)
    points = [[0, 0, 0], [1, 0, 0], [0, 1, 0]]
    call("align_three_points", points=[points[0]]*3, expect_error=True)
    before = state()["center"]
    call("align_three_points", points=points, targetPoints=[[x+1, y+2, z+3] for x, y, z in points])
    assert math.dist(state()["center"], [v+i+1 for i, v in enumerate(before)]) < 1e-4
    undo()
    assert math.dist(state()["center"], before) < 1e-5
    call("align_three_points", points=points)
    undo()
    assert math.dist(state()["center"], before) < 1e-5
    call("selection_clear")
    call("paint_color", color=[1, 0, 0], expect_error=True)
    print("Soft restore, paint, color correction, alignment and exact undo passed", flush=True)
    video = exercise_camera(c, root, out, key, wait_for)
    return {"tools": sorted(TOOLS), "rectangle": rectangle, "brush": brush, "sphere": sphere,
            "boxUnion": union, "kept": kept, "rotatedBox": rotated, "video": video}


def exercise_camera(c, root, out, key, wait_for):
    def keys():
        return c.call("camera_keyframes")
    def status():
        return c.read("camera/state")["studio"]
    start = c.read("camera/state")
    original = keys()
    assert len(original["keys"]) == 2
    c.call("camera_keyframe_delete", index=0, expect_error=True)
    c.call("camera_fov", degrees=151, expect_error=True)
    assert c.call("camera_fov", degrees=55)["fovY"] == 55
    c.call("camera_studio", action="open")
    c.call("select_box", id=key, size=[1, 1, 1], center=[0, 0, 0], expect_error=True)
    c.call("camera_studio", action="add")
    assert len(keys()["keys"]) == 3 and keys()["keys"][2]["fovY"] == 55
    c.call("camera_keyframe_delete", index=2)
    c.call("camera_keyframe_delete", index=2, expect_error=True)
    c.call("camera_keyframe_update", index=1, quaternion=[0, 0, 0, 0], expect_error=True)
    assert keys()["keys"] == original["keys"]
    c.call("camera_path_save", path="original.json")
    c.call("camera_path_save", path="original.json", expect_error=True)
    c.call("camera_path_save", path="../outside.json", expect_error=True)
    c.call("camera_path_save", path="wrong.avi", expect_error=True)
    c.call("camera_keyframe_update", index=0, secondsToNext=1., fovY=51)
    c.call("camera_keyframe_update", index=1, position=[-2.8, -7., 3.1], lookAt=[0., 0., .94], fovY=47)
    c.call("camera_record_settings", path="../escape.avi", expect_error=True)
    c.call("camera_record_settings", path="wrong.mp4", expect_error=True)
    c.call("camera_record_settings", fps=0, expect_error=True)
    settings = c.call("camera_record_settings", width=640, height=360, jpegQuality=90, fps=24, path="truck.avi")
    assert settings["width"] == 640 and settings["fps"] == 24
    expected = keys()
    assert expected["duration"] == 1 and expected["keys"][0]["fovY"] == 51
    c.call("camera_path_save", path="test.json")
    c.call("camera_keyframe_delete", index=1)
    c.call("camera_record", action="start", expect_error=True)
    c.call("camera_path_load", path="test.json", expect_error=True)
    (root/"broken.json").write_text(json.dumps({"format": "splatshop-camera-path", "version": 1, "cameras": [{}]}))
    c.call("camera_path_load", path="broken.json", replace=True, expect_error=True)
    assert len(keys()["keys"]) == 1
    c.call("camera_path_load", path="test.json", replace=True)
    loaded = keys()
    for old, new in zip(expected["keys"], loaded["keys"], strict=True):
        assert math.dist(old["quaternion"], new["quaternion"]) < 1e-5
        for field in ("position", "secondsToNext", "fovY"):
            assert old[field] == new[field]
    assert loaded["output"] == settings
    print("Camera FOV, keyframes, JSON path and guarded outputs passed", flush=True)
    recording = c.call("camera_record", action="start")
    assert recording["recording"] and recording["totalFrames"] == 24
    done = wait_for(status, lambda s: not s["recording"])
    assert done["recordingState"] == "complete" and done["frames"] == 24, done
    images = check_avi(root/"truck.avi", 24, 640, 360, 24)
    assert images[0] != images[-1]
    shutil.copyfile(root/"truck.avi", out/"truck-p1.avi")
    (out/"truck-p1-first.jpg").write_bytes(images[0])
    (out/"truck-p1-last.jpg").write_bytes(images[-1])
    c.call("camera_record", action="start", expect_error=True)
    c.call("camera_record", action="start", path="../outside.avi", expect_error=True)
    c.call("camera_keyframe_update", index=0, secondsToNext=30)
    c.call("camera_record", action="start", path="partial.avi")
    c.call("camera_keyframe_delete", index=0, expect_error=True)
    c.call("camera_record_settings", fps=25, expect_error=True)
    stopped = c.call("camera_record", action="stop")
    assert stopped["recordingState"] == "stopped" and 0 < stopped["frames"] < stopped["totalFrames"]
    check_avi(root/"partial.avi", stopped["frames"], 640, 360, 24)
    c.call("camera_path_load", path="original.json", replace=True)
    c.call("camera_studio", action="close")
    c.call("camera_fov", degrees=start["fovY"])
    print("Complete 24-frame AVI and early stop passed", stopped["frames"], flush=True)
    return {"frames": done["frames"], "partialFrames": stopped["frames"], "settings": settings}
