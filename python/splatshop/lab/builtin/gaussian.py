"""Count live, selected and deleted Gaussian records without loading the scene into RAM."""

import json
import os
from pathlib import Path


def main():
    source = Path(os.environ["SPLATSHOP_INPUT"])
    info = json.loads((source / "manifest.json").read_text(encoding="utf8"))
    stride = info["stride"]
    if info["format"] != "splatshop.rows.v1" or not 52 <= stride <= 4096 or stride % 4:
        raise ValueError("Unsupported Gaussian row layout")
    selected = deleted = total = 0
    with (source / "rows.bin").open("rb") as rows:
        while block := rows.read(32768 * stride):
            if len(block) % stride:
                raise ValueError("Truncated Gaussian row")
            for flags in block[48::stride]:
                total += 1
                deleted += bool(flags & 2)
                selected += flags & 3 == 1
    if total != info["count"]:
        raise ValueError("Unexpected Gaussian count")
    metrics = dict(rows=total, live=total - deleted, selected=selected, deleted=deleted)
    output = Path(os.environ["SPLATSHOP_OUTPUT"]) / "result.json"
    output.write_text(json.dumps(dict(kind="analysis", metrics=metrics)), encoding="utf8")


if __name__ == "__main__":
    main()
