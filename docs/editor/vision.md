# 多视角检查与 Python Skill

内置助手和 Python SDK 通过同一个 [Agent](../../python/splatshop/agent.py) 运行选区技能。助手使用[私有管道](../../python/splatshop/transports/pipe.py)，外部 SDK 默认通过[本机 MCP](../../python/splatshop/transports/mcp_http.py) 连接。场景修改、事务与撤销始终在编辑器主线程完成。

## 在内置助手中使用

在标准 3DGS 单视图中选中一个可见、已载入且未锁定的图层。关闭 Camera Studio、Mesh Proxy 和交互式编辑工具。在 **AI Assistant** 的 **Auto tools** 模式中输入以下任一命令。它们只使用本机 Python，无需模型或 MCP 服务。

| 命令 | 作用 |
|---|---|
| `/skills` | 查看注册的选区技能 |
| `/skill current` | 检查当前高斯选区 |
| `/skill depth {"ground_z":0}` | 用已知地面高度估计主体并预览 |
| `/skill depth {"ground_z":0,"mode":"select"}` | 通过检查并获准后保留选区 |
| `/skill current {"mode":"isolate"}` | 保留当前已选高斯，软删除同层其余高斯 |
| `/skill box {"boxes":[{"center":[0,0,1],"size":[3,2,2]}]}` | 用指定的世界坐标盒预览 |

`ground_z` 必须与场景标定一致。Truck 测试使用[既有预设](../../examples/mesh_proxy/truck.json)的图层变换，相机半径为预设的 1.65 倍。直接打开未经变换的原始 PLY 时不要假定地面为零。

一次复核授权仅限目标图层。允许临时转动相机、最多 12 组视口与深度采样，以及可回滚的盒选。保留新选区或去背景另行确认。点击 **Stop** 或断开助手时，C++ 宿主尝试恢复相机并丢弃本次仍有效的试改。遇到后来发生的编辑时，宿主会拒绝撤销过期试改。

自然语言模式下，模型可以调用已注册的 `preview_skill_*`，或者给 GaussianSelector 提供种子。模型获准后接收三张候选图，须回传本轮一次性确认凭据才能继续。执行器重放经过核对的选区，比较选区标识、相机和投影，并复查结果。已有选区、图像种子和深度估计适用场景不同。

[任务管理面板](../ai_assistant/usage.md#任务管理面板) 显示内置助手的三视图、检查结果和可接管的选区。每次隔离的编辑标识来自原生事务确认结果。`history_step` 的 `expectedEditId` 仅用于撤销，要求该标识对应当前历史栈顶的已接受编辑。

## 在外部 Python 中使用

外部脚本可向 `Agent.run` 传入 `progress` 回调。回调接收分阶段的独立快照，包含尝试次数、计数、几何指标或失败原因，不包含图像或深度数组。回调在试改期间抛出异常会触发试改回滚。

先打开一个静态 3DGS 场景，在 **Dev → MCP / Agent control** 打开本地服务，选中已加载、可见、未锁定的目标图层。请使用标准 3DGS 单视图，关闭 Camera Studio、Mesh Proxy 预览和其他编辑工具。[连接与权限](usage.md)

在仓库根目录运行。默认模式是 `preview`，本机脚本仅在指定 `--out` 时把截图及报告写到新目录，已有目录会拒绝使用。

```powershell
$env:PYTHONPATH = (Resolve-Path .\python).Path
python -m splatshop --list-skills
python -m splatshop current --out .\build\inspect-current
```

`current` 检查已选中的高斯，适合用户框选或应用 GaussianSelector 后使用。`depth` 从三个角度的深度估计物体范围，适合地面高度已知、世界轴大致对齐、相机围绕主体中心旋转的静止物体。下例假设地面为世界坐标 Z=0，`--clearance` 使用场景单位。

```powershell
python -m splatshop depth --ground-z 0 --clearance 0.13 --out .\build\inspect-subject
```

| 模式 | 成功后的场景 |
|---|---|
| `--mode preview` | 临时选择并检查，随后丢弃试改，恢复原有历史 |
| `--mode select` | 保留验证通过的选区 |
| `--mode isolate` | 保留选中高斯，软删除该图层的其余存活高斯，复核通过后形成一次可撤销的编辑 |

每次命令都会重新观察场景。脚本拥有本地 MCP 写权限，指定 `isolate` 后不会弹出内置助手的确认框。建议先看预览并核对目标，暂时不要移动相机或同时修改工程。可用 `--id` 指定当前实例的图层编号。退出码 0 表示通过，1 表示拒绝或执行失败。

## 在 Python 中复用

```python
from splatshop import Agent, DepthSubject, Editor

editor = Editor()
layer = next(x for x in editor.state()["scene"]["layers"]
             if x["kind"] == "3dgs" and x["selected"])
agent = Agent(editor, max_attempts=2)
proposal = agent.run(DepthSubject(ground_z=0), layer["id"], progress=print)
print(proposal.status, proposal.events)
for view in proposal.candidate:
    print(view.summary())
```

- [观察](../../python/splatshop/vision.py)提供 `observe(editor, id)` 和 `scan_views(editor, id)`。默认使用相对原始朝向 0°、+120°、−120° 的三张视图，可以用 `offsets` 指定弧度。相机方向至少相差 10°。每次观测包含 JPEG、深度数值、相机参数及 64×36 的高斯中心投影。扫描会比对前后状态，并尝试恢复原相机。
- [内置 Skill](../../python/splatshop/skills/selection.py) 包含 `CurrentSelection()`、`BoxSelection(boxes)`、`DepthSubject(ground_z, clearance, include_contacts)`。深度策略把多视角深度反投影到世界坐标，寻找围绕画面中心的连通区域，再从主体下方的稠密支撑点估计接地范围。可传 `include_contacts=False` 关闭接地补选。拥挤、相互接触、未对齐或悬空的物体可能估计失败。
- [Agent](../../python/splatshop/runtime/isolate_subject.py) 在预览后检查视角差异、选区标识、投影比例、屏幕覆盖和有效场景深度。默认拒绝选中超过图层 90% 的方案。失败原因会交给下一次提案，尝试次数为 1–4 次。隔离阶段在一个事务内重放经审核的范围并核对选区标识，再比较操作前后逐视角的投影及保留数量。验收失败会丢弃试改。
- 自定义 Skill 只需实现 `propose(views, feedback)`，返回包含 `center`、`size`、可选 `degrees` 的世界坐标盒列表。第一项替换选区，后续项取并集。返回空列表表示沿用当前选区，返回 `None` 表示停止。还可给 `agent.run` 传入 `reviewer(stage, views)`，在 `candidate` 和 `result` 阶段查看 `view.image` 或接入自选模型。回调必须显式返回 `True` 才能通过。仅运行可信本地代码。
- 投影包含被遮挡的高斯中心，深度来自整个场景。检查通过只说明几何证据满足条件，无法证明语义分割准确。需要确认物体身份时，使用视觉模型或人工检查截图。

## 注册与发现

`python -m splatshop --list-skills` 无需连接编辑器即可列出参数。调用 `Agent.run("depth", layer_id, parameters={"ground_z": 0})` 和传入 `DepthSubject(ground_z=0)` 走相同流程。注册表只接受本地显式注册的可信工厂。工具参数不能指定可导入的 Python 模块或脚本路径。

```python
from splatshop import Agent, BoxSelection, default_registry

registry = default_registry()
registry.register("fixed_crop", lambda: BoxSelection([
    {"center": [0, 0, 1], "size": [3, 2, 2]}
]), "Preview a fixed three-dimensional crop.")
agent = Agent(editor, registry=registry)
print(agent.list_skills())
report = agent.run("fixed_crop", layer["id"])
```

自定义实例只对当前进程有效。要让助手和命令行共同发现新策略，在 [default_registry()](../../python/splatshop/skills/registry.py) 注册，重启助手工作进程。当前注册表面向静态高斯选区，所有策略都返回选区提案。它不加载任意插件，也不向外部 MCP 增加一套同名工具。

## 试改的边界

`editor.transaction(..., review=True, expected_selection=evidence)` 可在执行前检查图层与选区标识。发生变化的批次立即显示并返回 `reviewId`。调用 `editor.finish_review(review_id, accept=False)` 可以撤回最新试改并恢复此前的重做分支，传 `True` 保留为普通的单步编辑。操作已过期时会拒绝自动回滚，避免撤销用户的新编辑。此时应查看当前场景。进程崩溃或连接中断可能使试改留在编辑器中，请先检查历史，避免盲目重试。

## Truck 复现

```powershell
python -B tests/editor/truck_agent.py 'E:\CloudPointTest\data\models\truck\point_cloud\iteration_30000\point_cloud.ply'
python -B tests/editor/truck_skills.py 'E:\CloudPointTest\data\models\truck\point_cloud\iteration_30000\point_cloud.ply'
```

[集成脚本](../../tests/editor/truck_agent.py) 启动独立编辑器，使用已有的场景坐标标定、初始相机和地面 Z=0。测试故意提交一次空选区，再用实际三视角深度生成候选。对照用的人工五框只参与基准测试和回滚检查，不作为深度策略的输入。脚本还测试同数量的过期选区、交错编辑、撤销与重做、结果被拒绝后的恢复。原始 PLY 只读。

`build/editor-agent-results/` 中的 `agent.json` 记录提案和判断，`comparison.json` 记录与人工五框选区的交集、交并比及相对精确率和召回率。人工五框只是几何参照。查看 `before-*.jpg`、`candidate-*.jpg` 和去掉高亮后的 `clean-*.jpg` 可以核对车辆细节。

运行 `truck_skills.py` 前，打开 `SPLATSHOP_BUILD_EDITOR_TESTS` 并构建 `assistant_skill_session`。测试使用编译后的 C++ 会话、真实 Python 工作进程和独立的 Truck 编辑器，测试宿主通过本机回环转发 Editor API 调用。脚本还会启动模拟模型端点，检查三张 JPEG、一次性凭据、拒绝修改和撤销恢复。该测试不评估在线模型的目标识别效果。结果保存在 `build/editor-skills-results/`。
