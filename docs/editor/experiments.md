# Splatshop Lab 实验与可复用技能

Lab 让助手提出脚本，在单独的 Python 进程里处理场景快照，再把结果交给编辑器预览。C++ 保留场景所有权、显存管理和撤销历史。实验脚本只需要读写约定的文件。开发新的分割、重建或训练算法时，可以先验证一份脚本，再决定是否将它做成原生工具。

| 阶段 | 入口 | 可验证的结果 |
|---|---|---|
| P0 脚本执行 | [Lab](../../python/splatshop/lab/__init__.py) 和 [监督进程](../../python/splatshop/lab/supervisor.py) | 审批实际代码和参数，每次执行有独立目录和日志 |
| P1 场景交换 | [ExperimentTools](../../src/editor/operations/ExperimentTools.cpp) | 导出带标定的多视角图像和静态高斯，按原图层版本试改 |
| P2 保存和复用 | [SkillStore](../../python/splatshop/lab/skills.py) | 保存通过验收的脚本、说明和显式默认参数，按版本运行 |
| P3 长任务管理 | [助手命令](../../scripts/ai_assistant/lab_commands.py) 和 [任务面板](../../src/ai_assistant/TaskPanel.cpp) | 跨会话查询进度、取消、断点恢复、审阅与撤销 |

## 启动

从仓库根目录启动 Windows 编辑器。仅使用内置助手时不必开启 MCP。使用外部 SDK 或命令行连接时，在编辑器里启动本机 MCP，或为最后一行加上 `--mcp`。确保客户端与编辑器使用同一个输出根目录。

```powershell
$env:SPLATSHOP_LAB = '1'
$env:SPLATSHOP_MCP_OUTPUT_ROOT = (New-Item -ItemType Directory -Force -Path .\build\lab-workspace).FullName
$env:PYTHONPATH = (Resolve-Path .\python).Path
.\build\Release\SplatEditor.exe --ai-assistant
```

- `SPLATSHOP_LAB=1` 开启内置助手的本地实验功能。选择 **Auto tools**。`/lab` 显示命令，`/skills` 列出内置选区技能和已保存实验。**Task Manager → Experiments → Refresh experiments** 读取最近 20 项任务和已保存技能。面板通过本地命令操作，同样需要审批。刷新时读取最新状态。
- 助手运行环境由 `SPLATSHOP_PYTHON` 指定。实验默认沿用当前解释器。想用已有的 PyTorch 环境时，在启动前将 `SPLATSHOP_LAB_PYTHON` 设为该环境的 `python.exe` 绝对路径。也可使用 `python -m splatshop.lab env '{"name":"project"}' --approve` 在工作区创建独立 venv，通过 `"environment":"project"` 选择。依赖由用户在该环境中安装，程序不自动下载包。
- **仅批准可信代码。** Python 进程使用当前用户权限，能读写本机文件、联网和启动其他程序。`-I`、环境变量过滤和独立进程无法提供操作系统级隔离。默认不转发模型密钥和 MCP 令牌。关闭聊天后已批准的实验可继续运行，使用任务页或 `/lab cancel` 停止。
- `/lab` 和 `/skill` 命令及答复留在本机，后续模型对话会跳过这些内容。自然语言实验允许模型看到工具返回的状态、技能描述和数字指标。不要把秘密放进这些字段。代码、参数、快照和日志保留在本地输出目录。配对成功的外部 MCP 客户端可直接导出或写回数据，仅向可信客户端授权。MCP 不提供 Python 执行入口。

## 从一个成功实验得到 Skill

选择一个已加载、可见且未锁定的静态 3DGS 图层，先选中要提取的高斯。内置助手可使用下列请求。第一次会看到导出快照和运行脚本两次审批。检查代码、解释器、资源参数和输出用途。长任务返回实验 ID，可切换会话后查询。

> 请写一个本地 Python 实验，把当前图层已选中且未删除的高斯复制到候选层，保留球谐系数并清除选择标志。报告保留行数，预览后等我确认。

也可以从另一终端运行仓库的[提取示例](../../examples/lab/extract_selected.py)。该终端需继承相同的 `PYTHONPATH` 和输出根目录。使用 PowerShell 7，查看命令返回的 `id`，在下文替换 `JOB`。`yaw: []` 跳过图像渲染。

```powershell
python -m splatshop.lab start '{"yaw":[],"wait":30}' --script examples/lab/extract_selected.py --approve
```

在助手里逐条输入下面的命令。预览把候选暂时放到原图层，保留图层 ID 和变换。`accept` 保留预览为一次编辑。`discard` 丢弃预览并恢复原来的重做分支。接受后可用 `undo` 撤销，要求该实验仍是最后一步。若需要继续复用下方技能，先撤销恢复原选区，或重新选择要处理的高斯。

```text
/lab status {"job":"JOB"}
/lab preview {"job":"JOB"}
/lab accept {"job":"JOB"}
/lab publish {"job":"JOB","name":"extract-selected","description":"提取当前图层的已选高斯","instructions":"先检查选区是否为空，预览后请用户确认。"}
/lab undo {"job":"JOB"}
/skill extract-selected {"version":1,"yaw":[],"wait":30}
```

同名发布会创建新版本，省略 `version` 使用最新版本。只有成功的分析任务、已接受或无需改变场景的候选才能发布。只保存显式指定的 `defaults`，避免无意复用旧场景的 ID、路径或训练参数。`params` 会覆盖相应的默认值。每次执行都重新审批。已保存技能由 `SKILL.md`、`lab.json` 和 `scripts/run.py` 构成。`SKILL.md` 给人和外部 Agent 阅读，Lab 按清单运行入口脚本，单独的说明文档无法直接执行。

```powershell
python -m splatshop.lab export '{"name":"extract-selected","destination":"build/packages"}' --approve
python -m splatshop.lab install '{"source":"build/packages/extract-selected"}' --approve
```

导出要求目标不存在。安装校验脚本哈希并创建本地版本，不执行包内脚本。哈希可检测意外改动，无法证明作者可信。外部编排程序也能通过 `from splatshop.lab import Lab` 调用同一流程。`Lab(approve=callback)` 的回调需对具体提案明确返回 `True`，默认拒绝执行和发布。SDK 的编辑操作沿用本机 MCP 的配对权限。

## 脚本与场景之间的文件约定

工作区为输出根目录下的 `splatshop-lab/`。`snapshots/<id>/` 保存一次导出的只读输入约定，`runs/<id>/` 保存 `spec.json`、`params.json`、`run.py`、`run.log`、进度状态与 `output/`。`skills/<name>/<version>/` 保存版本，`envs/` 保存可选环境。快照包含全部行，可能很大。清理前确认没有正在运行、等待审阅或准备续跑的任务依赖这些文件。

| 环境变量 | 内容 |
|---|---|
| `SPLATSHOP_INPUT` | 快照目录，含 `manifest.json` 和 `rows.bin` |
| `SPLATSHOP_OUTPUT` | 本次任务的独立输出目录 |
| `SPLATSHOP_PARAMS` | 本次参数 JSON 文件路径 |
| `SPLATSHOP_DEVICE`、`SPLATSHOP_MODEL` | `cpu` 或 `cuda` 以及可选模型标识，具体模型由脚本加载 |
| `SPLATSHOP_CHECKPOINT` | 续跑且存在断点时指向前一次的 `output/checkpoint.bin` |

`manifest.json` 的 `format` 为 `splatshop.rows.v1`。`count` 包含软删除行，行号从零开始。`layerToWorld` 是按行存储的 4×4 矩阵，用列向量相乘。每行按小端紧密排列，字节数为 `stride = 52 + 4 * shFloats`。

| 字节偏移 | 类型 | 含义 |
|---|---|---|
| 0 | 3 × float32 | 局部坐标 XYZ |
| 12 | 3 × float32 | 正的实际尺度 |
| 24 | 4 × float32 | 单位四元数 WXYZ |
| 40 | 4 × uint16 | 编辑器存储的 RGBA |
| 48 | uint32 | 位 0 表示已选，位 1 表示已删除 |
| 52 | `shFloats` × float32 | 按系数排列的 RGB 球谐数据 |

`views` 默认使用当前相机和绕目标左右各 120° 的两张图，默认 640×360。`yaw` 接受 0 至 12 个相对角度，宽高各为 32 至 2048。使用单视口彩色 3DGS 渲染。每个 `stem` 对应无界面 RGB PNG、`.depth.f32`、`.ids.u32` 和 `.mask.u8`。各缓冲区以左上为起点逐行排列。`worldToCamera` 使用右、下、前为正的相机坐标，`K` 对应像素中心。深度取贡献最大的高斯的相机 Z，ID 取该高斯的原始行号，选中的像素掩码为 255。无效像素的深度和掩码为零，ID 为 `0xffffffff`。半透明混合像素只记录一个主要贡献者。

脚本结束前需写入 `output/result.json`。可选 `metrics` 最多含 32 个有限数字，键以英文字母开头，仅含英文字母、数字和下划线，最多 48 个字符。

| `kind` | 脚本还需输出的文件 |
|---|---|
| `analysis` | 无需候选，例如 `{"kind":"analysis","metrics":{"rows":123}}` |
| `selection` | `candidate.bin` 每个输入行一个字节，只允许 0 或 1，软删除行必须为 0 |
| `layer` | `candidate.bin` 复用行布局和球谐阶数，可改变行数。编辑器先验证整层，再交换显存并保留可撤销的旧层 |

编辑器的 `experiment_snapshot` 生成含 `stamp` 的快照。`experiment_apply` 验证会话、图层、行版本、内容、变换和选区，Lab 始终把写回放入可审阅事务。`experiment_session` 用于检查审阅票据是否属于当前编辑器实例。重启编辑器后仍可查询任务和运行 Skill，需要重新导出快照才能对新场景写回。`preview` 期间避免其他编辑，票据过期时助手会拒绝继续操作。

## 长任务和恢复

`timeout` 默认 300 秒，最多 86400 秒。`threads` 设置常用计算库的线程数。`max_bytes` 默认 1 GiB，监督进程定期检查日志和输出文件大小。同一工作区一次只允许一个标为 CUDA 的实验使用第 0 张 GPU。预算不限制全部系统资源，显存仍由脚本和编辑器共享。外部脚本支持独立训练环境，项目未内置训练或生图服务。

脚本可定期替换 `output/progress.json`，例如 `{"fraction":0.45}`。需要恢复时，脚本自行写入并读取断点。失败、超时、取消或超过 30 秒没有心跳时，可以用 `/lab resume {"job":"JOB","timeout":1800,"model":"next"}` 创建关联的新任务，再次审批。没有断点的任务从头执行。`model` 仅传递给脚本。切换助手提供方或聊天模型在 AI Assistant 设置中完成。`/lab list` 可找回任务号，`/lab cancel {"job":"JOB"}` 请求取消。

## Truck 回归

按[构建与模型路径说明](architecture.md#用一个目标做回归)运行 `check_truck`。默认脚本走纯 Python CPU 路径。设置 `SPLATSHOP_TEST_DEVICE=cuda` 并将 `SPLATSHOP_LAB_PYTHON` 指向已有 NumPy 和 CUDA 版 PyTorch 的环境，可验证 GPU 路径。[测试](../../tests/editor/truck_lab.py)使用[已知的世界坐标包围盒](../../examples/mesh_proxy/truck.json)，比较原生实现和[外部脚本](../../examples/lab/select_boxes.py)的选区，保存技能，在新的助手会话中复用，检查三视角深度、行号和掩码，再试改整层并撤销。模型请求走本机固定回复，审批和面板使用独立测试宿主。图像与报告保存在 `build/editor-lab-results/`。

该目录中的 `choose-boxes.zip` 是测试通过后导出的 Skill。解压后把 `choose-boxes` 文件夹交给上文的 `install` 命令。默认五个包围盒仅适用于按预设变换放置的 Truck。处理其他场景时，通过 `params.boxes` 传入新的世界坐标范围。测试开启 CUDA 时，还会用 CPU 复跑脚本并比较完整的选区掩码。
