# 编辑器与自动化模块

内置助手和外部 Python 脚本共用任务代码。每个进程维护自己的任务状态，C++ 编辑器主线程持有唯一的场景和编辑历史。普通 GUI 和渲染循环不需要经过 Python。外部 MCP 客户端仍可直接调用原生工具。

## 修改应该放在哪里

| 要修改的内容 | 入口 | 约束 |
|---|---|---|
| 交互、编辑算法或渲染 | `src/gui/`、`src/gaussian_selector/`、`src/mesh_proxy/`、`src/camera_studio/`、`src/render/` | 高频输入和 GPU 操作留在原生模块 |
| 可供多个入口调用的原生操作 | [operations](../../src/editor/operations)、[queries](../../src/editor/queries) | 使用 EditorApi 注册一次。目录枚举模式没有场景实例 |
| 参数、操作注册、事务和异步任务 | [editor](../../src/editor) | 只在主线程执行。只有能记录撤销动作的同步命令才可加入事务 |
| JSON 消息和图像编码 | [codec](../../src/codec) | 供私有管道和 MCP 共享，不启动服务器 |
| MCP 服务、JSON-RPC 与配对 | [mcp](../../src/mcp) | 复用操作目录，HTTP 线程排队，主线程执行 |
| 助手面板、授权、私有进程 | [ai_assistant](../../src/ai_assistant) | Session 处理用户决策，SkillSession 限制本轮可操作的图层、命令和复核票据 |
| 模型登录、对话、工具路由 | [scripts/ai_assistant](../../scripts/ai_assistant) | 将请求转换为技能或编辑器调用。不得把模型参数作为本地代码执行 |
| 连接编辑器 | [transports](../../python/splatshop/transports) | 默认使用本机 HTTP，内置助手注入私有管道 |
| 提出选区 | [skills](../../python/splatshop/skills) | 接收观测和失败原因，返回候选范围。通过显式注册让助手与 CLI 发现策略 |
| 多视角试改与验收 | [runtime](../../python/splatshop/runtime) | 统一预览、选择和隔离，按签名重放，一次撤销恢复 |
| 任务进度 | [EditorJobs.h](../../src/gui/EditorJobs.h) | 在 **Dev → Editor jobs** 查看原生作业，关闭 MCP 仍可使用 |

## 以去背景为例

1. 用户可以在助手里调用本地命令、使用支持图像的模型，或从脚本调用 `Agent.run()`。SDK 用法参见[选区技能](vision.md)。
2. `current` 复用已有选区，`depth` 和 `box` 提出世界坐标盒。使用 GaussianSelector 时，模型先根据图像提供种子，应用后按当前选区进入统一复核。
3. 任务执行器核对原始视角及左右各 120° 的观察结果。预览结束后撤回临时修改。自然语言路径只在授权后将三张候选图返回模型，并将一次性凭据与该候选绑定。
4. 应用前重新检查初始选区标识、候选投影和相机。C++ 对助手发起的去背景事务单独请求批准。外部脚本显式选择 `mode="isolate"` 即授权这次编辑。
5. 修改完成后逐视角复查保留数量和投影。未通过检查时只丢弃仍有效的试改。若用户已做出后续编辑，旧票据失效，程序不会调用全局撤销来猜测需要回退的操作。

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
