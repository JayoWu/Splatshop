"""CPU-only provider contract and integration tests with real Lab subprocesses."""

import json
import os
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "python"))
from splatshop.lab import Lab, supervisor
from splatshop.lab.commands import execute
from splatshop.lab.providers import Capability, ProviderRegistry
from splatshop.lab.skills import code_hash
from splatshop.lab.supervisor import save

WORKER = """
import json, os, sys
from pathlib import Path
assert sys.flags.isolated and os.environ["SPLATSHOP_INPUT_KIND"] == "file"
out = Path(os.environ["SPLATSHOP_OUTPUT"])
params = json.loads(Path(os.environ["SPLATSHOP_PARAMS"]).read_text(encoding="utf8"))
"""
RESULT = """
(out/"result.json").write_text(json.dumps({"kind":"analysis","metrics":{"ok":1}}))
"""


class ProviderTests(unittest.TestCase):
    def setUp(self):
        env = patch.dict(os.environ, SPLATSHOP_LAB_PROVIDER_ROOT="", SPLATSHOP_LAB_ASSET_ROOT="")
        env.start()
        self.addCleanup(env.stop)
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name).resolve()
        self.approvals = []
        self.lab = self.reopen()
        self.source = self.root / "sample.ply"
        self.source.write_bytes(b"ply\nelement vertex 4\nend_header\n")
        self.asset = self.lab.assets.register("sample", self.source, "file")["asset"]

    def reopen(self):
        def allow(item):
            self.approvals.append(item)
            return True

        return Lab(self.root, python=sys.executable, approve=allow)

    def finish(self, job, expected="succeeded"):
        result = self.lab.wait(job, timeout=15)
        self.assertEqual(result["status"], expected, result)
        return result

    def package(self, name, source=WORKER + RESULT, version="1.0.0", **options):
        package = self.root / "plugins" / (name + "-" + version)
        package.mkdir(parents=True)
        (package / "run.py").write_bytes(source.encode())
        save(
            package / "provider.json",
            {
                "format": "splatshop.provider.v1",
                "name": name,
                "capability": "file.inspect",
                "version": version,
                "sha256": code_hash(source),
                **options,
            },
        )
        return package

    def test_metadata_poll_during_windows_replace(self):
        path = self.root / "status.json"
        original = os.replace
        attempts = []

        def replace(source, target):
            attempts.append(source)
            if len(attempts) == 1:
                raise PermissionError("reader still active")
            original(source, target)

        with patch.object(supervisor, "_WINDOWS", True), patch.object(supervisor.time, "sleep"):
            with patch.object(os, "replace", replace):
                save(path, {"status": "running"})
            self.assertEqual(len(attempts), 2)
            self.assertEqual(attempts[0], attempts[1])
            with patch.object(Path, "read_text", side_effect=[PermissionError(), path.read_text()]):
                self.assertEqual(supervisor.read(path), {"status": "running"})
            with patch.object(os, "replace", side_effect=PermissionError()):
                with self.assertRaises(PermissionError):
                    save(path, {"status": "failed"})
            self.assertEqual(supervisor.read(path)["status"], "running")
            self.assertFalse(list(self.root.glob("*.tmp")))

    def test_shipped_external_provider(self):
        root = Path(__file__).resolve().parents[2] / "examples" / "providers"
        with patch.dict(os.environ, SPLATSHOP_LAB_PROVIDER_ROOT=str(root)):
            self.lab = self.reopen()
            job = self.lab.compute(
                "file.inspect",
                provider="example.byte_stats",
                asset=self.asset,
                params={"sample_bytes": 4},
            )
            self.assertEqual(self.finish(job)["metrics"]["sampled"], 4)
            self.assertEqual(self.lab.providers.resolve("file.inspect", "file")[1].name, "file.inspect")

    def test_approved_spec_budget_and_cancel(self):
        launch = subprocess.Popen

        def edit_spec(*args, **kwargs):
            path = Path(kwargs["cwd"]) / "spec.json"
            spec = json.loads(path.read_text(encoding="utf8"))
            save(path, dict(spec, threads=64))
            return launch(*args, **kwargs)

        with patch("splatshop.lab.subprocess.Popen", side_effect=edit_spec):
            job = self.lab.compute("file.inspect", asset=self.asset)
        self.assertIn("specification changed", self.finish(job, "failed")["error"])
        job = self.lab.compute("file.inspect", asset=self.asset, max_bytes=4)
        self.assertIn("budget", self.finish(job, "failed")["error"])
        self.package("test.slow", WORKER + "\nimport time\ntime.sleep(10)\n" + RESULT)
        self.lab.providers.discover(self.root / "plugins")
        job = self.lab.compute("file.inspect", asset=self.asset, provider="test.slow")
        execute(self.reopen(), "cancel", {"job": job})
        self.finish(job, "cancelled")

    def test_catalog_pin_and_discovery_never_imports(self):
        marker = self.root / "not-executed"
        source = f"from pathlib import Path\nPath({str(marker)!r}).touch()\n"
        self.package("test.local", source, version="1.9.0", priority=2)
        self.package("test.local", source, version="1.10.0", priority=2)
        self.package("test.gpu", source, device="cuda", environment="trainer", priority=8)
        registry = self.lab.providers
        self.assertEqual(len(execute(self.lab, "capabilities", {})), 3)
        self.assertEqual(len(execute(self.lab, "providers", {"capability": "file.inspect"})), 1)
        registry.discover(self.root / "plugins")
        self.assertEqual(registry.resolve("file.inspect", "file")[1].version, "1.10.0")
        self.assertEqual(registry.resolve("file.inspect", "file", version="1.9.0")[1].version, "1.9.0")
        self.assertEqual(registry.resolve("file.inspect", "file", device="cuda")[1].name, "test.gpu")
        self.assertFalse(marker.exists())
        self.assertNotIn(str(self.root), json.dumps(registry.catalog()))
        for options in [
            {"device": "cuda", "environment": "wrong"},
            {"provider": "missing.provider"},
            {"version": "2.0.0"},
            {"provider": "test.gpu"},
            {"version": "latest"},
        ]:
            with self.assertRaises(ValueError):
                self.lab.compute("file.inspect", asset=self.asset, **options)
        with self.assertRaises(ValueError):
            self.lab.compute("file.inspect", asset=self.asset, device="cuda")
        with self.assertRaises(ValueError):
            registry.register_capability(Capability("dataset.mask", "dataset", "selection"))
        self.assertFalse(self.approvals)
        self.assertFalse(marker.exists())

    def test_untrusted_package_and_model_arguments(self):
        package = self.package("test.surprise", command="anything")
        with self.assertRaisesRegex(ValueError, "manifest"):
            self.lab.providers.discover(self.root / "plugins")
        self.assertEqual(len(self.lab.providers.catalog("file.inspect")), 1)
        meta = json.loads((package / "provider.json").read_text(encoding="utf8"))
        del meta["command"]
        save(package / "provider.json", meta)
        self.lab.providers.discover(self.root / "plugins")
        (package / "run.py").write_text("print(1)")
        with self.assertRaisesRegex(ValueError, "changed"):
            self.lab.compute("file.inspect", provider="test.surprise", asset=self.asset)
        for option in ("code", "python", "command", "path", "approve", "resume", "root"):
            with self.assertRaisesRegex(ValueError, "Unknown compute"):
                execute(
                    self.lab, "compute", {"capability": "file.inspect", "asset": self.asset, option: "x"}
                )
        for bad in ("../x", "sample", "sample@0", "sample@01", "sample@1/.."):
            with self.assertRaises(ValueError):
                self.lab.compute("file.inspect", asset=bad)
        with self.assertRaises(ValueError):
            self.lab.compute("file.inspect", asset=self.asset, snapshot="a" * 32)
        with self.assertRaises(ValueError):
            self.lab.compute("dataset.inspect", asset=self.asset)
        with self.assertRaises(ValueError):
            self.lab.compute("file.inspect", asset=self.asset, timeout=0)
        with self.assertRaises(ValueError):
            self.lab.assets.register("secret", self.lab.root, "dataset")
        with self.assertRaises(ValueError):
            self.lab.assets.register("other", Path(__file__).resolve(), "file")
        with self.assertRaises(PermissionError):
            Lab(self.root, python=sys.executable).compute("file.inspect", asset=self.asset)
        self.assertFalse(self.approvals)
        self.assertFalse(self.lab.list())

    def test_file_versions_and_chained_artifact(self):
        values = execute(self.lab, "assets", {})
        self.assertEqual(values, [execute(self.lab, "asset", {"asset": "sample@1"})])
        self.assertNotIn("path", values[0])
        job = execute(
            self.lab,
            "compute",
            {
                "capability": "file.inspect",
                "asset": self.asset,
                "provider": "file.inspect",
                "wait": 10,
                "threads": 1,
                "max_bytes": 4096,
                "timeout": 15,
            },
        )
        result = self.finish(job["id"])
        self.assertEqual(result["metrics"]["vertices"], 4)
        self.assertEqual(result["origin"]["version"], "1.0.0")
        self.assertEqual(result["runtime"]["threads"], 1)
        self.assertEqual(result["runtime"]["maxBytes"], 4096)
        self.assertEqual(self.approvals[-1]["operation"], "run_python")
        self.assertEqual(self.approvals[-1]["inputHash"], values[0]["sha256"])
        self.assertEqual(self.reopen().status(job["id"]), result)
        with self.assertRaises(ValueError):
            self.lab.preview(job["id"])
        with self.assertRaises(ValueError):
            self.lab.publish(job["id"], "broken", "Not a snapshot skill")
        output = self.lab.register_artifact(job["id"], "report")
        self.assertEqual(output["sha256"], result["artifact"]["sha256"])
        other = self.finish(self.lab.compute("file.inspect", asset="report@1"))
        self.assertEqual(other["metrics"]["bytes"], result["artifact"]["bytes"])
        (self.lab.jobs / job["id"] / "output/result.json").write_text("{}")
        with self.assertRaisesRegex(ValueError, "changed"):
            self.lab.register_artifact(job["id"], "modified")
        self.source.write_bytes(b"new material")
        result = self.finish(self.lab.compute("file.inspect", asset="sample@1"), "failed")
        self.assertIn("Input changed", result["error"])
        self.assertEqual(self.lab.assets.register("sample", self.source, "file")["asset"], "sample@2")
        self.assertEqual(len(self.reopen().assets.catalog()), 3)

    def test_editor_free_colmap(self):
        source = self.root / "truck"
        sparse = source / "sparse" / "0"
        sparse.mkdir(parents=True)
        (source / "images").mkdir()
        (source / "images" / "a.jpg").write_bytes(b"image")
        (sparse / "cameras.bin").write_bytes(struct.pack("<Q", 1))
        (sparse / "points3D.bin").write_bytes(struct.pack("<Q", 100))
        record = bytes(64) + b"a.jpg\0" + struct.pack("<Q", 1) + bytes(24)
        (sparse / "images.bin").write_bytes(
            struct.pack("<Q", 2) + record + record.replace(b"a.jpg", b"b.jpg")
        )
        self.lab.assets.register("photos", source, "dataset")
        result = self.finish(self.lab.compute("dataset.inspect", asset="photos@1"))
        self.assertEqual(
            result["metrics"], dict(registered=2, images=1, missing=1, cameras=1, points=100)
        )
        self.assertEqual(result["origin"]["provider"], "colmap.inspect")
        self.assertIsNone(self.lab.editor)

    def test_snapshot(self):
        snapshot = self.lab.root / "snapshots" / ("a" * 32)
        snapshot.mkdir(parents=True)
        save(
            snapshot / "manifest.json",
            dict(format="splatshop.rows.v1", stamp="session-1", id=7, count=4, stride=52),
        )
        (snapshot / "rows.bin").write_bytes(
            b"".join(bytes(48) + struct.pack("<I", flag) for flag in (0, 1, 2, 3))
        )
        result = self.finish(self.lab.compute("gaussian.inspect", snapshot=snapshot))
        self.assertEqual(result["metrics"], {"rows": 4, "selected": 1, "live": 2, "deleted": 2})
        self.assertEqual(self.approvals[-1]["layer"], 7)
        self.assertEqual(self.approvals[-1]["stamp"], "session-1")
        with self.assertRaises(ValueError):
            execute(self.lab, "compute", {"capability": "gaussian.inspect", "snapshot": "../x"})

    def test_checkpoint_resume_reselects_pinned_provider(self):
        code = (
            WORKER
            + """
if "SPLATSHOP_CHECKPOINT" not in os.environ:
    (out/"checkpoint.bin").write_bytes(b"partial")
    raise SystemExit(7)
assert Path(os.environ["SPLATSHOP_CHECKPOINT"]).read_bytes()==b"partial"
assert params == {"epochs": 5}
"""
            + RESULT
        )
        self.package("test.resume", code, priority=9)
        self.lab.providers.discover(self.root / "plugins")
        job = self.lab.compute("file.inspect", asset=self.asset, params={"epochs": 5})
        self.assertTrue(self.finish(job, "failed")["checkpoint"])
        self.lab = self.reopen()
        with self.assertRaisesRegex(ValueError, "No provider"):
            self.lab.resume(job)
        self.lab.providers.discover(self.root / "plugins")
        self.assertEqual(self.finish(self.lab.resume(job))["metrics"], {"ok": 1})
        self.assertEqual(len(self.approvals), 2)
        self.assertEqual(self.approvals[-1]["parent"], job)

    def test_custom_contract_and_output_enforcement(self):
        registry = ProviderRegistry()
        registry.register_capability(Capability("file.convert", "file", "file"))
        source = (
            WORKER
            + """
(out / "artifact.bin").write_bytes(b"converted")
(out / "result.json").write_text(json.dumps({"kind": "file"}))
"""
        )
        self.package("test.export", source, capability="file.convert")
        self.package("test.wrong", capability="file.convert")
        registry.discover(self.root / "plugins")
        self.lab = Lab(
            self.root, python=sys.executable, providers=registry, approve=lambda proposal: True
        )
        result = self.finish(self.lab.compute("file.convert", asset=self.asset, provider="test.export"))
        self.assertEqual(result["artifact"]["bytes"], 9)
        with self.assertRaises(ValueError):
            self.lab.preview(result["id"])
        bad = self.lab.compute("file.convert", asset=self.asset, provider="test.wrong")
        self.assertIn("declared output", self.finish(bad, "failed")["error"])


if __name__ == "__main__":
    unittest.main()
