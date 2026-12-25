# 多视角检查与 Python Skill

内置助手可以把不同角度的截图发给已配置的视觉模型，帮助判断目标是否完整。Python SDK 则提供本地深度估计、可复用的选区策略和可回滚的自动编辑流程。两条路径共用 Editor API 的图层、选区和历史记录。默认 Python 流程不连接模型服务。

## 先预览，再决定是否应用

先打开一个静态 3DGS 场景，在 **Dev → MCP / Agent control** 打开本地服务，选中已加载、可见、未锁定的目标图层。请使用标准 3DGS 单视图，关闭 Camera Studio、Mesh Proxy 预览和其他编辑工具。[连接与权限](usage.md)

在仓库根目录运行。默认模式是 `preview`，本机脚本仅在指定 `--out` 时把截图及报告写到新目录，已有目录会拒绝使用。

```powershell
$env:PYTHONPATH = (Resolve-Path .\python).Path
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
proposal = agent.run(DepthSubject(ground_z=0), layer["id"])
print(proposal.status, proposal.events)
for view in proposal.candidate:
    print(view.summary())
```

- [观察](../../python/splatshop/vision.py)提供 `observe(editor, id)` 和 `scan_views(editor, id)`。默认使用相对原始朝向 0°、+120°、−120° 的三张视图，可以用 `offsets` 指定弧度。相机方向至少相差 10°。每次观测包含 JPEG、深度数值、相机参数及 64×36 的高斯中心投影。扫描会比对前后状态，并尝试恢复原相机。
- [内置 Skill](../../python/splatshop/skills.py) 包含 `CurrentSelection()`、`BoxSelection(boxes)`、`DepthSubject(ground_z, clearance, include_contacts)`。深度策略把多视角深度反投影到世界坐标，寻找围绕画面中心的连通区域，再从主体下方的稠密支撑点估计接地范围。可传 `include_contacts=False` 关闭接地补选。拥挤、相互接触、未对齐或悬空的物体可能估计失败。
- [Agent](../../python/splatshop/agent.py) 在预览后检查视角差异、选区标识、投影比例、屏幕覆盖和有效场景深度。默认拒绝选中超过图层 90% 的方案。失败原因会交给下一次提案，尝试次数为 1–4 次。隔离阶段在一个事务内重放经审核的范围并核对选区标识，再比较操作前后逐视角的投影及保留数量。验收失败会丢弃试改。
- 自定义 Skill 只需实现 `propose(views, feedback)`，返回包含 `center`、`size`、可选 `degrees` 的世界坐标盒列表。第一项替换选区，后续项取并集。返回空列表表示沿用当前选区，返回 `None` 表示停止。还可给 `agent.run` 传入 `reviewer(stage, views)`，在 `candidate` 和 `result` 阶段查看 `view.image` 或接入自选模型。回调必须显式返回 `True` 才能通过。仅运行可信本地代码。
- 投影包含被遮挡的高斯中心，深度来自整个场景。检查通过只说明几何证据满足条件，无法证明语义分割准确。需要确认物体身份时，使用视觉模型或人工检查截图。

## 试改的边界

`editor.transaction(..., review=True, expected_selection=evidence)` 可在执行前检查图层与选区标识。发生变化的批次立即显示并返回 `reviewId`。调用 `editor.finish_review(review_id, accept=False)` 可以撤回最新试改并恢复此前的重做分支，传 `True` 保留为普通的单步编辑。操作已过期时会拒绝自动回滚，避免撤销用户的新编辑。此时应查看当前场景。进程崩溃或连接中断可能使试改留在编辑器中，请先检查历史，避免盲目重试。

## Truck 复现

```powershell
python -B tests/editor/truck_agent.py 'E:\CloudPointTest\data\models\truck\point_cloud\iteration_30000\point_cloud.ply'
```

[集成脚本](../../tests/editor/truck_agent.py) 启动独立编辑器，使用已有的场景坐标标定、初始相机和地面 Z=0。测试故意提交一次空选区，再用实际三视角深度生成候选。对照用的人工五框只参与基准测试和回滚检查，不作为深度策略的输入。脚本还测试同数量的过期选区、交错编辑、撤销与重做、结果被拒绝后的恢复。原始 PLY 只读。

`build/editor-agent-results/` 中的 `agent.json` 记录提案和判断，`comparison.json` 记录与人工五框选区的交集、交并比及相对精确率和召回率。人工五框只是几何参照。查看 `before-*.jpg`、`candidate-*.jpg` 和去掉高亮后的 `clean-*.jpg` 可以核对车辆细节。
