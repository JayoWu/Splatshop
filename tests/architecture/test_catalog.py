"""Run CTest against the specific binary of this build, independent of the default bridge path."""
from copy import deepcopy
import json
import os
from pathlib import Path
import subprocess
import sys
import unittest

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "scripts"))
import splatshop_mcp_bridge as bridge

SELECTOR_ENABLED = None


class Catalog(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        if SELECTOR_ENABLED is None:
            raise unittest.SkipTest("Run mcp_catalog via CTest to select the editor build")

    def test_compiled_registry(self):
        catalog = bridge.Bridge(False).catalog
        bridge.validate_catalog(catalog, selector=SELECTOR_ENABLED)
        tools = {item["name"]: item for item in catalog["tools"]}
        self.assertIn("expectedEditId", tools["history_step"]["inputSchema"]["properties"])
        renderer = tools["render_set"]["inputSchema"]["properties"]["renderer"]
        self.assertCountEqual(renderer["enum"], ["3dgs", "perspective", "sort_free", "inversphere"])
        sphere = tools["render_set"]["inputSchema"]["properties"]["inversphere"]
        self.assertFalse(sphere["additionalProperties"])
        self.assertFalse(sphere["required"])
        fields = sphere["properties"]
        self.assertCountEqual(fields, [
            "center", "radius", "farDistance", "compression", "amount", "glass", "style",
            "floaterFilter", "stretchLimit", "ior", "dispersion", "environment", "autoFit", "selectionOnly",
        ])
        self.assertCountEqual(fields["style"]["enum"], ["natural", "glass", "crystal"])
        self.assertCountEqual(fields["environment"]["enum"], ["studio", "dark"])
        self.assertEqual(fields["autoFit"]["type"], "boolean")
        self.assertEqual(fields["selectionOnly"]["type"], "boolean")
        for name in ("amount", "glass", "floaterFilter", "stretchLimit", "dispersion", "ior"):
            with self.subTest(inversphere=name):
                self.assertEqual(fields[name]["type"], "number")
                bounds = fields[name]["minimum"], fields[name]["maximum"]
                self.assertEqual(bounds, (1, 2) if name == "ior" else (0, 1))
        for name in ("select_rectangle", "select_brush"):
            props = tools[name]["inputSchema"]["properties"]
            self.assertCountEqual(props["intersection"]["enum"], ["center", "border"])
        self.assertIn("minSplatSizePx", tools["select_brush"]["inputSchema"]["properties"])

        stale = deepcopy(catalog)
        stale["tools"] = [t for t in stale["tools"] if t["name"] != "selection_all"]
        with self.assertRaisesRegex(RuntimeError, "selection_all"):
            bridge.validate_catalog(stale)
        stale = deepcopy(catalog)
        stale["tools"][0]["annotations"]["readOnlyHint"] = not stale["tools"][0]["annotations"]["readOnlyHint"]
        with self.assertRaisesRegex(RuntimeError, "permissions"):
            bridge.validate_catalog(stale)

    def test_stdio(self):
        catalog = bridge.Bridge(False).catalog
        methods = ("initialize", "tools/list", "resources/list")
        messages = [{"jsonrpc": "2.0", "id": i, "method": method, "params": {}}
                    for i, method in enumerate(methods)]
        messages[0]["params"] = {"protocolVersion": catalog["versions"][0]}
        output = subprocess.check_output(
            [sys.executable, "-B", bridge.__file__, "--no-launch"], cwd=ROOT,
            input="".join(json.dumps(r) + "\n" for r in messages), text=True, encoding="utf8", timeout=20)
        replies = [json.loads(line) for line in output.splitlines()]
        self.assertEqual([r["id"] for r in replies], [0, 1, 2])
        self.assertEqual(replies[0]["result"], catalog["initialize"])
        bridge.compare_catalogs(catalog, {**replies[1]["result"], **replies[2]["result"]})


if __name__ == "__main__":
    exe, selector = sys.argv[1:]
    os.environ["SPLATSHOP_EXECUTABLE"] = str(Path(exe).resolve(strict=True))
    SELECTOR_ENABLED = selector.upper() in {"TRUE", "ON", "YES", "1"}
    unittest.main(argv=sys.argv[:1])
