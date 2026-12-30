"""Host-owned computation contracts and declarative Python providers.

Discovery reads JSON and hashes source. Only an approved Lab job executes it.
"""

from __future__ import annotations

from dataclasses import dataclass
from pathlib import Path
import re

from .skills import code_hash, folder, name_of
from .supervisor import plain, read


def _identifier(value):
    if (
        not isinstance(value, str)
        or not re.fullmatch(r"[a-z][a-z0-9_-]*(\.[a-z][a-z0-9_-]*)+", value)
        or len(value) > 80
    ):
        raise ValueError("Expected a qualified identifier such as dataset.inspect")
    return value


def _version(value):
    if not isinstance(value, str) or not re.fullmatch(
        r"(?:0|[1-9][0-9]{0,5})(?:\.(?:0|[1-9][0-9]{0,5})){2}", value
    ):
        raise ValueError("Expected a numeric major.minor.patch version")
    return tuple(map(int, value.split(".")))


@dataclass(frozen=True)
class Capability:
    name: str
    input: str
    output: str

    def __post_init__(self):
        _identifier(self.name)
        if self.input not in ("dataset", "snapshot", "file"):
            raise ValueError("Unsupported capability input")
        if self.output not in ("analysis", "file", "layer", "selection") or (
            self.output in ("layer", "selection") and self.input != "snapshot"
        ):
            raise ValueError("Unsupported result for this input")


@dataclass(frozen=True)
class Provider:
    name: str
    capability: str
    version: str
    script: Path
    sha256: str
    device: str = "cpu"
    environment: str | None = None
    priority: int = 0

    def __post_init__(self):
        _identifier(self.name)
        _identifier(self.capability)
        _version(self.version)
        if (
            self.device not in ("cpu", "cuda")
            or type(self.priority) is not int
            or not -100 <= self.priority <= 100
        ):
            raise ValueError("Invalid provider device or priority")
        if self.environment is not None:
            name_of(self.environment)
        if not isinstance(self.sha256, str) or not re.fullmatch("[a-f0-9]{64}", self.sha256):
            raise ValueError("Provider requires a source digest")

    def describe(self):
        return {k: v for k, v in vars(self).items() if k != "script"}

    def source(self):
        code = _read_code(self.script)
        if code_hash(code) != self.sha256:
            raise ValueError("Provider code changed")
        return code


def _read_code(path):
    if plain(path).stat().st_size > 128 * 1024:
        raise ValueError("Provider code too large")
    return path.read_text(encoding="utf8")


class ProviderRegistry:
    def __init__(self):
        self._capabilities = {}
        self._providers = {}

    def register_capability(self, capability: Capability):
        if capability.name in self._capabilities:
            raise ValueError("Duplicate capability")
        self._capabilities[capability.name] = capability

    def register(self, provider: Provider):
        key = (provider.name, provider.version)
        if provider.capability not in self._capabilities or key in self._providers:
            raise ValueError("Unknown capability or duplicate provider")
        provider.source()
        self._providers[key] = provider

    def discover(self, root):
        """Opt in to an administrator-selected directory. Never search the workspace."""
        root = Path(root).resolve(strict=True)
        pending = ProviderRegistry()
        pending._capabilities = self._capabilities.copy()
        pending._providers = self._providers.copy()
        for manifest in sorted(root.glob("*/provider.json")):
            package = folder(root, manifest.parent.name)
            data = read(plain(package / "provider.json"))
            allowed = {
                "format",
                "name",
                "capability",
                "version",
                "device",
                "environment",
                "priority",
                "sha256",
            }
            if (
                not isinstance(data, dict)
                or set(data) - allowed
                or data.pop("format", None) != "splatshop.provider.v1"
            ):
                raise ValueError("Unexpected provider manifest")
            pending.register(Provider(script=package / "run.py", **data))
        self._providers = pending._providers

    def capabilities(self):
        return [dict(vars(self._capabilities[key])) for key in sorted(self._capabilities)]

    def catalog(self, capability=None):
        if capability is not None and _identifier(capability) not in self._capabilities:
            raise ValueError("Unknown capability")
        return [
            item.describe()
            for _, item in sorted(self._providers.items())
            if capability is None or item.capability == capability
        ]

    def resolve(
        self,
        capability,
        kind,
        *,
        provider="auto",
        version=None,
        device="cpu",
        environment=None,
        available=None,
    ):
        contract = self._capabilities.get(_identifier(capability))
        if not contract or contract.input != kind:
            raise ValueError("Unknown capability or incompatible input")
        if provider != "auto":
            _identifier(provider)
        if version is not None:
            _version(version)
        if environment is not None:
            name_of(environment)
        candidates = [
            item
            for item in self._providers.values()
            if item.capability == capability
            and item.device == device
            and (provider == "auto" or item.name == provider)
            and (version is None or item.version == version)
            and (environment is None or item.environment in (None, environment))
            and (available is None or available(environment or item.environment))
        ]
        if not candidates:
            raise ValueError("No provider matches the requested version, environment and device")
        # Explicit pins are hard constraints. No substitution after a run fails.
        selected = max(candidates, key=lambda item: (item.priority, _version(item.version), item.name))
        return contract, selected


def builtin_registry():
    registry = ProviderRegistry()
    root = Path(__file__).resolve().parent / "builtin"
    for capability, kind, name, filename in (
        ("dataset.inspect", "dataset", "colmap.inspect", "colmap.py"),
        ("gaussian.inspect", "snapshot", "gaussian.inspect", "gaussian.py"),
        ("file.inspect", "file", "file.inspect", "file_info.py"),
    ):
        registry.register_capability(Capability(capability, kind, "analysis"))
        script = root / filename
        registry.register(Provider(name, capability, "1.0.0", script, code_hash(_read_code(script))))
    return registry
