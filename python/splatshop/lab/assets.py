"""Versioned references to workspace inputs and verified provider outputs."""

from __future__ import annotations

from pathlib import Path
import re

from .skills import folder, name_of
from .supervisor import fingerprint, plain, read, save


def _reference(ref):
    if not isinstance(ref, str) or not re.fullmatch(r"[a-z][a-z0-9_-]{0,55}@[1-9][0-9]{0,4}", ref):
        raise ValueError("Expected a versioned asset such as photos@1")
    name, version = ref.split("@")
    return name_of(name), int(version)


class AssetStore:
    def __init__(self, lab_root, source_root):
        self.lab_root = lab_root
        self.root = folder(lab_root, "assets", create=True)
        self.source = Path(source_root).resolve(strict=True)

    def _input(self, path):
        path = self.source / path
        if (
            not path.is_relative_to(self.source)
            or ".." in path.parts
            or any(":" in part for part in path.relative_to(self.source).parts)
            or path.is_relative_to(self.lab_root)
            or self.lab_root.is_relative_to(path)
            or path.resolve(strict=True) != path
        ):
            raise ValueError("Use a regular input inside the asset root and outside Lab storage")
        return path

    def register(self, name, path, kind):
        """Host-only operation. Registration indexes content without copying large datasets."""
        name_of(name)
        if kind not in ("file", "dataset"):
            raise ValueError("Register a file or dataset")
        source = self._input(path)
        return self._append(
            name, kind, fingerprint(source, kind), path=source.relative_to(self.source).as_posix()
        )

    def _append(self, name, kind, summary, **location):
        base = folder(self.root, name_of(name), create=True)
        version = max((int(p.name) for p in base.iterdir() if p.name.isdecimal()), default=0) + 1
        if version > 99999:
            raise ValueError("Asset version limit reached")
        target = folder(base, str(version))
        target.mkdir(exist_ok=False)
        meta = dict(
            format="splatshop.asset.v1", asset=f"{name}@{version}", kind=kind, **summary, **location
        )
        save(target / "asset.json", meta)
        return self.inspect(meta["asset"])

    def _load(self, asset):
        name, version = _reference(asset)
        meta = read(plain(folder(self.root, name, str(version)) / "asset.json"))
        if (
            not isinstance(meta, dict)
            or meta.get("format") != "splatshop.asset.v1"
            or meta.get("asset") != asset
            or meta.get("kind") not in ("dataset", "file")
            or not isinstance(meta.get("sha256"), str)
            or not re.fullmatch("[a-f0-9]{64}", meta["sha256"])
            or any(type(meta.get(k)) != int or meta[k] < 0 for k in ("files", "bytes"))
        ):
            raise ValueError("Invalid asset manifest")
        return meta

    def inspect(self, asset):
        meta = self._load(asset)
        return {k: meta[k] for k in ("asset", "kind", "sha256", "files", "bytes")}

    def catalog(self):
        results = []
        for path in sorted(self.root.glob("*/*/asset.json")):
            try:
                results.append(self.inspect(path.parents[1].name + "@" + path.parent.name))
            except (OSError, ValueError, TypeError, KeyError):
                continue
        return results

    def resolve(self, asset):
        # The supervisor re-hashes the content after approval, before invoking Python.
        meta = self._load(asset)
        if "job" in meta:
            if (
                not re.fullmatch("[a-f0-9]{32}", meta["job"])
                or meta["kind"] != "file"
                or (meta.get("file") not in ("result.json", "artifact.bin", "candidate.bin"))
            ):
                raise ValueError("Invalid job artifact")
            source = plain(folder(self.lab_root, "runs", meta["job"], "output") / meta["file"])
        else:
            source = self._input(meta["path"])
        return source, meta
