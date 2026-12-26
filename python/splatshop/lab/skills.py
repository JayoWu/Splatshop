"""Versioned skills with a Codex-readable SKILL.md and an explicit Python entry point."""

from __future__ import annotations

import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import tempfile
import venv

from .supervisor import plain, read, save


def name_of(name):
    if not isinstance(name, str) or not re.fullmatch(r"[a-z][a-z0-9_-]{0,55}", name):
        raise ValueError("Expected a short lower-case skill or environment name")
    if name in {"box", "depth", "current", "nul", "aux", "con", "prn"} or re.fullmatch(
        "(com|lpt)[0-9]", name
    ):
        raise ValueError("Reserved name")
    return name


def folder(base, *parts, create=False):
    path = base.joinpath(*parts)
    if path.resolve() != path or not path.is_relative_to(base):
        raise ValueError("Workspace links and path traversal are not allowed")
    if create:
        path.mkdir(parents=True, exist_ok=True)
    return path


def code_hash(code):
    if not isinstance(code, str) or not code.strip() or len(code.encode()) > 128 * 1024 or "\0" in code:
        raise ValueError("Provide a Python script under 128 KiB")
    compile(code, "run.py", "exec")
    return hashlib.sha256(code.encode()).hexdigest()


class SkillStore:
    def __init__(self, root):
        self.root = folder(root, "skills", create=True)

    def load(self, name, version=None):
        base = folder(self.root, name_of(name))
        if version is None:
            version = read(plain(base / "current.json"))["version"]
        if type(version) != int or not 1 <= version <= 99999:
            raise ValueError("Invalid version")
        return self.inspect(folder(base, str(version)), name=name, version=version)

    def catalog(self):
        items = []
        for path in sorted(self.root.iterdir()):
            if (path / "current.json").is_file():
                try:
                    skill = self.load(path.name)
                except (KeyError, TypeError, ValueError, OSError):
                    # One broken package cannot block other skills or job control.
                    continue
                items.append({k: skill[k] for k in ("name", "description", "version", "sha256")})
        return items

    @staticmethod
    def inspect(path, name=None, version=None):
        # Reading a package never imports its Python code. A general instruction-
        # only skill is useful to Codex, but cannot be started as a Python job.
        meta = read(plain(path / "lab.json"))
        if (
            not isinstance(meta, dict)
            or meta.get("format") != "splatshop.skill.v1"
            or (name and meta.get("name") != name)
        ):
            raise ValueError("Unexpected Skill manifest")
        name_of(meta["name"])
        if (
            not isinstance(meta.get("description"), str)
            or len(meta["description"]) > 512
            or not isinstance(meta.get("defaults"), dict)
        ):
            raise ValueError("Invalid skill description or defaults")
        if (
            type(meta["version"]) != int
            or not 1 <= meta["version"] <= 99999
            or (version and meta["version"] != version)
        ):
            raise ValueError("Wrong skill version")
        md = plain(path / "SKILL.md").read_text(encoding="utf8")
        code = plain(path / "scripts" / "run.py").read_bytes().decode("utf8")
        if not md.startswith("---\nname: " + meta["name"] + "\n") or code_hash(code) != meta["sha256"]:
            raise ValueError("Skill contents changed")
        return dict(meta, code=code, instructions=md)

    def install(self, source):
        item = self.inspect(Path(source).resolve(strict=True))
        return self.publish(
            item["name"],
            item["description"],
            item["code"],
            item["defaults"],
            instructions=item["instructions"].split("\n---\n", 1)[-1],
        )

    def publish(self, name, description, code, defaults, *, instructions="", origin=None):
        parent = folder(self.root, name_of(name), create=True)
        if not isinstance(description, str) or not description.strip() or len(description) > 512:
            raise ValueError("A short description is required")
        if not isinstance(defaults, dict) or len(json.dumps(defaults, allow_nan=False)) > 32768:
            raise ValueError("Skill parameters must be an object")
        if not isinstance(instructions, str) or len(instructions.encode()) > 32768:
            raise ValueError("Expected short skill instructions")
        version = max((int(p.name) for p in parent.iterdir() if p.name.isdecimal()), default=0) + 1
        if version > 99999:
            raise ValueError("Skill version limit reached")
        meta = dict(
            format="splatshop.skill.v1",
            name=name,
            version=version,
            defaults=defaults,
            description=description,
            sha256=code_hash(code),
            origin=origin,
        )
        guide = instructions.strip() or (
            "Inspect the target layer and parameters. Run scripts/run.py through Splatshop Lab "
            "on a fresh snapshot. Review the output against the source before accepting the edit. "
            "Never reuse layer IDs, run IDs or review tickets from another scene."
        )
        md = f"---\nname: {name}\ndescription: {json.dumps(description, ensure_ascii=False)}\n---\n\n{guide}\n"
        with tempfile.TemporaryDirectory(dir=parent) as tmp:
            package = Path(tmp) / "package"
            (package / "scripts").mkdir(parents=True)
            (package / "scripts/run.py").write_bytes(code.encode())
            (package / "SKILL.md").write_text(md, encoding="utf8")
            save(package / "lab.json", meta)
            package.rename(parent / str(version))
        save(parent / "current.json", {"version": version})
        return meta

    def export(self, name, destination, version=None):
        item = self.load(name, version)
        target = Path(destination) / name
        target.mkdir(parents=True, exist_ok=False)
        for f in ("SKILL.md", "lab.json", "scripts/run.py"):
            out = target / f
            out.parent.mkdir(exist_ok=True)
            shutil.copyfile(plain(self.root / name / str(item["version"]) / f), out)
        return target


def create_environment(root, name):
    # No activation, global pip changes or network fetch. Install trusted project
    # dependencies explicitly with the returned interpreter.
    env = folder(root, "envs", name_of(name))
    env.mkdir(parents=True, exist_ok=False)
    venv.EnvBuilder(with_pip=True, symlinks=False).create(env)
    return env / ("Scripts/python.exe" if os.name == "nt" else "bin/python")
