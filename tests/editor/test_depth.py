"""Synthetic orbit observations, independent of the renderer and GPU."""
import math
from pathlib import Path
import sys
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "python"))
from splatshop.depth import contact_boxes, estimate_box
from splatshop.vision import Observation


def scene(yaw, *, empty=False):
    # Ray-cast an off-origin cuboid, a separate pillar and a flat ground plane.
    target, radius, pitch = [3, -4, 2.5], 9, -.24
    w, h, fov = 96, 54, 47
    camera = dict(target=target, radius=radius, pitch=pitch, yaw=yaw, fovY=fov)
    cy, sy = math.cos(yaw), math.sin(yaw)
    cp, sp = math.cos(pitch), math.sin(pitch)
    forward, right, up = (-sy*cp, cy*cp, sp), (cy, sy, 0), (sy*sp, -cy*sp, cp)
    origin = [t-radius*f for t, f in zip(target, forward)]
    boxes = [] if empty else [([1, -5, 1.5], [5, -3, 3.6]), ([6.4, -3, 1.5], [7, -2, 4])]
    values = []
    for y in range(h):
        for x in range(w):
            step = math.tan(math.radians(fov)/2)/h
            ray = [f + step*((2*x+1-w)*r + (h-2*y-1)*u) for f, r, u in zip(forward, right, up)]
            hit = (1.5-origin[2])/ray[2] if ray[2] < 0 else math.inf
            for lo, hi in boxes:
                intervals = [sorted(((a-o)/d, (b-o)/d)) for a, b, o, d in zip(lo, hi, origin, ray)]
                near = max(a for a, b in intervals)
                if 0 < near <= min(b for a, b in intervals):
                    hit = min(hit, near)
            values.append(hit if math.isfinite(hit) else 0)
    return Observation(b"", {}, camera, dict(width=w, height=h, values=values))


class DepthTests(unittest.TestCase):
    def test_reconstruct_box(self):
        views = [scene(.36+i*math.tau/3) for i in range(3)]
        box = estimate_box(views, ground_z=1.5, clearance=.1)
        for actual, expected in zip(box["center"], [3, -4, 2.6]):
            self.assertAlmostEqual(actual, expected, delta=.15)
        for actual, expected in zip(box["size"], [4, 2, 2]):
            self.assertAlmostEqual(actual, expected, delta=.22)
        self.assertAlmostEqual(box["center"][2]-box["size"][2]/2, 1.6)

    def test_supports_do_not_extend_ground_between_contacts(self):
        body = dict(center=[0, 0, 1], size=[5, 3, 2])
        cloud = [(x+i*.05, -.5, .21, 0, False) for x in (-1.2, 1) for i in range(5)]
        cloud += [(0, 0, .20, 0, False), (0, 0, .8, 0, False)]
        with patch("splatshop.depth._unproject", return_value=(.1, cloud)):
            boxes = contact_boxes([None], body, ground_z=0, clearance=.13)
        self.assertEqual(len(boxes), 2)
        for box in boxes:
            self.assertGreater(abs(box["center"][0]), box["size"][0]/2)
            self.assertGreater(box["center"][2] - box["size"][2]/2, 0)
            self.assertAlmostEqual(box["center"][2] + box["size"][2]/2, .13)

    def test_no_reliable_foreground(self):
        views = [scene(i*math.tau/3, empty=True) for i in range(3)]
        for inputs in (views[:2], [views[0]]*3, views):
            with self.assertRaises(ValueError):
                estimate_box(inputs, ground_z=1.5)
        for view in views:
            view.depth["values"] = [view.camera["radius"]]*(96*54)
        with self.assertRaises(ValueError):
            estimate_box(views, ground_z=1.5)
        views[0].depth["values"][0] = math.nan
        with self.assertRaisesRegex(ValueError, "finite camera"):
            estimate_box(views, ground_z=1.5)


if __name__ == "__main__":
    unittest.main()
