# 通过 MCP 控制 Splatshop

Agent 可以先读场景、检查视口，再调用编辑操作。GPU 和界面状态始终由编辑器主线程处理。这个实现借鉴 LichtFeld Studio 的工具注册、状态资源和本机桥接方式，工具名称和参数由 Splatshop 定义。

## 快速开始

1. 在仓库根目录按 [编译说明](../../README.zh-CN.md#编译与启动) 构建 Release。桥接脚本使用 Python 3.10 以上的标准库。
2. 已有场景时，在该窗口中选择 **Dev → MCP / Agent control → Start local MCP**。也可在根目录运行 `.\build\Release\SplatEditor.exe --mcp`，在命令末尾追加模型路径。
3. 用 Codex 打开此仓库并新建会话。[项目配置](../../.codex/config.toml) 只在受信任的项目中生效，见 [Codex MCP 配置说明](https://developers.openai.com/codex/mcp/)。支持 [`.mcp.json`](../../.mcp.json) 的客户端可直接从根目录启动。其他客户端可将命令设为 `python`，参数设为 [桥接脚本](../../scripts/splatshop_mcp_bridge.py) 的绝对路径。
4. 向 Agent 发出以下指令。

> 请使用 splatshop MCP 读取场景，告诉我有哪些图层和哪个图层处于选中状态，然后返回一张当前视口图像。先不要改变场景。

普通启动不监听端口。工具发现只调用 `SplatEditor --mcp-catalog`，不会创建窗口。首次读取实时状态或调用操作时，桥接脚本优先连接已启用 MCP 的实例。未找到时会启动带 `--mcp` 的编辑器。**已有窗口但没有打开 MCP 时可能启动另一个窗口**。只想连接现有窗口时，在脚本参数后加 `--no-launch`。退出 Agent 后编辑器会保留，方便继续编辑。在 **Dev** 中可以查看请求数、最近调用和停止服务。停止服务后如需防止新客户端自动启动，请使用 `--no-launch` 或禁用项目中的 MCP 服务。

## 操作示例

### 选中 Truck 并构建 Mesh Proxy

先执行下列命令，路径改为自己的 Truck 第 30,000 轮训练结果。这个预设会对齐场景并载入车身和四个轮胎区域。普通 PLY 没有这样的物体语义，盒子需按实际场景设置。

```powershell
$ply = 'E:\CloudPointTest\data\models\truck\point_cloud\iteration_30000\point_cloud.ply'
.\build\Release\SplatEditor.exe --mcp --mesh-proxy-box examples/mesh_proxy/truck.json $ply
```

> 读取 Mesh Proxy 的五个盒子及选中数量。先保留原始参数，把第一个盒子绕 Z 轴旋转 15 度，其他盒子保持不变，给我看截图。随后恢复原参数，以 64 的分辨率和 0.42 的不透明度阈值构建代理。等预览就绪后让车身弯曲 -0.6 弧度，打开线框，截图给我看。保留预览，先不要创建新图层。

操作顺序如下。工具参数以 `tools/list` 返回的 schema 为准。

| 步骤 | 工具 | 参数或检查 |
|---|---|---|
| 读状态 | `mesh_proxy_state` | 保存 `boxes` 和 `active`，确认选中数量 |
| 调整盒子 | `mesh_proxy_boxes` | 提交完整 `boxes` 数组，中心为世界坐标，尺寸为局部三轴完整边长，旋转为 XYZ 角度。索引从 0 开始 |
| 预览 | `viewport_capture` | `{"maxSide":1280}` 返回包括界面的 JPEG，仅捕获本程序的视口 |
| 构建 | `mesh_proxy_build` | `{"source":"boxes","resolution":64,"opacity":0.42}`。另支持 `selection` 和 `layer`，切换来源前需先丢弃盒选 |
| 检查 | `mesh_proxy_state` | `phase=building` 时轮询，等到 `phase=preview` 且 `ready=true`。若退回 `boxes` 或 `idle` 请读取 `message` |
| 形变 | `mesh_proxy_preview` | `{"bend":-0.6,"wireframe":true}`。只更新提供的字段，弯曲和扭转使用弧度 |
| 收尾 | `mesh_proxy_finish` | `action` 可为 `edit_boxes`、`reset`、`discard` 或 `keep`。最后一项创建可撤销的新图层并隐藏原图层，工程仍需另行保存 |

### 其他工具

| 工具 | 能做什么 |
|---|---|
| `editor_state` | 查询图层 ID、类型、数量、加载进度、相机、渲染与历史。使用当前实例返回的 ID |
| `scene_import` | 在限定目录内按相对路径追加 PLY、OBJ 或 TSOG。等到 `loading=false` 再操作 |
| `layer_set`、`history_step` | 选择图层、控制可见性、设置三行四列的局部仿射变换。变换、应用选区与保留代理可撤销或重做 |
| `camera_set` | 按 `frameLayer` 对准图层，或设置 `target`、`radius`、`yaw`、`pitch`。相机角度使用弧度 |
| `camera_studio` | 打开或关闭面板、添加当前视角为关键帧、播放、暂停或跳转。至少两个关键帧才能回放 |
| `render_set` | 切换 `3dgs`、`perspective`、`sort_free`，设置网格、坐标轴和高斯尺寸 |
| `tsog_playback` | 按图层 ID 快进、暂停、播放、调速和循环，时间单位为秒 |
| `selector_preview`、`selector_state`、`selector_finish` | 在单视图标准 3DGS 中提交矩形 ROI 和前景、背景种子，轮询后应用或取消。坐标以视口左上角为原点，归一化到 0–1，笔刷半径用原始视口像素。应用后可用 `mesh_proxy_build` 的 `selection` 来源 |

只读资源有 `splatshop://scene/state`、`splatshop://camera/state`、`splatshop://render/state`、`splatshop://mesh-proxy/state` 和 `splatshop://selector/state`。关闭 GaussianSelector 构建选项时，最后一项和三个选区工具会自动省略。

## 连接和权限

- 默认端点为 `http://127.0.0.1:45678/mcp`。HTTP 使用 JSON 响应和 Bearer 令牌，拒绝携带浏览器 Origin 的请求，GET 不提供事件流。输入限制为 256 KiB。实现参考 [MCP 传输规范](https://modelcontextprotocol.io/specification/2025-11-25/basic/transports)。
- 首次启动服务会生成本机配对令牌。Windows 存在 `%LOCALAPPDATA%\Splatshop\mcp.token`，Linux 存在 `~/.config/splatshop/mcp.token`。同一用户的桥接脚本会自动读取。不要提交或分享令牌。可以给编辑器和客户端设置相同的 `SPLATSHOP_MCP_TOKEN`，使用 32–256 个字符的高熵令牌。
- `SPLATSHOP_MCP_PORT` 覆盖默认端口，多个实例各用不同端口。`SPLATSHOP_EXECUTABLE` 可指定编辑器可执行文件。桥接脚本启动程序时使用仓库根目录作为工作目录。
- 默认不允许通过 MCP 读入模型。要启用，在**启动编辑器之前**设置 `$env:SPLATSHOP_MCP_ASSET_ROOT = 'E:\CloudPointTest\data\models'`。此时可传 `{"path":"truck/point_cloud/iteration_30000/point_cloud.ply"}`。仅使用可信模型。项目文件与可能引用其他文件的 glTF/GLB 仍通过界面打开。
- 获得访问权的客户端可以读取视口、改变当前场景和提交选区。当前工具集不提供任意 Python、Shell、文件覆盖、删除图层或保存工程的操作。超时后先读状态，避免重复执行写操作。

## 编译与测试

```powershell
cmake -S . -B build -DSPLATSHOP_ENABLE_MCP=ON -DSPLATSHOP_BUILD_MCP_TESTS=ON
cmake --build build --config Release --parallel 5 --target SplatEditor mcp_tests
ctest --test-dir build -C Release -R mcp --output-on-failure
.\build\Release\SplatEditor.exe --mcp-catalog
python tests/mcp/editor_smoke.py $ply
```

最后一行会打开独立测试窗口，使用临时端口和令牌，测试结束后关闭该测试进程。可在 PLY 后追加 TSOG、OBJ 和点云样例路径。报告和两张视口图像位于 `build/mcp-results/`。测试需要 GPU 及原版 Truck，未随仓库附带。

默认构建从 [cpp-httplib 0.28.0](https://github.com/yhirose/cpp-httplib/tree/v0.28.0) 下载单头文件并校验 SHA-256。离线环境可设置 `-DSPLATSHOP_HTTPLIB_DIR=包含httplib.h的目录`。同时关闭 `SPLATSHOP_ENABLE_MCP` 和 `SPLATSHOP_BUILD_MCP_TESTS` 即可省略此依赖。

## 新功能怎样接入

1. 业务模块提供可复用的控制方法和只读快照，例如 [Mesh Proxy 控制类型](../../src/mesh_proxy/Control.h)。避免业务代码依赖 MCP 或 HTTP。
2. 在 [src/mcp](../../src/mcp) 中为模块注册资源和工具，声明参数范围与副作用。可参考 [ProxyTools.cpp](../../src/mcp/ProxyTools.cpp)。`--mcp-catalog` 注册时没有编辑器实例，只有处理实际请求的回调才能访问实例。
3. [Protocol.cpp](../../src/mcp/Protocol.cpp) 使用注册时声明的 schema 校验参数。[Server.cpp](../../src/mcp/Server.cpp) 在网络线程接收和排队，渲染完成后主线程每帧处理一个请求。耗时任务返回状态，客户端通过查询跟进。
4. 为参数校验和异常路径补充 [协议测试](../../tests/mcp/protocol_tests.cpp)，为实际编辑流程补充 [端到端测试](../../tests/mcp/editor_smoke.py)。
