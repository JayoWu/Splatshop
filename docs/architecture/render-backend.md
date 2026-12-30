# 高斯渲染后端接入

[SplatEditor::draw](../../src/SplatEditor_draw.h) 先处理点云、三角网格和叠加线条，再用 [RenderBackendRegistry.h](../../src/render/RenderBackendRegistry.h) 中选定的回调绘制高斯。每个内置后端共用场景、相机和渲染目标。它们在编译时注册，运行时可以切换。当前实现依赖 CUDA 和 OpenGL，尚无动态插件加载器。

## 查询与切换

MCP、Python 和内置 Assistant 都可通过 `editor_state.render` 查询当前设置。MCP 还可读取 `splatshop://render/state`。两者的 `backends` 数组与 `render_set.renderer` 的枚举、桌面工具栏共享同一个注册表。

| ID | 每个分块的像素 | 最大分块数 | 高斯测量深度 | 其他能力 |
| --- | --- | --- | --- | --- |
| `3dgs` | 16 × 16 | 65,536 | 有 | 多视图、Core-Tail、RaDe、热图、实体显示、选区证据、标定视图、可选 Selector 覆盖率 |
| `perspective` | 8 × 8 | 65,536 | 使用帧缓冲深度 | 透视校正和混合透明度，适合用对应投影训练的模型 |
| `sort_free` | 16 × 16 | 无排序键限制 | 有 | 加权累积，跳过深度和分块排序 |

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

## 添加一种算法

1. 在 [RenderConstants.h](../../src/render/RenderConstants.h) 分配稳定的整数 ID。保留已发布的整数和字符串 ID，保持该头文件能被 NVRTC 直接引用。
2. 实现符合 `GaussianDraw` 签名的回调，使用 `forEachRenderableSplat` 遍历普通高斯、Mesh Proxy 预览和 TSOG 帧。尊重可见性、变换、预览掩码和相机标志。输出与现有渲染器一致的颜色和深度布局，并在返回前完成各视图的 CUDA 工作。
3. 在注册表中声明字符串 ID、显示名、说明、分块尺寸、排序上限、能力位和回调。检查 ID 唯一性和回调的静态断言会在编译期执行。已有能力会直接出现在 [RenderTools.cpp](../../src/editor/operations/RenderTools.cpp) 的状态中。如果引入新的能力位，同时补上对应的状态字段、限制检查与测试。
4. 在 [离线测试](../../tests/architecture/render_backends.cpp) 补齐回调替身、稳定 ID、尺寸边界与模式互斥测试。在 [Truck 测试](../../tests/editor/truck_render.py) 增加真实渲染、回读和深度检查。常规切换复用 `render_set`，MCP 工具数量保持不变。

## 验收

启用编辑器测试后运行 `ctest --test-dir build -C Release -R "^render_backends$" --output-on-failure`。启用 Truck 测试的构建可运行 `ctest --test-dir <Truck 构建目录> -C Release -R "^truck_render$" --output-on-failure`。GPU 测试在独立编辑器中加载 Truck 的 30,000 轮模型，将三张渲染图、深度统计和后端声明保存到 `build/editor-render-results`。它检查接口、画面差异、有效深度、场景和历史保持不变，未评估不同算法的重建精度。
