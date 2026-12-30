"""Check a binary COLMAP reconstruction against the original images directory."""

import json
import os
from pathlib import Path
import struct


def count(stream):
    return struct.unpack("<Q", stream.read(8))[0]


def registered_images(path):
    size = path.stat().st_size
    with path.open("rb") as stream:
        for _ in range(count(stream)):
            # image_id, quaternion, translation and camera_id, followed by a C string.
            stream.seek(64, 1)
            name = bytearray()
            while (byte := stream.read(1)) != b"\0":
                if not byte or len(name) >= 4096:
                    raise ValueError("Invalid COLMAP image name")
                name.extend(byte)
            observations = count(stream)
            if observations > (size - stream.tell()) // 24:
                raise ValueError("Truncated COLMAP observations")
            stream.seek(observations * 24, 1)
            yield name.decode("utf8").replace("\\", "/")
        if stream.tell() != size:
            raise ValueError("Unexpected bytes after image records")


def main():
    source = Path(os.environ["SPLATSHOP_INPUT"])
    images = source / "images"
    sparse = source / "sparse"
    if (sparse / "0").is_dir():
        sparse /= "0"
    if not images.is_dir():
        raise ValueError("Expected an images directory")
    # Never open filenames taken from the binary. Compare against local inventory.
    available = {p.relative_to(images).as_posix() for p in images.rglob("*") if p.is_file()}
    registered = missing = 0
    for name in registered_images(sparse / "images.bin"):
        registered += 1
        missing += name not in available
    with (sparse / "cameras.bin").open("rb") as cameras, (sparse / "points3D.bin").open("rb") as points:
        metrics = dict(
            cameras=count(cameras),
            points=count(points),
            images=len(available),
            registered=registered,
            missing=missing,
        )
    output = Path(os.environ["SPLATSHOP_OUTPUT"]) / "result.json"
    output.write_text(json.dumps(dict(kind="analysis", metrics=metrics)), encoding="utf8")


if __name__ == "__main__":
    main()
