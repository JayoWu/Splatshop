# 新增高斯选区工具

桌面交互和 Editor API 都调用 `splat_editor::SpatialStroke`。桌面负责把鼠标、快捷键和工具栏设置转换成一系列采样。Python、MCP 和内置 Assistant 通过 Editor API 一次传入完整形状。两条路径使用同一套 CUDA 命中测试和历史记录。

## 从输入到提交

1. 在 [SpatialRules.h](../../src/editor/selection/SpatialRules.h) 定义形状和命中规则。这里的值类型同时供原生代码、CUDA 和 CPU 测试使用。
2. 在 [SpatialSelectAction.h](../../src/actions/SpatialSelectAction.h) 处理桌面采样。在 [SelectionTools.cpp](../../src/editor/operations/SelectionTools.cpp) 声明参数、检查编辑上下文并转换坐标。API 侧保留活动工具、录制和 VR 检查。交互侧允许当前工具持有同一个笔画。
3. [SelectionEdit.cpp](../../src/editor/selection/SelectionEdit.cpp) 通过 `selectionLayers` 取得可见、未锁定且已加载的静态 3DGS 图层。每个图层拥有独立的 GPU 命中掩码。拖动期间会检查图层及其存储是否仍然有效。
4. [gaussians_editing.cu](../../src/gaussians_editing.cu) 的 `kernel_spatial_hits` 计算命中。矩形始终使用最近一次采样，移动球体和笔刷累积并集。悬停只更改临时高亮。拖动期间不下载整层坐标或标记，也不修改持久选区或历史。
5. 松开鼠标或结束当前笔画时，`kernel_plan_spatial` 把命中掩码原地转换为发生变化的行，并清除临时高亮。普通选区每层只回读两个计数器。共享的 `SelectionAction` 使用相同掩码执行提交、撤销和重做。无变化时保留原有重做记录。恢复笔刷可能同时清理删除位和选择位，这两个掩码共用一个历史项。

## 坐标和默认值

| 操作 | 桌面操作 | Editor API 参数 |
| --- | --- | --- |
| 矩形 | 双向拖动。默认替换，Shift 添加，Alt 减去 | `select_rectangle` 传 `rect=[left,top,right,bottom]`，要求宽高为正 |
| 笔刷 | 逐帧连接为连续笔画，选择笔刷使用添加模式 | `select_brush` 传 1 到 128 个 `points` 及 `radiusPx`。单点是圆盘，重复点合法 |
| 球体 | 在悬停位置添加。屏幕大小会按深度换算成世界半径 | `select_sphere` 传世界坐标 `center` 和世界半径 `radius` |

屏幕工具使用最近渲染的单视口。左上角是原点，连续坐标范围从零到视口宽高。API 默认按宽高归一化，`units="pixels"` 可传原生像素。笔刷半径和 `minSplatSizePx` 始终以原生像素为单位。球形和屏幕选择都包含边界。屏幕选择允许穿透遮挡，只处理投影中心在视口内的高斯，不读取深度缓冲做可见性裁剪。

API 默认使用 `mode="replace"` 和 `intersection="center"`。桌面沿用工具栏的中心或边界设置。对照桌面笔刷或球选时传 `mode="add"`。对照边界模式时给矩形或笔刷传 `intersection="border"`。矩形检查与投影椭圆的相交，笔刷把椭圆两条半轴分别扩大笔刷半径来近似边界。最小尺寸按高斯投影的长半轴筛选。擦除和恢复是原生笔刷模式，空间选区 API 只提供选择操作。

## Python SDK

`Editor.select_rectangle`、`Editor.select_brush` 和 `Editor.select_sphere` 与原生命令共用参数语义。SDK 首个参数是图层 ID，笔刷的 `radius_px` 和 `min_splat_size_px` 对应原生 `radiusPx` 和 `minSplatSizePx`。要将多个命令合成一条历史记录，请在 `Editor.transaction()` 内用 `tx.call` 传入原生命令名称和参数。

## 验收

`editor_selection_rules` 覆盖坐标方向、相机后方、边界、退化线段、删除位及四种组合模式。配置 Truck 专用测试构建后运行 `truck_parity`，逐行比较原生手势适配器、Python、MCP 和内置 Assistant 的掩码与历史深度。该测试向原生适配器传入采样，不驱动系统鼠标。Assistant 的模型选择由本机固定响应提供，实际调用仍经过会话、审批和编辑器。
