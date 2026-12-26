"""World-space box union for any static layer. No editor or network access needed."""

import json
import os
from pathlib import Path
import struct

source = Path(os.environ["SPLATSHOP_INPUT"])
out = Path(os.environ["SPLATSHOP_OUTPUT"])
params = json.loads(Path(os.environ["SPLATSHOP_PARAMS"]).read_text(encoding="utf8"))
info = json.loads((source / "manifest.json").read_text(encoding="utf8"))
matrix = info["layerToWorld"]
boxes = params["boxes"]
if not boxes or any(len(b) != 6 or any(b[i] >= b[i + 3] for i in range(3)) for b in boxes):
    raise ValueError("Provide [xmin, ymin, zmin, xmax, ymax, zmax] boxes")
device = os.environ["SPLATSHOP_DEVICE"]
if device == "cuda":
    import numpy as np
    import torch

    rows = np.memmap(
        source / "rows.bin", mode="r", dtype="<f4", shape=(info["count"], info["stride"] // 4)
    )
    transform = torch.tensor(matrix, device=device, dtype=torch.float64)
    with (out / "candidate.bin").open("wb") as f:
        for block in np.array_split(rows, max(1, len(rows) // 131072)):
            xyz = torch.tensor(block[:, :3].copy(), device=device, dtype=torch.float64)
            world = xyz @ transform[:3, :3].T + transform[:3, 3]
            selected = torch.zeros(len(block), device=device, dtype=torch.bool)
            for box in boxes:
                b = torch.tensor(box, device=device, dtype=torch.float64)
                selected |= ((world >= b[:3]) & (world <= b[3:])).all(dim=1)
            live = torch.tensor((block[:, 12].copy().view("<u4") & 2) == 0, device=device)
            f.write((selected & live).byte().cpu().numpy().tobytes())
    device = torch.cuda.get_device_name()
else:
    # Portable reference path, including a dependency-free project venv.
    row = struct.Struct("<3f36xI" + str(info["stride"] - 52) + "x")
    a, b, c = matrix[:3]
    with (source / "rows.bin").open("rb") as f, (out / "candidate.bin").open("wb") as g:
        while block := f.read(row.size * 32768):
            mask = bytearray()
            for x, y, z, flags in row.iter_unpack(block):
                u = a[0] * x + a[1] * y + a[2] * z + a[3]
                v = b[0] * x + b[1] * y + b[2] * z + b[3]
                w = c[0] * x + c[1] * y + c[2] * z + c[3]
                mask.append(
                    not (flags & 2)
                    and any(
                        x0 <= u <= x1 and y0 <= v <= y1 and z0 <= w <= z1
                        for x0, y0, z0, x1, y1, z1 in boxes
                    )
                )
            g.write(mask)
(out / "result.json").write_text(json.dumps({"kind": "selection", "device": device}), encoding="utf8")
