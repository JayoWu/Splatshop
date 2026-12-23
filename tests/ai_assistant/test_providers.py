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
from worker import Session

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
        session = Session(TOOLS)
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


if __name__ == "__main__":
    unittest.main()
