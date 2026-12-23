"""Hybrid scene and renderer integration checks for editor_smoke.py --p2."""
import base64
import json
import math
import shutil
import struct


TOOLS = set("""scene_import_gltf pointcloud_settings mesh_settings measure_distance depth_capture
render_multiview render_core_tail render_rade render_resolution""".split())


def make_assets(root, truck):
    assets = root / "assets"
    assets.mkdir()
    shutil.copyfile(truck, assets / truck.name)
    (assets / "center.ply").write_bytes(
        b"ply\nformat ascii 1.0\nelement vertex 1\nproperty float x\nproperty float y\nproperty float z\n"
        b"property uchar red\nproperty uchar green\nproperty uchar blue\nend_header\n0 0 0.94 20 240 160\n")
    data = struct.pack("<15f", -2, 0, -1, 2, 0, -1, 0, 0, 3, 0, 0, 1, 0, .5, 1)
    texture = b"P6\n1 1\n255\n\xff\x00\x00"
    for directory in (assets, root):
        (directory / "positions.bin").write_bytes(data)
        (directory / "red pixel.ppm").write_bytes(texture)
    model = {
        "asset": {"version": "2.0"}, "buffers": [{"byteLength": len(data), "uri": "positions.bin"}],
        "bufferViews": [{"buffer": 0, "byteLength": 36}, {"buffer": 0, "byteOffset": 36, "byteLength": 24}],
        "accessors": [{"bufferView": 0, "componentType": 5126, "count": 3, "type": "VEC3",
                       "min": [-2, 0, -1], "max": [2, 0, 3]},
                      {"bufferView": 1, "componentType": 5126, "count": 3, "type": "VEC2"}],
        "meshes": [{"primitives": [{"attributes": {"POSITION": 0, "TEXCOORD_0": 1}, "material": 0}]}],
        "nodes": [{"mesh": 0, "name": "Center"}], "scenes": [{"nodes": [0]}], "scene": 0,
        "images": [{"uri": "red%20pixel.ppm"}], "textures": [{"source": 0}],
        "materials": [{"doubleSided": True, "pbrMetallicRoughness": {"baseColorTexture": {"index": 0}}}]
    }
    (assets / "triangle.gltf").write_text(json.dumps(model))
    for key in ("images", "buffers"):
        entry = model[key][0]
        uri = entry["uri"]
        entry["uri"] = "%2e%2e/" + uri
        (assets / f"outside-{key}.gltf").write_text(json.dumps(model))
        entry["uri"] = uri
    del model["buffers"][0]["uri"], model["images"], model["textures"]
    model["materials"][0]["pbrMetallicRoughness"] = {"baseColorFactor": [.2, .6, .8, 1]}
    model["nodes"].append({"mesh": 0, "translation": [4, 0, 0]})
    model["scenes"][0]["nodes"].append(1)
    js = json.dumps(model).encode()
    js += b" " * (-len(js) % 4)
    (assets / "pair.glb").write_bytes(
        struct.pack("<5I", 0x46546c67, 2, 28 + len(js) + len(data), len(js), 0x4e4f534a)
        + js + struct.pack("<2I", len(data), 0x004e4942) + data)
    return assets


def depth(c, output=None, **kwargs):
    result = c.rpc("tools/call", {"name": "depth_capture", "arguments": kwargs})
    assert not result["isError"], result["content"][-1]
    meta, image = result["structuredContent"], result["content"][0]
    assert image["type"] == "image" and image["mimeType"] == "image/png"
    png = base64.b64decode(image["data"], validate=True)
    assert png.startswith(b"\x89PNG\r\n\x1a\n") and png[24:26] == b"\x08\x00"
    assert struct.unpack_from(">II", png, 16) == (meta["width"], meta["height"])
    if output:
        output.write_bytes(png)
    return meta


def check_layers(c, truck):
    def layers():
        return {x["id"]: x for x in c.read("scene/state")["layers"]}

    original = layers()
    c.call("pointcloud_settings", id=truck, pixelSize=3, expect_error=True)
    c.call("mesh_settings", id=truck, wireframe=True, expect_error=True)
    c.call("layer_set", id=truck, visible=False)
    assert not depth(c, maxSide=64)["validPixels"]
    c.call("measure_distance", start=[.5, .5], end=[.6, .5], expect_error=True)
    for name in ("outside-buffers.gltf", "outside-images.gltf", "center.ply"):
        c.call("scene_import_gltf", path=name, expect_error=True)
        assert layers().keys() == original.keys()
    imported = c.call("scene_import_gltf", path="pair.glb")["imported"]
    assert len(imported) == 2 and set(imported) == layers().keys() - original.keys()
    c.call("history_step", action="undo")
    assert layers().keys() == original.keys()
    c.call("history_step", action="redo")
    assert set(imported) == layers().keys() - original.keys()
    c.call("mesh_settings", id=imported[0], mode="texture", expect_error=True)
    assert c.call("mesh_settings", id=imported[0], mode="uv")["material"]["mode"] == "uv"
    c.call("history_step", action="undo")
    c.call("history_step", action="undo")

    mesh, = c.call("scene_import_gltf", path="triangle.gltf")["imported"]
    item = layers()[mesh]
    assert item["hasUV"] and item["hasTexture"] and item["material"]["mode"] == "texture", item
    assert c.call("depth_pick", x=.5, y=.5)["hit"]
    c.capture("mesh-textured")
    filled = depth(c, maxSide=640)["validPixels"]
    c.call("mesh_settings", id=mesh, mode="vertex", expect_error=True)
    c.call("mesh_settings", id=mesh, wireWidth=0, expect_error=True)
    c.call("layer_lock", id=mesh, locked=True)
    c.call("mesh_settings", id=mesh, wireframe=True, expect_error=True)
    c.call("layer_lock", id=mesh, locked=False)
    assert c.call("mesh_settings", id=mesh, mode="uv")["material"]["mode"] == "uv"
    style = c.call("mesh_settings", id=mesh, color=[.2, 1, .4], wireframe=True, wireWidth=4)["material"]
    assert style["mode"] == "color" and style["wireframe"]
    c.capture("mesh-wireframe")
    edges = depth(c, maxSide=640)["validPixels"]
    assert 0 < edges < filled / 2 and not c.call("depth_pick", x=.5, y=.5)["hit"], (filled, edges)
    c.call("history_step", action="undo")
    assert layers()[mesh]["material"]["mode"] == "uv" and c.call("depth_pick", x=.5, y=.5)["hit"]
    c.call("history_step", action="redo")
    assert layers()[mesh]["material"] == style
    c.call("layer_delete", id=mesh)

    c.call("scene_import", path="center.ply")
    point = next(x for x in layers().values() if x["selected"])
    key = point["id"]
    c.call("pointcloud_settings", id=key, pixelSize=17, expect_error=True)
    c.call("layer_lock", id=key, locked=True)
    c.call("pointcloud_settings", id=key, pixelSize=8, expect_error=True)
    c.call("layer_lock", id=key, locked=False)
    c.call("pointcloud_settings", id=key, pixelSize=1)
    small = depth(c, maxSide=2048)["validPixels"]
    assert c.call("pointcloud_settings", id=key, pixelSize=12)["pixelSize"] == 12
    large = depth(c, maxSide=2048)["validPixels"]
    assert large > small, (large, small)
    c.call("history_step", action="undo")
    assert layers()[key]["pixelSize"] == 1
    c.call("history_step", action="redo")
    assert layers()[key]["pixelSize"] == 12
    c.call("layer_delete", id=key)
    for extra in original.values():
        if extra["kind"] == "mesh":
            c.call("mesh_settings", id=extra["id"], color=[.35, .4, .6], wireframe=True, wireWidth=2)
        elif extra["kind"] == "points":
            c.call("pointcloud_settings", id=extra["id"], pixelSize=7)
    c.call("layer_set", id=truck, visible=True, select=True)
    assert layers().keys() == original.keys()
    return {"glbLayers": len(imported), "filledPixels": filled, "edgePixels": edges,
            "pointPixels": [small, large]}


def exercise_p2(c, out, layer, tools, wait_for):
    assert TOOLS <= set(tools), TOOLS - set(tools)
    report = {"tools": sorted(TOOLS), **check_layers(c, layer["id"])}
    print("glTF, GLB, access restrictions, undo/redo, wireframe and point footprints passed", report)
    assert c.call("measure_distance", start=[0, 1, 0], end=[3, 5, 0])["distance"] == 5
    a, b = [.5, .5], [.43, .52]
    hits = [c.call("depth_pick", x=x, y=y) for x, y in (a, b)]
    length = math.dist(*[hit["world"] for hit in hits])
    normalized = c.call("measure_distance", start=a, end=b)
    native = c.call("measure_distance", start=hits[0]["pixel"], end=hits[1]["pixel"], units="pixels")
    assert length > 0 and math.isclose(length, normalized["distance"]) and native == normalized
    c.call("measure_distance", start=a, end=[1, 2, 3], expect_error=True)
    c.call("depth_capture", near=6, expect_error=True)
    c.call("depth_capture", values=True, maxSide=129, expect_error=True)
    center = depth(c, maxSide=1, values=True)
    assert center["values"] == [hits[0]["depth"]], (center, hits)
    report.update(distance=length, centerDepth=hits[0]["depth"],
                  depth=depth(c, out / "truck-depth.png", near=6, far=12))
    assert report["depth"]["validPixels"] > 0
    print("Truck world, screen and pixel distances agree. Center depth", report["centerDepth"])

    def resize(width, height, **options):
        c.call("render_resolution", **(options or {"width": width, "height": height}))
        wait_for(lambda: c.read("render/state"), lambda r: (r["width"], r["height"]) == (width, height), 10)

    original = c.read("render/state")
    c.call("render_resolution", preset="720p", width=1000, expect_error=True)
    c.call("render_resolution", height=800, expect_error=True)
    resize(1280, 720, preset="720p")
    assert depth(c, maxSide=64)["sourceWidth"] == 1280
    resize(original["width"], original["height"])
    c.call("render_core_tail", k=0, expect_error=True)
    state = c.call("render_core_tail", k=8, alphaThreshold=.08, opacity=.75)
    assert state["coreTail"]["enabled"] and state["coreTail"]["k"] == 8 and state["mode"] == "core_tail"
    c.capture("truck-core-tail")
    state = c.call("render_rade", mode="depth")
    assert state["rade"]["enabled"] and not state["coreTail"]["enabled"] and state["mode"] == "depth"
    c.capture("truck-rade-depth")
    report["rade"] = depth(c, out / "truck-rade-z.png", source="framebuffer", near=6, far=12)
    assert report["rade"]["validPixels"] > 0
    assert c.call("render_rade", mode="normal")["mode"] == "normal"
    c.capture("truck-rade-normal")
    assert (out / "truck-rade-depth.jpg").read_bytes() != (out / "truck-rade-normal.jpg").read_bytes()
    for pipeline in ("shared", "independent"):
        state = c.call("render_multiview", enabled=True, pipeline=pipeline)
        assert state["multiview"] == {"enabled": True, "pipeline": pipeline} and not state["rade"]["enabled"]
        c.call("depth_capture", expect_error=True)
        c.capture("truck-multiview-" + pipeline)
    assert not c.call("render_multiview", enabled=False)["multiview"]["enabled"]
    assert c.call("depth_pick", x=.5, y=.5)["hit"]
    print("720p, Core-Tail, RaDe depth and normals, shared and independent multiview passed")
    return report
