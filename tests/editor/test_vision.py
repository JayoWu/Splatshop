"""Deterministic checks for the external multi-view review API. No editor required."""
from copy import deepcopy
import json
import math
from pathlib import Path
import sys
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "python"))
from splatshop.client import Editor, EditorError
from splatshop.vision import observe, scan_views, verify_views


class Scene:
    preserve_camera = Editor.preserve_camera

    def __init__(self):
        self.camera = dict(yaw=0.2, pitch=-0.1, radius=8, target=[0, 0, 1], fovY=48, studio={"open": False})
        self.scene = {"layers": [dict(id=5, visible=True, loading=False, kind="3dgs")], "undoSteps": 3}
        self.render = dict(width=1920, height=1080, multiview={"enabled": False}, renderer="3dgs")
        self.evidence = dict(id=5, signature="a123456789123456", live=1000, selected=800, projected=650,
                             coverage=.25, gridWidth=64, gridHeight=36, rect=[0, 0, .5, .5],
                             mask=["1"*32 + "0"*32]*18 + ["0"*64]*18)
        self.depth = dict(width=4, height=2, sourceWidth=1920, sourceHeight=1080,
                          values=[4, 0, 9, 0, 1, 2, 3, 0], validPixels=5)
        self.captures = []

    def state(self):
        return deepcopy(dict(camera=self.camera, render=self.render, scene=self.scene))

    def camera_set(self, **fields):
        self.camera.update(fields)
        return deepcopy(self.camera)

    def capture(self, max_side):
        self.captures.append((self.camera["yaw"], max_side))
        return b"\xff\xd8fixture\xff\xd9"

    def call(self, name, **args):
        if name == "selection_inspect" and args == {"id": 5}:
            return deepcopy(dict(self.evidence, camera=self.camera))
        if name == "depth_capture" and args == {"maxSide": 96, "values": True}:
            return deepcopy(self.depth)
        raise AssertionError((name, args))


class VisionTests(unittest.TestCase):
    def setUp(self):
        self.editor = Scene()

    def test_projection_depth_and_compact_summary(self):
        view = observe(self.editor, 5)
        self.assertEqual(view.image, b"\xff\xd8fixture\xff\xd9")
        self.assertEqual(view.depth["values"], self.editor.depth["values"])
        self.assertEqual(view.depth["medianDepth"], 3)
        self.assertEqual(view.depth["validFraction"], 5/8)
        self.assertEqual(view.depth["maskSamples"], 2)
        self.assertEqual(view.depth["maskMedianDepth"], 4)
        self.assertEqual(view.depth["maskDepthFraction"], 0.5)
        self.assertEqual(view.evidence["projectedFraction"], 650/800)
        summary = json.loads(json.dumps(view.summary(), allow_nan=False))
        self.assertNotIn("mask", summary["evidence"])
        self.assertNotIn("values", summary["depth"])
        self.assertNotIn("image", summary)
        self.assertEqual(summary["evidence"]["signature"], self.editor.evidence["signature"])
        self.assertEqual(summary["camera"], self.editor.camera)

    def test_empty_can_be_observed_but_not_verified(self):
        self.editor.evidence.update(selected=0, projected=0, rect=None, coverage=0, mask=["0"*64]*36)
        views = scan_views(self.editor, 5)
        self.assertIsNone(views[0].depth["maskMedianDepth"])
        self.assertEqual(views[0].evidence["projectedFraction"], 0)
        self.assertTrue(verify_views(views, min_coverage=0, min_projected=0))

    def test_relative_offsets_and_restore(self):
        self.editor.evidence.update(live=800)  # All remaining Gaussians can still be selected.
        before = self.editor.state()
        views = scan_views(self.editor, 5, offsets=(0, 1, -1), max_side=720)
        self.assertEqual(self.editor.captures, [(.2, 720), (1.2, 720), (-.8, 720)])
        self.assertEqual(self.editor.state(), before)
        self.assertEqual(verify_views(views), [])
        self.assertTrue(verify_views(views, min_coverage=.26))
        self.assertTrue(verify_views(views, min_projected=.9))
        self.assertTrue(verify_views(views[:1]))
        self.assertTrue(verify_views(views[:1]*2))
        with self.assertRaises(ValueError):
            verify_views(views, min_projected=-1)

    def test_bad_offsets_fail_before_camera_motion(self):
        with patch.object(self.editor, "camera_set", wraps=self.editor.camera_set) as move:
            for offsets in ((), (0,), (0, 0), (1, 1 + math.tau), (0, .01), (0, math.inf), (0, math.nan)):
                with self.subTest(offsets=offsets), self.assertRaises(ValueError):
                    scan_views(self.editor, 5, offsets=offsets)
            self.editor.camera["pitch"] = math.pi / 2
            with self.assertRaises(ValueError):
                scan_views(self.editor, 5, offsets=(0, math.pi))
            move.assert_not_called()

    def test_changed_during_capture(self):
        for change in (lambda e: e.camera.update(yaw=2), lambda e: e.scene.update(undoSteps=4),
                       lambda e: e.evidence.update(signature="b123456789123456"),
                       lambda e: e.render.update(width=1280)):
            editor = Scene()
            with patch.object(editor, "capture", side_effect=lambda _: change(editor)), self.assertRaises(EditorError):
                observe(editor, 5)

    def test_interaction_guard_runs_before_first_move(self):
        with patch.object(self.editor, "camera_set") as move, \
                patch.object(self.editor, "call", side_effect=EditorError("Active preview")):
            with self.assertRaisesRegex(EditorError, "Active preview"):
                scan_views(self.editor, 5, offsets=(1, -1))
            move.assert_not_called()

    def test_between_views_and_camera_failure(self):
        real_set = self.editor.camera_set
        def changed(**args):
            if args["yaw"] == 1.2:
                self.editor.evidence["signature"] = "b123456789123456"
            return real_set(**args)
        with patch.object(self.editor, "camera_set", changed), self.assertRaisesRegex(EditorError, "between views"):
            scan_views(self.editor, 5, offsets=(0, 1))
        self.assertEqual(self.editor.camera["yaw"], .2)
        with patch.object(self.editor, "camera_set", return_value=self.editor.camera), self.assertRaises(EditorError):
            scan_views(self.editor, 5, offsets=(1, -1))
        with patch.object(self.editor, "capture", side_effect=TimeoutError), self.assertRaises(TimeoutError):
            scan_views(self.editor, 5, offsets=(1, -1))
        self.assertEqual(self.editor.camera["yaw"], .2)

    def test_depth_must_intersect_selection_and_match_viewport(self):
        self.editor.depth.update(values=[0, 0, 9, 0, 1, 2, 3, 0], validPixels=4)
        views = scan_views(self.editor, 5, offsets=(0, 2))
        self.assertGreater(views[0].depth["validFraction"], 0)
        self.assertEqual(views[0].depth["maskDepthFraction"], 0)
        self.assertTrue(verify_views(views))
        for fields in (dict(values=[1]), dict(sourceWidth=600), dict(validPixels=0), dict(values=[math.nan]*8)):
            editor = Scene()
            editor.depth.update(fields)
            with self.subTest(fields=fields), self.assertRaises(EditorError):
                observe(editor, 5)

    def test_verify_rejects_mixed_or_corrupt_evidence(self):
        a, b = scan_views(self.editor, 5, offsets=(0, 1))
        for fields in (dict(id=6), dict(signature="another"), dict(mask=[]), dict(selected=0),
                       dict(live=750), dict(projected=1200), dict(coverage=0), dict(rect=None)):
            altered = deepcopy(b)
            altered.evidence.update(fields)
            with self.subTest(fields=fields):
                self.assertTrue(verify_views([a, altered]))


if __name__ == "__main__":
    unittest.main()
