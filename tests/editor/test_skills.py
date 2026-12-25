"""Registry discovery, transport parity and single-use multi-view approval."""
import base64
from copy import deepcopy
import json
from pathlib import Path
import sys
import unittest

from test_agent import BOX, ReviewScene
from splatshop import Agent, CurrentSelection, Editor, EditorError, PipeTransport, default_registry

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "scripts/ai_assistant"))
from selection_skills import APPLY, SelectionSkills


class PipeFixture:
    def __init__(self):
        self.scene = ReviewScene()
        self.scene.scene["layers"][0].update(locked=False, selected=True)
        self.controls = []

    def control(self, event, data):
        self.controls.append((event, data))

    def dispatch(self, name, args):
        parts = []
        if name == "editor_state":
            result = self.scene.state()
        elif name == "camera_set":
            result = self.scene.camera_set(**args)
        elif name == "viewport_capture":
            jpeg = self.scene.capture(args["maxSide"]) + str(self.scene.camera["yaw"]).encode()
            parts.append({"type": "image", "mimeType": "image/jpeg", "data": base64.b64encode(jpeg).decode()})
            result = {}
        else:
            result = self.scene.call(name, **args)
        parts.append({"type": "text", "text": json.dumps(result)})
        return {"content": parts}


class SkillTests(unittest.TestCase):
    def setUp(self):
        self.pipe = PipeFixture()
        self.bridge = SelectionSkills(self.pipe, lambda _: None, "isolate")
        self.scene = self.pipe.scene
        self.initial = deepcopy(self.scene.evidence)

    def test_named_and_custom_skill_share_catalog(self):
        registry = default_registry()
        registry.register("vehicle", CurrentSelection, "Review a selected vehicle.")
        agent = Agent(self.scene, registry=registry)
        self.assertEqual([x["name"] for x in agent.list_skills()], ["box", "current", "depth", "vehicle"])
        self.assertEqual(agent.run("vehicle", 5).status, "preview")
        self.assertEqual(agent.run("box", 5, parameters={"boxes": [BOX]}).status, "preview")
        self.assertEqual(self.initial, self.scene.evidence)
        bridge = SelectionSkills(self.pipe, lambda _: None, "preview", registry)
        self.assertIn("preview_skill_vehicle", {x["name"] for x in bridge.tools()})
        self.assertNotIn(APPLY, {x["name"] for x in bridge.tools()})
        self.assertNotIn("vehicle", {x["name"] for x in default_registry().catalog()})
        for name in ("vehicle", "../bad", "package.skill"):
            with self.assertRaises(ValueError):
                registry.register(name, CurrentSelection, "Test")
        catalog = registry.catalog()
        catalog[1]["inputSchema"]["properties"]["bad"] = {}
        self.assertNotIn("bad", registry.catalog()[1]["inputSchema"]["properties"])

    def test_parameter_validation(self):
        for name, params in [("bad", {}), ("depth", {}), ("depth", {"ground_z": True}),
                             ("depth", {"ground_z": float("inf")}), ("current", {"mode": "isolate"}),
                             ("box", {"boxes": []}), ("box", {"boxes": [dict(BOX, id=1)]}),
                             ("box", {"boxes": [dict(BOX, size=[1, 0, 1])]}),
                             ("depth", {"ground_z": 0, "clearance": -1})]:
            with self.subTest(name=name), self.assertRaises(ValueError):
                self.bridge.registry.create(name, params)
        self.assertEqual(self.pipe.controls, [])

    def test_pipe_no_mcp_and_no_malformed_responses(self):
        editor = Editor(transport=PipeTransport(self.pipe.dispatch))
        self.assertEqual(editor.state(), self.scene.state())
        with self.assertRaises(ValueError):
            Editor(transport=PipeTransport(self.pipe.dispatch), token="x")
        for bad in (None, {"content": []}, {"isError": True, "content": [{"type":"text","text":"refused"}]}):
            with self.assertRaises(EditorError):
                Editor(transport=PipeTransport(lambda *_: bad)).state()

    def preview(self):
        reply = self.bridge.call("preview_skill_box", {"id": 5, "boxes": [BOX]})
        self.assertFalse(reply["isError"], reply)
        self.assertEqual(len(reply["content"]), 4)
        self.assertEqual(self.initial, self.scene.evidence)
        return {"reviewToken": json.loads(reply["content"][0]["text"])["reviewToken"]}

    def test_approval_is_single_use(self):
        token = self.preview()
        result = self.bridge.call(APPLY, token)
        self.assertFalse(result["isError"], result)
        self.assertEqual(self.scene.evidence["live"], 700)
        self.assertEqual(self.scene.decisions, ["discard", "discard", "accept"])
        self.assertTrue(self.bridge.call(APPLY, token)["isError"])
        self.assertEqual([p["shareImages"] for e,p in self.pipe.controls if e == "skill_begin"], [True, False])

    def test_stale_selection_and_camera_rejected(self):
        for change in ("selection", "camera", "token"):
            self.setUp()
            token = self.preview()
            if change == "selection":
                self.scene.evidence["signature"] = "d" * 16
            elif change == "camera":
                self.scene.camera["yaw"] += .5
            else:
                token["reviewToken"] = "invalid"
            self.assertTrue(self.bridge.call(APPLY, token)["isError"])
            self.assertNotIn("accept", self.scene.decisions)
            self.assertIsNone(self.scene.pending)

    def test_invalid_target_or_unknown_command(self):
        self.scene.scene["layers"][0]["locked"] = True
        self.assertTrue(self.bridge.call("preview_skill_current", {"id": 5})["isError"])
        self.assertIn("stopped", self.bridge.local('/skill bad {"mode":"select"}'))
        self.assertEqual(self.pipe.controls, [])


if __name__ == "__main__":
    unittest.main()
