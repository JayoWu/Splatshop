# Splatshop

English · [中文](README.zh-CN.md) · [Extension guide](docs/architecture/overview.md) · [Verify Codex MCP](docs/architecture/testing.md)

Paper: [Splatshop: Efficiently Editing Large Gaussian Splat Models](https://diglib.eg.org/bitstream/handle/10.1111/cgf70214/cgf70214.pdf), Markus Schütz, Christoph Peters, Florian Hahlbohm, Elmar Eisemann, Marcus Magnor, Michael Wimmer, Computer Graphics Forum 2025

Splatshop is a CUDA-based editor for [Gaussian splat models](https://github.com/graphdeco-inria/gaussian-splatting). Use it to clean up reconstructions, assemble assets, paint splats, and compose scenes. This fork renders static 3D Gaussians, point clouds, triangle meshes and TSOG 4D Gaussian clips in one viewport. It also includes Camera Studio, GaussianSelector, and tools for measurement and experimental rendering.

An example data set is available [here](http://users.cg.tuwien.ac.at/mschuetz/permanent/splatmodels.zip). Unpack it, then drag&drop it into the editor. The garden splat model is from [Inria 3DGS](https://github.com/graphdeco-inria/gaussian-splatting), and originates from [Mip-NeRF 360: Unbounded Anti-Aliased Neural Radiance Fields](https://ieeexplore.ieee.org/stamp/stamp.jsp?tp=&arnumber=9878829). 

The March 2025 Windows binary is an upstream release. Build this fork from source for the features described below. [Upstream Windows binary](http://users.cg.tuwien.ac.at/mschuetz/permanent/Splatshop_2025.03.21_v0.01f.zip)

<img src="docs/paint_vr.gif" width="45%"/> <img src="docs/transform_vr.gif" width="45%"/>

### Features

- **AI Assistant** on Windows connects to Codex through ChatGPT sign-in, the OpenAI API, or a custom OpenAI-compatible endpoint. Open **AI Assistant** in the menu, choose a model and review the requested edits and image access. [Setup and privacy](docs/ai_assistant/usage.md)
- **MCP agent control** supports project I/O, Gaussian PLY export, layer edits, screen and 3D selections, painting, color correction, three-point alignment, depth picking, GaussianSelector, Mesh Proxy, TSOG playback, Camera Studio keyframes, path files, AVI recording and viewport images. Agents can also import glTF/GLB, adjust point size and mesh materials, display wireframes, measure distances, capture depth maps, resize the window and switch between four views, Core-Tail and RaDe-GS. Choose **Dev → MCP / Agent control → Start local MCP** to connect an existing editor. [Setup and examples](docs/mcp/usage.md)
- **Python SDK** connects to a running local editor with Python 3.10+ and no extra runtime packages. Group edits into one undo step or track and cancel GaussianSelector and Mesh Proxy jobs. [SDK guide and Truck test](docs/editor/usage.md)
- **Splatshop Lab** runs approved Python experiments on Gaussian snapshots, previews reversible results and saves reusable, versioned skills. Use **Task Manager → Experiments** to resume or review work. [Setup and examples](docs/editor/experiments.md)
- **Selection skills** share a three-view review and rollback workflow between the assistant and the Python SDK. Enter `/skills` or `/skill current` in the Windows assistant without a model, API key or MCP listener. [Workflow and limitations](docs/editor/vision.md)
- **Mixed scenes** combine static 3DGS, point clouds, meshes and TSOG 4DGS with a shared camera and depth-aware compositing. [Import and playback](#mixed-scene-rendering)
- **Gaussian editing** includes brush, sphere and rectangle selection, painting, transforms, layer management, undo and redo, and Windows VR editing.
- **GaussianSelector** uses foreground and background strokes within a screen-space ROI. [Usage guide](docs/gaussian_selector/usage.md)
- **Camera Studio** edits, previews and records camera paths. [Camera Studio](#camera-studio)
- **Measurement and rendering** include four depth-picking methods, four-view rendering, Sort-Free weighted sums, Core-Tail transparency and RaDe-GS geometry visualization.
- **CUDA development** supports runtime kernel compilation and reload. The optional perspective-correct renderer uses models trained with the corresponding method. [HTGS reference](https://github.com/nerficg-project/HTGS)

### Research Reproductions and Experimental Rendering

This fork includes viewer-side reproductions and adaptations of several Gaussian-splatting papers. These implementations focus on interactive inference and visualization inside Splatshop; they do not reproduce the papers' complete training pipelines, loss functions, or benchmark results.

| Feature | Reference | Implementation in Splatshop | How to enable |
|---|---|---|---|
| **Mesh Proxy** | [Mesh-Driven 3D Gaussian Splat Manipulation](https://biblio.ugent.be/publication/01KVFZDHCW79W16HEAP171NCP9) (I3D Companion 2026) | Extracts a triangle mesh from a static Gaussian layer or selection. Edit the mesh to deform splats, preview directional lighting and cast shadows within the layer. | Open **Dev → Open Mesh Proxy**. Choose **3D Bounding Box** to move, rotate or scale a box and preview the selected splats in green. Click **Build proxy** to bind them. [Truck demo and validation (中文)](docs/mesh_proxy/usage.md) |
| **Inversphere** | The inversion styles follow [VoxelKei's radial profile](https://x.com/VoxelKei/status/2078421709418287122) and [Keenan Crane's explanation](https://x.com/keenanisalive/status/2078189577165238716). | **Natural** and **Glass** fold the scene around a point in free space. **Crystal** keeps the original geometry inside a refractive sphere. | Choose **Render → Inversphere**, pick a style and click **Auto fit**. [Controls and limitations](#inversphere) |
| **Sort-Free** | [Sort-Free Gaussian Splatting via Weighted Sum Rendering](https://arxiv.org/abs/2410.18931) (ICLR 2025) | Bypasses depth/fragment sorting and uses exponential depth-weighted sum rendering. The current viewer uses fixed weighting parameters and can be used to compare sort-free rendering on loaded models; reproducing the paper's full quality also requires its training procedure and learned view-dependent opacity. | In **Appearance**, select **Splat Renderer -> Sort-free**. |
| **Core-Tail** | [Efficient Perspective-Correct 3D Gaussian Splatting Using Hybrid Transparency](https://fhahlbohm.github.io/htgs/) (Eurographics 2025) | Reproduces the hybrid-transparency blending component on the regular 3DGS path: the first `K` sufficiently opaque fragments form an exactly alpha-blended core, while the remaining fragments are accumulated in an order-independent tail. | Select **Splat Renderer -> 3DGS**, then **Core-Tail**. Adjust **Core K**, **Core alpha cutoff**, and **Core blend opacity** in the controls. |
| **RaDe-GS Geometry** | [RaDe-GS: Rasterizing Depth in Gaussian Splatting](https://arxiv.org/abs/2406.01467) | Reproduces the ray-plane geometry evaluation used to obtain alpha-composited expected depth and camera-space normals from ordinary 3D Gaussians. | Enable **RaDe-GS geometry** in **Appearance**, open **Controls**, then choose **Color**, **Expected depth**, or **Camera-space normal**. |

The experimental renderers are selectable at runtime and CUDA kernels are compiled when the application starts. Some combinations use different intermediate data layouts, so enabling **RaDe-GS geometry** intentionally switches rendering to the compatible staged 3DGS path.

### Inversphere

To put a subject in a crystal ball, select its Gaussians in **3DGS** and finish the selection tool. Choose **Render → Inversphere → Crystal → Auto fit**. The sphere encloses the selection in world space and hides splats outside. Enable **Selection only** to hide unselected splats inside the sphere as well. Crystal hides the selection highlight.

With no selection, leave **Selection only** off and use **Auto fit** to estimate a sphere from visible Gaussians. Adjust **Center** and **Radius**, then click **Fit sphere** to reframe. **Restore 3DGS** returns to the camera saved before the first framing action.

For a folded landscape, use **Natural** (default) to keep the scene's silhouette on a dark background, or **Glass** to fold the exterior into a glass shell. **Auto fit** estimates a clear center near the subject. **From camera** uses the current eye position instead. Both actions move the camera to the opposite side to face the folded subject. In Crystal, **Auto fit** preserves the viewing direction. Use **Fold** and **Unfold** to animate inversion.

All styles offer **Floater filter** for isolated splats and **Stretch limit** for oversized streaks. Reduce either if fine details fade. **Glass** and **Crystal** use screen-space refraction and dispersion with **Studio** ([atelier panorama](resources/crystal/atelier.jpg)) or **Dark** lighting. Set **Glass strength** to zero to disable the optical pass. Refraction samples the rendered view and cannot reveal hidden surfaces.

The preview leaves layers, selection and edit history intact. It renders Gaussian color only while the effect is active. Switch back to **3DGS** for meshes, point clouds, screen selection and depth picking. [MCP and Python settings (中文)](docs/architecture/render-backend.md#微缩水晶球)

### Two-Point Measurement and Depth Picking

Click **Measure** in the toolbar, choose a depth-picking method, and press **Start measurement**. Pick two locations to display their Euclidean distance in world units. Measurements remain visible as an overlay and can be removed individually.

| Depth method | Description | Typical use |
|---|---|---|
| **First transmittance crossing** | Selects the first Gaussian after accumulated transmittance falls below the configurable `T` threshold. | Stable front-surface picking with an adjustable opacity threshold. |
| **Weighted expected depth** | Computes depth from alpha-contribution-weighted samples along the pixel ray. | Smooth depth estimates on opaque or softly blended surfaces. |
| **Maximum-weight Gaussian depth** | Uses the depth of the Gaussian with the largest alpha contribution. | Picking the dominant local surface without averaging foreground and background depths. |
| **CDF/PDF multi-surface depth** | Builds a per-ray depth distribution, smooths its PDF, detects multiple peaks, and lets the user select or drag to the intended surface before accepting each endpoint. This reproduces the multi-modal depth-distribution and peak-selection idea from [TSPE-GS: Probabilistic Depth Extraction for Semi-Transparent Surface Reconstruction via 3D Gaussian Splatting](https://arxiv.org/abs/2511.09944), adapted here for interactive measurement rather than the paper's full surface-reconstruction pipeline. | Disambiguating multiple visible surfaces, including geometry behind glass or other semi-transparent regions. |

For CDF/PDF picking, click a ray and wait for its GPU samples. The selector shows the PDF in yellow, CDF in blue, detected peaks in orange, and the selected depth in green. Choose a detected peak or drag the green marker, accept the point, and repeat for the second endpoint.

### Known Issues
<ul>
	<li> Academic Prototype - expect a fair amount of bugs and crashes -> Consider it an "alpha" version.
	<li> VR only on windows - No idea how to include OpenVR on linux. 
	<li> CUDA Driver API - Long startup because CUDA compiles at runtime. 
	<li> Undo and redo may not cover all functionality yet. 
	<li> Undo of translate/scale/rotate is currently lossy. Especially scale is prone to loss of precision when scaling too far down. 
	<li> App freezing: Line rendering caused freezes on RTX 20xx series cards. That was fixed, but there is a chance that triangle models in VR mode may also freeze RTX 20xx series cards. 
</ul>

## Installing

<details>
<summary>Windows</summary>

Use Visual Studio 2022 with the C++ desktop workload and Windows SDK, CMake 3.22 or later, the CUDA Toolkit 12.4 or later, a compatible NVIDIA GPU and driver, and the zlib and libwebp development libraries.

Run from the repository root in PowerShell.

```powershell
cmake -S . -B build -G "Visual Studio 17 2022" -A x64
cmake --build build --config Release --parallel
.\build\Release\SplatEditor.exe
```

If zlib or libwebp are installed outside CMake's default search paths, pass `-DZLIB_ROOT` and `-DWebP_DIR` when configuring. `WebP_DIR` should point to the directory containing the WebP CMake package. Launch from the repository root so the editor can find its CUDA sources and resources. [Windows dependency configuration](doc/运行.md)

</details>

<details>
<summary>Linux</summary>

Use GCC and G++ 14, CMake 3.22 or later, CUDA Toolkit 12.4 or later with a compatible NVIDIA driver, and development packages for OpenGL, TBB, zlib and libwebp. Set `CUDA_PATH` to your toolkit installation and run from the repository root.

```bash
export CUDA_PATH=/usr/local/cuda-12.4
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DCUDAToolkit_ROOT="$CUDA_PATH"
cmake --build build --parallel
./build/SplatEditor
```

</details>

### Mixed scene rendering

Drop several files into the editor together or pass their paths to `SplatEditor`. Layers use the coordinates from their source files, so align the axes, origin and units before combining assets from different sources. Double-click a layer in **Layers** to frame it. Select a point cloud to adjust point diameter.

| Layer | Supported input |
| --- | --- |
| Static 3D Gaussians | Binary little-endian 3DGS PLY with spherical harmonics up to degree 3 |
| Point cloud | ASCII or binary little-endian PLY with XYZ and optional RGB |
| Mesh | OBJ polygons with optional vertex colors, or static glTF/GLB triangles with node transforms, vertex colors and base-color textures |
| 4D Gaussians | TSOG v1 and compatible legacy v4 packages in static, discrete-frame or continuous-time mode |

Meshes and point clouds render as opaque geometry. A nearer opaque surface occludes Gaussians behind it. The glTF path renders static geometry with base color. **Save** exports editable static Gaussian layers. Reopen a mixed scene by loading its source assets again.

To generate and open the three static sample layers on Windows, run these commands from the repository root. Python is used here to generate the samples.

```powershell
python examples/hybrid_scene/generate.py build/hybrid-demo
.\build\Release\SplatEditor.exe build/hybrid-demo/amber-gaussians.ply build/hybrid-demo/blue-mesh.obj build/hybrid-demo/mint-points.ply
```

### TSOG playback

Open a `.tsog` file and select its layer in **Layers**. Use **Pause / Play** to control playback, **Time** to pause and seek, **Loop** to repeat, and **Speed** to choose 0.25× to 4×. Each clip has its own timeline. TSOG clips play visually with embedded audio muted. The decoder supports up to 10 million Gaussians per file and 64 million pixels per attribute image.

Download the upstream two-million-Gaussian, five-second sample to try continuous playback. The source provides separate terms for the example media. [Sample provenance and rights](https://github.com/OpsiClear-4DGS/tsog/blob/main/examples/README.md)

```powershell
New-Item -ItemType Directory -Force build/tsog-demo | Out-Null
curl.exe -fL https://raw.githubusercontent.com/OpsiClear-4DGS/tsog/1813a0a1882208ea6600b8fea2d4e8ad827fde81/examples/slop-example.tsog -o build/tsog-demo/slop-example.tsog
.\build\Release\SplatEditor.exe build/tsog-demo/slop-example.tsog
```

Add other asset paths to the same launch command or drop them into the window to mix them with the clip. The Chinese run guide includes the sample checksum and a smaller legacy v4 fixture. [Build and sample guide](doc/运行.md)

### Regression tests

On Windows, reconfigure the build with the test options enabled, then build and run CTest. Keep any dependency paths used in your initial configuration.

```powershell
cmake -S . -B build -DSPLATSHOP_BUILD_HYBRID_SCENE_TESTS=ON -DSPLATSHOP_BUILD_CAMERA_STUDIO_TESTS=ON -DSPLATSHOP_BUILD_GAUSSIAN_SELECTOR_TESTS=ON
cmake --build build --config Release --parallel
ctest --test-dir build -C Release --output-on-failure
```

The suite covers PLY, OBJ and glTF import, GPU compositing in perspective and orthographic views, TSOG decoding and playback, Camera Studio, and GaussianSelector.

### GaussianSelector (Windows)

GaussianSelector is integrated into the main editor and enabled by default.
To update an existing build that cached the feature as OFF, run from the repository root:

```powershell
cmake -S . -B build -DSPLATSHOP_ENABLE_GAUSSIAN_SELECTOR=ON -DSPLATSHOP_FETCH_GAUSSIAN_SELECTOR_DEPS=ON
cmake --build build --config Release --target SplatEditor -- /m
.\build\Release\SplatEditor.exe
```

The first configuration fetches pinned igraph sources unless a local source is supplied.
Click **Dev** next to **Dev&Debug**, then expand **GaussianSelector**.
Existing Sort-Free, Core-Tail and RaDe-GS controls remain in their original locations.
See [GaussianSelector usage](docs/gaussian_selector/usage.md) for ROI, strokes and selection history.

### Camera Studio

Open **Dev -> Camera Studio -> Open Camera Studio**. Two in-app panels appear: **Camera Trajectory** and **Camera Preview**; the existing main viewport remains the scene overview.

- **Create a path:** capture the current main view, insert cameras after the selection, click to add cameras on an XY/XZ/YZ plane, draw a stroke, or generate an orbit. The drawing canvas uses a sampled scene map; **Refresh map** updates it after scene changes. Middle drag pans the map and the mouse wheel zooms it.
- **Adjust cameras:** select a numbered marker in the map, list, or main scene. Drag map markers to change position, use the main scene's move/rotate gizmo (**T/R**), or edit position, rotation, vertical FOV, and segment duration numerically. Drag the selected camera preview to adjust its aim. **Edit selected in main view** switches the existing viewport to that camera: left drag aims, right drag pans, wheel/WASD move, and Q/E move vertically; **Back to overview** restores the overview camera.
- **Play:** use **Play path**, pause/stop, scrub the timeline, adjust speed, or repeat playback. **Follow path in main view** optionally drives the main camera; otherwise playback stays in the independent preview. Paths support centripetal Catmull-Rom position smoothing, quaternion rotation interpolation, and closed loops.
- **Save:** camera paths and output settings are saved to a separate JSON file, with path-specific undo/redo. This file is independent of the scene file.
- **Record:** **Record whole path** writes a silent **AVI/MJPEG** video using the existing JPEG encoder. Set resolution, FPS, quality, and output filename; frames advance deterministically even when rendering is slower than the chosen FPS. UI, trajectory markers, grid/axes, and Gaussian edit highlights are excluded. **Stop recording** finalizes the frames already written. Existing videos are protected unless overwrite is enabled; AVI recording stops before the single-file size limit.

Camera Studio uses the single desktop viewport. Opening it switches off Four Views and Stereo Framebuffer Test. Preview/video reuse the staged renderer (3DGS, Sort-Free, Core-Tail, perspective-correct, and RaDe-GS settings); the optional SoA/Bandwidth/Fragment Intersection layouts remain confined to the main viewport. Preview evaluates camera-dependent SH colors separately from the main camera's cache.


Camera Studio is organized under `src/camera_studio/`. The `camera_studio_core` library owns path sampling, editing/history, JSON persistence and recording jobs without editor, window or CUDA dependencies. The UI talks to `CameraStudioHost`; `EditorCameraStudioHost` contains the existing editor/rendering integration and releases preview resources before the graphics context shuts down. See [Camera Studio architecture](docs/camera_studio/architecture.md) for the boundaries and remaining renderer constraints.

To build and run the camera core and host-lifecycle regression tests:

```powershell
cmake -S . -B build -DSPLATSHOP_BUILD_CAMERA_STUDIO_TESTS=ON
cmake --build build --config Release --target camera_studio_tests camera_studio_lifecycle_tests
ctest --test-dir build -C Release -R camera_studio_ --output-on-failure
```

## Getting Started

### Key and Mouse (as hardcoded in ```inputHandlingDesktop.h```)

<table>
	<tr>
		<td>Right Click</td>
		<td>Cancel current action</td>
	</tr>
	<tr>
		<td>Double Click</td>
		<td>Move towards hovered splats</td>
	</tr>
	<tr>
		<td>Ctrl + z, Ctrl + y</td>
		<td>Undo, Redo</td>
	</tr>
	<tr>
		<td>1</td>
		<td>Brush-Selection Action</td>
	</tr>
	<tr>
		<td>2</td>
		<td>Brush-Deletion Action</td>
	</tr>
	<tr>
		<td>t, r, s</td>
		<td>Translate, Rotate, Scale</td>
	</tr>
	<tr>
		<td>b</td>
		<td>Painting</td>
	</tr>
	<tr>
		<td>Ctrl + D</td>
		<td>Duplicate selection to new layer</td>
	</tr>
	<tr>
		<td>Ctrl + E</td>
		<td>Merge selected layer into the one below</td>
	</tr>
</table>

<img src="docs/vr_interaction.jpg" />

### Delete and Duplicate

<table>
	<tr>
		<td><img src="./docs/gardening_0.jpg" />1</td>
		<td><img src="./docs/gardening_1.jpg" />2</td>
		<td><img src="./docs/gardening_2.jpg" />3</td>
		</tr><tr>
		<td><img src="./docs/gardening_3.jpg" />4</td>
		<td><img src="./docs/gardening_4.jpg" />5</td>
		<td><img src="./docs/gardening_5.jpg" />6</td>
	</tr>
</table>

1. Select splats with spherical selection brush.
2. Delete selection (key: del).
3. Select a patch of grass with brush selection and intersection set to "center". This avoids selecting nearby large splats.
4. Duplicate selection (key: ctrl + d), then move it with translation tool (key: t). 
5. Repeat with varying patches of grass until the hole is covered. Overlapping lighter and darker patches may result in near-seamless transitions. 

### Cleanup

<table>
	<tr>
		<td><img src="./docs/cleanup_0.jpg" />1</td>
		<td><img src="./docs/cleanup_1.jpg" />2</td>
		<td><img src="./docs/cleanup_2.jpg" />3</td>
		<td colspan="2" rowspan="2"><img src="./docs/cleanup_6.jpg" width="1500px"/></td>
		</tr><tr>
		<td><img src="./docs/cleanup_3.jpg" />4</td>
		<td><img src="./docs/cleanup_4.jpg" />5</td>
		<td><img src="./docs/cleanup_5.jpg" />6</td>
		<td></td>
	</tr>
</table>

1. Drag&Drop ply file
2. Select region of interest with spherical selection tool. 
3. Invert selection and delete (key: del).
4. Rotate until model aligns with ground plane (key: r) and translate to origin (key: t). If the ground is sufficiently densely reconstructed, you can also try using the 3-point-alignment tool, which aligns the model by specifying three points on the ground. 
5. Remove undesired splats with a combination of circular and spherical selection and deletion tools. To retain a nice circular ground, select splats with a spherical brush
6. Then select the remainder of the splats that should remain. Invert selection and delete.

### Add an asset to library

<table>
	<tr>
		<td><img src="./docs/newasset_0.jpg" /></td>
		<td><img src="./docs/newasset_1.jpg" /></td>
		<td><img src="./docs/newasset_2.jpg" /></td>
		<td><img src="./docs/newasset_3.jpg" /></td>
	</tr>
</table>

1. Select splats
2. Duplicate selection (key: ctrl + d)
3. In the layers menu, right click the duplicated layer and give it a new name.
4. Right click the layer again, and select "Create asset from Layer".

### Adding new actions to toolbar

- Choose a suitable existing action and copy it, e.g. [BrushSelectAction](./src/actions/BrushSelectAction.h).
- Rename accordingly and adapt the code to your needs. Perhaps remove the undoable parts for now.
- ```update()``` is called every frame and handles most things. 
- ```makeToolbarSettings()``` allows you do specify an imgui user interface that is shown below the toolbar while your action is active. 
- Add your action to [toolbar.h](src/gui/toolbar.h). Include it and add a Button or ImageButton, similar to other actions. When the button is clicked, create a shared_ptr of your action and call setAction(action) to activate it. It will automatically be deactivated on right-click. 
- If you need to add an icon, you can add one to [symbols.svg](resources/images/symbols.svg) and export it to symbols_32x32.png. 

## Acknowledgements

* Contributors: Markus Schütz, Christoph Peters, Florian Hahlbohm, Elmar Eisemann, Michael Wimmer
* Bernhard Kerbl, Georgios Kopanas, Thomas Leimkühler, George Drettakis for [3D Gaussian Splatting
for Real-Time Radiance Field Rendering](https://repo-sam.inria.fr/fungraph/3d-gaussian-splatting/)
* Mark Kellog for his WebGL implementation https://github.com/mkkellogg/GaussianSplats3D which helped substantially with the 3DGS implementation.
* Thomas Smith for his [GPUSorting](https://github.com/b0nes164/GPUSorting) project that is used to sort the gaussians in this project. 
* Omar's [Dear ImGui](https://github.com/ocornut/imgui). 
* This particular garden model is a pretrained model from [Inria 3DGS](https://repo-sam.inria.fr/fungraph/3d-gaussian-splatting/) and rotated to fit our editor. The garden data set originates from [Mip-NeRF 360: Unbounded Anti-Aliased Neural Radiance Fields](https://ieeexplore.ieee.org/stamp/stamp.jsp?tp=&arnumber=9878829).
* [SuperSplat](https://superspl.at/) - A web-based gaussian splat editor, from which we learned the usefullness of the ring rendering mode for editing, especially finding and removing floaters. 

## Citation

<pre>
@article{10.1111:cgf.70214,
	journal = {Computer Graphics Forum},
	title = {{Splatshop: Efficiently Editing Large Gaussian Splat Models}},
	author = {Schütz, Markus and Peters, Christoph and Hahlbohm, Florian and Eisemann, Elmar and Magnor, Marcus and Wimmer, Michael},
	year = {2025},
	publisher = {The Eurographics Association and John Wiley & Sons Ltd.},
	ISSN = {1467-8659},
	DOI = {10.1111/cgf.70214}
}
</pre>
