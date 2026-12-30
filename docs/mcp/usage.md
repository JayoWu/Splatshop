# 通过 MCP 控制 Splatshop

完整构建提供 **70 个工具、5 个资源**。关闭 GaussianSelector 后为 67 个工具、4 个资源。运行 `python -B scripts/splatshop_mcp_bridge.py --check` 查看实际可执行文件，运行 `python -B scripts/verify_codex_mcp.py` 在新建的 Codex 项目会话中核对完整目录。桥接程序在转发第一条实时命令前，还会对照正在运行的服务检查所有定义。详见[验证与版本排查](../architecture/testing.md)。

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
| 收尾 | `mesh_proxy_finish` | `action` 可为 `edit_boxes`、`reset`、`discard` 或 `keep`。最后一项创建可撤销的新图层并隐藏原图层，可随后调用 `scene_save` 保存工程 |

### 在水晶球里预览 Truck

先在标准 3DGS 单视图中选中车身和轮胎，结束当前工具并关闭 Mesh Proxy、Camera Studio。可以把以下任务交给 Agent。

> 先保存当前相机和渲染设置。确认选区非空后，用 Crystal 水晶球只预览选中的高斯。自动拟合球心和半径，保持观察方向，把球放在画面中央。分别给我看 Studio 环境和关闭玻璃效果的截图，最后还原相机和渲染设置。保留选区和源图层。

1. 用 `editor_state` 保存 `camera` 和 `render`，确认图层加载完成。用 `selection_state` 检查 `selected`。如果需要展示整片可见场景，可将下方的 `selectionOnly` 设为 `false`。空选区开启此选项时，球内只剩环境。
2. 调用 `render_set`，传入以下参数。Crystal 保留球内高斯的原始位置，自动隐藏选区高亮。若要反演环拍场景，可改用 `natural`（保留自然轮廓）或 `glass`（折进玻璃球壳）。

```json
{
  "renderer": "inversphere",
  "inversphere": {
    "style": "crystal", "autoFit": true, "selectionOnly": true, "amount": 1,
    "floaterFilter": 0.5, "stretchLimit": 0.6,
    "glass": 0.65, "ior": 1.38, "dispersion": 0.22, "environment": "studio"
  }
}
```

3. `autoFit` 只在本次请求中生效，不能与 `center`、`radius`、`farDistance` 同传。它优先拟合选区，否则根据可见高斯估算范围。读取返回值的 `inversphere.center` 和 `inversphere.radius`，再用 `camera_set` 指定 `target` 和相机距离，省略 `yaw`、`pitch` 可保持朝向。默认视场角下的横向视口可先试球半径的 3 倍。[精确取景公式与参数表](../architecture/render-backend.md#微缩水晶球)
4. 用 `viewport_capture` 截图，再向 `render_set` 传 `{"inversphere":{"glass":0}}`，等下一帧后再截图。此时球面裁剪仍然生效。可单独传 `{"inversphere":{"environment":"dark"}}` 切换暗色环境，需将玻璃强度调回正值才能看到差异。
5. 用 `render_set` 还原保存的 `renderer` 和 `inversphere`，用 `camera_set` 还原 `target`、`radius`、`yaw`、`pitch`。预览不增加撤销记录。该后端仅提供彩色画面，屏幕选区、测量和深度查询需切回 `3dgs`。

### 其他工具

| 工具 | 能做什么 |
|---|---|
| `editor_state` | 查询图层 ID、类型、数量、加载进度、相机、渲染与历史。使用当前实例返回的 ID |
| `scene_import` | 在限定目录内按相对路径追加 PLY、OBJ 或 TSOG。等到 `loading=false` 再操作 |
| `layer_set`、`history_step` | 选择图层、控制可见性、设置三行四列的局部仿射变换。变换、应用选区与保留代理可撤销或重做 |
| `camera_set` | 按 `frameLayer` 对准图层，或设置 `target`、`radius`、`yaw`、`pitch`。相机角度使用弧度 |
| `camera_studio` | 打开或关闭面板、添加当前视角为关键帧、播放、暂停或跳转。至少两个关键帧才能回放 |
| `render_set` | 切换 `3dgs`、`perspective`、`sort_free`、[`inversphere`](../architecture/render-backend.md#微缩水晶球)，设置网格、坐标轴、高斯尺寸、反演或水晶球参数 |
| `tsog_playback` | 按图层 ID 快进、暂停、播放、调速和循环，时间单位为秒 |
| `selector_preview`、`selector_state`、`selector_finish` | 在单视图标准 3DGS 中提交矩形 ROI 和前景、背景种子，轮询后应用或取消。坐标以视口左上角为原点，归一化到 0–1，笔刷半径用原始视口像素。应用后可用 `mesh_proxy_build` 的 `selection` 来源 |

只读资源有 `splatshop://scene/state`、`splatshop://camera/state`、`splatshop://render/state`、`splatshop://mesh-proxy/state` 和 `splatshop://selector/state`。关闭 GaussianSelector 构建选项时，最后一项和三个选区工具会自动省略。

### 事务与后台任务

- `selection_inspect` 接收 `{"id":27}`，返回指定图层的选中和存活数量、相机参数、投影数、64×36 网格、覆盖率和选区标识 `signature`。投影包含被遮挡的高斯中心。使用标准 3DGS 单视图，先结束活动工具。
- `editor_transaction` 可选 `expectedSelection`（包含 `id` 和 `signature`）以及 `review:true`。有变化的试改会立即显示，返回 `reviewId`。将编号和 `action` 传给 `transaction_finish`，`accept` 保留，`discard` 回滚并恢复原重做分支。只允许处理最新的试改。[多视角检查和失败恢复](../editor/vision.md)

- `editor_transaction` 接收 `{"label":"重命名并锁定","commands":[{"name":"layer_rename","arguments":{"id":27,"name":"Truck"}},{"name":"layer_lock","arguments":{"id":27,"locked":true}}]}`。请先用当前图层 ID 替换示例中的 27。每批 1–32 个可撤销操作，完整校验后在编辑器线程执行，成功后可一次撤销。
- `job_start` 接收 `{"name":"mesh_proxy_build","arguments":{"source":"selection","resolution":64}}`，也支持 `selector_preview`。用 `job_list` 查看任务，向 `job_state` 或 `job_cancel` 传入返回的 `{"id":1}`，替换为实际任务编号。成功后需单独处理预览。
- [Python SDK、事务白名单和任务状态](../editor/usage.md)

### 工程、图层与选区编辑

启用 GaussianSelector 的版本共有 70 个工具和 5 个只读资源。内置 AI Assistant 与外部 MCP 客户端共用 Editor API。助手会在执行写操作前请求确认，事务会展示所有子操作并整批确认。外部 MCP 客户端获得配对令牌后可直接调用写操作，请只连接可信客户端。

默认不允许写文件。启动前将 `SPLATSHOP_MCP_OUTPUT_ROOT` 指向一个已存在的独立输出目录。模型导入仍使用 `SPLATSHOP_MCP_ASSET_ROOT`。以下示例在仓库根目录下启动。

```powershell
$env:SPLATSHOP_MCP_OUTPUT_ROOT = (New-Item -ItemType Directory -Force -Path .\build\mcp-output).FullName
.\build\Release\SplatEditor.exe --mcp --ai-assistant
```

| 工具 | 参数与行为 |
|---|---|
| `experiment_session` | 查询当前实例标识，确认实验审阅票据仍属于本次编辑器会话。 |
| `experiment_snapshot` | 用 `id` 和新的相对目录 `path` 导出静态 3DGS 行、标定、多视角 RGB、深度、主贡献行号和掩码。可设置 `yawDegrees`、`width` 和 `height`。 |
| `experiment_apply` | 传入原 `id`、`stamp`、`kind` 和输出目录下的 `.bin` 相对路径。建议放进 `review=true` 的事务，确认后再保留。[文件布局与审阅](../editor/experiments.md) |
| `scene_save` | `{"path":"truck-v1"}` 将工程写入新目录。保存相机、图层顺序、变换、锁定、显隐、当前图层、静态高斯与资产。OBJ、点云 PLY、TSOG 会打包原始文件，同时保存 OBJ 材质与线框、点径和 TSOG 播放状态。原文件缺失或包含不支持的 glTF/GLB 时会报错。 |
| `scene_export` | `{"path":"car.ply","id":23,"selectedOnly":true}` 导出世界坐标下的静态高斯。省略 `id` 时合并可见静态高斯图层。默认不限制到选区，跳过已删除行。 |
| `scene_open` | `{"path":"truck-v1","replace":true}` 从输出根目录打开工程目录或 `scene.json`，兼容原版 `splats/`、`assets/` 布局。读取导入目录内工程时加 `"root":"assets"`。当前场景非空时必须明确传 `replace:true`。成功后清空旧历史，重新查询图层 ID，等待 `loading=false`。 |
| `layer_create` | 创建并选中空白静态高斯图层，`name` 可选。 |
| `layer_delete` | 按 `id` 从场景移除图层，保留磁盘文件。 |
| `layer_rename` | 使用 `id` 和 `name` 重命名，不允许路径字符。 |
| `layer_duplicate` | 按 `id` 复制图层，`name` 可选。TSOG 需要原始文件。 |
| `layer_merge` | `{"id":24,"target":23}` 将源静态高斯层合入目标层，保留目标 ID 并移除源层。 |
| `layer_lock` | `{"id":23,"locked":true}` 锁定，传 `false` 解锁。 |
| `selection_all` | 全选可见且未锁定的静态 3DGS 图层中的存活高斯。可用 `id` 限定图层。 |
| `selection_clear` | 清空普通高斯选区。 |
| `selection_invert` | 在存活的高斯中反选。 |
| `selection_delete` | 软删除选中的高斯，可撤销。图层 `count` 包含未压实的已删除行，导出只包含存活行。 |
| `selection_keep` | `{"id":23,"expectedSelected":464854,"expectedLive":2541226}` 保留指定图层的普通选区，软删除同层其余存活高斯，保留前景选中状态。三个参数都必填。可一步撤销。 |
| `selection_transform` | `{"id":23,"offset":[0.2,0,0],"degrees":[0,0,15],"scale":[1,1,1]}` 依次缩放、XYZ 角度旋转、世界坐标平移。`pivot` 默认为选区包围盒中心。 |
| `selection_duplicate` | 把普通选区复制到新图层并选中新图层，原选区保留，`name` 可选。 |
| `depth_pick` | `{"x":0.5,"y":0.5}` 拾取视口中心。原点在左上角，也可传 `"units":"pixels"` 和原生视口整数像素。命中时返回 `world`、相机空间深度 `depth`、像素和来源，无表面时返回 `hit:false`。 |

- 选区编辑默认影响可见且未锁定的静态高斯层，传 `id` 可限定到一个图层。`selection_keep` 始终要求指定一个图层。GaussianSelector 预览须先用 `selector_finish` 应用。Mesh Proxy 高亮与普通选区相互独立，编辑前需结束代理预览并关闭 Camera Studio。
- 新增图层和选区编辑支持 `history_step` 撤销或重做。文件操作不进入历史。工程保存不包含撤销栈、普通选区、临时预览或 Camera Studio 轨迹。保存和导出只接受相对路径，父目录须已存在，不会覆盖文件。
- 拾取使用最近一帧桌面单视图的测量深度，必要时使用帧缓冲深度。先关闭 Camera Studio、VR 和多视口。截图缩放后应使用归一化坐标。模型更新后先等待渲染下一帧。

### 保留前景，移除同层背景

1. 用 `editor_state` 确认目标图层，调用 `viewport_capture` 查看场景。按视口图像给 `selector_preview` 提供目标矩形和前景、背景种子，每类最多 64 个点。等待 `selector_state` 返回 `ready=true`，截图检查绿色预览。`id` 是目标图层，`scoped` 是候选数量，`previewSelected` 是绿色预览的高斯数量。`degradedAppearance=true` 表示外观证据有限，可以补充有代表性的种子。每次提交预览都要提供完整种子。
2. 用 `selector_finish` 的 `replace` 应用预览。建议把刚核对的 `request` 作为 `expectedRequest` 传入，预览编号变化时会拒绝应用。矩形范围外的旧选区可能保留。也可以用 `select_box` 等几何工具建立普通选区。检查选中范围，按需从其他角度复核。确认车轮等细节都在选区内，再调用 `selection_state` 查询目标图层。
3. 从不同角度检查 `viewport_capture` 和 `selection_inspect`，核对 `id` 与 `signature` 一致。将 `selected`、`live` 和 `signature` 分别传给 `selection_keep` 的 `expectedSelected`、`expectedLive` 和 `expectedSignature`。空选、全选、计数不符、隐藏或锁定都会拒绝执行。旧客户端可省略标识，但单靠计数无法区分同数量的选区变化。
4. 结果中的 `affected` 是本次软删除数量，`deleted` 包含此前软删除的高斯。再次截图检查，必要时调用 `history_step` 并传 `{"action":"undo"}`。操作不会覆盖源 PLY。

### P1 选择、绘制与三点配准

选区工具作用于可见、未锁定的静态高斯。用 `id` 限定图层，省略时处理所有符合条件的图层。先关闭 Camera Studio 和 Mesh Proxy 预览，再结束当前的交互编辑。四个 `select_*` 工具都支持 `mode`，可以取 `replace`（默认）、`add`、`subtract` 或 `intersect`。返回的 `selected` 是操作后的选中数量，`affected` 是选中状态发生变化的数量。

| 工具 | 示例与行为 |
|---|---|
| `select_rectangle` | `{"rect":[0.26,0.42,0.43,0.76]}` 按左、上、右、下框选。 |
| `select_brush` | `{"points":[[0.33,0.54],[0.348,0.57]],"radiusPx":24,"mode":"add"}` 连续划过各点，单点画圆。半径始终以原始视口像素为单位。 |
| `select_sphere` | `{"center":[0,0,0.94],"radius":0.3}` 选择世界坐标球体内的高斯中心。也可把 `depth_pick` 命中的 `world` 用作球心。 |
| `select_box` | `{"center":[0,0,1],"size":[5.78,2.2,1.725],"degrees":[0,0,15]}` 使用世界中心、三个方向的完整边长和可选的 XYZ 旋转角。通过 `add` 合并多个框。独立于代理预览。 |
| `selection_state` | 查询普通选区，返回总计及逐层的 `selected`、`live`、`deleted`、世界包围盒 `bounds`、包围盒中心 `center` 和均值 `centroid`。空选区位置为 `null`。指定 `id` 时也可查询锁定或隐藏的图层。 |
| `selection_restore` | `{"id":23}` 恢复该层所有仍在内存中的软删除高斯，保留当前选区。已压实或未写入工程的数据无法恢复。 |
| `paint_color` | `{"color":[0.9,0.2,0.1],"strength":0.6}` 将选区的基础色混合到目标 RGB，取值均为 0–1，强度默认 1。 |
| `color_correction` | `{"brightness":10,"contrast":5,"gamma":1.1,"hue":20,"saturation":0.1,"lightness":0.02}` 与界面调色单位相同。默认只改选区，指定 `id` 和 `selectedOnly:false` 可改整层。绘色和调色保留透明度与高阶球谐系数。 |
| `align_three_points` | `{"id":23,"points":[[0,0,0],[1,0,0],[0,1,0]]}` 与界面三点配准使用相同的点序和轴向。三个世界点需非共线，默认将平面调平并把重心移到原点。可传第二组 `targetPoints` 按重心和轴向做刚体配准。 |

二维工具使用最近一帧的单视口投影，从左上角起算，默认归一化，传 `"units":"pixels"` 可用原始像素坐标。默认用高斯中心判断，传 `"intersection":"border"` 可测试投影椭圆与选区边界的相交。笔刷还可用 `minSplatSizePx` 筛选最小投影长半轴，单位为原生像素。两种模式都穿透遮挡，可能选中背景。详见[选区命中规则](../architecture/editor-command.md)。建议先用 `selection_state` 检查，再用三维球或盒做交集。上述编辑可以用 `history_step` 撤销或重做。

### P1 Camera Studio

用 `camera_studio` 的 `open` 和 `add` 采集视角。编辑关键帧、载入轨迹和录制时保持面板打开，关键帧从 0 开始编号。轨迹编辑使用 Camera Studio 自己的历史。

| 工具 | 示例与行为 |
|---|---|
| `camera_fov` | `{"degrees":55}` 设置主视口垂直视场角，范围 5–150 度。已有关键帧保留各自的视场角。 |
| `camera_keyframes` | `{}` 列出各帧位置、XYZW 四元数、视场角、起始时间、分段时长、路径参数和录制设置。 |
| `camera_keyframe_update` | `{"index":0,"position":[-3,-7,3],"lookAt":[0,0,0.94],"fovY":48,"secondsToNext":2}` 只修改指定字段。`quaternion` 与 `lookAt` 二选一。 |
| `camera_keyframe_delete` | `{"index":1}` 删除指定帧。后续编号会变化。 |
| `camera_path_save` | `{"path":"orbit.json"}` 保存轨迹和录制参数，文件名须尚未使用。视频文件路径不会写入 JSON。 |
| `camera_path_load` | `{"path":"orbit.json","replace":true}` 读取已保存轨迹。已有关键帧时须传 `replace:true`，可加 `"root":"assets"` 从导入目录读取。 |
| `camera_record_settings` | `{"path":"orbit.avi","width":1280,"height":720,"fps":30,"jpegQuality":90}` 宽高各 16–4096，帧率 1–120，质量 1–100。MCP 使用单独的相对视频文件名。 |
| `camera_record` | `{"action":"start"}` 异步录制整条轨迹，也可在启动时指定 `path`。至少需要两个关键帧。`{"action":"stop"}` 提前结束并封装已写入的帧。 |

录制时保持单视口和界面可见。读取 `editor_state.camera.studio` 的 `frames`、`totalFrames` 和 `recordingState` 跟踪进度，状态有 `idle`、`recording`、`complete`、`stopped`、`failed`。输出为无声 MJPEG AVI。视频和轨迹共用 `SPLATSHOP_MCP_OUTPUT_ROOT`，不会覆盖已有文件。

### P2 混合场景、测量与渲染

先用 `editor_state` 查图层 ID 和能力。`render.backends` 和 `splatshop://render/state` 的 `backends` 给出每个渲染器的 `id`、`available`、限制和 `supports`。选择可用的 `id` 传给 `render_set.renderer`，然后回读实际模式。详见[渲染器接入](../architecture/render-backend.md)。导入、材质、点径和渲染设置需要桌面模式，请先结束交互编辑并关闭 Camera Studio。导入 glTF 和调整材质、点径均可用 `history_step` 撤销或重做。

| 工具 | 示例与行为 |
|---|---|
| `scene_import_gltf` | `{"path":"models/truck.glb"}` 在当前场景追加 glTF 或 GLB，按三角形图元分层，返回 `imported` ID 数组。一次撤销移除整批。支持内嵌数据和素材目录内的相对缓冲、纹理路径。暂不支持将这些图层打包进 `scene_save` 工程。 |
| `pointcloud_settings` | `{"id":7,"pixelSize":5}` 设置未锁定点云的点直径，范围 1–16 个原生像素。 |
| `mesh_settings` | `{"id":8,"color":[0.2,1,0.4],"wireframe":true,"wireWidth":2,"doubleSided":true}` 修改未锁定的网格。RGB 分量为 0–1，提供颜色会启用纯色。线宽为从边缘向内的 0.5–8 像素。`mode` 可为 `color`、`vertex`、`texture` 或 `uv`，先查看图层的 `hasColors`、`hasTexture` 和 `hasUV`。 |
| `measure_distance` | `{"start":[0.5,0.5],"end":[0.43,0.52]}` 取两点深度，返回世界坐标、位移向量和欧氏距离。二维坐标默认归一化，原生像素用 `"units":"pixels"`。两个三维数组直接按世界坐标测量。加 `"annotate":true` 在场景中显示测量线。 |
| `depth_capture` | `{"maxSide":960,"near":6,"far":12}` 返回灰度 PNG、命中像素数和相机深度范围。可省略近远值自动取范围。默认 `source` 为 `measurement`，无测量值时回退到帧缓冲。使用 `framebuffer` 可读取 RaDe 的期望深度。 |
| `render_multiview` | `{"enabled":true,"pipeline":"shared"}` 打开透视、前、顶和侧四视图。也可选 `independent` 独立渲染各视图。 |
| `render_core_tail` | `{"k":8,"alphaThreshold":0.08,"opacity":0.75}` 开启 Core-Tail，精确处理的核心高斯数为 1–64，透明度阈值为 0–0.2，核心不透明度为 0–1。 |
| `render_rade` | `{"mode":"normal"}` 开启 RaDe-GS，可选 `color`、`depth` 或 `normal`，分别查看颜色、期望深度和相机空间法线。 |
| `render_resolution` | `{"preset":"720p"}` 调整桌面窗口，也支持 `1080p`、`4k` 或 `{"width":1280,"height":720}`。宽 320–4096，高 240–4096。下一帧读取 `splatshop://render/state` 核对实际尺寸。录制尺寸由 `camera_record_settings` 单独控制。 |

- 多视图、Core-Tail 和 RaDe 互斥。启用其中一项会切换到标准 3DGS 并关闭另外两项，传 `{"enabled":false}` 关闭对应模式。透视校正渲染器最多支持 65,536 个 8×8 瓦片。
- 屏幕测距和深度图与 `depth_pick` 共用单视口坐标约定。深度图无界面叠加，近处为 255，远处为 1，未命中为 0。最长边默认 960，最大 2048。加 `"values":true` 可同时取得相机空间 Z 数组，从左上角逐行排列，未命中为 0，此时最长边默认 96，最大 128。距离单位由模型坐标系决定。
- 内置助手在发送视口截图或深度图前逐次请求确认。外部 MCP 客户端使用独立的配对权限。

## 连接和权限

- 默认端点为 `http://127.0.0.1:45678/mcp`。HTTP 使用 JSON 响应和 Bearer 令牌，拒绝携带浏览器 Origin 的请求，GET 不提供事件流。输入限制为 256 KiB。实现参考 [MCP 传输规范](https://modelcontextprotocol.io/specification/2025-11-25/basic/transports)。
- 首次启动服务会生成本机配对令牌。Windows 存在 `%LOCALAPPDATA%\Splatshop\mcp.token`，Linux 存在 `~/.config/splatshop/mcp.token`。同一用户的桥接脚本会自动读取。不要提交或分享令牌。可以给编辑器和客户端设置相同的 `SPLATSHOP_MCP_TOKEN`，使用 32–256 个字符的高熵令牌。
- `SPLATSHOP_MCP_PORT` 覆盖默认端口，多个实例各用不同端口。`SPLATSHOP_EXECUTABLE` 可指定编辑器可执行文件。桥接脚本启动程序时使用仓库根目录作为工作目录。
- 默认不允许通过 MCP 读入模型。要启用，在**启动编辑器之前**设置 `$env:SPLATSHOP_MCP_ASSET_ROOT = 'E:\CloudPointTest\data\models'`。此时可传 `{"path":"truck/point_cloud/iteration_30000/point_cloud.ply"}`。仅使用可信模型。项目目录使用 `scene_open`，glTF/GLB 用 `scene_import_gltf`，模型及外部引用都须位于素材目录内。
- 获得访问权的客户端可以读取视口、改变当前场景和提交选区。当前工具集不提供任意 Python、Shell、文件覆盖或磁盘文件删除操作。超时后先读状态，避免重复执行写操作。

## 编译与测试

```powershell
cmake -S . -B build -DSPLATSHOP_ENABLE_MCP=ON -DSPLATSHOP_BUILD_MCP_TESTS=ON
cmake --build build --config Release --parallel 5 --target SplatEditor mcp_tests
ctest --test-dir build -C Release -R mcp --output-on-failure
.\build\Release\SplatEditor.exe --mcp-catalog
python -B tests/mcp/editor_smoke.py $ply --editing --p1 --p2
```

最后一行会打开独立测试窗口，使用临时端口和令牌，测试结束后关闭该测试进程。可在 PLY 后、`--editing` 前追加 TSOG、OBJ 和点云样例路径。`--editing` 验证工程、图层、选区和拾取的 16 个工具，包括保留选区的计数校验、跨层隔离和单步撤销，需要启用 GaussianSelector。`--p1` 验证 17 个选择、绘制、配准和相机工具，包括完整录制与提前停止。另用 Truck 的五个预设盒验证保留选区并生成 `truck-kept.jpg`，该测试使用人工标定的几何范围。`--p2` 将 Truck 复制到临时素材目录，另生成带纹理的 glTF、双图层 GLB 和单点 PLY，验证 9 个混合场景、测量和渲染工具。报告 `validation.json`、深度图 `truck-depth.png`、截图及 `truck-p1.avi` 位于 `build/mcp-results/`。测试需要 GPU 及原版 Truck，未随仓库附带。

默认构建从 [cpp-httplib 0.28.0](https://github.com/yhirose/cpp-httplib/tree/v0.28.0) 下载单头文件并校验 SHA-256。离线环境可设置 `-DSPLATSHOP_HTTPLIB_DIR=包含httplib.h的目录`。同时关闭 `SPLATSHOP_ENABLE_MCP` 和 `SPLATSHOP_BUILD_MCP_TESTS` 即可省略此依赖。

## 新功能怎样接入

开发 Agent 请按 [MCP 工具注册规范](development.md) 接入。新工具需要同步原生注册、公开契约、助手发现和权限验证。

1. 业务模块提供可复用的控制方法和只读快照，例如 [Mesh Proxy 控制类型](../../src/mesh_proxy/Control.h)。避免业务代码依赖 MCP 或 HTTP。
2. 在 [editor/operations](../../src/editor/operations) 或 [editor/queries](../../src/editor/queries) 中向 [EditorApi](../../src/editor/EditorApi.h) 注册资源和工具，声明参数范围与副作用。可参考 [ProxyTools.cpp](../../src/editor/operations/ProxyTools.cpp)。`--mcp-catalog` 注册时没有编辑器实例，只有处理实际请求的回调才能访问实例。
3. [EditorApi.cpp](../../src/editor/EditorApi.cpp) 统一校验参数并检查调用线程。[Protocol.cpp](../../src/mcp/Protocol.cpp) 负责 JSON-RPC 请求与响应。[Server.cpp](../../src/mcp/Server.cpp) 在网络线程接收和排队，渲染完成后主线程每帧处理一个请求。耗时任务返回状态，客户端通过查询跟进。
4. 为参数校验和异常路径补充 [协议测试](../../tests/mcp/protocol_tests.cpp)，为实际编辑流程补充 [端到端测试](../../tests/mcp/editor_smoke.py)。
