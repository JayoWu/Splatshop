# 高斯渲染后端接入

[SplatEditor::draw](../../src/SplatEditor_draw.h) 先处理点云、三角网格和叠加线条，再用 [RenderBackendRegistry.h](../../src/render/RenderBackendRegistry.h) 中选定的回调绘制高斯。每个内置后端共用场景、相机和渲染目标。它们在编译时注册，运行时可以切换。当前实现依赖 CUDA 和 OpenGL，尚无动态插件加载器。

## 查询与切换

MCP、Python 和内置 Assistant 都可通过 `editor_state.render` 查询当前设置。MCP 还可读取 `splatshop://render/state`。两者的 `backends` 数组与 `render_set.renderer` 的枚举、桌面工具栏共享同一个注册表。

| ID | 每个分块的像素 | 最大分块数 | 高斯测量深度 | 其他能力 |
| --- | --- | --- | --- | --- |
| `3dgs` | 16 × 16 | 65,536 | 有 | 多视图、Core-Tail、RaDe、热图、实体显示、选区证据、标定视图、可选 Selector 覆盖率 |
| `perspective` | 8 × 8 | 65,536 | 使用帧缓冲深度 | 透视校正和混合透明度，适合用对应投影训练的模型 |
| `sort_free` | 16 × 16 | 无排序键限制 | 有 | 加权累积，跳过深度和分块排序 |
| `inversphere` | 16 × 16 | 65,536 | 无 | 自然反演、玻璃球反演、原位水晶球，仅彩色预览 |

`available` 表示当前视口是否满足后端的尺寸要求，受限时有 `unavailableReason`。分块数为宽、高各自向上取整后相乘。排序路径使用 16 位键。`maxTiles: null` 表示没有这项排序限制，仍受设备显存、相机和窗口尺寸约束。切换渲染器或调用 `render_resolution` 时如果尺寸不兼容，请求会在修改状态前失败。原生窗口拖动越过限制时，桌面优先回到标准 3DGS，仍超限时选用 Sort-free。Camera Studio 按实际预览尺寸校验，并在超限时报告错误。

`supports` 给出后端能力。是否能执行一次编辑还取决于当前模式、图层与活动工具。启用 `render_multiview`、`render_core_tail` 或 `render_rade` 会切到支持该模式的渲染器，并退出另外两种模式。切换到不兼容的后端时会关闭相关选项。选区证据要求单个桌面视图。导出标定视图还要求常规彩色显示。只有启用 Gaussian Selector 的构建才声明 `selectorCoverage`。

SDK 还提供 `editor.render_backends()` 和 `editor.set_renderer(id)` 便捷方法。以下示例使用已连接的 Python SDK 客户端，显式选用可输出测量深度的后端。

```python
render = editor.state()["render"]
backend = next(b for b in render["backends"]
               if b["available"] and b["supports"]["measurementDepth"])
editor.call("render_set", renderer=backend["id"])
# 读取下一帧的实际状态，再获取深度。这里假设处于单个桌面视图。
assert editor.state()["render"]["renderer"] == backend["id"]
depth = editor.call("depth_capture", source="measurement", maxSide=96)
```

## 微缩水晶球

在 **Render → Inversphere** 中按想保留的内容选择模式，再点 **Auto fit**。三种模式共用同一个后端。下表描述 **Amount** 为 1 时的结果。

| 模式 | 保留的内容 | 取景建议 |
| --- | --- | --- |
| **Natural**（默认） | 在近黑背景上反演场景。近景可以伸出参考球面，极点附近小于半径万分之一的高斯中心会被排除 | 适合环拍风景。把球心放在空处，拖动视口绕行，用滚轮推进 |
| **Glass** | 去掉原本在球内的高斯，把球外景物反演进玻璃球 | 主体缺一块时，尝试缩小半径，或把球心移出主体 |
| **Crystal** | 保持球内高斯中心的世界位置，隐藏球外高斯，并收窄贴近球壁的高斯足迹。自动隐藏选区高亮 | 适合展示卡车等物体。先在 3DGS 中选中物体并结束选区工具。勾选 **Selection only** 可排除球内未选中的地面和背景 |

### 自动拟合与取景

**Auto fit** 优先使用可见图层里的高斯选区。Crystal 根据选区世界包围盒确定球心，取对角线长度的 53% 为半径，给物体留出余量。没有选区时，算法从可见高斯中采样，结合相机焦点和局部点密度估算主体位置与范围。远处背景密集时可能偏离主体，可先框选再拟合。Natural 与 Glass 会进一步沿视线和两侧搜索较空旷的位置作为反演中心。拟合会跳过软删除和接近透明的高斯，清除有限远界。[采样实现](../../src/render/inversphere_samples.cuh) · [拟合算法](../../src/editor/queries/InversphereFitMath.h)

桌面 **Auto fit** 还会把 Amount 设为 1 并重新取景。Crystal 保持相机朝向，Natural 和 Glass 将相机绕到对侧，从原主体所在的一侧看回球心。反演模式另有 **From camera**，用当前相机位置作球心，同样从对侧观察。参考半径取相机到焦点距离的 35%（Natural）或 60%（Glass）。**Fit sphere** 只按当前球心和半径重新取景，保持朝向。**Restore 3DGS** 恢复首次取景前的相机、网格和坐标轴。

**Fold / Unfold** 在约 3 秒内平滑改变 Amount，Crystal 对应 **Apply / Fade out**。点击 **Stop** 可暂停，手动调节 Amount 也会中断播放。Camera Studio 录制期间参数锁定，可用相机关键帧拍摄绕行或推进。

### 渲染原理与限制

[球面反演](https://x.com/keenanisalive/status/2078189577165238716)把近处放在球壳附近、远处放在球心附近。按 [VoxelKei 给出的径向曲线](https://x.com/VoxelKei/status/2078421709418287122)，设世界空间球心为 C，半径为 R，高斯中心到 C 的距离为 r，远界为 D。先算 `v=(R/r-R/D)/(1-R/D)`，再算新半径 `f=R·log(1+μv)/log(1+μ)`。压缩参数 μ 为 0 时取 `f=R·v`。远界为无穷且 μ 为 0 时得到经典反演 `R²/r`。高斯中心沿原射线移动，协方差按径向和切向微分更新，按变换后相机深度重新排序。SH 着色先沿映射的逆微分还原采样方向，在微分接近奇异的过渡帧平滑减弱方向项，保留基础色和透明度。

Glass 和 Crystal 在高斯绘制后单独执行[玻璃合成](../../src/render/render_inversphere.cuh)。球面入射点决定折射方向，分别采样红、绿、蓝通道产生色散。球内内容来自当前视图的颜色和覆盖率，环境通过球面的入射和出射方向采样。屏幕空间折射无法还原被遮挡或画面外的细节。透视相机进入球内时会跳过球壳合成。Studio 使用 [atelier 全景](../../resources/crystal/atelier.jpg)，资源缺失时回退到程序化灯光。Dark 使用暗色环境。

三种模式的[过滤器](../../src/render/SphereSupport.h)只改变预览效果。Floater filter 结合局部邻域和高斯自身的透明度、尺度判断孤立点。Stretch limit 根据投影足迹大小和长宽比收短过长的投影长轴，同时降低异常高斯的不透明度。电线、枝叶等细节变淡时可调低对应强度。两项都设为 0 可关闭过滤。

### MCP 与 Python 参数

| `render_set.inversphere` 字段 | 单位与含义 |
| --- | --- |
| `style` | `natural`（默认）、`glass` 或 `crystal` |
| `autoFit` | 仅本次请求生效的布尔值。为 `true` 时自动拟合，不能同时传 `center`、`radius` 或 `farDistance`，状态中不返回该字段 |
| `selectionOnly` | 默认 `false`，仅 Crystal 有效。为 `true` 时只预览球内选中的高斯。空选区会使球内只剩环境 |
| `center` | 三个世界坐标，默认原点 |
| `radius` | 世界单位，正数，默认 1。Natural 的参考尺度或 Glass、Crystal 的球面半径 |
| `farDistance` | 反演远界，世界单位，0 表示无限。有限值必须大于半径，范围外的中心会被隐藏。Crystal 不使用 |
| `compression` | 非负数，默认 10。增大可将反演远景从球心向外展开。Crystal 不使用 |
| `amount` | 0 到 1，默认 1。控制从原场景到当前效果的过渡，设为 0 仍保留当前后端的能力限制 |
| `floaterFilter`、`stretchLimit` | 0 到 1，默认分别为 0.5、0.6。控制孤立点与拉伸伪影的抑制强度 |
| `glass` | 0 到 1，默认 0.65。控制 Glass、Crystal 的光学合成。设为 0 关闭光学效果，保留球面裁剪 |
| `ior`、`dispersion` | Glass、Crystal 的折射率（1 到 2，默认 1.38）和色散强度（0 到 1，默认 0.22） |
| `environment` | Glass、Crystal 的环境，`studio`（默认）或 `dark` |

MCP 和 SDK 使用相同的 `render_set`。支持部分更新，省略 `renderer` 可预设参数并保留当前后端。参数冲突或拟合失败时整次请求不生效。API 的 `autoFit` 只计算球心、半径和远界，相机需要单独设置。先在桌面加载高斯并结束编辑工具，再用已连接的 SDK 客户端运行以下示例。

```python
import math

view = editor.call("render_set", renderer="inversphere", inversphere={
    "style": "crystal", "autoFit": True, "selectionOnly": False, "amount": 1,
    "glass": 0.65, "environment": "studio", "ior": 1.38, "dispersion": 0.22,
})
sphere = view["inversphere"]
fov = math.radians(editor.state()["camera"]["fovY"])
short_axis = min(1, view["width"] / view["height"])
distance = sphere["radius"] * math.hypot(1, 1 / (0.82 * short_axis * math.tan(fov / 2)))
editor.camera_set(target=sphere["center"], radius=distance)
# 调低浮点抑制，保留其他设置和相机。
editor.call("render_set", inversphere={"floaterFilter": 0.25})
```

脚本要复现 Natural 或 Glass 的桌面自动取景，可在 `camera_set` 中额外传入原始 `yaw` 加 π 和原始 `pitch` 的相反数。Crystal 保持上例即可。需要恢复原机位时，可在 `with editor.preserve_camera():` 中完成取景和截图，并单独还原渲染设置。

三种模式只改变显示，图层变换、源数据、选区和撤销记录保持原样。效果启用时不合成网格模型、点云及辅助线。该后端仅支持彩色预览，停用测量、深度查询和屏幕选区。请先切回 `3dgs` 再进行这些操作。

## 添加一种算法

1. 在 [RenderConstants.h](../../src/render/RenderConstants.h) 分配稳定的整数 ID。保留已发布的整数和字符串 ID，保持该头文件能被 NVRTC 直接引用。
2. 实现符合 `GaussianDraw` 签名的回调，使用 `forEachRenderableSplat` 遍历普通高斯、Mesh Proxy 预览和 TSOG 帧。尊重可见性、变换、预览掩码和相机标志。输出与现有渲染器一致的颜色和深度布局，并在返回前完成各视图的 CUDA 工作。
3. 在注册表中声明字符串 ID、显示名、说明、分块尺寸、排序上限、能力位和回调。检查 ID 唯一性和回调的静态断言会在编译期执行。已有能力会直接出现在 [RenderTools.cpp](../../src/editor/operations/RenderTools.cpp) 的状态中。如果引入新的能力位，同时补上对应的状态字段、限制检查与测试。
4. 在 [离线测试](../../tests/architecture/render_backends.cpp) 补齐回调替身、稳定 ID、尺寸边界与模式互斥测试。在 [Truck 测试](../../tests/editor/truck_render.py) 增加真实渲染、回读和深度检查。常规切换复用 `render_set`，MCP 工具数量保持不变。

## 验收

启用编辑器测试后，运行 `ctest --test-dir build -C Release -R "^(render_backends|sphere_inversion|inversphere_fit)$" --output-on-failure` 检查后端、球面变换和自动拟合。启用 Truck 测试的构建可运行 `ctest --test-dir <Truck 构建目录> -C Release -R "^truck_render$" --output-on-failure`。GPU 测试在独立编辑器中加载 Truck 的 30,000 轮模型，验证三种风格的参数回读、选区世界包围盒与拟合结果、错误拒绝及历史恢复。渲染对照图与 `report.json` 保存到 `build/editor-render-results`。截图包含界面，适合人工复核，不能用于衡量重建精度。
