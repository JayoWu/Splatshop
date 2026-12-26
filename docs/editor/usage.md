# Editor API 与 Python SDK

[目录分工与编译边界](architecture.md) · [Lab 脚本、数据交换、Skill 与长任务](experiments.md)

在同一个 Splatshop 实例中，内置 AI Assistant、外部 MCP 客户端和 Python 脚本共用 [Editor API](../../src/editor/EditorApi.h) 的参数校验和操作实现。[内置任务](vision.md)通过私有管道调用编辑器，外部 Python 脚本通常使用本机 MCP 服务。编辑器只接收已注册的操作，不执行传入的 Python 源码。

[多视角检查与 Python Skill](vision.md) 介绍如何用三视角深度估计目标、预览选区并在验收失败时回滚。

## 连接现有场景

1. 用默认开启 MCP 的构建打开模型。选择 **Dev → MCP / Agent control → Start local MCP**。也可以启动 `build\Release\SplatEditor.exe --mcp`。
2. 在仓库根目录运行下面的命令。Python 3.10 及以上版本无需额外运行时依赖。

```powershell
$env:PYTHONPATH = (Resolve-Path .\python).Path
python -c "from splatshop import Editor; e = Editor(); print(len(e.tools())); print(e.state()['scene'])"
```

SDK 只连接正在运行的本机编辑器，默认端口为 45678，自动读取当前用户的 MCP 配对令牌。自定义端口或令牌时，两个进程需设置相同的 `SPLATSHOP_MCP_PORT` 和 `SPLATSHOP_MCP_TOKEN`。已配对的脚本可以直接修改场景，不会经过助手的确认框。请仅运行可信脚本。[配对、素材和输出目录](../mcp/usage.md)

## 在脚本中组合操作

`selection_all`、`selection_clear`、`selection_invert` 和 `selection_delete` 仅影响可见、未锁定图层中的存活高斯。指定 `id` 可以限制到单个图层。`selection_restore` 恢复仍在图层中的软删除行。`selection_keep` 必须指定图层和预期数量，建议同时传入 `selection_inspect` 的签名。撤销或重做使用原操作实际修改的行。重复全选或清空未发生变化时，已有的重做记录仍然有效。

先在编辑器里选中一个已加载、未锁定的 3DGS 图层。以下代码保存当前视口截图，把该层改名并锁定，最后一步撤销整组修改。截图由脚本写入自己的工作目录。

```python
from pathlib import Path
from splatshop import Editor

editor = Editor()
layers = editor.state()["scene"]["layers"]
layer = next(x for x in layers if x["kind"] == "3dgs" and x["selected"]
             and not x["loading"] and not x["locked"])
key = layer["id"]
print(editor.selection_state(key))
with Path("viewport.jpg").open("xb") as out:
    out.write(editor.capture())

with editor.transaction("Protect layer") as tx:
    tx.call("layer_rename", id=key, name="Foreground")
    tx.call("layer_lock", id=key, locked=True)

if tx.result["changed"]:
    editor.undo()
```

使用 `editor.tools()` 查看本次构建的名称、输入约束和副作用提示。`editor.call("操作名", **参数)` 返回结构化结果。图层 ID 来自当前场景，不能跨会话硬编码。要导入模型，先在启动编辑器前设置 `SPLATSHOP_MCP_ASSET_ROOT`，再用 `editor.import_scene("相对路径.ply")` 等待加载完成。用 `with editor.preserve_camera():` 可以在多视角截图后恢复轨道相机和视场角。

### 事务

- `tx.call()` 只收集操作。退出代码块时，SDK 一次发送 `editor_transaction`。发生 Python 异常时放弃缓冲。事务块内不支持嵌套事务或通过同一个客户端执行即时查询。
- 非空批次包含 1–32 条命令。编辑器先校验所有参数，再在同一编辑器线程中依次执行。成功后返回 `label`、`changed` 和按顺序排列的 `results`。发生常规操作错误时，已记录的修改会逆序撤销，原有重做记录保留。此机制依赖编辑器的撤销记录，无法恢复进程崩溃或设备故障。
- 请先结束当前工具和预览，关闭 Camera Studio，使用桌面模式。事务只能包含[白名单](../../src/editor/Transaction.cpp)中的同步、可撤销操作。工程导入导出、截图、历史跳转、后台任务和预览提交均需单独调用。写请求超时后应先核对场景，SDK 不会自动重发。
- `experiment_apply` 可在事务内读取已生成的 `.bin` 候选，更新选区或替换整层。使用 `review=True` 先预览。快照导出和脚本运行在事务外进行。

| 类别 | 可用操作 |
|---|---|
| 图层 | `layer_create`、`layer_rename`、`layer_lock`、`layer_set`（仅允许 `id` 和 `transform`） |
| 选择 | `select_box`、`select_sphere`、`select_rectangle`、`select_brush` |
| 编辑 | `selection_all`、`selection_clear`、`selection_invert`、`selection_delete`、`selection_keep`、`selection_restore`、`selection_transform`、`selection_duplicate` |
| 外观与配准 | `paint_color`、`color_correction`、`align_three_points`、`mesh_settings`、`pointcloud_settings` |

### 后台任务

先在当前 3DGS 图层中选出要生成代理的高斯。此例构建代理，等待预览就绪，输出三角形数并丢弃预览。

```python
from splatshop import Editor

editor = Editor()
job = editor.start_job("mesh_proxy_build", source="selection", resolution=64)
print(job.id, job.state()["phase"])
done = job.wait(timeout=90)
print(done["result"]["triangles"])
editor.call("mesh_proxy_finish", action="discard")
```

- `job_start` 跟踪 `mesh_proxy_build` 和启用 GaussianSelector 时的 `selector_preview`。每个编辑器实例同一时间允许一个受跟踪的活动任务，保留最近 64 条记录。直接调用旧工具仍走原有流程。任务进度按阶段估算。
- `editor.jobs()`、`job.state()`、`job.cancel()` 分别对应 `job_list`、`job_state`、`job_cancel`。也可在 **Dev → Editor jobs** 中查看并取消任务。任务属于当前编辑器会话，关闭助手或停止 HTTP 监听不会取消任务。
- `job.wait()` 在成功时返回最终状态。失败或取消时抛出 `EditorError`，超时抛出 `TimeoutError`，任务仍可继续。取消代理可能先进入 `cancelling`，需等后台计算结束后再启动下一项。
- 成功表示预览已就绪，仍需用 `mesh_proxy_finish` 或 `selector_finish` 明确处理预览。提交选区时用 `expectedRequest=done["result"]["request"]` 校验预览编号。`job.id` 与预览编号用途不同。

## 用 Truck 运行端到端测试

```powershell
python -B tests/editor/test_sdk.py
python -B tests/editor/truck_sdk.py 'E:\CloudPointTest\data\models\truck\point_cloud\iteration_30000\point_cloud.ply'
```

[集成测试](../../tests/editor/truck_sdk.py) 启动使用临时端口和令牌的独立编辑器，结束后关闭该进程。它使用 Tanks and Temples 的 Truck 30,000 轮模型和[预设的五个包围盒](../../examples/mesh_proxy/truck.json)，独立测试 GaussianSelector 种子预览和 Mesh Proxy。车身选区来自几何预设，未调用在线视觉模型。脚本检查组合撤销、错误回滚、保留重做记录、任务取消和重启、相机恢复和原始数量。截图与 `report.json` 位于 `build/editor-sdk-results/`。
