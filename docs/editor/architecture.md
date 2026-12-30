# 编辑器与自动化模块

新增功能请先看[扩展接入指南](../architecture/overview.md)，其中列出编辑命令、渲染后端、Skill、计算 Provider 的职责和[验收方法](../architecture/testing.md)。

内置助手和外部 Python 脚本共用任务代码。常规任务状态由各进程维护，Lab 的实验记录和技能版本持久化到工作区，C++ 编辑器主线程持有唯一的场景和编辑历史。普通 GUI 和渲染循环不需要经过 Python。外部 MCP 客户端仍可直接调用原生工具。

## 修改应该放在哪里

| 要修改的内容 | 入口 | 约束 |
|---|---|---|
| 交互、编辑算法或渲染 | `src/gui/`、`src/gaussian_selector/`、`src/mesh_proxy/`、`src/camera_studio/`、`src/render/` | 高频输入和 GPU 操作留在原生模块 |
| 可供多个入口调用的原生操作 | [operations](../../src/editor/operations)、[queries](../../src/editor/queries) | 使用 EditorApi 注册一次。目录枚举模式没有场景实例 |
| 参数、操作注册、事务和异步任务 | [editor](../../src/editor) | 只在主线程执行。只有能记录撤销动作的同步命令才可加入事务 |
| JSON 消息和图像编码 | [codec](../../src/codec) | 供私有管道和 MCP 共享，不启动服务器 |
| MCP 服务、JSON-RPC 与配对 | [mcp](../../src/mcp) | 复用操作目录，HTTP 线程排队，主线程执行 |
| 助手面板、授权、私有进程 | [ai_assistant](../../src/ai_assistant) | Session 处理用户决策，SkillSession 限制本轮可操作的图层、命令和复核票据 |
| 模型登录、对话、工具路由 | [scripts/ai_assistant](../../scripts/ai_assistant) | 将请求转换为技能或编辑器调用。本地实验逐次审批，模型参数无法授予执行权限 |
| 脚本、资源预算和技能包 | [Lab](../../python/splatshop/lab) | 独立进程按文件交换数据，持久化执行记录，编辑器只接收通过校验的候选 |
| 实验数据和预览 | [ExperimentTools](../../src/editor/operations/ExperimentTools.cpp) | 维护[快照格式与审阅约定](experiments.md)，在主线程检查来源版本和撤销历史 |
| 连接编辑器 | [transports](../../python/splatshop/transports) | 默认使用本机 HTTP，内置助手注入私有管道 |
| 提出选区 | [skills](../../python/splatshop/skills) | 接收观测和失败原因，返回候选范围。通过显式注册让助手与 CLI 发现策略 |
| 多视角试改与验收 | [runtime](../../python/splatshop/runtime) | 统一预览、选择和隔离，按签名重放，一次撤销恢复 |
| 任务进度 | [EditorJobs.h](../../src/gui/EditorJobs.h) | 在 **Dev → Editor jobs** 查看原生作业，关闭 MCP 仍可使用 |

## 共用的高斯编辑操作

工具栏、快捷键和 VR 直接调用 [C++ 选区操作](../../src/editor/selection/SelectionEdit.h)。内置助手通过私有管道调用 Editor API。Python SDK 默认使用本机 MCP，外部客户端也能直接发送 MCP 请求。两种协议都交给同一组 [Editor API 处理函数](../../src/editor/operations/EditTools.cpp)。审批、协议和交互状态留在入口层。

- 全选、清空、反选、删除、保留和恢复共用[逐行规则](../../src/editor/selection/SelectionRules.h)。先在所有目标图层计算改动掩码，确认可执行后再修改。全选和反选跳过软删除行。每次操作按每行一位保存改动位置，撤销与重做使用相同的掩码。
- Editor API 的盒选、球选、屏幕矩形和笔刷，以及 GaussianSelector 的最终应用，先计算各自的几何条件或模型结果，再交给相同的历史动作。无改动时保留重做分支。改变删除位才会更新内容版本和包围盒。
- 一次拖动期间的即时预览仍由交互工具负责。绘制颜色、变换、复制图层和永久压实不属于这组六项操作。永久压实会清理历史，软删除可以撤销。

## 以去背景为例

1. 用户可以在助手里调用本地命令、使用支持图像的模型，或从脚本调用 `Agent.run()`。SDK 用法参见[选区技能](vision.md)。
2. `current` 复用已有选区，`depth` 和 `box` 提出世界坐标盒。使用 GaussianSelector 时，模型先根据图像提供种子，应用后按当前选区进入统一复核。
3. 任务执行器核对原始视角及左右各 120° 的观察结果。预览结束后撤回临时修改。自然语言路径只在授权后将三张候选图返回模型，并将一次性凭据与该候选绑定。
4. 应用前重新检查初始选区标识、候选投影和相机。C++ 对助手发起的去背景事务单独请求批准。外部脚本显式选择 `mode="isolate"` 即授权这次编辑。
5. 修改完成后逐视角复查保留数量和投影。未通过检查时只丢弃仍有效的试改。若用户已做出后续编辑，旧票据失效，程序不会调用全局撤销来猜测需要回退的操作。

## 用一个目标做回归

目标是让 Truck 前景可以从任意入口隔离，用一次撤销恢复原场景，重做后仍然保留同一批高斯。预览、拒绝或失败时必须保留原有历史。Windows 上使用单独的测试构建目录，在常规依赖配置之外指定 Truck 模型路径。

```powershell
cmake -S . -B build/truck -DSPLATSHOP_BUILD_EDITOR_TESTS=ON -DSPLATSHOP_ENABLE_AI_ASSISTANT=ON -DSPLATSHOP_ENABLE_MCP=ON "-DSPLATSHOP_TRUCK_MODEL=E:/data/truck/point_cloud/iteration_30000/point_cloud.ply"
cmake --build build/truck --config Release --target check_truck
```

[check_truck](../../cmake/truck_tests.cmake) 顺序运行下列验收。每项启动自己的编辑器，使用临时端口和令牌，退出时关闭该进程。无需模拟鼠标键盘或使用云端账号。需要 CUDA 和可用的图形上下文。

| 验收 | 判据 | 结果目录 |
|---|---|---|
| [跨入口](../../tests/editor/truck_parity.py) | 固定五个包围盒。内置助手、SDK、原始 MCP 请求和混合调用逐行比较选中位、删除位、图层版本、撤销与重做深度。混合调用也覆盖原生按钮背后的函数 | `build/editor-selection-parity/` |
| [事务与任务](../../tests/editor/truck_sdk.py) | 检查失败回滚、重做保留、选择器和 Mesh Proxy 作业取消与重启 | `build/editor-sdk-results/` |
| [多视角任务](../../tests/editor/truck_skills.py) | 从深度估算范围，验证三视角复核、拒绝、接管、过期保护、一次撤销和相机恢复 | `build/editor-skills-results/` |
| [Lab 实验](../../tests/editor/truck_lab.py) | 测试脚本审批、跨会话查询、版本化技能、逐像素可见性、整层试改和过期保护。默认使用 CPU 脚本，可指定 CUDA | `build/editor-lab-results/` |

跨入口测试在真实会话中使用本机固定模型回复，审批仅放行与测试脚本一致的操作。五盒预设和深度估算分别验证执行一致性与自动选区，两者的前景数量可以不同。所有测试均不评估在线模型的语义识别质量。只有设置了 `SPLATSHOP_TRUCK_MODEL` 的目录会构建带测试入口的 `SplatEditorParity.exe`。清空该缓存项后重新构建即可得到常规编辑器。

## 编译边界

[editor.cmake](../../cmake/editor.cmake) 始终构建编辑器目录和核心调用路径。只有 [mcp.cmake](../../cmake/mcp.cmake) 依赖 HTTP 库。[ai_assistant.cmake](../../cmake/ai_assistant.cmake) 在 Windows 上独立控制助手。现有环境变量 `SPLATSHOP_MCP_ASSET_ROOT`、`SPLATSHOP_MCP_OUTPUT_ROOT` 为保持兼容继续用于文件操作授权。

```powershell
cmake -S . -B build -DSPLATSHOP_BUILD_EDITOR_TESTS=ON -DSPLATSHOP_BUILD_MCP_TESTS=ON
cmake --build build --config Release
ctest --test-dir build -C Release --output-on-failure

cmake -S . -B build/p2-no-mcp -DSPLATSHOP_ENABLE_MCP=OFF -DSPLATSHOP_BUILD_MCP_TESTS=OFF -DSPLATSHOP_ENABLE_AI_ASSISTANT=ON -DSPLATSHOP_BUILD_EDITOR_TESTS=ON
cmake --build build/p2-no-mcp --config Release
ctest --test-dir build/p2-no-mcp -C Release --output-on-failure
```

两套构建仍需工程常规的 CUDA、图形与模型解码依赖。运行内置助手时，保留仓库中的 `scripts/ai_assistant/` 和 `python/splatshop/`，从项目根目录启动。
