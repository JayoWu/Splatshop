# 给开发 Agent 的 MCP 工具注册规范

开发任务涉及新增功能时，先查 [Editor API 工具清单](../../scripts/mcp_contract.json) 和 [架构分工](../architecture/overview.md)。如果用户或 Agent 需要独立查询或执行这项操作，且现有命令无法表达它，就注册一个公开工具。把设计决定、调用示例和验证结果写进交付说明。

## 先确定接入位置

| 功能 | 做法 |
| --- | --- |
| 独立的场景查询、编辑命令 | 在 [Editor API](../../src/editor/EditorApi.h) 注册 `tool`，内置助手、Python 和外部 MCP 共用 |
| 可重复读取的状态快照 | 复用现有 `editor_state` 字段，或注册 `resource` 并在契约中登记 URI |
| 新渲染算法 | 在[渲染后端注册表](../architecture/render-backend.md)增加实现，沿用 `render_set` 和 `render.backends` |
| 现有操作的组合 | 优先用 [Skill](../architecture/skill.md)，需要整体撤销时检查事务支持 |
| 训练、重建等外部计算 | 使用 [Lab Provider](../architecture/provider.md)，限制输入、资源和产物。保持脚本执行、包安装和任意路径登记为宿主能力 |
| 面板布局、指针拖动、逐帧预览 | 保留原生交互。需要自动化时，提取目标明确、可复现的命令 |

## 1. 定义命令

先写出工具名、用途、输入、输出、权限、历史行为和失败条件。名称用稳定的英文小写下划线格式，例如 `layer_rename`。对图层使用 `editor_state` 返回的 ID。明确坐标原点、单位、图层范围和默认行为。描述里写出调用前提和后续验证方式，便于模型选择工具。

[注册入口](../../src/editor/operations/EditorTools.cpp) 的 `registerEditorTools` 汇总各模块。优先在已有的 `*Tools.cpp` 里添加同类命令。若新增模块，在 [EditorAccess.h](../../src/editor/EditorAccess.h) 声明注册函数，在汇总入口调用，并把新源文件添加到 [cmake/editor.cmake](../../cmake/editor.cmake)。[协议层](../../src/mcp/Protocol.cpp) 从同一目录枚举和分派工具。

### 最小示例

下面的 `layer_info` 仅用于说明注册方法，当前发行目录没有这个工具。已上线的只读范例可看 [selection_state](../../src/editor/operations/SelectionTools.cpp)。在 `registerEditorTools` 已定义 `const auto id=integer(0,2147483647);` 的位置之后，可以这样注册查询。

~~~cpp
r.tool("layer_info",
    "Read one layer by its id from editor_state. Returns the current layer snapshot.",
    object({{"id", id}}, {"id"}),
    [e](const Json& args) -> Json {
        return layerState(*layerById(*e, args));
    },
    true, false);
~~~

- [Schema.h](../../src/editor/Schema.h) 的 `object` 默认拒绝未声明字段，第二个参数列出必填项。使用 `integer`、`num`、`oneOf` 和 `arrayOf` 限定取值。跨字段约束、锁定、加载和场景状态由执行回调检查。
- 注册时 `e` 可能为空，`--mcp-catalog` 在窗口和 GPU 初始化前运行。只在回调内访问场景。复用 [layerById 和 layerState](../../src/editor/queries/SceneState.cpp) 等领域操作，所有场景访问在编辑器线程执行。
- 返回结构化 JSON 对象。参数无效或操作被拒绝时抛出明确错误，避免返回伪成功。文件输入输出遵守现有素材和输出目录约束。不要将令牌、主机绝对路径或工作进程日志塞进结果。

## 2. 同步契约、助手和权限

`tool` 的最后两个参数依次为 `readOnly` 和 `destructive`。将名称加入 [mcp_contract.json](../../scripts/mcp_contract.json) 的一个权限分组。

| 操作 | 参数 | 分组 |
| --- | --- | --- |
| 只读查询 | `true, false` | `readOnly` |
| 普通写入、修改设置、生成文件 | `false, false` | `writes` |
| 删除、覆盖、可能丢失编辑的操作 | `false, true` | `destructive` |

示例中的 `layer_info` 应加入 `readOnly` 和 [tool_router.py](../../scripts/ai_assistant/tool_router.py) 的 `GROUPS["layers"]`。常用意图可以增加 `HINTS` 及中英文路由测试。Auto 只预加载少量工具，其余定义按分组发现。Python 通过 `Editor.call` 通用调用，常用操作可加类型化方法。

检查 [Session.cpp](../../src/ai_assistant/Session.cpp) 的披露和审批路径。返回图片时还要更新 [isImageCapture](../../src/ai_assistant/Session.h)，使用 [消息编解码层](../../src/codec/Messages.cpp) 的 `_image` 约定，并验证拒绝共享的路径。外部 MCP 调用不经过内置助手的确认框，权限标记不能替代服务端校验。

### 写入和异步操作

- GUI 和 API 共用[原生编辑实现](../architecture/editor-command.md)。先校验全部输入，成功后提交一次历史，无变化时保留原撤销与重做栈。复用候选或异步结果前检查版本或签名。
- 只有可同步完成、支持撤销并通过回滚验证的命令，才加入 [transactionCommands](../../src/editor/Transaction.cpp) 和契约 `transactions`。测试中途失败、拒绝预览和重做分支恢复。
- 原生长任务要接入 [EditorRuntime](../../src/editor/EditorRuntime.cpp)、[Jobs](../../src/editor/Jobs.cpp) 和契约 `jobs`，覆盖启动、轮询、取消和过期。助手要求先披露子命令再发起组合调用。
- 可选模块要一起更新[桥接程序](../../scripts/splatshop_mcp_bridge.py)对可选工具和资源的判断，覆盖启用与关闭两种构建。

## 3. 验收后再交付

1. 对照 [test_contract.py](../../tests/architecture/test_contract.py) 检查注册、路由和互斥权限分组。公开目录有意增减时同步更新固定数量基线、[架构总览](../architecture/overview.md)、[测试说明](../architecture/testing.md) 和[使用文档](usage.md)。不要删除数量或权限断言来绕过错误。
2. 在 [test_catalog.py](../../tests/architecture/test_catalog.py) 检查参数、权限和可选模块。对同一工具增加成功、缺少必填字段、类型错误、未知 ID、额外字段的测试。写操作另测拒绝、零变化、撤销和重做。
3. 在已配置的 Release 构建目录运行以下命令。非默认目录应让 `SPLATSHOP_EXECUTABLE` 指向本次编译的程序。完整构建和独立 GPU 验收步骤见[验证流程](../architecture/testing.md)。

~~~powershell
python -B tests/architecture/test_contract.py
cmake --build build --config Release --parallel 4
ctest --test-dir build -C Release --output-on-failure
python -B scripts/splatshop_mcp_bridge.py --check
python -B scripts/verify_codex_mcp.py
~~~

4. 验证真实调用。先在隔离测试实例准备一个加载完成的图层。下面是示例工具实现后应能运行的 SDK 断言，使用已连接的 `editor`。

~~~python
before = editor.state()["scene"]
layer = next(x for x in before["layers"] if not x["loading"])
assert editor.call("layer_info", id=layer["id"]) == layer
after = editor.state()["scene"]
assert (after["undoSteps"], after["redoSteps"]) == (before["undoSteps"], before["redoSteps"])
~~~

5. 在新 Codex 项目会话核对 `tools/list` 的名称、参数和权限，再通过 MCP 实际调用新增工具。`verify_codex_mcp.py --live` 只抽查 `editor_state` 和 `experiment_session`。新增命令需要自己的调用断言。内置助手还要确认按名称和自然语言都能发现工具，拒绝执行后场景保持原状。

提交说明列出公开接口的变化、审批和撤销行为、实际执行过的测试，以及只做了目录核对或尚未验证的部分。
