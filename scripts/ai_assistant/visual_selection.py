"""Ground object selections in approved images from this turn, including indirect tool calls."""
import json
import re


_ISOLATE = re.compile(
    r"(?:删掉|删除|删去|清除|去掉|去除|移除|移去|抠掉|擦掉|移走).{0,12}(?:背景|环境|周围|其他|其它|其余)|去背景"
    r"|(?:背景|环境|周围|其他|其它|其余).{0,12}(?:删掉|删除|去掉|去除|移除|清除|擦掉)"
    r"|只(?:保留|留下|留)(?!选区|选中|图层)|抠图"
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


GUIDE = """For selection by appearance use the following workflow, one step at a time.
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
request, then selection_state(id) on the target. Replace leaves selections outside the ROI unchanged.
Only for explicit background removal, use selection_keep with that id and exact selected/live counts
if the result matches the reviewed preview. Never delete a layer or invert to remove surroundings.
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


class VisualSelection:
    """One turn's evidence. Permission, validation and all mutations remain in the editor."""
    def __init__(self, execute, task):
        self.execute = execute
        self.task = task
        self.seen = False
        self.ready = self.reviewed = self.applied = self.counts = None

    def __call__(self, name, args):
        def error(text):
            return {"isError": True, "content": [{"type": "text", "text": text}]}

        if name in ("editor_transaction", "job_start"):
            return error("Use individual selection tools so the preview can be checked before editing.")
        if self.task == "preview" and name not in ("editor_state", "selection_state", "viewport_capture",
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
        if name == "selection_keep":
            if self.task != "isolate" or not self.counts or args != self.counts:
                return error("No matching reviewed foreground. Check the preview and selection_state(id) before removal.")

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
                self.reviewed = self.applied = self.counts = None
        elif name == "selector_finish":
            self.applied = self.reviewed if args.get("action") == "replace" and _data(result).get("applied") else None
            self.ready = self.reviewed = self.counts = None
        elif name == "selection_state" and self.applied:
            state = _data(result)
            self.counts = None
            if ("id" in args and args["id"] == self.applied.get("id") and
                    state.get("selected") == self.applied.get("previewSelected") and
                    0 < state.get("selected", 0) < state.get("live", 0)):
                self.counts = dict(id=args["id"], expectedSelected=state["selected"], expectedLive=state["live"])
        elif name not in ("editor_state", "depth_pick", "depth_capture", "selection_state"):
            self.seen = False
            self.ready = self.reviewed = self.applied = self.counts = None
        return result
