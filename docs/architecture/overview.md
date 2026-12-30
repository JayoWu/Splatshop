# Splatshop 扩展指南

场景、GPU 对象和编辑历史归编辑器主线程所有。外部客户端使用公开的编辑操作，耗时计算在进程外完成。新增功能时，先确定谁持有状态、谁能批准写入，再决定入口。

| 新功能 | 接入位置 | 对外接口 | 验收 |
| --- | --- | --- | --- |
| 查询、选区、颜色、图层等编辑 | [原生命令](editor-command.md) | Editor API 注册一次，MCP 和助手从同一份目录取定义，Python 通过 `Editor.call` 调用 | 操作前后状态、无变化、撤销和重做一致 |
| Gaussian 渲染器 | [后端注册表](render-backend.md) | `render_set.renderer` 和 `editor_state.render.backends` | 可用性、切换、错误无副作用、实际帧与深度 |
| 重复执行的一组操作 | [Skill](skill.md) | Python 工作流或私有助手的版本化技能 | 复用、审批、预览、取消、回滚 |
| 数据集分析、训练或重建算法 | [Lab Provider](provider.md) | 能力名、输入资产版本或快照、提供者与资源预算 | 产物校验、取消、续跑、过期检查 |
| 面板布局、鼠标拖动、每帧高亮 | 原生 GUI、输入控制器、渲染循环 | 需要自动化时提取有明确结果的领域操作 | 帧率、输入语义、一次拖动一条历史 |

## 从请求到场景

1. 外部 Codex 经 [stdio 桥接](../../scripts/splatshop_mcp_bridge.py) 连接带令牌的本机 HTTP 服务。Python SDK 可直接使用 HTTP，内置助手使用私有管道。[协议层](../../src/mcp/Protocol.cpp) 和助手共用 [Editor API](../../src/editor/EditorApi.cpp)，不复制编辑算法。
2. [EditorRuntime](../../src/editor/EditorRuntime.cpp) 提供事务和原生异步任务。一次事务只组合白名单中的同步可撤销命令。原生任务目前处理代理构建和可选的 GaussianSelector 预览。
3. 内置助手按需取得工具定义，C++ 会话再次检查本轮可用的操作。写入和图像共享按助手规则审批。外部 MCP 客户端有自己的授权边界，不经过内置助手的确认框。
4. Lab 使用独立工作进程和文件产物。读取已注册资产可脱离编辑器运行。场景输入通过 `experiment_snapshot` 导出。结果需要修改场景时，先核对输入版本，再经 `experiment_apply` 和可撤销事务预览。分析报告无需修改场景。

## 接口约定

开发 Agent 新增功能前先查[工具注册规范](../mcp/development.md)，其中包括 C++ 注册示例、权限分组、助手路由和实际调用验收。

- [原生工具契约](../../scripts/mcp_contract.json) 记录权限分组、资源、事务和任务白名单。完整版本有 70 个工具、5 个资源。关闭 GaussianSelector 后有 67 个工具、4 个资源。`lab_experiment`、助手路由和 Skill 属于私有能力，不计入公开工具。
- 注册函数只能声明元数据和回调。`--mcp-catalog` 在初始化窗口和 GPU 前运行。工具参数采用封闭对象，写清单位、坐标原点、图层范围、失败条件、只读和破坏性标志。
- 增加操作时同步 [路由](../../scripts/ai_assistant/tool_router.py)、[审批](../../src/ai_assistant/Session.cpp)、契约和测试。新增图片工具还要检查 `isImageCapture`。通用 SDK 调用已支持结构化结果，图片经内容块返回。
- 新算法优先作为同一能力下的 Provider。当前内置能力仅检查数据集、文件和高斯快照。实际训练或重建需要另外实现提供者、依赖环境和输出校验。

[验证流程](testing.md) · [MCP 用法](../mcp/usage.md) · [已有目录分层](../editor/architecture.md) · [内置助手](../ai_assistant/usage.md)
