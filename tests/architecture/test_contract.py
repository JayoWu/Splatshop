"""Offline checks for the native API, MCP, SDK, and Assistant. No build or GPU needed."""
import json
from pathlib import Path
import re
import sys
import unittest
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[2]
sys.path[:0] = [str(ROOT / p) for p in ("scripts", "scripts/ai_assistant", "python")]
import lab_commands
import splatshop_mcp_bridge as bridge
from splatshop import Editor, PipeTransport
from tool_router import FIND, GROUPS, ToolRouter, hints

CONTRACT = bridge.CONTRACT
NAMES = CONTRACT["readOnly"] + CONTRACT["writes"] + CONTRACT["destructive"]


def definitions(names):
    return [{"name": n, "description": n, "inputSchema": {"type": "object"}} for n in names]


class Contract(unittest.TestCase):
    def test_registration(self):
        sources = "\n".join(p.read_text(encoding="utf8") for p in (ROOT / "src/editor").rglob("*.cpp"))
        self.assertCountEqual(re.findall(r'\.tool\(\s*"([^"]+)"', sources), NAMES)
        self.assertCountEqual(re.findall(r'\.resource\(\s*"([^"]+)"', sources), CONTRACT["resources"])
        self.assertEqual(len(set(NAMES)), len(NAMES))
        self.assertEqual(len(NAMES), 70)
        self.assertEqual(len(CONTRACT["resources"]), 5)
        for key in ("transactions", "jobs"):
            self.assertFalse(set(CONTRACT[key]) - set(NAMES))
        self.assertFalse(set(CONTRACT["transactions"]) & set(CONTRACT["jobs"]))

    def test_no_transport_in_editor(self):
        for path in (ROOT / "src/editor").rglob("*"):
            if path.suffix in (".cpp", ".h", ".cu", ".cuh"):
                self.assertNotRegex(path.read_text(encoding="utf8"),
                                    r'(?m)^\s*#\s*include\s*[<"](?:\.\./)*(?:mcp/|ai_assistant/|httplib\.h)',
                                    str(path))
        protocol = (ROOT / "src/mcp/Protocol.cpp").read_text(encoding="utf8")
        self.assertNotRegex(protocol, r"\.(?:tool|resource)\s*\(")

    def test_router_and_sdk(self):
        self.assertEqual({"editor_state", *(n for group in GROUPS.values() for n in group.split())}, set(NAMES))
        for available in (set(NAMES), set(NAMES) - bridge.SELECTOR):
            router = ToolRouter(available, definitions)
            router.prepare([{"role": "user", "content": "?"}], "auto")
            self.assertNotIn("other", router.groups)
            for group in router.groups:
                router.call(FIND, {"group": group}, self.fail)
            self.assertEqual(router.discovered | router.direct, available)
            sdk = Editor(transport=PipeTransport(self.fail, lambda: definitions(sorted(available))))
            self.assertEqual({x["name"] for x in sdk.tools()}, available)
        for name in NAMES:
            router = ToolRouter(NAMES, definitions)
            router.prepare([{"role": "user", "content": "使用" + name}], "auto")
            self.assertIn(name, router.direct)
        self.assertIn("preview_3dgs", list(hints("运行 preview_3dgs")))
        self.assertIn("experiment_snapshot", list(hints("获取实验快照")))

    def test_private_tools(self):
        self.assertNotIn("lab_experiment", NAMES)
        self.assertTrue(set(lab_commands.OPS) <= set(NAMES))
        self.assertTrue({"compute", "asset", "capabilities", "providers"} <= set(lab_commands.ACTIONS))
        self.assertTrue(lab_commands.requested("列出数据集的计算后端"))
        with self.assertRaises(ValueError):
            lab_commands.assistant_action(None, "register_asset", {"path": "private"})
        with patch.dict("os.environ", {}, clear=True):
            self.assertFalse(lab_commands.available(NAMES))

    def test_bridge_stops_before_first_write_and_caches_match(self):
        # Use a fake server. A missing operation or changed permission must
        # prevent the very first forwarded edit, even if the count is correct.
        client = bridge.Bridge.__new__(bridge.Bridge)
        client.initialized, client.attached, client.port = True, False, 45678
        client.exe = "test-editor"
        client.catalog = {"tools": [{"name": "example", "annotations": {"readOnlyHint": False}}],
                          "resources": []}
        change = {"jsonrpc": "2.0", "method": "tools/call", "id": 1,
                  "params": {"name": "example", "arguments": {}}}
        calls = []

        def transport(port, req):
            calls.append(req["method"])
            key = req["method"].split("/")[0]
            return {"result": {key: client.catalog[key]}}

        with patch.object(bridge.socket, "create_connection"), patch.object(bridge, "transport") as rpc:
            rpc.return_value = {"result": {"tools": [{"name": "example", "annotations": {"readOnlyHint": True}}],
                                           "resources": []}}
            with self.assertRaisesRegex(RuntimeError, "definition differs"):
                client.handle(change)
            self.assertFalse(client.attached)
            self.assertNotIn("tools/call", [a.args[1]["method"] for a in rpc.call_args_list])
            rpc.side_effect = transport
            client.handle(change)
            client.handle(change)
            self.assertEqual(calls, ["tools/list", "resources/list", "tools/call", "tools/call"])


if __name__ == "__main__":
    unittest.main()
