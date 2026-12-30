# Lab 计算能力与 Provider

调用方提出一个稳定的能力名，如 `dataset.inspect`。宿主根据输入类型、运行环境和版本选择实现，把已核准的代码交给 [Lab 监督进程](../../python/splatshop/lab/supervisor.py)。更换实现只需更新 Python 注册和实现包。原生 MCP 的工具清单不随算法数量增长。

| 内置能力 | 默认 Provider | 输入 | 输出指标 |
|---|---|---|---|
| `dataset.inspect` | `colmap.inspect` | 已登记的 COLMAP 数据集目录 | `cameras`、`points`、`images`、`registered`、`missing` |
| `gaussian.inspect` | `gaussian.inspect` | 已有的静态 3DGS 快照 | `rows`、`live`、`selected`、`deleted` |
| `file.inspect` | `file.inspect` | 已登记的单文件或任务产物 | `bytes` 和可读取的 PLY 顶点数 `vertices` |

三个内置实现均为 `1.0.0`，使用 CPU 和 Python 3.10+ 标准库。COLMAP 检查器读取 `sparse/0` 或 `sparse` 下二进制相机和点文件的数量字段，解析 `images.bin` 配准记录，与 `images` 下相对文件名核对。它只检查索引和图像是否齐全，不能验证图像解码、相机精度或重建质量。当前未内置训练器，也不会安装 gsplat、InstantGS 或依赖。

## 不启动编辑器，检查一组照片

在仓库根目录打开 PowerShell 7。将素材根目录下的 `bonsai` 换为自己的数据集目录。输出目录和素材目录可分开保存。

```powershell
$env:PYTHONPATH = (Resolve-Path .\python).Path
$env:SPLATSHOP_MCP_OUTPUT_ROOT = (New-Item -ItemType Directory -Force -Path .\build\lab-workspace).FullName
$env:SPLATSHOP_LAB_ASSET_ROOT = 'E:\datasets'
python -B -m splatshop.lab capabilities
python -B -m splatshop.lab providers '{"capability":"dataset.inspect"}'
python -B -m splatshop.lab register_asset '{"name":"photos","kind":"dataset","path":"bonsai"}' --approve
python -B -m splatshop.lab assets
python -B -m splatshop.lab compute '{"capability":"dataset.inspect","asset":"photos@1","wait":20}' --approve
```

若不设置 `SPLATSHOP_LAB_ASSET_ROOT`，素材根目录默认为输出根目录。CLI 的 `--asset-root` 或 SDK 的 `Lab(asset_root=...)` 也可以指定该目录。后续调用使用相同的根目录。素材必须位于受信任的根目录内，且与 `splatshop-lab` 内部目录分开。登记只保存相对位置、文件数、总大小和内容摘要，原文件仍保留在原处。目录摘要覆盖相对路径和各文件内容，拒绝链接和多重硬链接。首次登记和每次执行都会读完整输入，需为大型数据集预留时间。

再次以同一名称登记会生成 `photos@2`。旧引用不会自动指向新内容。若源文件被改动或移走，旧版本无法执行。保留可复现版本需要同时保留对应输入和运行环境。将版本保存在不同目录可以同时使用多个版本。

## 从助手或 SDK 运行

[内置助手](../editor/experiments.md) 的 `/lab` 命令和模型共用 [命令分派器](../../python/splatshop/lab/commands.py)。模型可查 `capabilities`、`providers`、`assets`、`asset`，用 `compute` 运行。模型只能提交资产引用或快照 ID。登记素材、登记任务产物、选择 Provider 搜索目录均由本地主机执行。不要把密钥放进参数、名称或数值指标。

```text
/lab capabilities
/lab providers {"capability":"gaussian.inspect"}
/lab assets
/lab asset {"asset":"photos@1"}
/lab compute {"capability":"dataset.inspect","asset":"photos@1","provider":"colmap.inspect","version":"1.0.0","wait":15}
/lab capture {"id":7}
/lab compute {"capability":"gaussian.inspect","snapshot":"<上一步返回的32位ID>","wait":15}
/lab status {"job":"<任务ID>"}
```

每个任务使用 `asset` 或 `snapshot` 之一。导出新快照需要编辑器，处理已有快照可以离线运行。SDK 的 `compute` 立即返回任务 ID，命令接口的 `wait` 为 0 至 60 秒的轮询时间，不影响任务预算。

```python
from splatshop.lab import Lab

def approve(proposal):
    print(proposal)  # 在可信的本地界面展示实际脚本、解释器、输入和预算
    return input("确认执行该本地操作？[yes/N] ") == "yes"

lab = Lab(approve=approve)
job = lab.compute("dataset.inspect", asset="photos@1", timeout=120, threads=2, max_bytes=2**20)
state = lab.wait(job, timeout=150)
if state["status"] == "succeeded":
    print(state["metrics"])
    report = lab.register_artifact(job, "report")
    next_job = lab.compute("file.inspect", asset=report["asset"])
    print(lab.wait(next_job))
```

使用 `status`、`list`、`cancel`、`resume` 管理任务。恢复失败、超时、取消或中断的任务会创建新任务并再次请求批准。恢复时必须能找到原 Provider、版本、代码摘要、解释器、设备、参数和输入。若原任务写入了 `output/checkpoint.bin`，监督进程通过 `SPLATSHOP_CHECKPOINT` 传入它。断点内容由实现自行解释。没有断点的任务会重新运行。

## 接入一个新实现

1. 选用 [注册表](../../python/splatshop/lab/providers.py) 已定义的能力。全新的输入输出契约由受信任的 Python 宿主使用 `lab.providers.register_capability(Capability("project.convert", "dataset", "file"))` 注册。可传入自建 `ProviderRegistry`，使用 `Lab(providers=registry)`。
2. 参考 [示例清单](../../examples/providers/byte_stats/provider.json) 和 [示例入口](../../examples/providers/byte_stats/run.py)，在独立子目录写入 `provider.json` 与单文件 `run.py`。清单只声明名称、已有能力、数字三段版本、设备、可选环境名、优先级和摘要。修改脚本后更新版本和 SHA-256。摘要基于 UTF-8 文本，将换行统一成 LF。
3. 宿主显式调用 `lab.providers.discover(path)`，或在启动前设置 `SPLATSHOP_LAB_PROVIDER_ROOT`。该目录只放审核过的实现。发现阶段读取清单并校验源码，不导入模块。清单不能指定命令、额外可执行文件或安装步骤。加载失败时整批新实现均不登记。
4. 按输入类型、版本、设备、环境和本地解释器是否存在筛选。自动选择优先级最大的候选，其次按数字版本，再按名称排序取最大值。显式指定的条件必须全部匹配。任务开始后失败不会切换到其他实现。CUDA 能力和依赖可用性需由实现检查。
5. 新增成功、拒绝、错误输入、超预算和产物完整性测试。执行 `python -B tests/architecture/test_providers.py` 和 `python -B tests/editor/test_lab.py`。

尝试示例时，先用上面的 SDK 生成 `report@1`，或替换为任意已登记的文件。

```powershell
$env:SPLATSHOP_LAB_PROVIDER_ROOT = (Resolve-Path .\examples\providers).Path
python -B -m splatshop.lab providers '{"capability":"file.inspect"}'
python -B -m splatshop.lab compute '{"capability":"file.inspect","provider":"example.byte_stats","asset":"report@1","params":{"sample_bytes":4096},"wait":10}' --approve
```

## 执行与产物约定

- 任务沿用 [Lab 文件协议和权限边界](../editor/experiments.md)。`SPLATSHOP_INPUT_KIND` 为 `dataset`、`file` 或 `snapshot`，`SPLATSHOP_INPUT` 指向对应目录或文件。`SPLATSHOP_PARAMS` 指向 JSON。实现应逐项校验参数，禁止把模型输入拼为命令、导入路径或任意读写路径。
- 每次运行都需要人工或受信任宿主批准 `run_python`。CLI 的 `--approve` 仅用于已检查的本地代码。脚本拥有当前用户权限，独立进程和环境变量过滤无法提供操作系统级隔离。内容摘要用于检测变化，不能证明代码可信。
- `device` 支持 `cpu` 和 `cuda`，后者复用工作区 GPU 锁。`environment` 只接受工作区已配置的命名环境。默认解释器由 `SPLATSHOP_LAB_PYTHON` 或当前 Python 决定。`timeout` 限制运行时间，`max_bytes` 限制日志与产物总量，`threads` 设置常用计算库线程数。
- 将声明的 `kind` 和可选的最多 32 个有限数值指标写入 `SPLATSHOP_OUTPUT/result.json`。`analysis` 使用该报告作为产物。`file` 另写固定的 `artifact.bin`。只有快照任务可产生 `selection` 或 `layer`，写入 `candidate.bin` 后仍需通过现有的预览、审阅和撤销流程。
- 成功任务的 `artifact` 返回文件名、字节数和摘要。SDK 的 `register_artifact(job, name)` 或 CLI 的 `register_artifact` 会验证文件，再登记为可供后续任务使用的文件引用。清理原任务目录会使引用失效。
