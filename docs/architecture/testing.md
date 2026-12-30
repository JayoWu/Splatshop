# 验证编辑器、MCP 和 Codex

从仓库根目录运行。脚本需要 Python 3.10 或更高版本。自动检查只连接专用测试实例，避免给正在编辑的场景发测试命令。

## 无 GPU 检查

~~~powershell
python -B tests/architecture/test_contract.py
python -B tests/architecture/test_providers.py
~~~

第一项核对 C++ 注册、权限分组、助手路由、SDK 枚举、私有操作边界和桥接版本冲突。第二项使用临时工作区测试提供者、资产、校验和续跑。[CI](../../.github/workflows/architecture-check.yml) 同时编译独立选区和渲染器测试。这组检查无需模型密钥、CUDA 或 Codex。

## 默认构建和 Codex

先按 [Windows 构建说明](../../README.zh-CN.md#编译与启动) 配置依赖。以下命令使用已配置的 Visual Studio 构建目录。

~~~powershell
cmake -S . -B build -DSPLATSHOP_ENABLE_MCP=ON -DSPLATSHOP_ENABLE_GAUSSIAN_SELECTOR=ON -DSPLATSHOP_BUILD_EDITOR_TESTS=ON -DSPLATSHOP_BUILD_MCP_TESTS=ON
cmake --build build --config Release --parallel 4
ctest --test-dir build -C Release --output-on-failure
python -B scripts/splatshop_mcp_bridge.py --check
python -B scripts/verify_codex_mcp.py
~~~

- 默认路径按 `SPLATSHOP_EXECUTABLE`、`build/Release`、`build`、`build/RelWithDebInfo`、`build/Debug` 的顺序解析。`--check` 显示实际文件并检查原生目录，无需启动图形界面。非标准目录请显式指定完整可执行文件路径。
- 用能访问此受信任项目的 Codex CLI 运行最后一项。它新建临时项目会话，通过 `mcpServerStatus/list` 比对名称、说明、参数、权限和资源，不发送模型请求。完整构建应得到 70 个工具和 5 个资源。已有会话可能保留启动时的目录。重新连接项目 MCP 或新开项目会话后核对。
- `python -B scripts/verify_codex_mcp.py --live` 还会调用 `editor_state` 和 `experiment_session`。这会连接已配置的服务，若端口空闲则可能启动编辑器。建议先启动使用独立端口和临时令牌的测试实例，并让验证进程继承相同的 `SPLATSHOP_MCP_PORT` 与 `SPLATSHOP_MCP_TOKEN`。不要打印令牌。
- 桥接程序首次连接时逐项比较本机 HTTP 服务和该可执行文件的目录。发现不一致会在转发操作前停止。更新程序或更换端口后重新连接，不会自动重试写操作。
- 在独立目录尝试 `SPLATSHOP_ENABLE_GAUSSIAN_SELECTOR=OFF`，用 `ctest -R mcp_catalog` 检查 67 个工具和 4 个资源。关闭 MCP 时同时关闭 `SPLATSHOP_BUILD_MCP_TESTS`，保留 `SPLATSHOP_BUILD_EDITOR_TESTS=ON` 来检查独立编辑能力。

## Truck GPU 验收

Truck 和 MCP 集成测试默认设置 `SPLATSHOP_TEST_DISPLAY=secondary`。编辑器在可容纳测试窗口的副屏上显示，不主动获取焦点。没有合适的副屏时保持隐藏。需要全程隐藏时可在启动测试前设置 `$env:SPLATSHOP_TEST_DISPLAY = 'hidden'`。普通启动不设置这个变量，原有窗口行为不变。

使用带 Windows、CUDA、Python、MCP、AI Assistant、GaussianSelector 和上述测试选项的独立构建目录。`SPLATSHOP_TRUCK_MODEL` 必须指向 Tanks and Temples 的 Truck 30,000 轮原始 PLY。带测试入口的程序命名为 `SplatEditorParity`，只用于自动化。

~~~powershell
cmake -S . -B build/truck -DSPLATSHOP_ENABLE_MCP=ON -DSPLATSHOP_ENABLE_AI_ASSISTANT=ON -DSPLATSHOP_BUILD_EDITOR_TESTS=ON -DSPLATSHOP_ENABLE_GAUSSIAN_SELECTOR=ON "-DSPLATSHOP_TRUCK_MODEL:FILEPATH=$env:SPLATSHOP_TRUCK_MODEL"
cmake --build build/truck --config Release --target check_truck --parallel 4
~~~

`check_truck` 依次运行 `truck_parity`、`truck_sdk`、`truck_skills`、`truck_lab`、`truck_render`。每项使用独立编辑器和临时端口。Lab 工作进程默认走 CPU，设置 `SPLATSHOP_TEST_DEVICE=cuda` 和 `SPLATSHOP_LAB_PYTHON` 可指定带 PyTorch 的本机解释器。测试使用本地模型响应样例驱动审批流程，不需要云端密钥。
