"""No network, user account, editor, or API key required."""
import json
import os
from pathlib import Path
import sys
import unittest
from unittest.mock import MagicMock, patch

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "scripts/ai_assistant"))
from codex_client import Codex
from providers import ApiProvider, ProviderError, endpoint
from worker import Session, chat
from tool_router import ToolRouter, FIND, CALL, GROUPS, MAX_DIRECT

TOOLS = [{"name": "editor_state", "description": "Read scene", "inputSchema": {"type": "object"}}]


class ProviderTests(unittest.TestCase):
    def test_endpoint(self):
        for url in ("http://example.org", "https://user:pass@example.org", "https://example.org/?key=x",
                    "https://localhost:xyz", "https://localhost/#x", "http://127.0.0.1.example.org"):
            with self.subTest(url=url), self.assertRaises(ProviderError):
                endpoint(url)
        self.assertEqual(endpoint("http://[::1]:8899/v1/chat/completions/"), ("http", "::1", 8899, "/v1"))
        self.assertEqual(endpoint("https://gateway.example/v2/responses")[3], "/v2")

    @patch.dict(os.environ, {"OPENAI_API_KEY": "official-only"})
    def test_no_fallback_for_custom(self):
        req = {"provider": "custom", "base": "https://example.org/v1", "protocol": "responses"}
        with ApiProvider(req, None) as client:
            self.assertEqual(client.key, "")
            self.assertTrue(client.responses)
        with ApiProvider(dict(req, provider="openai"), None) as client:
            self.assertEqual(client.url[1], "api.openai.com")
            self.assertEqual(client.key, "official-only")

    @patch.dict(os.environ, {"OPENAI_API_KEY": ""})
    def test_missing_key(self):
        with self.assertRaises(ProviderError):
            ApiProvider({"provider": "openai"}, None)

    @patch("http.client.HTTPSConnection")
    def test_openai_responses(self, https):
        conn = https.return_value
        result = conn.getresponse.return_value
        result.status = 200
        result.read.side_effect = [
            json.dumps({"output": [{"type": "function_call", "name": "editor_state", "arguments": "{}",
                                    "call_id": "call1"}]}).encode(),
            json.dumps({"output": [{"type": "message", "content": [
                {"type": "output_text", "text": "成功"}]}]}).encode()]
        tool = MagicMock(return_value={"content": [{"type": "text", "text": "ok"},
                      {"type": "image", "data": "YWJj", "mimeType": "image/jpeg"}]})
        with ApiProvider({"provider": "openai", "key": "fixture", "model": "test"}, None) as client:
            answer = client.chat("test", [{"role": "user", "content": "测试"}], TOOLS, tool)
        self.assertEqual(answer, "成功")
        tool.assert_called_once_with("editor_state", {})
        method, path, body, headers = conn.request.call_args.args
        self.assertEqual((method, path), ("POST", "/v1/responses"))
        self.assertEqual(headers["Authorization"], "Bearer fixture")
        data = json.loads(body)
        self.assertFalse(data["store"])
        self.assertFalse(data["tools"][0]["strict"])
        self.assertEqual(data["input"][-1]["call_id"], "call1")
        self.assertEqual(data["input"][-1]["output"][1]["image_url"], "data:image/jpeg;base64,YWJj")

    @patch("http.client.HTTPSConnection")
    def test_redirects_and_errors(self, https):
        conn = https.return_value
        conn.getresponse.return_value.status = 307
        with ApiProvider({"provider": "openai", "key": "do-not-print"}, None) as client:
            with self.assertRaises(ProviderError) as error:
                client.connect(False)
            self.assertNotIn("do-not-print", str(error.exception))
            conn.request.assert_called_once()

    def test_unknown_or_invalid_calls(self):
        session = Session(["editor_state"])
        for name, args in [("run_shell", {}), ("editor_state", []), ("editor_state", None)]:
            with self.assertRaises(ProviderError):
                session.call(name, args)

    def test_codex_requires_isolation(self):
        client = Codex({}, None)
        client.signed_in = lambda: True
        client.rpc = MagicMock(return_value={"thread": {"id": "test"}})
        with self.assertRaisesRegex(ProviderError, "isolation"):
            client.chat("test", [{"role": "user", "content": "hi"}], TOOLS, None)
        client.rpc.assert_called_once()
        name, args = client.rpc.call_args.args
        self.assertEqual(name, "thread/start")
        self.assertTrue(args["isolatedDynamicTools"] and args["ephemeral"])
        self.assertEqual(args["environments"], [])

    @patch("webbrowser.open")
    def test_explicit_login_only(self, browser):
        client = Codex({}, MagicMock())
        client.signed_in = MagicMock(side_effect=[False, False, True])
        client.rpc = MagicMock(side_effect=[{"authUrl": "https://auth.openai.com/test"},
                                             {"data": [{"id": "fixture"}]}])
        client.receive = MagicMock(return_value={"method": "account/login/completed", "params": {"success": True}})
        with self.assertRaises(ProviderError):
            client.connect(False)
        browser.assert_not_called()
        self.assertEqual(client.connect(True)[0], ["fixture"])
        browser.assert_called_once_with("https://auth.openai.com/test")


class RouterTests(unittest.TestCase):
    def setUp(self):
        names = {"editor_state", "future_action"}
        for group in GROUPS.values():
            names.update(group.split())
        self.catalog = {name: dict(TOOLS[0], name=name) for name in names}
        self.describe = MagicMock(side_effect=lambda requested: [self.catalog[n] for n in requested])

    def route(self, query, mode="auto", previous=None):
        messages = [{"role": "user", "content": q} for q in [previous, query] if q]
        router = ToolRouter(self.catalog, self.describe)
        tools = router.prepare(messages, mode)
        return router, {tool["name"] for tool in tools}

    def test_local_intent_and_followups(self):
        for query, expected in [
                ("把相机对准选中的图层，然后关闭网格和坐标轴", {"camera_set", "render_set"}),
                ("把 TSOG 暂停在 1.2 秒", {"tsog_playback"}),
                ("Frame the selected layer with the camera.", {"camera_set"}),
                ("给我看深度图", {"depth_capture"}),
                ("调整 Mesh Proxy 包围盒", {"mesh_proxy_boxes", "mesh_proxy_state"}),
                ("请用 render_core_tail", {"render_core_tail"})]:
            with self.subTest(query=query):
                router, names = self.route(query)
                self.assertTrue(expected | {"editor_state", FIND, CALL} <= names)
                self.assertLessEqual(len(router.direct), MAX_DIRECT)
                self.assertNotIn("layer_delete", names)
        self.assertIn("tsog_playback", self.route("再往后两秒", previous="播放 TSOG")[1])
        self.assertNotIn("tsog_playback", self.route("相机拉近", previous="播放 TSOG")[1])
        self.assertEqual(self.route("你好")[1], {"editor_state", FIND, CALL})
        self.assertLessEqual(len(self.route(" ".join(self.catalog))[1]), MAX_DIRECT + 2)

    def test_group_lookup_is_lazy_cached_and_cannot_execute(self):
        router, names = self.route("inspect the scene")
        self.describe.assert_called_once_with(["editor_state"])
        execute = MagicMock()
        for _ in range(2):
            result = router.call(FIND, {"group": "render"}, execute)
            rendered = json.loads(result["content"][0]["text"])
            self.assertTrue(any(t["name"] == "render_set" and t["inputSchema"] for t in rendered))
        self.assertEqual(self.describe.call_count, 2)
        for target in ["layer_delete", "run_shell", CALL, FIND]:
            with self.assertRaises(ProviderError):
                router.call(CALL, {"name": target, "arguments": {}}, execute)
        with self.assertRaises(ProviderError):
            router.call("layer_delete", {}, execute)
        execute.assert_not_called()
        router.call(CALL, {"name": "render_set", "arguments": {"grid": False}}, execute)
        execute.assert_called_once_with("render_set", {"grid": False})
        self.assertEqual(set.union(router.direct, *map(set, router.groups.values())), set(self.catalog))
        self.assertIn("future_action", router.groups["other"])

    def test_chat_only_and_all(self):
        router, names = self.route("delete layer", "chat")
        self.assertFalse(names)
        self.describe.assert_not_called()
        for name in ["editor_state", FIND, CALL]:
            with self.assertRaises(ProviderError):
                router.call(name, {}, self.fail)
        self.assertEqual(self.route("hi", "all")[1], set(self.catalog))

    @patch("worker.emit")
    def test_chat_only_omits_api_tools(self, _emit):
        for protocol in ("chat", "responses"):
            req = {"provider": "custom", "protocol": protocol, "model": "test", "base": "http://localhost/v1",
                   "toolMode": "chat", "messages": [{"role": "user", "content": "hi"}], "toolNames": []}
            with ApiProvider(req, None) as client:
                client.request = MagicMock(return_value={
                    "choices": [{"message": {"content": "ok"}}],
                    "output": [{"type": "message", "content": [{"type": "output_text", "text": "ok"}]}]})
                self.assertEqual(chat(client, req), "ok")
                self.assertNotIn("tools", client.request.call_args.args[1])

    @patch("worker.emit")
    @patch("worker.describe")
    def test_codex_thread_gets_only_direct_tools_and_helpers(self, fetch, _emit):
        fetch.side_effect = self.describe
        client = Codex({}, MagicMock())
        client.signed_in = lambda: True
        client.rpc = MagicMock(side_effect=[{"thread": {"id": "t"}, "isolatedDynamicTools": True}, {}])
        client.receive = MagicMock(side_effect=[
            {"method": "item/completed", "params": {"item": {"type": "agentMessage", "text": "ok"}}},
            {"method": "turn/completed", "params": {"turn": {"status": "completed"}}}])
        self.assertEqual(chat(client, {"messages": [{"role": "user", "content": "暂停 TSOG"}],
                                       "toolNames": list(self.catalog)}), "ok")
        tools = client.rpc.call_args_list[0].args[1]["dynamicTools"]
        self.assertEqual({t["name"] for t in tools}, {"editor_state", "tsog_playback", FIND, CALL})


if __name__ == "__main__":
    unittest.main()
