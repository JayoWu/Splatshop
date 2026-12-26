"""Propose a layer replacement using the live selected rows, preserving SH and local coordinates."""

import json
import os
from pathlib import Path

source = Path(os.environ["SPLATSHOP_INPUT"])
out = Path(os.environ["SPLATSHOP_OUTPUT"])
info = json.loads((source / "manifest.json").read_text(encoding="utf8"))
stride = info["stride"]
with (source / "rows.bin").open("rb") as f, (out / "candidate.bin").open("wb") as g:
    while block := f.read(stride * 32768):
        for i in range(0, len(block), stride):
            if block[i + 48] & 3 == 1:
                row = bytearray(block[i : i + stride])
                row[48] = 0
                g.write(row)
result = {"kind": "layer", "metrics": {"rows": (out / "candidate.bin").stat().st_size // stride}}
(out / "result.json").write_text(json.dumps(result), encoding="utf8")
