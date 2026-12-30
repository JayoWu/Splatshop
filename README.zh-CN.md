# Splatshop

[English](README.md) · 中文 · [扩展接入指南](docs/architecture/overview.md) · [验证 Codex MCP](docs/architecture/testing.md)

Splatshop 是一款基于 CUDA 的高斯模型编辑器，可用来清理重建结果、绘制和整理高斯图层。本分支支持在同一视口渲染**静态 3D 高斯、点云、三角网格和 TSOG 4D 高斯**，并集成了 Camera Studio、GaussianSelector、两点测量和多种实验渲染模式。

原项目发表于 *Computer Graphics Forum* 2025，作者为 Markus Schütz、Christoph Peters、Florian Hahlbohm、Elmar Eisemann、Marcus Magnor 和 Michael Wimmer。[原论文](https://doi.org/10.1111/cgf.70214) · [英文版引用与致谢](README.md#acknowledgements)

Windows 版可从顶部 **AI Assistant** 打开独立助手，选择 Codex 登录、OpenAI API Key 或自定义 Base URL，用中文控制编辑器。可以在面板中核对编辑内容和图像共享范围。[配置、权限与示例](docs/ai_assistant/usage.md#中文指南)

通过 **Dev → MCP / Agent control → Start local MCP**，Agent 可以读取当前场景、拾取深度、管理图层、用笔刷或几何范围选择高斯、绘制与调色、三点配准、操作 GaussianSelector 和 Mesh Proxy、编辑相机关键帧及控制 TSOG 播放。还可导入 glTF/GLB、调整点径与网格材质、显示线框、测距、读取深度图、调整窗口分辨率，并切换四视图、Core-Tail 和 RaDe-GS。配置输出目录后还可以保存和打开工程及相机轨迹、导出 PLY 和录制 AVI。[MCP 接入、权限与示例](docs/mcp/usage.md)

**Python SDK** 可用 Python 3.10 及以上版本连接当前编辑器，无需第三方运行时依赖。脚本可将多条编辑操作合为一次撤销，查询或取消 GaussianSelector 和 Mesh Proxy 后台任务。[SDK 用法和 Truck 实测脚本](docs/editor/usage.md)

**Splatshop Lab** 支持在独立进程中运行审批过的 Python 脚本，导出多视角图像和高斯属性，预览结果后可撤销或保存为版本化技能。在任务管理器的 **Experiments** 页查询、恢复和审阅任务。[使用指南与 Truck 测试](docs/editor/experiments.md)

**本地选区技能**让内置助手与 Python SDK 共用三视角复核和回滚流程。输入 `/skills` 查看可用技能，输入 `/skill current` 检查当前选区。这两个命令无需登录模型或开启 MCP 服务。[使用方法与限制](docs/editor/vision.md)

## 编译与启动

### Windows

需要 Visual Studio 2022 的「使用 C++ 的桌面开发」工作负载、Windows SDK、CMake 3.22 或更高版本、CUDA Toolkit 12.4 或更高版本、兼容的 NVIDIA 显卡及驱动，以及 zlib 和 libwebp 开发库。

在仓库根目录打开 PowerShell 并执行以下命令。

```powershell
cmake -S . -B build -G "Visual Studio 17 2022" -A x64
cmake --build build --config Release --parallel
.\build\Release\SplatEditor.exe
```

如果 CMake 找不到依赖，配置时可用 `-DZLIB_ROOT` 指定 zlib 安装路径，用 `-DWebP_DIR` 指向 libwebp 的 CMake 配置文件所在目录。启动时从仓库根目录运行，编辑器会从这里读取 CUDA 源码和资源。首次配置默认下载固定版本的 igraph，供 GaussianSelector 使用。[依赖路径示例](doc/运行.md)

### Linux

使用 GCC 和 G++ 14、CMake 3.22 或更高版本、CUDA Toolkit 12.4 或更高版本及兼容的 NVIDIA 驱动，并安装 OpenGL、TBB、zlib 和 libwebp 开发包。按实际安装位置设置 `CUDA_PATH`。

```bash
export CUDA_PATH=/usr/local/cuda-12.4
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DCUDAToolkit_ROOT="$CUDA_PATH"
cmake --build build --parallel
./build/SplatEditor
```

## 混合渲染

将多个文件一起拖入窗口，或在启动时把文件路径作为参数传给 `SplatEditor`。所有图层共用相机，坐标沿用各自文件中的值。混合不同来源的数据时，请先统一坐标轴、原点和单位。在 **Layers** 中双击图层可聚焦，选中点云可调整点径。

| 图层 | 支持的格式 |
| --- | --- |
| 静态 3D 高斯 | 二进制小端 3DGS PLY，支持 0 到 3 阶球谐 |
| 点云 | ASCII 或二进制小端 PLY，需有 XYZ，RGB 可选 |
| 三角网格 | 支持 OBJ 多边形及可选顶点色，也支持 glTF / GLB 的静态三角形、节点变换、顶点色和基础颜色纹理 |
| 4D 高斯 | TSOG v1 和兼容的旧版 v4，支持静态、离散帧和连续时间模式 |

网格和点云按不透明几何渲染，会遮挡它们后方的高斯。glTF 路径渲染静态几何和基础颜色。**Save** 导出可编辑的静态高斯图层。重开混合场景时，可再次载入各个源文件。

用 Python 生成示例，然后同时载入琥珀色高斯球、蓝色网格和绿色点云环。

```powershell
python examples/hybrid_scene/generate.py build/hybrid-demo
.\build\Release\SplatEditor.exe build/hybrid-demo/amber-gaussians.ply build/hybrid-demo/blue-mesh.obj build/hybrid-demo/mint-points.ply
```

## TSOG 4D 高斯播放

打开 `.tsog` 文件后，在 **Layers** 中选中图层。**Pause / Play** 控制暂停与播放，**Time** 可暂停并定位到指定时间，**Loop** 控制循环，**Speed** 支持 0.25 到 4 倍速。每个图层有独立时间轴。当前播放画面，内嵌音轨保持静音。解码器上限为每个文件 1,000 万高斯、每张属性图 6,400 万像素。

以下命令下载并播放上游公开的 200 万高斯、5 秒样例。样例媒体权利以来源说明为准。[样例来源与媒体权利说明](https://github.com/OpsiClear-4DGS/tsog/blob/main/examples/README.md)

```powershell
New-Item -ItemType Directory -Force build/tsog-demo | Out-Null
curl.exe -fL https://raw.githubusercontent.com/OpsiClear-4DGS/tsog/1813a0a1882208ea6600b8fea2d4e8ad827fde81/examples/slop-example.tsog -o build/tsog-demo/slop-example.tsog
.\build\Release\SplatEditor.exe build/tsog-demo/slop-example.tsog
```

要与其他模型同屏，在启动命令后追加 PLY、OBJ、glTF 或 GLB 路径，也可以继续拖入文件。[样例校验值与小型 v4 测试模型](doc/运行.md#播放-tsog-动态高斯)

## 编辑、录制与测量

- **静态高斯编辑**支持刷选、球形选择、框选、绘色、删除、平移、旋转、缩放和撤销重做。常用快捷键包括 `T / R / S` 变换、`B` 绘色、`Ctrl+D` 复制选区到新图层和 `Ctrl+E` 合并至下方图层。Windows 支持 VR 查看和编辑。[快捷键与图文操作](README.md#key-and-mouse-as-hardcoded-in-inputhandlingdesktoph)
- **GaussianSelector** 从 **Dev → GaussianSelector** 打开。在视口画出 ROI，再用前景和背景笔画预览或应用选择。应用后的选区可以继续使用普通编辑工具。[GaussianSelector 使用说明](docs/gaussian_selector/usage.md)
- **Mesh Proxy** 从 **Dev → Open Mesh Proxy** 打开。选择 **3D Bounding Box**，移动、旋转或缩放包围盒，实时查看绿色高亮的高斯。点击 **Build proxy** 提取代理网格，可调节弯曲、扭转、局部形变、定向光和同层投影。也可使用整个静态高斯图层或已有选区。[Truck 示例与测试结果](docs/mesh_proxy/usage.md)
- **Camera Studio** 从 **Dev → Camera Studio → Open Camera Studio** 打开。可以采集关键相机、编辑轨迹和姿态，在独立窗口预览，将路径保存为 JSON，或录制无声的 AVI/MJPEG 视频。[使用说明](README.md#camera-studio) · [模块结构](docs/camera_studio/architecture.md)
- **两点测量**从工具栏的 **Measure** 打开。选择深度拾取方式后点击两个位置，即可读取场景坐标中的直线距离。可用方式包括首次透射率阈值、加权期望深度、最大权重高斯深度和 CDF/PDF 多表面深度。[四种方式的区别](README.md#two-point-measurement-and-depth-picking)
- **[微缩水晶球](#微缩水晶球)** 从 **Render → Inversphere** 打开，提供原位取景和两种球面反演效果。
- **多视图和实验渲染**包括共享高斯预处理的四视图、Sort-Free 加权合成、Core-Tail 透明度合成和 RaDe-GS 深度及法线显示。各渲染模式的入口和论文见英文版。[实验渲染说明](README.md#research-reproductions-and-experimental-rendering)

### 微缩水晶球

想把卡车装进水晶球，可以在 **3DGS** 中选中车身和轮胎，结束选区工具，再点 **Render → Inversphere → Crystal → Auto fit**。球内高斯保留原来的位置，球外高斯和选区高亮自动隐藏。勾选 **Selection only** 后，球内只显示已选的车身和轮胎。

没有选区时，请关闭 **Selection only**，用 **Auto fit** 根据可见高斯估算范围。调整 **Center** 和 **Radius** 后可用 **Fit sphere** 重新取景，点 **Restore 3DGS** 回到首次取景前的视角。

想把整片风景折成微缩世界，选默认的 **Natural** 保留近黑背景上的自然轮廓，或选 **Glass** 把球外景物折进玻璃球壳。**Auto fit** 会在主体附近寻找空旷的球心，**From camera** 则用当前相机位置。这两种反演模式自动取景时会绕到对侧看向主体，Crystal 保持相机原朝向。**Fold / Unfold** 播放折叠与展开，**Compression** 调节远景层次。

三种模式都可用 **Floater filter** 淡化孤立高斯，用 **Stretch limit** 减弱过大的拖影。细节丢失时可调低强度。**Crystal** 和 **Glass** 支持折射率、色散及 **Studio**（[atelier 全景](resources/crystal/atelier.jpg)）或 **Dark** 环境。**Glass strength** 设为 0 可关闭光学效果。折射只采样当前画面，无法显示被遮挡的表面。

预览保留源数据、选区和撤销记录。效果启用时只显示高斯彩色画面。需要查看网格模型、点云，或使用屏幕选区和测量时，请切回 **3DGS**。[原理与 MCP、Python 参数](docs/architecture/render-backend.md#微缩水晶球)

## 回归测试

在现有 Windows 构建上启用测试选项并重新编译。首次配置时同时提供所需的依赖路径。

```powershell
cmake -S . -B build -DSPLATSHOP_BUILD_HYBRID_SCENE_TESTS=ON -DSPLATSHOP_BUILD_CAMERA_STUDIO_TESTS=ON -DSPLATSHOP_BUILD_GAUSSIAN_SELECTOR_TESTS=ON
cmake --build build --config Release --parallel
ctest --test-dir build -C Release --output-on-failure
```

测试覆盖 PLY、OBJ 与 glTF 导入、正交和透视视图下的 GPU 遮挡、TSOG 解码和播放、Camera Studio 及 GaussianSelector。GPU 用例需要可用的 NVIDIA CUDA 环境。
