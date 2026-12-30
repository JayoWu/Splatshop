"""Report the size of a registered file, plus PLY vertex count where available."""

import json
import os
from pathlib import Path


def main():
    source = Path(os.environ["SPLATSHOP_INPUT"])
    metrics = {"bytes": source.stat().st_size}
    with source.open("rb") as f:
        if f.readline(8).strip() == b"ply":
            for _ in range(4096):
                line = f.readline(4096).strip()
                if not line or line == b"end_header":
                    break
                if line.startswith(b"element vertex "):
                    metrics["vertices"] = int(line.split()[-1])
                    break
    output = Path(os.environ["SPLATSHOP_OUTPUT"]) / "result.json"
    output.write_text(json.dumps(dict(kind="analysis", metrics=metrics)), encoding="utf8")


if __name__ == "__main__":
    main()
