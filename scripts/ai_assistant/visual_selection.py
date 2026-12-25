"""Ground object selections in approved images from this turn, including indirect tool calls."""
import json
import math
import re
import secrets


REVIEW = "review_selection_views"


_ISOLATE = re.compile(
    r"(?:删掉|删除|删去|清除|去掉|去除|移除|移去|抠掉|擦掉|移走).{0,12}(?:背景|环境|周围|其他|其它|其余)|去背景"
    r"|(?:背景|环境|周围|其他|其它|其余).{0,12}(?:删掉|删除|去掉|去除|移除|清除|擦掉)"
    r"|(?:只|仅)(?:保留|留下|留)(?!选区|选中|图层)|抠图"
    r"|\b(?:remove|delete|erase|cut out|strip)\b.{0,35}\b(?:background|environment|surroundings|everything else|rest)\b"
    r"|\b(?:isolate|keep only|only keep)\b", re.I)
_SELECT = re.compile(
    r"(?:选中|选出|选取|选择|框出|分割|抠出|抠下|提取)(?!的|了|图层|高斯|选区|工具|模型|模式|相机|服务|颜色|全部|所有|数量).{1,30}"
    r"|\b(?:select|segment|extract|cut out|preview a selection of)\s+(?!(?:the )?(?:layer|selection|gaussians?|tools?|all)\b)\S+", re.I)
_PREVIEW = re.compile(
    r"只(?:做|看|要)?预览|(?:先不|不要|别)(?:应用|提交|删除|删掉|改动)|"
    r"\b(?:preview only|only preview|stop before applying|(?:do not|don't) (?:apply|delete|remove))\b", re.I)


def object_task(text):
    if re.search(r"(?:背景|其他|其它|其余)(?:的)?图层|(?:background|other) layers?\b", text, re.I):
        return None
    isolate = _ISOLATE.search(text)
    if not isolate and not _SELECT.search(text):
        return None
    if _PREVIEW.search(text):
        return "preview"
    return "isolate" if isolate else "select"


SELECTION_GUIDE = """For selection by appearance use the following workflow, one step at a time.
Inspect editor_state. Identify one visible, unlocked, loaded, selected static 3dgs layer.
Request viewport_capture early (the editor asks permission). Inspect the actual image before choosing
coordinates. If images are unavailable, refused, forbidden by the user, or the target is ambiguous,
stop and explain. Never infer an object's silhouette from names, bounds, rectangles or distance probes.
For GaussianSelector use selector_preview with a tight padded ROI, small-radius foreground seeds on
each distinct part/material and background seeds on nearby clutter and occluders INSIDE the ROI.
Start with about 12-24 well-spaced points per class. Never exceed 64 per class. Use a slightly
larger radius for broad areas rather than excessive points. Inspect one result before the next step.
Use [x,y] fractions of the entire image from top left, not a cropped panel. Each preview replaces all
seeds. Poll selector_state until ready, then request a NEW viewport_capture. Inspect the GREEN mask,
not just the seed dots or the scoped count. If it misses substantial parts or leaks into the background,
refine the full seed set or stop at preview and explain. A single view cannot verify occluded surfaces.
For preview-only requests stop there. Otherwise use selector_finish(action=replace) on the reviewed
request. Replace leaves selections outside the ROI unchanged. For selection alone check selection_state(id)
and stop. Only for explicit background removal, call review_selection_views(id) alone after applying.
"""

GUIDE = SELECTION_GUIDE + """It asks for two images and a temporary camera rotation, then restores the original orbit. Inspect BOTH
images in order with their projections. Projected centers can include occluded points. If either view
shows leaks, missing parts, or is ambiguous, refine or stop with the selection intact. A single view,
counts or a signature alone never justify removal. Only after inspecting both views, pass the returned
keep arguments including expectedSignature and reviewToken to selection_keep in a separate step.
If review is unavailable or fails do not remove anything. Never delete a layer or invert to remove surroundings.
Check the result. Do not claim perfect isolation. If required tools are missing, explain the limitation."""


def _data(result):
    for part in result.get("content", []):
        if part["type"] == "text":
            try:
                value = json.loads(part["text"])
                if isinstance(value, dict):
                    return value
            except ValueError:
                pass
    return {}


class ReviewError(Exception):
    """An incomplete review is recoverable. A declined editor action always aborts the turn."""


def _orbit(camera):
    target = camera.get("target")
    if not isinstance(target, list) or len(target) != 3:
        raise ReviewError("Missing orbit target.")
    orbit = {k: camera.get(k) for k in ("radius", "pitch", "fovY", "yaw")}
    if not all(type(v) in (float, int) and math.isfinite(v) for v in (*target, *orbit.values())):
        raise ReviewError("Invalid orbit camera.")
    studio = camera.get("studio", {})
    if studio.get("recording") or studio.get("playing"):
        raise ReviewError("Stop camera playback and recording before review.")
    return dict(orbit, target=target)


class VisualSelection:
    """One turn's evidence. Permission, validation and all mutations remain in the editor."""
    def __init__(self, execute, task, review_call=None, skills=None):
        self.execute = execute
        self.task = task
        self.seen = False
        self.ready = self.reviewed = self.applied = self.proof = None
        self.review_call = review_call
        self.skills = skills
        self.attempts = 0

    def _native(self, name, args, **flags):
        result = self.review_call(name, args, **flags)
        if result.get("isError"):
            raise ReviewError(f"{name} failed. Leave the foreground intact and inspect the editor.")
        return result

    def _scene(self, layer):
        state = _data(self._native("editor_state", {}))
        if not any(item.get("id") == layer and item.get("kind") == "3dgs" and item.get("selected")
                   and item.get("visible") and not item.get("locked") and not item.get("loading")
                   for item in state.get("scene", {}).get("layers", [])):
            raise ReviewError("Select the same visible, unlocked, loaded 3DGS layer.")
        return _orbit(state.get("camera", {}))

    def _inspect(self, layer):
        state = _data(self._native("selection_inspect", {"id": layer}))
        selected, live = state.get("selected"), state.get("live")
        signature = state.get("signature")
        if (state.get("id") != layer or type(selected) != int or type(live) != int
                or not 0 < selected < live or not isinstance(signature, str) or not signature):
            raise ReviewError("No verifiable foreground on the requested layer.")
        identity = dict(id=layer, expectedSelected=selected, expectedLive=live, expectedSignature=signature)
        return identity, state

    def _check(self, orbit):
        identity, state = self._inspect(self.applied["id"])
        if identity != self.applied or _orbit(state.get("camera", {})) != orbit:
            raise ReviewError("Selection or view changed. Review the foreground again before removing anything.")
        return state

    def _capture(self, orbit):
        state = self._check(orbit)
        rect, coverage = state.get("rect"), state.get("coverage")
        if (type(state.get("projected")) != int or state["projected"] <= 0
                or type(coverage) not in (float, int) or not 0 < coverage <= 1
                or not isinstance(rect, list) or len(rect) != 4):
            raise ReviewError("The selected foreground is not visible in this view.")
        result = self._native("viewport_capture", {"maxSide": 1000})
        images = [p for p in result.get("content", []) if p.get("type") == "image"
                  and p.get("mimeType") == "image/jpeg" and p.get("data")]
        if len(images) != 1:
            raise ReviewError("Viewport capture did not return an image.")
        # A person can change the scene while the image approval dialog is open.
        self._check(orbit)
        return dict(yaw=orbit["yaw"], pitch=orbit["pitch"], projected=state["projected"],
                    coverage=coverage, rect=rect), images[0]

    def _review(self, args):
        self.proof = None
        if not self.applied or args != {"id": self.applied["id"]} or self.attempts >= 2:
            raise ReviewError("Apply a matching reviewed preview first. At most two reviews per turn.")
        self.attempts += 1
        origin = self._scene(args["id"])
        if self.skills:
            self._check(origin)
            try:
                result = self.skills.preview("current", args, applied=self.applied)
            except (ValueError, RuntimeError) as exc:
                raise ReviewError(str(exc)) from exc
            if not result.get("isError"):
                self.proof = (_data(result)["keep"], origin)
            return result
        if abs(math.cos(origin["pitch"])) < 0.5:
            raise ReviewError("Choose a less vertical view for a second look from a different direction.")
        first, image = self._capture(origin)
        yaw = math.remainder(origin["yaw"] + math.tau / 3, math.tau)
        # Declining this action raises before the editor takes an orbit backup.
        moved = self.review_call("camera_set", {"yaw": yaw}, temporaryCamera=True)
        try:
            if moved.get("isError"):
                raise ReviewError("The editor could not rotate the camera.")
            other = self._scene(args["id"])
            if (dict(other, yaw=origin["yaw"]) != origin or
                    abs(math.remainder(other["yaw"] - yaw, math.tau)) > 1e-5):
                raise ReviewError("Could not verify the second camera direction.")
            second, rotated = self._capture(other)
        finally:
            # Privileged only for restoring the editor's own saved orbit. No model-supplied values.
            restored = self.review_call("camera_set", {}, restoreCamera=True)
        if restored.get("isError") or _orbit(_data(restored)) != origin or self._scene(args["id"]) != origin:
            raise ReviewError("The original orbit was not restored. Stop and check the camera.")
        if image["data"] == rotated["data"]:
            raise ReviewError("Identical images cannot verify the second view.")
        # An otherwise valid signature can be learned from selection_inspect before
        # the review. A fresh token prevents a batched keep from skipping both images.
        keep = dict(self.applied, reviewToken=secrets.token_hex(8))
        self.proof = (keep, origin)
        report = json.dumps({"keep": keep, "views": [first, second]})
        return {"content": [{"type": "text", "text": report}, image, rotated]}

    def __call__(self, name, args):
        def error(text):
            return {"isError": True, "content": [{"type": "text", "text": text}]}

        if name in ("editor_transaction", "transaction_finish", "job_start"):
            return error("Use individual selection tools so the preview can be checked before editing.")
        if self.task == "preview" and name not in ("editor_state", "selection_state", "selection_inspect", "viewport_capture",
                "depth_capture", "depth_pick", "selector_preview", "selector_state"):
            return error("Preview only. Leave the selection and scene unchanged.")
        if self.task == "isolate" and name in ("selection_invert", "selection_delete", "layer_delete"):
            return error("To remove the surroundings, verify the foreground and use selection_keep.")
        if name == "selector_preview" and not self.seen:
            return error("Inspect an approved viewport_capture first. Do not guess seed coordinates.")
        if name == "selector_finish" and args.get("action") != "cancel":
            if not self.reviewed:
                return error("Wait for selector_state ready, then inspect a new viewport_capture before applying.")
            if "request" in self.reviewed and "previewSelected" in self.reviewed:
                args = {"expectedRequest": self.reviewed["request"], **args}
                if args["expectedRequest"] != self.reviewed["request"]:
                    return error("The preview request changed. Inspect the current preview again.")
        if name == REVIEW:
            if self.task != "isolate" or not self.review_call:
                return error("Two-view review unavailable. Leave the applied selection intact.")
            try:
                return self._review(args)
            except ReviewError as exc:
                return error(str(exc))
        if name == "selection_keep":
            if self.task != "isolate" or not self.proof or args != self.proof[0]:
                return error("Inspect both review_selection_views images first, then pass its exact keep arguments.")
            _, orbit = self.proof
            self.proof = None
            try:
                if self._scene(args["id"]) != orbit:
                    raise ReviewError("Camera changed after review. Inspect the foreground again.")
                self._check(orbit)
            except ReviewError as exc:
                return error(str(exc))
            if self.skills:
                return self.skills.call("apply_reviewed_skill", {"reviewToken": args["reviewToken"]})
            args = self.applied

        result = self.execute(name, args)
        if result.get("isError"):
            return result
        if name == "viewport_capture":
            self.seen = any(p["type"] == "image" and p.get("data") for p in result["content"])
            self.reviewed = self.ready if self.seen else None
        elif name in ("selector_preview", "selector_state"):
            state = _data(result)
            self.ready = state if state.get("ready") and state.get("previewSelected", 1) else None
            if name == "selector_preview" or self.ready != self.reviewed:
                self.reviewed = self.applied = self.proof = None
        elif name == "selector_finish":
            preview = self.reviewed
            self.ready = self.reviewed = self.applied = self.proof = None
            if (self.review_call and preview and args.get("action") == "replace"
                    and _data(result).get("applied") and type(preview.get("id")) == int):
                try:
                    identity, _ = self._inspect(preview["id"])
                    if identity["expectedSelected"] == preview.get("previewSelected"):
                        self.applied = identity
                except ReviewError:
                    pass  # The apply succeeded, but without a baseline no review or removal is possible.
        elif name not in ("editor_state", "depth_pick", "depth_capture", "selection_state", "selection_inspect"):
            self.seen = False
            self.ready = self.reviewed = self.applied = self.proof = None
        return result
