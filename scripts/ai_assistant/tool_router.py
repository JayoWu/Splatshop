"""Select editor schemas locally. No network, model call or MCP execution during routing."""
import json
import re

from providers import ProviderError
from visual_selection import REVIEW, object_task


# Groups describe capabilities, never grant permissions. Intersect them with
# the running editor's names (some builds omit GaussianSelector, for example).
GROUPS = {
    "workflows": "editor_transaction transaction_finish job_start job_state job_list job_cancel experiment_session experiment_snapshot experiment_apply",
    "projects": "scene_import scene_import_gltf scene_open scene_save scene_export",
    "layers": "layer_set layer_create layer_delete layer_rename layer_duplicate layer_merge layer_lock history_step",
    "selection": "selection_state selection_inspect select_rectangle select_brush select_sphere select_box depth_pick",
    "edit_selection": "selection_all selection_clear selection_invert selection_restore selection_transform selection_duplicate selection_delete selection_keep",
    "color_alignment": "paint_color color_correction align_three_points",
    "gaussian_selector": "selector_preview selector_state selector_finish",
    "mesh_proxy": "mesh_proxy_state mesh_proxy_boxes mesh_proxy_build mesh_proxy_preview mesh_proxy_finish",
    "camera": "camera_set camera_fov camera_studio camera_keyframes camera_keyframe_update camera_keyframe_delete",
    "paths_video": "camera_studio camera_path_load camera_path_save camera_record_settings camera_record",
    "mesh_points_tsog": "mesh_settings pointcloud_settings tsog_playback",
    "render": "render_set render_core_tail render_multiview render_rade render_resolution",
    "depth_capture_measure": "viewport_capture depth_capture depth_pick measure_distance",
}

# Shortcuts keep common requests at zero discovery round trips. The model can
# still discover any other registered action, including future additions.
HINTS = (
    (r"实验会话|experiment session", "experiment_session"),
    (r"实验快照|高斯快照|(?:experiment|gaussian) snapshot", "experiment_snapshot experiment_session"),
    (r"应用实验结果|应用候选|apply (?:an? )?(?:experiment|candidate)", "experiment_apply editor_transaction transaction_finish"),
    (r"(?:提交|确认|取消|回滚|放弃).{0,6}事务|(?:accept|discard|finish) (?:the )?(?:provisional )?transaction", "transaction_finish"),
    (r"事务|批量编辑|一次撤销|transaction|batch edit", "editor_transaction"),
    (r"停止任务|取消任务|cancel (?:the )?job", "job_cancel job_state"),
    (r"后台任务|启动任务|异步|start (?:a )?job|async", "job_start job_state"),
    (r"任务列表|任务进度|查看任务|job status|list jobs|job progress", "job_list job_state"),
    (r"截图|截屏|视口图|看图|(?:看|观察|描述|识别).{0,8}(?:画面|视口|场景里|这辆|这张图)"
     r"|(?:画面|场景|视口).{0,5}(?:有什么|是什么)|是什么颜色|screenshot|viewport image"
     r"|what (?:can you see|is visible)|describe (?:the |this )?(?:view|scene)", "viewport_capture"),
    (r"深度图|depth map|depth image", "depth_capture"),
    (r"测距|测量|距离|distance|measure", "measure_distance depth_pick"),
    (r"拾取|深度值|三维坐标|pick depth|depth pick", "depth_pick"),
    (r"撤销|重做|undo|redo", "history_step"),
    (r"坐标轴|网格线|网格和|网格与|地网|背景网格|关闭网格|显示网格|grid|axes|渲染器|renderer", "render_set"),
    (r"水晶球|玻璃球|球面反演|微缩球|自动球心|自动拟合球|inversphere|(?<![a-z])crystal(?![a-z])"
     r"|glass sphere|sphere inversion|autofit", "render_set camera_set viewport_capture"),
    (r"折射率|色散|浮点抑制|拉伸限制|玻璃强度|floater ?filter|stretch ?limit|dispersion|glass strength"
     r"|selectiononly|index of refraction|(?<![a-z])ior(?![a-z])", "render_set viewport_capture"),
    (r"分辨率|窗口尺寸|resolution|720p|1080p|\b4k\b", "render_resolution"),
    (r"多视|四视|multi[- ]?view", "render_multiview"),
    (r"法线|rade|normal map", "render_rade"),
    (r"core[- ]?tail", "render_core_tail"),
    (r"tsog|4dgs|暂停播放|播放速度", "tsog_playback"),
    (r"点径|点大小|点云|point cloud", "pointcloud_settings"),
    (r"材质|线框|贴图|wireframe|material", "mesh_settings"),
    (r"gltf|glb", "scene_import_gltf"),
    (r"导出|export", "scene_export"),
    (r"导入|import|\.ply|\.obj", "scene_import"),
    (r"保存工程|保存场景|save project|save scene", "scene_save"),
    (r"打开工程|打开场景|open project|open scene", "scene_open"),
    (r"视场|视角大小|fov", "camera_fov"),
    (r"关键帧|keyframe", "camera_studio camera_keyframes camera_keyframe_update camera_keyframe_delete"),
    (r"轨迹|相机路径|camera path", "camera_studio camera_path_save camera_path_load camera_keyframes"),
    (r"录制|录像|record|\.avi", "camera_studio camera_record_settings camera_record"),
    (r"相机|镜头|对准|视角|拉近|拉远|camera|zoom|frame (the )?select", "camera_set"),
    (r"代理|包围盒|proxy|bounding box", "mesh_proxy_state mesh_proxy_boxes mesh_proxy_build mesh_proxy_preview mesh_proxy_finish"),
    (r"前景|背景种子|智能选择|gaussian.?selector|foreground", "selector_preview selector_state selector_finish"),
    (r"框选|矩形|rectangle", "select_rectangle select_box selection_state"),
    (r"笔刷|刷选|brush", "select_brush selection_state"),
    (r"球选|球形|(?<!crystal )(?<!glass )(?<![a-z])sphere(?! inversion)", "select_sphere selection_state"),
    (r"选区投影|选区掩码|选区签名|selection (?:mask|projection|signature)", "selection_inspect"),
    (r"选区|选中.*高斯|selection", "selection_state"),
    (r"全选|选择全部高斯|\bselect all\b", "selection_all"),
    (r"反选|invert", "selection_invert"),
    (r"清空选|取消选择|clear selection", "selection_clear"),
    (r"移动|平移|旋转|缩放|transform|rotate|\bmove\b", "selection_transform layer_set"),
    (r"删除|删掉|移除|delete|remove", "layer_delete selection_delete"),
    (r"仅保留选区|只保留选区|keep selection", "selection_state selection_keep"),
    (r"恢复|还原|restore", "selection_restore history_step"),
    (r"复制|duplicate|copy", "layer_duplicate selection_duplicate"),
    (r"新建.*层|创建.*层|new layer|create layer", "layer_create"),
    (r"重命名|改名|rename", "layer_rename"),
    (r"锁定|解锁|lock layer", "layer_lock"),
    (r"合并|merge", "layer_merge"),
    (r"隐藏|可见|显示.*层|hide|visibility|show layer", "layer_set"),
    (r"调色|亮度|饱和度|对比度|color correction|brightness", "color_correction"),
    (r"涂|染色|颜色|paint|recolor", "paint_color selection_state"),
    (r"配准|对齐|align", "align_three_points"),
)

MAX_DIRECT = 8
FIND = "find_editor_tools"
CALL = "call_editor_tool"


def helper(name, description, properties):
    return {"name": name, "description": description,
            "inputSchema": {"type": "object", "properties": properties,
                            "required": list(properties), "additionalProperties": False}}


def hints(text):
    text = text.casefold()
    yield from re.findall(r"(?<![a-z0-9_])[a-z][a-z0-9]*(?:_[a-z0-9]+)+(?![a-z0-9_])", text)
    task = object_task(text)
    if task:
        yield from ("viewport_capture", "selector_preview", "selector_state", "selection_state")
        if task == "preview":
            return
        yield "selector_finish"
        if task == "isolate":
            yield "selection_keep"
            yield "selection_inspect"
            return
    for pattern, names in HINTS:
        if re.search(pattern, text):
            yield from names.split()


class ToolRouter:
    def __init__(self, names, describe):
        self.available = set(names)
        self.describe = describe
        self.direct = set()
        self.discovered = set()
        self.groups = {}
        self.cache = {}
        self.review = False

    def add_review(self, tools, runtime=False):
        required = {"editor_state", "camera_set", "viewport_capture", "selection_inspect", "selection_keep"}
        if not required <= self.available or REVIEW in self.available:
            return
        # Disclose every native operation to the panel, even if its schema is
        # kept out of the model's initial set. The host owns capture consent.
        self.definitions(sorted(required))
        keep = self.cache["selection_keep"]
        schema = keep["inputSchema"]
        properties = dict(schema.get("properties", {}), reviewToken={
            "type": "string", "description": "Single-use token from review_selection_views for these images."})
        required_args = list(dict.fromkeys([*schema.get("required", []), "expectedSignature", "reviewToken"]))
        properties.setdefault("expectedSignature", {"type": "string"})
        reviewed = dict(keep, inputSchema=dict(schema, properties=properties, required=required_args))
        self.cache["selection_keep"] = reviewed
        tools[:] = [reviewed if t["name"] == "selection_keep" else t for t in tools]
        count = "three" if runtime else "two"
        tools.append(helper(REVIEW, f"Review the applied foreground in {count} viewport images before removing "
                            "surroundings. This temporarily rotates and restores the orbit camera. "
                            "Inspect all returned images before using selection_keep with the returned keep arguments.",
                            {"id": {"type": "integer", "minimum": 0}}))
        self.review = True

    def definitions(self, names):
        missing = [name for name in names if name not in self.cache]
        if missing:
            definitions = self.describe(missing)
            if [t["name"] for t in definitions] != missing:
                raise ProviderError("Editor returned unexpected tool definitions.")
            self.cache.update(zip(missing, definitions))
        return [self.cache[name] for name in names]

    def prepare(self, messages, mode):
        if mode == "chat" or not self.available:
            return []
        if mode == "all" or len(self.available) <= MAX_DIRECT:
            self.direct = self.available.copy()
            return self.definitions(sorted(self.direct))

        self.direct = {"editor_state"} & self.available
        # Use the previous user request only for an otherwise ambiguous follow-up.
        requests = [m["content"] for m in messages if m["role"] == "user"]
        for text in reversed(requests[-2:]):
            for name in hints(text):
                if name in self.available:
                    self.direct.add(name)
                if len(self.direct) >= MAX_DIRECT:
                    break
            if self.direct - {"editor_state"}:
                break

        remaining = self.available - self.direct
        other = remaining.copy()
        for group, members in GROUPS.items():
            matches = [name for name in members.split() if name in remaining]
            if matches:
                self.groups[group] = matches
                other.difference_update(matches)
        if other:
            self.groups["other"] = sorted(other)
        return [*self.definitions(sorted(self.direct)),
                helper(FIND, "Look up extra editor tools by group. Returns exact names and input schemas. "
                       "Use only if the directly available tools do not cover the request.",
                       {"group": {"type": "string", "enum": list(self.groups)}}),
                helper(CALL, "Run an editor tool returned by find_editor_tools. Pass its exact name and argument object.",
                       {"name": {"type": "string"}, "arguments": {"type": "object", "additionalProperties": True}})]

    def call(self, name, args, execute):
        if not isinstance(name, str) or not isinstance(args, dict):
            raise ProviderError("Invalid tool call.")
        if self.review and name == REVIEW:
            return execute(name, args)
        if name == FIND and self.groups:
            group = args.get("group")
            if not isinstance(group, str) or group not in self.groups or set(args) != {"group"}:
                raise ProviderError("Invalid editor tool group.")
            names = self.groups[group]
            definitions = self.definitions(names)
            self.discovered.update(names)
            text = json.dumps([{"name": t["name"], "description": t["description"], "inputSchema": t["inputSchema"]}
                               for t in definitions], ensure_ascii=False, separators=(",", ":"))
            return {"content": [{"type": "text", "text": text}]}
        if name == CALL and self.groups:
            target, arguments = args.get("name"), args.get("arguments")
            if (set(args) != {"name", "arguments"} or not isinstance(target, str) or
                    target not in self.discovered or not isinstance(arguments, dict)):
                raise ProviderError("Only discovered editor tools can be called by name.")
            name, args = target, arguments
        elif name not in self.direct:
            raise ProviderError("The requested tool is unavailable in this mode.")
        if name in ("editor_transaction", "job_start"):
            nested = args.get("commands") if name == "editor_transaction" else [args]
            if not isinstance(nested, list) or not all(isinstance(op, dict) and isinstance(op.get("name"), str)
                    and op["name"] in self.cache for op in nested):
                return {"isError": True, "content": [{"type": "text", "text":
                    "Load the schema of each operation with find_editor_tools before grouping or starting it."}]}
        return execute(name, args)
