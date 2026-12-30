"""No network, user account, editor, or API key required."""
import json
import os
from pathlib import Path
import sys
import unittest
from unittest.mock import MagicMock, patch

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "scripts/ai_assistant"))
from codex_client import Codex
from providers import ApiProvider, ProviderError, endpoint, MAX_TOOL_CALLS
from worker import Session, chat
from tool_router import ToolRouter, FIND, CALL, GROUPS, MAX_DIRECT
from visual_selection import REVIEW, VisualSelection, object_task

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

    def test_visual_rounds_allow_a_final_answer_after_refinement(self):
        specs = [dict(TOOLS[0], name=n) for n in ("selector_preview", "selector_state")]
        for protocol in ("chat", "responses"):
            with self.subTest(protocol=protocol), ApiProvider({
                    "provider": "custom", "model": "test", "base": "http://localhost/v1",
                    "protocol": protocol}, None) as client:
                fn = {"name": "selector_state", "arguments": "{}"}
                step = {"output": [dict(fn, type="function_call", call_id="poll")],
                        "choices": [{"message": {"tool_calls": [{"function": fn, "id": "poll"}]}}]}
                done = {"output": [{"type": "message", "content": [{"type": "output_text", "text": "ok"}]}],
                        "choices": [{"message": {"content": "ok"}}]}
                client.request = MagicMock(side_effect=[step] * MAX_TOOL_CALLS + [done])
                call = MagicMock(return_value={"content": [{"type": "text", "text": "ready"}]})
                self.assertEqual(client.chat("test", [], specs, call), "ok")
                self.assertEqual(call.call_count, MAX_TOOL_CALLS)
        session = Session(["selector_state"])
        session.count = MAX_TOOL_CALLS
        with self.assertRaisesRegex(ProviderError, "Tool limit"):
            session.call("selector_state", {})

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
                ("把这个场景放进微缩水晶球", {"render_set", "camera_set", "viewport_capture"}),
                ("给已选的卡车自动拟合球，打开 Crystal 模式", {"render_set", "camera_set", "viewport_capture"}),
                ("把折射率调低，再加一点色散", {"render_set", "viewport_capture"}),
                ("打开 selectionOnly", {"render_set", "viewport_capture"}),
                ("Tune the floater filter and stretch limit", {"render_set", "viewport_capture"}),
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
        self.assertIn("transaction_finish", self.route("回滚临时事务")[1])
        self.assertIn("tsog_playback", self.route("再往后两秒", previous="播放 TSOG")[1])
        self.assertNotIn("tsog_playback", self.route("相机拉近", previous="播放 TSOG")[1])
        self.assertEqual(self.route("你好")[1], {"editor_state", FIND, CALL})
        self.assertLessEqual(len(self.route(" ".join(self.catalog))[1]), MAX_DIRECT + 2)

    def test_sphere_preview_and_selection(self):
        for prompt in ("Inversphere", "Switch to a crystal sphere", "Preview sphere inversion"):
            names = self.route(prompt)[1]
            self.assertIn("render_set", names)
            self.assertNotIn("select_sphere", names)
        self.assertIn("select_sphere", self.route("Use a sphere selection")[1])

    def test_grounded_object_routes(self):
        vision = {"editor_state", "viewport_capture", "selector_state", "selector_preview",
                  "selector_finish", "selection_state"}
        for text in ("选中这个车，把周围环境删掉", "只保留画面里的卡车", "仅保留车辆", "移除背景", "把背景去掉",
                     "Select the truck and remove everything else.", "Isolate this chair"):
            with self.subTest(text=text):
                self.assertEqual(self.route(text)[0].direct, vision | {"selection_keep", "selection_inspect"})
                self.assertEqual(self.route(text, "chat")[1], set())
        for text in ("选中这辆车", "Select the blue truck", "Preview a selection of the main visible object"):
            self.assertTrue(vision <= self.route(text)[0].direct)
            self.assertNotIn("selection_keep", self.route(text)[1])
        for text in ("选中卡车，只预览，先不要删除背景", "Select the car. Preview only."):
            self.assertEqual(self.route(text)[0].direct, vision - {"selector_finish"})
        for text in ("把相机对准选中的图层", "删除背景图层", "清空选区", "remove the background layer"):
            self.assertIsNone(object_task(text))
            self.assertNotIn("viewport_capture", self.route(text)[1])
        self.assertIn("viewport_capture", self.route("场景里有什么？")[1])
        self.assertIn("selection_inspect", self.route("查看选区投影")[1])
        self.assertNotIn("selection_transform", self.route("remove layer 3")[1])
        for name in GROUPS["gaussian_selector"].split():
            del self.catalog[name]
        names = self.route("选中这个车，把周围环境删掉")[1]
        self.assertIn("viewport_capture", names)
        self.assertFalse(names & {"selector_preview", "selection_delete", "layer_delete"})

    @patch("worker.emit")
    def test_review_disclosure_and_modes(self, _emit):
        client = MagicMock()
        for prompt, mode, supported, expected in [
                ("只保留车辆", "auto", True, True), ("只保留车辆", "all", True, True),
                ("只保留车辆", "chat", True, False), ("只保留车辆", "auto", False, False),
                ("选中车", "all", True, False), ("选中车，只预览", "auto", True, False)]:
            with self.subTest(prompt=prompt, mode=mode, supported=supported):
                req = {"toolMode": mode, "tools": list(self.catalog.values()), "cameraReview": supported,
                       "messages": [{"role": "user", "content": prompt}]}
                chat(client, req)
                tools = {t["name"]: t for t in client.chat.call_args.args[2]}
                self.assertEqual(REVIEW in tools, expected)
                if expected:
                    required = tools["selection_keep"]["inputSchema"]["required"]
                    self.assertTrue({"expectedSignature", "reviewToken"} <= set(required))
        self.assertNotIn("required", self.catalog["selection_keep"]["inputSchema"])
        router, _ = self.route("只保留车辆")
        router.add_review([])
        self.assertIn("camera_set", router.cache)
        del self.catalog["camera_set"]
        router, _ = self.route("只保留车辆")
        router.add_review([])
        self.assertFalse(router.review)

    def test_workflow_payloads_require_loaded_schemas(self):
        router, names = self.route("批量编辑，查看任务进度")
        self.assertTrue({"editor_transaction", "job_list", "job_state"} <= names)
        run = MagicMock(return_value={"isError": False})
        batch = {"commands": [{"name": "layer_rename", "arguments": {"id": 4, "name": "Truck"}}]}
        self.assertTrue(router.call("editor_transaction", batch, run)["isError"])
        router.call(FIND, {"group": "workflows"}, run)
        job = {"name": "job_start", "arguments": {"name": "selector_preview", "arguments": {}}}
        self.assertTrue(router.call(CALL, job, run)["isError"])
        run.assert_not_called()
        router.call(FIND, {"group": "layers"}, run)
        self.assertFalse(router.call("editor_transaction", batch, run)["isError"])
        run.assert_called_once_with("editor_transaction", batch)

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
        client.rpc = MagicMock(side_effect=[{"thread": {"id": "t"}, "isolatedDynamicTools": True},
                                            {"turn": {"id": "u"}}])
        client.receive = MagicMock(side_effect=[
            {"method": "item/completed", "params": {"threadId": "t", "turnId": "u",
                                                     "item": {"type": "agentMessage", "text": "ok"}}},
            {"method": "turn/completed", "params": {"threadId": "t", "turn": {"id": "u", "status": "completed"}}}])
        self.assertEqual(chat(client, {"messages": [{"role": "user", "content": "暂停 TSOG"}],
                                       "toolNames": list(self.catalog)}), "ok")
        tools = client.rpc.call_args_list[0].args[1]["dynamicTools"]
        self.assertEqual({t["name"] for t in tools}, {"editor_state", "tsog_playback", FIND, CALL})



class VisualSelectionTests(unittest.TestCase):
    def setUp(self):
        self.execute = MagicMock()
        self.call = VisualSelection(self.execute, "isolate")
        self.ready = dict(ready=True, request=17, id=5, previewSelected=20)
        self.keep = dict(id=5, expectedSelected=20, expectedLive=150)

    def send(self, name, args=None, data=None, image=False):
        content = [{"type": "text", "text": json.dumps(data or {})}]
        if image:
            content.append({"type": "image", "mimeType": "image/jpeg", "data": "YWJj"})
        self.execute.return_value = {"content": content}
        self.assertEqual(self.call(name, args or {}), self.execute.return_value)

    def blocked(self, name, **args):
        count = self.execute.call_count
        self.assertTrue(self.call(name, args)["isError"])
        self.assertEqual(count, self.execute.call_count)

    def test_require_approved_image_and_fresh_preview(self):
        self.send("viewport_capture")  # A text-only result cannot ground seeds.
        self.blocked("selector_preview")
        self.send("viewport_capture", image=True)
        self.send("selector_preview")
        self.send("selector_state", data=self.ready)
        self.blocked("selector_finish", action="replace")
        self.send("viewport_capture", image=True)
        self.blocked("selector_finish", action="replace", expectedRequest=3)
        self.send("selector_preview")
        self.blocked("selector_finish", action="replace")
        self.send("selector_state", data=dict(self.ready, previewSelected=0))
        self.send("viewport_capture", image=True)
        self.blocked("selector_finish", action="replace")
        self.send("selector_finish", {"action": "cancel"})

    def apply_foreground(self):
        self.send("viewport_capture", image=True)
        self.send("selector_preview")
        self.send("selector_state", data=self.ready)
        self.send("viewport_capture", image=True)
        self.send("selector_finish", {"action": "replace"}, {"applied": True})
        self.execute.assert_called_with("selector_finish", {"action": "replace", "expectedRequest": 17})

    def test_counts_alone_never_authorize_removal(self):
        self.apply_foreground()
        self.blocked("selection_keep", **self.keep)
        self.send("selection_state", {"id": 5}, {"selected": 23, "live": 150})
        self.blocked("selection_keep", **self.keep)
        self.send("selection_state", {"id": 5}, {"selected": 20, "live": 150})
        self.blocked("selection_keep", **dict(self.keep, id=6))
        self.blocked("selection_keep", **dict(self.keep, expectedLive=145))
        self.blocked("selection_keep", **self.keep)
        self.blocked(REVIEW, id=5)

    def fake_editor(self, name, args, **flags):
        camera = dict(target=[0, 0, 0], radius=4, pitch=0, fovY=47, yaw=self.yaw)
        if name == "editor_state":
            item = dict(id=5, kind="3dgs", selected=True, visible=True, locked=False)
            state = dict(camera=camera, scene={"layers": [item]})
        elif name == "selection_inspect":
            self.assertEqual(args, {"id": 5})
            state = dict(camera=camera, id=5, selected=20, live=150, signature=self.signature,
                         projected=0 if self.fault == "empty" and self.yaw else 19,
                         coverage=.18, rect=[.1, .4, .7, .8])
        elif name == "camera_set":
            if flags.get("restoreCamera"):
                self.assertEqual(args, {})
                self.yaw = 0 if self.fault != "restore" else self.yaw
            else:
                self.assertEqual(flags, {"temporaryCamera": True})
                self.assertEqual(set(args), {"yaw"})
                self.yaw = args["yaw"] if self.fault != "stationary" else 0
            state = dict(camera, yaw=self.yaw)
        elif name == "viewport_capture":
            self.assertEqual(args, {"maxSide": 1000})
            if self.yaw:
                if isinstance(self.fault, Exception):
                    raise self.fault
                if self.fault == "missing":
                    return {"content": []}
                if self.fault == "error":
                    return {"isError": True, "content": []}
                if self.fault == "stale":
                    self.signature = "mask-b"
            data = "eHl6" if self.yaw and self.fault != "duplicate" else "YWJj"
            return {"content": [{"type": "image", "mimeType": "image/jpeg", "data": data}]}
        else:
            self.fail("Unapproved operation " + name)
        return {"content": [{"type": "text", "text": json.dumps(state)}]}

    def prepare_review(self, fault=None):
        self.yaw, self.fault, self.signature = 0, fault, "mask-a"
        self.editor = MagicMock(side_effect=self.fake_editor)
        self.call = VisualSelection(self.execute, "isolate", self.editor)
        self.apply_foreground()

    def review(self):
        result = self.call(REVIEW, {"id": 5})
        self.assertFalse(result.get("isError"), result)
        text, first, second = result["content"]
        self.assertEqual([first["data"], second["data"]], ["YWJj", "eHl6"])
        report = json.loads(text["text"])
        self.assertAlmostEqual(report["views"][1]["yaw"], 2.0943951)
        self.assertEqual(self.yaw, 0)
        return report["keep"]

    def test_review_restores_camera_then_verifies_single_use_keep(self):
        self.prepare_review()
        self.blocked(REVIEW, id=6)
        self.blocked(REVIEW, id=5, yaw=2)
        keep = self.review()
        native = dict(self.keep, expectedSignature="mask-a")
        self.blocked("selection_keep", **native)
        self.blocked("selection_keep", **dict(keep, reviewToken="guessed"))
        self.blocked("selection_keep", **dict(keep, expectedLive=149))
        self.blocked("selection_keep", **dict(keep, id=6))
        self.send("selection_keep", keep)
        self.execute.assert_called_with("selection_keep", native)
        self.blocked("selection_keep", **keep)

    def test_stale_mask_before_or_after_review_blocks_keep(self):
        self.prepare_review()
        self.signature = "mask-b"
        self.blocked(REVIEW, id=5)
        self.prepare_review()
        keep = self.review()
        self.signature = "mask-b"
        self.blocked("selection_keep", **keep)
        self.prepare_review()
        keep = self.review()
        self.yaw = .2
        self.blocked("selection_keep", **keep)

    def test_incomplete_review_cannot_keep(self):
        for fault in ("duplicate", "missing", "error", "stale", "empty", "stationary", "restore",
                      ProviderError("Request declined"), TimeoutError()):
            with self.subTest(fault=fault):
                self.prepare_review(fault)
                if isinstance(fault, Exception):
                    with self.assertRaises(type(fault)):
                        self.call(REVIEW, {"id": 5})
                else:
                    self.blocked(REVIEW, id=5)
                self.editor.assert_any_call("camera_set", {}, restoreCamera=True)
                if fault != "restore":
                    self.assertEqual(self.yaw, 0)
                self.blocked("selection_keep", **dict(self.keep, expectedSignature="mask-a"))

    def test_indirect_keep_requires_the_same_review(self):
        self.prepare_review()
        router = ToolRouter(["selection_keep"], None)
        router.groups = {"edit_selection": ["selection_keep"]}
        router.discovered.add("selection_keep")
        call = {"name": "selection_keep", "arguments": self.keep}
        self.assertTrue(router.call(CALL, call, self.call)["isError"])
        call["arguments"] = self.review()
        self.execute.return_value = {"content": []}
        self.assertEqual(router.call(CALL, call, self.call), {"content": []})
        self.execute.assert_called_with("selection_keep", dict(self.keep, expectedSignature="mask-a"))

    def test_discovery_cannot_bypass_background_guard(self):
        self.blocked("editor_transaction", commands=[{"name": "selection_keep", "arguments": self.keep}])
        self.assertTrue(self.call("job_start", {"name":"selector_preview","arguments":{}})["isError"])
        for name in ("selection_delete", "selection_invert", "layer_delete", "transaction_finish"):
            router = ToolRouter([name], None)
            router.groups = {"other": [name]}
            router.discovered.add(name)
            result = router.call(CALL, {"name": name, "arguments": {"id": 5}}, self.call)
            self.assertTrue(result["isError"])
        self.execute.assert_not_called()

    @patch("worker.emit")
    def test_worker_enforces_preview_even_with_all_tools(self, emit):
        client = MagicMock()
        def simulate(instructions, messages, tools, call):
            self.assertIn("GREEN mask", instructions)
            self.assertTrue(call("selector_finish", {"action": "replace"})["isError"])
            self.assertTrue(call("selection_keep", self.keep)["isError"])
            return "preview only"
        client.chat.side_effect = simulate
        request = {"toolMode": "all", "messages": [{"role": "user", "content": "选中车，只预览"}],
                   "tools": [dict(TOOLS[0], name=n) for n in ("selector_finish", "selection_keep")]}
        self.assertEqual(chat(client, request), "preview only")
        self.assertEqual([c.args[0] for c in emit.call_args_list], ["progress"])


class StreamingTests(unittest.TestCase):
    @staticmethod
    def response(events):
        import io
        data = b": heartbeat\r\n\r\n" + b"".join(
            b"data: " + json.dumps(event, ensure_ascii=False).encode() + b"\r\n\r\n" for event in events)
        response = io.BytesIO(data + b"data: [DONE]\r\n\r\n")
        response.status = 200
        response.will_close = False
        response.isclosed = lambda: False
        response.getheader = lambda *_: "text/event-stream; charset=utf-8"
        return response

    @patch("http.client.HTTPSConnection")
    def test_responses_stream_and_complete_tool_arguments(self, https):
        conn = https.return_value
        item = {"type": "function_call", "call_id": "one", "name": "editor_state", "arguments": "{}"}
        conn.getresponse.side_effect = [
            self.response([{"type": "response.function_call_arguments.delta", "delta": "{"},
                           {"type": "response.output_item.done", "output_index": 0, "item": item},
                           {"type": "response.completed", "response": {"status": "completed"}}]),
            self.response([{"type": "response.output_text.delta", "delta": x} for x in ("模型", "已加载")] +
                          [{"type": "response.completed", "response": {"status": "completed", "output": [
                              {"type": "message", "content": [{"type": "output_text", "text": "模型已加载"}]}]}}])]
        call = MagicMock(return_value={"content": [{"type": "text", "text": "ok"}]})
        emit = MagicMock()
        with ApiProvider({"provider": "openai", "key": "test", "model": "fixture"}, emit) as api:
            self.assertEqual(api.chat("test", [], TOOLS, call), "模型已加载")
        self.assertEqual([c.kwargs["text"] for c in emit.call_args_list], ["模型", "已加载"])
        call.assert_called_once_with("editor_state", {})
        self.assertEqual(https.call_count, 1)
        self.assertTrue(json.loads(conn.request.call_args.args[2])["stream"])

    @patch("http.client.HTTPSConnection")
    def test_no_execution_after_incomplete_response(self, https):
        call = MagicMock()
        for kind in ("error", "response.failed", "response.incomplete", "response.output_text.done"):
            https.return_value.getresponse.return_value = self.response([
                {"type": "response.output_item.done", "output_index": 0,
                 "item": {"type": "function_call", "name": "editor_state", "arguments": "{}"}},
                {"type": kind}])
            with ApiProvider({"provider": "openai", "key": "test", "model": "fixture"}, None) as api:
                with self.assertRaises(ProviderError):
                    api.chat("test", [], TOOLS, call)
        call.assert_not_called()

    @patch("http.client.HTTPSConnection")
    def test_interleaved_chat_arguments(self, https):
        def piece(index, fragment, first=False):
            part = {"index": index, "function": {"arguments": fragment}}
            if first:
                part.update(id=f"call{index}")
                part["function"]["name"] = "read"
            return part

        chunks = [{"choices": [{"delta": {"tool_calls": calls}, "finish_reason": reason}]} for calls, reason in [
            ([piece(1, '{"id":', True), piece(0, '{"id":', True)], None),
            ([piece(0, '1}'), piece(1, '2}')], "tool_calls")]]
        conn = https.return_value
        req = {"provider": "custom", "model": "fixture", "base": "https://fixture.example"}
        conn.getresponse.side_effect = [self.response(chunks), self.response([
            {"choices": [{"delta": {"content": "ok"}, "finish_reason": "stop"}]}])]
        call = MagicMock(return_value={"content": []})
        with ApiProvider(req, None) as api:
            self.assertEqual(api.chat("test", [], TOOLS, call), "ok")
        self.assertEqual([c.args for c in call.call_args_list], [("read", {"id": 1}), ("read", {"id": 2})])
        call.reset_mock()
        conn.getresponse.side_effect = [self.response(chunks[:1])]
        with ApiProvider(req, None) as api, self.assertRaises(ProviderError):
            api.chat("test", [], TOOLS, call)
        call.assert_not_called()

    @patch("http.client.HTTPSConnection")
    def test_explicit_stream_rejection_falls_back_once(self, https):
        conn = https.return_value
        error = MagicMock(status=400)
        error.read.return_value = b'{"error":"stream is not supported"}'
        ok = MagicMock(status=200)
        ok.read.return_value = b'{"choices":[{"message":{"content":"ok"}}]}'
        conn.getresponse.side_effect = [error, ok, ok]
        with ApiProvider({"provider": "custom", "base": "https://fixture.example", "model": "test"}, None) as api:
            for _ in range(2):
                self.assertEqual(api.chat("test", [], [], None), "ok")
        self.assertEqual([json.loads(c.args[2]).get("stream") for c in conn.request.call_args_list],
                         [True, None, None])

    def test_codex_reuse_and_turn_isolation(self):
        emit = MagicMock()
        client = Codex({}, emit)
        client.signed_in = lambda: True
        def thread(name):
            return {"thread": {"id": name, "ephemeral": True}, "isolatedDynamicTools": True}
        client.rpc = MagicMock(side_effect=[thread("a"), {"turn": {"id": "1"}}, {"turn": {"id": "2"}},
                                            {}, thread("b"), {"turn": {"id": "3"}}])
        messages = []
        for tid, turn, tools in [("a", "1", TOOLS), ("a", "2", TOOLS), ("b", "3", [])]:
            def event(method, **fields):
                return {"method": method, "params": dict(threadId=tid, turnId=turn, **fields)}
            client.receive = MagicMock(side_effect=[
                {"method": "item/agentMessage/delta", "params": {"threadId": "old", "delta": "stale"}},
                {"method": "turn/completed", "params": {"threadId": tid, "turn": {"id": "old"}}},
                event("item/agentMessage/delta", itemId="message", delta="Hi"),
                event("item/agentMessage/delta", itemId="message", delta=turn),
                event("item/completed", item={"type": "agentMessage", "text": "Hi"+turn}),
                event("turn/completed", turn={"id": turn, "status": "completed"})])
            messages.append({"role": "user", "content": turn})
            answer = client.chat("test", messages, tools, None)
            self.assertEqual(answer, "Hi"+turn)
            messages.append({"role": "assistant", "content": answer})
        calls = client.rpc.call_args_list
        self.assertEqual([c.args[0] for c in calls], ["thread/start", "turn/start", "turn/start",
                                                       "thread/unsubscribe", "thread/start", "turn/start"])
        self.assertEqual(calls[2].args[1]["input"][0]["text"], "2")
        self.assertIn("Earlier conversation", calls[-1].args[1]["input"][0]["text"])
        self.assertEqual([c.kwargs["text"] for c in emit.call_args_list], ["Hi","1","Hi","2","Hi","3"])
        self.assertEqual([c.kwargs["reset"] for c in emit.call_args_list], [True, False]*3)


if __name__ == "__main__":
    unittest.main()
