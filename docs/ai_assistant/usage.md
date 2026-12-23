# AI Assistant

[中文指南](#中文指南)

Open **AI Assistant** on the Windows editor menu or run the following from the repository root.

```powershell
.\build\Release\SplatEditor.exe --ai-assistant "D:\models\scene.ply"
```

The panel requires Python 3.10+ on PATH or an absolute path to `python.exe` in `SPLATSHOP_PYTHON`. It uses the standard library. Keep `scripts/ai_assistant` with the application. Opening the panel alone starts no model request.

| Provider | Setup |
| --- | --- |
| Codex / ChatGPT | Install Codex CLI on PATH or set `SPLATSHOP_CODEX` to its executable. Select **Sign in with ChatGPT** to reuse an existing ChatGPT session or complete login in the browser. **Load models** checks the current session. Leave the model blank for the Codex default. |
| OpenAI / API key | Enter a key for this session or set `OPENAI_API_KEY` before launching the editor. This provider uses the OpenAI Responses API at `https://api.openai.com/v1`. Select a model with function calling. |
| Custom / Base URL | Enter a trusted API root such as `http://127.0.0.1:11434/v1`, select Chat Completions or Responses and enter a separate key if needed. The service must support tool calls. Only loopback allows HTTP. Other hosts require HTTPS. |

Use **Load models → Pick** or type a model ID directly if the service lacks `/models`. Select **Inspect scene** or type a question. **Enter** sends, **Shift+Enter** adds a line and **Ctrl+Enter** still sends. You can draft the next message while waiting. Drafts never send automatically. Open **Settings** to switch providers or models after sending.

The menu next to **Send** controls which editor tools the model receives on each turn.

| Mode | Behavior |
| --- | --- |
| **Auto tools** (default) | Start with up to eight editor tools matched locally to the request. Two helper functions let the model discover and call additional tools by group. |
| **Chat only** | Send conversation text without editor tools. Previous messages may still contain scene details. Choose **Clear** first for a fresh conversation. |
| **All tools** | Send every registered editor tool directly. Useful for models that struggle with grouped discovery. |

The model receives the current prompt, up to five completed exchanges, tool definitions and results. Read-only state may include layer names, bounds, transforms, camera and selection data. **Allow once** authorizes exactly the displayed change or viewport image. Image requests require a vision-capable model. The panel hides for capture. Other viewport overlays may remain visible. **Reject** ends that request. **Stop** interrupts the worker and leaves completed actions in place. **Clear** removes the local conversation. **Forget** clears the typed key for that provider. An environment key remains available to the official provider. Changing a custom URL clears its typed key. No API keys are saved by the panel.

## 中文指南

从仓库根目录启动 Windows 版编辑器，点击顶部 **AI Assistant**。也可以使用上方启动命令，替换为自己的模型路径。需要 Python 3.10 或更高版本，无需额外安装 Python 包。找不到 Python 时，用环境变量 `SPLATSHOP_PYTHON` 指向 `python.exe`。中文字体默认使用微软雅黑，可通过 `SPLATSHOP_FONT` 指定包含中文字形的字体文件。

1. **Codex / ChatGPT** 需要本机安装 Codex CLI。点击 **Sign in with ChatGPT** 会复用登录状态，未登录时会打开官方浏览器流程。已登录可直接点 **Load models** 和 **Pick** 选择模型。找不到 CLI 时，将 `SPLATSHOP_CODEX` 设为可执行文件路径。
2. **OpenAI / API key** 使用官方 Responses API。可在密码框输入密钥，或在启动前设置 `OPENAI_API_KEY`。请选择支持工具调用的模型。
3. **Custom / Base URL** 先填 API 根地址，例如 `http://127.0.0.1:11434/v1`，再选 Chat Completions 或 Responses 并填写该服务的密钥。仅本机回环地址允许 HTTP。非本机服务需要 HTTPS。自定义服务不会自动收到官方密钥。若服务没有 `/models`，直接填写模型 ID 即可。

输入指令后按 **Enter** 或点击 **Send** 发送，**Shift+Enter** 换行。原有的 **Ctrl+Enter** 仍可发送。等待回复时可以起草下一条消息，草稿不会自动发送。发送后连接设置自动收起，点击 **Settings** 可重新展开。

**Send** 旁的菜单控制本轮可用的工具。

| 模式 | 用途 |
| --- | --- |
| **Auto tools**（默认） | 在本地用中英文关键词和工具名匹配本轮请求，直接提供最多 8 个编辑器工具。短追问没有匹配时会参考上一条已完成的用户请求。其他工具可按组查找并调用。 |
| **Chat only** | 仅发送对话文字，禁止调用编辑器工具。历史消息仍可能包含场景信息，想从空白对话开始时先点 **Clear**。 |
| **All tools** | 直接提供当前版本的全部工具。模型不擅长分组查找时可以使用。 |

可试用以下指令。

- 列出场景中各图层的类型和数量，告诉我当前选中了哪个图层。
- 把相机对准选中的图层，然后关闭网格和坐标轴。
- 查看 Mesh Proxy 当前包围盒和选中的高斯数量，先不要构建代理。
- 把 TSOG 片段定位到 1.2 秒并暂停。

发送指令会把问题、最近五轮已完成的对话、工具描述和调用结果交给所选服务。只读工具可以自动读取图层名、包围盒、相机、选择状态等。每次写操作、视口截图和深度图请求都需要点 **Allow once**。视口截图会隐藏助手面板，可能包含其他编辑器叠加界面。`depth_capture` 返回场景深度图，可选数值深度。接收图像的模型需要支持视觉输入。**Reject** 拒绝当前请求，**Stop** 停止本轮后续调用，已执行的操作会保留。**Clear** 清空本地对话，**Forget** 清除对应输入框的密钥，环境变量仍由系统管理。更换自定义地址会清除原地址的密钥。助手不会把输入的密钥保存到项目或配置文件。

需要保存工程、导出 PLY、保存相机轨迹或录制 AVI 时，启动前请设置独立的输出目录 `SPLATSHOP_MCP_OUTPUT_ROOT`。已有文件不会被覆盖。可用 `depth_pick` 查询当前单视图中的三维坐标。[参数和示例](../mcp/usage.md#工程图层与选区编辑)

## Implementation and tests

The panel indexes the registry once. The local worker retrieves schemas by name through a private pipe and caches each definition for the turn. The two assistant-only helpers (`find_editor_tools` and `call_editor_tool`) keep the initial function list small across Codex, Responses and Chat Completions. A group lookup returns schemas without running editor code. An indirect call must refer to a tool discovered in this turn. The panel displays the real operation and arguments and applies its usual consent rules. External MCP clients still see the full registry. A lookup can add a model round trip when a request falls outside the local shortcuts.

The Windows panel calls the in-process [MCP registry](../mcp/usage.md) on the render thread. External MCP access stays opt-in. The panel needs neither an HTTP listener nor a pairing token. Set `SPLATSHOP_MCP_ASSET_ROOT` for imports and `SPLATSHOP_MCP_OUTPUT_ROOT` to an existing output directory for project saves, PLY exports, camera paths and AVI recordings. Both are opt-in. Existing outputs are never overwritten. The assistant asks for confirmation before each edit, viewport capture or depth image. These prompts govern its own calls only.

Each turn starts a Python worker connected by private pipes. A Windows job object terminates the worker and its Codex child on cancellation. [Codex app-server](https://developers.openai.com/codex/app-server/) manages authentication. It must confirm an ephemeral thread with isolated dynamic tools before a prompt is submitted. Versions without this experimental feature fail closed. The API providers use [function calling](https://developers.openai.com/api/docs/guides/function-calling/) with the same schemas. API keys stay out of command arguments, URLs and diagnostic messages.

Both `SPLATSHOP_ENABLE_MCP` and `SPLATSHOP_ENABLE_AI_ASSISTANT` default to ON. Disable the latter to omit the Windows panel while retaining MCP. The following tests exercise mocked provider requests and a loopback service with the compiled session and registry. They require no credentials.

```powershell
cmake -S . -B build -DSPLATSHOP_BUILD_MCP_TESTS=ON
cmake --build build --config Release --target SplatEditor assistant_tests assistant_prompt_tests mcp_tests
ctest --test-dir build -C Release -R "assistant_|mcp_protocol" --output-on-failure
```
