# Mesh Proxy · 用网格驱动 3D 高斯形变

根据 Durie 等人的 [Mesh-Driven 3D Gaussian Splat Manipulation](https://biblio.ugent.be/publication/01KVFZDHCW79W16HEAP171NCP9)（I3D Companion 2026）在 Splatshop 中独立实现。方法细节见[论文第 2 节和图 2、图 3](https://biblio.ugent.be/publication/01KVFZDHCW79W16HEAP171NCP9/file/01KVFZQ02PEMHH060F4A0EMG41.pdf)。输入为已训练的静态 3DGS，编辑时无需重新训练。

## 运行 Truck 对照实验

按 [Windows 构建说明](../../README.zh-CN.md#编译与启动) 准备依赖。从仓库根目录执行以下命令。将 `$ply` 改为原版 Inria Tanks and Temples 的 Truck 第 30,000 轮 PLY 路径。仓库只附带选区与相机配置。

```powershell
cmake -S . -B build -DSPLATSHOP_BUILD_MESH_PROXY_TESTS=ON -DSPLATSHOP_BUILD_HYBRID_SCENE_TESTS=ON
cmake --build build --config Release --parallel 5 --target SplatEditor mesh_proxy_tests mesh_proxy_gizmo_tests hybrid_render_tests
ctest --test-dir build -C Release -R mesh_proxy --output-on-failure
$ply = 'E:\CloudPointTest\data\models\truck\point_cloud\iteration_30000\point_cloud.ply'
.\build\Release\SplatEditor.exe --mesh-proxy-demo examples/mesh_proxy/truck.json $ply
```

等面板显示 **Demo saved** 再移动相机。编辑器会停在可调节的形变与光照预览。重复运行会覆盖 `build/mesh-proxy/results/` 中的同名结果，原始 PLY 保持不变。

用浏览器打开本地 [compare.html](../../examples/mesh_proxy/compare.html)，可拖动分隔线对比六张截图。文件分别为原图 `rest.png`、代理线框 `proxy.png`、重心坐标外推 `affine.png`、固定外部距离 `fixed.png`、定向光及自阴影 `self.png` 和叠加同层投影后的 `lit.png`。另有形变前后的 `rest.obj`、`fixed.obj` 和实测报告 `validation.json`。

[truck.json](../../examples/mesh_proxy/truck.json) 中的 `worldRows` 将源场景对齐到地面，`min` 与 `max` 框选车身，`includeBoxes` 增补四个轮胎靠近地面的区域。每项依次给出最小和最大 XYZ。按高斯中心是否落入任一包围盒筛选。网格、形变轴和光照方向仍使用模型局部坐标。重新训练、缩放或重新定向过的模型需要重新标定。普通编辑模式不会套用 Truck 的选区或相机。

## 在编辑器里操作

1. 选中已加载、可见且未锁定的静态高斯图层。在完整场景中可先用框选、笔刷或 GaussianSelector 选取物体。
2. 打开 **Dev → Open Mesh Proxy**。选择 **Entire layer** 处理整个图层，**Selected splats only** 使用已有选区，**3D Bounding Box** 可在视口中直接圈定物体。点击 **Build proxy** 开始构建。网格分辨率默认 64，数值越高，细节和计算开销通常越大。提取结果为空时可降低 **Opacity**。
3. 用 **Wireframe** 查看外壳。在 **Deform** 中调节弯曲、扭转、波浪或拉伸。鼠标悬停在表面后按 **P** 选择附近的网格顶点，用 **Offset** 和 **Falloff** 控制局部位移与范围。取消 **Fixed exterior distance** 可以对照简单的重心坐标外推。
4. 在 **Directional light** 中调节光照强度、方向、颜色和环境光。**Self shadows** 控制自阴影。**Cast onto unbound splats** 允许同一图层内未参与形变的高斯接收阴影。
5. 也可从 **External proxy (OBJ)** 导出网格，外部编辑顶点位置后重新载入。须保留局部坐标系、顶点顺序、面顺序和三角形绕序。载入后用 **Reset preview** 恢复面板形变。
6. **Reset preview** 保留绑定并清除形变与光照。**Discard** 或关闭面板会放弃预览。**Keep as new layer** 将预览保存成完整的新图层并隐藏原图层，可用 Ctrl+Z 撤销。保存工程或导出前请先保留新图层。绑定本身仅存在于当前预览会话。

预览会复制整层高斯及其球谐系数，需要额外显存。建立绑定后如果对原图层执行改写数据或重排索引的操作，需要重新构建代理。

## 用 3D 包围盒选择物体

在普通场景中，选中静态高斯图层，打开 **Dev → Open Mesh Proxy → 3D Bounding Box**。初始盒子位于相机的环绕中心，大小随观察距离调整。使用单视口，关闭 Camera Studio 及 SoA、带宽和片元诊断模式。

要直接调整 Truck 的五个预设盒子，在仓库根目录执行以下命令。编辑器停留在选区预览，首次预览截图保存在 `build/mesh-proxy/results/box.png`。

```powershell
$ply = 'E:\CloudPointTest\data\models\truck\point_cloud\iteration_30000\point_cloud.ply'
.\build\Release\SplatEditor.exe --mesh-proxy-box examples/mesh_proxy/truck.json $ply
```

| 操作 | 效果 |
|---|---|
| **T** / **Move** | 拖动箭头沿轴移动，拖动中心在屏幕平面内移动 |
| **R** / **Rotate** | 拖动圆环旋转当前盒子 |
| **S** / **Scale** | 拖动单轴改变对应边长，水平拖动中心等比缩放 |
| **P** | 将盒子中心放到鼠标下的场景表面 |
| **Center / Degrees / Size** | 分别微调世界坐标中心、欧拉角度数和局部三轴完整边长。可用 Ctrl + 单击输入数值 |
| **At view target / Frame box / Align axes** | 在当前观察中心重建盒子、移动相机查看当前盒子、清除旋转 |
| **Add / Remove / Reset all** | 增减盒子或恢复打开工具时的初始配置，最多 16 个盒子 |

黄色线框为当前编辑的盒子。用 **Box** 下拉框切换，Truck 的 Box 1 覆盖车身，Box 2–5 补足轮胎。多个盒子取并集。绿色高亮和实时数量包含所有盒子内未删除的高斯，重叠区域只计一次。按高斯中心在三维空间中的位置判断，遮挡面背后的高斯也参与选取。关闭 **Highlight inside** 只隐藏高亮。

盒选预览使用独立的 GPU 掩码，保留图层原有的选区、颜色和变换。**Build proxy** 直接读取预览掩码，空选区不能构建。构建后用 **Edit boxes** 丢弃当前形变并返回原来的盒子。关闭面板、切换选区模式或图层会结束盒选。盒子仅在本次会话内保留。

自动化测试 `mesh_proxy_gizmo` 在 ImGui 中回放鼠标拖动，`mesh_proxy_gpu` 检查图层变换、重叠、删除标志和空选区。运行 `--mesh-proxy-demo` 时，程序使用相同的 GPU 掩码构建代理，并在 `validation.json` 的 `boxSelectionMismatches` 字段记录与原始 CPU 包围盒逐行比对的差异数。

## 论文方法与实现选择

- [Scaffold.cpp](../../src/mesh_proxy/Scaffold.cpp) 通过自适应八叉树评估累积不透明度 `1 − ∏(1 − αᵢ Gᵢ)`，从外部洪泛填充并提取外壳。用二值 Surface Nets 生成四边形，再按对角之和选择局部 Delaunay 对角线。采用 4σ 截断，最小尺度为 0.45 个体素。Truck 预设分辨率为 64，阈值为 0.42。
- [Binding.cpp](../../src/mesh_proxy/Binding.cpp) 根据协方差生成四面体控制点。在存在稳定等值面时取不透明度 0.1，峰值不高于 0.1001 时回退到峰值的 10%。每个控制点用 BVH 搜索最近的三个三角形，按点到面片的距离倒数归一化权重。
- [Deformation.h](../../src/mesh_proxy/Deformation.h) 与 [evaluate.cu](../../src/mesh_proxy/evaluate.cu) 按论文式 (1) 混合各面片给出的控制点位移。投影在三角形外时，以最近边或顶点为锚点，在新边的外法线或新顶点的外法锥内保持欧氏距离。由四点的一、二阶矩恢复中心和协方差，再用对称 Jacobi 分解写回尺度与四元数。每次从静止状态求值，避免重复编辑产生累计误差。
- [MeshEdit.cpp](../../src/mesh_proxy/MeshEdit.cpp) 在光源空间栅格化 512 × 512 深度图。将顶点光照增益插值到控制点，再调制高斯的基础颜色。高阶球谐系数保持原值。投影仅覆盖同层高斯，无法移除训练时已经记录在场景中的暗斑，也无法补全车轮移开后露出的遮挡区域。

上述邻居数、滤波参数、低不透明度处理、顶点映射细节和光照实现是本次复现的选择。原论文使用 Unity，本实现采用 C++ 和 CUDA。Truck 是额外的验证场景。

## Truck 实测记录

以下为 RTX 4070 Laptop GPU 上一次 Release 运行的结果。计时不包含模型加载、CUDA 首次编译、渲染和截图，单次更新耗时不能直接换算为视口帧率。

| 检查项 | 结果 |
|---|---:|
| 全场景高斯数 / 绑定并移动的高斯数 | 2,541,226 / 464,854 |
| 代理顶点 / 三角形 | 8,037 / 16,312 |
| 纯形变时选区外位置、尺度、旋转或颜色有变化的行数 | 0 |
| 无效形变结果 / 光照阶段透明度变化数 | 0 / 0 |
| 接收到投影且 RGB 改变的未绑定高斯数 | 36,954 |
| CPU 与 GPU 比较样本数 | 4,114 |
| 中心最大误差 / 协方差列向量最大误差 | 2.67 × 10⁻⁷ / 3.58 × 10⁻⁸ |
| 提取 / 绑定 | 336.36 ms / 373.71 ms |
| 形变更新 / 带光照与投影的更新 | 1.08 ms / 8.32 ms |

对抽样的 35,854 个外部控制点与面片的绑定关系，分别在单面片映射前后计算点到闭三角形的距离，再对绝对差取均值。重心坐标外推为 **3.77 × 10⁻⁴**，固定外部距离为 **4.38 × 10⁻⁸**，单位为模型局部长度。该指标在多面片混合前计算，只验证映射的几何性质，不能代表整幅图像的画质提升。
