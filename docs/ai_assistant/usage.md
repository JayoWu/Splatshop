# AI Assistant

[中文指南](#中文指南)

Open **AI Assistant** on the Windows editor menu or run the following from the repository root.

```powershell
.\build\Release\SplatEditor.exe --ai-assistant "D:\models\scene.ply"
```

The panel requires Python 3.10+ on PATH or an absolute path to `python.exe` in `SPLATSHOP_PYTHON`. It uses the standard library. Keep `scripts/ai_assistant` and `python/splatshop` with the application. Opening the panel alone starts no model request.

### Local selection skills

With Auto tools enabled, type `/skills` to list registered planners or `/skill current` to review the selected Gaussians. For a centered subject with a known ground plane, try `/skill depth {"ground_z":0}`. These commands run through the private worker without a provider, key, HTTP listener or MCP build. They are omitted from later chat context. The default preview restores the scene. Add `"mode":"select"` or `"mode":"isolate"` to request a persistent edit. Review the approval before proceeding.

### Task Manager

Open **Tasks** or launch with `--tasks`. Select one visible, unlocked 3DGS layer. On **Selection reviews**, choose **Depth** with the calibrated world-space **Ground Z**, or **Current selection** for an existing selection. Choose **Preview** and **Start task** for a local dry run. **Select** keeps the checked selection. **Isolate** asks before hiding the other Gaussians. An assistant selection skill opens the same panel automatically.

- Compare **Original**, **Candidate** and **Result** at the same angle. Click a thumbnail to switch angles and hover over the larger image to inspect it. The percentages show projected centers in frame, grid coverage and valid scene depth inside the mask. Check the subject and its boundaries visually.
- **Pause** holds the next step. **Resume** checks for scene changes. **Take over** ends automation and restores temporary edits and the camera when still valid. At the isolation prompt, **Take over selection** replays only the verified boxes for manual editing, keeping the background.
- **Undo task** checks the accepted edit ID against the latest history entry. A newer edit blocks it. The last four reviews are held in memory. **Clear** in AI Assistant also clears these reviews. Closing the last of the two panels stops active work.
- **Background jobs** lists native editor jobs and supports cancellation where available. Pause and takeover apply to embedded selection reviews. External Python scripts can receive their own progress callbacks.

### Providers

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

Replies appear as text arrives. Scroll up to read earlier messages and return to the bottom to follow the reply. **Stop** preserves any partial answer as **Assistant (incomplete)**. The panel excludes interrupted exchanges from later prompts. Compatible endpoints that return a single JSON response display the complete answer at once.

The model receives the current prompt, up to five completed exchanges, tool definitions and results. Read-only state may include layer names, bounds, transforms, camera and selection data. **Allow once** authorizes the displayed action. A selection skill can request a bounded batch of observations and temporary edits. The prompt indicates whether the candidate images will be shared. Image requests require a vision-capable model. The panel hides for capture. Other viewport overlays may remain visible. **Reject** ends that request. **Stop** interrupts the worker and leaves completed actions in place. **Clear** removes the local conversation and closes the connection. **Forget** clears the typed key for that provider. An environment key remains available to the official provider. Changing a custom URL clears its typed key. No API keys are saved by the panel.

### Select an object by appearance

Select one loaded, unlocked static Gaussian layer in standard single-view 3DGS. Close Camera Studio and Mesh Proxy, then frame the object clearly. Use **Auto tools** with an image-capable model that supports tool calls. **Look at view** and **Preview object** fill in sample prompts. Review the text and press **Enter**.

Try “Select the truck and remove the background.” The assistant requests a viewport image, places foreground and background seeds, and requests another image to inspect the green GaussianSelector preview. Review each **Allow once** prompt. Check the wheels, ground and occluders before applying. A new preview replaces the seeds. A single view can miss hidden surfaces or include nearby scenery.

For recognized selection requests the worker offers registered planners as `preview_skill_*` functions. The image-based GaussianSelector path can also review the applied foreground with `review_selection_views`. Both use the [same selection workflow](../editor/vision.md). The model receives three candidate images after authorization. A single-use token binds the next request to that preview. Before applying, the worker verifies the layer, selection, cameras and projected masks again. Background removal requires separate approval. Check wheels and ground contact visually. Older hosts without the task protocol retain the two-view review.

## Local experiments

Use `/lab capabilities`, `/lab providers` and `/lab assets` to discover local computation. Run `/lab compute` with a registered asset or snapshot ID. Review the resolved provider, version and resource limits before approving. These operations are private to Lab. See [provider contracts and examples](../architecture/provider.md).

Enable `SPLATSHOP_LAB=1` and set `SPLATSHOP_MCP_OUTPUT_ROOT` to a dedicated, existing directory. Use `/lab`, `/skills` and **Task Manager → Experiments**. Review the source and parameters before approving. Scripts have your user permissions and can continue running after you close the panel. [Workflow, environment and data format](../editor/experiments.md)

## 中文指南

从仓库根目录启动 Windows 版编辑器，点击顶部 **AI Assistant**。也可以使用上方启动命令，替换为自己的模型路径。需要 Python 3.10 或更高版本，无需额外安装 Python 包。找不到 Python 时，用环境变量 `SPLATSHOP_PYTHON` 指向 `python.exe`。中文字体默认使用微软雅黑，可通过 `SPLATSHOP_FONT` 指定包含中文字形的字体文件。

在 **Auto tools** 模式输入 `/skills` 查看本地技能。输入 `/skill current` 检查已有选区，或在已知地面高度为零的场景输入 `/skill depth {"ground_z":0}`。这些命令不会发给模型，也不会作为下一轮对话的历史。可在未登录、未启动 MCP 的情况下使用。保留程序目录中的 `python/splatshop/` 和 `scripts/ai_assistant/`。

需要让助手创建 Python 工具时，先按 [Lab 实验指南](../editor/experiments.md) 配置独立输出目录并启用 `SPLATSHOP_LAB=1`。输入 `/lab` 查看命令，在 **Task Manager → Experiments** 查看本地技能和实验。请核对脚本和参数，获准的脚本使用当前用户权限，关闭助手后仍可继续运行。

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

发送普通对话会把问题、最近五轮已完成的对话、工具描述和调用结果交给所选服务。只读工具可以自动读取图层名、包围盒、相机、选择状态等。普通工具按次确认图像请求和写操作。选区技能按界面显示的范围授权一组临时操作，另行确认保留编辑。视口截图会隐藏助手面板，可能包含其他编辑器叠加界面。`depth_capture` 返回场景深度图，可选数值深度。接收图像的模型需要支持视觉输入。**Reject** 拒绝当前请求，**Stop** 停止本轮后续调用，已执行的操作会保留。**Clear** 清空本地对话，**Forget** 清除对应输入框的密钥，环境变量仍由系统管理。更换自定义地址会清除原地址的密钥。助手不会把输入的密钥保存到项目或配置文件。

### 任务管理面板

点顶部 **Tasks**，或用 `--tasks` 启动。助手调用选区技能时也会自动打开面板。**Selection reviews** 可以离线运行。先选中一个已加载、可见、未锁定的静态高斯图层。用对齐过地面的 Truck 场景时，选 **Depth**、**Ground Z = 0**、**Preview**，点击 **Start task**。其他场景需要填写实际地面高度。已有选区可以选 **Current selection**。

- **Original / Candidate / Result** 分别显示原始、候选和隔离结果。点击缩略图切换视角，悬停在大图上放大。三项指标分别表示中心投影入画比例、网格覆盖率和掩码内有效深度比例。几何检查通过后仍需核对车轮、车底和地面。
- **Pause / Resume** 在步骤间暂停和继续。暂停期间场景改变会中止续跑。**Take over** 停止自动操作并尝试恢复临时编辑和相机。选择 **Isolate** 后，在去背景确认时也可点 **Take over selection**，只保留复核过的盒选结果，背景不变。
- **Undo task** 只撤销仍位于历史栈顶的该次编辑。预览不会产生撤销记录。最近四次复核图仅保留在内存中，助手的 **Clear** 会一并清空。关闭助手和任务面板两个窗口会停止当前任务。
- **Background jobs** 显示编辑器原生后台作业，可取消支持取消的作业。暂停和接管适用于内置选区任务，独立运行的 Python 脚本可以通过回调获取自己的进度。

### 使用计算能力

启用本地实验后，使用 `/lab capabilities`、`/lab providers` 和 `/lab assets` 查询已配置的能力、实现和输入。用 `/lab compute` 指定资产版本或快照 ID，核对实际执行代码与预算后批准。文件登记和外部实现目录由本地主机管理。[接入示例](../architecture/provider.md)

### 看图选物与去背景

选中已加载、可见且未锁定的静态 3DGS 图层，切到标准 3DGS 单视图，关闭 Camera Studio 和 Mesh Proxy。把目标放到画面中央，选择支持图片和工具调用的模型，使用 **Auto tools**。**Look at view** 和 **Preview object** 会填入示例，按回车才发送。

- 想先检查识别效果，可以输入“选中这辆卡车，只预览，先不要应用”。助手请求共享视口，按画面在目标和周围环境上布点，再请求查看绿色预览。每轮重新预览都替换之前的种子。
- 要去掉环境，可以输入“选中这个车，把周围环境删掉”。核对绿色区域是否覆盖车身和轮胎，留意路牌、围栏和地面。预览不准确时点 **Reject**，换角度或调整种子再试。单视图无法保证遮挡部分选得完整。
- 助手可以使用注册的选区技能生成候选，也可以先调用 GaussianSelector，再用 `review_selection_views` 检查已应用的选区。允许多视角复核后，编辑器暂时转动相机，在原视角及左右各 120° 获取图像、深度和选区投影，随后恢复相机。授权框会说明这次是否将三张候选图发给模型。
- 确认时，助手用一次性凭据重新核对图层、选区标识、相机和投影。去背景前的事务确认框会列出保留和软删除数量。验收失败时撤回仍然有效的试改。若有更新的编辑，程序会停止自动回滚。按一次 **Ctrl+Z** 可撤销已完成的去背景事务。详见[选区技能](../editor/vision.md)。

### 批量编辑与任务

助手可使用 [Editor API 的事务与后台任务](../editor/usage.md)。批量编辑前，确认框会列出每条操作及参数，允许一次即执行整批。每个子操作都需先加载其定义。视觉选区流程会单独确认预览、应用和保留选区，禁止借助事务或后台任务绕过检查。已启动的任务可在 **Dev → Editor jobs** 查看和取消。

### 流式输出和连续对话

- 回答随文字到达逐步显示。向上滚动可以阅读历史消息，回到底部后继续自动跟随。点 **Stop** 或遇到断流时，已显示的文字会标为 **Assistant (incomplete)**，后续提问不会带入这条未完成的对话。已经执行的编辑操作会保留。
- 连续对话复用本地 Python 工作进程。API 服务允许时会复用 HTTP 连接。若自定义服务直接返回完整 JSON，面板会一次性显示回复。服务明确拒绝流式参数时，助手会改用普通请求重试一次。中途断流不会自动重发。
- Codex 会保留本地 app-server。工具列表和历史一致时复用隔离的临时线程，只发送新问题。切换工具集或最近五轮对话窗口发生滑动时，会重建线程并带入最近的完整问答。
- 关闭面板、切换模型或工具模式会释放连接，已显示的对话仍保留。更换服务、地址、协议、密钥或点击 **Clear** 会同时清空对话。新请求会按需重新连接。工具调用和图片仍按原有流程逐次确认。

需要保存工程、导出 PLY、保存相机轨迹或录制 AVI 时，启动前请设置独立的输出目录 `SPLATSHOP_MCP_OUTPUT_ROOT`。已有文件不会被覆盖。可用 `depth_pick` 查询当前单视图中的三维坐标。[参数和示例](../mcp/usage.md#工程图层与选区编辑)

## Implementation and tests

The panel indexes the registry once. The local worker retrieves schemas by name through a private pipe and caches each definition for the turn. The two assistant-only helpers (`find_editor_tools` and `call_editor_tool`) keep the initial function list small across Codex, Responses and Chat Completions. A group lookup returns schemas without running editor code. An indirect call must refer to a tool discovered in this turn. The panel displays the real operation and arguments and applies its usual consent rules. External MCP clients still see the full registry. A lookup can add a model round trip when a request falls outside the local shortcuts.

The Windows panel calls the shared [Editor API](../editor/usage.md) on the render thread. External MCP access stays opt-in. The panel needs neither an HTTP listener nor a pairing token. Set `SPLATSHOP_MCP_ASSET_ROOT` for imports and `SPLATSHOP_MCP_OUTPUT_ROOT` to an existing output directory for project saves, PLY exports, camera paths and AVI recordings. Both are opt-in. Existing outputs are never overwritten. Direct tool calls require confirmation for writes and image captures. Selection reviews request scoped access as described above. For a transaction it displays all commands and asks once for the whole batch. These prompts govern its own calls only.

One Python worker serves consecutive turns over private pipes. A Windows job object terminates the worker and its Codex child on cancellation, disconnect or reset. [Codex app-server](https://developers.openai.com/codex/app-server/) manages authentication. It must confirm isolated dynamic tools before receiving a prompt. The client reuses the ephemeral thread only while the tool definitions, instructions and completed history match. Otherwise it unsubscribes and starts a fresh thread on the same server. API providers use HTTP keep-alive and [streamed responses](https://developers.openai.com/api/docs/guides/streaming-responses/). The client waits for complete [function calls](https://developers.openai.com/api/docs/guides/function-calling/) before submitting any operation. API keys stay out of command arguments, URLs and diagnostic messages.

The Windows panel and MCP have independent build switches. Both default to ON. Set `SPLATSHOP_ENABLE_MCP=OFF`, `SPLATSHOP_BUILD_MCP_TESTS=OFF` and `SPLATSHOP_BUILD_EDITOR_TESTS=ON` to test the assistant without the HTTP library. The following tests use mock providers and local fixtures.

```powershell
cmake -S . -B build -DSPLATSHOP_BUILD_EDITOR_TESTS=ON -DSPLATSHOP_BUILD_MCP_TESTS=ON
cmake --build build --config Release --target SplatEditor assistant_tests assistant_skill_session assistant_prompt_tests mcp_tests
ctest --test-dir build -C Release -R "assistant_|mcp_protocol" --output-on-failure
```

For a GPU check using the original Truck iteration 30,000 PLY, build the optional ImGui test host. It runs the production task panel in a hidden OpenGL context and writes the review images and a report to the chosen results directory.

```powershell
cmake --build build --config Release --target assistant_task_panel
$env:SPLATSHOP_PANEL_TEST_HOST = (Resolve-Path build/Release/assistant_task_panel.exe).Path
$env:SPLATSHOP_SKILL_RESULTS = Join-Path (Get-Location) "build/truck-panel-results"
python -B tests/editor/truck_skills.py "D:\models\truck\point_cloud\iteration_30000\point_cloud.ply"
```

With Codex CLI installed, run `python -B tests/ai_assistant/codex_loopback.py` from the repository root. This optional test uses a temporary Codex home, mocked sign-in and a local Responses endpoint to verify real app-server streaming, thread reuse, tool changes and JPEG delivery without submitting a live model request.
