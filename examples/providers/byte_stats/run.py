"""Alternative file inspection provider using only bounded, numeric arguments."""

from collections import Counter
import json
import math
import os
from pathlib import Path


def main():
    params = json.loads(Path(os.environ["SPLATSHOP_PARAMS"]).read_text(encoding="utf8"))
    limit = params.get("sample_bytes", 65536)
    if set(params) - {"sample_bytes"} or type(limit) != int or not 1 <= limit <= 1048576:
        raise ValueError("Expected sample_bytes from 1 to 1048576")
    source = Path(os.environ["SPLATSHOP_INPUT"])
    with source.open("rb") as stream:
        sample = stream.read(limit)
    counts = Counter(sample)
    probabilities = [n / len(sample) for n in counts.values()]
    metrics = {
        "bytes": source.stat().st_size,
        "sampled": len(sample),
        "symbols": len(counts),
        "entropyBits": -sum(p * math.log2(p) for p in probabilities),
    }
    out = Path(os.environ["SPLATSHOP_OUTPUT"])
    (out / "result.json").write_text(json.dumps(dict(kind="analysis", metrics=metrics)), encoding="utf8")


if __name__ == "__main__":
    main()
